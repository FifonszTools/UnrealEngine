// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ISystemOutputAdapter.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/Processor.h"
#include "MeshEntityComponentImpl.h"
#include "SkinnedMeshSceneProxyDesc.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/BitArray.h"
#include "Mass/EntityQuery.h"
#include "Module/UAFWeakSystemReference.h"
#include "MeshDeformer/MeshEntityDeformerHostImpl.h"

#include "MeshEntityComponentImpl_Skinned.generated.h"

#if WITH_EDITORONLY_DATA
namespace UE::SceneGraph::MeshMaterialSlots { struct FSlotReader; }
#endif // WITH_EDITORONLY_DATA

namespace verse
{
class modifier_stack;
}

namespace UE::EntitySkeletalAnimation
{
class FActorPosePublisher;
}

class UEntitySkeletonModifierStackImpl;
class USkinnedAsset;
class ISkinnedMeshComponent;
class FSkinnedMeshComponentHelper;
class FMeshComponentHelper;
struct FSkinnedMeshSceneProxyDesc;
class UPhysicsAsset;
struct FMeshEntityComponentImpl_Skinned;
class FEntitySkeletalAnimationModule;
struct FEntitySkeletonModifierSystemFragment;

namespace verse
{
class entity;
class skeletal_animation;
}

/**
 * Fragment holding a pointer to the UMeshEntityComponentImpl_Skinned associated with the entity
 */
USTRUCT()
struct FEntitySkinnedAssetImplFragment : public FMassFragment
{
	GENERATED_BODY()

	FEntitySkinnedAssetImplFragment() = default;
	explicit FEntitySkinnedAssetImplFragment(TNotNull<verse::mesh_component*> InOwner);

	FMeshEntityComponentImpl_Skinned* GetImplementation() const;
	TWeakObjectPtr<verse::mesh_component> OwnerComponent;
};

/**
 * Fragment holding a pointer to the USkinnedAsset associated with the entity
 */
USTRUCT()
struct FEntitySkinnedAssetFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	FEntitySkinnedAssetFragment() = default;
	explicit FEntitySkinnedAssetFragment(TNotNull<const USkinnedAsset*> InAsset);

	UPROPERTY(Transient, VisibleAnywhere, Category=Debug)
	TWeakObjectPtr<const USkinnedAsset> Asset;
};

/** Processor responsible for updating current frame's LOD level */ 
UCLASS()
class UMeshEntityComponentImpl_SkinnedLODProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMeshEntityComponentImpl_SkinnedLODProcessor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	FMassEntityQuery EntityQuery;
};

// Implementation for mesh_component supporting USkinnedAsset
struct FMeshEntityComponentImpl_Skinned : public FMeshEntityComponentImpl, public ISkinnedMeshComponent, public UE::UAF::ISystemOutputAdapter
{
	using Super = FMeshEntityComponentImpl;

	UE_MESH_ENTITY_COMPONENT_IMPL_TYPE(FMeshEntityComponentImpl_Skinned, FMeshEntityComponentImpl)

	explicit FMeshEntityComponentImpl_Skinned(verse::mesh_component& InOwner)
		: FMeshEntityComponentImpl(InOwner)
	{
	}

	// Unbinds the systems of the publishers in BoundPosePublishers from this implementation.
	virtual ~FMeshEntityComponentImpl_Skinned() override;

	// Unbinds InPublisher's system output from this implementation and removes InPublisher from BoundPosePublishers.
	// The system keeps running with no output.
	void UnbindPosePublisher(UE::EntitySkeletalAnimation::FActorPosePublisher& InPublisher);

	/**
	 * The material slots of a skinned asset, read from the asset alone. Registered for USkeletalMesh next to the implementation; answers as
	 * GetNumMaterials and GetMaterialSlotIndex do.
	 */
#if WITH_EDITORONLY_DATA
	static UE::SceneGraph::MeshMaterialSlots::FSlotReader MakeMaterialSlotReader();
#endif // WITH_EDITORONLY_DATA

