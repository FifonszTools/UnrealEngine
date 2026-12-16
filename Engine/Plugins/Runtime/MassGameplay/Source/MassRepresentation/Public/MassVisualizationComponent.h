// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassRepresentationTypes.h"
#include "MassSkinnedMeshRepresentationTypes.h"
#include "Components/ActorComponent.h"
#include "Containers/ArrayView.h"
#include "Misc/MTAccessDetector.h"
#include "Templates/Function.h"
#include "UObject/ObjectKey.h"
#include "MassVisualizationComponent.generated.h"

class UAnimSequenceTransformProviderDataInstance;
class UInstancedStaticMeshComponent;
class UMaterialInterface;
class UStaticMesh;
struct FMassEntityManager;

/** 
 * This component handles all the static mesh instances for a MassRepresentationProcessor and is an actor component off a MassVisualizer actor.
 * Meant to be created at runtime and owned by an MassVisualizer actor. Will ensure if placed on a different type of actor. 
 */
UCLASS(MinimalAPI)
class UMassVisualizationComponent : public UActorComponent
{
	GENERATED_BODY()
public:

	/** 
	 * Get the index of the visual type, will add a new one if does not exist
	 * @param Desc is the information for the visual that will be instantiated later via AddVisualInstance()
	 * @return The index of the visual type 
	 */
	MASSREPRESENTATION_API FStaticMeshInstanceVisualizationDescHandle FindOrAddVisualDesc(const FStaticMeshInstanceVisualizationDesc& Desc);

	/** 
	 * Creates a dedicated visual type described by host Desc and ties ISMComponent to it.
	 * @note this is a helper function for a common "single ISMComponent" case. Calls AddVisualDescWithISMComponents under the hood.
	 * @return The index of the visual type 
	 */
	MASSREPRESENTATION_API FStaticMeshInstanceVisualizationDescHandle AddVisualDescWithISMComponent(const FStaticMeshInstanceVisualizationDesc& Desc, UInstancedStaticMeshComponent& ISMComponent);

	/**
	 * Creates a dedicated visual type described by host Desc and ties given ISMComponents to it.
	 * @return The index of the visual type
	 */
	MASSREPRESENTATION_API FStaticMeshInstanceVisualizationDescHandle AddVisualDescWithISMComponents(const FStaticMeshInstanceVisualizationDesc& Desc, TArrayView<TObjectPtr<UInstancedStaticMeshComponent>> ISMComponents);

	/**
	 * Fetches FMassISMCSharedData indicated by DescriptionIndex, or nullptr if it's not a valid index
	 */
	MASSREPRESENTATION_API const FMassISMCSharedData* GetISMCSharedDataForDescriptionIndex(const int32 DescriptionIndex) const;

	/**
	 * Fetches FMassISMCSharedData indicated by an ISMC, or nullptr if the ISMC is not represented by any shared data.
	 */
	MASSREPRESENTATION_API const FMassISMCSharedData* GetISMCSharedDataForInstancedStaticMesh(const UInstancedStaticMeshComponent* ISMC) const;

	/**
	 * Visits each in-game visible static-mesh visual owned by this component across ISMC and MassEngine dynamic ISM backends.
	 * Invokes Callback with the mesh and live instance count, including 0-instance renderers.
	 * Holds UE_MT_SCOPED_READ_ACCESS on InstancedStaticMeshInfosDetector (checked where ENABLE_MT_DETECTOR is enabled)
	 * and iterates ISMCSharedData by index, so Callback must not call mutating visual-desc APIs on this component.
	 */
	MASSREPRESENTATION_API void ForEachVisibleStaticMeshVisual(TFunctionRef<void(const UStaticMesh&, int32)> Callback) const;

	/** Returns whether this component latched the MassEngine dynamic ISM backend on initialization. */
	bool UsesMassEngineISM() const
	{
		return bUseMassEngineISM;
	}

	/**
	 * Removes all data associated with a given VisualizationIndex. Note that this is safe to do only if there are no
	 * entities relying on this index. No entity data patching will take place.
	 */
	MASSREPRESENTATION_API void RemoveVisualDesc(const FStaticMeshInstanceVisualizationDescHandle VisualizationHandle);

