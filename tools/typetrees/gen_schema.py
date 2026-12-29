"""Write Radical's compact type-tree schema for one or more exact Unity versions.

    python -I tools/typetrees/gen_schema.py 6000.0.60f1 [6000.0.51f1 ...] [--out work/typetrees] [--tpk FILE]

Player builds strip the type trees of engine classes, so the loader needs the field layout of
every class for the exact Unity version that wrote a file. This tool reads them from a TPK type
tree package (by default the lzma.tpk that ships inside UnityPy, built by AssetRipper from its
TypeTreeDumps archive) and writes work/typetrees/<version>.bin. For each class it takes the
newest TPK entry at or below the requested version, like UnityPy does. A local .bin.stamp
beside each schema lets repeat runs verify the inputs and output before importing the parser.

The TypeTreeDumps archive carries no licence, so the generated files stay in work/ (gitignored)
and are regenerated at setup time; nothing derived from them is committed.

Schema file format ("RTTS" version 1). Little-endian throughout. A `str` is a u32 byte length
followed by that many bytes (UTF-8, no terminator).

    char[4]  magic "RTTS"
    u32      format version (1)
    str      Unity version the schema was generated for, e.g. "6000.0.60f1"
    str      source description (free text)
    u32      string count S, then S x str          -- string table, referenced by index below
    u32      common string count C, then C x { u32 offset, u32 string index }
             -- Unity's common string table for this version: embedded type-tree blobs refer to
                these strings as (0x80000000 | offset)
    u32      class count K, then K x class:
        i32  class id
        u32  class name (string index)
        u32  base class name (string index; empty string for none)
        u32  TPK class flags (1 abstract, 2 sealed, 4 editor only, 8 release only, 16 stripped)
        u64  TPK version entry the layout came from (major<<48 | minor<<32 | build<<16 | type<<8 | n)
        u32  node count N (0 when the class has no release layout), then N x node (20 bytes):
             u8 level, u8 type flags, i16 version, u32 type name, u32 field name,
             i32 byte size (-1 = variable), u32 meta flags (0x4000 = align to 4 after this node)
        -- nodes are the release (player) type tree in pre-order, root first at level 0
"""

import argparse
from hashlib import sha256
from importlib.util import find_spec
from io import BytesIO
from pathlib import Path
import struct
import sys


def parse_version(s):
    """'6000.0.60f1' -> the TPK's packed 64-bit version."""
    import re

    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)([abcfpx])(\d+)", s)
    if not m:
        raise SystemExit(f"bad Unity version: {s}")
    types = {"a": 0, "b": 1, "c": 2, "f": 3, "p": 4, "x": 5}
    major, minor, build, t, n = int(m[1]), int(m[2]), int(m[3]), types[m[4]], int(m[5])
    return (major << 48) | (minor << 32) | (build << 16) | (t << 8) | n


def package_files(name):
    # Importing even tpk_ar can initialize all of UnityPy. Read resources without importing either.
    spec = find_spec(name)
    if spec is None:
        raise ModuleNotFoundError(f"No module named '{name}'")
    return spec.loader.get_resource_reader(name).files()


def digests(*parts):
    return b"".join(sha256(part).digest() for part in parts)


def entry_for(version, entries):
    """Newest entry at or below version, with its own version; None if the class is newer."""
    ret = None
    for v, item in entries:
        if version >= v:
            ret = (v, item)
        else:
            break
    return ret


def write_schema(tpk, source, version_str, version, out_path):
    from tpk_ar.enums import TpkUnityClassFlags

    strings, index = [], {}

    def sid(s):
        if s not in index:
            index[s] = len(strings)
            strings.append(s)
        return index[s]

    sid("")
    common = tpk.CommonString.BuildMap(tpk.StringBuffer, version)
    common_entries = sorted((off, sid(s)) for off, s in common.items())

    classes = []
    for class_id in sorted(tpk.ClassInformation):
        found = entry_for(version, tpk.ClassInformation[class_id])
        if found is None or found[1] is None:
            continue  # class not present in this version
        entry_version, cls = found
        name = tpk.StringBuffer[cls.Name]
        base = tpk.StringBuffer[cls.Base] if cls.Base != 0xFFFF and cls.Base < len(tpk.StringBuffer) else ""
        nodes = []
        if cls.ReleaseRootNode is not None:
            stack = [(cls.ReleaseRootNode, 0)]
            while stack:
                nid, level = stack.pop()
                n = tpk.NodeBuffer[nid]
                nodes.append(
                    (level, n.TypeFlags, n.Version, sid(tpk.StringBuffer[n.TypeName]),
                     sid(tpk.StringBuffer[n.Name]), n.ByteSize, n.MetaFlag)
                )
                stack.extend((c, level + 1) for c in reversed(n.SubNodes))
        flags = int(cls.Flags) & ~int(TpkUnityClassFlags.HasEditorRootNode | TpkUnityClassFlags.HasReleaseRootNode)
        classes.append((class_id, sid(name), sid(base), flags, int(entry_version), nodes))

    def wstr(out, s):
        b = s.encode("utf-8")
        out += struct.pack("<I", len(b)) + b

    out = bytearray(b"RTTS" + struct.pack("<I", 1))
    wstr(out, version_str)
    wstr(out, source)
    out += struct.pack("<I", len(strings))
    for s in strings:
        wstr(out, s)
    out += struct.pack("<I", len(common_entries))
    for off, s in common_entries:
        out += struct.pack("<II", off, s)
    out += struct.pack("<I", len(classes))
    for class_id, name, base, flags, ev, nodes in classes:
        out += struct.pack("<iIIIQI", class_id, name, base, flags, ev, len(nodes))
        for level, tflags, ver, typ, nm, size, meta in nodes:
            out += struct.pack("<BBhIIiI", level, tflags & 0xFF, ver, typ, nm, size, meta)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    with_layout = sum(1 for c in classes if c[5])
    print(f"{out_path}: {len(classes)} classes ({with_layout} with a release layout), "
          f"{len(strings)} strings, {len(common_entries)} common strings, {len(out)} bytes")
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("versions", nargs="+", help="exact Unity versions, e.g. 6000.0.60f1")
    ap.add_argument("--out", type=Path, default=Path("work/typetrees"), help="output directory")
    ap.add_argument("--tpk", type=Path, help="TPK file to read instead of UnityPy's bundled one")
    args = ap.parse_args(argv)
    if args.tpk is None:
        data = package_files("UnityPy").joinpath("resources").joinpath("lzma.tpk").read_bytes()
        source = "UnityPy bundled lzma.tpk"
    else:
        data, source = args.tpk.read_bytes(), args.tpk.name
    parser = sorted(package_files("tpk_ar").iterdir(), key=lambda p: p.name)
    inputs = digests(Path(__file__).read_bytes(), data, source.encode(),
                     *(p.read_bytes() for p in parser if p.name.endswith(".py")))
    tpk = None
    for v in args.versions:
        version = parse_version(v)
        path = args.out / (v + ".bin")
        stamp = path.with_suffix(".bin.stamp")
        key = inputs + digests(v.encode())
        try:
            if stamp.read_bytes() == key + digests(path.read_bytes()):
                print(f"{path}: up to date")
                continue
        except FileNotFoundError:
            pass
        if tpk is None:
            from tpk_ar import TpkFile

            tpk = TpkFile.parse(BytesIO(data)).GetDataBlob()
        out = write_schema(tpk, source, v, version, path)
        stamp.write_bytes(key + digests(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
