# Porting to PS Vita

Start with the [shared port workflow](port-workflow.md). For an existing port, use its build and staging commands.

## Configure a new port

To include Vita settings when [initializing a pack](port-template.md), add `--target vita --title-id <ID>` to `port.py init`. Choose a unique homebrew ID with four capital letters and five digits. Reusing another title's ID risks overwriting its installation. For an existing pack, add the [`vita` section](game-pack.md) directly.

The template uses the pack name for the display title, `ux0:radical-data/<ID>/Data` for game data and `WindowsPlayer` for Unity's platform value. Review these choices for the game. Keep original Cg programs in the port, typically under `recovered/cg/`. Check Vita-specific binding guards during the [icall audit](../tools/audit_icalls.py).

Configure the [build host](local-config.md) and run `python -I port.py vita` to build a [VPK](vita-game.md). Keep the game data separate from the VPK during development.

## Stage data and run

Select or convert files in the port. Pass ordered pairs of local `Path` and relative POSIX name to [`vita_staging.py`](../tools/vita/vita_staging.py) from Radical's `tools/vita` directory. Request `vita_staging` API version 1 alongside `vita_target` version 10. Keep the order stable because it determines the manifest digest.

- **Vita3K** uses `Host(host, port_dir, lock)` with the configured SSH host, the port's absolute directory under `ux0/radical-data` and the staging lock path. Call `host.stage((data, data_dir), (schemas, schema_dir))` with host destinations. It verifies uploads and publishes both versions through one `stage.request`. Use the same request and lock in [`vita_emu.sh`](vita-game.md). A host dry run can read remote version records.
- **Console** staging requires an explicit configured host. Use `locked_parts` to run each part under that host's lock. Inside the lock call `console_stage(host, parts, owner=...)` with pairs of file lists and `ux0:` destinations. Keep the owner stable so pruning recognizes earlier versions. A local dry run connects to nothing. A dry run with `probe=True` reads FTP records and listings under the lock. Live uploads check space, resume interrupted transfers and verify the full copy before publishing.

All five current ports accept the same console staging command from the port checkout. Start with a local plan once the port's assets and schemas are ready.

```sh
python -I scripts/vita/stage_data.py --console "<host>" --dry-run
```

Add `--probe` to check the console under its lock. Remove `--dry-run` and `--probe` to publish. Use `--force` to resend a recorded version and `--keep N` to choose how many versions to retain. Check the port's help for asset options and Vita3K defaults.

See [MRB's stager](https://github.com/xob0t/mrb-radical/blob/main/scripts/vita/stage_data.py) for a complete example. Use the [console runner](vita-console.md) for deployment, save isolation, screen-off runs and results.

## Measure on Vita

Once the gameplay you want to measure matches Unity on PC, use that route as your baseline. An early [Vita build](vita-game.md) can still answer questions about memory, packaging or a device-only failure.

For automated testing, use [xob0t/vitacompanion](https://github.com/xob0t/vitacompanion) for streamed installs and external performance readings. [Upstream VitaCompanion](https://github.com/devnoname120/vitacompanion) 1.13+ also works. Follow the [console instructions](vita-console.md) for the configured host, device lock, sandboxed saves and screen-off runs. Use PC or Vita3K for bulk shader compilation.

Verify the installed build and check that the run reached the expensive part. A SUPERHOT benchmark ended before the later waves, and a Rubinite test reached the boss but missed its expensive attack. A scene name and a good median frame time can hide both problems.

Use [frame and spike reports](vita-game.md) to focus on the slow interval. Compare the same workload before and after a change, then check that gameplay and image quality still hold up. [MRB](https://github.com/xob0t/mrb-radical/blob/main/scripts/vita/bench_full.py) and [SUPERHOT](https://github.com/xob0t/superhot-radical/blob/main/scripts/vita/check_perf.py) show different ways to do this.

## Browser packages

For a direct-Mono VPK builder, adapt `web/builder.py` and set `packageName` in `web/config.json`. Prepare the port's translator and [public browser base](web-builder.md), then install UnityPy and tpk-ar in the staging environment. This example uses a base in `work/public-base`.

```sh
python -I port.py web --base work/public-base --out work/release-site
```

IL2CPP ports need their own Rewind adapter. Test the staged site locally before updating the workflow to prepare the base and pass `--base`. Pin the engine checkout and reusable Pages workflow to the same tested commit. Check the public files for game data, recovered code, proprietary SDK files and private paths. Keep these out of Git and Pages.