	/** Get the array of all visual instance informations */
	FMassInstancedStaticMeshInfoArrayView GetMutableVisualInfos()
	{
		FMassInstancedStaticMeshInfoArrayView View = MAKE_MASS_INSTANCED_STATIC_MESH_INFO_ARRAY_VIEW(MakeArrayView(InstancedStaticMeshInfos), InstancedStaticMeshInfosDetector);
		return MoveTemp(View);
	}

	/** Destroy all visual instances */
 	MASSREPRESENTATION_API void ClearAllVisualInstances();

	/** Increments on every ClearAllVisualInstances, so code holding desc handles can tell they were freed. */
	uint32 GetClearAllCount() const
	{
		return ClearAllCount;
	}

	/** Dirty render state on all static mesh components */
 	MASSREPRESENTATION_API void DirtyVisuals();

	/** Signal the beginning of the static mesh instance changes, used to prepare the batching update of the static mesh instance transforms*/
	MASSREPRESENTATION_API void BeginVisualChanges();

	/** Signal the end of the static mesh instance changes, used to batch apply the transforms on the static mesh instances*/
	MASSREPRESENTATION_API void EndVisualChanges();

protected:
	/**
	 * Process all removed IDs in FMassISMCSharedData and apply to the ISM component.
	 */
	MASSREPRESENTATION_API void ProcessRemoves(UInstancedStaticMeshComponent& ISMComponent, FMassISMCSharedData& SharedData, bool bUpdateNavigation = true);
	
	/** 
	 * Applies changes accumulated in SharedData while manually updating the Instance ID mapping. This approach is done in preparation 
	 * to upcoming ISM changes to keep the mapping management more secure (by making mapping private and fully component-owned).
	 */
	MASSREPRESENTATION_API void HandleChangesWithExternalIDTracking(UInstancedStaticMeshComponent& ISMComponent, FMassISMCSharedData& SharedData);

	/** Applies accumulated add/remove deltas on a MassEngine DynamicManagedGroup entity without a UInstancedStaticMeshComponent. */
	MASSREPRESENTATION_API bool HandleMassEngineChangesWithExternalIDTracking(FMassEntityManager& EntityManager, FMassISMCSharedData& SharedData);

	/** Resolves the world's FMassEntityManager when available. */
	MASSREPRESENTATION_API FMassEntityManager* GetMassEntityManager() const;

	/** Recreate all the static mesh components from the InstancedStaticMeshInfos */
	MASSREPRESENTATION_API void ConstructStaticMeshComponents();

	/** Overridden to make sure this component is only added to a MassVisualizer actor */
	MASSREPRESENTATION_API virtual void PostInitProperties() override;

	/**
	 * Creates LODSignificance ranges for all the meshes indicated by Info
	 * @param ForcedStaticMeshRefKeys if not empty will be used when adding individual FMassStaticMeshInstanceVisualizationMeshDesc
	 *	instances to LOD significance ranges.
	 */	
	MASSREPRESENTATION_API void BuildLODSignificanceForInfo(FMassInstancedStaticMeshInfo& Info
		, TConstArrayView<FISMCSharedDataKey> StaticMeshRefKeys);

	/** Either adds an element to InstancedStaticMeshInfos or reuses an existing entry based on InstancedStaticMeshInfosFreeIndices*/
	MASSREPRESENTATION_API FStaticMeshInstanceVisualizationDescHandle AddInstancedStaticMeshInfo(const FStaticMeshInstanceVisualizationDesc& Desc);

	/** The information of all the instanced static meshes. Make sure to use AddInstancedStaticMeshInfo to add elements to it */
	UPROPERTY(Transient)
	TArray<FMassInstancedStaticMeshInfo> InstancedStaticMeshInfos;
	UE_MT_DECLARE_RW_ACCESS_DETECTOR(InstancedStaticMeshInfosDetector);

