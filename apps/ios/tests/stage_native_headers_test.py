import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    "stage_native_headers", Path(__file__).parents[1] / "scripts/stage_native_headers.py")
headers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(headers)


class StageNativeHeadersTest(unittest.TestCase):
    def test_resolved_headers_noop_and_upgrade(self):
        with tempfile.TemporaryDirectory(prefix="crossdesk-ios-headers-") as directory:
            root = Path(directory)
            source = root / "package with spaces/include/nlohmann"
            source.mkdir(parents=True)
            (source / "json.hpp").write_text("// v1\n")
            (source / "obsolete.hpp").write_text("// removed in v2\n")
            info = f"\x1b[31m    -> {source.parent} -> package(nlohmann_json)\x1b[0m\n"
            target = root / "exported"
            headers.stage(info, target)
            original = (target / "nlohmann/json.hpp").stat().st_mtime_ns
            headers.stage(info, target)
            self.assertEqual((target / "nlohmann/json.hpp").stat().st_mtime_ns, original)
            (source / "json.hpp").write_text("// v2\n")
            (source / "obsolete.hpp").unlink()
            headers.stage(info, target)
            self.assertEqual((target / "nlohmann/json.hpp").read_text(), "// v2\n")
            self.assertFalse((target / "nlohmann/obsolete.hpp").exists())
            with self.assertRaises(ValueError):
                headers.stage("    -> /missing/include -> package(nlohmann_json)", target)


if __name__ == "__main__":
    unittest.main()
