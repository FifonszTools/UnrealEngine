---
name: MassSpawner
purpose: 'Defines Mass entity composition via traits and config assets, bakes it into immutable archetype-bound templates, and spawns/despawns entities from them (including the AMassSpawner map actor).'
status: experimental
status_remark: 'lives in the experimental MassGameplay plugin (IsExperimentalVersion=true, EnabledByDefault=false); the trait/template API is mature and widely depended on'
---

## Purpose

Three layered surfaces, each usable on its own:

- Authoring: `UMassEntityTraitBase` (a reusable bundle of fragments/tags) -> `FMassEntityConfig` / `UMassEntityConfigAsset` (an ordered, parent-chainable trait set) -> `FMassEntityTemplateData` (mutable) -> `FMassEntityTemplate` (finalized, immutable, bound to a `FMassArchetypeHandle`).
- Storage: `FMassEntityTemplate` is keyed by `FMassEntityTemplateID` in a per-`FMassEntityManager` `FMassEntityTemplateRegistry`.
- Spawning: `UMassSpawnerSubsystem` / `AMassSpawner` actor, with pluggable `UMassEntitySpawnDataGeneratorBase` (where/how many) and `UMassTranslator` (UObject<->fragment bridging).

## Usage Notes

- Build a template only by adding traits to an `FMassEntityConfig` and calling `GetOrCreateEntityTemplate`; do not assemble `FMassEntityTemplateData` by hand outside a trait's `BuildTemplate` (the InstancedActors plugin is the rare exception with its own pipeline). A template is per-`FMassEntityManager` - never cache one across worlds.
- A trait's `BuildTemplate` must not branch on what other traits added: trait ordering is arbitrary, and the fragment/shared-fragment inspection queries on `FMassEntityTemplateBuildContext` ensure-fail during a build for exactly this reason. Declare cross-trait needs with `RequireFragment`/`RequireTag`; do cross-trait reaction in `ValidateTemplate`, which runs after all traits contribute.
- A conditional trait must add every fragment/tag it *might* add: the editor data-inspection mode (`FMassEntityTemplateBuildContext::IsInspectingData`) builds templates without a `UWorld` and relies on it.
- Net mode and execution flags come from the build context (`GetTargetNetMode` / `IsTargetNetMode`, `GetTargetExecutionFlags`), never from `World`: config validation builds the template once per execution target selected in Mass Gameplay settings (Project Settings > Mass), against the editor world, so a `World.IsNetMode` read answers for the wrong world. Gate every subsystem registration in `BuildTemplate` on `IsBuildingForRuntime()`; a Validation or Inspection build must register nothing with any subsystem (shared fragment values in the entity manager are the one thing every build creates).
- Two traits adding differing values of one const or mutable shared fragment type to a single build (a listen server builds `Server` and `Client` traits together) is a validation error; the first value is kept.
- `FMassEntityTemplateID` is derived from the source config's `FGuid` (plus an optional flavor), not from template contents - and `MassIrisReplication` relies on that GUID to match a server template to its client counterpart. The GUID must survive duplication; changing how it/the flavor hash is derived is a replication-compatibility break.
- Global spawn density is scaled by `ai.mass.scalability.SpawnDensityMultiplier` (`ECVF_Scalability`, read before Mass spawn init).

## Testing

No tests in this module. Template/registry/ID behavior is covered by `System.Mass.EntityTemplate.*` automation in the sibling `MassGameplayTestSuite`, and `UMassEntityConfigAsset::RemoveTrait` by `System.Mass.EntityConfigAsset.*` there; the `AMassSpawner` actor, spawn-data generators, and the subsystem spawn path have no automation and are exercised by placing `AMassSpawner` in a level.

## Dependencies

- `AIModule` and `ZoneGraph` are public dependencies pulled in almost entirely by two spawn-point generators (`UMassEntityEQSSpawnPointsGenerator`, `UMassEntityZoneGraphSpawnPointsGenerator`). A new generator needing a heavier subsystem should weigh living in a downstream module rather than widening this module's public dependency set.
- Editor-only deps (`UnrealEd`, `Slate` private; `MassEntityEditor` public; `MassGameplayEditor` dynamically loaded) are gated on `bBuildEditor`. Keep editor trait/asset tooling behind `WITH_EDITOR` rather than splitting a module.

## Adding new code

- Adding a reusable bundle of fragments/tags? Subclass `UMassEntityTraitBase` and implement `BuildTemplate`; put cross-trait checks in `ValidateTemplate`, never in `BuildTemplate`.
- Adding a "where to spawn" strategy? Subclass `UMassEntitySpawnDataGeneratorBase` (async via its finished delegate) and pair it with a processor consuming the `FInstancedStruct` spawn data, mirroring `UMassSpawnLocationProcessor` + `FMassTransformsSpawnData`.
- Is it UObject<->fragment value copying? That is a `UMassTranslator` registered via `BuildContext.AddTranslator<T>()`, not a free-standing processor. Note the `UMassTranslator` base lives here while concrete translators live in `MassActors` and other modules (see Deviations).
- Public vs Internal: author-facing traits/templates/config go in `Public/`; spawner-private bookkeeping a cooperating module needs by name (e.g. `UMassCreatedBySpawnerTrait`/`FMassCreatedBySpawner`) goes in `Internal/`, not as general extension surface.

## Deviations

- The `UMassTranslator` base class lives here while nearly all concrete translators live in `MassActors` and other modules (e.g. `MoverMassIntegration`). Reason: traits reference translators when building templates (`AddTranslator`), so the base must sit at the template-building layer; the actual component<->fragment translators belong with the code that owns the bridged component.

## See also

- `../MassActors/README.md` - the separate *actor* spawner (`UMassActorSpawnerSubsystem`) and many concrete `UMassTranslator` subclasses, distinct from this module's entity spawner.
- `Engine/Plugins/Experimental/MassIrisReplication/Source/MassIrisReplication` - consumes `FMassEntityTemplateID`'s config GUID for networked template identity.
- `Engine/Source/Runtime/MassEntity/README.md` - `FMassEntityManager`, archetypes, and the `FInstancedStruct` composition templates are built on.