	/** Indices to InstancedStaticMeshInfos that have been released and can be reused */
	TArray<FStaticMeshInstanceVisualizationDescHandle> InstancedStaticMeshInfosFreeIndices;

	/** Mapping from ISMComponent (indicated by FISMCSharedDataKey) to corresponding VisualDescHandle */
	TMap<FISMCSharedDataKey, FStaticMeshInstanceVisualizationDescHandle> ISMComponentMap;

	FMassISMCSharedDataMap ISMCSharedData;

private:
	/**
	 * Collision-free key for MeshDescToISMCMap matching all backend-relevant mesh fields
	 * while ignoring LOD ranges so meshes share renderers across LODs.
	 */
	struct FMeshDescBackendKey
	{
		TObjectKey<UStaticMesh> Mesh;
		TArray<TObjectKey<UMaterialInterface>> MaterialOverrides;
		TObjectKey<UClass> ISMComponentClass;
		FTransform LocalTransform = FTransform::Identity;
		TEnumAsByte<EComponentMobility::Type> Mobility = EComponentMobility::Movable;
		bool bCastShadows = false;
		bool bRequiresExternalInstanceIDTracking = false;

		FMeshDescBackendKey() = default;
		FMeshDescBackendKey(const FMassStaticMeshInstanceVisualizationMeshDesc& MeshDesc, bool bUseMassEngine);

		bool operator==(const FMeshDescBackendKey& Other) const
		{
			return Mesh == Other.Mesh
				&& MaterialOverrides == Other.MaterialOverrides
				&& ISMComponentClass == Other.ISMComponentClass
				&& bCastShadows == Other.bCastShadows
				&& bRequiresExternalInstanceIDTracking == Other.bRequiresExternalInstanceIDTracking
				&& Mobility == Other.Mobility
				&& LocalTransform.GetTranslation() == Other.LocalTransform.GetTranslation()
				&& LocalTransform.GetScale3D() == Other.LocalTransform.GetScale3D()
				&& LocalTransform.GetRotation() == Other.LocalTransform.GetRotation();
		}

		friend uint32 GetTypeHash(const FMeshDescBackendKey& Key)
		{
			uint32 Hash = GetTypeHash(Key.Mesh);
			Hash = HashCombine(GetTypeHash(Key.bCastShadows), Hash);
			Hash = HashCombine(GetTypeHash(Key.bRequiresExternalInstanceIDTracking), Hash);
			Hash = HashCombine(GetTypeHash(Key.Mobility.GetValue()), Hash);
			Hash = HashCombine(GetTypeHash(Key.LocalTransform), Hash);
			Hash = HashCombine(GetTypeHash(Key.ISMComponentClass), Hash);
			for (const TObjectKey<UMaterialInterface>& MaterialOverride : Key.MaterialOverrides)
			{
				Hash = HashCombine(GetTypeHash(MaterialOverride), Hash);
			}
			return Hash;
		}
	};

	/**
	 * Mapping FMeshDescBackendKey to FMassISMCSharedData entries for all FMassStaticMeshInstanceVisualizationMeshDesc
	 * that did not come with an external ISMC explicitly provided. Used only for initialization.
	 * Note that FMassStaticMeshInstanceVisualizationMeshDesc added via AddVisualDescWithISMComponents never enter this map.
	 */
	TMap<FMeshDescBackendKey, FISMCSharedDataKey> MeshDescToISMCMap;

	/** Latched value of mass.representation.UseMassEngineISM captured at component init so mid-session toggles cannot mix backends. */
	bool bUseMassEngineISM = false;

protected:
	/** Indices to InstancedStaticMeshInfos that need their SMComponent constructed */
	TArray<FStaticMeshInstanceVisualizationDescHandle> InstancedSMComponentsRequiringConstructing;

public:
	/**
	 * Get the index of the visual type, will add a new one if does not exist.
	 * A new desc's instanced skinned mesh components and LOD significance ranges are created and registered before this returns
	 * when CanConstructSkinnedMeshComponentsNow() holds, otherwise at the next BeginVisualChanges.
	 * Until then the desc's FMassInstancedSkinnedMeshInfo is not IsValid().
	 * @param Desc is the information for the visual that will be instantiated later via AddVisualInstance()
	 * @return The index of the visual type
	 */
	MASSREPRESENTATION_API FSkinnedMeshInstanceVisualizationDescHandle FindOrAddSkinnedMeshInstanceVisualDesc(const FSkinnedMeshInstanceVisualizationDesc& Desc);

