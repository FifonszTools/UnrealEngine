---
name: MassMovement
purpose: 'Mass fragments, traits, and processors that turn steering/avoidance forces and desired-movement input into entity velocity and transform updates for crowd-style agents.'
status: experimental
status_remark: 'lives in the experimental MassGameplay plugin (IsExperimentalVersion=true, EnabledByDefault=false)'
---

## Purpose

Owns the canonical Mass movement data flow. The fragment chain is the contract other movement-adjacent modules build against: upstream steering/avoidance accumulate into `FMassForceFragment`; the integration step produces `FMassDesiredMovementFragment` (the single cross-system movement output, consumed by apply processors, animation, or Mover); the apply step writes `FMassVelocityFragment` (the realized physical velocity, mirrored to a movement component when an actor backs the entity).

## Usage Notes

- Two interchangeable apply back-ends are chosen by trait/shared-fragment composition, not a mode enum:
  - Code-driven (default): `UMassMovementTrait` adds the fragments and (when `bIsCodeDrivenMovement`, and always in an inspection build) `FMassCodeDrivenMovementTag`; the apply-movement processor writes desired velocity to velocity and integrates the transform.
  - Spring-damped: `USpringMovementTrait` adds `FSpringMovementRuntime`/`FSpringMovementSettings`; `USpringUpdateProcessor` advances an analytically-solved critically-damped spring (do not assume `Position += Velocity*Dt`), `USpringApplyMovementProcessor` applies it. The spring trades input latency for smoothing and can degrade avoidance/navigation accuracy - tune `FSpringMovementSettings` accordingly.
- `FMassCustomMovementTag` is the opt-out: add it when a downstream system owns the position update, and the built-in apply-movement processors skip the entity while still producing `FMassDesiredMovementFragment`. Off-LOD entities (`FMassOffLODTag`) are likewise excluded from the apply path.
- Movement styles are addressed by `FMassMovementStyleRef` (`FName`+`FGuid`) resolved against `UMassMovementSettings` (`config = Mass`). `GenerateDesiredSpeed` assigns a speed deterministically from a style and the agent's unique id, so per-agent speed is stable across runs. Use parameters from `GetValidated()`/`Update()` - the probability thresholds it computes are zero on a raw struct.
- `MinSpeed`/`MinSpeedAccelerating` on `FMassMovementParameters` clamp the integrated desired velocity and intentionally override upstream steering/avoidance output (to suppress sub-walk creep); `0` disables.
- The `Public/Example/` traits (`UMassSimpleMovementTrait`, `UMassVelocityRandomizerTrait`) are demonstrations that bypass the force/desired chain; prefer the production traits.
- The velocity fragment's debug-previous-value field is compiled out unless `WITH_MASSGAMEPLAY_DEBUG`. The `mass.debug.FreezeMovement` cvar is registered unconditionally, but its effect (zeroing velocity in the apply step) is gated on `WITH_MASSGAMEPLAY_DEBUG`, so it is a no-op in shipping.

## Testing

No in-tree automation tests. Movement is exercised end-to-end through MassCrowd/MassAI sample content; changes to the integration or spring math have no unit coverage and should be validated in a populated scene.

## Dependencies

- Public dependencies are heavy for a movement module: `AIModule`, `NavigationSystem`, `ZoneGraph`, `ZoneGraphAnnotations`. The core force/apply path does not itself query navigation; keep it dependent only on `MassEntity`/`MassCommon`/`MassLOD` so it stays reusable, and avoid deepening the navigation coupling.
- Editor dependencies (`UnrealEd`, `EditorFramework`, `bBuildEditor`-only) back only the movement-style settings change notification. Editor-facing UI (style pickers, property customizations) belongs in the sibling `MassMovementEditor` module, not behind `WITH_EDITOR` here.

## Adding new code

- Adding a force producer (steering, avoidance, separation)? It does not belong here - accumulate into `FMassForceFragment` from your own module and order before the force-apply step. This module consumes the force and produces desired velocity.
- Adding a new way to *apply* desired velocity (a new locomotion back-end)? Add a trait + processor pair, have the trait add `FMassCustomMovementTag` so the built-in apply-movement processors skip the entity, and read `FMassDesiredMovementFragment`.
- Adding a movement-input field? Extend `FMassDesiredMovementFragment` (the cross-system contract) rather than a parallel fragment, so existing consumers pick it up.
- Is it editor-only (details panels, name pickers)? It belongs in `MassMovementEditor`, not here.
- Production surface vs demo? Demos go under `Public/Example/`; production traits/processors go in `Public/`.

## See also

- `../MassMovementEditor` - sibling editor module: movement-style UI and `FMassMovementStyleRef` customization.
- `../MassCharacterTrajectory` - consumes `FMassDesiredMovementFragment`/spring state and can take over the position update via `FMassCustomMovementTag`.
- `Engine/Plugins/AI/MassAI/Source/MassNavigation` - avoidance/steering processors that produce the forces this module integrates.
