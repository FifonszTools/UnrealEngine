// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshEffectiveDescriptor.h"

#include "Engine/EngineTypes.h"
#include "Engine/StaticMesh.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "PackedMesh.h"
#include "MeshEntityComponent.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "PhysicsEngine/BodySetup.h"
#include "Physics/VerseRigidBody.h"
#include "StaticMeshEngineData.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE::SceneGraph::PackedMesh::Private
{
	/** The component's max draw distance as an instance end cull distance, unset when there is no limit. */
	[[nodiscard]] static TOptional<int32> GetMaxInstanceEndCullDistance(const verse::mesh_component& Component)
	{
		const float MaxDrawDistance = Component.GetMaxDrawDistance();
		if (MaxDrawDistance <= 0.0f)
		{
			return {};
		}
		// Rounds up because a zero end cull distance disables culling. The SSE CeilToInt32 overflows above 2^30
		return static_cast<int32>(FMath::CeilToDouble(FMath::Min(static_cast<double>(MaxDrawDistance), static_cast<double>(MAX_int32))));
	}

	/**
	 * Lowers the instance end cull distance to MaxEndCullDistance when the descriptor's own is farther or unset.
	 * A lowered end hard-culls, as the Mass ISM mapping does, so the descriptor's fade start is dropped.
	 */
	static void ApplyMaxInstanceEndCullDistance(const int32 MaxEndCullDistance, FSoftISMComponentDescriptor& InOutDescriptor)
	{
		if (InOutDescriptor.InstanceEndCullDistance > 0 && InOutDescriptor.InstanceEndCullDistance <= MaxEndCullDistance)
		{
			return;
		}
		InOutDescriptor.InstanceStartCullDistance = 0;
		InOutDescriptor.InstanceEndCullDistance = MaxEndCullDistance;
	}
} // namespace UE::SceneGraph::PackedMesh::Private

namespace UE::SceneGraph::PackedMesh
{
	bool IsComponentPropertyAtClassDefault(const verse::mesh_component& Component, FName VersePropertyName)
	{
		// VersePropToUEFName takes a view, so the name is widened into a stack buffer rather than an FString.
		TStringBuilder<128> VersePropertyNameBuilder;
		VersePropertyName.AppendString(VersePropertyNameBuilder);

		const UClass* Class = Component.GetClass();
		const FProperty* Property = Class->FindPropertyByName(::Verse::Names::VersePropToUEFName(VersePropertyNameBuilder.ToView()));
		if (!ensureMsgf(Property != nullptr, TEXT("mesh_component has no Verse property named '%s'; every batch will keep its authored value for it."), *VersePropertyNameBuilder))
		{
			// A property that does not exist cannot have been changed, so the batch keeps its value.
			return true;
		}

		const UObject* ClassDefault = Class->GetDefaultObject();
		return Property->Identical(Property->ContainerPtrToValuePtr<void>(&Component), Property->ContainerPtrToValuePtr<void>(ClassDefault));
	}

