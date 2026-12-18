// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/InstancedStaticMeshComponent.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Engine/EngineTypes.h"
#include "Engine/StaticMesh.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/EntityHandle.h"
#include "Mass/EntityLinkFragments.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "Math/Color.h"
#include "SceneTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VT/RuntimeVirtualTextureEnum.h"

#include "MassEngineMeshFragments.generated.h"

class URuntimeVirtualTexture;
struct FInstancedStaticMeshSceneProxyDesc;
struct FMassEntityManager;
struct FMassRenderStateHelper;
struct FStaticMeshSceneProxyDesc;
struct FTransformFragment;

namespace UE::Mass::Signals
{
	inline const FName MeshChanged = FName(TEXT("MeshChanged"));

	inline const FName MeshVisualPropertyChanged = FName(TEXT("MeshVisualPropertyChanged"));

#if WITH_EDITOR
	inline const FName SelectionChanged = FName(TEXT("SelectionChanged"));

	inline const FName LevelEditingStateChanged = FName(TEXT("LevelEditingStateChanged"));
#endif // WITH_EDITOR
} // UE::Mass::Signals

#define UE_API MASSENGINE_API

/**
 * Const shared fragment holding a pointer to the static mesh associated to the entity
 */
USTRUCT()
struct FMassStaticMeshFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	FMassStaticMeshFragment() = default;
	UE_API explicit FMassStaticMeshFragment(TNotNull<const UStaticMesh*> InMesh);

	UPROPERTY(VisibleAnywhere, Category=Debug)
	TWeakObjectPtr<const UStaticMesh> Mesh;
};

/**
 * Const shared fragment holding all the visualization flags for a mesh.
 * The fields mirror the render settings of UPrimitiveComponent and UStaticMeshComponent that FISMComponentDescriptorBase carries, and default to what a scene proxy desc defaults to.
 * UE::MassEngine::Mesh::FMassISMGroupCreationParams::InitializeFromDescriptor copies them from a descriptor one to one.
 */
USTRUCT()
struct FMassVisualizationMeshFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int64 CustomDepthStencilValue = 0;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int32 TranslucencySortPriority = 0;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	FLightingChannels LightingChannels;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	TEnumAsByte<EComponentMobility::Type> Mobility = EComponentMobility::Movable;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	ELightmapType LightmapType = ELightmapType::Default;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	ERuntimeVirtualTextureMainPassType VirtualTextureRenderPassType = ERuntimeVirtualTextureMainPassType::Exclusive;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	ERayTracingGroupCullingPriority RayTracingGroupCullingPriority = ERayTracingGroupCullingPriority::CP_4_DEFAULT;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	ERendererStencilMask CustomDepthStencilWriteMask = ERendererStencilMask::ERSM_Default;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	EShadowCacheInvalidationBehavior ShadowCacheInvalidationBehavior = EShadowCacheInvalidationBehavior::Auto;
	/** FPrimitiveSceneProxy::InvalidRayTracingGroupId unless the producer groups its primitives for ray tracing. */
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int32 RayTracingGroupId = -1;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int32 VirtualTextureCullMips = 0;
	/** Zero leaves the light map resolution to the mesh, as a component without an override does. */
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int32 StaticLightMapResolution = 0;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	int32 WorldPositionOffsetDisableDistance = 0;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	float NanitePixelProgrammableDistance = 0.0f;
	/**
	 * 0 disables distance culling. A primitive culls as a whole and a batching processor ISM group culls per instance.
	 * CreateISMGroupEntity groups ignore it and take instance draw and cull distances from FMassISMGroupCreationParams.
	 */
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	float MaxDrawDistance = 0.0f;
	/**
	 * The category the proxy reports to the mesh draw command stats, as UPrimitiveComponent::SetMeshDrawCommandStatsCategory sets it.
	 * None reports the Mass primitive default.
	 * Not carried by the ISM component descriptor.
	 */
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	FName MeshDrawCommandStatsCategory;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 HiddenInGame : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastShadow : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastShadowAsTwoSided : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastHiddenShadow : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 AffectDynamicIndirectLighting : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 AffectIndirectLightingWhileHidden : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 ReceivesDecals : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 NeverDistanceCull : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastFarShadow : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastInsetShadow : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastContactShadow : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 RenderCustomDepth : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 VisibleInReflections : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 VisibleInRayTracing : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 EmissiveLightSource : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 AffectDistanceFieldLighting : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastDynamicShadow : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastStaticShadow : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastVolumetricTranslucentShadow : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 SelfShadowOnly : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CastCinematicShadow : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 UseAsOccluder : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 RenderInMainPass : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 RenderInDepthPass : 1 = true;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 EvaluateWorldPositionOffset : 1 = true;
	/**
	 * Whether the mesh has collision, for the collision view modes, which hide a proxy without it, and the Collision show flag.
	 * The producer sets it from its own collision state: InitializeFromDescriptor leaves it off.
	 */
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 CollisionEnabled : 1 = false;
};

