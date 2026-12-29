"""The run harness: what tools that run radical.exe share (here, in tools/recovered and in game ports): where they may
write, what they may delete, and the environment every radical.exe they start gets.

- Output folders must resolve inside the work folder (never the work folder itself): this repo's work/, or the one a
  game port's tool names with set_work (its own work/).
- A folder is deleted only if it carries MARKER, the file these tools write into every folder they
  create, so a mistyped --out can't remove anything else.
- Child processes get a clean environment: every RADICAL_* variable from the caller's shell is
  dropped, then RADICAL_WINDOW=hidden, RADICAL_AUDIO=null (or the wav: the caller passes),
  RADICAL_FIXED_DT=1 and RADICAL_SYSTEM_LANGUAGE=English are set explicitly, plus only the variables
  the caller names (passing None drops a default).
"""

import importlib.util
import json
import os
import shutil
import subprocess
import sys
from functools import cache
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
WORK = REPO / "work"
MARKER = ".radical-coverage-output"
EXE = REPO / "build" / "radical.exe"
SCHEMAS = REPO / "work" / "typetrees"  # tools/typetrees/gen_schema.py writes them here
_UNSET = object()  # Explicit None from a failed package lookup must never select the shipped binary.


def set_work(path):
    """Makes `path` the folder output_dir and fresh_dir allow (a game port's tools pass their own work/)."""
    global WORK
    WORK = Path(path).resolve()


def output_dir(path):
    """`path` resolved; exits unless it is inside WORK (and not WORK itself)."""
    p = Path(path).resolve()
    work = WORK.resolve()
    if p == work or work not in p.parents:
        sys.exit(f"refusing output folder {p}: it must be inside {work}")
    return p


def fresh_dir(path):
    """Empties `path` (if it is one of ours) and recreates it with the marker. Exits if `path`
    exists without the marker: the tools delete only folders they created."""
    p = output_dir(path)
    if p.exists():
        if not (p / MARKER).is_file():
            sys.exit(f"refusing to delete {p}: it has no {MARKER}, so these tools didn't create it")
        shutil.rmtree(p)
    p.mkdir(parents=True)
    (p / MARKER).write_text("made by tools/coverage; safe for them to delete\n")
    return p


def child_env(**extra):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("RADICAL_")}
    env.update({
        "RADICAL_WINDOW": "hidden",
        "RADICAL_AUDIO": "null",
        "RADICAL_FIXED_DT": "1",
        "RADICAL_SYSTEM_LANGUAGE": "English",
    })
    for k, v in extra.items():
        if not k.startswith("RADICAL_"):
            raise ValueError(k)
        if v is None:
            env.pop(k, None)
        else:
            env[k] = str(v)
    audio = env["RADICAL_AUDIO"]
    if env["RADICAL_WINDOW"] != "hidden" or not (audio == "null" or audio.startswith("wav:")):
        raise ValueError("children run hidden, with null or wav: audio")
    return env


@cache
def _pipeline():
    # Load this checkout's pipeline only for dn2cpp. A port can have its own build.py.
    spec = importlib.util.spec_from_file_location("recovered_build", REPO / "tools/recovered/build.py")
    pipeline = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pipeline)
    return pipeline


def verified_dn2cpp_assembly(game, pack, package, *, pack_env=None):
    """Check the install and offline Windows package as in the SUPERHOT and SIGNALIS ports (MIT)."""
    pipeline = _pipeline()
    try:
        loaded = pipeline.packs.load(pack, env=pack_env)
        checked = pipeline.check_game(game, loaded)
    except (pipeline.packs.PackError, pipeline.Refused) as err:
        sys.exit(str(err))
    dll = Path(package) / "GameAssembly.dll"
    info_path = dll.with_name("build-info.json")
    if not info_path.is_file() or not dll.is_file():
        sys.exit("Run port.py build first")
    try:
        info = json.loads(info_path.read_text(encoding="utf-8"))
    except ValueError as err:
        sys.exit(f"{info_path}: {err}")
    if (not isinstance(info, dict) or info.get("pack_digest") != loaded.digest
            or info.get("game_build") != checked.build or info.get("backend") != "dn2cpp"
            or info.get(dll.name) != pipeline.sha256(dll)):
        sys.exit("Game, offline pass or GameAssembly changed. Run port.py build again.")
    return dll


def dn2cpp_command(exe, game, work, schemas, frames, *, pack, package, pack_env=None):
    """Build argv only. The port owns the frame policy, environment, working directory and output."""
    dll = verified_dn2cpp_assembly(game, pack, package, pack_env=pack_env)
    return [exe, "--game", game, "--game-assembly", dll, "--work", work, "--schemas", schemas,
            "--frames", str(frames)]


def run_radical(exe, game, work, schemas, frames, env, timeout=1800, game_assembly=None, il2cpp_data=None,
                steam_appid=None, *, pack=_UNSET, dn2cpp_package=_UNSET, pack_env=None):
    """Runs radical.exe with an explicit --frames; returns its exit code. game_assembly and il2cpp_data (together)
    run a build of the game's code from recovered IL (tools/recovered/build.py) instead of the game's own.
    For dn2cpp pass pack and dn2cpp_package instead. pack_env only resolves pack inputs.
    steam_appid, if given, is passed as --steam-appid for an un-stubbed Steam binary."""
    frames = int(frames)
    if not 1 <= frames <= 2147483647:
        raise ValueError("an explicit positive --frames is required")
    if (game_assembly is None) != (il2cpp_data is None):
        raise ValueError("--game-assembly and --il2cpp-data go together")
    if pack is not _UNSET or dn2cpp_package is not _UNSET or pack_env is not None:
        if pack in (_UNSET, None, "") or dn2cpp_package in (_UNSET, None, ""):
            raise ValueError("pass pack and dn2cpp_package together")
        if game_assembly is not None or steam_appid is not None:
            raise ValueError("pass pack and dn2cpp_package together without IL2CPP or Steam options")
        cmd = dn2cpp_command(exe, game, work, schemas, frames, pack=pack, package=dn2cpp_package, pack_env=pack_env)
        audio = env.get("RADICAL_AUDIO", "null")
        env = dict(env, RADICAL_WINDOW="hidden", RADICAL_AUDIO=audio if audio.startswith("wav:") else "null")
    else:
        cmd = [exe, "--game", game, "--frames", frames, "--work", work, "--schemas", schemas]
        if game_assembly is not None:
            cmd += ["--game-assembly", game_assembly, "--il2cpp-data", il2cpp_data]
        if steam_appid is not None:
            cmd += ["--steam-appid", steam_appid]
    with open(Path(work) / "stdout.txt", "w", encoding="utf-8", errors="replace") as out:
        return subprocess.run(list(map(str, cmd)), env=env, stdout=out, stderr=subprocess.STDOUT,
                              timeout=timeout).returncode
