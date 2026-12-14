---
name: MassZoneGraphNavigation
purpose: 'Mass entity navigation along ZoneGraph lanes: lane location, short-path caching, and path-following move-target generation for crowd/AI agents.'
status: experimental
status_remark: 'lives in the experimental MassAI plugin (IsExperimentalVersion=true, EnabledByDefault=false)'
---

## Purpose

Bridges Mass agents to the ZoneGraph lane network and is the ZoneGraph counterpart to the sibling navmesh backend (`MassNavMeshNavigation`). It owns the fragments recording an agent's lane location, a compressed cache of local lane geometry, and the processors that initialize lane location and advance `FMassMoveTargetFragment` along a short path. Path intent comes from the StateTree task layer in `MassAIBehavior`; this module is not driven directly.

## Usage Notes

- `UMassZoneGraphNavigationTrait` ("ZoneGraph Navigation") is the supported entry point; it `RequireFragment`s `FTransformFragment`/`FAgentRadiusFragment`/`FMassVelocityFragment`/`FMassMoveTargetFragment` (supplied by transform/spawn/movement traits) and adds the lane-location, path-request, short-path, cached-lane, and lane-cache-boundary fragments plus a shared `FMassZoneGraphNavigationParameters`.
- Path activation is driven through the `UE::MassNavigation::ActivateAction{Move,Stand,Animate}` free functions (`MassZoneGraphNavigationUtils.h`), not by mutating `FMassMoveTargetFragment` and the path fragments directly; they enforce the move-target action invariants and rebuild cached lane and short path consistently. Higher-level callers (`MassAIBehavior` StateTree tasks) build a `FZoneGraphShortPathRequest` and call these; `UMassZoneGraphPathFollowProcessor` then consumes the short path and emits `FollowPointPathDone`/`CurrentLaneChanged` signals.
- Processor ordering is a contract with avoidance and LOD: path-follow runs in the `Tasks` group; the lane-cache-boundary processor runs after `LOD`, before `Avoidance`, skips `FMassOffLODTag` entities, and writes `FMassNavigationEdgesFragment` for avoidance. `UMassZoneGraphLocationInitializer` is an Add-observer on the lane-location fragment.
- `FMassZoneGraphCachedLaneFragment` (max 5 points) and `FMassZoneGraphShortPathFragment` (max 3 points) are fixed-capacity, heavily quantized (`FMassInt16Real`, `FMassSnorm8Vector2D`) snapshots of the slice of lane currently being followed, not full routes; cross-lane movement is expressed via `NextLaneHandle`/`NextExitLinkType`. They are sized for crowds and replication - widening them costs per-entity memory across every navigating agent.

## Testing

The only automation test is `System.Mass.Navigation.ZoneGraph.ActivateActionStand.UnregisteredZoneGraphData` in `MassAITestSuite`. Other behavior is exercised end-to-end through `MassAIBehavior` navigation tasks, the MassAI crowd content, and the `MassNavigationEditor` testing actor; validate changes to lane caching or path-follow against a running crowd with the visual logger.

## Dependencies

- Public dependency on `ZoneGraph`/`ZoneGraphAnnotations` is intrinsic - this module's reason to exist is to express Mass navigation in ZoneGraph terms, and it cannot be made ZoneGraph-agnostic. It also depends on the Mass movement/LOD/signal/simulation stack. ZoneGraph-independent steering belongs in `MassNavigation`.
- `UnrealEd`/`EditorFramework` are private and `bBuildEditor`-only; keep editor-only code behind that gate.

## Adding new code

- Adding lane-following or path-activation behavior? Add a `UE::MassNavigation` free function alongside `ActivateActionMove`/`Stand`/`Animate`, so StateTree tasks and replication handlers share one code path that keeps the move target and path fragments in sync; do not re-derive move targets in a new processor.
- Adding per-entity navigation state? It is a `FMassFragment` in `MassZoneGraphNavigationFragments.h`, and only if it is ZoneGraph-specific (generic movement state belongs in `MassNavigation`). Prefer the quantized helper types already in use over raw `float`/`FVector`; the short-path fragment is deliberately kept small (an `@todo` targets 64 bytes).
- Adding an authoring tunable? Put it on `FMassZoneGraphNavigationParameters` (a const shared fragment) wired through the trait's `BuildTemplate`, not a new per-entity fragment.
- Adding a processor? Set `ExecutionOrder` relative to `LOD`/`Tasks`/`Avoidance` as the existing processors do, or it will read stale move targets or be overwritten by avoidance.

## See also

- `../MassNavigation/README.md` - provides `FMassMoveTargetFragment` and the avoidance/steering stage that consumes the move targets produced here.
- `../MassAIBehavior` - StateTree tasks that build path requests and call this module's `ActivateAction*` helpers.
- `../MassAIReplication` - replicates the path-request/lane-location fragments defined here so clients reconstruct path-following.
