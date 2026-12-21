"""Exercise the host entry point with synthetic nested portable leaves."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CMAKE = ROOT / ".venv/bin/cmake"
NINJA = ROOT / ".venv/bin/ninja"


class NestedComponentTest(unittest.TestCase):
    def test_nested_leaves_resolve_local_sources_includes_and_dependencies(self):
        (ROOT / "build").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fw058-nested-", dir=ROOT / "build") as directory:
            tree = Path(directory)
            for name in (
                "host/CMakeLists.txt",
                "host/cmake/portable.cmake",
                "components/gate_smoke/gate_smoke.cpp",
                "components/gate_smoke/gate_smoke.hpp",
            ):
                target = tree / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / name, target)

            files = {
                "components/transport/leaf/CMakeLists.txt":
                    "mikrobi_component(NAME nested_transport SOURCES transport.cpp DEPENDS nested_state)\n",
                "components/transport/leaf/transport.cpp":
                    '#include "state.hpp"\nint send_sample() { return sample; }\n',
                "components/session/leaf/CMakeLists.txt":
                    "mikrobi_component(NAME nested_state SOURCES DEPENDS)\n",
                "components/session/leaf/include/state.hpp": "inline constexpr int sample = 42;\n",
                # Sorts before its dependency, so registration order must not matter.
                "components/audio/leaf/CMakeLists.txt":
                    "mikrobi_component(NAME nested_audio SOURCES audio.cpp DEPENDS nested_transport)\n",
                "components/audio/leaf/audio.cpp":
                    '#include "state.hpp"\nint capture_sample() { return sample; }\n',
                "components/portable_sources.txt":
                    "components/audio/leaf/audio.cpp\ncomponents/gate_smoke/gate_smoke.cpp\n"
                    "components/transport/leaf/transport.cpp\n",
            }
            for name, content in files.items():
                target = tree / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content, encoding="utf-8")

            build = tree / "build"
            commands = (
                [CMAKE, "-S", tree / "host", "-B", build, "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={NINJA}", "-DBUILD_TESTING=OFF"],
                [CMAKE, "--build", build, "--target", "nested_audio"],
            )
            for command in commands:
                result = subprocess.run(command, capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
