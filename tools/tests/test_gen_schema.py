"""Exercise schema reuse with a synthetic TPK reader and no game data."""

import contextlib
import io
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from typetrees import gen_schema  # noqa: E402


class SchemaTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.bundle = self.root / "resources" / "lzma.tpk"
        self.bundle.parent.mkdir()
        self.bundle.write_bytes(b"one")
        self.parser = self.root / "reader.py"
        self.parser.write_bytes(b"parser")
        self.script = self.root / "generator"
        self.script.write_bytes(b"generator")
        reader = mock.Mock()
        self.parse = reader.TpkFile.parse
        tree = self.parse.return_value.GetDataBlob.return_value
        tree.CommonString.BuildMap.return_value = {}
        tree.ClassInformation = {}
        for patch in (mock.patch.dict(sys.modules, {"tpk_ar": reader, "tpk_ar.enums": mock.Mock()}),
                      mock.patch.object(gen_schema, "package_files", return_value=self.root),
                      mock.patch.object(gen_schema, "__file__", str(self.script))):
            patch.start()
            self.addCleanup(patch.stop)

    def generate(self, *args):
        self.parse.reset_mock()
        with contextlib.redirect_stdout(io.StringIO()):
            gen_schema.main(["--out", str(self.root), *args])
        return self.parse.call_count

    def test_reuse_and_repair_are_per_version(self):
        a, b = "6000.0.60f1", "6000.0.51f1"
        first, second = (self.root / (v + ".bin") for v in (a, b))
        self.assertEqual(self.generate(a, b), 1)
        self.assertIn(a.encode(), first.read_bytes())
        original = second.read_bytes()
        self.assertIn(b.encode(), original)
        os.utime(first, (100, 100))
        self.assertEqual(self.generate(b, a), 0)
        second.write_bytes(b"!" + original[1:])
        self.assertEqual(self.generate(a, b), 1)
        self.assertEqual(second.read_bytes(), original)
        self.assertEqual(first.stat().st_mtime, 100)
        second.unlink()
        self.assertEqual(self.generate(b), 1)
        self.assertEqual(second.read_bytes(), original)
        second.with_suffix(".bin.stamp").write_bytes(b"partial")
        self.assertEqual(self.generate(b), 1)
        self.assertEqual(self.generate(b), 0)

    def test_input_changes_and_custom_source_name(self):
        v = "6000.0.60f1"
        self.assertEqual(self.generate(v), 1)
        for path in (self.bundle, self.script, self.parser):
            path.write_bytes(path.read_bytes().upper())
            self.assertEqual(self.generate(v), 1)
        custom = self.root / "custom.tpk"
        custom.write_bytes(self.bundle.read_bytes())
        args = [v, "--tpk", str(custom)]
        self.assertEqual(self.generate(*args), 1)
        self.assertIn(b"custom.tpk", (self.root / (v + ".bin")).read_bytes())
        self.assertEqual(self.generate(*args), 0)
        custom.write_bytes(b"two")
        self.assertEqual(self.generate(*args), 1)
        self.assertEqual(self.parse.call_args.args[0].getvalue(), b"two")
