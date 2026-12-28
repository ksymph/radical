# Set up a port repository

[Create a repository from the Radical port template](https://github.com/xob0t/radical-port-template/generate) for your game. If you're working on an existing port, check its README for local commands and use the [port workflow](port-workflow.md) for general guidance.

## First checkout

For agent-assisted work, start in the Radical checkout with access to the port. See [Start a new port](../README.md#start-a-new-port) for a sample prompt.

Use Python 3.11 or newer. Check out Radical alongside the port or set `RADICAL_ROOT` to the engine checkout. Keep a clean game install outside both repositories. Set `GAME_ROOT` to that folder or pass `--game` to commands that need it.

Run these commands from the **port checkout**. Replace the example name, build label and install path with your own.

```sh
python -I -m unittest discover -s tests -v
python -I port.py init --game "<install>" --name example --version "build 1"
python -I port.py check
python -I port.py web
```

The initializer detects Mono or IL2CPP and creates `recovered/game-pack.json` with relative paths and SHA-256 pins. Use `--data Example_Data` to select among multiple data folders. Review the [game pack](game-pack.md), especially the assembly list that starts with `Assembly-CSharp`. The initializer refuses to overwrite an existing pack.

`check` validates the pack. To check an install, serve `work/web-site/` over localhost or HTTPS and select the installed game in the browser. The checker reads the files locally. To restage, choose a fresh directory under `work/` with `--out`.

## Build and run

Build [Radical](../AGENTS.md#build-and-run) and set `MONO_CECIL` to the Mono.Cecil assembly. IL2CPP also needs `REWIND_EXE` and `REWIND_SIGNATURES`. Declare the port's offline passes, repair rules and replacements in the game pack. The usual locations are `recovered/passes/`, `recovered/compat/` and `recovered/cg/` for original Vita shaders.

Disable store integration in the port. Never launch the shipped executable or GameAssembly. Keep the game install and player saves read-only.

- `python -I port.py build --unity <unity-version>` generates schemas, builds the Windows x64 dn2cpp package and audits Unity icalls. Add `--2d` if both Physics3D and navigation are disabled. Use `python -I port.py audit` with the same settings to repeat the audit. Resolve critical gaps before playtesting.
- `python -I port.py run --frames 120` runs a short, hidden, muted check with the verified offline package. Adjust the frame limit to the game. Use `--route <file>` for [repeatable input](run-harness.md).
- `python -I port.py vita` builds the [Vita package](vita-game.md) once the title ID, asset staging and [build host](local-config.md) are configured. Read the [console instructions](vita-console.md) before using hardware.

## Publish a browser site

The template workflow tests both scripting modes on synthetic inputs. With a committed game pack it also stages the install checker. To publish it, select GitHub Actions as the Pages source and run the workflow manually on `main` with **publish** selected.

For a direct-Mono VPK builder, adapt `web/builder.py` and set `packageName` in `web/config.json`. Prepare the port's translator and [public browser base](web-builder.md), then install UnityPy and tpk-ar in the staging environment. This example uses a base in `work/public-base`.

```sh
python -I port.py web --base work/public-base --out work/release-site
```

IL2CPP ports need their own Rewind adapter. Test the staged site locally before updating the workflow to prepare the base and pass `--base`. Pin the engine checkout and reusable Pages workflow to the same tested commit. Check the public files for game data, recovered code, proprietary SDK files and private paths. Keep these out of Git and Pages.