	UE_DEPRECATED(5.9, "No longer supported. Use FindOrAddSkinnedMeshInstanceVisualDesc instead.")
	MASSREPRESENTATION_API FSkinnedMeshInstanceVisualizationDescHandle AddSkinnedMeshInstanceVisualDescWithComponent(const FSkinnedMeshInstanceVisualizationDesc& Desc, UInstancedSkinnedMeshComponent& InstancedSkinnedMeshComponent);

	UE_DEPRECATED(5.9, "No longer supported. Use FindOrAddSkinnedMeshInstanceVisualDesc instead.")
	MASSREPRESENTATION_API FSkinnedMeshInstanceVisualizationDescHandle AddSkinnedMeshInstanceVisualDescWithComponents(const FSkinnedMeshInstanceVisualizationDesc& Desc, TArrayView<TObjectPtr<UInstancedSkinnedMeshComponent>> InstancedSkinnedMeshComponents);

	/**
	 * Fetches FMassInstancedSkinnedMeshComponentSharedData indicated by DescriptionIndex, or nullptr if it's not a valid index
	 */
	MASSREPRESENTATION_API const FMassInstancedSkinnedMeshComponentSharedData* GetSharedDataForDescriptionIndex(const int32 DescriptionIndex) const;

	/**
	 * Fetches FMassInstancedSkinnedMeshComponentSharedData indicated by an InstancedSkinnedMeshComponent, or nullptr if the InstancedSkinnedMeshComponent is not represented by any shared data.
	 */
	MASSREPRESENTATION_API const FMassInstancedSkinnedMeshComponentSharedData* GetSharedDataForInstancedSkinnedMeshComponent(const UInstancedSkinnedMeshComponent* InstancedSkinnedMeshComponent) const;

	/**
	 * Removes the bookkeeping associated with a given VisualizationHandle. Safe only when no entities rely on this handle,
	 * since no entity data patching takes place. A pinned desc is removed by its last unpin. A component's shared data and
	 * map entry stay while another desc references it, and components themselves stay registered.
	 */
	MASSREPRESENTATION_API void RemoveSkinnedMeshInstanceVisualDesc(const FSkinnedMeshInstanceVisualizationDescHandle VisualizationHandle);

	/** Keeps VisualizationHandle's desc alive through RemoveSkinnedMeshInstanceVisualDesc, for code that caches the handle. */
	MASSREPRESENTATION_API void PinSkinnedMeshInstanceVisualDesc(const FSkinnedMeshInstanceVisualizationDescHandle VisualizationHandle);

	/** Releases one pin. The last unpin of a desc removed while pinned removes it. */
	MASSREPRESENTATION_API void UnpinSkinnedMeshInstanceVisualDesc(const FSkinnedMeshInstanceVisualizationDescHandle VisualizationHandle);

	/** Game thread. Attaches Entity's instance of child mesh i to its instance of parent mesh ParentMeshIndices[i] until ClearEntityAttachment.
	 *  The caller places both. False for an unbuilt desc or mismatched indices. A child mesh holds at most 254 parents at once. */
	MASSREPRESENTATION_API bool SetEntityAttachment(FMassEntityHandle Entity
		, FSkinnedMeshInstanceVisualizationDescHandle ChildHandle
		, FSkinnedMeshInstanceVisualizationDescHandle ParentHandle
		, TConstArrayView<int32> ParentMeshIndices);

	/** Detaches Entity's instances in ChildHandle's meshes and drops what SetEntityAttachment recorded for them. Game thread. */
	MASSREPRESENTATION_API void ClearEntityAttachment(FMassEntityHandle Entity, FSkinnedMeshInstanceVisualizationDescHandle ChildHandle);

