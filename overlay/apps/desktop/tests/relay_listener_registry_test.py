"""Compile and run the relay-listener registry against deterministic test doubles.

The real relay_listener.cpp is copied into a temporary translation unit.  The
test doubles expose the same narrow owner/MiniRTC surface used by that file,
so these checks exercise the production reconciliation and startup code rather
than duplicating it in Python.
"""
from __future__ import annotations

import pathlib
import shutil
import subprocess
import tempfile
import textwrap


ROOT = pathlib.Path(__file__).resolve().parents[3]
SOURCE = ROOT / "apps/desktop/src/gui/runtime/relay_listener.cpp"
HEADER = ROOT / "apps/desktop/src/gui/runtime/relay_listener.h"


def write(path: pathlib.Path, contents: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(textwrap.dedent(contents), encoding="utf-8")


def main() -> int:
    compiler = shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        print("relay_listener_registry_test: SKIP (g++/clang++ unavailable)")
        return 0

    with tempfile.TemporaryDirectory(prefix="crossdesk-relay-test-") as raw:
        root = pathlib.Path(raw)
        (root / "runtime").mkdir()
        shutil.copy2(SOURCE, root / "runtime/relay_listener.cpp")
        shutil.copy2(HEADER, root / "runtime/relay_listener.h")
        write(root / "minirtc.h", r'''
            #pragma once
            #include <cstddef>
            enum MiniRtcSignalStatus { MiniRtcSignalConnecting, MiniRtcSignalConnected,
              MiniRtcSignalFailed, MiniRtcSignalClosed, MiniRtcSignalReconnecting,
              MiniRtcSignalServerClosed, MiniRtcSignalTlsCertError,
              MiniRtcSignalServerRestarting };
            struct MiniRtcPeer {};
            using MiniRtcPeerPtr = MiniRtcPeer;
            struct MiniRtcParams {
              char signal_server_ip[256]{};
              int signal_server_port = 0;
              bool use_cfg_file = true;
              const char* user_id = nullptr;
              void* user_data = nullptr;
              void* on_receive_video_buffer = nullptr;
              void* on_receive_video_frame = nullptr;
              void* on_receive_audio_buffer = nullptr;
              void* on_receive_data_buffer = nullptr;
              void* on_signal_status = nullptr;
              void* on_signal_message = nullptr;
              void* on_signal_exchange = nullptr;
              void* on_connection_status = nullptr;
              void* on_net_status_report = nullptr;
            };
            extern int g_create_count;
            extern int g_init_count;
            extern int g_destroy_count;
            extern int g_fail_port;
            extern int g_cert_count;
            extern const MiniRtcParams* g_last_params;
            extern std::string g_last_cert;
            MiniRtcPeerPtr* MiniRtcCreatePeerWithSignalingProxy(
                MiniRtcParams*, const char*, int, const char*);
            int MiniRtcSetPeerSignalCertificate(MiniRtcPeerPtr*, const void*, size_t);
            int MiniRtcInit(MiniRtcPeerPtr*);
            void MiniRtcDestroyPeer(MiniRtcPeerPtr**);
            inline int MiniRtcAddDataStream(MiniRtcPeerPtr*, const char*, bool) { return 0; }
            namespace crossdesk { int PeerReconnectSignal(MiniRtcPeerPtr*); }
        ''')
        write(root / "config_center/self_hosted_profiles.h", r'''
            #pragma once
            #include <string>
            #include <vector>
            #include <vector>
            namespace crossdesk {
            struct SelfHostedProfile {
              std::string id, name, host;
              int port = 0;
              std::string ca_certificate, ca_certificate_source;
              std::string EndpointText() const { return host + ":" + std::to_string(port); }
              bool operator==(const SelfHostedProfile& o) const {
                return id == o.id && name == o.name && host == o.host && port == o.port &&
                       ca_certificate == o.ca_certificate && ca_certificate_source == o.ca_certificate_source;
              }
            };
            }
        ''')
        write(root / "common/scoped_device_identity.h", r'''
            #pragma once
            #include <string>
            namespace crossdesk {
            inline std::string HistoryServerEndpoint(const std::string& host, int port) {
              return host + ":" + std::to_string(port);
            }
            }
            namespace crossdesk::scoped_device_identity {
            inline std::string Key(const std::string& host, int port) {
              std::string out = host;
              for (char& c : out) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
              return out + ":" + std::to_string(port);
            }
            }
        ''')
        write(root / "config_center/config_center.h", "#pragma once\n")
        write(root / "web_clipboard_protocol.h",
              '#pragma once\nnamespace web_clipboard { constexpr auto kStream = "clipboard"; }\n')
        write(root / "config_center/proxy_settings.h", "#pragma once\n#include <string>\nnamespace crossdesk { using ProxySettings = std::string; }\n")
        write(root / "rd_log.h", r'''
            #pragma once
            #define LOG_INFO(...) do {} while (false)
        ''')
        write(root / "runtime/peer_event_handler.h", r'''
            #pragma once
            #include <string>
            #include <memory>
            #include "minirtc.h"
            namespace crossdesk {
            class GuiRuntime;
            class PeerEventHandler {
             public:
              PeerEventHandler(GuiRuntime&, void*, std::string host, int port,
                               std::string ns, std::string prefix)
                  : host_(std::move(host)), port_(port), prefix_(std::move(prefix)) {}
              void Deactivate() { active = false; }
              void StopAccepting() {}
              void BindPeer(MiniRtcPeerPtr*) {}
              void SetDirectTransmissionId(const std::string& id) { direct_id = id.substr(0, id.find('@')); }
              MiniRtcSignalStatus SecondarySignalStatus() const { return MiniRtcSignalConnected; }
              struct LoginState { bool IdentityRejected() const { return false; } };
              LoginState Login() const { return {}; }
              std::string ConnectionKey(const char* id, size_t size) const { return prefix_ + std::string(id, size); }
              std::string WireId(const std::string& key) const {
                return key.rfind(prefix_, 0) == 0 ? key.substr(prefix_.size()) : key;
              }
              static void* OnReceiveAudioBuffer;
              static void* OnReceiveDataBuffer;
              static void* OnSignalStatus;
              static void* OnSignalMessage;
              static void* OnSignalExchange;
              static void* OnConnectionStatus;
              static void* OnNetStatusReport;
              bool active = true; std::string direct_id; LoginState login;
              std::string host_; int port_; std::string prefix_;
            };
            }
        ''')
        write(root / "runtime/gui_runtime.h", r'''
            #pragma once
            #include <map>
            #include <memory>
            #include <mutex>
            #include <future>
            #include <string>
            #include <vector>
            #include "minirtc.h"
            #include "config_center/self_hosted_profiles.h"
            #include "runtime/peer_event_handler.h"
            namespace crossdesk {
            struct Settings { std::map<std::string, std::string> ids;
              std::string UnassignedIdentity() const { return {}; }
              bool HasPendingPasswordChange() const { return false; }
              bool LoadRelayIdentity(const std::string& ns, std::string& out) {
                auto it = ids.find(ns); if (it == ids.end()) return false; out = it->second; return true;
              }
            };
            struct Config { bool allowed = true, valid = true, ip_only = false, self_hosted = true;
              std::string default_host = "official.test", selected_host = "primary.test", proxy = "proxy.test";
              int default_port = 443, selected_port = 8443;
              std::vector<SelfHostedProfile> profiles;
              bool HasValidSignalingProxy() const { return valid; }
              bool IsIpDirectOnly() const { return ip_only; }
              bool IsSelfHosted() const { return self_hosted; }
              std::string GetDefaultServerHost() const { return default_host; }
              int GetDefaultSignalServerPort() const { return default_port; }
              std::string GetSignalServerHost() const { return selected_host; }
              int GetSignalServerPort() const { return selected_port; }
              std::string GetProxySettings() const { return proxy; }
              MiniRtcPeerPtr* CreateIdPeer(MiniRtcParams* params, const char* path, int codec, bool self) const {
                auto* p = MiniRtcCreatePeerWithSignalingProxy(params, path, codec, proxy.c_str());
                if (p && self) for (auto& route : profiles) {
                  if (route.host == params->signal_server_ip && route.port == params->signal_server_port &&
                      !route.ca_certificate.empty())
                    MiniRtcSetPeerSignalCertificate(p, route.ca_certificate.data(), route.ca_certificate.size());
                }
                return p;
              }
              std::vector<SelfHostedProfile> InboundSelfHostedProfiles() const { return profiles; }
            };
            struct Devices { int EnsureCaptureReady() const { return 0; } struct Info {}; std::vector<Info> display_info_list() const { return {{}}; } };
            class GuiRuntime {
              friend class RelayListenerRegistry;
             public:
              void ReconcileRelayListeners(); void StopRelayListeners(); void InvalidateRelayListeners();
              void CloseRelayControllers(const std::string&, PeerEventHandler*) {}
              bool IdConnectionsAllowed() const { return !config_storage_.ip_only; }
              void RegisterStreams(MiniRtcPeerPtr*, size_t) {}
              bool stopping_ = false, managed_host_frontend_ = false;
              bool unattended_host_ = false, server_switching_ = false;
              Settings settings_; Config config_storage_; Config* config_center_ = &config_storage_;
              Devices devices_; std::string dll_log_path_; int preferred_video_codec_ = 0;
              MiniRtcParams params_{};
              std::shared_future<void> connection_peer_cleanup_;
              std::mutex remote_sessions_mutex_;
              std::map<std::string, std::shared_ptr<PeerEventHandler>> relay_controller_routes_;
              std::unique_ptr<RelayListenerRegistry> relay_listeners_;
            };
            }
        ''')
        write(root / "main.cpp", r'''
            #include <cassert>
            #include <iostream>
            #include <map>
            #include <string>
            #include "runtime/relay_listener.h"
            #include "runtime/gui_runtime.h"
            int g_create_count = 0, g_init_count = 0, g_destroy_count = 0, g_fail_port = -1, g_cert_count = 0;
            const MiniRtcParams* g_last_params = nullptr; std::string g_last_cert;
            static std::vector<std::string> g_ids;
            static std::string g_last_proxy;
            static std::map<MiniRtcPeerPtr*, int> peers;
            static int g_next_id = 1;
            MiniRtcPeerPtr* MiniRtcCreatePeerWithSignalingProxy(MiniRtcParams* p, const char*, int, const char* proxy) {
              ++g_create_count; g_last_params = p; g_last_proxy = proxy ? proxy : ""; g_ids.emplace_back(p->user_id ? p->user_id : "");
              if (p->signal_server_port == g_fail_port) return nullptr;
              auto* peer = new MiniRtcPeer; peers[peer] = g_next_id++; return peer;
            }
            int MiniRtcSetPeerSignalCertificate(MiniRtcPeerPtr*, const void* p, size_t n) { ++g_cert_count; g_last_cert.assign((const char*)p, n); return 0; }
            int MiniRtcInit(MiniRtcPeerPtr*) { ++g_init_count; return 0; }
            void MiniRtcDestroyPeer(MiniRtcPeerPtr** p) { ++g_destroy_count; peers.erase(*p); delete *p; *p = nullptr; }
            int crossdesk::PeerReconnectSignal(MiniRtcPeerPtr*) { return 0; }
            void* crossdesk::PeerEventHandler::OnReceiveAudioBuffer = nullptr;
            void* crossdesk::PeerEventHandler::OnReceiveDataBuffer = nullptr;
            void* crossdesk::PeerEventHandler::OnSignalStatus = nullptr;
            void* crossdesk::PeerEventHandler::OnSignalMessage = nullptr;
            void* crossdesk::PeerEventHandler::OnSignalExchange = nullptr;
            void* crossdesk::PeerEventHandler::OnConnectionStatus = nullptr;
            void* crossdesk::PeerEventHandler::OnNetStatusReport = nullptr;
            int main() {
              using crossdesk::GuiRuntime; using crossdesk::SelfHostedProfile;
              GuiRuntime owner;
              owner.params_.on_signal_exchange = &owner;
              owner.settings_.ids = {{"", "official-id"}, {"secondary.test:9443", "secondary-id"}, {"public.test:9663", "reserved-public-id"}, {"tertiary.test:9553", "tertiary-id"}};
              owner.config_storage_.profiles = {
                {"secondary", "secondary", "secondary.test", 9443, "SECONDARY-CERT", {}},
                {"public", "reserved-public", "public.test", 9663, "RESERVED-PUBLIC-CERT", {}}};
              owner.config_storage_.self_hosted = true;
              crossdesk::RelayListenerRegistry registry(owner);
              registry.Reconcile();
              assert(g_create_count == 3 && g_init_count == 3);
              assert(owner.relay_controller_routes_.size() == 3);
              assert(owner.relay_controller_routes_.count("relay/public/"));
              assert(owner.relay_controller_routes_.count("relay/secondary.test:9443/"));
              assert(owner.relay_controller_routes_.count("relay/public.test:9663/"));
              auto secondary = owner.relay_controller_routes_.at("relay/secondary.test:9443/");
              auto reserved = owner.relay_controller_routes_.at("relay/public.test:9663/");
              const std::string same_controller = "424242@fixture";
              const auto secondary_key = secondary->ConnectionKey(same_controller.data(), same_controller.size());
              const auto reserved_key = reserved->ConnectionKey(same_controller.data(), same_controller.size());
              assert(secondary_key != reserved_key &&
                     secondary->WireId(secondary_key) == same_controller &&
                     reserved->WireId(reserved_key) == same_controller);
              assert(secondary->direct_id == "secondary-id" && reserved->direct_id == "reserved-public-id");
              assert(g_last_params && std::string(g_last_params->user_id) == "secondary-id");
              assert(g_ids.size() == 3 && g_ids[1] == "reserved-public-id");
              assert(g_cert_count == 2 && g_last_cert == "SECONDARY-CERT");
              owner.config_storage_.proxy = "proxy-2.test";
              registry.Invalidate(); registry.Reconcile();
              assert(g_destroy_count == 3 && g_create_count == 6 &&
                     g_last_proxy == "proxy-2.test" && owner.relay_controller_routes_.size() == 3);
              owner.server_switching_ = true;
              registry.RetirePrimary("secondary.test", 9443);
              registry.Reconcile();
              assert(g_destroy_count == 4 && g_create_count == 6);
              owner.server_switching_ = false;
              owner.config_storage_.selected_host = "secondary.test";
              owner.config_storage_.selected_port = 9443;
              registry.Invalidate(); registry.Reconcile();
              assert(g_destroy_count == 4 && owner.relay_controller_routes_.size() == 2);
              assert(!owner.relay_controller_routes_.count("relay/secondary.test:9443/"));
              owner.config_storage_.profiles.erase(owner.config_storage_.profiles.begin() + 1);
              registry.Invalidate(); registry.Reconcile();
              assert(g_destroy_count == 5 && owner.relay_controller_routes_.size() == 1);
              g_fail_port = 9553;
              owner.config_storage_.profiles.push_back({"tertiary", "tertiary", "tertiary.test", 9553, "TERTIARY-CERT", {}});
              registry.Invalidate(); registry.Reconcile();
              assert(g_create_count == 7 && owner.relay_controller_routes_.size() == 1);
              assert(g_last_params && std::string(g_last_params->user_id) == "tertiary-id");
              owner.config_storage_.ip_only = true;
              registry.Invalidate(); registry.Reconcile();
              assert(g_destroy_count == 6 && owner.relay_controller_routes_.empty());
              std::cout << "relay_listener_registry_test: PASS official+saved routes, binding, removal, retry, ip-direct-only\n";
            }
        ''')
        output = root / "relay_listener_registry_test.exe"
        compile = subprocess.run(
            [compiler, "-std=c++20", "-pthread", "-I", str(root), str(root / "main.cpp"),
             str(root / "runtime/relay_listener.cpp"), "-o", str(output)],
            capture_output=True, text=True,
        )
        if compile.returncode:
            print(compile.stderr, end="")
            return compile.returncode
        run = subprocess.run([str(output)], capture_output=True, text=True)
        print(run.stdout, end="")
        print(run.stderr, end="")
        return run.returncode


if __name__ == "__main__":
    raise SystemExit(main())
