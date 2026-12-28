"""Stage the common browser VPK builder into a port's temporary site directory.

Adapted from xob0t/{mrb,rubinite,superhot,t2d}-radical scripts/vita/stage_web.py
(MIT, copyright 2026 xob0t). The port owns the destination checks and final swap.
"""
import hashlib
import io
import json
from pathlib import Path
import shutil
import zipfile

ROOT = Path(__file__).resolve().parents[2]
BUILDER = Path(__file__).resolve().parent
RADICAL_JS = (
    "zip_stream.js",
    "worker_helpers.js",
    "aot_tar.js",
    "aot_compile.js",
    "browser_compile.js",
    "aot_pool.js",
    "aot_worker.js",
    "wasi_vfs.js",
    "relpack.js",
    "fself.js",
)


def python_bundle(packages) -> tuple[bytes, dict]:
    """Zips the pure-Python packages Pyodide doesn't ship (`UnityPy` without native extensions, `tpk_ar`)."""
    import importlib
    import importlib.metadata as md

    buf = io.BytesIO()
    versions = {}
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        for name in packages:
            mod = importlib.import_module(name)
            root = Path(mod.__file__).parent
            for f in sorted(root.rglob("*")):
                if f.is_dir() or "__pycache__" in f.parts or f.suffix in (".pyd", ".so", ".pyc", ".dll"):
                    continue
                info = zipfile.ZipInfo(f"{name}/{f.relative_to(root).as_posix()}", (1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                zf.writestr(info, f.read_bytes())
            dist = md.distribution(name)
            versions[name] = dist.version
            for lic in [p for p in (dist.files or []) if "LICENSE" in str(p).upper() or "COPYING" in str(p).upper()]:
                info = zipfile.ZipInfo(f"licenses/{name}/{Path(str(lic)).name}", (1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                zf.writestr(info, Path(dist.locate_file(lic)).read_bytes())
    return buf.getvalue(), versions


def stage_assets(site, *, port, files, aot_module=None, port_py=None, radical_py=None,
                 dxt=False, py_runtime=False, mono=False, packages=("UnityPy", "tpk_ar")):
    """Copy explicitly selected public sources and generate the checked Pyodide inventory.

    All paths come from trusted port code. No install files or build outputs
    are discovered here. Ports add their own base and any extra routes.
    """
    site, port = Path(site), Path(port)
    web = site / "web"
    web.mkdir(parents=True, exist_ok=True)
    for name in files:
        shutil.copy2(port / "web" / name, web / name)
    if aot_module:
        shutil.copy2(port / "tools/web-aot" / aot_module, web / aot_module)
    modules = list(RADICAL_JS)
    if mono or aot_module:
        modules.append("dotnet_aot.mjs")
    if mono:
        modules.extend(("mono_aot.mjs", "mono_worker.js"))
    if dxt:
        modules.append("dxt.js")
    if py_runtime:
        modules.extend(("py_runtime.js", "browser_build.js"))
    for name in modules:
        shutil.copy2(BUILDER / name, web / name)

    stage_layout(site, port)

    py = web / "py"
    py.mkdir(exist_ok=True)
    listing = []

    def add(name, data):
        dst = py / name
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
        listing.append({"path": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})

    for root, entries in ((port, port_py), (ROOT, radical_py)):
        for name, rel in (entries or {}).items():
            add(name, (root / rel).read_bytes())
    bundle, versions = python_bundle(packages)
    add("packages.zip", bundle)
    (py / "files.json").write_text(
        json.dumps({"files": listing, "packages": versions}, indent=1) + "\n", encoding="utf-8")
    return web


def stage_layout(site, port):
    web = site / "web"
    css = (BUILDER / "builder.css").read_text(encoding="utf-8")
    theme = port / "web/style.css"
    if theme.is_file():
        css += "\n" + theme.read_text(encoding="utf-8")
    (web / "style.css").write_text(css, encoding="utf-8")

    (site / "index.html").write_text(
        '<!doctype html><meta http-equiv="refresh" content="0; url=web/">\n', encoding="utf-8")
    (site / ".nojekyll").write_text("", encoding="utf-8")
