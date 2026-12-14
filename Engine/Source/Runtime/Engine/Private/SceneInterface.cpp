// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneInterface.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "SceneData.h"
#include "SceneTypes.h"
#include "SceneUtils.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/World.h"
#include "FXSystem.h"
#include "PrimitiveUniformShaderParametersBuilder.h"
#include "PrimitiveSceneInfoData.h"
#include "Components/DecalComponent.h"
#include "SceneProxies/DeferredDecalProxy.h"
#include "UnrealEngine.h"

PRAGMA_DISABLE_DEPRECATION_WARNINGS
FSceneInterface::FSceneInterface(ERHIFeatureLevel::Type InFeatureLevel)
	: FRenderSceneInterface(InFeatureLevel, GShaderPlatformForFeatureLevel[InFeatureLevel])
{
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

FSceneInterface::FSceneInterface(EShaderPlatform InShaderPlatform)
	: FRenderSceneInterface(GetMaxSupportedFeatureLevel(InShaderPlatform), InShaderPlatform)
{
}

FGameTime FSceneInterface::GetTickTime() const
{
	check(IsInGameThread());
	const UWorld* World = GetWorld();
	return World ? World->GetTime() : FGameTime::GetTimeSinceAppStart();
}

// Deprecated decal API, forwarding shims to the decal primitive path.
void FSceneInterface::AddDecal(UDecalComponent* Component)
{
	if (Component)
	{
		Component->AddDecalPrimitive(this);
	}
}

void FSceneInterface::RemoveDecal(UDecalComponent* Component)
{
	if (Component)
	{
		Component->RemoveDecalPrimitive(this);
	}
}

void FSceneInterface::UpdateDecalTransform(UDecalComponent* Component)
{
	if (Component)
	{
		Component->UpdateDecalPrimitiveTransform(this);
	}
}

void FSceneInterface::UpdateDecalFadeOutTime(UDecalComponent* Component)
{
	if (Component)
	{
		Component->RestartDecalPrimitiveFadeOut(this);
	}
}

void FSceneInterface::UpdateDecalFadeInTime(UDecalComponent* Component)
{
	if (Component)
	{
		Component->RestartDecalPrimitiveFadeIn(this);
	}
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
void FSceneInterface::BatchUpdateDecals(TArray<FDeferredDecalUpdateParams>&& UpdateParams)
{
	// Thread safe, owners called this from render state tasks on any thread.
	UE_CALL_ONCE([]()
		{
			UE_LOGF(LogEngine, Warning, "FSceneInterface::BatchUpdateDecals is deprecated and draws nothing. Decals are scene primitives now, add an FDecalSceneProxy with FSceneInterface::AddPrimitive (see FDecalPrimitive in Decals/DecalBatching.h).");
		}
	);

	// The caller hands the proxy over with this operation, it is still deleted.
	for (const FDeferredDecalUpdateParams& DecalUpdate : UpdateParams)
	{
		if (DecalUpdate.OperationType == FDeferredDecalUpdateParams::EOperationType::RemoveFromSceneAndDelete)
		{
			delete DecalUpdate.DecalProxy;
		}
	}
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

void FSceneInterface::UpdateAllPrimitiveSceneInfos(FRHICommandListImmediate& RHICmdList, const FGameTime* Time)
{
	FRDGBuilder GraphBuilder(RHICmdList, FRDGEventName(TEXT("UpdateAllPrimitiveSceneInfos")));
	// Declared after the builder so its wait for the update's tasks runs before the builder's allocations go away.
	SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
	UpdateAllPrimitiveSceneInfos(GraphBuilder);
	GraphBuilder.Execute();
}


EShadingPath FSceneInterface::GetShadingPath(ERHIFeatureLevel::Type InFeatureLevel)
{
	return GetFeatureLevelShadingPath(InFeatureLevel);
}

void FSceneInterface::InitializeScenePrimitiveDataEngineImpl(const FScenePrimitiveDataEngine* InScenePrimitiveDataEngineImpl)
{
	check(ScenePrimitiveDataEngineImpl == nullptr);
	check(InScenePrimitiveDataEngineImpl != nullptr);
	ScenePrimitiveDataEngineImpl = InScenePrimitiveDataEngineImpl;
}
//----------------------------------------------------------------------//
// FNullScene
//----------------------------------------------------------------------//

/**
 * No-op scene, allocated wherever there is nothing to render. Compiled in every target so a new
 * FSceneInterface pure virtual cannot be added without updating it.
 */
class FNullScene final : public FSceneInterface
{
public:
public:
	FNullScene(UWorld* InWorld, bool bCreateFXSystem);

	virtual void AddPrimitive(UPrimitiveComponent* Primitive) override {}
	virtual void ReleasePrimitive(UPrimitiveComponent* Primitive) override {}
	virtual void BatchAddPrimitives(TArrayView<UPrimitiveComponent*> InPrimitives) override {}
	virtual void BatchReleasePrimitives(TArrayView<UPrimitiveComponent*> InPrimitives) override {}
	virtual void UpdateAllPrimitiveSceneInfos(FRDGBuilder& GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps = EUpdateAllPrimitiveSceneInfosAsyncOps::None) override {}
	// Nothing to update, so no graph either: a process that hasn't brought up an RHI has none to execute one on
	virtual void UpdateAllPrimitiveSceneInfos(FRHICommandListImmediate& RHICmdList, const FGameTime* Time = nullptr) override {}
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(int32 PrimiteIndex) const final { return nullptr; }
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(FPrimitiveComponentId PrimitiveId) const final { return nullptr; }
	virtual FPrimitiveSceneInfo* GetPrimitiveSceneInfo(const SceneData::FPrimitiveId& ScenePrimitiveId) const final { return nullptr; }

	virtual bool HasAtmosphereLightRequiringLightingBuild() const override { return false; }

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	virtual void AddDecal(UDecalComponent*) override {}
	virtual void RemoveDecal(UDecalComponent*) override {}
	virtual void UpdateDecalTransform(UDecalComponent* Decal) override {}
	virtual void UpdateDecalFadeOutTime(UDecalComponent* Decal) override {};
	virtual void UpdateDecalFadeInTime(UDecalComponent* Decal) override {};
	virtual void BatchUpdateDecals(TArray<FDeferredDecalUpdateParams>&& UpdateParams) override {}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	virtual void GetPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, bool& bHasPrecomputedVolumetricLightmap, FMatrix& PreviousLocalToWorld, int32& SingleCaptureIndex, bool& OutputVelocity) const override;
	virtual void BuildPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, FPrimitiveUniformShaderParametersBuilder& Builder) const override;

	virtual void AddExponentialHeightFog(uint64 Id, const FExponentialHeightFogDynamicState& State) override {}
	virtual void RemoveExponentialHeightFog(uint64 Id) override {}
	virtual bool HasAnyExponentialHeightFog() const override { return false; }

	virtual void RegisterAmbientLightingVolumeCapture(class UAmbientLightingVolumeComponent& Component) override {}
	virtual void UnregisterAmbientLightingVolumeCapture(class UAmbientLightingVolumeComponent& Component) override {}

	virtual FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() override { return nullptr; }
	virtual const FSkyAtmosphereRenderSceneInfo* GetSkyAtmosphereSceneInfo() const override { return nullptr; }

	virtual IAnimBankTransformProvider* GetAnimBankTransformProvider() override { return nullptr; }
	virtual IAnimRuntimeTransformProvider* GetAnimRuntimeTransformProvider() override { return nullptr; }
	virtual IAnimSequenceTransformProvider* GetAnimSequenceTransformProvider() override { return nullptr; }
	virtual ISkinningSceneExtension* GetSkinningSceneExtension() override { return nullptr; }

	virtual void AddHairStrands(FHairStrandsInstance* Proxy) override {}
	virtual void RemoveHairStrands(FHairStrandsInstance* Proxy) override {}
	virtual void GetLightIESAtlasSlot(const FLightSceneProxy* Proxy, FLightRenderParameters* Out) override {}
	virtual void GetRectLightAtlasSlot(const FRectLightSceneProxy* Proxy, FLightRenderParameters* Out) override {}

	virtual void SetPhysicsField(FPhysicsFieldSceneProxy* PhysicsFieldSceneProxy) override {}
	virtual void ResetPhysicsField() override {}

	virtual FVolumetricCloudRenderSceneInfo* GetVolumetricCloudSceneInfo() override { return NULL; }
	virtual const FVolumetricCloudRenderSceneInfo* GetVolumetricCloudSceneInfo() const override { return NULL; }

	virtual void AddWindSource(class UWindDirectionalSourceComponent* WindComponent) override {}
	virtual void RemoveWindSource(class UWindDirectionalSourceComponent* WindComponent) override {}
	virtual void UpdateWindSource(class UWindDirectionalSourceComponent* WindComponent) override {}
	virtual void GetWindParameters_GameThread(const FVector& Position, FVector& OutDirection, float& OutSpeed, float& OutMinGustAmt, float& OutMaxGustAmt) const override;
	virtual void AddSpeedTreeWind(class FVertexFactory* VertexFactory, const class UStaticMesh* StaticMesh) override {}
	virtual void RemoveSpeedTreeWind_RenderThread(class FVertexFactory* VertexFactory, const class UStaticMesh* StaticMesh) override {}
	virtual void UpdateSpeedTreeWind(double CurrentTime) override {}
	virtual FRHIUniformBuffer* GetSpeedTreeUniformBuffer(const FVertexFactory* VertexFactory) const override { return nullptr; }

	virtual void Release() override
	{
		// Server scenes are not tracked by the Renderer module; ReleaseScene expects Release to own the teardown.
		// Deletion is deferred to a render command so it stays ordered wrt  previously enqueued commands.
		FNullScene* Scene = this;
		ENQUEUE_RENDER_COMMAND(FReleaseNullScene)(
			[Scene](FRHICommandListImmediate& RHICmdList)
			{
				delete Scene;
			});
	}

	/**
	 * Retrieves the lights interacting with the passed in primitive and adds them to the out array.
	 *
	 * @param	Primitive				Primitive to retrieve interacting lights for
	 * @param	RelevantLights	[out]	Array of lights interacting with primitive
	 */
	virtual void GetRelevantLights( UPrimitiveComponent* Primitive, TArray<const ULightComponent*>* RelevantLights ) const override {}

	virtual int32 GetRelevantLightCount(UPrimitiveComponent* Primitive) const override
	{
		return 0;
	}

	// Accessors.
	virtual class UWorld* GetWorld() const override
	{
		return World;
	}

	virtual FScene* GetRenderScene() override
	{
		return nullptr;
	}

	virtual const FScene* GetRenderScene() const override
	{
		return nullptr;
	}

	/**
	 * Sets the FX system associated with the scene.
	 */
	virtual void SetFXSystem( class FFXSystemInterface* InFXSystem ) override
	{
		FXSystem = InFXSystem;
	}

	/**
	 * Get the FX system associated with the scene.
	 */
	virtual class FFXSystemInterface* GetFXSystem() override
	{
		return FXSystem;
	}

	virtual bool HasAnyLights() const override { return false; }

	virtual void AddPrimitive(FPrimitiveSceneDesc* Primitive) override {};
	virtual void ReleasePrimitive(FPrimitiveSceneDesc* Primitive) override {};

	virtual void BatchAddPrimitives(TArrayView<FPrimitiveSceneDesc*> InPrimitives) override {};
	virtual void BatchReleasePrimitives(TArrayView<FPrimitiveSceneDesc*> InPrimitives) override {};

	virtual void BatchRemovePrimitives(TConstArrayView<FPrimitiveProxyRelease> InPrimitives) override {}

	virtual void UpdatePrimitivesIsDrawn_RenderThread(TArrayView<FPrimitiveSceneProxy*> PrimitiveSceneProxies, bool bIsDrawn) override {}

private:
	UWorld* World;
	class FFXSystemInterface* FXSystem;
};

FNullScene::FNullScene(UWorld* InWorld, bool bCreateFXSystem)
	: FSceneInterface(GMaxRHIShaderPlatform)
	, World(InWorld)
	, FXSystem(nullptr)
{
	// A scene can be created without a world; then there is nothing to hook up.
	if (!World)
	{
		return;
	}

	World->Scene = this;

	if (bCreateFXSystem)
	{
		World->CreateFXSystem();
	}
	else
	{
		World->FXSystem = nullptr;
		SetFXSystem(nullptr);
	}
}

void FNullScene::GetPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, bool& bHasPrecomputedVolumetricLightmap, FMatrix& PreviousLocalToWorld, int32& SingleCaptureIndex, bool& OutputVelocity) const
{
	PreviousLocalToWorld = FMatrix::Identity;
	SingleCaptureIndex = 0;
	bHasPrecomputedVolumetricLightmap = OutputVelocity = false;
}

void FNullScene::BuildPrimitiveUniformShaderParameters_RenderThread(const FPrimitiveSceneInfo* PrimitiveSceneInfo, FPrimitiveUniformShaderParametersBuilder& Builder) const
{
	Builder.Defaults();
}

void FNullScene::GetWindParameters_GameThread(const FVector& Position, FVector& OutDirection, float& OutSpeed, float& OutMinGustAmt, float& OutMaxGustAmt) const
{
	OutDirection = FVector(1.0f, 0.0f, 0.0f);
	OutSpeed = 0.0f;
	OutMinGustAmt = 0.0f;
	OutMaxGustAmt = 0.0f;
}

FSceneInterface* CreateNullScene(UWorld* World, bool bCreateFXSystem)
{
	return new FNullScene(World, bCreateFXSystem);
}
