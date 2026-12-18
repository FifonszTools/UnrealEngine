// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ContainersFwd.h"
#include "Math/MathFwd.h"
#include "Misc/NotNull.h"

struct FPrimitiveSceneProxyDesc;
struct FInstancedStaticMeshSceneProxyDesc;
struct FMassEditorVisualizationFragment;
struct FMassVisualizationMeshFragment;
struct FMassStaticMeshFragment;
struct FStaticMeshSceneProxyDesc;
class UActorComponent;
struct FTransformFragment;
struct FMassRenderPrimitiveFragment;
struct FMassRenderStaticMeshFragment;
struct FMassRenderISMFragment;
struct FMassExecutionContext;
struct FInstancedStaticMeshInstanceData;
struct FMassOverrideMaterialsFragment;
class UMaterialInterface;

#define UE_API MASSENGINE_API

namespace UE::MassEngine::Mesh
{
	/**
	 * Initializes the transform, primitive fragments from a UActorComponent
	 * @param Component to initialize the fragments from
	 * @param TransformFragment to set up
	 * @param RenderPrimitiveFragment to set up
	 */
	UE_API void InitializePrimitiveFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment);

	/**
	 * Initializes the render transform, primitive, render static mesh fragments from a UActorComponent
	 * @param Component to initialize the fragments from
	 * @param TransformFragment the transform fragment to set up
	 * @param RenderPrimitiveFragment the render primitive fragment to set up
	 * @param RenderStaticMeshFragment the render static mesh fragment to set up
	 */
	UE_API void InitializeStaticMeshFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment, FMassRenderStaticMeshFragment& RenderStaticMeshFragment);

	/**
	 * Initializes the render transform, primitive, render instanced static mesh fragments from a UActorComponent
	 *
	 * The group must own at least one live instance by the time the next create pass runs: UMassCreateRenderStateProcessor destroys any group it finds with none,
	 * rather than leaving a proxy-less group to match its query forever.
	 * So initializing from an instance-less component, or populating the group a frame later, loses the group entity -
	 * and any instance entity already linked to it then trips the outlived-its-group ensure in UMassISMDestroyRenderStateProcessor.
	 *
	 * @param Component to initialize the fragments from
	 * @param TransformFragment the transform fragment to set up
	 * @param RenderPrimitiveFragment the render primitive fragment to set up
	 * @param RenderISMFragment the render instanced static mesh fragment to set up
	 */
	UE_API void InitializeISMFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment, FMassRenderISMFragment& RenderISMFragment);

	/**
	 * True when the observer execution driving ExecutionContext is the entity-destruction pass.
	 * Destroy observers use this to skip deferred composition changes that die with the entity anyway:
	 * the command buffer validates handles at flush time and drops commands aimed at destroyed entities,
	 * so on this path such commands cost allocation and validation without any effect.
	 */
	UE_API bool IsDestroyEntityPass(FMassExecutionContext& ExecutionContext);

	/**
	 * The matrix written into a removed instance's PerInstanceSMData slot.
	 * Zero scale collapses the instance so it rasterizes nothing, and navigation skips zero-scale instances outright.
	 * Slots are tombstoned in place rather than removed because GPU instance ordinals derive from the array's iteration order,
	 * so shifting the array would invalidate every other instance entity's cached InstanceIndex.
	 */
	UE_API const FMatrix& GetTombstoneMatrix();

	/**
	 * True when the slot matches the tombstone matrix, i.e. it was vacated by an instance removal (see GetTombstoneMatrix).
	 * Compared with zero tolerance, and against the whole matrix rather than just the zero scale,
	 * so an instance a caller zero-scaled to hide it is not mistaken for a removed one.
	 * Not a bitwise test: Equals compares element by element, so -0.0 matches +0.0, and a NaN difference never trips the inequality.
	 * A slot equal to the sentinel apart from NaN elements therefore matches, while a NaN transform differing anywhere else does not and stays in the bounds.
	 */
	UE_API bool IsTombstoneInstance(const FInstancedStaticMeshInstanceData& InstanceData);

	/**
	 * Calculates both local and world bounds of the instanced static mesh in a single pass over the instances.
	 * The walk is proportional to the group's instance count, so callers must coalesce rather than call this per instance change.
	 * Must run before the group's proxy is refreshed or rebuilt: both publish these bounds from the primitive fragment.
	 * Navigation bounds have no Mass equivalent yet; FFastGeoInstancedStaticMeshComponent::CalculateBounds is the reference if they are needed.
	 * @param TransformFragment Transform to use as a root of the ISM
	 * @param RenderISMFragment List of instances transform of the ISM
	 * @param OutLocalBounds Bounds in the ISM's local space
	 * @param OutWorldBounds Bounds in world space
	 */
	UE_API void CalculateInstancedStaticMeshBounds(const FTransformFragment& TransformFragment, const FMassRenderISMFragment& RenderISMFragment, FBoxSphereBounds& OutLocalBounds, FBoxSphereBounds& OutWorldBounds);

