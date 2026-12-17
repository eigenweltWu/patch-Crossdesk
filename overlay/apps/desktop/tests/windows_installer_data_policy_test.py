"""Regression checks for Windows uninstall data retention.

This is a source-level test because NSIS is not available on the normal test
platform. It protects the user-visible uninstall/reinstall contract without
touching the registry or a real CrossDesk profile.
"""
import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[3]
SCRIPT = ROOT / "apps/desktop/scripts/windows/nsis_script.nsi"


class InstallerDataPolicyTest(unittest.TestCase):
    def test_uninstall_keeps_preference_until_explicit_purge(self):
        script = SCRIPT.read_text(encoding="utf-8")
        key_delete = 'DeleteRegKey HKLM "Software\\CrossDesk\\Unattended"'
        self.assertEqual(script.count(key_delete), 1)
        purge = script.index('${If} $PurgeLocalData == ${BST_CHECKED}')
        delete = script.index(key_delete)
        unregister = script.index('Function un.UnregisterInstalledService')
        self.assertLess(purge, delete)
        self.assertLess(delete, unregister)
        self.assertIn('crossdesk_service.exe" --uninstall-keep-preferences', script[unregister:])


if __name__ == "__main__":
    unittest.main()