	friend FEntitySkeletalAnimationModule;
	friend FSkinnedMeshComponentHelper;
	friend FMeshComponentHelper;
	friend UMeshEntityComponentImpl_SkinnedLODProcessor;
	friend FEntitySkeletonModifierSystemFragment;
	friend FMeshEntityDeformerHostImpl;
	using FMeshEntityComponentImpl::GetMaterial;

	// FMeshEntityComponentBaseImpl interface
	virtual void OnOwnerBeginDestroy() override;
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;

	// FMeshEntityComponentImpl interface
	virtual void InitializeMass(TNotNull<verse::entity*> Entity) override;
	virtual void OnInitialized() override;
	virtual void BeginSimulation() override;
	virtual void EndSimulation() override;
	virtual void RegisterRenderProxyUpdate() override;
	virtual void AddToWorld() override;
	virtual void RemoveFromWorld() override;
	virtual FBoxSphereBounds ComputeBounds(const FTransform& LocalToWorld) const override;
	virtual FBoxSphereBounds ComputeLocalBounds() const override;
	virtual void InitializeSceneProxyDescDynamicProperties() override;
	virtual UBodySetup* GetBodySetup() const override;
	virtual int32 GetNumMaterials() const override;
	virtual IMaterial* GetMaterial(int32 MaterialIndex) const override;
	virtual void SetParameterFromProperty(const FProperty* InProperty) override;
	virtual FPrimitiveSceneProxyDesc& GetSceneProxyDesc() override { return SceneProxyDesc; }
	virtual void UpdateRenderProxy(float DeltaTime) override;
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) override;
	virtual void SetupPrecachePSOParams(FPSOPrecacheParams& Params) override;
#endif
	virtual bool AreSocketTransformsFixed() const override { return false; }

	// UE::UAF::ISystemOutputAdapter interface
	virtual UE::UAF::ISystemOutputAdapter::FInputData GetInputData() const override;
	virtual void SignalOutputWritten(const UE::UAF::FModuleTaskContext& InContext) override;
	virtual void SignalOutputFinalized(const UE::UAF::FModuleTaskContext& InContext) override;

	// IPrimitiveComponent support overrides
	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;
	virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
	virtual void CreateRenderState(FRegisterComponentContext* Context) override;
	virtual void DestroyRenderState() override;
	virtual bool ShouldCreateRenderState() const override;
	virtual void OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex) override;
	virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override;

	// ISkinnedMeshComponent support
#if WITH_EDITOR
	virtual void PostAssetCompilation() override;
	virtual void PostSkeletalHierarchyChange() override;