#if WITH_EDITOR
	/**
	 * Initialize the scene proxy desc from the editor mesh fragments
	 * @param EditorMeshFragment fragment describing the editor mesh parameters
	 * @param PrimitiveSceneProxyDesc scene proxy desc to initialize
	 */
	void InitializePrimitiveSceneProxyDescFromEditorFragment(const FMassEditorVisualizationFragment& EditorMeshFragment, FPrimitiveSceneProxyDesc& PrimitiveSceneProxyDesc);
#endif // WITH_EDITOR

	/**
	 * Initialize the static mesh scene proxy desc from mass fragments
	 * @param StaticMeshFragment fragment describing the static mesh
	 * @param MeshFragment fragment describing the mesh parameters
	 * @param TransformFragment fragment specifying the transform
	 * @param StaticMeshSceneProxyDesc scene proxy desc to initialize
	 */
	UE_API void InitializeStaticMeshSceneProxyDescFromFragment(const FMassStaticMeshFragment& StaticMeshFragment, const FMassVisualizationMeshFragment& MeshFragment, const FTransformFragment& TransformFragment, FStaticMeshSceneProxyDesc& StaticMeshSceneProxyDesc);

	/**
	 * Initialize the instanced static mesh scene proxy desc from mass fragments
	 * @param StaticMeshFragment fragment describing the static mesh
	 * @param MeshFragment fragment describing the mesh parameters
	 * @param TransformFragment fragment specifying the transform
	 * @param ISMSceneProxyDesc scene proxy desc to initialize
	 */
	UE_API void InitializeInstanceStaticMeshSceneProxyDescFromFragment(const FMassStaticMeshFragment& StaticMeshFragment, const FMassVisualizationMeshFragment& MeshFragment, const FTransformFragment& TransformFragment, FInstancedStaticMeshSceneProxyDesc& ISMSceneProxyDesc);

	/**
	 * Fills OutRandomIDs with the per-instance random values the group's proxy publishes, one per slot.
	 * The authored FMassRenderISMFragment::PerInstanceRandomIDs when they cover every slot, the values generated from the seeds otherwise.
	 */
	UE_API void BuildInstanceRandomIDs(const FMassRenderISMFragment& RenderISMFragment, TArray<float>& OutRandomIDs);

	/**
	 * True when the material can go through the instanced static mesh rendering path.
	 * It qualifies with the InstancedStaticMeshes usage flag, or when its base material is a special engine material or cannot be resolved.
	 * An unresolved base material renders the default material on every path, so instancing changes nothing.
	 */
	UE_API bool DoesMaterialSupportISMRendering(const UMaterialInterface& Material);

	/**
	 * True when every material the mesh draws with - the override slot when set, the asset slot material otherwise,
	 * and each material's Nanite override since the Nanite audit validates the resolved override - can go through the instanced static mesh rendering path.
	 * Each material is checked with DoesMaterialSupportISMRendering.
	 * Deliberate over-approximations, which cost batching but never pixels: every slot is checked even when no mesh
	 * section references it, and Nanite overrides are checked even for meshes that will not take the Nanite path.
	 * @param StaticMeshFragment fragment carrying the mesh asset whose material slots anchor the resolution
	 * @param OverrideMaterialsFragment optional per-slot override materials; null resolves every slot from the asset
	 * @param OutFirstUnsupportedMaterial when returning false, receives the first material that fails the check
	 */
	UE_API bool DoMeshMaterialsSupportISMRendering(const FMassStaticMeshFragment& StaticMeshFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const UMaterialInterface** OutFirstUnsupportedMaterial = nullptr);

}

#undef UE_API