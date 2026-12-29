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
    def test_log_ranges(self):
        with tempfile.TemporaryDirectory(prefix="radical-times-") as tmp:
            root = Path(tmp)
            times = root / "times.tsv"
            log = root / ".ninja_log"
            stats = root / "ccache-stats.log"
            stats.write_text("cache_miss\n")
            log.write_text("0\t29000\t1\tbuild.ninja\tdeadbeef\n")

            def report(target):
                subprocess.run(["cmake", f"-DTIMES={times}", f"-DBUILD_DIR={root}", "-DCCACHE=ON",
                                f"-DTARGET={target}", "-P", SCRIPT], check=True, timeout=30)

            start = time.monotonic()
            report("start")
            marker = "0\t10\t0\tCMakeFiles/radical_build_start\t123\n"
            with log.open("a") as f:
                f.write(marker)
            report("all")  # stamp only, after an earlier explicit radical build
            self.assertFalse(times.exists())
            with log.open("a") as f:
                f.write("10\t20\t1\ta.o\tabc\n")
            report("radical")
            with times.open() as f:
                row = next(csv.DictReader(f, delimiter="\t"))
            self.assertLessEqual(float(row["seconds"]), time.monotonic() - start + 1)
            stats.write_text("")  # shortened during this invocation
            report("radical")
            with log.open("a") as f:
                f.write(marker)  # a second invocation failed to write its state
            stats.write_text("cache_miss\n")
            report("radical")
            log.write_text("")  # no marker
            report("radical")
            self.assertEqual(len(times.read_text().splitlines()), 2)

    def test_invocation_boundaries(self):
        with tempfile.TemporaryDirectory(prefix="radical-times-") as tmp:
            root = Path(tmp)
            build = root / "build"
            times = build / "times.tsv"
            main = root / "main.c"
            main.write_text("int main(void) { return 0; }\n")
            (root / "helper").mkdir()
            (root / "helper/other.c").write_text("int main(void) { return 1; }\n")
            (root / "helper/CMakeLists.txt").write_text("add_library(other OBJECT other.c)\n")
            (root / "excluded.c").write_text("#error excluded from all\n")
            project = root / "CMakeLists.txt"
            project.write_text(f"""\
cmake_minimum_required(VERSION 3.20)
project(timing C)
set(RADICAL_BUILD_TIMES_FILE "${{CMAKE_BINARY_DIR}}/times.tsv")
set(RADICAL_CCACHE_USED ON)
set(CMAKE_C_COMPILER_LAUNCHER ccache "cache_dir=${{CMAKE_BINARY_DIR}}/cache" "stats_log=${{CMAKE_BINARY_DIR}}/ccache-stats.log")
add_executable(radical main.c)
add_executable(excluded EXCLUDE_FROM_ALL excluded.c)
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

            # Regenerate before compiling. Both reports must cover just the one changed source.
            run("ninja", "-C", build, "-t", "recompact")
            (build / "ccache-stats.log").unlink()
            project.touch()
            main.touch()
            run("cmake", "--build", build)
            self.assertEqual(counts()[3:], [("radical", "1", "1", "0"), ("all", "1", "1", "0")])
            self.assertIn("\tbuild.ninja\t", (build / ".ninja_log").read_text())

            # Replacing Ninja's log must not replay earlier cache results or the regeneration time.
            (build / ".ninja_log").unlink()
            start = time.monotonic()
            run("cmake", "--build", build)
            elapsed = time.monotonic() - start
            self.assertEqual(counts()[-1], ("all", "2", "2", "0"))
            self.assertLessEqual(float(rows()[-1]["seconds"]), elapsed + 1)  # older CMake has second precision

            (root / "helper/other.c").touch()  # no executable needs to relink
            before = len(rows())
            run("cmake", "--build", build)
            self.assertEqual(counts()[before:], [("all", "1", "1", "0")])

            times.unlink()
            times.mkdir()  # a broken log destination must not break linking
            main.touch()
            run("cmake", "--build", build)
            state = build / "build-times.state"
            state.unlink()
            state.mkdir()  # a failed start snapshot must also leave the build usable
            main.touch()
            run("cmake", "--build", build, "--target", "radical")
