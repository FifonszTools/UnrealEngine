---
name: MassGameplayEditor
purpose: 'Editor-only support for Mass entity configs and traits: property-panel section mappings, a trait->fragment index that drives Message Log validation fixes, and editor-time Mass entity/actor subsystems.'
status: experimental
status_remark: 'lives in the experimental MassGameplay plugin (IsExperimentalVersion=true, EnabledByDefault=false)'
---

## Usage Notes

- The module has no general callable API. It does its work in `StartupModule` (registering `PropertyEditor` "Mass" section mappings for `MassSpawner`/`MassAgentComponent` and force-loading `MassEntityEditor`) and exposes a few editor subsystems plus the `UE::Mass::Editor::GetTraitsNameAddingElements` free function. Runtime modules that need it load it via `DynamicallyLoadedModuleNames` (see `MassSpawner`), not a hard link.
- `UMassTraitRepository` answers "which trait classes supply element X" for the entity-config UI and drives the Message Log fixers raised in response to `FMassDebugger::OnDebugEvent`. Its index is built lazily on first query, and most of its behavior is compiled out unless `WITH_MASSENTITY_DEBUG`; expect empty results in non-debug editor builds.
- Building that index spins up a dedicated `EWorldType::Inactive` investigation world and runs each `UMassEntityTraitBase` CDO's `BuildTemplate` against it to discover the fragments a trait adds. A query therefore has a one-time cost and creates a hidden world. `UMassDebugEntitySubsystem` exists only to attach to that world (its `ShouldCreateSubsystem` returns true for no other outer); do not repurpose it as a general editor entity subsystem.
- `UMassActorEditorSubsystem` wraps an `FMassActorManager` bound to the editor `FMassEntityManager` (from `UMassEntityEditorSubsystem`), giving editor tooling actor<->entity mapping outside PIE.

## Testing

Automation tests live in `Private/Tests`: `System.Mass.Debug.EntityRange`, `System.Mass.Debug.VisualizerLevelPlacement` and the `System.Mass.Editor` group (`DebuggerSubsystem`, `DebugLoggingSwitches`, `AgentComponentInfo`, `Debugger.UnlistedEnvironment`, `EntityConfigSubsystem.AssortedFragments`). None of them covers `UMassTraitRepository`: the trait-suggestion and fixer paths are exercised manually through the entity-config editor and Message Log; validate changes to `OnDebugEvent` fixer construction against a config with a deliberately unsatisfied trait dependency.

## Dependencies

- Editor-only; must not be referenced by any runtime (non-editor) module except through dynamic load, since its dependencies do not exist in cooked targets.
- The hard `MassEntityEditor` load in `StartupModule` is a runtime contract, not just a link dependency: the trait repository and actor subsystem reach into `UMassEntityEditorSubsystem`'s entity manager, so that module must be initialized first.

## Adding new code

- Is the feature an editor-only concern for a MassGameplay type (detail customization, asset validation surfacing, edit-time entity inspection)? It belongs here. Runtime gameplay logic does not; generic Mass editor tooling with no MassGameplay dependency belongs in `MassEntityEditor`.
- Adding diagnostics surfaced to the user? Extend the event dispatch in `UMassTraitRepository::OnDebugEvent` (it routes `FMassDebugger::OnDebugEvent` to the Mass Message Log) rather than adding a parallel listener, and gate it on `WITH_MASSENTITY_DEBUG`.
- Adding a property-panel section/category for a Mass type? Register it in `RegisterSectionMappings` with the existing `"Mass"` identifier so categories merge into one section.
- Public surface is the `MinimalAPI` subsystems plus the one free function; new public symbols need `MASSGAMEPLAYEDITOR_API` and a real cross-module caller, else `Private/`.

## See also

- `../MassSpawner/README.md` - runtime module that dynamically loads this one for entity-config authoring support.
- `Engine/Source/Editor/MassEntityEditor` - force-loaded dependency; owns `UMassEntityEditorSubsystem` and the editor `FMassEntityManager` this module builds on.
