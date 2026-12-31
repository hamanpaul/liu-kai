import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / "shared/decoder/engine"
SCRIPT = ENGINE / "build_notices.py"
COMMIT = "abc12345" * 5


class NoticeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        self.output = self.work / "assets/THIRD_PARTY_NOTICES.md"

    def build(self, commit=COMMIT, *options):
        return subprocess.run(
            [sys.executable, "-I", "-S", "-B", "-X", "utf8", SCRIPT, "--commit", commit, "--output", self.output, *options],
            cwd=self.work, capture_output=True, encoding="utf-8",
        )

    def test_reproducible_source_links_and_every_pinned_input(self):
        result = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        data = self.output.read_bytes()
        self.assertNotIn(b"\r", data)
        text = data.decode("utf-8")
        self.assertNotIn(str(ROOT), text)
        self.assertIn(f"https://github.com/hamanpaul/liu-kai/tree/{COMMIT}/shared/decoder/engine", text)
        self.assertIn(f"https://github.com/hamanpaul/liu-kai/archive/{COMMIT}.zip", text)
        self.assertIn("build_product_index.py", text)
        pins = json.loads((ENGINE / "public-inputs.json").read_text(encoding="utf-8"))
        self.assertEqual(len(pins), 5)
        for name, pin in pins.items():
            for field in (name, pin["url"], pin["sha256"]):
                self.assertIn(field, text)
        self.assertNotIn("IDS-UCS-Ext-", text)
        result = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.output.read_bytes(), data)

    def test_complete_licenses_and_upstream_notices(self):
        text = runpy.run_path(str(SCRIPT))["notices"](COMMIT)
        readings = (ROOT / "windows/assets/THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
        self.assertTrue(text.startswith(readings))
        unicode_license = readings.split("```text\n")[1].split("```")[0]
        self.assertEqual(hashlib.sha256(unicode_license.encode()).hexdigest(),
                         "e7a93b009565cfce55919a381437ac4db883e9da2126fa28b91d12732bc53d96")
        for name in ("GPL-2.0.txt", "ARPHICPL.TXT"):
            self.assertIn((ENGINE / "licenses" / name).read_bytes(), text.encode())
        for marker in ("GPL-2.0-or-later", "GNU GENERAL PUBLIC LICENSE", "ARPHIC PUBLIC LICENSE",
                       "UNICODE LICENSE V3", "© 2025 Unicode®, Inc.", "kSimplifiedVariant",
                       "Copyright (c) 2014-2017 CJKVI Database", "Based on CHISE IDS Database",
                       "AnimCJK project - Copyright", "Make Me a Hanzi", "Arphic PL UKai"):
            self.assertIn(marker, text)

    def test_only_the_windows_installer_carries_the_wix_notice(self):
        self.assertEqual(self.build().returncode, 0)
        shared = self.output.read_text(encoding="utf-8")
        self.assertNotIn("WiX", shared)
        result = self.build(COMMIT, "--windows-installer")
        self.assertEqual(result.returncode, 0, result.stderr)
        text = self.output.read_text(encoding="utf-8")
        self.assertTrue(text.startswith(shared))
        wix = text.removeprefix(shared)
        license = (ROOT / "windows/native/wix/ui/LICENSE.TXT").read_text(encoding="utf-8")
        for marker in (license.rstrip(), "Copyright (c) .NET Foundation and contributors. All rights reserved.",
                       "https://github.com/wixtoolset/wix/tree/v6.0.2",
                       f"https://github.com/hamanpaul/liu-kai/tree/{COMMIT}/windows/native/wix"):
            self.assertIn(marker, wix)
        script = (ROOT / "windows/native/build-fresh-release.ps1").read_text(encoding="utf-8")
        self.assertIn('build_notices.py" --windows-installer --commit', script)

    def test_short_or_invalid_commit_writes_nothing(self):
        for commit in (COMMIT[:7], COMMIT.upper(), COMMIT + "\n", "g" * 40):
            with self.subTest(commit=commit):
                self.assertNotEqual(self.build(commit).returncode, 0)
                self.assertFalse(self.output.exists())

    def test_wix_license_source_is_never_overwritten(self):
        source = ROOT / "windows/native/wix/ui/LICENSE.TXT"
        before = source.read_bytes()
        self.output = source
        try:
            self.assertNotEqual(self.build(COMMIT, "--windows-installer").returncode, 0)
            self.assertEqual(source.read_bytes(), before)
        finally:
            source.write_bytes(before)

    def test_tampered_license_is_rejected(self):
        source = self.work / "truncated.txt"
        source.write_bytes(b"GNU GENERAL PUBLIC LICENSE")
        with self.assertRaisesRegex(ValueError, "license SHA-256 mismatch"):
            runpy.run_path(str(SCRIPT))["license_text"](source, "0" * 64)


if __name__ == "__main__":
    unittest.main()
