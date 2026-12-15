---
name: MassGameplayDebug
purpose: 'Runtime debug visualization for Mass entities: ISM-rendered debug meshes, per-frame DrawDebug shape drawing, and the selection/shape-collection subsystem the Mass GameplayDebugger category reads from.'
status: experimental
status_remark: 'experimental MassGameplay plugin; debug tooling compiled out of shipping/test (WITH_MASSGAMEPLAY_DEBUG)'
---

## Purpose

Two debug surfaces share the module:

- An editor-only mesh path (`UMassDebugVisualizationTrait` -> `UAssignDebugVisProcessor` / `URemoveDebugVisProcessor` -> `UDebugVisLocationProcessor`) owned by `UMassDebuggerSubsystem` that renders debug meshes through lazy `MassEngine` `DynamicDense` ISM entities (no helper actor or components), so entities without a renderable representation are still visible in PIE.
- A GameplayDebugger path: `UMassProcessor_UpdateDebugVis` collects per-entity shapes into `UMassDebuggerSubsystem`, which the `GameplayDebuggerCategory_Mass` (in `MassAIDebug`) drains via `ForEachShape` and renders.

## Usage Notes

- The whole module is gated on `WITH_MASSGAMEPLAY_DEBUG` (owned by `MassCommon`: `!(SHIPPING || SHIPPING_WITH_EDITOR || TEST) && WITH_MASSENTITY_DEBUG`). In shipping/test the public types compile to near-empty shells and the processors disable auto-registration; consumers must guard their own use sites with the same macro, not assume the API links.
- A second, stricter gate is `WITH_EDITORONLY_DATA`: the `MassEngine` ISM mesh path on `UMassDebuggerSubsystem` is editor-only and opted out on dedicated servers. The per-frame `DrawDebug*` path (`mass.debug.DrawAllEntities`, routed through `DebugDraw` when enabled or falling back to the line batcher) and the `UMassDebuggerSubsystem` shape/selection state also run in cooked development/debug builds.
- `MassGameplay.uplugin` enables the experimental `DebugDraw` plugin project-wide so `mass.debug.DrawAllEntities` stays fast in both Editor and cooked development builds; when `DrawDebugHelpers.UseShaderPipeline` is on (default), one-shot zero-lifetime `DrawDebug*` shape calls across the project route to the post-tonemap `DebugDraw` shader sink (`DebugDraw` compiles out of Shipping and Server targets via `UE_DEBUG_RENDERING_ENABLED`).
- Add `UMassDebugVisualizationTrait` to an entity config to opt an agent type in; it adds `FMassDebuggableTag` plus the transform/radius/debug-vis fragments. Without the tag the debug processors skip the entity.
- `UMassDebuggerSubsystem` serves two roles: its GameplayDebugger shape/selection surface is a data sink (`ThreadSafeWrite = false`, `GameThreadOnly = false`) self-guarded by `MTDetector` (do not mutate it from worker threads), while its editor-only `WITH_EDITORONLY_DATA` debug-vis mesh path manages lazy `MassEngine` `DynamicDense` ISM group entities on the game thread (not `MTDetector`-guarded) and tears them down in `PreDeinitialize()`.
- Entity-index selection (`mass.debug.DebugEntity` / `mass.debug.SetDebugEntityRange`) is owned by `MassEntity`'s `UE::Mass::Debug` entity-debug machinery (free functions, not the `FMassDebugger` struct); `UE::Mass::Debug::GetDebugEntitiesAndLocations` is this module's reader over that range.

## Testing

Automation tests live in `MassGameplayEditor/Private/Tests/` (`MassDebugVisualizationISMTest.cpp` and `MassDebugVisualizerLevelTest.cpp`), alongside functional spawner tests in `EngineTest/Plugins/AITests/Source/AITestsRuntime/Private/MassSpawnerFunctionalTest.cpp`. The shape path is validated through the Mass GameplayDebugger category.

## Dependencies

- The public dependency list is wide (movement, representation, LOD, smart objects, spawner, etc.) because the debug surfaces visualize those systems' state. Keep it read-only debug consumption: this module must stay a leaf that nothing in the gameplay runtime depends on, so it can be cut from shipping entirely.
- Editor-only deps (`UnrealEd` private, `MassEntityEditor` public) are gated on `bBuildEditor`; keep editor-only code behind that and `WITH_EDITORONLY_DATA`.

## Adding new code

- Adding a new debug shape kind? Extend `EMassEntityDebugShape` (keep `MAX` last - `UMassDebuggerSubsystem` sizes a fixed array by it) and add the matching draw branch in `GameplayDebuggerCategory_Mass` (in `MassAIDebug`). The enum is the contract between this module and its consumer.
- Choosing a rendering path? Persistent ISM meshes go through `UMassDebuggerSubsystem`'s `MassEngine` `DynamicDense` path and are `WITH_EDITORONLY_DATA`; transient per-frame shapes go through `DrawDebug*` helpers (which route through `DebugDraw` when enabled and fall back to the line batcher) and may run in cooked dev builds. Do not mix the two paths.
- Adding a processor that writes the debugger subsystem? Set `bRequiresGameThreadExecution = true` and, in the non-debug `#else`, set `bAutoRegisterWithProcessingPhases = false` for phase processors or `bAutoRegisterWithObserverRegistry = false` for observer processors so they vanish from the schedule when the feature is compiled out.
- Does it need to run outside a non-shipping build? Then it does not belong here.

## See also

- `../MassCommon` - owns the `WITH_MASSGAMEPLAY_DEBUG` macro that gates this entire module.
- `Engine/Plugins/AI/MassAI/Source/MassAIDebug` - `GameplayDebuggerCategory_Mass`, the consumer that drains `UMassDebuggerSubsystem` shapes (the `EMassEntityDebugShape`/`ForEachShape` contract is shared with it).
- `Engine/Source/Runtime/MassEntity` - the `UE::Mass::Debug` entity-range selection (`mass.debug.*`) this module reads via `GetDebugEntitiesAndLocations`.
