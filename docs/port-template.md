# Set up a port repository

[Create a repository from the Radical port template](https://github.com/xob0t/radical-port-template/generate) for your game. If you're working on an existing port, check its README for local commands and use the [port workflow](port-workflow.md) for general guidance.

## First checkout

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

Build [Radical](../AGENTS.md#build-and-run) and set `MONO_CECIL` to the Mono.Cecil assembly. IL2CPP also needs `REWIND_EXE` and `REWIND_SIGNATURES`. Declare the port's offline passes, repair rules and replacements in the game pack. The usual locations are `recovered/passes/` and `recovered/compat/`.

Disable store integration in the port. Never launch the shipped executable or GameAssembly. Keep the game install and player saves read-only.

`python -I port.py build --unity <unity-version> --2d` generates schemas, builds the Windows x64 Release dn2cpp package and [audits Unity icalls](port-workflow.md#audit-unity-icalls) for Radical's default CMake settings. Repeat the audit with `python -I port.py audit --2d`.

On both commands, `--2d` means `--no-physics3d --no-navmesh`. These flags configure only the audit. With no flags the audit assumes both features are enabled. If you enabled just one, pass only the flag for the disabled feature.

The standalone audit also accepts the pipeline's work directory and configuration. For example, `python -I port.py audit --work work/alternate --config Master --no-navmesh` checks an existing x64 dn2cpp Master build with Physics3D alone.

Resolve critical gaps before playtesting. `python -I port.py run --frames 120` runs a short, hidden, muted check with the verified offline package. Adjust the frame limit to the game. Use `--route <file>` for [repeatable input](run-harness.md).

The default pack has no console settings. See the [target guides](port-workflow.md#check-the-target-platform) for other builds. If you already have a Vita title ID, the [Vita guide](port-vita.md) explains the optional initialization flags.

## Publish a browser site

The template workflow tests both scripting modes on synthetic inputs. With a committed game pack it also stages the install checker. To publish it, select GitHub Actions as the Pages source and run the workflow manually on `main` with **publish** selected.

For a game that also builds a Vita package in the browser, follow the [Vita guide](port-vita.md#browser-packages). Keep the engine checkout and reusable Pages workflow pinned to the same tested commit.
