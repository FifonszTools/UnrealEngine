# NetPhysics tests: which group answers which question, and how to run it

One manifest, `groups.json`, lists every group of the networked physics test suite whatever runs it. One script,
`run_netphysics_tests.py`, runs a selection and prints one summary.

## Build

| What | Line (from the workspace root) | Needed for |
|---|---|---|
| The editor of a project that enables the `NetPhysicsTests` plugin | `Engine\Build\BatchFiles\RunUBT.bat -Target="<Project>Editor Win64 Development" -Project=<path to .uproject>` | Every automation group |
| HeadlessChaos | `Engine\Build\BatchFiles\RunUBT.bat HeadlessChaos Win64 Development` | `Solver.Rewind` |
| ChaosPhysicsTests | `Engine\Build\BatchFiles\RunUBT.bat ChaosPhysicsTests Win64 Development` | `Solver.FrameRatio` |

The plugin is off by default: a project lists `NetPhysicsTests` in its `.uproject`. It needs no other plugin. The
Scene Graph cases live in a second plugin, `NetPhysicsEntityTests`, which a project lists as well when it wants them.
The Cadence drivers and cases live in a third, `NetPhysicsCadenceTests`, listed the same way.
The cases of the engine's own consumers (Chaos Mover, its pathed movement, the modular vehicle, the wheeled vehicle's data
types) live in a fourth, `NetPhysicsConsumerTests`, listed the same way; it enables the consumer plugins it needs.

## Run

```
run_netphysics_tests.py --list
run_netphysics_tests.py --project <path to .uproject> --tier smoke
run_netphysics_tests.py --project <path to .uproject> --tier smoke --repeat 3
run_netphysics_tests.py --project <path to .uproject> --groups Flow.Resim,Flow.Tick
run_netphysics_tests.py --groups Solver
run_netphysics_tests.py --project <path to .uproject> --tier full --report <folder>
run_netphysics_tests.py --project <path to .uproject> --tier pending
```

- `--project` can also come from the environment variable `NETPHYSICS_TEST_PROJECT`. The editor is
  `<project folder>\Binaries\Win64\<Project>Editor-Cmd.exe` unless `--editor-cmd` names another.
- `--groups` takes group names; a name selects its sub-groups (`Flow` selects `Flow.*`), `all` selects everything.
- `--tier` is `smoke`, `full`, `nightly` or `pending`. Without it every group but the pending one is selected.
- `--drivers` and `--hosts` keep the groups, and inside them the test paths, of those drivers and hosts.
- `--repeat N` runs the automation groups N times and compares the recorder hash of every case between the runs.
- Logs and reports go to `--report`, or to a new temporary folder that the first output line names.

## Reading the summary

- One line per group: tests passed, failed, with warnings, disabled, seconds, and a status.
- `NOT RUN` means the group did not run: its executable is not built, no project was given, or its filter
  matched no test in that editor. It is never counted as passed.
- A test that passes with a warning fails its group.
- Exit code 0: every selected group ran and passed. 1: a failure, a warning or a recorder hash that differs
  between runs. 2: nothing failed, but a group did not run.
- The pending tier is reported only. It lists each case with its kind, side and reason, says which still fail and
  which now pass, and never changes the exit code. A case that now passes is ready to leave the pending list.
- A group's known failing tests are disabled GoogleTest tests that assert intended behaviour the code does not
  have; the summary names them and `--list` says what each contradicts. Run one with
  `HeadlessChaos.exe --gtest_filter=<test> --gtest_also_run_disabled_tests`.

## Groups

`run_netphysics_tests.py --list` prints the table with filters. What each group answers:

