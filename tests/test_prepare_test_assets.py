#!/usr/bin/env python3
"""Exercise the unpacker as on a CoreELEC host Python without lzma or zlib."""
import importlib.abc
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest


class NoCompressionModules(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname in ("lzma", "_lzma", "zlib"):
            raise ImportError("unavailable in build Python: " + fullname)


class TestUnpack(unittest.TestCase):
    def test_external_decompressors(self):
        script = Path(__file__).resolve().parents[1] / "tools/prepare-test-assets.py"
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "file").write_bytes(b"test archive content")
            raw = subprocess.check_output(["tar", "-cf", "-", "-C", work, "file"])
            blocker = NoCompressionModules()
            previous = {name: sys.modules.pop(name) for name in ("lzma", "_lzma", "zlib")
                        if name in sys.modules}
            sys.meta_path.insert(0, blocker)
            try:
                unpack = runpy.run_path(str(script))["open_compressed_tar"]
                for program in ("xz", "gzip"):
                    with self.subTest(program=program):
                        archive = root / program
                        archive.write_bytes(subprocess.check_output([program, "-c"], input=raw))
                        with archive.open("rb") as source, unpack(source, program) as tar:
                            self.assertEqual(tar.extractfile("file").read(), b"test archive content")
            finally:
                sys.meta_path.remove(blocker)
                sys.modules.update(previous)


if __name__ == "__main__":
    unittest.main()
