import hashlib
import importlib.util
import json
import shutil
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import URLError


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"


class ProductIndexTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        self.cache = self.work / "cache"
        self.output = self.work / "dictionary.a2"
        self.payload = b"pinned public input"
        self.pins = self.work / "public-inputs.json"
        self.pins.write_text(json.dumps({"ids.txt": {
            "url": "https://example.invalid/ids.txt",
            "sha256": hashlib.sha256(self.payload).hexdigest(),
        }}), encoding="utf-8")
        spec = importlib.util.spec_from_file_location("build_product_index", ENGINE / "build_product_index.py")
        self.builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.builder)
        self.builder.PUBLIC_INPUTS = self.pins

    def assert_clean(self):
        self.assertEqual(set(self.work.iterdir()), {self.cache, self.pins})
        self.assertEqual(list(self.cache.iterdir()), [])

    def test_download_sha256_mismatch(self):
        with patch.object(self.builder, "download", return_value=b"wrong input"):
            with self.assertRaisesRegex(ValueError, r"download.*ids.txt.*SHA-256"):
                self.builder.build_product(self.cache, self.output)
        self.assert_clean()

    def test_download_failure(self):
        with patch.object(self.builder, "urlopen", side_effect=URLError("connection refused")):
            with self.assertRaisesRegex(ValueError, r"download.*ids.txt.*connection refused"):
                self.builder.build_product(self.cache, self.output)
        self.assert_clean()

    def test_corrupt_cache_fails_without_download(self):
        self.cache.mkdir()
        cached = self.cache / "ids.txt"
        cached.write_bytes(b"corrupt cache")
        with patch.object(self.builder, "download") as download:
            with self.assertRaisesRegex(ValueError, r"cache.*ids.txt.*SHA-256"):
                self.builder.build_product(self.cache, self.output)
        download.assert_not_called()
        self.assertEqual(cached.read_bytes(), b"corrupt cache")
        self.assertEqual(set(self.work.iterdir()), {self.cache, self.pins})

    def test_verified_cache_is_reused_without_download(self):
        self.cache.mkdir()
        pin = json.loads(self.pins.read_text(encoding="utf-8"))["ids.txt"]
        with patch.object(self.builder, "download", return_value=self.payload) as download:
            self.assertEqual(self.builder.cached_input(self.cache, "ids.txt", pin), self.payload)
            self.assertEqual(self.builder.cached_input(self.cache, "ids.txt", pin), self.payload)
        download.assert_called_once_with(pin["url"])
        self.assertEqual(list(self.cache.iterdir()), [self.cache / "ids.txt"])

    def test_base_cannot_replace_the_overflow_image(self):
        with self.assertRaisesRegex(ValueError, "overflow.a2"):
            self.builder.build_product(self.cache, self.work / "overflow.a2")


class RuleReportCheckTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        spec = importlib.util.spec_from_file_location("build_product_index", ENGINE / "build_product_index.py")
        self.builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.builder)
        self.out = self.work / "out"
        self.out.mkdir()
        (self.out / "rows.tsv").write_text("section\tcode\ttext\nTRADITIONAL\ta\t甲\n", encoding="utf-8")
        (self.out / "sources.tsv").write_text(
            "section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n"
            "TRADITIONAL\ta\t甲\tTRADITIONAL\t甲\tprimary\tnative\tbaseline.root\n", encoding="utf-8")
        self.report = self.work / "rule-report.tsv"
        self.builder.RULE_REPORT = self.report
        self.exclude = (ENGINE / "data/exclude.tsv").read_bytes()

    def test_missing_or_stale_report_fails_and_is_not_rewritten(self):
        with self.assertRaisesRegex(ValueError, "--update-report"):
            self.builder.check_report(self.out, False)
        self.assertFalse(self.report.exists())
        self.report.write_bytes(b"stale")
        with self.assertRaisesRegex(ValueError, "過期"):
            self.builder.check_report(self.out, False)
        self.assertEqual(self.report.read_bytes(), b"stale")

    def test_update_report_rewrites_then_check_passes(self):
        self.report.write_bytes(b"stale")
        self.builder.check_report(self.out, True)
        self.assertNotEqual(self.report.read_bytes(), b"stale")
        self.builder.check_report(self.out, False)

    def test_crlf_report_is_not_stale(self):
        self.builder.check_report(self.out, True)
        self.report.write_bytes(self.report.read_bytes().replace(b"\n", b"\r\n"))
        self.builder.check_report(self.out, False)

    def test_different_content_is_still_stale_with_crlf(self):
        self.builder.check_report(self.out, True)
        self.report.write_bytes(self.report.read_bytes().replace(b"\n", b"\r\n").replace("甲".encode(), "乙".encode()))
        with self.assertRaisesRegex(ValueError, "過期"):
            self.builder.check_report(self.out, False)

    def test_stale_report_blocks_a2_output(self):
        def fake_run(command, **kwargs):
            name = Path(str(command[0])).name
            if name.startswith("gen"):
                shutil.copyfile(self.out / "rows.tsv", kwargs["cwd"] / "out/rows.tsv")
                shutil.copyfile(self.out / "sources.tsv", kwargs["cwd"] / "out/sources.tsv")
            return None

        pins = self.work / "public-inputs.json"
        pins.write_text("{}", encoding="utf-8")
        self.builder.PUBLIC_INPUTS = pins
        self.report.write_bytes(b"stale")
        output = self.work / "dictionary.a2"
        with patch.object(self.builder, "build", return_value=[Path("gen")]), \
                patch.object(self.builder.subprocess, "run", side_effect=fake_run):
            with self.assertRaisesRegex(ValueError, "未寫出 a2"):
                self.builder.build_product(self.work / "cache", output)
        self.assertFalse(output.exists())
        self.assertFalse((self.work / "overflow.a2").exists())


class ProductCompilerTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        spec = importlib.util.spec_from_file_location("compile_index", ENGINE.parent / "compile_index.py")
        self.compiler = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.compiler)

    def compile(self, *arguments):
        with patch.object(sys, "argv", ["compile_index.py", *map(str, arguments)]):
            self.compiler.main()

    def test_overflow_wide_order_and_offsets(self):
        sections = {name: [] for name in self.compiler.MODES}
        count = 131071
        rows = sections["TRADITIONAL"]
        rows.extend((self.compiler.key("xy"), 0x30000 - i, 0, i, 2) for i in range(count))
        image = self.compiler.encode_overflow(sections)
        self.assertEqual(struct.unpack_from("<8s4I", image), (b"LKAI0002", 0x80000000 | count, 0, 0, 0))
        reverse = 32 + 8 * count
        buckets = reverse + 4 * count
        self.assertEqual(struct.unpack_from("<I", image, reverse)[0], count - 1)
        self.assertEqual(struct.unpack_from("<I", image, buckets + 4 * 1024)[0], count)
        self.assertEqual(len(image), buckets + 4 * 1025 + 2 * ((count + 31) // 32 + 1))
        self.assertEqual(self.compiler.source_rows(image, overflow=True), sections)
        with self.assertRaisesRegex(ValueError, "too many rows"):
            self.compiler.encode(sections)
        rows.append((self.compiler.key("z"), ord("字"), 0, count, 1))
        with self.assertRaisesRegex(ValueError, "too many rows"):
            self.compiler.encode_overflow(sections)

    def test_package_verified_pair_and_reject_corrupt_overflow(self):
        tsv = self.work / "table.tsv"
        base = self.work / "base.a2"
        extra = self.work / "extra.a2"
        output = self.work / "dictionary.a2"
        overflow = self.work / "overflow.a2"
        report = self.work / "report.txt"
        header = "section\tcode\ttext\tfreq\torder\n"
        tsv.write_text(header + "TRADITIONAL\ta\t甲\t5\t0\n", encoding="utf-8")
        self.compile(tsv, base)
        tsv.write_text(header + "TRADITIONAL\ta\t乙\t0\t0\n", encoding="utf-8")
        self.compile("overflow", tsv, extra)
        self.assertEqual(struct.unpack_from("<8sI", base.read_bytes()), (b"LKAI0001", 1))
        self.assertEqual(struct.unpack_from("<8sI", extra.read_bytes()), (b"LKAI0002", 0x80000001))
        self.compiler.BASE_SHA256 = hashlib.sha256(base.read_bytes()).hexdigest()
        self.compiler.OVERFLOW_SHA256 = hashlib.sha256(extra.read_bytes()).hexdigest()
        self.compile("product", base, self.work / "standalone.a2")
        self.assertFalse(overflow.exists())
        with self.assertRaisesRegex(ValueError, "unapproved overflow"):
            self.compile("product", base, output, "--overflow", base, "--report", report)
        self.assertFalse(any(path.exists() for path in (output, overflow, report)))
        self.compile("product", base, output, "--overflow", extra, "--report", report)
        self.assertEqual(output.read_bytes(), base.read_bytes())
        self.assertEqual(overflow.read_bytes(), extra.read_bytes())
        for pin in (self.compiler.BASE_SHA256, self.compiler.OVERFLOW_SHA256):
            self.assertIn(pin[:16], report.read_text(encoding="utf-8"))

    def test_report_cannot_overwrite_either_overflow_file(self):
        base = self.work / "base.a2"
        output = self.work / "dictionary.a2"
        extra = self.work / "extra.a2"
        for report in (extra, self.work / "overflow.a2"):
            with self.subTest(report=report), patch("sys.stderr"), self.assertRaises(SystemExit):
                self.compile("product", base, output, "--overflow", extra, "--report", report)


if __name__ == "__main__":
    unittest.main()
