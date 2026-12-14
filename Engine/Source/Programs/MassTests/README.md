---
name: MassTests
purpose: 'Standalone Catch2/LowLevelTests program that exercises the MassEntity runtime (entity manager, archetypes, queries, processors, observers, commands) headlessly, outside the editor.'
status: production
---

## Usage Notes

- This is a `TestModuleRules`/`TestTargetRules` Program target (`TestName = "MassEntity"`), built and run via the LowLevelTests/Catch2 harness, not the in-editor Automation window. It produces a standalone test executable, not a `.dll` linked into the engine.
- The runner forces `-nullrhi -unattended` and mocks the environment (`bMockEngineDefaults`, `bUsePlatformFileStub` in `MassTests.Target.cs`); there is no rendering, cooked content, or real platform file. The global group bootstrap runs `InitAll` and explicitly loads only the `MassEntity` module - a test needing another Mass module must load it and add the `.Build.cs` dependency.
- The cases in `Private/` are hand-written ports of the UE Automation tests in `Engine/Source/Developer/MassEntityTestSuite`, which stay the source of truth. Nothing converts them mechanically: a behavioral test change is made in `MassEntityTestSuite` and its port here is updated by hand in the same change.
- The model-based tests (`Mass*ModelTest.cpp`) are the exception: each one's model and driver is a single `.inl` in `MassEntityTestSuite/Private/ModelTests`, included here by relative path, and only the test cases are written per suite. Change a model there, not here.
- Cases live in the `UE::Mass::LLT` namespace and use `TEST_CASE_METHOD` against the fixtures in `MassEntityLLTFixture.h` (`FMassLLTFixture` -> `FMassLLTEntityFixture` -> `FMassLLTProcessingPhasesFixture`). Prefer extending these over constructing an `FMassEntityManager` by hand, so concurrent-reserve vs single-threaded storage selection stays consistent. Shared test types live in `MassEntityLLTTypes.h` / `MassEntityLLTProcessors.h` - LLT-prefixed mirrors of the `UMassTestProcessorBase` family on the Automation side.

## Testing

- The whole module *is* the test program; there is no separate test directory. Cases that exercise `Debug*` entry points are gated on `WITH_MASSENTITY_DEBUG`; storage-init selection is gated on `WITH_MASS_CONCURRENT_RESERVE`. A case relying on either must compile and pass with the macro off.

## Dependencies

- Depends only on `Core`, `CoreUObject`, `Engine`, `MassCore`, `MassEntity`. Keep it narrow: this program is the low-level guard on `MassEntity` itself, so pulling in higher-level Mass modules would slow the build and blur what a failure points at. Tests for those modules belong with their own suites.

## Adding new code

- Authoring a new behavioral test? Add it in `MassEntityTestSuite` first, then write its Catch2 port here alongside it. An expected ensure is declared with `FEnsureScope` here, not with `MASS_SCOPED_ENSURE_TEST`.
- Need a new shared fragment/tag/processor? Add it to `MassEntityLLTTypes.h` / `MassEntityLLTProcessors.h` (keep the `LLT` prefix and mirror the Automation-side type), not inline in a single `*Test.cpp`.
- Test needs a UWorld, rendering, or cooked assets? It does not belong here - the target runs `-nullrhi` with a stubbed platform file and mocked engine defaults.
- Reaching into Mass runtime internals? Confirm the header is under `Mass/MassCore/Internal` (already on the include path) rather than re-exposing a private type.

## Deviations

- `PrivateIncludePaths` reaches into `Mass/MassCore/Internal` so low-level tests can white-box archetype-internal data structures. Reason: this program deliberately tests the Mass runtime internals; the coupling is the point, not an accident to refactor away. Production code must not take it.
- `bAllowUETypesInNamespaces = true`. Reason: test types and fixtures are declared inside the `UE::Mass::LLT` namespace, which UHT otherwise disallows for reflected types.

## See also

- `Engine/Source/Developer/MassEntityTestSuite` - the UE Automation suite these Catch2 cases are ported from by hand; author behavioral tests there.
- `Engine/Source/Runtime/Mass/MassCore` and `Engine/Source/Runtime/MassEntity` - the modules under test; MassCore's public/internal split governs what these tests may touch.
