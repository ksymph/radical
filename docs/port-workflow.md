# Port a game with Radical

**Get gameplay working on PC, compare it with Unity, then tune it for the target platform.** This is a starting point. Use the port's existing tools and adapt the order to what you need to learn. For a regression, start with the shortest way to reproduce it.

## Start from a similar port

For a new game, start with the [template setup guide](port-template.md). Identify the Unity version, scripting backend and installed build. Check the generated [game pack](game-pack.md) against that install. Pick a first goal you can see in the game, such as reaching a playable scene.

Look for a reference port that solved a similar problem.

| Problem | Example |
| --- | --- |
| Direct Mono and middleware replacements | [Rubinite compatibility code](https://github.com/xob0t/rubinite-radical/tree/main/recovered/compat) |
| IL2CPP recovery and repair rules | [T2D recovered build](https://github.com/xob0t/t2d-radical/tree/main/recovered) |
| Older Unity data | [MRB converter](https://github.com/xob0t/mrb-radical/blob/main/docs/converter.md) |
| 3D gameplay and camera checks | [SUPERHOT testing](https://github.com/xob0t/superhot-radical/blob/main/docs/testing.md) |

## Get a repeatable PC result

Build an offline package with store integration disabled in the port. [PlatformStubs](../tools/recovered/repairs/PlatformStubs.cs) can help remove dependencies. Check what callers expect from a replacement. A default return value can leave the game waiting for a service forever.

### Audit Unity icalls

Before playtesting, [audit the generated dn2cpp sources](../tools/audit_icalls.py) for PC and any other target you plan to test. From the port checkout with Radical alongside it, this checks a Windows x64 Release build with default CMake options.

```sh
python -I ../radical/tools/audit_icalls.py --cpp-dir work/recovered/x64-release-dn2cpp/il2cpp/cpp --no-physics3d --no-navmesh
```

PC packaging leaves the C++ in `<work>/recovered/<arch>-<config>-dn2cpp/il2cpp/cpp`. Use the pipeline's `--work` directory, architecture and lowercase configuration (`release` or `master`). The PC package under `recovered-build/` holds the game library and metadata.

The audit defaults both features **on**. CMake and the Vita pack default both **off**. Omit `--no-physics3d` when `RADICAL_PHYSICS3D` is enabled and omit `--no-navmesh` when `RADICAL_NAVMESH` is enabled. PC always includes basic navigation bindings. Vita omits them when navigation is off. Each audit applies one pair of settings to both platforms, so repeat it for `vita.physics3d` and `vita.navmesh` if they differ from PC.

By default, a referenced binding available only on PC causes a parity failure. A successful exit can still list signature mismatches and unimplemented calls. Trace missing or stubbed calls to game code and fix critical gaps. For IL2CPP, check recovery failures on the same paths.

### Run the offline build

Follow [Radical's run and content rules](../AGENTS.md). Use the port's verified offline build for hidden, muted, frame-limited runs. Never launch the game's shipped executable or GameAssembly.

Check what changed in the game. Choose a short way to reproduce the behavior and capture the evidence that best shows it. The [run harness](run-harness.md) supports input replay, screenshots and traces. Keep game-specific routes and assertions in the port.

## Compare with Unity

Use an independent Unity reference, sometimes called an oracle. Start with a representative part of gameplay. An existing capture may be enough for a visual issue. For timing or state changes, a trace from an authorized Unity development project can be more useful. Keep game captures private under `work/`.

Match the starting conditions and line up the runs by an event, such as the first frame the player can move. Find the earliest difference that explains the symptom. Consider [SIGNALIS's reference importer](https://github.com/xob0t/signalis-radical/tree/main/tools/unity_oracle) or [Rubinite's comparison tools](https://github.com/xob0t/rubinite-radical/blob/main/tools/preflight_sweep.py) if you need broader coverage.

If a reference is missing, continue useful testing and say what remains unverified. Comparing two Radical builds can catch regressions. Only independent evidence can establish a match with Unity.

For an engine bug, [make the fix reviewable without the game](gate.md#engine-fixes-from-ports). For a port bug, check other scenes, assets or callers that share the cause.

## Check the target platform

Use a repeatable PC run as a baseline. Try an early target build when it helps answer a question about packaging, memory or hardware support. If the target is still open, keep the pack portable and continue on PC.

Follow the guide for the platform you need. Radical supports [Windows](../AGENTS.md#build-and-run), [headless Linux](linux.md) and [PS Vita](port-vita.md). [Switch homebrew](switch.md) is experimental.

Verify the installed build and check that the route reaches the work you intend to measure. Compare the same interval before and after tuning, including gameplay and image quality.

## Share the result

For a release, test the package players will actually build and document the supported game versions and known limitations. Review the [browser builder guide](web-builder.md) before publishing a site. Keep game files, recovered code, private paths and proprietary SDK content out of Git and Pages.

When handing off work, leave enough context for someone else to reproduce the result and pick up the next useful test.
