"""Vita staging for port-selected (local Path, relative POSIX name) pairs.

Adapted from xob0t/rubinite-radical and xob0t/t2d-radical (MIT, copyright 2026 xob0t).
No host configuration or device connection is needed to prepare manifests.
"""
import contextlib
import ftplib
import functools
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import posixpath
import re
import secrets
import shlex
import subprocess
import sys
import tarfile
import time

RECORD = ".radical-stage"
MANIFEST = ".radical-stage.json"
KEEP = 2
CONSOLE_MARGIN = 256 << 20
CONSOLE_CLUSTER = 128 << 10
CONSOLE_TOOLS = Path(__file__).resolve().parents[1] / "vita-console"
LOCK_RECEIPTS = ("RADICAL_LOCKS", "RUB_LOCKS")


def file_sha256(f):
    h = hashlib.sha256()
    with open(f, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def manifest(files, expect=None):
    """{"digest", "files": [{"name", "size", "sha256"}]}: each file in order, and a digest of the whole list."""
    entries = [{"name": name, "size": f.stat().st_size, "sha256": file_sha256(f)} for f, name in files]
    seen = {RECORD, MANIFEST, ".radical-stager"}
    for e in entries:
        name = e["name"]
        if name in seen or "\\" in name or ":" in name or any(p in ("", ".", "..") for p in name.split("/")):
            sys.exit(f"invalid or duplicate staged name: {name!r}")
        seen.add(name)
        if expect and name in expect and e["sha256"] != expect[name]:
            sys.exit(f"{name}: SHA-256 {e['sha256'][:16]}..., not the {expect[name][:16]}... its manifest "
                     "gives; nothing was sent")
    h = hashlib.sha256()
    for e in entries:
        h.update(f"{e['name']}\0{e['size']}\0{e['sha256']}\n".encode("utf-8"))
    return {"digest": h.hexdigest(), "files": entries}


VERIFY_FN = r"""
import hashlib, json, os, sys
def verify(d, expected=None):
    try:
        with open(os.path.join(d, ".radical-stage.json"), encoding="utf-8") as fh:
            m = json.load(fh)
    except (OSError, ValueError):
        return "no readable manifest"
    # A manifest of any other shape ({} or a file entry without its fields) is damage too, never an error that stops
    # the publish: the version fails its check and is replaced.
    files = m.get("files") if isinstance(m, dict) else None
    if (not isinstance(files, list) or not isinstance(m.get("digest"), str) or not m["digest"] or
            not all(isinstance(f, dict) and isinstance(f.get("name"), str) and type(f.get("size")) is int and
                    isinstance(f.get("sha256"), str) for f in files)):
        return "a malformed manifest"
    want = {f["name"]: f for f in files}
    h = hashlib.sha256()
    for e in files:
        h.update(f"{e['name']}\0{e['size']}\0{e['sha256']}\n".encode("utf-8"))
    if len(want) != len(files) or h.hexdigest() != m["digest"] or (expected and m["digest"] != expected):
        return "manifest digest mismatch"
    have = set()
    for root, dirs, files in os.walk(d):
        for n in files:
            rel = os.path.relpath(os.path.join(root, n), d).replace(os.sep, "/")
            if rel not in (".radical-stage.json", ".radical-stage"):  # the manifest and a previous check's record
                have.add(rel)
    bad = sorted(have ^ set(want))
    for name, f in want.items():
        p = os.path.join(d, name)
        if name in have and (os.path.islink(p) or os.path.getsize(p) != f["size"]):
            bad.append(name)
        elif name in have:
            h = hashlib.sha256()
            with open(p, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b""):
                    h.update(chunk)
            if h.hexdigest() != f["sha256"]:
                bad.append(name)
    if bad:
        return "staged copy differs from its manifest: " + ", ".join(bad[:10])
    with open(os.path.join(d, ".radical-stage"), "w") as fh:
        fh.write(m["digest"] + "\n")
    return None
"""
# Run on the Vita host: python3 -c VERIFY <folder>. The folder must hold exactly the files its manifest lists, each with the
# listed size and SHA-256; then the version record is written. Exit 0 or 1.
VERIFY = VERIFY_FN + r"""
why = verify(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None)
if why:
    print(why)
    sys.exit(1)
"""

# Run on the Vita host under the port's staging lock (flock ... python3 -c PUBLISH <json>): puts the verified folders in place,
# writes the stage request in one rename, points the links, prunes. Its output is printed at the end, and a hang-up
# doesn't stop it, so a dropped ssh session can't leave a publish half done while the lock goes.
PUBLISH = VERIFY_FN + r"""
import fcntl, re, secrets, shutil, signal
signal.signal(signal.SIGHUP, signal.SIG_IGN)
signal.signal(signal.SIGPIPE, signal.SIG_IGN)
a = json.loads(sys.argv[1])
out = []

def say(line):
    out.append(line)

def record(d):
    try:
        return open(os.path.join(d, ".radical-stage")).read().strip()
    except OSError:
        return ""

def remove_free(path):
    # An exclusive, non-blocking flock on <path>.hold: a run holds the version while it has a shared one.
    fd = os.open(path + ".hold", os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o644)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            say("kept " + os.path.basename(path) + ": a run holds it")
            return
        shutil.rmtree(path)
        os.unlink(path + ".hold")
        say("removed " + os.path.basename(path))
    finally:
        os.close(fd)

def requested():
    names = {}
    try:
        for line in open(a["request"]):
            k, _, v = line.strip().partition(" ")
            if k in ("data", "schemas") and v.startswith(a["ux0"] + "/"):
                names[k] = os.path.basename(v)
    except OSError:
        pass
    return names

def finish(code):
    try:
        print("\n".join(out), flush=True)
    except OSError:
        pass
    sys.exit(code)

current = requested()
chosen = {}
for e in a["entries"]:
    dest, digest, tmp, key = e["dest"], e["digest"], e["tmp"], e["key"]
    parent, base = os.path.dirname(dest), os.path.basename(dest)
    pat = re.compile(re.escape(base) + r"\.v-" + digest[:16] + r"(\.r[0-9a-f]{12})?$")
    os.makedirs(parent, exist_ok=True)
    cands = sorted(n for n in os.listdir(parent) if pat.match(n) and os.path.isdir(os.path.join(parent, n))
                   and not os.path.islink(os.path.join(parent, n)))
    if current.get(key) in cands:
        cands.remove(current[key])
        cands.insert(0, current[key])
    if tmp:
        for c in cands:
            why = verify(os.path.join(parent, c), digest)
            if why is None:
                chosen[key] = c
                break
            say(c + " on the Vita host does not match its manifest (" + why + ")")
            # Never trusted again: no record, so no later publish names it, and pruning takes it first.
            try:
                os.unlink(os.path.join(parent, c, ".radical-stage"))
            except OSError:
                pass
        if key in chosen:
            shutil.rmtree(tmp)
            say("verified the existing " + chosen[key])
        else:
            name = base + ".v-" + digest[:16]
            if os.path.lexists(os.path.join(parent, name)):
                name += ".r" + secrets.token_hex(6)
            os.rename(tmp, os.path.join(parent, name))
            chosen[key] = name
            say("installed " + name)
    else:
        for c in cands:
            if record(os.path.join(parent, c)) == digest:
                chosen[key] = c
                break
        if key not in chosen:
            say("no verified " + base + ".v-" + digest[:16] + " on the Vita host; send it again (--force)")
            finish(3)

# The commit point: one rename of a request naming every version.
req = a["request"]
os.makedirs(os.path.dirname(req), exist_ok=True)
tmp_req = req + ".tmp-" + str(os.getpid())
with open(tmp_req, "w") as fh:
    fh.write("# Radical Vita staging: the staged versions, read once by a run\n")
    for e in a["entries"]:
        fh.write(e["key"] + " " + a["ux0"] + "/" + os.path.relpath(os.path.join(os.path.dirname(e["dest"]),
                                                                             chosen[e["key"]]), a["root"]) + "\n")
    fh.flush()
    os.fsync(fh.fileno())
os.rename(tmp_req, req)
dfd = os.open(os.path.dirname(req), os.O_RDONLY)
os.fsync(dfd)
os.close(dfd)
say("requested " + ", ".join(e["key"] + " " + chosen[e["key"]] for e in a["entries"]))

# The links, a convenience: each names the requested folder.
for e in a["entries"]:
    dest = e["dest"]
    new = dest + ".link-new"
    if os.path.lexists(new):
        os.unlink(new)
    os.symlink(chosen[e["key"]], new)
    if os.path.isdir(dest) and not os.path.islink(dest):
        os.rename(dest, dest + ".v-old-" + str(os.getpid()))
    os.rename(new, dest)

# Old versions: the newest `keep` verified ones of each stay (the requested one among them); unverified ones (a failed
# check, a legacy folder) go first. None goes while a run holds it.
for e in a["entries"]:
    dest, key = e["dest"], e["key"]
    parent, base = os.path.dirname(dest), os.path.basename(dest)
    vers = [n for n in os.listdir(parent) if n.startswith(base + ".v-") and not n.endswith(".hold")
            and ".tmp-" not in n and os.path.isdir(os.path.join(parent, n)) and not os.path.islink(os.path.join(parent, n))]
    vers.sort(key=lambda n: os.path.getmtime(os.path.join(parent, n)), reverse=True)
    others = [n for n in vers if n != chosen[key]]
    unverified = [n for n in others if not record(os.path.join(parent, n))]
    verified = [n for n in others if n not in unverified]
    for n in unverified + verified[a["keep"] - 1:]:
        remove_free(os.path.join(parent, n))
finish(0)
"""


def checked_dest(remote, port_dir):
    """A destination on the Vita host: normalized, made of plain names, and inside port_dir."""
    norm = posixpath.normpath(remote)
    if norm != remote or not re.fullmatch(r"/[A-Za-z0-9_./-]+", remote) or ".." in remote.split("/"):
        sys.exit(f"refusing to stage to {remote!r}: not a plain path")
    if not remote.startswith(port_dir + "/"):
        sys.exit(f"refusing to stage to {remote}: only {port_dir}/... is this tool's")
    return remote


def ssh(host, command, stdin=None, check=True):
    r = subprocess.run(["ssh", host, command], input=stdin, capture_output=True)
    if check and r.returncode != 0:
        sys.exit(f"ssh {host}: exit {r.returncode}: {(r.stdout + r.stderr).decode('utf-8', 'replace').strip()}")
    return r.stdout.decode("utf-8", "replace")


def upload(host, files, m, tmp, *, compress=True):
    """Stream into a private temporary folder and verify it before taking the publication lock."""
    extract = "xzf" if compress else "xf"
    proc = subprocess.Popen(["ssh", host, f"mkdir -p {shlex.quote(tmp)} && tar {extract} - -C {shlex.quote(tmp)}"],
                            stdin=subprocess.PIPE)
    options = dict(mode="w|gz", compresslevel=1) if compress else dict(mode="w|")
    try:
        with proc.stdin, tarfile.open(fileobj=proc.stdin, **options) as tar:
            for f, name in files:
                tar.add(str(f), arcname=name, recursive=False)
            data = json.dumps(m).encode("utf-8")
            info = tarfile.TarInfo(MANIFEST)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    except (OSError, tarfile.TarError):
        proc.wait()
        ssh(host, f"rm -rf -- {shlex.quote(tmp)}", check=False)
        raise
    if proc.wait() != 0:
        ssh(host, f"rm -rf {shlex.quote(tmp)}", check=False)
        sys.exit(f"ssh {host}: the copy failed (exit {proc.returncode})")
    r = subprocess.run(["ssh", host, f"python3 -c {shlex.quote(VERIFY)} {shlex.quote(tmp)} {m['digest']}"])
    if r.returncode != 0:
        ssh(host, f"rm -rf {shlex.quote(tmp)}", check=False)
        sys.exit(f"the copy on {host} didn't verify; nothing was replaced")


class Host:
    """Publish data and schemas together on a Vita3K host, with a single stage.request."""

    def __init__(self, host, port_dir, lock):
        self.host = host
        self.port_dir = port_dir
        self.lock = lock

    def locked(self, command):
        return (f"mkdir -p {shlex.quote(posixpath.dirname(self.lock))} && "
                f"exec flock -w 1800 {shlex.quote(self.lock)} {command}")

    def on_vita_host(self, remote, digest):
        """Whether a verified version folder of `digest` is on the Vita host for `remote` (its record names the digest)."""
        q = shlex.quote(f"{remote}.v-{digest[:16]}")
        out = ssh(self.host, f"for d in {q} {q}.r????????????; do [ -d \"$d\" ] && [ ! -L \"$d\" ] && "
                  f"cat \"$d/{RECORD}\" 2>/dev/null; done; true")
        return digest in out.split()

    def send(self, files, remote, key, dry_run, force=False):
        """Sends `files` to a temporary folder beside `remote` on the Vita host and verifies it there, unless a verified version
        of them is there already (and not --force). Returns the publish entry for them (None on --dry-run)."""
        remote = checked_dest(remote, self.port_dir)
        total = sum(f.stat().st_size for f, _ in files)
        print(f"hashing {len(files)} files, {total / 2**20:.1f} MiB ...", flush=True)
        m = manifest(files)
        want = m["digest"]
        entry = {"key": key, "dest": remote, "digest": want, "tmp": ""}
        if not force and self.on_vita_host(remote, want):
            print(f"{len(files)} files, {total / 2**20:.1f} MiB: already on {self.host}:{remote}.v-{want[:16]}")
            return None if dry_run else entry
        print(f"{len(files)} files, {total / 2**20:.1f} MiB -> {self.host}:{remote} (sha256 {want[:16]})", flush=True)
        if dry_run:
            return None
        version = f"{remote}.v-{want[:16]}"
        tmp = f"{version}.tmp-{secrets.token_hex(6)}"
        upload(self.host, files, m, tmp)
        entry["tmp"] = tmp
        return entry

    def publish_command(self, entries, keep=KEEP):
        """The one command on the Vita host that publishes `entries` ([{"key", "dest", "digest", "tmp"}], tmp "" for a version
        already there): PUBLISH under flock on the port's staging lock, which it holds exactly as long as it runs."""
        for e in entries:
            checked_dest(e["dest"], self.port_dir)
            if e["key"] not in ("data", "schemas") or not re.fullmatch(r"[0-9a-f]{64}", e["digest"]):
                sys.exit(f"bad publish entry {e}")
            prefix = f"{e['dest']}.v-{e['digest'][:16]}.tmp-"
            if e["tmp"] and not re.fullmatch(re.escape(prefix) + r"[0-9a-f]{12}", e["tmp"]):
                sys.exit(f"bad publish entry {e}")
        if keep < 1 or len(entries) != 2 or {e["key"] for e in entries} != {"data", "schemas"}:
            sys.exit("expected a data and a schemas entry, with keep >= 1")
        args = json.dumps({"entries": entries, "keep": keep, "request": self.port_dir + "/stage.request",
                           "ux0": "ux0:radical-data", "root": posixpath.dirname(self.port_dir)})
        return self.locked(f"python3 -c {shlex.quote(PUBLISH)} {shlex.quote(args)}")

    def publish(self, entries, keep=KEEP):
        """Puts every entry in place and writes the stage request naming them all, in one command under the lock."""
        r = subprocess.run(["ssh", self.host, self.publish_command(entries, keep)], capture_output=True)
        text = (r.stdout + r.stderr).decode("utf-8", "replace").strip()
        if text:
            print(text)
        if r.returncode != 0:
            # A dropped session doesn't stop the publish on the Vita host (it ignores the hang-up) and it may still need these
            # folders: they go only under the same staging lock, once no publish runs. By then a publish that went through
            # has moved them into place (nothing is left to remove), and one that stopped has left them unused.
            tmps = " ".join(shlex.quote(e["tmp"]) for e in entries if e["tmp"])
            if tmps:
                ssh(self.host, self.locked(f"rm -rf -- {tmps}"), check=False)
            sys.exit(f"ssh {self.host}: the publish failed (exit {r.returncode})")

    def stage(self, data, schemas, *, dry_run=False, force=False, keep=KEEP):
        """Each part is (files, absolute host destination)."""
        for _, remote in (data, schemas):
            checked_dest(remote, self.port_dir)
        if data[1] == schemas[1] or keep < 1:
            sys.exit("staging requires distinct destinations and keep >= 1")
        schema_entry = self.send(*schemas, "schemas", dry_run, force)
        try:
            data_entry = self.send(*data, "data", dry_run, force)
        except (OSError, SystemExit):
            if schema_entry and schema_entry["tmp"]:
                ssh(self.host, f"rm -rf -- {shlex.quote(schema_entry['tmp'])}", check=False)
            raise
        if not dry_run:
            self.publish([data_entry, schema_entry], keep)


@functools.cache
def console_device():
    spec = importlib.util.spec_from_file_location("radical_vita_console_device", CONSOLE_TOOLS / "device.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def inside_lock(name="vita-device"):
    """Whether this process runs inside lock.py run <name>: Radical's (RADICAL_LOCKS) or a vita-port-kit port's
    (RUB_LOCKS; both take the same lock files, and device.py accepts either receipt)."""
    return any(name in (os.environ.get(v) or "").split(",") for v in LOCK_RECEIPTS)


def console_lock_env(host):
    """The environment for lock.py run vita-device on host: Radical's binding of the host to its own lock file.
    Exits for a host Radical's tools don't drive, before any lock is taken."""
    device = console_device()
    try:
        return device.wrapper_env(host)
    except device.Failed as e:
        sys.exit(str(e))


def lock_command(holder, name="vita-device", wait=3600):
    return [sys.executable, "-I", str(CONSOLE_TOOLS / "lock.py"), "run", name, holder, "--wait", str(wait), "--"]


def locked_parts(host, script, args, parts, owner):
    """Run each part separately with this host's lock. The child checks its receipt in device.Console."""
    env = console_lock_env(host)
    for part in parts:
        cmd = lock_command(f"{owner}: {part} to {host}")
        cmd += [sys.executable, "-I", str(Path(script).resolve()), *args, "--only", part]
        rc = subprocess.run(cmd, env=env).returncode
        if rc:
            sys.exit(f"staging {part} to {host} failed (exit {rc})")


def console_tree(c, folder, rel=""):
    """{relative path: size} of the files under a console folder (FTP listings), or {} if there is none."""
    out = {}
    device = console_device()
    for name, is_dir, size in c.listing(f"{folder}/{rel}" if rel else folder) or []:
        if not device.plain_name(name):
            sys.exit(f"{folder}/{rel}: the console lists a name that isn't plain: {name!r}")
        sub = f"{rel}/{name}" if rel else name
        if is_dir:
            out.update(console_tree(c, folder, sub))
        else:
            out[sub] = size
    return out


def console_upload(c, files, folder, sizes):
    """Sends [(file, name)] into the console folder, making the folders on the way; prints progress."""
    made, sent, total, t0, shown = set(), 0, sum(sizes[n] for _, n in files), time.time(), 0
    for f, name in files:
        parent = posixpath.dirname(name)
        if parent not in made:
            c.mkdirs(f"{folder}/{parent}" if parent else folder)
            made.add(parent)
        for attempt in (1, 2):
            try:
                c.put(f, f"{folder}/{name}", blocksize=1 << 20)
                break
            except (OSError, EOFError, ftplib.Error) as e:
                if attempt == 2:
                    sys.exit(f"sending {name} to {c.host} failed twice: {e}")
                c.close()
        sent += sizes[name]
        if sent - shown >= 64 << 20 or sent == total:
            shown = sent
            dt = max(time.time() - t0, 0.001)
            print(f"  {sent / 2**20:.0f} of {total / 2**20:.0f} MiB ({sent / 2**20 / dt:.2f} MiB/s)", flush=True)


def console_check(m, tree_hashes, manifest_bytes):
    """The names that differ between the manifest and the agent's hashes of the folder. The stager's own files (the
    version record and the stager marker) don't count."""
    want = {e["name"]: e for e in m["files"]}
    have = dict(tree_hashes)
    meta = have.pop(MANIFEST, None)
    for own in (RECORD, console_device().OWNER_FILE):
        have.pop(own, None)
    bad = sorted(set(have) ^ set(want))
    for name, e in want.items():
        if name in have and have[name] != (e["size"], e["sha256"]):
            bad.append(name)
    if meta != (len(manifest_bytes), hashlib.sha256(manifest_bytes).hexdigest()):
        bad.append(MANIFEST)
    return bad


def console_staged(c, dest, m, dry_run, texture_pack=None):
    """Check a recorded version by listing. For substitution packs, also hash the pack and its
    required marker (all files when no pack is staged). A dry run only reads listings."""
    want = {e["name"]: e for e in m["files"]}
    tree = console_tree(c, dest)
    for own in (RECORD, MANIFEST, console_device().OWNER_FILE):
        tree.pop(own, None)
    differ = sorted(n for n in set(tree) | set(want) if tree.get(n) != (want[n]["size"] if n in want else None))
    if differ:
        return False, f"{len(differ)} files missing, extra or of another size ({', '.join(differ[:5])})"
    if dry_run or texture_pack is None:
        return True, ""
    textures, required = texture_pack
    key = [n for n in want if n == required or n.startswith(textures + "/")]
    if key:
        hashes, _, _ = c.hash(f"{dest}/{textures}")
        have = {f"{textures}/{n}": v for n, v in hashes.items()}
        if required in want:
            marker = c.get_or_none(f"{dest}/{required}") or b""
            have[required] = (len(marker), hashlib.sha256(marker).hexdigest())
    else:
        have, _, _ = c.hash(dest)
        key = list(want)
    bad = sorted(n for n in key if have.get(n) != (want[n]["size"], want[n]["sha256"]))
    if bad:
        return False, f"{len(bad)} files' SHA-256 aren't the manifest's ({', '.join(bad[:5])})"
    return True, ""


def console_send(c, files, dest, dry_run, *, owner, force=False, keep=KEEP, expect=None,
                 texture_pack=None):
    """Stage one destination. Dry runs work locally or read staging records over FTP when probing."""
    device = console_device()
    total = sum(f.stat().st_size for f, _ in files)
    print(f"hashing {len(files)} files, {total / 2**20:.1f} MiB ...", flush=True)
    m = manifest(files, expect)
    want = m["digest"]
    if keep < 1:
        sys.exit("keep must be at least 1")
    if not dest.startswith("ux0:radical-data/") or not all(device.plain_name(p) for p in dest.split("/")[1:]):
        sys.exit(f"refusing to stage to {dest!r}: expected a plain path under ux0:radical-data/")
    if c is None and not dry_run:
        raise ValueError("a live upload needs a console")
    if c is None:
        print(f"{len(files)} files, {total / 2**20:.1f} MiB -> {dest} (version {want[:16]}); dry run, local: the "
              "console isn't asked what it has (--probe asks it)")
        return
    have = (c.get_or_none(f"{dest}/{RECORD}") or b"").decode("utf-8", "replace").strip()
    if have == want and not force:
        ok, why = console_staged(c, dest, m, dry_run, texture_pack)
        if ok:
            print(f"{len(files)} files, {total / 2**20:.1f} MiB: already on {c.host}:{dest} (sha256 {want[:16]}"
                  f"{'; sizes only, a dry run asks the agent for no hashes' if dry_run else ', checked'})")
            return
        print(f"{c.host}:{dest} names this version but doesn't check out: {why}; it is staged again")
    tmp = f"{dest}.v-{want[:16]}.tmp-console"
    sizes = {e["name"]: e["size"] for e in m["files"]}
    there = console_tree(c, tmp)
    todo = [(f, n) for f, n in files if there.get(n) != sizes[n]]
    need = sum(sizes[n] for _, n in todo) + CONSOLE_CLUSTER * len(todo) + CONSOLE_MARGIN
    if dry_run:
        # The free space comes from the console agent, whose request is a file written on the console: not asked.
        print(f"{len(files)} files, {total / 2**20:.1f} MiB -> {c.host}:{dest} ({len(files) - len(todo)} already in "
              f"{tmp}); this needs {need / 2**20:.0f} MiB of ux0:. Dry run: the free space isn't asked (the console "
              "agent's request would be written on the console)")
        return
    mx, free, how = c.df("ux0:")
    print(f"{len(files)} files, {total / 2**20:.1f} MiB -> {c.host}:{dest} ({len(files) - len(todo)} already in "
          f"{tmp}); ux0: has {free / 2**20:.0f} MiB free of {mx / 2**30:.1f} GiB ({how}), this needs {need / 2**20:.0f}")
    if free < need:
        sys.exit(f"not enough room on {c.host}'s ux0: {free / 2**20:.0f} MiB free, {need / 2**20:.0f} MiB needed "
                 f"(the upload, a {CONSOLE_CLUSTER >> 10} KiB cluster per file and {CONSOLE_MARGIN >> 20} MiB "
                 "spare); nothing was sent")
    c.mkdirs(tmp)
    # The stager's marker first: an upload cut off here is this stager's, which pruning may remove (device.prune).
    c.put_bytes(device.owner_marker(owner, want), f"{tmp}/{device.OWNER_FILE}")
    console_upload(c, todo, tmp, sizes)
    meta = json.dumps(m).encode("utf-8")
    c.put_bytes(meta, f"{tmp}/{MANIFEST}")
    seconds = int(total / (2 << 20)) + 600
    for attempt in (1, 2):
        hashes, _, secs = c.hash(tmp, seconds=seconds)
        bad = console_check(m, hashes, meta)
        print(f"  hashed on the console: {len(hashes)} files, {sum(s for s, _ in hashes.values()) / 2**20:.1f} MiB in "
              f"{secs:.1f} s; {len(bad)} differ from the manifest")
        if not bad:
            break
        if attempt == 2:
            device.remove_tree(c, tmp)
            sys.exit(f"the copy on {c.host} didn't verify ({', '.join(bad[:10])}); it was removed, nothing replaced")
        by_name = {n: f for f, n in files}
        for name in bad:
            if name in by_name or name == MANIFEST:
                continue
            if not all(device.plain_name(p) for p in name.split("/")):
                sys.exit(f"{tmp}: the agent lists a name that isn't plain: {name!r}; nothing published")
            c.remove(f"{tmp}/{name}")  # a file the manifest doesn't list
        console_upload(c, [(by_name[n], n) for n in bad if n in by_name], tmp, sizes)
        if MANIFEST in bad:
            c.put_bytes(meta, f"{tmp}/{MANIFEST}")
    c.put_bytes((want + "\n").encode(), f"{tmp}/{RECORD}")
    try:
        device.publish(c, dest, tmp, want, RECORD, owner, keep)
    except device.Failed as e:
        sys.exit(f"{c.host}: {e}; the verified copy stays in {tmp}, and the next staging publishes it")


@contextlib.contextmanager
def console_session(host, *, dry_run=False, probe=False):
    """Reconcile interrupted publications before a live run. A probe only reads FTP listings and records."""
    if probe and not dry_run:
        raise ValueError("a probe requires a dry run")
    device = console_device()
    c = None
    try:
        if not dry_run or probe:
            c = device.Console(host)
            if dry_run:
                left = [n for n, _, _ in c.listing(device.JOURNAL) or []] + \
                    [n for n, _, _ in c.listing(device.RUNS) or []]
                if left:
                    print(f"{host}: publish intents or run markers are left ({', '.join(left)}); a staging or a "
                          "run settles them first")
            else:
                device.reconcile(c)  # a publish an earlier staging didn't finish, before anything is sent
        yield c
    except device.Failed as e:
        sys.exit(f"{host}: {e}")
    finally:
        if c is not None:
            c.close()


def console_stage(host, parts, *, owner, dry_run=False, probe=False, force=False, keep=KEEP, texture_pack=None):
    """Stage (files, destination) pairs inside the console lock or run a local dry run."""
    with console_session(host, dry_run=dry_run, probe=probe) as c:
        for files, dest in parts:
            console_send(c, files, dest, dry_run, owner=owner, force=force, keep=keep, texture_pack=texture_pack)
