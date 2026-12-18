---
name: MassEngine
purpose: 'Bridges Mass entities to heavyweight engine subsystems - static-mesh/ISM rendering, local lights, Chaos rigid bodies, and navigation relevance - driven from fragments with no per-entity actor or component.'
status: experimental
---

## Purpose

Five independent fragment/processor surfaces, each letting an entity participate in an engine subsystem that normally needs a `UPrimitiveComponent`/`AActor`:

- **Mesh** (`Public/Mesh/`) - drives the renderer from public fragments (`FMassStaticMeshFragment`, `FMassRenderStaticMeshFragment`, `FMassRenderISMFragment`, `FMassRenderPrimitiveFragment`); the render-state machinery (`FMassRenderStateFragmentBase` and its per-kind fragments, the `FMassRenderStateHelper` hierarchy and the binding table in `Private/MassRenderStateBindings.cpp`) is private.
- **Light** (`Public/Light/`) - point, spot and rect `FLightSceneProxy`s from `FMassLightFragment`, `FMassLightRadianceFragment`, `FMassLightInfluenceFragment` and the optional const shared `FMassLightAssetsFragment`; only the fragments and the signals are public, the render-state fragment, helper and desc utilities are private. Experimental; see Status.
- **Decal** (`Public/Decal/`) - deferred decals from `FMassDecalInstanceFragment` and the const shared `FMassDecalFragment`.
- **Physics** (`Public/Physics/`) - batched `FBodyInstance` creation/teardown for Chaos.
- **AI** (`Public/AI/`) - registers entities as `FNavigationElement`s so they affect navmesh generation.

The surfaces share only the module's signal/group-name vocabulary in `MassEngineTypes.h`; they are otherwise decoupled and adopted independently.

## Status

Experimental: the entity-driven render-state representation (the `FMassRenderStateHelper` storage and casting scheme) is expected to change. Do not build external code on the render-state helper being held as a `TSharedPtr` or reached via `static_cast`.

The light surface is a proof of concept and deliberately short of parity with `ULightComponent`: local light types only (no directional or sky), dynamic/movable only (no static lighting or shadow-depth maps), and no PSO precaching for light-function materials. A MassEngine light carries no hit proxy and is not pickable on its own; a publisher such as SceneGraph supplies its own editor icon and selection (for example, through an ITF persistent visualizer). Its shape - its own render-state fragment, one proxy builder per light type - is intended to survive; its coverage is not final.

## Usage Notes

- State changes reach these processors by raising named signals in `UE::Mass::Signals` (`TransformChanged`, `MeshChanged`, `MeshVisualPropertyChanged`, `LightRenderStateInvalidated`, `LightDynamicPropertyChanged`, `RenderStateDirty`), not by mutating processor state. Move an entity without signalling `TransformChanged` and its render/navigation footprint will not update. Each processor header lists the signals it consumes.
- A light updates its live proxy in place for `TransformChanged` and for `LightDynamicPropertyChanged` (color, intensity, temperature, indirect lighting scale, volumetric scattering), by publishing `Light::FTransformComponent` and `Light::FColorComponent` to the light state stream, so a moving or flickering light keeps its shadow history like a `ULightComponent` does. Every other change, raised as `LightRenderStateInvalidated`, releases the light's state stream entity (the renderer removes and deletes the proxy when it consumes the deletion) and rebuilds it on the next create pass; so does a radiance change that flips whether the light renders or touches the specular or diffuse scale. One dirty processor subscribes once to every render-state signal and hands each kind's helper only the bits it handles, so `UMassSignalProcessorBase`'s walk of the signal buffer is paid once for all kinds; its cost still scales with world-wide transform signal volume, not with render-state entity count (a sparse dirty tag written by the transform mover is the planned replacement).
- Light intensity follows `ELightUnits`, and `UE::MassEngine::Light::ComputeLightBrightness` converts it to `FLightSceneProxyDesc::Color` through the component-free statics on `ULightComponent`, `UPointLightComponent`, `USpotLightComponent` and `URectLightComponent`, the same functions the components call on their own members, so the two cannot drift. Every desc field no fragment authors is seeded from the light component class default object, so a Mass light and a freshly placed light start from the same values. The `DescParity` tests compare the two descs field by field for every unit, an IES profile and a colour temperature, and pin the desc sizes so a new field fails their compilation; they do not run the processors. The `Light.StateStream` tests do, and check what each light writes to its state stream entity.
- `mass.debug.Light.SpawnTestGrid`, `mass.debug.Light.DestroyAll`, `mass.debug.Light.TouchRadiance`, `mass.debug.Light.Invalidate` and `mass.debug.Light.Move` (non-shipping) spawn pure-Mass lights without content for scaling runs, recolour in place, rebuild or move every light entity in the world, and destroy the spawned ones.
- Navigation updates are throttled by default in game worlds: a moving entity is pulled from the navmesh and re-added once it settles, tuned by the `mass.navigation.*` cvars. Any other world, an editor world included, updates the element in place on every change. A paused game world delivers no settle signal, so an entity released there returns once the world is unpaused. Consumers expecting per-frame navmesh under moving entities must account for this or disable `mass.navigation.ThrottleDirtyUpdates`.
- `FMassISMGroupingFragment` is an optional const shared fragment whose `GroupId` is folded into the ISM identity hash, so entities with different `GroupId`s partition into separate ISM entities (per-cell/per-level scoping); otherwise-identical entities sharing a `GroupId` still share an ISM.
- Render-state create/update/destroy processors set `bRequiresGameThreadExecution = true` (scene-proxy and component register/unregister are GT-only). Proxy creation can be deferred pending PSO precaching, so a proxy may not exist the same frame setup runs.
- Physics body initialization is deferred and batched (`UMassPhysicsBodyInstancesBatcher` -> batch initializer); a body is not live in the Chaos scene the frame its fragment is added. Shared `FBodyInstance` pointers can outlive their owning `UObject` - validate before dereferencing as the fragment comments require.