#endif
	virtual USkinnedAsset* GetSkinnedAsset() const override;
	virtual FSkeletalMeshObject* GetMeshObject() const override { return MeshObject; }
	virtual int32 GetPredictedLODLevel() const override { return PredictedLODLevel; }
	virtual int32 GetRenderLODIndex() const override;
	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override;

	// Read by FSkinnedMeshComponentHelper::ShouldNaniteSkin, as the scene proxy desc has it. The deformer host reads it when added to the world.
	bool IsDisallowNanite() const { return SceneProxyDesc.IsDisallowNanite(); }
	// Read by FSkinnedMeshComponentHelper::ShouldNaniteSkin, as the scene proxy desc has it. The deformer host reads it when added to the world.
	bool IsForceDisableNanite() const { return SceneProxyDesc.IsForceDisableNanite(); }

	void GetMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterials) const;
	FMaterialRelevance GetMaterialRelevance(EShaderPlatform InShaderPlatform) const;
	UMaterialInterface* GetOverlayMaterial() const;
	const TArray<TObjectPtr<UMaterialInterface>>& GetComponentMaterialSlotsOverlayMaterial() const;
	void GetDefaultMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& AssetMaterialSlotOverlayMaterials) const;
	UPhysicsAsset* GetPhysicsAsset() const;
	FSkeletalMeshObject* CreateMeshObject() const;
	void DestroyMeshObject();
	void InitializeSkinning();
	void UpdateSkinning(bool bInRenderStateRecreating = false);
	void ComputePredictedLODLevel();
	virtual int32 GetMaterialSlotIndex(FName InMaterialSlotName) const override;

	// UMeshEntityComponentBaseImpl interface
	virtual void SetMaterialSlotHidden(FName InMaterialSlotName, bool bHidden) override;

	void InitializeBounds();
	verse::modifier_stack* GetModifierStack() const;

	// True for has_skeletal_animation owners. Bare mesh_components have no stack: they render an external output or the ref pose.
	bool HasModifierStack() const;

	// False on dedicated servers, where nothing can observe the pose
	bool IsPoseOutputObservable() const;

	// UpdateSkinning's pose source: the external output if installed, else the stack's output. Invalid if neither, or on a dedicated server.
	FUAFWeakSystemReference ResolveRenderOutputSystem() const;

	// FMeshEntityComponentBaseImpl socket interface (skeletal bones + sockets).
	virtual bool GetSocketTransform(FName InSocketName, FTransform& OutTransform, bool bWorldSpace) const override;
	virtual bool HasSocket(FName InSocketName) const override;

	FSkinnedMeshSceneProxyDesc SceneProxyDesc{};
	FSkeletalMeshObject* MeshObject = nullptr;

	TObjectPtr<UEntitySkeletonModifierStackImpl> ModifierStackImpl;

	TArray<FTransform> CachedComponentSpacePose;

	/** Bones of CachedComponentSpacePose that hold a posed transform. The LOD evaluated last leaves the rest unwritten. */
	TBitArray<> CachedComponentSpacePoseValidBones;

	bool IsCachedBoneValid(int32 BoneIndex) const
	{
		return CachedComponentSpacePoseValidBones.IsValidIndex(BoneIndex) && CachedComponentSpacePoseValidBones[BoneIndex];
	}

	/** Accumulated set of hidden material slot names (for hideable interface). */
	TSet<FName> HiddenMaterialSlotNames;

	/** Hidden material info per LOD. */
	TArray<FSkelMeshComponentLODInfo> HideableComponentLODInfo;

	void RebuildHiddenMaterialsLODInfo();

	FBoxSphereBounds LocalBounds = FBoxSphereBounds(ForceInit);
	uint32 WriteSerialNumber = 0;
	// Render-output system last read. When it changes (an entry added/removed on top), WriteSerialNumber holds the old
	// system's independent serial, so UpdateSkinning forces a fresh read rather than risk a colliding serial.
	FUAFWeakSystemReference LastRenderOutputSystemRef;
	// Set by FActorPosePublisher (which also binds the output). While valid, UpdateSkinning reads it instead of the stack;
	// it is a bare mesh_component's only pose source.
	FUAFWeakSystemReference ExternalRenderOutputSystemRef;
	// The publishers whose systems output to this implementation. A publisher adds itself when it binds.
	TArray<UE::EntitySkeletalAnimation::FActorPosePublisher*, TInlineAllocator<1>> BoundPosePublishers;
	int32 PredictedLODLevel = 0;
	// The LOD of the last MeshObject->Update, INDEX_NONE before the first one.
	// The deformer runs at this LOD so its outputs match what the mesh object renders.
	int32 RenderLODIndex = INDEX_NONE;
	// Creates and runs the mesh deformer instances (SceneGraph.Mesh.MeshDeformers).
	FMeshEntityDeformerHostImpl DeformerHost{*this};
	int32 MinLodModel = 0;
	uint8 bOverrideMinLod : 1 = false;
	uint8 bIncludeComponentLocationIntoBounds : 1 = false;
	uint8 bHideSkin : 1 = false;
	uint8 bHasSkeletalAnimation : 1 = false;

private:
	/** Index of the material slot named InSlotName in InAsset's materials, INDEX_NONE when it has none. */
	static int32 FindSkinnedAssetSlotIndex(const USkinnedAsset& InAsset, FName InSlotName);
};
