// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassMeshRenderStateHelper.h"
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
// The owning LODData member needs the complete type wherever the helper's destructor is instantiated.
#include "StaticMeshComponentLODInfo.h"
#endif

class FColorVertexBuffer;
class UMaterialInterface;
struct FStaticMeshComponentLODInfo;
struct FStaticMeshSceneProxyDesc;
struct FMassRenderStaticMeshFragment;
namespace Nanite
{
	struct FResources;
	struct FMaterialAudit;
}

/**
 * Base helper to handle all the communication to the renderer from Mass for all type of static meshes
 */
struct FMassBaseStaticMeshRenderStateHelper : public FMassMeshRenderStateHelper, public IStaticMeshComponent
{
public:
	using Super = FMassMeshRenderStateHelper;

	FMassBaseStaticMeshRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment);
	virtual ~FMassBaseStaticMeshRenderStateHelper() override = default;

	const FCollisionResponseContainer& GetCollisionResponseToChannels() const;
	UMaterialInterface* GetNaniteAuditMaterial(int32 MaterialIndex) const;
	const Nanite::FResources* GetNaniteResources() const;
	bool HasValidNaniteData() const;
	bool UseNaniteOverrideMaterials(bool bDoingMaterialAudit) const;
	bool ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const;
	virtual UObject const* AdditionalStatObject() const override;
	bool IsReverseCulling() const;
	bool IsDisallowNanite() const;
	bool IsForceDisableNanite() const;
	bool IsForceNaniteForMasked() const;
	int32 GetForcedLodModel() const;
	bool GetOverrideMinLOD() const;
	int32 GetMinLOD() const;
	bool GetForceNaniteForMasked() const;
	int32 GetWorldPositionOffsetDisableDistance() const;
	float GetNanitePixelProgrammableDistance() const;
	bool EvaluateWorldPositionOffsetInRayTracing() const;
#if WITH_EDITORONLY_DATA
	bool IsDisplayNaniteFallbackMesh() const;
#endif

	//~ Begin IStaticMeshComponent interface
#if WITH_EDITOR
	virtual void OnMeshRebuild(bool bRenderDataChanged) override {}
	virtual void PreStaticMeshCompilation() override {}
	virtual void PostStaticMeshCompilation() override;
#endif
	virtual UStaticMesh* GetStaticMesh() const override;
	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override;
	//~ End IStaticMeshComponent interface

	//~ Begin IPrimitiveComponent interface
	/**
	 * The mesh and the textures of its materials, over the bounds last published to the scene, as UStaticMeshComponent reports them.
	 * No light or shadow maps: Mass meshes carry no LODData.
	 * An ISM group reports its group bounds, as UInstancedStaticMeshComponent does.
	 */
	virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override;
	//~ End IPrimitiveComponent interface

	//~ Begin FMassPrimitiveRenderStateHelper interface
	virtual UMaterialInterface* GetMaterial(int32 MaterialIndex) const override;
	virtual int32 GetNumMaterials() const override;
	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;

	/** Marks the helper released, after which GetStaticMesh reports no mesh (see NotifyRenderStateChanged). */
	virtual void OnReleased() override;
#if WITH_EDITOR
	/**
	 * Emits the static-mesh reverse-lookup change notify on top of the base primitive notify.
	 * Suppressed while ReleaseRenderState runs, which emits the key-only unregistration instead.
	 */
	virtual void NotifyRenderStateChanged() override;
#endif
	//~ End FMassPrimitiveRenderStateHelper interface

protected:
	//~ Begin FMassPrimitiveRenderStateHelper interface
	virtual void ResetSceneProxyDescUnsupportedProperties() override;
	virtual void InitializeSceneProxyDescDynamicProperties() override;
	virtual bool ShouldCreateRenderState() const override;
	virtual FPrimitiveSceneProxy* CreateSceneProxy(EMassSceneProxyCreationError* OutError = nullptr) override;
	virtual void ReleaseRenderState(FMassDestroyRenderStateContext* Context) override;

	/** The category authored on the entity's FMassVisualizationMeshFragment, or the primitive default when it carries none. */
	virtual FName GetMeshDrawCommandStatsCategory() const override;
	virtual bool HasStreamableRenderAssets() const override;
#if WITH_EDITOR
	/**
	 * Pending while the mesh compiles.
	 * A creation that reads a mesh property an async build keeps locked finishes the build before returning.
	 * The instanced static mesh group does so for its bounds.
	 */
	virtual EMassRenderStatePreCreateResult PreCreateRenderState() override;