## Testing

In-tree, world-free: `System.Engine.Mass.MassEngine.Light.*` (desc parity against the light components, the proxy builder) and `System.Engine.Mass.MassEngine.RenderState.Lifecycle.*` (the lifecycle rules of `FMassRenderStateHelper`, driven through its entry points on a fake kind). The passes themselves are covered by the SceneGraph suites in `EntityFrameworkTests` and end-to-end by consuming projects; the editor (`WITH_EDITOR` hit-proxy/visualization) and cooked paths are structurally different and need separate validation.

## Dependencies

- Public dependency on `Engine`, `RenderCore`, `RHI`, and `Chaos` is the intended boundary: MassEngine is where Mass is allowed to reach rendering and physics. Lower Mass modules (`MassEntity`, `MassCore`, `MassSignals`) must not gain these dependencies to absorb code that belongs here.
- `UnrealEd` is a private, editor-only dependency (`bBuildEditor`). Editor-only code (hit proxies, selection/visualization) is gated with `WITH_EDITOR` inline, not split into a sibling editor module.

## Adding new code

- Does the feature need `Engine`, rendering, physics, or navigation? If not, it belongs lower in the Mass stack, not here - this module exists to localize those dependencies.
- Adding a new renderable representation? Add a kind: a fragment deriving from `FMassRenderStateFragmentBase` with no members, a `FMassRenderStateHelper` implementation (under `FMassPrimitiveRenderStateHelper` for anything that is a scene primitive), a created tag, and an `FMassRenderStateBinding` entry in `Private/MassRenderStateBindings.cpp`. The five generic passes drive it; no new processor. The public surface is the authored fragments; the render-state fragments, helpers and bindings are private.
  - The lifecycle rules are the same for every kind and live in `FMassRenderStateHelper`'s non-virtual entry points (`TryCreateRenderState`, `ApplyChanges`, `DestroyRenderState`, `InvalidateRenderState`, `ReleaseRenderStateForRecreate`): a create is done once render state is held or the gate refuses it, a change asking for a rebuild is dropped when nothing is held and the gate is closed, an invalidation releases the render state and clears the created tag, and a release for recreate does the same without the kind's `PostInvalidateRenderState` follow-up. A kind does not restate them.
  - The helper implements the operations those rules call: `ShouldCreateRenderState` (the gate), `IsRenderStateCreated`, `CreateRenderStateAfterGate`, `ApplyChangesInPlace` and `ReleaseRenderState`. It keeps its own gate and renderer handle, which can be a scene proxy or a state stream entity; the base holds neither.
  - Optional operations, which the primitive kinds use: `PreCreateRenderState` (answers pending or nothing to present ahead of the gate), `OnCreateGatedOut`, and the `PreInvalidateRenderState` / `PostInvalidateRenderState` pair around an invalidation, the first of which can refuse it. A primitive kind overrides `CreatePrimitiveRenderState` rather than `CreateRenderStateAfterGate`, which `FMassPrimitiveRenderStateHelper` seals to reset its own create state.
- Does a property affect rendering or navigation after spawn? Wire it to a signal in `UE::Mass::Signals` and have the relevant dirty/update processor listen - do not add per-frame polling.
- Touching scene proxies, component registration, or render state? It must run on the game thread, and must respect the PSO-precache deferral rather than assuming an immediate proxy.
- Editor-only? Gate with `WITH_EDITOR`/`WITH_EDITORONLY_DATA` inline; this ships a single binary across configurations.

## Deviations

- `FMassRenderStateHelper` subclasses stand in for a `UPrimitiveComponent` that is never created, as plain (non-`UObject`) types implementing `IPrimitiveComponent`/`IStaticMeshComponent`. Reason: per-entity scene-component objects are exactly the cost this module exists to avoid.
- `FMassRenderStateFragmentBase` holds a `TSharedPtr<FMassRenderStateHelper>` retrieved via a `static_cast` constrained to `FMassRenderStateHelper` derivatives rather than `FInstancedStruct`. Reason: the helper hierarchy carries `std::atomic` members (in `FMassPrimitiveRenderStateHelper`) that instanced structs cannot hold.
- Each kind has its own render-state fragment type (`FMassPrimitiveRenderStateFragment`, `FMassLightRenderStateFragment`, `FMassDecalRenderStateFragment`, none adding members to the base) and its own created tag, instead of one shared pair. Reason: an entity can carry a mesh, a light and a decal at once, Mass allows one instance per fragment type, and a shared tag would let whichever create pass runs first hide the entity from the other kinds' create queries. The light helper implements `FMassRenderStateHelper` directly rather than the primitive base, which is the scene-primitive contract (PSO precaching, hit proxies) a light has no use for.
- Fragments holding a `TSharedPtr` to a render-state helper opt out of the trivial-copyability check via `TMassFragmentTraits<T>::AuthorAcceptsItsNotTriviallyCopyable`. Reason: the shared pointer makes them formally non-trivially copyable, but a raw memcpy still relocates them correctly because the control block lives on the heap.
