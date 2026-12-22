"""The local clang-tidy cache may only skip an input that already passed unchanged."""
import io
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).parents[2] / "tools/gates"))

from inventory import ROOT
from source import TOOL_BIN, Compile, run_each

CLEAN = '#include "unit.hpp"\nint read(const int *value) { return value ? VALUE(value) : 0; }\n'
BROKEN = '#include "unit.hpp"\nint read(const int *value) { return value ? 0 : VALUE(value); }\n'


class TidyCacheTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.store = self.root / "store"
        self.source, self.header = self.root / "unit.cpp", self.root / "unit.hpp"
        self.source.write_text(CLEAN)
        self.header.write_text("#define VALUE(pointer) (*(pointer))\n")

    def lint(self, *flags, store=True):
        """Return how often the analyzer really ran, or raise its failure."""
        runs, real = [], subprocess.run

        def spy(command, **options):
            runs.append(Path(command[0]).name)
            return real(command, **options)

        unit = Compile(self.source, self.root, [os.environ.get("CXX", "clang++"), "-std=c++17", *flags, "-c", str(self.source)])
        command = [TOOL_BIN / "clang-tidy", f"--config-file={ROOT / '.clang-tidy'}", "--warnings-as-errors=*",
                   self.source, "--", "-std=c++17", *flags]
        value = {"MIKROBI_TIDY_CACHE": str(self.store) if store else ""}
        with patch.dict(os.environ, value), patch("subprocess.run", spy), redirect_stdout(io.StringIO()):
            run_each([(command, self.root, unit)])
        return runs.count("clang-tidy")

    def test_only_an_unchanged_clean_input_is_skipped(self):
        self.assertEqual([self.lint(), self.lint()], [1, 0])
        self.assertEqual(self.lint("-DOTHER=1"), 1)
        self.header.write_text("// comment\n#define VALUE(pointer) (*(pointer))\n")
        self.assertEqual(self.lint(), 1)

    def test_a_defect_in_source_or_header_fails_every_time(self):
        self.assertEqual(self.lint(), 1)
        self.source.write_text(BROKEN)
        for _ in range(2):
            with self.assertRaises(subprocess.CalledProcessError):
                self.lint()
        self.source.write_text(CLEAN)
        self.header.write_text("#define VALUE(pointer) (*(pointer = nullptr, pointer))\n")
        for _ in range(2):
            with self.assertRaises(subprocess.CalledProcessError):
                self.lint()

    def test_without_the_variable_everything_is_analyzed(self):
        self.assertEqual([self.lint(store=False), self.lint(store=False)], [1, 1])
        self.assertFalse(self.store.exists())


if __name__ == "__main__":
    unittest.main()
