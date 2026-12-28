"""Stage the default install checker or direct-Mono browser builder for a port."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ENGINE / "tools/recovered"))
import pack
from web_site import stage_assets, stage_layout


def stage_base(base, dest):
    """Copy only public build inputs listed in a port's verified format-3 manifest."""
    manifest = (base / "base-manifest.json").read_bytes()
    doc = json.loads(manifest)
    if doc.get("format") != 3 or doc.get("aot_mode") != "browser":
        raise ValueError("expected a format-3 browser base")
    llvm = doc.get("aot_toolchain", {}).get("llvm_uncompressed", {})
    if not (isinstance(llvm.get("size"), int) and llvm["size"] > 0
            and pack.HEX64.fullmatch(llvm.get("sha256", ""))):
        raise ValueError("missing uncompressed LLVM size or SHA-256")
    required = {"aot/" + name for name in (
        "sources.tar.gz", "bcl-win-11.tar.gz", "headers.tar.gz", "sdk.tar.gz",
        "llvm.wasm.gz", "vita-elf-create.wasm", "port/_framework/dotnet.js",
    )}
    required.update(("vpk/sce_sys/param.sfo", "vpk/radical-game.txt"))
    seen = set()
    for spec in doc["files"]:
        name = spec["path"]
        parts = name.split("/")
        if (spec.get("encrypted") or name.lower() in seen or
                any(part in ("", ".", "..") or "\\" in part or ":" in part for part in parts) or
                not (name in required or name.startswith("aot/port/_framework/") and name.endswith((".js", ".wasm"))
                     or name.startswith(("vpk/sce_sys/", "vpk/cg/")))):
            raise ValueError(f"unexpected browser base file {name!r}")
        src = (base / name).resolve()
        if not src.is_relative_to(base.resolve()):
            raise ValueError(f"outside browser base {name!r}")
        data = src.read_bytes()
        if len(data) != spec["size"] or hashlib.sha256(data).hexdigest() != spec["sha256"]:
            raise ValueError(f"invalid browser base file {name}")
        target = dest / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        seen.add(name.lower())
    missing = required - seen
    if missing:
        raise ValueError(f"missing browser base inputs {sorted(missing)}")
    (dest / "base-manifest.json").write_bytes(manifest)


def stage(port, dest, base=None):
    port, dest = Path(port).resolve(), Path(dest).absolute()
    if dest.exists():
        raise FileExistsError(f"choose a new site directory, {dest} already exists")
    manifest = port / "recovered/game-pack.json"
    parsed = pack.load(manifest, env={**os.environ, "RADICAL_ROOT": str(ENGINE)})
    game = json.loads(manifest.read_text(encoding="utf-8"))["game"]
    game.pop("install", None)
    config_path = port / "web/config.json"
    settings = json.loads(config_path.read_text(encoding="utf-8")) if config_path.exists() else {}
    config = {"game": game, "title": settings.get("title") or parsed.name,
              "instructions": settings.get("instructions") or f"Choose the folder containing {parsed.data}."}
    if base:
        if not parsed.is_mono:
            raise ValueError("IL2CPP needs a port-specific Rewind browser adapter")
        if not settings.get("packageName"):
            raise ValueError("Set packageName in web/config.json to stage a VPK builder")
        config["packageName"] = settings["packageName"]
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as scratch:
        site = Path(scratch) / "site"
        web = site / "web"
        web.mkdir(parents=True)
        files = ["index.html", "app.js", "verify.js"]
        if base:
            stage_base(Path(base), web / "base")
            stage_assets(site, port=port, files=(), mono=True, dxt=True, py_runtime=True,
                         port_py={"builder.py": "web/builder.py"})
            files.extend(("translate.js", "data.js", "package.js"))
        else:
            # Verification needs neither Pyodide nor the compiler toolchain.
            shutil.copy2(HERE / "py_runtime.js", web)
            stage_layout(site, port)
        for name in files:
            shutil.copy2(HERE / "starter" / name, web)
        (web / "config.json").write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        site.rename(dest)
    return dest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--base", type=Path, help="prepared public direct-Mono browser base")
    args = parser.parse_args()
    print(stage(args.port, args.out, args.base))
