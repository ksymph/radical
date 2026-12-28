# Radical on a PS Vita console

Tools for deploying and running Radical VPKs on real PS Vita hardware over vitacompanion (FTP port 1337, commands port 1338) and the console agent (`RDCT00001`).

## Hardware locking (mandatory)

On the Windows PC running the tools, [configure each console and its lock](local-config.md#set-up-shared-devices). Use the same explicit address for `lock.py --host` and the command after `--`. The wrapper uses `device.wrapper_env(host)` to select the configured lock, waits for it, runs the command and releases the lock on exit. A timeout returns exit code 75. Use `status --host <console>` to check the holder without contacting the device.

Port scripts that launch `lock.py` with `env=device.wrapper_env(host)` already select the right file. Either way, `device.Console` checks the allowed address, lock path and live process receipt before connecting. A manual `take` only reserves the lock. Use `run` for a command that talks to the console.

## Files

| Path | Role |
|---|---|
| `tools/vita-console/lock.py` | Shared lock (`vita-device`, `vita3k-<n>`): `run`, `take`, `release`, `wait`, `status` |
| `tools/vita-console/agent/agent.cpp`, `build.sh` | Safe eboot (`RDCT00001`) handling `df <dev>` (`sceAppMgrGetDevInfo`) and `hash <dir>` (SHA-256) |
| `tools/vita-console/device.py` | Lock check, FTP, vitacompanion commands, agent RPC, run markers, journaled `publish`/`reconcile`, safe `remove_tree` |
| `tools/vita-console/run.py`, `run_metrics.py`, `console_deploy.py` | Runners (`game`, `ab`, `probes`, `restore-saves`), `frames.tsv` metrics/A-B summaries, verified deploy |
| `tools/tests/test_vita_console.py`, `test_vita_lock.py` | Fake-console and lock unit tests |

## Commands

Use Git Bash for the examples. Replace the angle brackets and their contents, including both occurrences of `<console>`. Run `ab` directly. It acquires each console's lock itself.

Free-space and file hash checks require a local copy of `work/vita-console/radical_console_agent.vpk`. Build it once in this checkout using [your own build host](local-config.md#set-up-a-vita-build-host). The tools install the agent on demand. The engine probe VPK is needed only for `probes`.

```sh
bash tools/vita-console/build.sh    # console agent, once
bash tools/vita-engine/build.sh     # probe VPK

python -I tools/vita-console/lock.py status --host <console>
python -I tools/vita-console/lock.py run vita-device "<who>: df" --host <console> --wait 1800 -- \
    python -I tools/vita-console/device.py --host <console> df ux0:

python -I tools/vita-console/lock.py run vita-device "<who>: probes" --host <console> --wait 1800 -- \
    python -I tools/vita-console/run.py --host <console> probes --vpk work/vita-engine/out/radical_vita.vpk \
        --out work/vita-console/probes [--keep-cache]

python -I tools/vita-console/lock.py run vita-device "<who>: game" --host <console> --wait 1800 -- \
    python -I tools/vita-console/run.py --host <console> game --vpk <vpk> --out <dir> \
        --frames 2400 --seconds 900 --env RADICAL_FIXED_DT=1 --env RADICAL_RENDER_SHOT=1200,2399 \
        [--input <script>] [--calls <file>] [--system-language English|--no-system-language] \
        [--keep-cache] [--clear-saves] [--save-backup-dir <dir>] \
        [--deploy auto|full|none] [--screen off|on]

python -I tools/vita-console/run.py --host <console-a>,<console-b> ab --vpk <vpk> --out <dir> \
    --env RADICAL_FIXED_DT=50 --env-a RADICAL_OPT=0 --env-b RADICAL_OPT=1 --label-a off --label-b on \
    [--pairs 2] [--order auto] [--window FIRST-LAST] [--stall-ms 50] [--deploy auto|full|none] \
    [--expect-build-id <id>] [--expect-data-sha <hex>] [--expect-shader-sha <hex>] \
    [--allow-stage-diff] [--allow-data-diff] [--wait 1800]

python -I tools/vita-console/lock.py run vita-device "<who>: restore-saves" --host <console> --wait 1800 -- \
    python -I tools/vita-console/run.py --host <console> restore-saves <backup-dir> [--product <name>] [--clear-existing]
```

## Deploy, A/B, saves, and publishing

- **Deploy (`--deploy auto` default):** Verifies all non-eboot VPK entries in `ux0:app/<TITLE>/` by size & SHA-256 (plus `ur0:appmeta/<TITLE>/` when LiveArea assets exist) and performs a verified temp-upload + backup rename swap of `eboot.bin` (skipping upload if identical); falls back to full vitacompanion install on any mismatch. For VPKs >= 128 MiB unpacked, checks free `ux0:` space via the agent (needs VPK + unpacked + 64 MiB). Self-contained `app0:/data` VPKs are validated locally before deploy and checked on-device after deploy.
- **Interleaved A/B (`ab`):** Validates VPK, build ID, shader cache, and live `.radical-stage.json` contents before run 1, then runs interleaved `run.txt` states (`A, B, B, A` on one console; parallel `A,B` + `B,A` across two consoles, acquiring each console's lock via `wrapper_env`), comparing each console only against itself (`ab-summary.{txt,json}`).
- **Save protection (3 layers):**
  1. Mandatory pre-run backup of `ux0:data/radical/` with `backup-manifest.json` SHA-256s (aborts if backup fails).
  2. Sandboxed by default (`save_root ux0:data/radical-test/<TITLE_ID>`, or `ux0:data/radical-game/<TITLE_ID>/sandbox` with `RADICAL_TEST_CALLS`); `--clear-saves` only empties the sandbox, and post-run verdict verifies `persistentDataPath`.
  3. `--real-saves` (no clearing) and `--clear-real-saves` (`game` only) opt into `ux0:data/radical/<product>` after backup; `restore-saves` verifies hashes, snapshots current saves, uploads, and verifies read-back.
- **Publishing (`device.publish`):** Settles run markers, verifies no app is active, writes a journal intent under `ux0:data/radical-console/publish/`, swaps via two renames (`device.reconcile` / `device.py --host <ip> settle` recovers interrupted swaps), and prunes only verified stager versions. `device.remove_tree` is restricted to Radical's own roots.

## The screen

Agent runs default to `--screen off` to prevent OLED burn-in:
- **During a run:** `run.txt` passes `env RADICAL_VITA_SCREEN=off` (ignored on manual LiveArea launches). `device_gxm.cpp` scans out a 1 MiB main-memory all-black 480×272 framebuffer (never CDRAM) while rendering full frames into the display ring so `RADICAL_RENDER_SHOT`, vblank pacing, and vitacompanion `perf` work normally.
- **Between runs:** `run.py` sends `nosleep on; screen off` after every run and agent call (turning the display back on before launch so the OS doesn't pause the app). Use `--screen on` only when watching a run.
- **No vitacompanion `screenshot`:** `device.Console.cmd` blocks `screenshot` (causes OOM/FTP hangs on hardware); use `RADICAL_RENDER_SHOT`.
