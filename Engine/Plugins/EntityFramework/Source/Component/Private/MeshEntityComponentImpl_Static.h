// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MeshEntityComponentImpl.h"
#include "StaticMeshSceneProxyDesc.h"
#include "StaticMeshComponentLODInfo.h"

class FStaticMeshEntityComponentInterface;
class FComponentModule;
class FStaticMeshComponentHelper;

namespace Nanite
{
	class FNaniteResourcesHelper;
	namespace Private
	{
		struct FAuditMaterialSlotInfo;

		template<class T>
		TArray<FAuditMaterialSlotInfo, TInlineAllocator<32>> GetMaterialSlotInfos(const T& Object);

		template<class T>
		FString GetMaterialMeshName(const T& Object);
	}
}

namespace verse
{
class entity;
}

/** Implementation for mesh_component supporting UStaticMesh */
struct FMeshEntityComponentImpl_Static : public FMeshEntityComponentImpl, public IStaticMeshComponent
{
	using Super = FMeshEntityComponentImpl;

	UE_MESH_ENTITY_COMPONENT_IMPL_TYPE(FMeshEntityComponentImpl_Static, FMeshEntityComponentImpl)

	explicit FMeshEntityComponentImpl_Static(verse::mesh_component& InOwner)
		: FMeshEntityComponentImpl(InOwner)
	{
	}

	friend FStaticMeshEntityComponentInterface;
	friend FComponentModule;
	friend FStaticMeshComponentHelper;
	friend Nanite::FNaniteResourcesHelper;
	using FMeshEntityComponentImpl::GetMaterial;
	template<class T> friend TArray<Nanite::Private::FAuditMaterialSlotInfo, TInlineAllocator<32>> Nanite::Private::GetMaterialSlotInfos(const T& Object);
	template<class T> friend FString Nanite::Private::GetMaterialMeshName(const T& Object);

	// FMeshEntityComponentBaseImpl interface
	virtual void OnOwnerBeginDestroy() override;
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

	// FMeshEntityComponentImpl interface
	virtual void InitializeMass(TNotNull<verse::entity*> Entity) override;
	virtual void InitializeSceneProxyDescDynamicProperties() override;
	virtual UStreamableRenderAsset* GetStreamableNaniteAsset() const override;
	virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override;

	virtual FBoxSphereBounds ComputeBounds(const FTransform& LocalToWorld) const override;
	virtual void SetParameterFromProperty(const FProperty* InProperty) override;
	virtual int32 GetNumMaterials() const override;
	virtual IMaterial* GetMaterial(int32 MaterialIndex) const override;
	virtual UBodySetup* GetBodySetup() const override;
	virtual bool GetSocketTransform(FName InSocketName, FTransform& OutTransform, bool bWorldSpace) const override;
	virtual bool HasSocket(FName InSocketName) const override;
	virtual bool AreSocketTransformsFixed() const override { return true; }
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) override;
#endif

	// IPrimitiveComponent support overrides
	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;
	virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
	virtual void CreateRenderState(FRegisterComponentContext* Context) override;
	virtual void DestroyRenderState() override;
	virtual bool ShouldCreateRenderState() const override;
	virtual FPrimitiveSceneProxyDesc& GetSceneProxyDesc() override { return SceneProxyDesc; }

	// IStaticMeshComponent support
#if WITH_EDITOR
	virtual void OnMeshAssetRedirected() override;
	virtual void OnMeshRebuild(bool bRenderDataChanged) override;
	virtual void PreStaticMeshCompilation() override;
	virtual void PostStaticMeshCompilation() override;
#endif
	UStaticMesh* GetStaticMesh() const override;
	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override { return this; }

	const Nanite::FResources* GetNaniteResources() const;
	FPrimitiveSceneProxy* CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite);
	bool UseNaniteOverrideMaterials(bool bDoingMaterialAudit) const;
	bool ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const;
	UMaterialInterface* GetNaniteAuditMaterial(int32 MaterialIndex) const;
	IMaterial* GetMaterial(int32 MaterialIndex, bool bDoingNaniteMaterialAudit) const;
	bool IsDisallowNanite() const;
	bool IsForceDisableNanite() const;
	bool IsForceNaniteForMasked() const;
	int32 GetForcedLodModel() const;
	float GetNanitePixelProgrammableDistance() const;
	int32 GetWorldPositionOffsetDisableDistance() const;
	bool EvaluateWorldPositionOffsetInRayTracing() const;
	bool GetOverrideMinLOD() const;
	int32 GetMinLOD() const;
	bool GetForceNaniteForMasked() const;
#if WITH_EDITORONLY_DATA
	bool IsDisplayNaniteFallbackMesh() const;
#endif
	bool HasValidNaniteData() const;
	bool IsReverseCulling() const { return false; }
	void GetMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterialSlotOverlayMaterials) const {}
	UMaterialInterface* GetOverlayMaterial() const { return nullptr; }
	virtual int32 GetMaterialSlotIndex(FName InMaterialSlotName) const override;
	virtual float GetStreamingScale() const override;
	FStaticMeshSceneProxyDesc SceneProxyDesc;

	/** Dummy LOD data, needed for now to allow FStaticMeshComponentHelper to function */
	TArray<FStaticMeshComponentLODInfo> LODData;
};