	/**
	 * Releases the tracks kept through the release delay that use SequenceIndex on TransformProvider.
	 * Call before TransformProvider releases that sequence.
	 */
	MASSREPRESENTATION_API void ReleaseKeptTracksOnSequence(const UAnimSequenceTransformProviderDataInstance* TransformProvider, int32 SequenceIndex);

	/** Get the array of all visual instance informations */
	FMassInstancedSkinnedMeshInfoArrayView GetMutableInstanceVisualInfos()
	{
		FMassInstancedSkinnedMeshInfoArrayView View = MAKE_MASS_INSTANCED_SKINNED_MESH_INFO_ARRAY_VIEW(MakeArrayView(InstancedSkinnedMeshInfos), InstancedSkinnedMeshInfosDetector);
		return MoveTemp(View);
	}

	const FMassSkinnedMeshResolvedAnimState* FindResolvedAnimState(const FMassEntityHandle& EntityHandle) const
	{
		return ResolvedAnimStates.Find(EntityHandle);
	}

#if !UE_BUILD_SHIPPING
	/**
	 * Re-applies each mesh desc's MinimumAllowedLOD, raised by mass.representation.ISKM.ForceMinimumAllowedLOD,
	 * to every already-constructed instanced skinned mesh component. Marks render state dirty on each
	 * component it changes, so this is for debug and perf iteration rather than per-frame use.
	 * Game thread only: it calls MarkRenderStateDirty and does not guard the thread itself.
	 */
	MASSREPRESENTATION_API void RefreshInstancedSkinnedMeshMinimumAllowedLOD();
#endif // !UE_BUILD_SHIPPING

protected:
	/**
	 * Process all removed IDs in FMassInstancedSkinnedMeshComponentSharedData and apply to the Instanced Skinned Mesh component.
	 */
	MASSREPRESENTATION_API void ProcessRemovesForComponent(UInstancedSkinnedMeshComponent& InstancedSkinnedMeshComponent, FMassInstancedSkinnedMeshComponentSharedData& SharedData);

	UE_DEPRECATED(5.9, "External ID tracking is no longer supported.")
	MASSREPRESENTATION_API void HandleChangesWithExternalIDTrackingForComponent(UInstancedSkinnedMeshComponent& InstancedSkinnedMeshComponent, FMassInstancedSkinnedMeshComponentSharedData& SharedData);

	/**
	 * Removes the bookkeeping associated with VisualizationHandle, dropping each component's shared data and map entry once
	 * its last referencing desc is freed while leaving components registered. Caller holds write access on InstancedSkinnedMeshInfosDetector.
	 */
	MASSREPRESENTATION_API void FreeSkinnedMeshInstanceVisualDesc(const FSkinnedMeshInstanceVisualizationDescHandle VisualizationHandle);

	/** Resolve bone attachments for ISKM descs that specify AttachParentMeshIndex, and for entity attachments. */
	MASSREPRESENTATION_API void ResolveBoneAttachments();

	/** The ResolveBoneAttachments pass for components with entity attachments. */
	MASSREPRESENTATION_API void ResolveEntityAttachments();

	/** Detaches RemovedEntities' attached instances in ParentSharedData's child meshes and queues them to attach again once a parent
	 *  instance exists. Children whose instance is already removed are skipped. */
	MASSREPRESENTATION_API void DetachChildInstances(const FMassInstancedSkinnedMeshComponentSharedData& ParentSharedData
		, TConstArrayView<FMassEntityHandle> RemovedEntities);

	/** Recreate all the instanced skinned mesh components from the InstancedSkinnedMeshInfos */
	MASSREPRESENTATION_API void ConstructSkinnedMeshComponents();

	/**
	 * True when a newly registered skinned mesh desc can have its components built immediately rather than at the next BeginVisualChanges:
	 * mass.representation.ISKM.ConstructComponentsOnRegistration is on, the caller is on the game thread and not in a closed AutoRTFM transaction,
	 * this component is registered, its owner has a root component, and the world is not tearing down.
	 */
	MASSREPRESENTATION_API bool CanConstructSkinnedMeshComponentsNow() const;

