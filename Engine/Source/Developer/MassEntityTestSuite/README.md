---
name: MassEntityTestSuite
purpose: 'Automation tests for the MassEntity/MassCore runtime, plus the shared test harness (fragments, fixtures, test processors) reused by every downstream Mass test module.'
status: production
---

## Usage Notes

- `Public/MassEntityTestTypes.h` is a reused surface, not a closed test bag. `MassGameplayTestSuite` and `MassIrisReplicationTestSuite` take a public dependency on this module for its fixtures (`FExecutionTestBase` -> `FEntityTestBase` -> `FProcessingPhasesTestBase`) and canonical element types (`FTestFragment_*`, `FTestTag_*`, `FTestSharedFragment_*`, `UMassTestProcessor_*`). Changing or removing a public type here can break those modules - treat it as public API.
- Tests are UE Automation cases authored with `IMPLEMENT_AI_INSTANT_TEST` / latent variants (from the `AITestSuite` dependency), registered under `System.Mass.*`. They are not Catch2/LLT cases.
- `FExecutionTestBase::SetUp()` selects the entity-manager storage init path on `WITH_MASS_CONCURRENT_RESERVE`; a fixture-level change must keep both storage configurations working.
- `Public/MassEntityTestWorld.h` holds `UE::Mass::Testing::FScopedTestWorld`, a never-ticked PIE world per test in a chosen net mode, with an optional physics scene. Editor only (`WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS`), since the PIE net mode can only be set in the editor. `MassIrisReplicationTestSuite` and `MassCharactersTestSuite` build their world fixtures on it.
- Use `MASS_SCOPED_ENSURE_TEST(Text, Count)` to assert on expected ensures/checks inside a scope rather than letting them fail the run.
- Much coverage is gated on `WITH_MASSENTITY_DEBUG` because it relies on `FMassEntityManager` debug introspection; those cases do not run where that macro is off.

## Testing

- Tests live in `Private/` (core MassEntity behavior), `Private/Coverage/` (focused per-API coverage), and `Private/StressTests/` (high-volume/scaling cases). Run them from the editor Automation window or `RunEngineTests -testfilter="System.Mass"`.
- The standalone `Engine/Source/Programs/MassTests` Catch2/LLT program mirrors these cases for low-level-test runs. Author tests here as Automation first: this suite is the source of truth. **There is no converter - the Catch2 peers are ported by hand**, so adding or changing a case here leaves the mirror stale until someone ports it. The contract for doing that, including which mechanisms cannot be replicated in Catch2 and how to annotate the ones that cannot, is `MassTests_ConversionGuide.md`.
- The model-based tests (`Private/Mass*ModelTest.cpp`) share code with the mirror instead of being ported: the model and the driver of each are one `.inl` under `Private/ModelTests/`, which `MassTests` includes by relative path, and each suite keeps only its test cases. Such an `.inl` has to compile in both targets, so it uses no automation or Catch2 macro and only test types both suites define under the same name.
- Some cases are deliberately automation-only, because the mechanism they rely on has no Catch2 equivalent (`testableCheckfReturn` recovery, `FBreakpoint::DebugBreak`, `UWorld`/`GEngine`, and ensures raised on worker threads). Those carry a comment saying so, and their disabled peers point back here. If you touch such a case, it is the only live coverage of that behavior.

## Dependencies

- `AITestSuite` is a public dependency because the test bases derive from its types and the harness is re-exported; it cannot be demoted to private without breaking consumers. `MassCore`/`MassEntity` are the systems under test.
- `UnrealEd` is pulled in privately only under `bBuildEditor`; keep editor-only test scaffolding behind that guard so the harness stays usable in non-editor test targets (the `MassTests` program builds without `UnrealEd`).

## Adding new code

- Adding a reusable test type (fragment, tag, processor, fixture)? It goes in `Public/MassEntityTestTypes.h` so other Mass test modules can share it. Editor-only scaffolding such as `FScopedTestWorld` can have its own public header behind `WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS`. A type used by exactly one test file belongs in that `.cpp`.
- Writing a functional test of MassEntity/MassCore behavior? Add a `.cpp` under `Private/`; coverage-completeness cases under `Private/Coverage/`; scaling cases under `Private/StressTests/`.
- Testing a non-trivially-copyable fragment? Specialize `TMassFragmentTraits<...>` with `AuthorAcceptsItsNotTriviallyCopyable = true`, matching the existing examples.
- Does a public type need `MASSENTITYTESTSUITE_API`? Only if referenced across the module boundary (from another test module); out-of-line members called from other modules need the export or they fail to link.

## See also

- `../../Programs/MassTests` - standalone Catch2/LLT program holding the hand-ported peers of these tests, compiled against MassEntity's `Internal/` headers.
- `../../../Plugins/Runtime/MassGameplay/Source/MassGameplayTestSuite` - sibling test module consuming this harness for MassGameplay-layer tests.
- `../../../Plugins/Experimental/MassIrisReplication/Source/MassIrisReplicationTestSuite` - sibling test module consuming this harness for Mass replication tests.
