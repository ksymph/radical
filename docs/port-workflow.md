# Port a game with Radical

**Get the game working on PC, compare it with Unity, then optimize on Vita.** Keep the PC route as the baseline for every later change.

Use this workflow when starting a port, resuming one or investigating a regression. For a focused fix, reproduce the failing step and check the affected routes. Repeat earlier steps only if their inputs changed or the evidence is missing.

Read the port's instructions, [Radical's rules](../AGENTS.md) and [engine plan](plan.md). Use the port's own commands when present. The `port.py` examples below run from a [template checkout](https://github.com/xob0t/radical-port-template) with Radical beside it or `RADICAL_ROOT` set. Set `GAME_ROOT` to the install for the build and run examples. Run `tools/` commands from Radical. Replace angle-bracket arguments with local values.

## 1. Identify the build and choose a reference port

Record the game build, Unity version, scripting backend, render pipeline and the first playable action you will prove. Inspect the installed files read-only. Inventory input, store APIs, audio and video middleware, native plugins, saves and any data conversion the game needs.

| If you need | Start with |
| --- | --- |
| Direct Mono, middleware replacements, 2D effects | [Rubinite compatibility code](https://github.com/xob0t/rubinite-radical/tree/main/recovered/compat) |
| IL2CPP recovery, repair rules and controller support | [T2D recovered build](https://github.com/xob0t/t2d-radical/tree/main/recovered) |
| Older Unity data or multiple store builds | [MRB converter](https://github.com/xob0t/mrb-radical/blob/main/docs/converter.md) and [build definitions](https://github.com/xob0t/mrb-radical/tree/main/radical) |
| 3D physics, camera and combat checks | [SUPERHOT testing](https://github.com/xob0t/superhot-radical/blob/main/docs/testing.md) |

Choose by the problem in front of you. A controller library that works as Mono IL may have an unrecovered constructor in an IL2CPP build. Check the actual call path before copying a fix.

For a new port, follow [First checkout](https://github.com/xob0t/radical-port-template#first-checkout). Review the generated [game pack](game-pack.md) and use the staged browser checker to match the install. `port.py check` alone validates the pack without reading the game. For Mono, pin the managed assemblies you use. For IL2CPP, keep the binary and metadata from the same build together. Keep separate identities for store variants and test each claimed build. On a mismatch, identify what changed before updating pins.

**Ready when** the pack validates, the install matches a known build and you can name the first action and its expected result.

## 2. Build offline and audit before playtesting

Build the [PC engine](build.md). Keep store integration and middleware replacements in the port. Use [PlatformStubs](../tools/recovered/repairs/PlatformStubs.cs) for dropped dependencies, `forbid` and `forbid_native` to check written assemblies and `bound_by` to verify replacement signatures against callers. Check the startup and save paths after stubbing a service. A default return value can leave the game waiting forever.

```sh
python -I port.py check
python -I port.py build --unity <unity-version>
```

The template builds an offline x64 dn2cpp package and runs the [static icall audit](../tools/audit_icalls.py). Append `--2d` when both Physics3D and navigation are disabled. Match the audit settings to the actual targets. Repeat against ARMv7 output if its generated code differs.

1. Check PC and Vita registrations, including platform guards, alternate signatures and registered functions with stub bodies. A successful build can still contain stubs. For a machine-readable list, run `python -I tools/audit_icalls.py --cpp-dir <port>/work/recovered-build/x64-dn2cpp/cpp --json <port>/work/icalls.json`. Add `--no-physics3d --no-navmesh` for the same 2D configuration.
2. Trace each gap from the generated file to the managed caller. Record the caller, affected action, target and disposition. Fix reachable gameplay, rendering, input, audio, animation and physics gaps before playtesting. Document why a remaining call is benign or unreachable.
3. For IL2CPP, also check recovery failures on those paths. For Mono, check assembly selection, replacement bindings and staged assets such as audio tables. If the build fails, repair the first failing stage and rerun its dependants. Keep provenance checks intact.

**Ready when** the offline package matches the pack and install, no store launch path remains and every critical gap has a tested fix. Never run the shipped executable or shipped GameAssembly in this workflow.

## 3. Prove one action on PC

Use a hidden, muted, fixed-step run with a positive frame limit. Inspect `work/run/radical.log` and `icall-report.txt` after each run. Preserve relevant outputs under a separate ignored `work/` directory before the next run replaces them.

Start with `python -I port.py run --frames 120` to check startup. Adjust the frame budget to the game. Follow the [worked example](https://github.com/xob0t/radical-port-template/tree/main/scripts/gates) to create two [input scripts](../runtime/input/script.cpp) that differ only by one button press and release. Reset the sandbox between runs.

```sh
python -I port.py run --frames 900 --route scripts/gates/control.txt
python -I port.py run --frames 900 --route scripts/gates/first-action.txt
```

Compare the two runs. Prove an observable result such as a menu closing, player position changing or an enemy taking damage. An input event in the log proves only that the event arrived.

Turn the result into a repeatable test. Save the route and assertions in the port. For a registered [gate](gate.md) route, use `traces` and `expect` to require the target state even if both builds fail identically. Verify determinism with `--replay 3`. Use a port check for ordering, counts and timing windows.

**Ready when** the action succeeds from a clean sandbox, the control run lacks the result and repeated runs reach the same checkpoint.

## 4. Establish PC parity with Unity

Set up a **Unity oracle** in the port. An oracle is an independent record of what Unity did on the same input. Repeating a Radical run proves repeatability. It cannot tell you whether the behavior matches Unity.

1. **Define the cases.** Start with the action and control from step 3. Give each case an ID, starting state, route, event to match, expected outcome and comparison rules. Set tolerances before examining the candidate.
2. **Collect references.** Import trusted Unity captures for the matching build, or record them in an authorized Unity development project with a route driver. Keep raw captures in `work/unity-oracle/`, separate from Radical output. Commit the driver, importer and assertions in the port. Never use Radical output as Unity evidence.
3. **Pair observations.** Record build, scene, save fixture, resolution, clock and seed where available. Align by an observed event such as the first controllable frame. Compare state transitions and event order first, then positions, camera, UI, images and audio cues. Record unavailable channels. A single screenshot cannot establish input, timing or audio parity.
4. **Check the control.** Run the control through the same check. Removing the only confirm press should leave the menu open. If both runs enter gameplay, fix the starting state or assertion. Save the first differing event and both observations.

For example, a port could record these results in its plan. The values are illustrative.

| Case | Unity reference | Radical PC | Verdict |
| --- | --- | --- | --- |
| Confirm, release, move | One confirm event, player moves | Two confirm events | Fail at second event |
| Move without confirm | Menu stays open | Menu stays open | Pass |
| Reload sandbox save | No capture | Checkpoint restored | Unverified |

See [SIGNALIS reference import](https://github.com/xob0t/signalis-radical/tree/main/tools/unity_oracle) and [Rubinite's visual and performance checks](https://github.com/xob0t/rubinite-radical/blob/main/tools/preflight_sweep.py). If you lack a matching Unity capture, keep testing on PC. Request the smallest missing capture with a build label, starting state, input sequence and event to record. A synthetic [conformance probe](conformance.md) can establish an API's behavior independently of the game.

### Find the first divergence

Add routes for ordinary gameplay, the busiest encounter, pause and resume, scene transitions, death and retry, and saving and reloading a sandbox save where applicable. Include the later phase that spawns a second wave or changes the UI. Record which cases a scene shortcut skips. Exercise the normal path too.

| Symptom | First comparison |
| --- | --- |
| The menu draws but input fails | Compare connected pad identity, first press, held input, release and analog movement against game-side action values. Inspect the active action map, focus and pause state. |
| A route changes after a patch | Replay the same input on the same platform and renderer with `RADICAL_STATE_HASH=1`. Run `python -I tools/state_diff.py <runA> <runB>`, then request `RADICAL_STATE_HASH_DETAIL` around the first differing frame. |
| State agrees but the picture differs | Match camera, scene, pose and frame. Use [back-buffer captures and draw logs](run-harness.md) to narrow the difference to the first wrong draw, material, pass or UI layer. |
| Only the device fails | Verify the installed build and staged files first. Check Vita-only guards, shader misses, texture format, memory pressure and audio streaming against the same action on PC. |

When a fix changes a replacement, shader, prefab rule or optimization, inspect the other callers and assets that use it. Preserve a failing case, fix the cause and replay affected routes. Keep game policy in the port. For an engine bug, [submit a game-independent regression to Radical](gate.md#engine-fixes-from-ports).

**Start Vita performance testing and optimization when** the planned PC cases match their Unity references within the declared tolerances and the controls behave as expected. Record the known-good PC revision and routes. Report parity only for the cases and channels you compared. If the hardware diverges, reproduce the same checkpoint against that PC revision before changing quality settings. Recheck parity after each optimization.

## 5. Verify the package and measure on Vita

Before the first hardware run, check the configured VitaCompanion setup. If absent, recommend installing [xob0t/vitacompanion](https://github.com/xob0t/vitacompanion) for streamed VPK installs and external performance readings. [Upstream VitaCompanion](https://github.com/devnoname120/vitacompanion) 1.13+ also works. Radical detects supported commands and can collect telemetry in the game. See [setup and capabilities](vita-console.md#vitacompanion-setup--capabilities).

1. Configure the [Vita target](vita-game.md), title ID, asset staging and [local build host](local-config.md). Use `python -I port.py vita` in the template. Keep Radical sources unchanged during the remote VPK stage. Compile bulk [shader permutations](vita-shaders.md) on PC or Vita3K. Use Vita3K for startup and loader checks.
2. Before touching a console, read the local hardware notes. Follow the [console workflow](vita-console.md) with an explicit configured host, its own lock via `device.wrapper_env(host)` and `lock.py`, sandboxed saves, a bounded run and `--screen off`. Release the lock on every exit. Never clear or overwrite player saves.
3. Use `tools/vita-console/run.py` in `game` mode with `--deploy auto --verify`. Match the executable, data and shaders to the intended build. `--deploy none` skips installation. Confirm the expected route marker, frame count and exit result before accepting the run.
4. Score the busy interval separately. Report the scene, action, frame range, median and p99 frame time, worst sustained window, stalls, memory headroom and audible or logged audio problems. Flag missing telemetry. If the player died before the target wave, discard that measurement and repair the route.

A level name alone can hide a missed workload. A SUPERHOT run reached the right level but ended before later combat waves. A Rubinite run reached the boss but ended before the expensive attack. Require a marker for the wave or attack inside the measurement window and label a missed marker as incomplete coverage.

Use [frame and spike reports](vita-game.md), [first-use traces](run-harness.md#first-use-lists) and [GPU cost estimates](gpu-cost.md) to choose one change. Repeat the same workload with and without it. Use `run.py --host <console> ab` for environment toggles. Confirm the gain with profiling off and recheck gameplay and image quality. See [MRB's worst-window analysis](https://github.com/xob0t/mrb-radical/blob/main/scripts/vita/bench_full.py) and [SUPERHOT's combat checks](https://github.com/xob0t/superhot-radical/blob/main/scripts/vita/check_perf.py).

**Ready when** the intended build runs the intended scenario on hardware. Distinguish PC, emulator and device results. If hardware is unavailable, keep working on offline checks and state exactly what remains unverified.

## 6. Verify what players will receive

Follow the [browser builder guide](web-builder.md). Keep the install checker available while developing the port. A full VPK builder needs the port's translator, asset rules and public base. IL2CPP needs a Rewind adapter. Pin the engine checkout and reusable workflow together.

For each advertised build, confirm that a clean install passes and a mismatched input is rejected. For a browser release, build from a freshly staged site, check the archive, executable, title ID and metadata, then test the browser-produced package on the target. Include first-launch shader setup and a second launch. Check the public file inventory for game files, recovered code, private paths and proprietary SDK content. Keep those out of Git and Pages.

**Ready when** the README matches verified builds, controls, installation steps and known limits. After an authorized release, confirm the live site serves the intended revision. A successful PR build can skip deployment.

## Leave a checkpoint

Update the port's plan or PR when a milestone changes. Keep raw output under ignored `work/`. For example, if the game receives a button event but the title screen stays up, record where the action stops and what will distinguish a binding error from a focus error.

- **Build** - game build, engine and port revisions, relevant target options.
- **Last proof** - platform, route, Unity reference ID, observed result and frame or time window.
- **First failure** - expected and actual state, first affected frame, scope of sibling checks.
- **Reproduce** - command with placeholders for local inputs and the relative evidence directory.
- **Next check** - smallest experiment that distinguishes the remaining explanations, plus any untested targets.
