// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "Misc/Optional.h"
#include "PSOPrecacheFwd.h"
#include "UObject/NameTypes.h"

#define UE_API PACKEDMESH_API

class URuntimeVirtualTexture;
struct FInstancedStaticMeshSceneProxyDesc;
struct FPackedMeshBatch;

namespace verse
{
	class mesh_component;
}

namespace UE::SceneGraph::PackedMesh
{
	/** True when the component's reflected property, named by its Verse name, still holds the class default object's value. */
	UE_API bool IsComponentPropertyAtClassDefault(const verse::mesh_component& Component, FName VersePropertyName);

	/**
	 * The component-side half of an effective descriptor: every field ComputeEffectiveDescriptor takes from the owning
	 * component rather than the batch, resolved once against the component's reflected properties. A component with
	 * several batches combines the same inputs with each batch's own descriptor, instead of re-walking the component's
	 * properties once per batch. An unset optional field means the component property sits at its class default, so
	 * the batch's own value passes through unchanged; NeverDistanceCull has no batch counterpart to fall back on, so
	 * it is resolved outright instead of left optional. MaxInstanceEndCullDistance is unset while the component sets no
	 * max draw distance, since it only ever tightens the batch's own instance cull distances.
	 */
	struct FEffectiveDescriptorComponentInputs
	{
		bool bVisible = true;
		bool bHiddenInGame = false;

		TOptional<bool> CastShadow;
		TOptional<bool> CastShadowAsTwoSided;
		TOptional<bool> CastHiddenShadow;
		TOptional<bool> CastFarShadow;
		TOptional<bool> CastInsetShadow;
		TOptional<bool> CastContactShadow;
		TOptional<bool> AffectDynamicIndirectLighting;
		TOptional<bool> AffectDynamicIndirectLightingWhileHidden;
		TOptional<bool> ReceivesDecals;
		TOptional<bool> RenderCustomDepth;
		TOptional<int32> CustomDepthStencilValue;
		TOptional<int32> TranslucencySortPriority;
		TOptional<bool> VisibleInReflections;
		TOptional<bool> VisibleInRayTracing;
		TOptional<bool> EvaluateWorldPositionOffset;
		TOptional<int32> WorldPositionOffsetDisableDistance;
		TOptional<FLightingChannels> LightingChannels;
		TOptional<EDetailMode> DetailMode;
		TOptional<int32> MaxInstanceEndCullDistance;

		bool bNeverDistanceCull = false;
	};

	/**
	 * Resolves the component-side inputs ComputeEffectiveDescriptor combines with each batch descriptor. Every
	 * reflection lookup the combine step would otherwise repeat per batch lives here instead, so a refresh that touches
	 * every batch of a component pays for them once.
	 */
	UE_API void ComputeEffectiveDescriptorComponentInputs(const verse::mesh_component& Component, FEffectiveDescriptorComponentInputs& OutInputs);

	/**
	 * Combines already-resolved component inputs with a batch descriptor. Runtime gates (Visible, HiddenInGame) are
	 * ANDed; authored appearance keeps the batch value while the matching component input is unset and takes the
	 * component value once it is set; a component max draw distance only tightens the batch's instance cull
	 * distances; fields with no component counterpart pass through from the batch. Mobility is Static.
	 */
	UE_API void ComputeEffectiveDescriptor(const FEffectiveDescriptorComponentInputs& ComponentInputs, const FSoftISMComponentDescriptor& BatchDescriptor, FSoftISMComponentDescriptor& OutEffective);

	/**
	 * Convenience overload for a single-shot combine: resolves the component inputs and combines them in one call.
	 * A caller that combines several batches of the same component should call ComputeEffectiveDescriptorComponentInputs
	 * once instead and combine each batch against it directly, rather than pay for the component inputs again per batch.
	 */
	UE_API void ComputeEffectiveDescriptor(const verse::mesh_component& Component, const FSoftISMComponentDescriptor& BatchDescriptor, FSoftISMComponentDescriptor& OutEffective);

	/**
	 * Writes every value ComputeEffectiveDescriptor can take from a component, runtime gates included, into InOutDescriptor
	 * and leaves the fields with no component counterpart alone. The result is the descriptor of a batch baked from a part
	 * that Component draws: the batch renders as Component draws its own mesh, the way a Packed Level Actor cluster carries
	 * the values of the components it packs. Fed the class default object, it gives the descriptor of an untouched part,
	 * which is what keeps a batch matching the class defaults its packed mesh_component is compared against.
	 */
	UE_API void CopyComponentValuesToDescriptor(const verse::mesh_component& Component, FSoftISMComponentDescriptor& InOutDescriptor);

	/** Copies every honored field of an effective descriptor onto the proxy description. Scratch backs the runtime virtual texture view the description keeps. */
	UE_API void ApplyEffectiveDescriptor(const FSoftISMComponentDescriptor& Effective, const FPackedMeshBatch& Batch, TArray<URuntimeVirtualTexture*>& ScratchRuntimeVirtualTextures, FInstancedStaticMeshSceneProxyDesc& OutProxyDesc);

	/** The descriptor's physics and query bits ANDed with the component's Collidable and Queryable gates. */
	UE_API ECollisionEnabled::Type ComputeGatedCollisionEnabled(const verse::mesh_component& Component, ECollisionEnabled::Type DescriptorCollisionEnabled);

	/** The descriptor's physics and query bits ANDed with explicit Collidable and Queryable gates (for detached presentations). */
	UE_API ECollisionEnabled::Type ComputeGatedCollisionEnabled(bool bComponentCollidable, bool bComponentQueryable, ECollisionEnabled::Type DescriptorCollisionEnabled);

	/** The collision mode a batch's own descriptor asks for, before any carrying-component gate: its body, or the mesh's default instance when it defers via bUseDefaultCollision. NoCollision when the mesh has no body setup. */
	UE_API ECollisionEnabled::Type GetBatchDescriptorCollisionEnabled(const FPackedMeshBatch& Batch);

#if WITH_AUTOMATION_WORKER
	/**
	 * Appends the PSO precache requests the batch at BatchIndex issues when its component initializes in a build that
	 * precaches PSOs. Exposed for specs: the editor never precaches, so this is the way to inspect them there. Appends
	 * nothing when the component does not draw a UPackedMesh or holds no render state for that batch. Game thread only.
	 */
	UE_API void CollectBatchPSOPrecacheData(verse::mesh_component& Component, int32 BatchIndex, FMaterialInterfacePSOPrecacheParamsList& OutParams);

	/**
	 * The scale the batch at BatchIndex feeds the texture streaming manager: its render transform's max axis scale times
	 * its own per-instance weighted average, weighted the same way UInstancedStaticMeshComponent::GetTextureStreamingTransformScale
	 * weights its instances. Exposed for specs, since the scale has no other externally observable effect. Returns 1 when
	 * the component does not draw a UPackedMesh or holds no render state for that batch. Game thread only.
	 */
	UE_API float GetBatchTextureStreamingTransformScale(verse::mesh_component& Component, int32 BatchIndex);
#endif // WITH_AUTOMATION_WORKER
}

#undef UE_API