/**
 * Const shared fragment holding the editor visualization state of an entity's mesh:
 * rendered as selected, hidden in the editor, inside a level instance being edited.
 * Owned by the mesh publisher alone.
 * The editor selects and hides components individually, so another render kind on the same entity
 * (the editor sprite) keeps its own state in its own fragment rather than sharing this one.
 * Republished by the producer with the SelectionChanged, MeshVisualPropertyChanged or LevelEditingStateChanged signal.
 */
USTRUCT()
struct FMassEditorVisualizationFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

#if  WITH_EDITORONLY_DATA
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 bShouldRenderSelected : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 bHiddenInEditor : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	uint8 bLevelInstanceEditingState : 1 = false;
	UPROPERTY(VisibleAnywhere, Category = Mesh)
	FColor OverlayColor = FColor(ForceInitToZero);
#endif //  WITH_EDITORONLY_DATA
};

/**
 * Const shared fragment holding the list of material override for a mesh.
 * Slot-aligned; a null slot uses the mesh asset's material. The materials are referenced weakly, like FMassStaticMeshFragment::Mesh:
 * whoever supplies them keeps them alive.
 */
USTRUCT()
struct FMassOverrideMaterialsFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = Debug)
	TArray<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials;

	/** Material drawn over the whole mesh, as UMeshComponent::OverlayMaterial; ISM groups only. */
	UPROPERTY(VisibleAnywhere, Category = Debug)
	TWeakObjectPtr<UMaterialInterface> OverlayMaterial;
};

template<>
struct TMassFragmentTraits<FMassVisualizationMeshFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * Authored custom primitive data for one entity.
 * Optional: the render-state processors copy it into FMassRenderPrimitiveFragment when present; absent means no custom data.
 */
USTRUCT()
struct FMassCustomPrimitiveDataFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	FCustomPrimitiveData Data;
};

template<>
struct TMassFragmentTraits<FMassCustomPrimitiveDataFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * Fragment holding rendering information of all the different primitives
 */
USTRUCT()
struct FMassRenderPrimitiveFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	FBoxSphereBounds LocalBounds = {};
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	FBoxSphereBounds WorldBounds = {}; // Maybe not here...
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	FCustomPrimitiveData CustomPrimitiveData;
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	TEnumAsByte<enum EDetailMode> DetailMode = EDetailMode::DM_Low;
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	uint8 bIsVisible : 1 = true;
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	uint8 bRasterizeAsFilledConvexVolume : 1 = false;
	/**
	 * Held weakly: the garbage collector does not visit a per-entity fragment.
	 * Each proxy build resolves them and leaves out one collected since.
	 */
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	TArray<TWeakObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;
};

template<>
struct TMassFragmentTraits<FMassRenderPrimitiveFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};


/**
 * Fragment holding the rendering information for a static mesh
 */
USTRUCT()
struct FMassRenderStaticMeshFragment : public FMassFragment
{
	GENERATED_BODY()

	UE_API FMassRenderStaticMeshFragment();
	UE_API explicit FMassRenderStaticMeshFragment(const TSharedRef<FStaticMeshSceneProxyDesc>& InStaticMeshSceneProxyDesc);

	UStaticMesh* GetStaticMesh();
	const UStaticMesh* GetStaticMesh() const;

	TSharedPtr<FStaticMeshSceneProxyDesc> StaticMeshSceneProxyDesc = nullptr;
};

template<>
struct TMassFragmentTraits<FMassRenderStaticMeshFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

#if WITH_EDITOR
/**
 * Hit proxy of an entity carrying a FMassTypeElementFragment.
 * Reads the typed element from the fragment when picked.
 * The renderer frees a hit proxy with its primitive, which can be after the game thread destroyed the element's owner.
 * A proxy whose entity is gone, or carries no fragment, resolves to no element.
 */
struct HTypeElementHandleHitProxy : public HHitProxy
{
	DECLARE_HIT_PROXY();

	UE_API HTypeElementHandleHitProxy(const FMassEntityManager& InEntityManager, FMassEntityHandle InEntityHandle
		, int32 InMaterialIndex = INDEX_NONE, int32 InSectionIndex = INDEX_NONE);

	int32 SectionIndex = -1;
	int32 MaterialIndex = -1;

	/** Resolves through the entity manager, whose fragment storage is not synchronized, so call it from the game thread outside Mass processing. */
	UE_API virtual FTypedElementHandle GetElementHandle() const override;

	virtual EMouseCursor::Type GetMouseCursor() override;

private:
	TWeakPtr<const FMassEntityManager> EntityManager;
	FMassEntityHandle EntityHandle;
};
#endif // WITH_EDITOR

/**
 * Authoring and update mode for an ISM group entity.
 * SlotBacked reads PerInstanceSMData (auto-batched instances and pre-populated static groups).
 * Dynamic modes back MassRepresentation batches without UInstancedStaticMeshComponent.
 */
enum class EMassISMGroupMode : uint8
{
	SlotBacked,
	DynamicDense,
	DynamicManaged,
};

/**
 * Fragment holding rendering information for a instanced static mesh
 */
USTRUCT()
struct FMassRenderISMFragment : public FMassFragment
{
	GENERATED_BODY()

