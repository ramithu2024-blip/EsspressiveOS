import importlib.util
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "stage_install_config", ROOT / "tools" / "stage_install_config.py"
)
module = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(module)


class StageInstallConfigTest(unittest.TestCase):
    def _run(self, content):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "essos.conf"
            destination = Path(directory) / "data" / "essos.conf"
            source.write_text(content, encoding="utf-8")
            with patch.object(module, "ROOT", Path(directory)), patch.object(
                module, "SOURCE", source
            ), patch.object(module, "DEST", destination):
                try:
                    result = module.main()
                except ValueError as error:
                    return str(error), None
            return result, destination.read_text(encoding="utf-8")

    def test_accepts_https_runtime_manifest(self):
        result, staged = self._run(
            "installation_method=preconfigured\n"
            "wifi_ssid=integration-net\n"
            "runtime_manifest_url=https://updates.example/ota.manifest\n"
        )
        self.assertEqual(result, 0)
        self.assertIn("runtime_manifest_url=https://updates.example/ota.manifest", staged)

    def test_rejects_plaintext_runtime_manifest(self):
        result, staged = self._run(
            "installation_method=serial\n"
            "runtime_manifest_url=http://updates.example/ota.manifest\n"
        )
        self.assertIn("runtime_manifest_url must be an HTTPS URL", result)
        self.assertIsNone(staged)

    def test_rejects_oversized_runtime_manifest(self):
        result, staged = self._run(
            "installation_method=serial\n"
            f"runtime_manifest_url=https://example/{'x' * 400}\n"
        )
        self.assertIn("runtime_manifest_url exceeds 383 UTF-8 bytes", result)
        self.assertIsNone(staged)


if __name__ == "__main__":
    unittest.main()
