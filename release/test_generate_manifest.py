import json
import tempfile
import unittest
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

from generate_manifest import generate_release


class ReleaseManifestTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.artifact = root / "crossdesk-sp-windows-x64-1.0.4.exe"
        self.artifact.write_bytes(b"MZ" + b"installer")
        self.stage = root / "stage"
        self.key = Ed25519PrivateKey.generate()
        self.public = self.key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw).hex()

    def tearDown(self):
        self.tmp.cleanup()

    def test_incremental_manifest_and_exact_signature(self):
        manifest = generate_release([self.artifact], self.stage, version="1.0.4", release_date="2026-12-08",
                                    signing_key=self.key, expected_public_key=self.public)
        self.assertEqual(manifest["downloads"].keys(), {"windows-x64"})
        item = manifest["downloads"]["windows-x64"]
        self.assertEqual(json.loads(item["update"]["payload"])["package_version"], "1.7.12.10004")
        self.assertEqual(item["url"], "https://github.com/eigenweltWu/patch-Crossdesk/releases/download/sp-1.0.4/crossdesk-sp-windows-x64-1.0.4.exe")
        self.key.public_key().verify(bytes.fromhex(item["update"]["signature"]), item["update"]["payload"].encode())
        self.assertTrue((self.stage / "releases/1.0.4" / self.artifact.name).exists())
        self.assertIn("windows-x64", (self.stage / "index.html").read_text(encoding="utf-8"))
        self.assertEqual(json.loads((self.stage / "version.json").read_text()), manifest)

    def test_bad_magic_and_immutable_artifact(self):
        self.artifact.write_bytes(b"not an exe")
        with self.assertRaises(ValueError):
            generate_release([self.artifact], self.stage, version="1.0.4", release_date="2026-12-08",
                             signing_key=self.key, expected_public_key=self.public)

    def test_same_version_adds_platform_and_new_version_drops_old_downloads(self):
        generate_release([self.artifact], self.stage, version="1.0.4", release_date="2026-12-08",
                         signing_key=self.key, expected_public_key=self.public)
        mac = Path(self.tmp.name) / "crossdesk-sp-macos-x64-1.0.4.pkg"
        mac.write_bytes(b"xar!" + b"package")
        same = generate_release([mac], self.stage, version="1.0.4", release_date="2026-12-08",
                                signing_key=self.key, expected_public_key=self.public)
        self.assertEqual(set(same["downloads"]), {"windows-x64", "macos-x64"})
        newer = Path(self.tmp.name) / "crossdesk-sp-windows-x64-1.0.5.exe"
        newer.write_bytes(b"MZ" + b"new")
        advanced = generate_release([newer], self.stage, version="1.0.5", release_date="2026-12-09",
                                    signing_key=self.key, expected_public_key=self.public)
        self.assertEqual(set(advanced["downloads"]), {"windows-x64"})
        with self.assertRaises(ValueError):
            generate_release([self.artifact], self.stage, version="1.0.4", release_date="2026-12-10",
                             signing_key=self.key, expected_public_key=self.public)


if __name__ == "__main__":
    unittest.main()
