"""Shared execution, candidate publication, and integration checkpoints."""
import concurrent.futures as cf
import io
import json
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from contextlib import redirect_stderr
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "gate"))
import batch
import gate


class InputKeyTest(unittest.TestCase):
    def test_generator_change_invalidates_only_builds_with_retained_schemas(self):
        runtimes = {"retained": {"schemas": "work/schemas"}, "shared": {}}
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            gate.git(repo, "init")
            generator = repo / "tools/typetrees/gen_schema.py"
            generator.parent.mkdir(parents=True)

            def keys(source):
                generator.write_bytes(source)
                gate.git(repo, "add", "-A")
                tree = gate.git(repo, "write-tree")
                return {g: gate.subtree_key(repo, tree, gate.game_assembly_inputs(runtimes[g]))
                        for g in runtimes}

            before, after = keys(b"original"), keys(b"changed")
            self.assertNotEqual(before["retained"], after["retained"])
            self.assertEqual(before["shared"], after["shared"])

    def test_tool_and_gameassembly_dependencies(self):
        # Use real Git trees so the test covers nested inputs, absent files and directory object IDs.
        shaders = runpy.run_path(str(gate.REPO / "tools/recovered/precompile_shaders.py"))["SHADER_SOURCE_FILES"]
        tools_only = ("tools/tests/test_gate.py", "runtime/assets/assets.cpp", "CMakeLists.txt",
                      "hosts/vita/game.cmake", "hosts/vita/vita.cmake", "hosts/vita/relpack.cmake", *shaders)
        both = ("tools/recovered/build.py", "runtime/dn2cpp/dn2cpp_vita.cmake", "runtime/core/mutex.h",
                "runtime/core/thread_sema.h", "runtime/core/cond_var.h")
        unrelated = ("docs/gate.md", "runtime/player/player.cpp", "runtime/core/log.h", "hosts/pc/main.cpp")
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            gate.git(repo, "init")

            def keys():
                gate.git(repo, "add", "-A")
                tree = gate.git(repo, "write-tree")
                return (gate.subtree_key(repo, tree, gate.TOOL_TEST_INPUTS),
                        gate.subtree_key(repo, tree, gate.GA_INPUTS))

            for name in (*tools_only, *both, *unrelated):
                path = repo / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"original")
            before = keys()
            for name in (*tools_only, *both, *unrelated):
                with self.subTest(name=name):
                    (repo / name).write_bytes(b"changed")
                    after = keys()
                    self.assertEqual(before[0] != after[0], name not in unrelated)
                    self.assertEqual(before[1] != after[1], name in both)
                    before = after


class BuilderTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        repo = root / "repo"
        (repo / "tools/tests").mkdir(parents=True)
        # A real Ninja build with no compiler. Its output records the configured build type.
        (repo / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(fixture NONE)\nadd_custom_target(radical)\n'
            'if(RADICAL_PHYSICS3D)\nset(suffix "-3d")\nendif()\n'
            'if(RADICAL_NAVMESH)\nstring(APPEND suffix "-nav")\nendif()\n'
            'file(WRITE "${CMAKE_BINARY_DIR}/' + gate.EXE + '" "${CMAKE_BUILD_TYPE}${suffix}")\n')
        (repo / "tools/tests/test_host.py").write_text(
            'import unittest\nfrom pathlib import Path\nclass Test(unittest.TestCase):\n'
            f'    def test_clean(self): self.assertFalse(Path("build/{gate.EXE}").exists())\n')
        gate.git(repo, "init")
        gate.git(repo, "add", "-A")
        gate.git(repo, "-c", "user.name=Gate", "-c", "user.email=gate@example.invalid",
                 "-c", "commit.gpgsign=false", "commit", "-m", "fixture")
        self.commit = gate.git(repo, "rev-parse", "HEAD")
        checkout = patch.object(gate, "REPO", repo)
        checkout.start()
        self.addCleanup(checkout.stop)
        cfg = {"gate": {"cache": str(root / "cache"), "worktrees": str(root / "wt")}}
        self.b = gate.Builder(cfg, SimpleNamespace(build_type="Debug", build_jobs=1), {}, repo)
        self.addCleanup(self.b.leases.release)
        self.b.build_log = root / "build.log"

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "needs CMake and Ninja")
    def test_build_type_switch_and_legacy_cache(self):
        b = self.b
        debug = b.exe(self.commit)
        self.assertEqual(debug.read_text(), "Debug")
        b.args.build_type = "Release"
        release = b.exe(self.commit)
        self.assertEqual(release.read_text(), "Release")
        self.assertEqual(debug.read_text(), "Debug")
        old = gate.subtree_key(gate.REPO, self.commit, gate.EXE_INPUTS, "exe", "Release", b.toolchain())
        self.assertNotEqual(release.parent.name, old[:16])
        (b.src / "build/CMakeCache.txt").unlink()
        self.assertEqual(b.exe(self.commit), release)  # immutable entry needs no build tree
        b.args.build_type = "MinSizeRel"
        self.assertEqual(b.exe(self.commit).read_text(), "MinSizeRel")

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "needs CMake and Ninja")
    def test_physics3d_separates_build_executable_and_run_keys(self):
        b = self.b
        plain = b.exe(self.commit)
        physics = b.exe(self.commit, ("physics3d",))
        both = b.exe(self.commit, ("physics3d", "navmesh"))
        self.assertEqual(both.read_text(), "Debug-3d-nav")
        self.assertEqual(physics.read_text(), "Debug-3d")
        self.assertEqual(plain.read_text(), "Debug")
        self.assertEqual((b.src / "build" / gate.EXE).read_text(), "Debug")
        self.assertEqual(b.exe(self.commit), plain)
        self.assertEqual(b.exe(self.commit, ("physics3d",)), physics)

        def run_key(exe):
            return gate.base_key(gate.base_key_fields(b.exe_keys[str(exe)], {"key": "ga"}, "game", "schemas",
                                                      "pc", "g", {}, {"frames": 1}, b.src))
        self.assertEqual(len({run_key(plain), run_key(physics), run_key(both)}), 3)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "needs CMake and Ninja")
    def test_mismatched_build_is_never_published(self):
        for build_type, physics in (("Release", "OFF"), ("Debug", "ON")):
            actual = {"CMAKE_BUILD_TYPE": build_type, "RADICAL_PHYSICS3D": physics, "RADICAL_NAVMESH": "OFF"}
            with patch.object(gate, "configured_build", return_value=actual):
                with self.assertRaisesRegex(SystemExit, "refusing to cache"):
                    self.b.exe(self.commit)
        self.assertFalse(list((self.b.cache / "radical").glob(f"*/{gate.EXE}")))

    def test_cached_tool_suite_cannot_pick_up_a_previous_host(self):
        b = self.b
        gate.ensure_worktree(gate.REPO, b.src, self.commit)
        (b.src / "build").mkdir(parents=True)
        (b.src / "build" / gate.EXE).write_bytes(b"stale")
        with patch.object(gate, "dn2cpp_pin", return_value="pin"), patch.object(b, "dn2cpp", return_value="unused"):
            result = b.tool_tests(self.commit, b.build_log.parent)
            self.assertEqual(result["status"], "PASS", result)
            self.assertEqual(result["suites"][0]["ran"], 1)
            self.assertTrue(b.tool_tests(self.commit, b.build_log.parent)["cached"])


class QueueTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.cache = gate.RunCache(self.root / "runs", {"gate": {"base_cache": {"verify": 0}}})
        self.started = time.time()

    def job(self, side="candidate", key="abc", same=False):
        return {"side": side, "game": "test", "name": "level", "cache_fields": {"exe": key},
                "cache_key": key, "same_key": same, "out": self.root / (side + key), "route": {"frames": 1}}

    def execute(self, job, **kw):
        return gate.queued_run(job, self.cache, 1, self.started, "stamp", "commit", **kw)

    @staticmethod
    def fresh(job):
        return {"rc": 0, "log_lines": 1, "state": [(0, "hash")], "shots": {}}

    def test_candidate_becomes_next_base_only_for_its_key(self):
        with patch.object(gate, "run_route", side_effect=self.fresh) as run:
            observed = self.execute(self.job())
            base = self.job("base")
            self.assertEqual(self.execute(base), observed)
            self.assertEqual(base["restored"]["side"], "candidate")
            self.assertEqual(base["restored"]["commit"], "commit")
            self.assertTrue((base["out"] / "cached.json").exists())
            self.execute(self.job("base", "different"))
            self.assertEqual(run.call_count, 2)

    def test_identical_sides_cannot_compare_a_sample_to_itself(self):
        with patch.object(gate, "run_route", side_effect=self.fresh) as run:
            self.execute(self.job(same=True))  # candidate wins the race
            self.assertIsNone(self.cache.lookup("test", "abc"))
            self.execute(self.job("base"))
            self.execute(self.job(same=True))
            self.assertEqual(run.call_count, 3)

    def test_verification_replay_and_prior_candidate_are_fresh(self):
        with patch.object(gate, "run_route", side_effect=self.fresh) as run:
            self.execute(self.job())
            self.execute(self.job("base"), force=True)
            self.execute(self.job("candidate"), force=True)
            self.execute(self.job("run1"))
            self.started = time.time() + 1
            self.execute(self.job())
            self.assertEqual(run.call_count, 5)

    def test_incomplete_or_failed_samples_do_not_seed(self):
        for missing in ({"state": []}, {"log_lines": 0}, {"rc": 1}):
            with patch.object(gate, "run_route", return_value={**self.fresh(None), **missing}):
                self.execute(self.job())
            self.assertIsNone(self.cache.lookup("test", "abc"))

    def test_port_checker_must_pass_before_caching(self):
        job = self.job()
        job["ga"] = {"kept": self.root}
        job["route"]["check"] = "check.py"
        job["out"].mkdir()
        checker = self.root / "check.py"
        checker.write_text('import sys\nfrom pathlib import Path\n'
                           'assert sys.argv[1:] == ["--check", str(Path.cwd() / "work")]\n'
                           'assert Path("work/combat").is_file()\n')
        with patch.object(gate, "run_route", side_effect=self.fresh):
            self.assertNotEqual(self.execute(job)["rc"], 0)
            self.assertIsNone(self.cache.lookup("test", "abc"))
            (job["out"] / "work").mkdir()
            (job["out"] / "work/combat").touch()
            self.assertEqual(self.execute(job)["rc"], 0)
            self.assertIsNotNone(self.cache.lookup("test", "abc"))

    def test_offline_package_and_bounded_silent_replay(self):
        route = {"frames": 42, "input": "scripts/input.txt", "calls": "scripts/calls.txt"}
        calls = self.root / route["calls"]
        calls.parent.mkdir(parents=True)
        calls.touch()
        package = self.root / "package"
        job = dict(self.job(), route=route, exe="radical.exe", install=self.root / "game",
                   ga={"dir": package}, port=self.root, route_root=self.root, schemas=self.root / "schemas",
                   env={}, env_prefixes=("RADICAL_", "GAME_"), traces=[])
        with patch.dict(gate.os.environ, RADICAL_AUDIO="device", RADICAL_WINDOW="normal"), \
                patch.object(gate.subprocess, "run", return_value=SimpleNamespace(returncode=0)) as run:
            gate.run_route(job)
        cmd, env = run.call_args.args[0], run.call_args.kwargs["env"]
        self.assertEqual(cmd[cmd.index("--game-assembly") + 1], str(package / "GameAssembly.dll"))
        self.assertNotIn("--il2cpp-data", cmd)
        self.assertEqual(cmd[cmd.index("--frames") + 1], "42")
        self.assertEqual((env["RADICAL_WINDOW"], env["RADICAL_AUDIO"]), ("hidden", "null"))
        self.assertEqual(env["RADICAL_TEST_CALLS"], str(calls))
        self.assertEqual(env["RADICAL_INPUT_SCRIPT"], str(self.root / route["input"]))

    def test_concurrent_miss_runs_once_and_restores_the_waiter(self):
        first, second = self.job(), self.job()
        second["out"] = self.root / "waiter"
        with patch.object(gate, "run_route", side_effect=self.fresh) as run, cf.ThreadPoolExecutor(2) as pool:
            a, b = list(pool.map(self.execute, [first, second]))
            self.assertEqual(a, b)
            self.assertEqual(run.call_count, 1)
            self.assertEqual(sum("restored" in j for j in (first, second)), 1)

    def test_slots_limit_different_keys_and_release_on_exception(self):
        entered = threading.Event()
        with self.assertRaises(RuntimeError):
            with gate.run_slot(self.root, 1, "crash"):
                raise RuntimeError()

        def other():
            with gate.run_slot(self.root, 1, "two"):
                entered.set()

        with cf.ThreadPoolExecutor(1) as pool:
            with gate.run_slot(self.root, 1, "one"):
                future = pool.submit(other)
                self.assertFalse(entered.wait(.2))
            future.result(timeout=3)
            self.assertTrue(entered.is_set())