	/**
	 * Builds the components and LOD significance ranges for one desc, unless it already has components.
	 * The caller holds write access on InstancedSkinnedMeshInfosDetector.
	 * @param VisualDescHandle desc to build, valid in InstancedSkinnedMeshInfos
	 * @param TransientInstancedSkinnedMeshComponents scratch array, reset per desc, passed in so a batch reuses one allocation
	 */
	MASSREPRESENTATION_API void ConstructSkinnedMeshComponentsForDesc(FSkinnedMeshInstanceVisualizationDescHandle VisualDescHandle
		, TArray<UInstancedSkinnedMeshComponent*>& TransientInstancedSkinnedMeshComponents);

	/**
	 * Creates LODSignificance ranges for all the meshes indicated by Info
	 * @param MeshRefKeys if not empty will be used when adding individual FMassSkinnedMeshInstanceVisualizationMeshDesc
	 *	instances to LOD significance ranges.
	 */
	MASSREPRESENTATION_API void BuildLODSignificanceForInstancedSkinnedMeshInfo(FMassInstancedSkinnedMeshInfo& Info, TConstArrayView<UInstancedSkinnedMeshComponent*> MeshRefKeys);

	/** Either adds an element to InstancedSkinnedMeshInfos or reuses an existing entry based on InstancedSkinnedMeshInfosFreeIndices*/
	MASSREPRESENTATION_API FSkinnedMeshInstanceVisualizationDescHandle AddInstancedSkinnedMeshInfo(const FSkinnedMeshInstanceVisualizationDesc& Desc);

	/** The information of all the instanced skinned meshes. Make sure to use AddInstancedSkinnedMeshInfo to add elements to it */
	UPROPERTY(Transient)
	TArray<FMassInstancedSkinnedMeshInfo> InstancedSkinnedMeshInfos;
	UE_MT_DECLARE_RW_ACCESS_DETECTOR(InstancedSkinnedMeshInfosDetector);

	/** Indices to InstancedSkinnedMeshInfos that have been released and can be reused */
	TArray<FSkinnedMeshInstanceVisualizationDescHandle> InstancedSkinnedMeshInfosFreeIndices;

	/** Maps each tracked component to the desc that created it. Other descs can share it, so the handle may be stale or reused while kept alive. */
	TMap<FInstancedSkinnedMeshComponentSharedDataKey, FSkinnedMeshInstanceVisualizationDescHandle> InstancedSkinnedMeshComponentMap;

	FMassInstancedSkinnedMeshComponentSharedDataMap InstancedSkinnedMeshComponentSharedData;

	/** 
	 * Mapping FMassSkinnedMeshInstanceVisualizationMeshDesc hash to FMassInstancedSkinnedMeshSharedData entries for all FMassSkinnedMeshInstanceVisualizationMeshDesc
	 * that didn't come with Instanced Skinned Mesh Component explicitly provided. Used only for initialization.
	 * Note that FMassSkinnedMeshInstanceVisualizationMeshDesc that were added with InstancedSkinnedMeshComponents provided directly
	 * (via AddVisualDescWithComponents call) will never make it to this map.
	 */
	TMap<uint32, FInstancedSkinnedMeshComponentSharedDataKey> MeshDescToInstancedSkinnedMeshComponentMap;

	/** Indices to InstancedSkinnedMeshInfos that need their Skinned Mesh Component constructed */
	TArray<FSkinnedMeshInstanceVisualizationDescHandle> InstancedSkinnedMeshComponentsRequiringConstructing;

	/** Resolved animation state per entity, populated during EndVisualChanges().
	 * Keyed by entity handle - one entry per entity regardless of how many ISKMs it has.
	 * Read by processors that need to push animation state to UAF during representation handoff. */
	Experimental::TRobinHoodHashMap<FMassEntityHandle, FMassSkinnedMeshResolvedAnimState> ResolvedAnimStates;

	uint32 ClearAllCount = 0;
};