	void ComputeEffectiveDescriptorComponentInputs(const verse::mesh_component& Component, FEffectiveDescriptorComponentInputs& OutInputs)
	{
		OutInputs = FEffectiveDescriptorComponentInputs();

		// Runtime gates: a component turned off turns every batch off.
		OutInputs.bVisible = Component.IsVisible();
		OutInputs.bHiddenInGame = Component.GetHiddenInGame();

		// Authored appearance: the component wins only where its property left the class default, so an unset input
		// here leaves the batch's own value alone. A plain AND would zero every batch value whose component default is false.
		if (!IsComponentPropertyAtClassDefault(Component, "CastShadow"))
		{
			OutInputs.CastShadow = Component.GetCastShadow();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CastShadowAsTwoSided"))
		{
			OutInputs.CastShadowAsTwoSided = Component.GetCastShadowAsTwoSided();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CastHiddenShadow"))
		{
			OutInputs.CastHiddenShadow = Component.GetCastHiddenShadow();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CastFarShadow"))
		{
			OutInputs.CastFarShadow = Component.GetCastFarShadow();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CastInsetShadow"))
		{
			OutInputs.CastInsetShadow = Component.GetCastInsetShadow();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CastContactShadow"))
		{
			OutInputs.CastContactShadow = Component.GetCastContactShadow();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "AffectDynamicIndirectLighting"))
		{
			OutInputs.AffectDynamicIndirectLighting = Component.GetAffectDynamicIndirectLighting();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "AffectIndirectLightingWhileHidden"))
		{
			OutInputs.AffectDynamicIndirectLightingWhileHidden = Component.GetAffectIndirectLightingWhileHidden();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "ReceivesDecals"))
		{
			OutInputs.ReceivesDecals = Component.GetReceivesDecals();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "RenderCustomDepth"))
		{
			OutInputs.RenderCustomDepth = Component.GetRenderCustomDepth();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "CustomDepthStencilValue"))
		{
			OutInputs.CustomDepthStencilValue = static_cast<int32>(Component.GetCustomDepthStencilValue());
		}
		if (!IsComponentPropertyAtClassDefault(Component, "TranslucencySortPriority"))
		{
			OutInputs.TranslucencySortPriority = static_cast<int32>(Component.GetTranslucencySortPriority());
		}
		if (!IsComponentPropertyAtClassDefault(Component, "VisibleInReflections"))
		{
			OutInputs.VisibleInReflections = Component.GetVisibleInReflections();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "VisibleInRayTracing"))
		{
			OutInputs.VisibleInRayTracing = Component.GetVisibleInRayTracing();
		}
		if (!IsComponentPropertyAtClassDefault(Component, "EvaluateWorldPositionOffset"))
		{
			OutInputs.EvaluateWorldPositionOffset = Component.GetEvaluateWorldPositionOffset();
		}
		// Compare clamped values rather than raw backing int64 so a negative direct write (clamped to 0) matches the default.
		const verse::mesh_component* ClassDefaults = Cast<verse::mesh_component>(Component.GetClass()->GetDefaultObject());
		const int32 DefaultWpoDisableDistance = ClassDefaults != nullptr ? ClassDefaults->GetWorldPositionOffsetDisableDistance() : 0;
		const int32 ComponentWpoDisableDistance = Component.GetWorldPositionOffsetDisableDistance();
		if (ComponentWpoDisableDistance != DefaultWpoDisableDistance)
		{
			OutInputs.WorldPositionOffsetDisableDistance = ComponentWpoDisableDistance;
		}

		// The three channel flags act as one property.
		const bool bChannelsAtDefault = IsComponentPropertyAtClassDefault(Component, "AffectedByLightingChannel0") && IsComponentPropertyAtClassDefault(Component, "AffectedByLightingChannel1") && IsComponentPropertyAtClassDefault(Component, "AffectedByLightingChannel2");
		if (!bChannelsAtDefault)
		{
			OutInputs.LightingChannels = Component.GetLightingChannels();
		}

		if (!IsComponentPropertyAtClassDefault(Component, "DetailMode"))
		{
			OutInputs.DetailMode = static_cast<EDetailMode>(static_cast<int32>(Component.GetDetailMode()));
		}

		// Zero means no limit and a limit only tightens the batch's own, so this needs no class default check
		OutInputs.MaxInstanceEndCullDistance = UE::SceneGraph::PackedMesh::Private::GetMaxInstanceEndCullDistance(Component);