| Group | Runs in | Tier | Answers |
|---|---|---|---|
| `Kit` | editor | smoke, full | Does the kit itself work: pending routing, settings scope, checks and controls, the fixture tick |
| `Flow.Setup` | editor | smoke, full | Are the worlds set up for networked physics: rewind callback, rewind data, tick offset, replication status; and what switches it off: history capture alone, no fixed step, the history length |
| `Flow.Tick` | editor | smoke, full | Is a client's physics frame mapped to the server's and does the client lead by lag plus buffer: steady state, clock drift, lag changes, hitches, lost handshake, late join, frame rates, an externally driven offset, pause and slow motion, the step cap |
| `Flow.Movement` | editor | smoke, full | Does the server stamp the state it replicates with the frame it belongs to, per replication mode |
| `Flow.Modes` | editor | smoke, full | Does each replication mode correct a body, per machine and when switched at runtime; which fallback runs and what the status says; mixed modes in contact; a custom replication through the factory |
| `Flow.Resim` | editor | smoke, full | Does a client resimulate only when it diverged, from the right frame, once, and agree with the server afterwards: thresholds, merged requests, cooldown and guard, the step gate, island neighbours, bodies spawned or toggled inside the window, forced resims, runtime correction |
| `Flow.Error` | editor | smoke, full | Is the pose the game thread shows continuous across a resimulation: the error offset, its decay, its limits, and what a consumer's outputs look like |
| `Flow.NpcRegister` | editor | smoke, full | Does the network physics component register its data and its physics thread half in every way a game registers it, on both data models, and stop cleanly |
| `Flow.NpcRoles` | editor | smoke, full | Which callback does the network physics component make on the server, the owner and an observer, on which step and in which order, on both data models; server-driven pawns, possession changes, relaying |
| `Unit.Settings.Existing` | editor | full | Existing engine tests of the network physics settings component, kept under their own names |
| `Unit.Snapshot.Existing` | editor | full | Existing engine tests of the network physics snapshot, kept under their own names |
| `Unit.ModularVehicleInput` | editor | full | Existing tests of modular vehicle input serialization, kept under their own names |
| `Solver.Rewind` | HeadlessChaos | full | Does the solver rewind and resimulate: idempotence per scene, sync state after a resim, request and refusal rules, the valid-frame search, commands and callbacks in a resim, particle life inside the window, targets, coalescing, bubble, the driver seam, the step gate, history resize, determinism of a run |
| `Solver.FrameRatio` | ChaosPhysicsTests | full | Existing unit tests of the client physics frame ratio conversions |
| `Unit.History` | editor | smoke, full | Does the rewind history record, extract, interpolate, merge and resize as specified |
| `Unit.Actions` | editor | smoke, full | Does the action history add, deduplicate, wrap, match and claim as specified |
| `Unit.Serialize` | editor | smoke, full | Do the legacy proxies, the stateful delta and the payload collections survive a round trip, with the bit counts and limits specified |
| `Unit.Snapshot` | editor | smoke, full | Does the snapshot keep slot generations, the component limit and the size limit |
| `Unit.Movement` | editor | smoke, full | Does replicated movement survive a round trip per quantization level on both serializers, and the teleport sequence its 3 bits |
| `Unit.Math` | editor | smoke, full | Do input decay, input count, input buffer target, time dilation, server catch-up, post-resim error decay, replication LOD zones and the quantization grid follow their formulas |
| `Unit.Settings` | editor | smoke, full | Do the settings overrides, the data asset copy and the late physics state behave as specified |
| `Unit.Callback` | editor | smoke, full | Do rewindable sim callbacks register in order, get their inputs once, and merge their rewind requests |
| `Scenario.Interact` | editor | smoke, full | Does a pawn pushing, hitting and being hit by simulated bodies stay inside the judged ceilings on the owner and the observer, and converge |
| `Flow.Lod` | editor | smoke, full | Does the replication LOD put each body in the zone its distance to the focal particle gives, and what does each zone cost |
| `Flow.Bubble` | editor | smoke, full | Does a bubble resimulation resimulate the bodies inside the bubble only and leave the others where they were |
| `Flow.Coalescing` | editor | smoke, full | Does a coalesced resimulation end where the full one ends, and how many resimulations does one correction take |
| `Flow.Quantization` | editor | smoke, full | Does per-step quantization keep registered bodies on the grid on every machine and remove resimulations from rounding |
| `Robust` | editor | full | What holds with the physics steps on worker threads, and does a run repeat |
| `Flow.ResimSafe` | editor | smoke, full | What does gameplay code see across a resimulation: commands, callbacks, events, forces, fields |
| `Flow.Life` | editor | smoke, full | Do spawn, pooling, attach, ownership, disconnect and physics-state changes keep a body's flow right |
| `Flow.Transport` | editor | smoke, full | Does every replicated channel of the network physics component carry to each machine what the sender held for each frame, on Iris and on the generic system |
| `Flow.Actions` | editor | smoke, full | Is a networked action applied once on its frame on every machine, forward and across a resimulation, and what happens at the limits |
| `Entity` | editor | smoke, full | Do Scene Graph entity bodies get the same flow as actor bodies: the bridged replication component, teleports, writes, lifecycle, joiners, movers |
| `Cadence` | editor | full | Does networked physics keep working where Cadence ticks the world: engage and disengage, a resimulation Cadence steps, predicted game-thread code that writes to physics, who decides a resimulation, tick offset and buffer ownership, history sizes, kinematic platforms |
| `Scenario.World` | editor | full | Do the stands of the manual test map end in the same place on every machine in Default, PredictiveInterpolation and Resimulation |
| `Flow.Teleport` | editor | smoke, full | Is a teleport one jump on every machine, without smoothing through the space between and without a fight with prediction |
| `Flow.Sleep` | editor | smoke, full | Do sleep and wake agree across machines, and what does a sleep mismatch cost |
| `Flow.NpcInput` | editor | smoke, full | Does every input of the owner reach the server and the observers once, with holes, validation, hostile frames and redundancy handled as specified |
| `Flow.NpcState` | editor | smoke, full | Does the component state reach the clients, and is it applied and compared in a resimulation as specified |
| `Scenario.Pawn` | editor | smoke, full | Does a driven pawn stay inside the judged ceilings on owner and observer through holds, taps, jumps, hitches, platforms and respawns, on both data models |
| `Scenario.Gameplay` | editor | smoke, full | Do the gameplay patterns of the tutorial and the frame-synced devices land on the same server frame everywhere and converge |
| `Perf` | editor | nightly | What do a resimulation, the bubble, coalescing, a pawn's replication and the component cost: counts that repeat and wall-clock times, reported without a pass criterion |
| `Consumer` | editor | full | Do cluster unions, geometry collections and character-movement pawns behave beside predicted bodies: riding, breaking, children, push forces, based movement |
| `Consumer.Engine` | editor | full | Do the engine's own consumers keep their network physics right on a server, the owner and an observer: a Chaos Mover character, a Chaos Mover pathed platform, a Chaos modular vehicle, and the wheeled vehicle's data types (plugin `NetPhysicsConsumerTests`) |
| `Pending` | editor | pending | Which cases known to fail still fail, by reason and side, and which now pass |