	UE_API FMassRenderISMFragment();
	UE_API explicit FMassRenderISMFragment(const TSharedRef<FInstancedStaticMeshSceneProxyDesc>& InInstancedStaticMeshSceneProxyDesc);

	UE_API UStaticMesh* GetStaticMesh();
	UE_API const UStaticMesh* GetStaticMesh() const;

#if WITH_EDITOR
	TSparseArray<TRefCountPtr<HTypeElementHandleHitProxy>> PerInstanceHitProxy;
#endif // WITH_EDITOR
	TSparseArray<FInstancedStaticMeshInstanceData> PerInstanceSMData;
	TArray<float> PerInstanceSMCustomData;
	TArray<FInstancedStaticMeshRandomSeed> AdditionalRandomSeeds;

	TSharedPtr<FInstancedStaticMeshSceneProxyDesc> InstancedStaticMeshSceneProxyDesc = nullptr;
	int32 InstancingRandomSeed = 0;

	// Live instance count for this group.
	// In SlotBacked mode: counts non-tombstoned PerInstanceSMData slots, and the group entity destroys itself at zero so an all-tombstone
	// array is never used to rebuild a zombie SceneProxy. INVARIANT (SlotBacked): PerInstanceSMData must never get a hole - GPU instance
	// ordinals derive from the array's iteration order while FMassRenderISMInstanceFragment::InstanceIndex stores the slot index
	// (never RemoveAt; tombstone dead slots via UE::MassEngine::Mesh::GetTombstoneMatrix).
	// In DynamicDense and DynamicManaged modes: tracks live dynamic instances while PerInstanceSMData stays empty, and the group entity
	// persists across zero-instance frames (gating proxy creation via ShouldCreateRenderState).
	int32 NumLiveInstances = 0;

	// Set when the producer maintains FMassRenderPrimitiveFragment::LocalBounds directly instead of deriving them from PerInstanceSMData.
	bool bBoundsAuthored = false;

	// Controls how the group entity's render-state helper manages proxy creation, updates, and empty-group lifetime.
	EMassISMGroupMode GroupMode = EMassISMGroupMode::SlotBacked;

	// Fallback world transform used by FMassISMRenderStateHelperBase::GetRenderPose when the entity has no FTransformFragment.
	// Set at build time for DynamicDense/DynamicManaged groups, kept in sync by SetISMGroupTransform for authored SlotBacked groups,
	// and stays Identity for auto-ISM groups.
	FTransform GroupTransform = FTransform::Identity;

	// Authored per-instance random values in slot order, which the proxy build takes when they cover every slot.
	// The seeds above generate them otherwise.
	TArray<float> PerInstanceRandomIDs;
};

template<>
struct TMassFragmentTraits<FMassRenderISMFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};


/**
 * Fragment holding the instanced static mesh entity for the instances
 */
USTRUCT()
struct FMassRenderISMLinkFragment : public FMassEntityLinkFragment
{
	GENERATED_BODY()
};

/**
 * Fragment holding the index for the instances of an instanced static mesh 
 */
USTRUCT()
struct FMassRenderISMInstanceFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	int32 InstanceIndex = -1;
#if WITH_EDITORONLY_DATA
	UPROPERTY(Transient, VisibleAnywhere, Category = Debug)
	int32 HitProxyIndex = -1;
#endif // WITH_EDITORONLY_DATA

	// True when this instance's mesh splits mirrored instances into a reverse-culled sibling group, so a runtime
	// determinant sign flip changes group membership. False when the mesh never back-face culls and one group holds both signs.
	bool bMirrorSplit = false;
};

/**
 * Fragment hold the type element for selection
 */
USTRUCT()
struct FMassTypeElementFragment : public FMassFragment
{
	GENERATED_BODY()

	FTypedElementHandle TypeElementHandle;
};

template<>
struct TMassFragmentTraits<FMassTypeElementFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * Marks an entity whose primitive create pass has run, whether or not it produced a proxy.
 * The mesh and ISM group kinds' tag.
 * The other kinds carry their own (see FMassRenderStateHelper::GetSceneProxyCreatedTagType),
 * so kinds sharing an entity are gated independently.
 * A plain tag: the create pass relies on the archetype-level exclusion, which a sparse tag would not give it.
 */
USTRUCT()
struct FMassSceneProxyCreatedTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Tag to tell if the static mesh is a candidate for instantiation
 */
USTRUCT()
struct FMassRenderISMCandidateTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Optional const shared fragment for ISM grouping scoping.
 * When present, its GroupId is included in the ISM hash, ensuring entities
 * with different GroupIds get separate ISM entities even if they share the
 * same mesh/vis flags. Use cases: per-cell scoping, per-level scoping, etc.
 */
USTRUCT()
struct FMassISMGroupingFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	FMassISMGroupingFragment() = default;
	explicit FMassISMGroupingFragment(const FGuid& InGroupId)
		: GroupId(InGroupId)
	{}

	UPROPERTY(VisibleAnywhere, Category = Debug)
	FGuid GroupId;
};

#undef UE_API
