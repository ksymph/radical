"""Exercise the production timing hooks with a tiny Ninja build and a private compiler cache."""

import csv
import shutil
import subprocess
import tempfile
import time
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "build_times.cmake"


@unittest.skipUnless(all(shutil.which(tool) for tool in ("cmake", "ninja", "ccache")), "needs CMake, Ninja and ccache")
class BuildTimesTest(unittest.TestCase):
    def test_invocation_boundaries(self):
        with tempfile.TemporaryDirectory(prefix="radical-times-") as tmp:
            root = Path(tmp)
            build = root / "build"
            times = build / "times.tsv"
            main = root / "main.c"
            main.write_text("int main(void) { return 0; }\n")
            (root / "helper").mkdir()
            (root / "helper/other.c").write_text("int main(void) { return 1; }\n")
            (root / "helper/CMakeLists.txt").write_text("add_executable(other other.c)\n")
            project = root / "CMakeLists.txt"
            project.write_text(f"""\
cmake_minimum_required(VERSION 3.20)
project(timing C)
set(RADICAL_BUILD_TIMES_FILE "${{CMAKE_BINARY_DIR}}/times.tsv")
set(RADICAL_CCACHE_USED ON)
set(CMAKE_C_COMPILER_LAUNCHER ccache "cache_dir=${{CMAKE_BINARY_DIR}}/cache" "stats_log=${{CMAKE_BINARY_DIR}}/ccache-stats.log")
add_executable(radical main.c)
add_subdirectory(helper)
include("{SCRIPT.as_posix()}")
""")

            def run(*args):
                result = subprocess.run(args, cwd=root, capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            def rows():
                with times.open() as f:
                    return list(csv.DictReader(f, delimiter="\t"))

            def counts():
                return [(r["target"], r["compiles"], r["ccache_hits"], r["ccache_misses"]) for r in rows()]

            run("cmake", "-G", "Ninja", "-B", build)
            run("cmake", "--build", build, "--target", "radical")
            main.touch()
            run("cmake", "--build", build, "--target", "radical")
            run("cmake", "--build", build)
            run("cmake", "--build", build)  # no-op
            self.assertEqual(counts(), [("radical", "1", "0", "1"), ("radical", "1", "1", "0"),
                                        ("all", "1", "0", "1")])

            # Only main.c changes. Both reports must cover that one compile and include the regeneration.
            run("ninja", "-C", build, "-t", "recompact")
            (build / "ccache-stats.log").unlink()
            with project.open("a") as f:
                f.write('execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1)\n')
            main.touch()
            run("cmake", "--build", build)
            self.assertEqual(counts()[3:], [("radical", "1", "1", "0"), ("all", "1", "1", "0")])
            for row in rows()[3:]:
                self.assertGreaterEqual(float(row["seconds"]), 1)

            # Replacing Ninja's log must not replay earlier cache results or the regeneration time.
            (build / ".ninja_log").unlink()
            start = time.monotonic()
            run("cmake", "--build", build)
            elapsed = time.monotonic() - start
            self.assertEqual(counts()[-1], ("all", "2", "2", "0"))
            self.assertLessEqual(float(rows()[-1]["seconds"]), elapsed + 1)  # older CMake has second precision

            times.unlink()
            times.mkdir()  # a broken log destination must not break linking
            main.touch()
            run("cmake", "--build", build)
