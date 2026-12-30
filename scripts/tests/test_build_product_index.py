import hashlib
import importlib.util
import json
from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
