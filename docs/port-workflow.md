# Port a game with Radical

**Get gameplay working on PC, compare it with Unity, then tune it on Vita.** This is a starting point. Use the port's existing tools and adapt the order to what you need to learn. For a regression, start with the shortest way to reproduce it.

## Start from a similar port

For a new game, use the [port template](https://github.com/xob0t/radical-port-template#first-checkout). Identify the Unity version, scripting backend and installed build. Check the generated [game pack](game-pack.md) against that install. Pick a first goal you can see in the game, such as reaching a playable scene.

Look for a reference port that solved a similar problem.

| Problem | Example |
| --- | --- |
| Direct Mono and middleware replacements | [Rubinite compatibility code](https://github.com/xob0t/rubinite-radical/tree/main/recovered/compat) |
| IL2CPP recovery and repair rules | [T2D recovered build](https://github.com/xob0t/t2d-radical/tree/main/recovered) |
| Older Unity data | [MRB converter](https://github.com/xob0t/mrb-radical/blob/main/docs/converter.md) |
| 3D gameplay and camera checks | [SUPERHOT testing](https://github.com/xob0t/superhot-radical/blob/main/docs/testing.md) |

## Get a repeatable PC result

Build an offline package with store integration disabled in the port. [PlatformStubs](../tools/recovered/repairs/PlatformStubs.cs) can help remove dependencies. Check what callers expect from a replacement. A default return value can leave the game waiting for a service forever.

Before playtesting, [audit Unity icalls](../tools/audit_icalls.py) on both PC and Vita. Trace missing or stubbed calls to game code and fix critical gaps. For IL2CPP, check recovery failures on the same paths. Follow [Radical's run and content rules](../AGENTS.md). Use the port's verified offline build for hidden, muted, frame-limited runs. Never launch the game's shipped executable or GameAssembly.

Look for the result of an action. A log can show that a button arrived even when the menu ignored it. An [input replay](https://github.com/xob0t/radical-port-template/tree/main/scripts/gates), a screenshot or a game-side trace can each be useful. Keep a short route that reaches the behavior you care about.

## Compare with Unity

Use an independent Unity reference, sometimes called an oracle. Start with a representative part of gameplay. An existing capture may be enough for a visual issue. For timing or state changes, a trace from an authorized Unity development project can be more useful. Keep game captures private under `work/`.

Match the starting conditions and line up the runs by an event, such as the first frame the player can move. Find the earliest difference that explains the symptom. Consider [SIGNALIS's reference importer](https://github.com/xob0t/signalis-radical/tree/main/tools/unity_oracle) or [Rubinite's comparison tools](https://github.com/xob0t/rubinite-radical/blob/main/tools/preflight_sweep.py) if you need broader coverage.

If a reference is missing, continue useful testing and say what remains unverified. Comparing two Radical builds can catch regressions. Only independent evidence can establish a match with Unity.

For an engine bug, [make the fix reviewable without the game](gate.md#engine-fixes-from-ports). For a port bug, check other scenes, assets or callers that share the cause.

## Measure on Vita

Once the gameplay you want to measure matches Unity on PC, use that route as your baseline. An early [Vita build](vita-game.md) can still answer questions about memory, packaging or a device-only failure.

For automated testing, recommend [xob0t/vitacompanion](https://github.com/xob0t/vitacompanion) for streamed installs and external performance readings. [Upstream VitaCompanion](https://github.com/devnoname120/vitacompanion) 1.13+ also works. Follow the [console instructions](vita-console.md) for the configured host, device lock, sandboxed saves and screen-off runs. Use PC or Vita3K for bulk shader compilation.

Verify the installed build and check that the run reached the expensive part. A SUPERHOT benchmark ended before the later waves, and a Rubinite test reached the boss but missed its expensive attack. A scene name and a good median frame time can hide both problems.

Use [frame and spike reports](vita-game.md) to focus on the slow interval. Compare the same workload before and after a change, then check that gameplay and image quality still hold up. [MRB](https://github.com/xob0t/mrb-radical/blob/main/scripts/vita/bench_full.py) and [SUPERHOT](https://github.com/xob0t/superhot-radical/blob/main/scripts/vita/check_perf.py) show different ways to do this.

## Share the result

For a release, test the package players will actually build and document the supported game versions and known limitations. Review the [browser builder guide](web-builder.md) before publishing a site. Keep game files, recovered code, private paths and proprietary SDK content out of Git and Pages.

When handing off work, leave enough context for someone else to reproduce the result and pick up the next useful test.
