---
name: MassCharactersTestSuite
purpose: 'Long-lived automation harness for MassCharactersRuntime behavior that needs a world: processors, subsystems and their delegates. QA regressions for MassCharacters land here.'
status: experimental
status_remark: 'test-only module of the experimental MassCharacters plugin'
---

## Usage Notes

- Test-only. The module-interface `.cpp` is an empty `IModuleInterface` stub, and there is no `Public/` surface.
- No other module should depend on it.
- The sources and dependencies are engine-only: the MassCharacters and MassIrisReplication plugins plus engine modules, including `MassEntityTestSuite` for the test world.
- The test world still instantiates the host project's world subsystems, so their Error or ensure output fails tests. See [PIE world constraints](#pie-world-constraints).
- MassCharacters is `EnabledByDefault: false`. `Found 0 automation tests` means the plugin is not enabled for the project.

## Layout

- `Private/MassCharactersTestFixtures.h/.cpp` hold the shared fixtures.
  - `FCharacterTestBase` owns a PIE world per test, its entity manager, `UMassCharacterSubsystem`, and the client or server net subsystem for its net mode.
  - Its helpers are generic: `CreateEntity(Types, InitialFragments, SharedFragments)`, client and server proxies, `GetProcessor<T>` / `RunProcessor`, `AdvanceWorldTime`, command flushing, and tag and fragment access.
  - Misuse adds a test error and returns null or false. Helpers do not crash the run.
- One `.cpp` per area, named `MassCharacter<Area>Test.cpp`, with tests named `System.Mass.Characters.<Area>.<Behavior>`.
  - Areas: `Harness`, `VisInit`, `NetId`, `ISKMDataAsset` (the `UMassCharacterISKMDataAsset::IsDataValid` MinimumAllowedLOD checks), `VisLOD` (the visualization LOD frustum margin).
- `Private/MassRepresentationAttachmentTest.cpp` hosts `System.Mass.Representation.Attachment.*`, which drive `UMassVisualizationComponent`
  directly. They live here because this suite already depends on MassRepresentation.
- `Private/MassRepresentationMinimumAllowedLODTest.cpp` hosts `System.Mass.Representation.MinimumAllowedLOD.*`, the ISKM floor applied at component construction and
  by `RefreshInstancedSkinnedMeshMinimumAllowedLOD` and `mass.representation.ISKM.ForceMinimumAllowedLOD`. Non-shipping only, like the refresh.
- Area-specific setup lives in an area base in the area's `.cpp`, such as `FVisInitTestBase` (visualization entity compositions, the fallback desc,
  `BindVisualization`, `RunRenderFrame`).
- Test-only UObjects live in `Private/MassCharacter<Area>TestTypes.h/.cpp`. `UMassCharacterBindVisualizationTestProcessor` calls
  `UMassCharacterSubsystem::BindVisualization` the way a game processor does and records each result. Tests run it by hand.
- Client object reference apply is MassIrisReplication behavior. It lives in `MassIrisReplicationTestSuite` as `System.Mass.IrisReplication.ObjectRefApply.*`.

## How the fixture works

