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

import tidy_cache
from inventory import ROOT
from source import TOOL_BIN, run_each

CLEAN = '#include "unit.hpp"\nint *read(int *value) { return value && VALUE(value) ? value : NONE; }\n'
HEADER = "#define NONE 0\n#define VALUE(pointer) (*(pointer))\n"


class TidyCacheTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.source, self.header, self.tool = (self.root / name for name in ("unit.cpp", "unit.hpp", "analyzer"))
        self.source.write_text(CLEAN)
        self.header.write_text(HEADER)
        self.tool.write_text("version 1")

    def lint(self, *flags, **environment):
        """Return how often the analyzer really ran, or raise its failure."""
        runs, real = [], subprocess.run

        def spy(command, **options):
            runs.append(command)
            return real(command, **options)

        command = [TOOL_BIN / "clang-tidy", f"--config-file={ROOT / '.clang-tidy'}", "--warnings-as-errors=*",
                   self.source, "--", "-std=c++17", *flags]
        job = command, self.root, command, self.source, sorted(self.root.glob("*.?pp")), (self.tool,)
        values = {"MIKROBI_TIDY_CACHE": str(self.root / "store"), "CI": "", "GITHUB_ACTIONS": "", **environment}
        for reader in (tidy_cache.file_bytes, tidy_cache.file_digest):
            reader.cache_clear()
        with patch.dict(os.environ, values), patch("subprocess.run", spy), redirect_stdout(io.StringIO()):
            run_each([job])
        return len(runs)

    def assert_always_fails(self):
        for _ in range(2):
            with self.assertRaises(subprocess.CalledProcessError):
                self.lint()

    def test_only_an_unchanged_clean_input_is_skipped(self):
        self.assertEqual([self.lint(), self.lint()], [1, 0])
        self.assertEqual(self.lint("-DOTHER=1"), 1)
        self.header.write_text(HEADER + "// comment\n")
        self.assertEqual(self.lint(), 1)
        self.tool.write_text("version 2")
        self.assertEqual([self.lint(), self.lint()], [1, 0])

    def test_defects_after_a_remembered_pass_still_fail(self):
        self.assertEqual(self.lint(), 1)
        # The first change preprocesses to the same text as the clean input.
        self.source.write_text(CLEAN.replace("NONE", "0"))
        self.assert_always_fails()
        self.source.write_text(CLEAN)
        self.header.write_text(HEADER.replace("(*(pointer))", "(*(pointer = nullptr, pointer))"))
        self.assert_always_fails()

    def test_an_inactive_branch_only_the_analyzer_takes_is_an_input(self):
        guard = "#if __clang_major__ >= 21\n#include <branch.hpp>\n#endif\n"
        branch = self.root / "branch.hpp"
        branch.write_text("inline int other() { return 0; }\n")
        self.source.write_text(CLEAN + guard)
        self.assertEqual([self.lint("-I.", f"-I{self.root}"), self.lint("-I.", f"-I{self.root}")], [1, 0])
        branch.write_text("inline int other() { return missing; }\n")
        with self.assertRaises(subprocess.CalledProcessError):
            self.lint("-I.", f"-I{self.root}")

    def test_unfollowable_includes_and_ci_are_never_cached(self):
        off = {"CI": "true"}, {"GITHUB_ACTIONS": "true"}, {"MIKROBI_TIDY_CACHE": ""}
        for _ in range(2):
            self.assertEqual([self.lint(**switch) for switch in off], [1, 1, 1])
        self.assertEqual([self.lint(), self.lint()], [1, 0])
        self.assertEqual([self.lint(**switch) for switch in off], [1, 1, 1])
        for use in ("#include PART\n", "#if __has_include(PART)\n#endif\n"):
            self.source.write_text(f'#define PART "unit.hpp"\n{use}int value();\n')
            self.assertEqual([self.lint(), self.lint()], [1, 1])


if __name__ == "__main__":
    unittest.main()