- `Flow.*`, `Scenario.*`, `Robust` and `Consumer` cases with a body run once per registered host; today the hosts are
  `Actor` (this plugin) and `Entity` (plugin `NetPhysicsEntityTests`, Scene Graph entities; the `Entity` group and the
  Entity variants of shared cases exist only where that plugin is enabled).
- The driver `Stock` steps each world's solver inline, so a run repeats and every case has a recorder hash. The driver
  `StockThreaded` (physics steps on worker threads) is used by the `Robust` cases that name it; under it only
  invariants hold from run to run.
- The drivers `CadenceFixed`, `CadenceVariable` and `CadenceOff` (plugin `NetPhysicsCadenceTests`) tick the worlds
  through the Cadence test fixture with Cadence in Fixed Tick, in Variable Tick, or off. They are registered on
  request: the `Cadence` group names them, and `-NetPhysicsTestDrivers=CadenceFixed,CadenceVariable` on the editor's
  command line adds the named ones to the drivers every other case runs under, for that run.
- `Perf` has no pass criterion: it logs counts that repeat (`Count.*`, hashed), real times (`Wall.*`) and bytes
  (`Net.*`). Its cases carry the automation flag `PerfFilter` and run in the `nightly` tier or by name.
- Cases known to fail are routed to the pending root by the table in `NetPhysTestPending.cpp` (with
  `NetPhysTestPendingUnit.inl` and, for Entity-host variants of shared cases, the generated
  `NetPhysTestPendingEntity.inl`). Each entry says what the case asserts and what was measured instead.

## Automation paths

```
NetPhysics.Kit.<Test>
NetPhysics.Unit.<Area>.<CaseId> <Case name>
NetPhysics.Flow.<Area>.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Flow.<Area>.<Host>.<Driver>.<CaseId> Control
NetPhysics.Scenario.<Area>.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Robust.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Perf.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Consumer.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Consumer.Engine.<Area>.<Host>.<Driver>.<CaseId> <Case name>
NetPhysics.Entity.<Driver>.<CaseId> <Case name>
NetPhysicsPending.<the same path>
```

- A case without a body has no host segment. A filter on a case id selects the case and its control.
- A control runs the case with the mechanism under test switched off and passes when exactly the checks it names
  failed. The log line `ControlPassed Path=... Failed=...` lists them.
- A case logs its judged numbers as `Value Path=<path> <key>=<value>`, its recorder hash as
  `RecorderHash Path=<path> Hash=<hex> Rows=<n>` and its time as `CaseSeconds Path=<path> Seconds=<s>`.
- A warning or an error logged while a case runs fails it, unless the case declared it with
  `AddExpectedMessagePlain`.

## Running a group by hand

```
<Project>Editor-Cmd.exe <path to .uproject> -ExecCmds="Automation RunTests NetPhysics.Flow.Resim; Quit" -TestExit="Automation Test Queue Empty" -ReportExportPath=<folder> -unattended -nopause -nullrhi -NoSound -nosplash -NoVerifyGC -log -abslog=<log file>
Engine\Binaries\Win64\HeadlessChaos\HeadlessChaos.exe --gtest_list_tests
Engine\Binaries\Win64\HeadlessChaos\HeadlessChaos.exe --gtest_filter=AllTraits.RewindTest_*:AllTraits.DeterministicSim_*
```

- The automation filter is a substring of the test path; several are joined with `+`. A filter that matches
  nothing reports no failure, so compare the number of tests that ran with the number expected.
- Do not put a console variable in `-ExecCmds` before `Automation RunTests`: the editor then idles with no test
  run. A case sets what it needs through the fixture's settings scope.
- Run `HeadlessChaos.exe` from its own folder. Its unfiltered suite stops at `AllTraits.EventTestBuffer`; exclude
  those tests with `--gtest_filter=*-AllTraits.EventTestBuffer*:EngineInterface.*`.
