---
name: MassAITestSuite
purpose: 'Test host for MassAI-layer automation tests (behavior, navigation, AI replication, smart objects), built on the AITestSuite instant-test harness.'
status: experimental
status_remark: 'the System.Mass.Navigation.NavMesh tests and the System.Mass.SmartObjects.ZoneAnnotations tests'
---

## Usage Notes

- This is a test host with no runtime surface beyond the boilerplate `IMassAITestSuiteModule`; no consumer should depend on it. Its tests so far are the `System.Mass.Navigation.NavMesh.*` instant tests of `MassNavMeshNavigation` and the `System.Mass.SmartObjects.ZoneAnnotations.*` instant tests of `USmartObjectZoneAnnotations`; behavior and AI replication have none yet. The module exists so MassAI-layer coverage can link the MassAI runtime modules without pushing those dependencies onto the lower `MassEntityTestSuite`/`MassGameplayTestSuite`.
- Tests here use the `AITestSuite` harness (`IMPLEMENT_AI_INSTANT_TEST` / `FAITestBase` via `AITestsCommon.h`), matching the sibling `MassGameplayTestSuite`, not the Catch2/LLT harness some other Mass test modules use.

## Testing

Add cases as `Private/`-only `.cpp` files and run them via the Automation window or `RunEngineTests`. Reuse the generic Mass test scaffolding (`FExecutionTestBase`, the `FTestFragment_*` types) from `MassEntityTestSuite` rather than redeclaring it.

## Dependencies

Each MassAI runtime module in `.Build.cs` is a system under test, not infrastructure: a dependency here means coverage for that system. A test that would pull in modules unrelated to MassAI belongs in a suite local to that system, not here. `UnrealEd` is private and `bBuildEditor`-only.

## Adding new code

- Is the system under test a MassAI-layer system (behavior/StateTree, navigation, AI replication, smart objects)? Add a `Private/` test here.
- Is it reachable with only MassEntity-core or MassGameplay-layer dependencies? Put it in `MassEntityTestSuite` or `MassGameplayTestSuite` so this module stays scoped to MassAI.
- Does it need a reusable test fragment or the `FExecutionTestBase` scaffolding? Take it from `MassEntityTestSuite`; do not redeclare it here. Nothing goes in `Public/` beyond the existing module interface.

## See also

- `Engine/Plugins/Runtime/MassGameplay/Source/MassGameplayTestSuite/README.md` - sibling one-layer-down test suite using the same harness; the closest template for tests added here.
- `Engine/Source/Developer/MassEntityTestSuite` - owns `FExecutionTestBase` and the shared `FTestFragment_*` types to reuse.
- `Engine/Source/Developer/AITestSuite` - provides the `IMPLEMENT_AI_INSTANT_TEST` macro and `FAITestBase` machinery.