class BatchTest(unittest.TestCase):
    def test_schemas_and_route_checks_must_be_kept_by_the_build(self):
        for runtime in ({"kind": "prebuilt", "schemas": "schemas", "keep": ["schemas"]},
                        {"kind": "dn2cpp", "keep": ["work"]}):
            entry = {"runtime": runtime, "routes": {"replay": {"check": "tools/check.py"}}}
            with self.assertRaisesRegex(SystemExit, "runtime.keep"):
                gate.validate_registry({"local": entry})

    def test_optional_install_is_opt_in_for_batches_and_explicit_for_list(self):
        reg = {"demo": {"game_install": {"env": "DEMO_GAME"}, "features": ["physics3d", "navmesh"]}}
        with patch.dict(gate.os.environ, DEMO_GAME=""):
            self.assertNotIn("demo", gate.validate_registry(reg.copy()))
            entry = gate.validate_registry(reg.copy(), include_unconfigured=True)["demo"]
            self.assertTrue(gate.install_env_missing(entry))
            self.assertEqual(entry["features"], ("physics3d", "navmesh"))
        with patch.dict(gate.os.environ, DEMO_GAME="game dir"):
            entry = gate.validate_registry(reg)["demo"]
            self.assertEqual(gate.game_install(entry, None), Path("game dir").resolve())

    def test_empty_batch_fails(self):
        with self.assertRaisesRegex(ValueError, "no full routes"):
            batch.run_batch(None, [], {}, {})

    def test_engine_features_are_canonical_and_limited_to_known_switches(self):
        cfg = {"gate": {"games": {"local": {"features": ["navmesh", "physics3d", "navmesh"]}}}}
        reg = gate.validate_registry({**cfg["gate"]["games"], "demo": {}})
        self.assertEqual(reg["local"]["features"], ("physics3d", "navmesh"))
        self.assertEqual(reg["demo"]["features"], ())
        cfg["gate"]["games"]["local"]["features"] = ["unknown"]
        with self.assertRaisesRegex(SystemExit, "features"):
            gate.validate_registry(cfg["gate"]["games"])

    def test_changed_routes_bisect_separately_and_only_after_confirmation(self):
        changed = {("a", "level"): 2, ("b", "level"): 6}
        calls = []

        def check(commit, selected, fresh=False):
            calls.append((commit, selected, fresh))
            return {k for k in selected if k in changed and commit >= changed[k]}

        routes = set(changed) | {("a", "other")}
        self.assertEqual(batch.integrate(list(range(9)), routes, check), {"a/level": 2, "b/level": 6})
        self.assertEqual(calls[:3], [(8, routes, False), (8, set(changed), True), (4, set(changed), False)])
        self.assertTrue(all(("a", "other") not in keys for _, keys, _ in calls[1:]))

    def test_no_bisection_on_pass_or_unstable_diff(self):
        routes = {("a", "r")}
        self.assertEqual(batch.integrate([1, 2], routes, lambda c, r: set()), {})
        with self.assertRaises(ValueError):
            batch.integrate([1, 2], routes, lambda c, r, fresh=False: set() if fresh else r)

    def test_fail_closed_on_missing_duplicate_failed_or_reduced_rows(self):
        row = {"game": "g", "route": "r", "status": "PASS"}
        for rows in ([], [row, row], [dict(row, status="FAIL")], [dict(row, coverage="reduced")]):
            with self.assertRaises(ValueError):
                batch.differences({"rows": rows, "meta": {}}, {("g", "r")})
        with self.assertRaises(ValueError):
            batch.differences({"rows": [row], "meta": {"mismatches": ["bad"]}}, {("g", "r")})
        with self.assertRaisesRegex(ValueError, "failed checks: vita demo"):
            batch.differences({"rows": [row], "meta": {"checks": [
                {"check": "vita", "game": "demo", "status": "FAIL"},
                {"check": "tool tests", "game": "", "status": "PASS"}]}}, {("g", "r")})
        self.assertEqual(batch.differences({"rows": [row], "meta": {"checks": [
            {"check": "vita", "game": "demo", "status": "PASS"}]}}, {("g", "r")}), set())

    def test_only_confirmed_observed_sha_can_be_accepted(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(gate, "main_checkout", return_value=Path(tmp)), \
                patch.object(gate, "git", return_value="newer"):
            path = Path(tmp) / "work/gate-batch/state.json"
            path.parent.mkdir(parents=True)
            batch.save(path, {"verified": "old", "blocked": "changed", "edges": {"a/r": "changed"},
                              "ports": {"a": "pinned"}})
            with gate.FileLock(path.parent / "batch.lock", "integration batch"):
                self.assertEqual(batch.main(["--status"]), 1)
                self.assertEqual(batch.main([]), 2)
            self.assertEqual(batch.main(["--accept", "changed"]), 0)
            self.assertEqual(json.loads(path.read_text()), {"verified": "changed", "ports": {"a": "pinned"}})

    def test_checkpoint_stays_blocked_until_review_or_fix(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(gate, "main_checkout", return_value=Path(tmp)), \
                patch.object(gate, "load_registry", return_value={}), patch.object(gate, "git") as git, \
                patch.object(batch, "run_batch") as run:
            git.side_effect = lambda repo, cmd, arg, *rest: ("b\na" if cmd == "rev-list" else
                                                           "a" if arg.startswith("a^") else "b")
            path = Path(tmp) / "work/gate-batch/state.json"
            self.assertEqual(batch.main(["--init", "a"]), 0)
            run.return_value = {"g/r": "b"}
            self.assertEqual(batch.main([]), 1)
            self.assertEqual(batch.main([]), 1)
            self.assertEqual(run.call_count, 1)
            self.assertEqual(json.loads(path.read_text())["verified"], "a")
            with self.assertRaises(SystemExit):
                batch.main(["--accept", "a"])
            run.side_effect = ValueError("incomplete")
            self.assertEqual(batch.main(["--retry"]), 1)
            with self.assertRaises(SystemExit):
                batch.main(["--accept", "b"])
            run.side_effect = None
            run.return_value = {}
            self.assertEqual(batch.main(["--retry"]), 0)
            self.assertEqual(json.loads(path.read_text())["verified"], "b")

    def test_private_game_fallback_keeps_the_complete_fast_route(self):
        routes = {"long": {"frames": 20, "tier": "fast"}, "short": {"frames": 5, "tier": "fast"},
                  "other": {"frames": 1, "tier": "full"}}
        reg = gate.validate_registry({"private": {"routes": routes}})
        self.assertEqual([n for n, r in reg["private"]["routes"].items() if "smoke" in r["tier"]], ["short"])
        self.assertEqual(routes["short"]["tier"], "fast")


class BatchPortRefTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.port = self.root / "port"
        self.port.mkdir()
        for args in (("init",), ("config", "user.name", "Gate Test"),
                     ("config", "user.email", "gate@example.invalid"),
                     ("-c", "commit.gpgsign=false", "commit", "--allow-empty", "-m", "old"),
                     ("-c", "tag.gpgsign=false", "tag", "-a", "legacy", "-m", "pre-bump"),
                     ("-c", "commit.gpgsign=false", "commit", "--allow-empty", "-m", "new")):
            subprocess.run(["git", *args], cwd=self.port, check=True, capture_output=True)
        self.old = gate.git(self.port, "rev-parse", "legacy^{commit}")
        self.head = gate.git(self.port, "rev-parse", "HEAD")
        cfg = {"gate": {"games": {g: {"routes": {}, "port_path": str(self.port)} for g in ("g", "other")}}}
        self.path = self.root / "work/gate-batch/state.json"
        self.path.parent.mkdir(parents=True)
        self.initial = {"verified": "base", "blocked": "tip", "error": "bad game pack"}
        batch.save(self.path, self.initial)
        real_git = gate.git

        def git(repo, *args):
            if repo == self.port:
                return real_git(repo, *args)
            return "tip\nbase" if args[0] == "rev-list" else "tip"

        for mocked in (patch.object(gate, "main_checkout", return_value=self.root),
                       patch.object(gate.local_config, "load", return_value=cfg),
                       patch.object(gate, "git", side_effect=git)):
            mocked.start()
            self.addCleanup(mocked.stop)
        run = patch.object(batch, "run_batch", return_value={})
        self.run = run.start()
        self.addCleanup(run.stop)

    def result(self):
        state = json.loads(self.path.read_text())
        result = json.loads((Path(state["reports"]) / "result.json").read_text())
        self.assertEqual(state, result)
        return result

    def test_override_resolves_tag_and_records_shas_on_verified_and_blocked_results(self):
        for edges in ({}, {"g/level": "tip"}):
            with self.subTest(edges=edges):
                batch.save(self.path, self.initial)
                self.run.return_value = edges
                self.assertEqual(batch.main(["--retry", "--port-ref", "g=legacy"]), int(bool(edges)))
                ports = {"g": self.old, "other": self.head}
                self.assertEqual(self.run.call_args.args[3], ports)
                result = self.result()
                self.assertEqual(result["ports"], ports)
                self.assertEqual(result["verified"], "base" if edges else "tip")
                self.assertEqual(gate.git(self.port, "rev-parse", "HEAD"), self.head)

    def test_missing_port_stays_blocked_on_retry(self):
        batch.save(self.path, {**self.initial, "ports": {"missing": "old"}})
        for _ in range(2):
            self.assertEqual(batch.main(["--retry"]), 1)
            self.assertIn("missing", self.result()["error"])
            self.assertEqual(self.result()["ports"], {"missing": "old"})
        self.run.assert_not_called()

    def test_repeatable_overrides_use_last_ref_for_each_game(self):
        self.assertEqual(batch.main(["--retry", "--port-ref", "g=HEAD", "--port-ref", "g=legacy",
                                     "--port-ref", "other=legacy"]), 0)
        self.assertEqual(self.result()["ports"], {"g": self.old, "other": self.old})

    def assert_invalid(self, args, message):
        stderr = io.StringIO()
        with redirect_stderr(stderr), self.assertRaises(SystemExit) as exc:
            batch.main(args)
        self.assertEqual(exc.exception.code, 2)
        self.assertIn(message, stderr.getvalue())
        self.run.assert_not_called()
        self.assertEqual(json.loads(self.path.read_text()), self.initial)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])

    def test_malformed_and_unknown_game_fail_before_writing_state(self):
        for value in ("g", "=HEAD", "g=", ""):
            with self.subTest(value=value):
                self.assert_invalid(["--retry", "--port-ref", value], "expected GAME=REF")
        self.assert_invalid(["--retry", "--port-ref", "missing=HEAD"], "unknown game missing")

    def test_override_requires_retry_and_rejects_non_running_actions(self):
        for action in ([], ["--status"], ["--init", "base"], ["--accept", "tip"]):
            with self.subTest(action=action):
                self.assert_invalid([*action, "--port-ref", "g=legacy"], "--port-ref requires --retry")

    def test_unknown_ref_blocks_without_running_or_advancing_verified(self):
        self.assertEqual(batch.main(["--retry", "--port-ref", "g=does-not-exist"]), 1)
        self.run.assert_not_called()
        result = self.result()
        self.assertEqual(result["verified"], "base")
        self.assertEqual(result["blocked"], "tip")
        self.assertIn("does-not-exist^{commit}", result["error"])


if __name__ == "__main__":
    unittest.main()