		// A component asking never to distance cull disables the batch's cull distances; resolved outright since
		// there is no batch value to fall back to once it is set.
		OutInputs.bNeverDistanceCull = !IsComponentPropertyAtClassDefault(Component, "NeverDistanceCull") && Component.GetNeverDistanceCull();
	}

	void ComputeEffectiveDescriptor(const FEffectiveDescriptorComponentInputs& ComponentInputs, const FSoftISMComponentDescriptor& BatchDescriptor, FSoftISMComponentDescriptor& OutEffective)
	{
		OutEffective = BatchDescriptor;
		OutEffective.Mobility = EComponentMobility::Static;

		// Runtime gates: a component turned off turns every batch off.
		OutEffective.bVisible = BatchDescriptor.bVisible && ComponentInputs.bVisible;
		OutEffective.bHiddenInGame = BatchDescriptor.bHiddenInGame || ComponentInputs.bHiddenInGame;

		// Authored appearance: an unset input leaves the batch's own value alone.
		OutEffective.bCastShadow = ComponentInputs.CastShadow.Get(BatchDescriptor.bCastShadow);
		OutEffective.bCastShadowAsTwoSided = ComponentInputs.CastShadowAsTwoSided.Get(BatchDescriptor.bCastShadowAsTwoSided);
		OutEffective.bCastHiddenShadow = ComponentInputs.CastHiddenShadow.Get(BatchDescriptor.bCastHiddenShadow);
		OutEffective.bCastFarShadow = ComponentInputs.CastFarShadow.Get(BatchDescriptor.bCastFarShadow);
		OutEffective.bCastInsetShadow = ComponentInputs.CastInsetShadow.Get(BatchDescriptor.bCastInsetShadow);
		OutEffective.bCastContactShadow = ComponentInputs.CastContactShadow.Get(BatchDescriptor.bCastContactShadow);
		OutEffective.bAffectDynamicIndirectLighting = ComponentInputs.AffectDynamicIndirectLighting.Get(BatchDescriptor.bAffectDynamicIndirectLighting);
		OutEffective.bAffectDynamicIndirectLightingWhileHidden = ComponentInputs.AffectDynamicIndirectLightingWhileHidden.Get(BatchDescriptor.bAffectDynamicIndirectLightingWhileHidden);
		OutEffective.bReceivesDecals = ComponentInputs.ReceivesDecals.Get(BatchDescriptor.bReceivesDecals);
		OutEffective.bRenderCustomDepth = ComponentInputs.RenderCustomDepth.Get(BatchDescriptor.bRenderCustomDepth);
		OutEffective.CustomDepthStencilValue = ComponentInputs.CustomDepthStencilValue.Get(BatchDescriptor.CustomDepthStencilValue);
		OutEffective.TranslucencySortPriority = ComponentInputs.TranslucencySortPriority.Get(BatchDescriptor.TranslucencySortPriority);
		OutEffective.bVisibleInReflections = ComponentInputs.VisibleInReflections.Get(BatchDescriptor.bVisibleInReflections);
		OutEffective.bVisibleInRayTracing = ComponentInputs.VisibleInRayTracing.Get(BatchDescriptor.bVisibleInRayTracing);
		OutEffective.bEvaluateWorldPositionOffset = ComponentInputs.EvaluateWorldPositionOffset.Get(BatchDescriptor.bEvaluateWorldPositionOffset);
		OutEffective.WorldPositionOffsetDisableDistance = ComponentInputs.WorldPositionOffsetDisableDistance.Get(BatchDescriptor.WorldPositionOffsetDisableDistance);

		if (ComponentInputs.LightingChannels.IsSet())
		{
			OutEffective.LightingChannels = ComponentInputs.LightingChannels.GetValue();
		}

		if (ComponentInputs.DetailMode.IsSet())
		{
			OutEffective.DetailMode = ComponentInputs.DetailMode.GetValue();
		}

		if (ComponentInputs.MaxInstanceEndCullDistance.IsSet())
		{
			UE::SceneGraph::PackedMesh::Private::ApplyMaxInstanceEndCullDistance(ComponentInputs.MaxInstanceEndCullDistance.GetValue(), OutEffective);
		}

		if (ComponentInputs.bNeverDistanceCull)
		{
			OutEffective.InstanceStartCullDistance = 0;
			OutEffective.InstanceEndCullDistance = 0;
		}

		OutEffective.ComputeHash();
	}

	void ComputeEffectiveDescriptor(const verse::mesh_component& Component, const FSoftISMComponentDescriptor& BatchDescriptor, FSoftISMComponentDescriptor& OutEffective)
	{
		FEffectiveDescriptorComponentInputs ComponentInputs;
		ComputeEffectiveDescriptorComponentInputs(Component, ComponentInputs);
		ComputeEffectiveDescriptor(ComponentInputs, BatchDescriptor, OutEffective);
	}

	void CopyComponentValuesToDescriptor(const verse::mesh_component& Component, FSoftISMComponentDescriptor& InOutDescriptor)
	{
		InOutDescriptor.bVisible = Component.IsVisible();
		InOutDescriptor.bHiddenInGame = Component.GetHiddenInGame();

		InOutDescriptor.bCastShadow = Component.GetCastShadow();
		InOutDescriptor.bCastShadowAsTwoSided = Component.GetCastShadowAsTwoSided();
		InOutDescriptor.bCastHiddenShadow = Component.GetCastHiddenShadow();
		InOutDescriptor.bCastFarShadow = Component.GetCastFarShadow();
		InOutDescriptor.bCastInsetShadow = Component.GetCastInsetShadow();
		InOutDescriptor.bCastContactShadow = Component.GetCastContactShadow();
		InOutDescriptor.bAffectDynamicIndirectLighting = Component.GetAffectDynamicIndirectLighting();
		InOutDescriptor.bAffectDynamicIndirectLightingWhileHidden = Component.GetAffectIndirectLightingWhileHidden();
		InOutDescriptor.bReceivesDecals = Component.GetReceivesDecals();
		InOutDescriptor.bRenderCustomDepth = Component.GetRenderCustomDepth();
		InOutDescriptor.CustomDepthStencilValue = static_cast<int32>(Component.GetCustomDepthStencilValue());
		InOutDescriptor.TranslucencySortPriority = static_cast<int32>(Component.GetTranslucencySortPriority());
		InOutDescriptor.bVisibleInReflections = Component.GetVisibleInReflections();
		InOutDescriptor.bVisibleInRayTracing = Component.GetVisibleInRayTracing();
		InOutDescriptor.bEvaluateWorldPositionOffset = Component.GetEvaluateWorldPositionOffset();
		InOutDescriptor.WorldPositionOffsetDisableDistance = Component.GetWorldPositionOffsetDisableDistance();
		InOutDescriptor.LightingChannels = Component.GetLightingChannels();
		InOutDescriptor.DetailMode = static_cast<EDetailMode>(static_cast<int32>(Component.GetDetailMode()));

		const TOptional<int32> MaxInstanceEndCullDistance = UE::SceneGraph::PackedMesh::Private::GetMaxInstanceEndCullDistance(Component);
		if (MaxInstanceEndCullDistance.IsSet())
		{
			UE::SceneGraph::PackedMesh::Private::ApplyMaxInstanceEndCullDistance(MaxInstanceEndCullDistance.GetValue(), InOutDescriptor);
		}

		if (Component.GetNeverDistanceCull())
		{
			InOutDescriptor.InstanceStartCullDistance = 0;
			InOutDescriptor.InstanceEndCullDistance = 0;
		}
	}

	void ApplyEffectiveDescriptor(const FSoftISMComponentDescriptor& Effective, const FPackedMeshBatch& Batch, TArray<URuntimeVirtualTexture*>& ScratchRuntimeVirtualTextures, FInstancedStaticMeshSceneProxyDesc& OutProxyDesc)
	{
		OutProxyDesc.Mobility = EComponentMobility::Static;
		OutProxyDesc.bIsVisible = Effective.bVisible && !Effective.bHiddenInGame;
#if WITH_EDITOR
		// The component's own editor-hide state was already folded into these two by the base descriptor build; a
		// batch authored invisible narrows further, on top of it, rather than replacing it. HiddenInGame is a
		// game-only gate and does not affect the editor viewport.
		OutProxyDesc.bIsVisibleEditor = OutProxyDesc.bIsVisibleEditor && Effective.bVisible;
		OutProxyDesc.bIsHiddenEd = OutProxyDesc.bIsHiddenEd || !Effective.bVisible;
#endif

		OutProxyDesc.CastShadow = Effective.bCastShadow;
		OutProxyDesc.bCastDynamicShadow = Effective.bCastDynamicShadow;
		OutProxyDesc.bCastStaticShadow = Effective.bCastStaticShadow;
		OutProxyDesc.bCastVolumetricTranslucentShadow = Effective.bCastVolumetricTranslucentShadow;
		OutProxyDesc.bCastContactShadow = Effective.bCastContactShadow;
		OutProxyDesc.bSelfShadowOnly = Effective.bSelfShadowOnly;
		OutProxyDesc.bCastFarShadow = Effective.bCastFarShadow;
		OutProxyDesc.bCastInsetShadow = Effective.bCastInsetShadow;
		OutProxyDesc.bCastCinematicShadow = Effective.bCastCinematicShadow;
		OutProxyDesc.bCastHiddenShadow = Effective.bCastHiddenShadow;
		OutProxyDesc.bCastShadowAsTwoSided = Effective.bCastShadowAsTwoSided;
		OutProxyDesc.bReceivesDecals = Effective.bReceivesDecals;
		OutProxyDesc.bEmissiveLightSource = Effective.bEmissiveLightSource;
		OutProxyDesc.bAffectDynamicIndirectLighting = Effective.bAffectDynamicIndirectLighting;
		OutProxyDesc.bAffectIndirectLightingWhileHidden = Effective.bAffectDynamicIndirectLightingWhileHidden;
		OutProxyDesc.bAffectDistanceFieldLighting = Effective.bAffectDistanceFieldLighting;
		OutProxyDesc.bUseAsOccluder = Effective.bUseAsOccluder;
		OutProxyDesc.LightingChannels = Effective.LightingChannels;
		OutProxyDesc.bRenderCustomDepth = Effective.bRenderCustomDepth;
		OutProxyDesc.CustomDepthStencilValue = Effective.CustomDepthStencilValue;
		OutProxyDesc.CustomDepthStencilWriteMask = Effective.CustomDepthStencilWriteMask;
		OutProxyDesc.TranslucencySortPriority = Effective.TranslucencySortPriority;
		OutProxyDesc.bVisibleInRayTracing = Effective.bVisibleInRayTracing;
		OutProxyDesc.bVisibleInReflections = Effective.bVisibleInReflections;
		OutProxyDesc.bRenderInMainPass = Effective.bRenderInMainPass;
		OutProxyDesc.bRenderInDepthPass = Effective.bRenderInDepthPass;
		OutProxyDesc.VirtualTextureRenderPassType = Effective.VirtualTextureRenderPassType;
		OutProxyDesc.VirtualTextureCullMips = Effective.VirtualTextureCullMips;
		OutProxyDesc.RayTracingGroupId = Effective.RayTracingGroupId;
		OutProxyDesc.RayTracingGroupCullingPriority = Effective.RayTracingGroupCullingPriority;
		OutProxyDesc.ShadowCacheInvalidationBehavior = Effective.ShadowCacheInvalidationBehavior;
		OutProxyDesc.bEvaluateWorldPositionOffset = Effective.bEvaluateWorldPositionOffset;
		OutProxyDesc.bReverseCulling = Effective.bReverseCulling;
		OutProxyDesc.WorldPositionOffsetDisableDistance = Effective.WorldPositionOffsetDisableDistance;
		OutProxyDesc.NanitePixelProgrammableDistance = static_cast<float>(Effective.NanitePixelProgrammableDistance);
		// Not copied to the primitive-wide MinDrawDistance and CachedMaxDrawDistance, which an instanced static mesh component
		// keeps separate too: shadow views cull a primitive by the distance to its bounds origin, and a batch's bounds can span
		// a whole level.
		// Clears the component value that FMeshEntityComponentImpl::InitializeSceneProxyDescDynamicProperties copied in
		OutProxyDesc.CachedMaxDrawDistance = 0.0f;
		OutProxyDesc.InstanceMinDrawDistance = Effective.InstanceMinDrawDistance;
		OutProxyDesc.InstanceStartCullDistance = Effective.InstanceStartCullDistance;
		OutProxyDesc.InstanceEndCullDistance = Effective.InstanceEndCullDistance;
		OutProxyDesc.InstanceLODDistanceScale = Effective.InstanceLODDistanceScale;
		OutProxyDesc.bUseGpuLodSelection = Effective.bUseGpuLodSelection;

		OutProxyDesc.OverlayMaterial = Batch.OverlayMaterial;
		ScratchRuntimeVirtualTextures.Reset(Batch.RuntimeVirtualTextures.Num());
		for (const TObjectPtr<URuntimeVirtualTexture>& RuntimeVirtualTexture : Batch.RuntimeVirtualTextures)
		{
			ScratchRuntimeVirtualTextures.Add(RuntimeVirtualTexture.Get());
		}
		OutProxyDesc.RuntimeVirtualTextures = ScratchRuntimeVirtualTextures;
	}

	ECollisionEnabled::Type ComputeGatedCollisionEnabled(bool bComponentCollidable, bool bComponentQueryable, ECollisionEnabled::Type DescriptorCollisionEnabled)
	{
		const bool bCollidable = bComponentCollidable && verse::ExtractIsCollidable(DescriptorCollisionEnabled);
		const bool bQueryable = bComponentQueryable && verse::ExtractIsQueryable(DescriptorCollisionEnabled);
		return verse::MakeCollisionEnabled(bCollidable, bQueryable);
	}

	ECollisionEnabled::Type ComputeGatedCollisionEnabled(const verse::mesh_component& Component, ECollisionEnabled::Type DescriptorCollisionEnabled)
	{
		return ComputeGatedCollisionEnabled(Component.IsCollidable(), Component.IsQueryable(Eaccessor{}), DescriptorCollisionEnabled);
	}

	ECollisionEnabled::Type GetBatchDescriptorCollisionEnabled(const FPackedMeshBatch& Batch)
	{
		const UBodySetup* Setup = Batch.Mesh ? Batch.Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr;
		if (Setup == nullptr)
		{
			return ECollisionEnabled::NoCollision;
		}

		const FBodyInstance& DescriptorBody = Batch.Descriptor.bUseDefaultCollision ? Setup->DefaultInstance : Batch.Descriptor.BodyInstance;
		return DescriptorBody.GetCollisionEnabled();
	}
}
