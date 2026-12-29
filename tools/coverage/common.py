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
    # build.py prepends its folder and imports two siblings by bare name. Keep
    # those imports local to this load, even if the port has namesakes.
    spec = importlib.util.spec_from_file_location("recovered_build", REPO / "tools/recovered/build.py")
    pipeline = importlib.util.module_from_spec(spec)
    paths = sys.path[:]
    previous = {name: sys.modules.pop(name, _UNSET) for name in ("pack", "provenance")}
    try:
        spec.loader.exec_module(pipeline)
    finally:
        sys.path[:] = paths
        for name, module in previous.items():
            if module is _UNSET:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module
    return pipeline


def verified_dn2cpp_assembly(game, pack, package, *, pack_env=None):
    """Check the install and offline Windows package as in the SUPERHOT and SIGNALIS ports (MIT)."""
    if not game or not pack or not package:
        raise ValueError("game, pack and package paths are required")
    pipeline = _pipeline()
    try:
        loaded = pipeline.packs.load(pack, env=pack_env)
        checked = pipeline.check_game(game, loaded)
    except (pipeline.packs.PackError, pipeline.Refused) as err:
        sys.exit(str(err))
    dll = Path(package) / "GameAssembly.so"
    if not dll.is_file():
        dll = Path(package) / "GameAssembly.dll"
    info_path = dll.with_name("build-info.json")
    if not info_path.is_file() or not dll.is_file():
        sys.exit("Run port.py build first")
    try:
        info = json.loads(info_path.read_text(encoding="utf-8"))
    except ValueError as err:
        sys.exit(f"{info_path}: {err}")
    # --recovered can opt out of a pack replacement without changing the pack digest.
    expected = sorted(a.name for a in loaded.assemblies if a.replacement)
    if (not isinstance(info, dict) or info.get("pack_digest") != loaded.digest
            or info.get("game_build") != checked.build or info.get("backend") != "dn2cpp"
            or info.get("replaced", []) != expected
            or info.get(dll.name) != pipeline.sha256(dll)):
        sys.exit("Game, offline pass or GameAssembly changed. Run port.py build again.")
    return dll


def _frames(value, *, interactive=False):
    if isinstance(value, str) and value.isascii() and value.isdecimal():
        value = int(value)
    if type(value) is not int or not (0 if interactive else 1) <= value <= 2147483647:
        raise ValueError("expected a positive 32-bit frame count or 0 for interactive play" if interactive
                         else "an explicit positive --frames is required")
    return value


def dn2cpp_command(exe, game, work, schemas, frames, *, pack, package, pack_env=None):
    """Build argv only. Zero requests interactive play, for which the host needs --frames omitted."""
    frames = _frames(frames, interactive=True)
    if not exe or not work or not schemas:
        raise ValueError("exe, work and schemas paths are required")
    dll = verified_dn2cpp_assembly(game, pack, package, pack_env=pack_env)
    cmd = [exe, "--game", game, "--game-assembly", dll, "--work", work, "--schemas", schemas]
    if frames:
        cmd += ["--frames", str(frames)]
    return cmd


def _dn2cpp_env(env):
    # Windows compares environment keys case-insensitively.
    child = {k.upper() if k.upper() in ("RADICAL_WINDOW", "RADICAL_AUDIO") else k: v for k, v in env.items()}
    audio = child.get("RADICAL_AUDIO", "null")
    if audio.startswith("wav:"):
        path = Path(audio[4:])
        if not path.is_absolute():
            raise ValueError("expected an absolute WAV file path inside work")
        path = output_dir(path)
        if path.suffix.lower() != ".wav" or path.is_dir():
            raise ValueError("expected a WAV file inside work")
        audio = f"wav:{path}"
    else:
        audio = "null"
    child.update(RADICAL_WINDOW="hidden", RADICAL_AUDIO=audio)
    return child


def run_radical(exe, game, work, schemas, frames, env, timeout=1800, game_assembly=None, il2cpp_data=None,
                steam_appid=None, *, pack=_UNSET, dn2cpp_package=_UNSET, pack_env=None):
    """Runs radical.exe with an explicit --frames; returns its exit code. game_assembly and il2cpp_data (together)
    run a build of the game's code from recovered IL (tools/recovered/build.py) instead of the game's own.
    For dn2cpp pass pack and dn2cpp_package instead. pack_env only resolves pack inputs.
    steam_appid, if given, is passed as --steam-appid for an un-stubbed Steam binary."""
    frames = _frames(frames)
    if (game_assembly is None) != (il2cpp_data is None):
        raise ValueError("--game-assembly and --il2cpp-data go together")
    if pack is not _UNSET or dn2cpp_package is not _UNSET or pack_env is not None:
        if pack is _UNSET or dn2cpp_package is _UNSET:
            raise ValueError("pass pack and dn2cpp_package together")
        if game_assembly is not None or steam_appid is not None:
            raise ValueError("pass pack and dn2cpp_package together without IL2CPP or Steam options")
        cmd = dn2cpp_command(exe, game, work, schemas, frames, pack=pack, package=dn2cpp_package, pack_env=pack_env)
        env = _dn2cpp_env(env)
    else:
        cmd = [exe, "--game", game, "--frames", frames, "--work", work, "--schemas", schemas]
        if game_assembly is not None:
            if not game_assembly or not il2cpp_data:
                raise ValueError("--game-assembly and --il2cpp-data must be nonempty")
            cmd += ["--game-assembly", game_assembly, "--il2cpp-data", il2cpp_data]
        if steam_appid is not None:
            cmd += ["--steam-appid", steam_appid]
    with open(Path(work) / "stdout.txt", "w", encoding="utf-8", errors="replace") as out:
        return subprocess.run(list(map(str, cmd)), env=env, stdout=out, stderr=subprocess.STDOUT,
                              timeout=timeout).returncode