- `SetUp` empties `UMassCharacterSettings::CharacterEntityConfigsToRegister` through a scoped guard, so project entity configs stay out of test worlds.
- `TearDown` restores those configs, even when `SetUp` fails partway.
- The world comes from `UE::Mass::Testing::FScopedTestWorld` in `MassEntityTestSuite`, which `MassIrisReplicationTestSuite` uses too.
- The world's net mode is set before `InitWorld`, so the world creates the subsystems a game world of that mode would.
- `InitializeActorsForPlay` and `BeginPlay` then run, which is when `UMassCharacterSubsystem` subscribes to the net subsystems.
- `SetUp` checks each subscription with `IsBoundToObject`, so tests on those paths cannot pass vacuously.
- `NeedsPhysicsScene()` decides whether the world gets scenes and a physics scene. It defaults to true for server net modes, whose engine subsystems create physics callbacks at begin play. Override it in a derived fixture to change that.
- `CreateEntity` writes `InitialFragments` inside the creation context, so add observers see the test's values.
- `SetUp` flushes commands, so `HasPendingCommands()` is a reliable "nothing was deferred" check.
- Desc registration needs no RHI and no scene. A transient `USkeletalMesh` is enough for a valid handle.
- `FVisInitTestBase::RunRenderFrame` drives one frame of instance placement: `BeginVisualChanges` starts the frame, the processors batch
  transforms, and `EndVisualChanges` adds instances and removes the ones no entity updated.
  A desc registered on the game thread is built before registration returns when
  `UMassVisualizationComponent::CanConstructSkinnedMeshComponentsNow` allows it, and at the next `BeginVisualChanges` otherwise.
  - A client test world has no scene, so components register without render state.
  - Test meshes have no animation provider, so nothing allocates tracks. `GiveStandInTrack` adds an entry to a component's entity-to-track map,
    which is all the track release path reads.
  - `RunRenderFrame(EFrameBinding::GameThenVisInit)` runs the game binding processor before VisInit, for attachment set tests.
- Tests may run a full garbage collection. The world, fixture processors and `NewAutoDestroyObject` objects are rooted and survive it.
  Objects created with plain `NewObject` and held only on the stack are collected.
- Attachment tests need a parent with the attach bone. `FCharacterTestBase::MakeTransientMeshWithBone` adds `AttachBoneName` as the one root
  bone of a transient mesh, and `MakeBodyDataAsset` builds bodies from such meshes.
- `FCharacterTestBase::FindDescMeshSharedData` and `FindInstanceId` read a desc's components on the character subsystem, so the VisInit and
  representation attachment tests share them.

## Time control

- The world is never ticked, so only instant tests exist.
- `RunProcessor<T>(DeltaSeconds)` runs one processor with the given delta time and flushes its deferred commands.
- `AdvanceWorldTime(Seconds)` moves `UWorld::TimeSeconds`, `UnpausedTimeSeconds` and `RealTimeSeconds`. Processors that read `GetTimeSeconds()` see the new value.

## PIE world constraints

- Editor only. `UWorld::SetPlayInEditorInitialNetMode` exists only `WITH_EDITOR`.
  - World tests compile under `WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS`.
  - They register with `WorldTestFlags` (`EditorContext | EngineFilter`).
- Every world subsystem in the host project spins up for the test world.
  - Their Log and Warning lines are noise.
  - An Error-level log or ensure from any of them fails the running test.
  - For known host noise, register the message with a negative occurrence count, for example `AddExpectedErrorPlain(Text, EAutomationExpectedErrorFlags::Contains, -1)`. Negative counts are matched and silently ignored, so they never fail the test.
- When `bSuppressLogWarnings` is true in the automation settings, unexpected warnings are dropped before the test counts them. Expected-message matching still sees them, which is what `AddExpectedErrorPlain` relies on.
- NetIDs come from a process-wide counter in `UMassNetworkSubsystem`, shared by every test in the run.
  - Never assume which values the counter has or has not issued.
  - Use high sentinel values (the existing tests use `0xFFFFFFxx`) for IDs a test writes itself.
  - On servers, an observer assigns a fresh NetID whenever an `FMassNetworkIDFragment` is added. Read it back instead of presetting it.

## Adding a test

- **QA regression in an existing area:** add a struct to that area's `.cpp`, derived from the area's base or from `FCharacterTestBase`.
  - Name the struct `F<Area><Behavior>Test` and the test `System.Mass.Characters.<Area>.<Behavior>`, after the behavior it pins.
- **New area:** add `Private/MassCharacter<Area>Test.cpp` with the namespace `UE::MassCharacters::Tests::<Area>`.
  - Add an area base derived from `FCharacterTestBase` if several tests share setup.
- **Server-side behavior:** set `WorldNetMode` in the derived fixture's constructor.
- **Logs emitted during world creation:** override `SetUp`, add the expectation, then call `FCharacterTestBase::SetUp()`.
- **Fixture helpers stay generic.** Add to `FCharacterTestBase` only what serves more than one area. Keep everything else in the area base.
- **Logs from the code under test:** register every warning or error with `GetTestRunner().AddExpectedErrorPlain(Text, EAutomationExpectedErrorFlags::Contains, Count)` before it fires.
  - Use an exact count when the behavior is "logs once", since that is what pins it.
