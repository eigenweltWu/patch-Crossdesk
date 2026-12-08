import test from "node:test";
import assert from "node:assert/strict";
import { mkdtemp, mkdir, readFile, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { DeviceStore } from "../dist/store.js";
import { Sessions } from "../dist/sessions.js";

const originalDesktop = process.env.CROSSDESK_DESKTOP_CONFIG_DIR;

async function fixture({ config = {}, desktop, ini } = {}) {
  const root = await mkdtemp(join(tmpdir(), "crossdesk-sp-"));
  const store = new DeviceStore(root);
  await store.initialize();
  await writeFile(store.file, JSON.stringify({ version: 1, devices: [], ...config }));
  const desktopDir = join(root, "desktop");
  await mkdir(desktopDir, { recursive: true });
  if (desktop) await writeFile(join(desktopDir, "crossdesk_ext_settings.json"), JSON.stringify(desktop));
  if (ini) await writeFile(join(desktopDir, "config.ini"), ini);
  process.env.CROSSDESK_DESKTOP_CONFIG_DIR = desktopDir;
  return { root, store };
}

test.afterEach(async () => {
  if (originalDesktop === undefined) delete process.env.CROSSDESK_DESKTOP_CONFIG_DIR;
  else process.env.CROSSDESK_DESKTOP_CONFIG_DIR = originalDesktop;
});

test("self-hosted routes use the active profile only when official mode is disabled", { concurrency: false }, async () => {
  const { root, store } = await fixture({
    desktop: {
      active_profile_id: "stale",
      profiles: [
        { id: "route", name: "Private", host: "wss://relay.example/signal", port: 9443, ca_certificate: "CERT" },
      ],
    },
    ini: "[Settings]\nenable_self_hosted = true\nsignal_server_host = relay.ini\nsignal_server_port = 8123\n",
  });
  try {
    const enabled = await store.routes();
    assert.deepEqual(enabled.defaults, { server: "relay.ini", port: 8123 });
    assert.equal(enabled.routes[1].server, "relay.example/signal");
    assert.equal(enabled.followApp, true);
    assert.equal(await store.endpointCertificate("relay.example/signal", 9443), "CERT");
    assert.equal(await store.endpointCertificate("other.example", 9443), undefined);

    await writeFile(join(root, "desktop", "config.ini"), "[Settings]\nenable_self_hosted = false\nsignal_server_host = ignored\nsignal_server_port = 1\n");
    const disabled = await store.routes();
    assert.deepEqual(disabled.defaults, { server: "api.crossdesk.cn", port: 9099 });
    assert.equal(disabled.followApp, true);
  } finally { await rm(root, { recursive: true, force: true }); }
});

test("legacy ini and absent desktop preserve config defaults only for enabled self-hosting", { concurrency: false }, async () => {
  const first = await fixture({ config: { server: "config.example", port: 7000 } });
  try { assert.deepEqual((await first.store.routes()).defaults, { server: "config.example", port: 7000 }); }
  finally { await rm(first.root, { recursive: true, force: true }); }

  const second = await fixture({
    config: { server: "config.example", port: 7000 },
    ini: "[Settings]\nenable_self_hosted=1\nsignal_server_host=legacy.example/relay\nsignal_server_port=7443\n",
  });
  try {
    const routes = await second.store.routes();
    assert.deepEqual(routes.defaults, { server: "legacy.example/relay", port: 7443 });
    assert.equal(routes.followApp, true);
  }
  finally { await rm(second.root, { recursive: true, force: true }); }
});

test("saved alias without an override uses its saved endpoint and credential scope", { concurrency: false }, async () => {
  const { root, store } = await fixture({ config: {
    devices: [{ alias: "laptop", device_id: "123456789", server: "saved.example", port: 443, authorization: "observe", credential: "environment", environment_variable: "CROSSDESK_TEST_PASSWORD" }],
  }});
  process.env.CROSSDESK_TEST_PASSWORD = "secret";
  try {
    const sessions = new Sessions(store, "off");
    const connected = [];
    sessions.connect = async (device, password, mode, display, view) => {
      connected.push({ device, password, mode, display });
      if (view) { view.session = "synthetic"; view.alias = device.alias; }
      return { state: "ready", frame_age_ms: 0, session_id: "synthetic", device_alias: device.alias };
    };
    const view = sessions.create("off");
    const result = await sessions.connectUI(view, { device_alias: "laptop", mode: "observe" });
    assert.equal(result.device_alias, "laptop");
    assert.equal(result.session_id, view.session);
    assert.equal(sessions.views.get(view.id).session, result.session_id);
    assert.deepEqual({ ...connected[0].device }, {
      alias: "laptop", device_id: "123456789", server: "saved.example", port: 443,
      authorization: "observe", credential: "environment", environment_variable: "CROSSDESK_TEST_PASSWORD",
    });
    assert.equal(connected[0].password, "secret");
    const changed = sessions.create("off");
    await assert.rejects(
      sessions.connectUI(changed, { device_alias: "laptop", server: "other.example", port: 443 }),
      (error) => error?.code === "AUTH_REQUIRED",
    );
    await sessions.connectUI(changed, {
      device_alias: "laptop", server: "other.example", port: 443, password: "fresh",
    });
    assert.deepEqual(connected[1].device, {
      alias: "laptop", device_id: "123456789", server: "other.example", port: 443,
    });
    assert.equal(connected[1].password, "fresh");
    await sessions.close();
  } finally { delete process.env.CROSSDESK_TEST_PASSWORD; await rm(root, { recursive: true, force: true }); }
});
