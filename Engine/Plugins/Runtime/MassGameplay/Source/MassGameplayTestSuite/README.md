---
name: MassGameplayTestSuite
purpose: 'Automation tests for MassGameplay-layer systems (entity templates, character trajectory generation, spring movement, spawn point generators) built on the AITestSuite instant-test harness.'
status: experimental
status_remark: 'lives in the experimental MassGameplay plugin (IsExperimentalVersion=true, EnabledByDefault=false)'
---

## Purpose

Holds the automation tests for MassGameplay systems whose dependencies sit above the MassEntity core. It is a separate module from `MassEntityTestSuite` specifically so those tests can link `MassMovement`, `MassLOD`, `MassCharacterTrajectory`, `MassSpawner`, `ZoneGraph`, and `PoseSearch` without pushing those dependencies onto the core test suite. The module ships only an empty `IModuleInterface`; all content is test translation units in `Private/`.

## Usage Notes

- No consumer should take a dependency on this module; it is a test host with no runtime surface beyond the boilerplate `IMassGameplayTestSuiteModule`.
- Tests register under `System.Mass.*` (`System.Mass.EntityTemplate.*`, `System.Mass.CharacterTrajectory.*`, `System.Mass.Spawner.*`) via the `AITestSuite` `IMPLEMENT_AI_INSTANT_TEST` harness, not the Catch2/LLT harness some other Mass test modules use. The spawn point generator tests (`System.Mass.Spawner.ZoneGraphGenerator.*`, `System.Mass.Spawner.EQSGenerator.*`) derive from `FAITestBase` and call the generators directly. Most of the others derive from `FExecutionTestBase` (from `MassEntityTestSuite`) and drive processors directly through `UE::Mass::Executor::Run` against a hand-built `FMassEntityManager`, bypassing phase/tick registration - so a test exercises only the processors it runs, in the order it runs them.
- `System.Mass.CharacterTrajectory.MovementBenchmark` is a timing comparison (vanilla vs spring movement over 500 entities) that logs ms/frame and only asserts non-NaN/non-zero results; it sets no wall-clock pass/fail bar and will not catch a perf regression on its own.

## Testing

Cases live in `Private/` and run via the Automation window or `RunEngineTests`. Optimization-sensitive test bodies are wrapped in `UE_DISABLE_OPTIMIZATION_SHIP` to keep assertions debuggable in optimized builds; this is expected in test files.

## Dependencies

- Depends on the engine-level `MassEntityTestSuite` (`Engine/Source/Developer/`) for the shared harness: `FExecutionTestBase` and the `FTestFragment_*`/`FTestSharedFragment_*` types. Reuse those rather than redeclaring test fragments here.
- The rest of the dependency set (`MassMovement`, `MassCharacterTrajectory`, `MassLOD`, `MassSpawner`, `PoseSearch`) is the surface under test, not infrastructure. `ZoneGraph` is there for the lanes the `System.Mass.Spawner.ZoneGraphGenerator.*` tests build. Adding a dependency here means adding coverage for that system; a new subsystem that would pull in unrelated modules is better tested in a suite local to it.

## Adding new code

- Is the system under test reachable with only MassEntity-core dependencies? Then the test belongs in `MassEntityTestSuite`, not here. This module is for MassGameplay-layer coverage (movement, LOD, trajectory, templates, spawning).
- Need a generic Mass test fragment/tag or the `FExecutionTestBase` scaffolding? Use the types from `MassEntityTestSuite`; only add a reusable shared test type there, not here.
- Does it test MassAI, crowds, traffic, or another plugin not in the dependency list? It belongs in that plugin's own test suite; keep this module scoped to MassGameplay.
- Nothing goes in `Public/`; new tests are `Private/`-only `.cpp` files.

## See also

- `Engine/Source/Developer/MassEntityTestSuite` - engine-level sibling; owns `FExecutionTestBase` and the shared `FTestFragment_*` types these tests reuse.
- `Engine/Source/Developer/AITestSuite` - provides the `IMPLEMENT_AI_INSTANT_TEST` macro and `FAITestBase` machinery.