- **World-free logic** (pure functions, snapshot buffers, selection math) goes in `MassCharactersRuntime/Private/Tests`.

Minimal skeleton:

```cpp
// Copyright Epic Games, Inc. All Rights Reserved.

#include "MassCharactersTestFixtures.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::MassCharacters::Tests::MyArea
{

struct FMyAreaDoesTheThingTest : FCharacterTestBase
{
	virtual bool InstantTest() override
	{
		const FInstancedStruct InitialFragments[] = { FInstancedStruct::Make(FMyFragment()) };
		const FMassEntityHandle Entity = CreateEntity({}, InitialFragments);
		AITEST_TRUE("The processor is expected to run", RunProcessor<UMyProcessor>());
		const FMyFragment* const Fragment = GetFragment<FMyFragment>(Entity);
		AITEST_TRUE("The processor is expected to do the thing", Fragment && Fragment->bDone);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FMyAreaDoesTheThingTest, "System.Mass.Characters.MyArea.DoesTheThing", WorldTestFlags);

} // namespace UE::MassCharacters::Tests::MyArea

UE_ENABLE_OPTIMIZATION_SHIP

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
```

## Running headless

- Run from the workspace root.
- Never pass `-NoShaderCompile`. The editor then fails in `EditorInit` with a `NotNull.cpp` fatal error before any test runs.
- Read results from the `-abslog` file, since stdout stops early.
- Use the `-Cmd` binary of the editor configuration you built, for example `UnrealEditor-Win64-DebugGame-Cmd.exe`.

```
Engine/Binaries/Win64/UnrealEditor-Cmd.exe <Project>.uproject -ExecCmds="Automation RunTests System.Mass.Characters;Quit" -unattended -nopause -nosplash -nullrhi -UserDir="<Workspace>/Saved/TestUserDir" -abslog="<Workspace>/Saved/TestUserDir/AutomationRun.log"
```

- **One test:** pass its full name as the filter, for example `Automation RunTests System.Mass.Characters.VisInit.BindsDataAssetKey`.
- **Several filters:** join them with `+`, for example `System.Mass.Characters+System.Mass.IrisReplication`.
- **Filter scope:** `System.Mass.Characters` also matches:
  - the world-free tests in `MassCharactersRuntime/Private/Tests`;
  - tests in other plugins that share the prefix.
- **Engine-only runs:** list the areas explicitly, for example `System.Mass.Characters.VisInit+System.Mass.Characters.NetId+System.Mass.Characters.Harness+System.Mass.Characters.BufferedInterp`.
- **Checking a run:**
  - `Found <N> automation tests` lists what will run.
  - Count `Test Completed. Result={Success}` and `Result={Fail}`.
  - `TEST COMPLETE. EXIT CODE: 0` confirms the run finished cleanly.

## Known gaps

- `UMassCharacterPawnReplicationFilterProcessor` is untested. Its `Execute` ensures on a real `UReplicationSystem`.
- Unexpected warnings cannot be asserted on while `bSuppressLogWarnings` is true.
- The order in which the character and client net subsystems deinitialize is undefined, so unsubscription on world teardown is untested.

## Dependencies

- `MassCharactersRuntime`, the module under test.
- `MassIrisReplication`, for net subsystems and proxies.
- `MassSpawner`, for entity templates and traits.
- `MassMovement`, for a transform-supplying trait in template tests.
- `MassRepresentation`, `MassLOD`, `MassNetwork`, `MassCommon`, `MassEntity` and `MassCore`.
- `AITestSuite`, for the harness.
- None of these may leak back into the runtime module.

## See also

- `../MassCharactersRuntime` - the module under test.
- `Engine/Plugins/Experimental/MassIrisReplication/Source/MassIrisReplicationTestSuite` - the module this one is modeled on.
