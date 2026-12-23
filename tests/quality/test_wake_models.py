"""The private model file: what it holds, and that it cannot land in a repository."""

import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/wake"))

import embed  # noqa: E402

FAKE = b"\x1c\0\0\0TFL3" + bytes(range(40))  # The mark of a TFLite file, and no model.


class WakeModelsTest(unittest.TestCase):
    def test_every_byte_and_rule_is_in_the_source(self):
        text = embed.source([(FAKE, 0.75, 4), (FAKE[:20], 0.5, 1)])
        first, second = re.findall(r"model_\d\[\]\{\n(.*?)\n\};", text, re.DOTALL)
        self.assertEqual(bytes(int(byte, 16) for byte in re.findall("0x..", first)), FAKE)
        self.assertEqual(bytes(int(byte, 16) for byte in re.findall("0x..", second)), FAKE[:20])
        self.assertIn("{model_0, sizeof model_0, {0.75F, 4}}", text)
        self.assertIn("{model_1, sizeof model_1, {0.5F, 1}}", text)
        self.assertIn("table{models, 2}", text)

    def test_bad_input_is_refused(self):
        for models in ([], [(FAKE, 0.5, 1)] * 3, [(b"no model", 0.5, 1)], [(FAKE, 1.0, 1)],
                       [(FAKE, float("nan"), 1)], [(FAKE, 0.5, 0)], [(FAKE, 0.5, 17)]):
            with self.subTest(models=models), self.assertRaises(ValueError):
                embed.source(models)

    def test_the_output_stays_outside_repositories(self):
        with tempfile.TemporaryDirectory() as temp:
            model = Path(temp) / "model"
            model.write_bytes(FAKE)
            out = Path(temp) / "models.cpp"
            embed.main(out, model, "0.5", "2")
            self.assertEqual(out.stat().st_mode & 0o777, 0o600)
            for name in ("main/wake/models.cpp", "build/models.cpp"):
                with self.assertRaisesRegex(ValueError, "outside every repository"):
                    embed.main(ROOT / name, model, "0.5", "2")

    def test_this_repository_has_no_model(self):
        self.assertIn("const Table table{};", (ROOT / "main/wake/models.cpp").read_text())


if __name__ == "__main__":
    unittest.main()
