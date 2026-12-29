"""Synthetic Windows packages and a recorded subprocess. No game or host required."""

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/coverage"))
import common  # noqa: E402


class LaunchTests(unittest.TestCase):
    def setUp(self):
        out = ROOT / "work/tests"
        out.mkdir(parents=True, exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=out)
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        game = root / "game"
        self.managed = game / "Demo_Data/Managed/Game.dll"
        self.managed.parent.mkdir(parents=True)
        self.managed.write_bytes(b"game")
        self.pack = root / "game-pack.json"
        self.pack.write_text(json.dumps({
            "format": 1, "name": "demo",
            "assemblies": [{"name": "Game", "replacement": {
                "sources": ["${OFFLINE_PASS}"], "references": ["mscorlib.dll"]}}],
            "game": {"scripting": "mono", "managed_dir": "Demo_Data/Managed",
                     "builds": [{"name": "v1", "files": {
                         "Demo_Data/Managed/Game.dll": hashlib.sha256(b"game").hexdigest()}}]},
        }))
        self.source = root / "Pass.cs"
        self.source.write_text("offline")
        self.pack_env = {"OFFLINE_PASS": str(self.source)}
        self.package = root / "custom package"
        self.package.mkdir()
        self.dll = self.package / "GameAssembly.dll"
        self.dll.write_bytes(b"built")
        self.info = self.package / "build-info.json"
        self.info.write_text(json.dumps({
            "pack_digest": common._pipeline().packs.load(self.pack, env=self.pack_env).digest,
            "game_build": "v1", "backend": "dn2cpp", "replaced": ["Game"],
            self.dll.name: hashlib.sha256(b"built").hexdigest(),
        }))
        self.args = (root / "custom.exe", game, root, root / "schemas")
        self.options = dict(pack=self.pack, dn2cpp_package=self.package, pack_env=self.pack_env)
        self.run = self.enterContext(patch.object(common.subprocess, "run"))
        self.run.return_value.returncode = 17

    def test_verified_command_and_bounded_run(self):
        exe, game, work, schemas = self.args
        cmd = common.dn2cpp_command(*self.args, 0, pack=self.pack, package=self.package, pack_env=self.pack_env)
        self.assertEqual(cmd, [exe, "--game", game, "--game-assembly", self.dll, "--work", work,
                               "--schemas", schemas])
        self.run.assert_not_called()
        env = dict(RADICAL_WINDOW="normal", RADICAL_AUDIO="device", RADICAL_INPUT_SCRIPT="route")
        rc = common.run_radical(*self.args, 7, env, timeout=8, **self.options)
        self.assertEqual(rc, 17)
        self.assertEqual(self.run.call_args.args[0], [*map(str, cmd), "--frames", "7"])
        kw = self.run.call_args.kwargs
        self.assertEqual(kw["env"], dict(env, RADICAL_WINDOW="hidden", RADICAL_AUDIO="null"))
        self.assertEqual(env["RADICAL_AUDIO"], "device")
        self.assertEqual(kw["timeout"], 8)
        self.assertEqual(Path(kw["stdout"].name), work / "stdout.txt")
        capture = common.child_env(RADICAL_AUDIO=f"wav:{work / 'capture.wav'}", RADICAL_FIXED_DT="30")
        common.run_radical(*self.args, 1, capture, **self.options)
        self.assertEqual(self.run.call_args.kwargs["env"], capture)

    def test_port_imports_stay_local(self):
        common._pipeline.cache_clear()
        paths = sys.path[:]
        with patch.dict(sys.modules, pack=object(), provenance=object()):
            before = sys.modules["pack"], sys.modules["provenance"]
            common.run_radical(*self.args, 1, {}, **self.options)
            self.assertEqual((sys.modules["pack"], sys.modules["provenance"]), before)
            self.assertEqual(sys.path, paths)

    def test_mixed_case_environment_and_capture_bounds(self):
        work = self.args[2]
        env = dict(radical_window="normal", RADICAL_AUDIO="null", Radical_Audio="device")
        common.run_radical(*self.args, 1, env, **self.options)
        self.assertEqual(self.run.call_args.kwargs["env"], dict(RADICAL_WINDOW="hidden", RADICAL_AUDIO="null"))
        with patch.object(common, "WORK", work):
            for path in ("", "relative.wav", work / "../escape.wav", work / "file.dll", work):
                with self.subTest(path=path), self.assertRaises((SystemExit, ValueError)):
                    common.run_radical(*self.args, 1, {"radical_audio": f"wav:{path}"}, **self.options)
        self.run.assert_called_once()

    def test_missing_or_changed_inputs_never_launch(self):
        for path in (self.managed, self.source, self.dll, self.info, self.pack):
            original = path.read_bytes()
            for replacement in (None, b"changed"):
                with self.subTest(path=path, replacement=replacement):
                    if replacement is None:
                        path.unlink()
                    else:
                        path.write_bytes(replacement)
                    with self.assertRaises(SystemExit):
                        common.run_radical(*self.args, 1, common.child_env(), **self.options)
                    path.write_bytes(original)
        self.run.assert_not_called()
        self.assertFalse((self.args[2] / "stdout.txt").exists())

    def test_stale_or_incomplete_build_info_never_launches(self):
        info = json.loads(self.info.read_text())
        for field in info:
            with self.subTest(field=field):
                self.info.write_text(json.dumps({**info, field: "wrong"}))
                with self.assertRaises(SystemExit):
                    common.run_radical(*self.args, 1, common.child_env(), **self.options)
        for bad in ([], {}, dict(info, replaced=[]), {k: v for k, v in info.items() if k != "replaced"}):
            self.info.write_text(json.dumps(bad))
            with self.assertRaises(SystemExit):
                common.run_radical(*self.args, 1, common.child_env(), **self.options)
        self.run.assert_not_called()

    def test_bounds_and_conflicting_or_partial_options(self):
        for frames in (-1, 0, 2147483648, None, "", False, 0.5):
            with self.assertRaises(ValueError):
                common.run_radical(*self.args, frames, {}, **self.options)
            if type(frames) is not int or frames != 0:
                with self.assertRaises(ValueError):
                    common.dn2cpp_command(*self.args, frames, pack=self.pack, package=self.package)
        for opts in (dict(pack=self.pack), dict(dn2cpp_package=self.package), dict(pack_env={}),
                     dict(pack=None, dn2cpp_package=None), dict(dn2cpp_package=None),
                     dict(self.options, pack=""), dict(self.options, dn2cpp_package=""),
                     dict(game_assembly="", il2cpp_data=""), dict(game_assembly="a", il2cpp_data=""),
                     dict(game_assembly="a"), dict(il2cpp_data="b"), dict(self.options, steam_appid=42),
                     dict(self.options, game_assembly="a", il2cpp_data="b")):
            with self.subTest(opts=opts), self.assertRaises(ValueError):
                common.run_radical(*self.args, 1, {}, **opts)
        self.run.assert_not_called()

    def test_legacy_pair_and_reference(self):
        args = (*self.args, 3, common.child_env())
        common.run_radical(*args, game_assembly="a", il2cpp_data="b")
        self.assertEqual(self.run.call_args.args[0][-4:], ["--game-assembly", "a", "--il2cpp-data", "b"])
        common.run_radical(*args, steam_appid=42)
        self.assertNotIn("--game-assembly", self.run.call_args.args[0])
        self.assertEqual(self.run.call_args.args[0][-2:], ["--steam-appid", "42"])