#endif // WITH_EDITOR
	//~ End FMassPrimitiveRenderStateHelper interface

	//~ Begin FMassMeshRenderStateHelper interface
	virtual UMaterialInterface* GetOverlayMaterial() const override;
	virtual const TArray<TObjectPtr<UMaterialInterface>>& GetComponentMaterialSlotsOverlayMaterial() const override;
	virtual void GetDefaultMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterialSlotOverlayMaterials) const override;
	//~ End FMassMeshRenderStateHelper interface

	virtual FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() = 0;
	virtual const FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() const = 0;
	virtual FPrimitiveSceneProxy* CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite);
	UMaterialInterface* GetMaterial(int32 MaterialIndex, bool bDoingNaniteMaterialAudit) const;
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) override;

	/**
	 * Compatibility storage for the engine collect templates, which read Component.LODData directly.
	 * Owning on purpose: a view would silently depend on the source component's array outliving the collect.
	 * Always empty by design, matching the LODData that ResetSceneProxyDescUnsupportedProperties clears
	 * before every proxy build.
	 * If LODData ever becomes supported there, the collects must start copying the desc's data
	 * so precache and proxy stay in sync.
	 */
	TArray<FStaticMeshComponentLODInfo> LODData;
#endif

	/**
	 * Set by OnReleased: the entity may be gone, so GetStaticMesh returns nullptr instead of resolving the fragment-backed desc.
	 * The other desc getters are not guarded.
	 */
	bool bReleased = false;
#if WITH_EDITOR
	/** True for the duration of ReleaseRenderState, so NotifyRenderStateChanged skips the change notify the teardown would otherwise raise. */
	bool bDestroyingRenderState = false;
#endif

	friend class FMeshComponentHelper;
	friend class FPrimitiveComponentHelper;
	friend class FStaticMeshComponentHelper;
	friend class FInstancedStaticMeshComponentHelper;
};

/**
 * Helper to handle all the communication to the renderer from Mass for all type of static meshes
 */
struct FMassStaticMeshRenderStateHelper : public FMassBaseStaticMeshRenderStateHelper
{
public:
	using Super = FMassBaseStaticMeshRenderStateHelper;

	FMassStaticMeshRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const FMassRenderStaticMeshFragment& RenderStaticMeshFragment);
	virtual ~FMassStaticMeshRenderStateHelper() = default;

	/** Source type of the helper's primitive state stream entity: this class. */
	virtual int32 GetEntitySourceTypeId() const override;

	// StaticMesh Fragments helpers
	const FMassRenderStaticMeshFragment& GetRenderStaticMeshFragment() const;
	FMassRenderStaticMeshFragment& GetMutableRenderStaticMeshFragment();

	//~ Begin FMassRenderStateHelper interface
	virtual EMassRenderStateChange GetHandledChanges() const override
	{
		return EMassRenderStateChange::Transform | EMassRenderStateChange::Mesh | EMassRenderStateChange::MeshVisualProperty | EMassRenderStateChange::Selection
			| EMassRenderStateChange::LevelEditingState | EMassRenderStateChange::RenderStateDirty;
	}
	//~ End FMassRenderStateHelper interface

protected:
	//~ Begin FMassPrimitiveRenderStateHelper interface
	/**
	 * Rewrites the bounds for a transform or mesh change,
	 * the mesh desc for a mesh or visual property change,
	 * the custom primitive data copy for a visual property change,
	 * and the editor fields for a visual property, selection or level-editing change.
	 * RenderStateDirty rewrites everything: it carries no information about what moved.
	 */
	virtual void RefreshFromFragments(EMassRenderStateChange Changes, const FMassEntityView& EntityView, const FTransform& RenderTransform
		, FMassRenderPrimitiveFragment& RenderPrimitiveFragment) override;
#if WITH_EDITOR
	virtual bool ShouldCreateRenderState() const override;

	/**
	 * Leaves a change for later while the authored mesh compiles and no render state is live, and answers RebuildProxy without refreshing.
	 * RefreshFromFragments reads the bounds and the render data of the mesh, which an async build keeps locked.
	 * The create pass keeps asking an entity whose gate is open, and PreCreateRenderState refreshes everything once the build is done.
	 * A gated-out entity keeps the change until its next one.
	 */
	virtual EMassRenderStateApplyResult ApplyChangesInPlace(EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context) override;

	/**
	 * Refreshes everything from the fragments ahead of the creation when ApplyChangesInPlace left a change for later.
	 * Pending until then while the authored mesh compiles.
	 */
	virtual EMassRenderStatePreCreateResult PreCreateRenderState() override;
#endif // WITH_EDITOR
	virtual FPrimitiveSceneProxyDesc& GetSceneProxyDesc() override;
	virtual const FPrimitiveSceneProxyDesc& GetSceneProxyDesc() const override;
	//~ End FMassPrimitiveRenderStateHelper interface

	//~ Begin FMassBaseStaticMeshRenderStateHelper interface
	virtual FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() override;
	virtual const FStaticMeshSceneProxyDesc& GetStaticMeshSceneProxyDesc() const override;
	//~ End FMassBaseStaticMeshRenderStateHelper interface

#if WITH_EDITOR
	/** Tests the mesh of FMassStaticMeshFragment, which a mesh swap left for later makes differ from the mesh of the desc. */
	bool IsAuthoredMeshCompiling() const;

	/** Set when ApplyChangesInPlace left a change for later, until everything is refreshed from the fragments. */
	bool bRefreshBeforeCreate = false;
#endif // WITH_EDITOR
};