// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ReflectionEnvironmentSceneExtension.h"
#include "ShowFlags/LightingShowFlags.h"

#include "AmbientLightingVolumeRendering.h"
#include "AmbientLightingVolumeSceneProxy.h"
#include "Components/AmbientLightingVolumeComponent.h"
#include "Components/ReflectionCaptureComponent.h"
#include "LogRenderer.h"
#include "Math/ScaleMatrix.h"
#include "PlanarReflectionSceneProxy.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneProxy.h"
#include "ReflectionCaptureDefinitions.h"
#include "RHIResourceUtils.h"
#include "ScenePrivate.h"
#include "SceneProxies/ReflectionCaptureProxy.h"
#include "SkyLightSceneProxy.h"
#include "StateStream/AmbientLightingVolumeStateStream.h"
#include "StateStream/StateStreamSceneExtension.h"

IMPLEMENT_SCENE_EXTENSION(FReflectionEnvironmentSceneExtension);

extern TAutoConsoleVariable<float> CVarReflectionCaptureRuntimeFadeInTime;
extern TAutoConsoleVariable<float> CVarReflectionCaptureRuntimeSmoothBlendTime;

FReflectionEnvironmentSceneExtension::FReflectionEnvironmentSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, ReflectionSceneData(InScene.GetShaderPlatform())
{
}

FReflectionEnvironmentSceneExtension::~FReflectionEnvironmentSceneExtension()
{
	ReflectionSceneData.CubemapArray.ReleaseResource();
}

void FReflectionEnvironmentSceneExtension::InitExtension(FScene& InScene)
{
	FStateStreamSceneExtension* StateStreamExtension = InScene.GetExtensionPtr<FStateStreamSceneExtension>();
	if (StateStreamExtension && ProjectSupportsAmbientLightingVolumes(InScene.GetShaderPlatform()))
	{
		StateStreamExtension->AddStateStreams<UE::StateStream::AmbientLightingVolume::FEntity>();
	}
}

ISceneExtensionUpdater* FReflectionEnvironmentSceneExtension::CreateUpdater()
{
	return new FReflectionEnvironmentSceneExtensionUpdater(*this);
}

ISceneExtensionRenderer* FReflectionEnvironmentSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	return new FRenderer(InSceneRenderer, *this);
}

static void GetDefaultSkyLightSceneParameters(FSkyLightSceneParameters& OutParameters, FRDGBuilder& GraphBuilder)
{
	OutParameters = FReflectionEnvironmentSceneExtension::GetSceneParameters(nullptr);
}

IMPLEMENT_SCENE_UB_STRUCT(FSkyLightSceneParameters, SkyLight, GetDefaultSkyLightSceneParameters);

FSkyLightSceneParameters FReflectionEnvironmentSceneExtension::GetSceneParameters(const FScene* InScene)
{
	const FSkyLightSceneProxy* SkyLight = InScene ? InScene->GetExtension<FReflectionEnvironmentSceneExtension>().GetSkyLight() : nullptr;

	FSkyLightSceneParameters Parameters;
	if (SkyLight)
	{
		const bool bApplyPrecomputedBentNormalShadowing =
			SkyLight->bCastShadows
			&& SkyLight->bWantsStaticShadowing;

		Parameters.ApplyPrecomputedBentNormalShadowingFlag = bApplyPrecomputedBentNormalShadowing ? 1.0f : 0.0f;
		Parameters.AffectReflectionFlag = SkyLight->bAffectReflection ? 1.0f : 0.0f;
		Parameters.AffectGlobalIlluminationFlag = SkyLight->bAffectGlobalIllumination ? 1.0f : 0.0f;
		Parameters.VolumetricScatteringIntensity = SkyLight->VolumetricScatteringIntensity;
	}
	else
	{
		Parameters.ApplyPrecomputedBentNormalShadowingFlag = 0.0f;
		Parameters.AffectReflectionFlag = 0.0f;
		Parameters.AffectGlobalIlluminationFlag = 0.0f;
		Parameters.VolumetricScatteringIntensity = 0.0f;
	}

	return Parameters;
}

bool FReflectionEnvironmentSceneExtension::ShouldCacheReflectionCaptures() const
{
	return Scene.GetShadingPath() == EShadingPath::Mobile || IsForwardShadingEnabled(Scene.GetShaderPlatform());
}

void FReflectionEnvironmentSceneExtension::SetSkyLight(FSkyLightSceneProxy* LightProxy, bool bSkyLightAdded)
{
	SkyLight = LightProxy;
	if (bSkyLightAdded)
	{
		SkyLightSceneData.RealTimeSlicedReflectionCapture = FRealTimeSlicedReflectionCapture();
	}
	ReflectionSceneData.bSkylightHasChanged = true;
	Scene.InvalidatePathTracedOutput();
}

bool FReflectionEnvironmentSceneExtension::IsSkyLightRealTimeCaptureEnabled() const
{
	return SkyLight && SkyLight->bRealTimeCaptureEnabled;
}

bool FReflectionEnvironmentSceneExtension::HasSkyLightWithCubemapSource() const
{
	return SkyLight && (SkyLight->ProcessedTexture || SkyLight->bRealTimeCaptureEnabled);
}

bool FReflectionEnvironmentSceneExtension::HasDynamicSkyLight() const
{
	return SkyLight && (!SkyLight->bHasStaticLighting || !IsStaticLightingAllowed());
}

bool FReflectionEnvironmentSceneExtension::CanSampleSkyLightRealTimeCaptureData() const
{
	// We need a sky light, with bRealTimeCaptureEnabled (only true if supported by the platform settings) and if the captured data is ready.
	return IsSkyLightRealTimeCaptureEnabled() && SkyLightSceneData.ConvolvedSkyRenderTargetReadyIndex >= 0;
}

bool FReflectionEnvironmentSceneExtension::CanSampleSkyLightCubemap() const
{
	return SkyLight && ((SkyLight->ProcessedTexture && SkyLight->ProcessedTexture->TextureRHI) || CanSampleSkyLightRealTimeCaptureData());
}

FRHITexture* FReflectionEnvironmentSceneExtension::GetSkyLightCubemapRHI() const
{
	if (CanSampleSkyLightRealTimeCaptureData())
	{
		return SkyLightSceneData.ConvolvedSkyRenderTarget[SkyLightSceneData.ConvolvedSkyRenderTargetReadyIndex]->GetRHI();
	}

	if (SkyLight && SkyLight->ProcessedTexture)
	{
		return SkyLight->ProcessedTexture->TextureRHI;
	}

	return nullptr;
}

float FReflectionEnvironmentSceneExtension::GetSkyLightOcclusionMaxDistance(float Default) const
{
	return SkyLight && !SkyLight->bWantsStaticShadowing ? SkyLight->OcclusionMaxDistance : Default;
}

void FReflectionEnvironmentSceneExtension::ReleasePathTracingSkylight()
{
	SkyLightSceneData.PathTracingSkylightTexture.SafeRelease();
	SkyLightSceneData.PathTracingSkylightPdf.SafeRelease();
}

bool FReflectionEnvironmentSceneExtension::UpdateCachedSkyLightState()
{
	bool bNeedsStaticMeshUpdate = false;

	const bool bLastFrameShouldRenderSkylightInBasePass = bCachedShouldRenderSkylightInBasePass;
	const bool bIsTranslucent = false;
	bCachedShouldRenderSkylightInBasePass = ShouldRenderSkylightInBasePass(bIsTranslucent);

	if (bCachedShouldRenderSkylightInBasePass != bLastFrameShouldRenderSkylightInBasePass)
	{
		// Mark the scene as needing static draw lists to be recreated if needed
		// The base pass chooses shaders based on whether there's a skylight in the scene, and that is cached in static draw lists
		UE_CLOGF(!GIsEditor, LogRenderer, Log, "Forcing update for all mesh draw commands: SkyLight change");
		bNeedsStaticMeshUpdate = true;
	}

	const bool bLastFrameSkyLightRealTimeCapture = bCachedSkyLightRealTimeCapture;
	bCachedSkyLightRealTimeCapture = CanSampleSkyLightRealTimeCaptureData();
	if (bCachedSkyLightRealTimeCapture != bLastFrameSkyLightRealTimeCapture)
	{
		// When real time capture on the sky light is toggled, we also need to recreate draw list for parameters.
		UE_CLOGF(!GIsEditor, LogRenderer, Log, "Forcing update for all mesh draw commands: SkyLight real-time capture change");
		bNeedsStaticMeshUpdate = true;
	}

	return bNeedsStaticMeshUpdate;
}

bool FReflectionEnvironmentSceneExtension::ShouldRenderSkylightInBasePass(bool bIsTranslucent) const
{
	if (IsMobilePlatform(Scene.GetShaderPlatform()))
	{
		return false;
	}
	else
	{
		bool bRenderSkyLight = SkyLight && !SkyLight->bHasStaticLighting;

		if (bIsTranslucent)
		{
			// Both stationary and movable skylights are applied in base pass for translucent materials
			bRenderSkyLight = bRenderSkyLight
				&& (FReadOnlyCVARCache::EnableStationarySkylight() || !SkyLight->bWantsStaticShadowing);
		}
		else
		{
			// For opaque materials, stationary skylight is applied in base pass but movable skylight
			// is applied in a separate render pass (bWantssStaticShadowing means stationary skylight)
			bRenderSkyLight = bRenderSkyLight
				&& ((FReadOnlyCVARCache::EnableStationarySkylight() && SkyLight->bWantsStaticShadowing)
					|| (!SkyLight->bWantsStaticShadowing
						&& IsForwardShadingEnabled(Scene.GetShaderPlatform())));
		}

		return bRenderSkyLight;
	}
}

void FReflectionEnvironmentSceneExtension::UpdatePrimitiveStateAllocation()
{
	// Grown on the render thread outside relevance; the parallel relevance tasks only write existing slots.
	PrimitiveStates.SetNum(Scene.GetMaxPersistentPrimitiveIndex());
}

bool FReflectionEnvironmentSceneExtension::NeedsCachedReflectionCaptureUpdate(SceneData::FPrimitiveId ScenePrimitiveId) const
{
	// Cached reflection captures are only consumed on mobile and desktop forward.
	return PrimitiveStates.IsValidIndex(ScenePrimitiveId)
		&& PrimitiveStates[ScenePrimitiveId].bNeedsCachedReflectionCaptureUpdate
		&& ShouldCacheReflectionCaptures();
}

bool FReflectionEnvironmentSceneExtension::CacheReflectionCaptures(const FPrimitiveSceneInfo* PrimitiveSceneInfo) const
{
	const SceneData::FPrimitiveId ScenePrimitiveId = PrimitiveSceneInfo->GetSceneDataId();
	if (!PrimitiveStates.IsValidIndex(ScenePrimitiveId))
	{
		return false;
	}

	FPrimitiveReflectionState& State = PrimitiveStates[ScenePrimitiveId];

	// do not use Scene.PrimitiveBounds here, as it may be not initialized yet
	const FBoxSphereBounds BoxSphereBounds = PrimitiveSceneInfo->Proxy->GetBounds();

	const FPlanarReflectionSceneProxy* PreviousPlanarReflectionProxy = State.CachedPlanarReflectionProxy;
	const FReflectionCaptureProxyBase* PreviousReflectionCaptureProxy = State.CachedReflectionCaptureProxy;

	State.CachedReflectionCaptureProxy = FindClosestReflectionCapture(BoxSphereBounds.Origin);
	State.CachedPlanarReflectionProxy = FindClosestPlanarReflection(BoxSphereBounds);

	State.bNeedsCachedReflectionCaptureUpdate = 0;

	return PreviousPlanarReflectionProxy != State.CachedPlanarReflectionProxy || PreviousReflectionCaptureProxy != State.CachedReflectionCaptureProxy;
}

int32 FReflectionEnvironmentSceneExtension::GetSingleCaptureIndex(SceneData::FPrimitiveId ScenePrimitiveId) const
{
	// Get index if proxy exists, otherwise fall back to index 0 which will contain the default black cubemap
	const FReflectionCaptureProxyBase* CachedReflectionCaptureProxy = GetCachedReflectionCaptureProxy(ScenePrimitiveId);
	return CachedReflectionCaptureProxy ? CachedReflectionCaptureProxy->SortedCaptureIndex : 0;
}

void FReflectionEnvironmentSceneExtension::RequestCachedReflectionCaptureUpdate(SceneData::FPrimitiveId ScenePrimitiveId)
{
	if (PrimitiveStates.IsValidIndex(ScenePrimitiveId))
	{
		PrimitiveStates[ScenePrimitiveId].bNeedsCachedReflectionCaptureUpdate = 1;
	}
}

void FReflectionEnvironmentSceneExtension::RemoveCachedReflectionCapture(SceneData::FPrimitiveId ScenePrimitiveId, const FReflectionCaptureProxyBase* ChangedProxy)
{
	if (!PrimitiveStates.IsValidIndex(ScenePrimitiveId))
	{
		return;
	}

	FPrimitiveReflectionState& State = PrimitiveStates[ScenePrimitiveId];
	if (State.CachedReflectionCaptureProxy && (ChangedProxy == State.CachedReflectionCaptureProxy || ChangedProxy == nullptr))
	{
		State.CachedReflectionCaptureProxy = nullptr;
		State.bNeedsCachedReflectionCaptureUpdate = 1;
	}
}

void FReflectionEnvironmentSceneExtension::RemoveCachedPlanarReflection(SceneData::FPrimitiveId ScenePrimitiveId, const FPlanarReflectionSceneProxy* ChangedProxy)
{
	if (!PrimitiveStates.IsValidIndex(ScenePrimitiveId))
	{
		return;
	}

	FPrimitiveReflectionState& State = PrimitiveStates[ScenePrimitiveId];
	if (State.CachedPlanarReflectionProxy && (ChangedProxy == State.CachedPlanarReflectionProxy || ChangedProxy == nullptr))
	{
		State.CachedPlanarReflectionProxy = nullptr;
		State.bNeedsCachedReflectionCaptureUpdate = 1;
	}
}

void FReflectionEnvironmentSceneExtension::RemoveCachedReflectionCaptureFromAllPrimitives(const FReflectionCaptureProxyBase* ChangedProxy)
{
	for (FPrimitiveReflectionState& State : PrimitiveStates)
	{
		if (State.CachedReflectionCaptureProxy && (ChangedProxy == State.CachedReflectionCaptureProxy || ChangedProxy == nullptr))
		{
			State.CachedReflectionCaptureProxy = nullptr;
			State.bNeedsCachedReflectionCaptureUpdate = 1;
		}
	}
}

void FReflectionEnvironmentSceneExtension::RemoveCachedPlanarReflectionFromAllPrimitives(const FPlanarReflectionSceneProxy* ChangedProxy)
{
	for (FPrimitiveReflectionState& State : PrimitiveStates)
	{
		if (State.CachedPlanarReflectionProxy && (ChangedProxy == State.CachedPlanarReflectionProxy || ChangedProxy == nullptr))
		{
			State.CachedPlanarReflectionProxy = nullptr;
			State.bNeedsCachedReflectionCaptureUpdate = 1;
		}
	}
}

FReflectionEnvironmentCachedShadow& FReflectionEnvironmentSceneExtension::FindOrAddRuntimeCaptureCachedShadow(SceneData::FLightId SceneLightId, int32 ProjectionIndex)
{
	check(ProjectionIndex >= 0);
	TArray<FReflectionEnvironmentCachedShadow>& CachedShadows = RuntimeCaptureCachedShadows.FindOrAdd(SceneLightId);
	if (CachedShadows.Num() <= ProjectionIndex)
	{
		CachedShadows.SetNum(ProjectionIndex + 1);
	}
	return CachedShadows[ProjectionIndex];
}

const FReflectionEnvironmentCachedShadow* FReflectionEnvironmentSceneExtension::GetRuntimeCaptureCachedShadow(SceneData::FLightId SceneLightId, int32 ProjectionIndex) const
{
	const TArray<FReflectionEnvironmentCachedShadow>* CachedShadows = RuntimeCaptureCachedShadows.Find(SceneLightId);
	if (CachedShadows && ProjectionIndex >= 0 && ProjectionIndex < CachedShadows->Num())
	{
		return &(*CachedShadows)[ProjectionIndex];
	}
	return nullptr;
}

void FReflectionEnvironmentSceneExtensionUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	// A light recreated mid-timeslice must not inherit the removed light's atlas entry, so its shadow is rejected for the remaining faces.
	FScene::FLightSceneData& LightSceneData = Extension->Scene.LightSceneData;
	for (SceneData::FLightId SceneLightId : LightSceneData.GetIdView(LightSceneData.MakeFilter().OnlyDeleted()))
	{
		Extension->RuntimeCaptureCachedShadows.Remove(SceneLightId);
	}
}

void FReflectionEnvironmentSceneExtensionUpdater::PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
{
	FScene& Scene = Extension->Scene;

	// Cover any newly allocated persistent ids before relevance can write the new slots.
	Extension->UpdatePrimitiveStateAllocation();

	// Primitives that moved this update may have a different closest capture; refresh the association on the next render.
	// Runs before the add pass so added primitives still end up cached below.
	for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(Scene.PrimitiveData.MakeFilter().Dirty(Scene.PrimitiveData.Transforms)))
	{
		Extension->RequestCachedReflectionCaptureUpdate(ScenePrimitiveId);
	}

	// Primitives that were added or re-added this update start from a fresh slot (persistent ids can be reused)
	// and get their cached capture association refreshed.
	const bool bCacheReflectionCaptures = Extension->ShouldCacheReflectionCaptures();
	auto Filter = Scene.PrimitiveData.MakeFilter().Dirty(Scene.PrimitiveData.PendingAddToScene);
	for (SceneData::FPrimitiveId ScenePrimitiveId : Scene.PrimitiveData.GetIdView(Filter))
	{
		if (Extension->PrimitiveStates.IsValidIndex(ScenePrimitiveId))
		{
			Extension->PrimitiveStates[ScenePrimitiveId] = FReflectionEnvironmentSceneExtension::FPrimitiveReflectionState();
		}

		if (bCacheReflectionCaptures)
		{
			if (const FPrimitiveSceneInfo* PrimitiveSceneInfo = Scene.GetPrimitiveSceneInfo(ScenePrimitiveId))
			{
				Extension->CacheReflectionCaptures(PrimitiveSceneInfo);
			}
		}
	}

	// Rebuild the sorted captures and capture uniform buffers, and refresh cached associations on capture changes.
	Extension->UpdateSceneData();
}


void FReflectionEnvironmentSceneExtension::CreateReflectionCaptureProxy(UReflectionCaptureComponent* Component)
{
	if (!Component->SceneProxy)
	{
		Component->SceneProxy = Component->CreateSceneProxy();

		FReflectionCaptureProxy* Proxy = Component->SceneProxy;
		const FVector Position = Component->GetComponentLocation();

		ENQUEUE_RENDER_COMMAND(FAddCaptureCommand)(
			[this, Component, Proxy, Position](FRHICommandListBase& RHICmdList)
		{
			if (Proxy->bUsingPreviewCaptureData)
			{
				FPlatformAtomics::InterlockedIncrement(&Scene.NumUnbuiltReflectionCaptures);
			}

			ReflectionSceneData.SetRegisteredReflectionCapturesHasChanged();
			const int32 PackedIndex = ReflectionSceneData.RegisteredReflectionCaptures.Add(Proxy);

			Proxy->PackedIndex = PackedIndex;
			ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Add(FSphere(Position, Proxy->InfluenceRadius));

			if (Scene.GetFeatureLevel() <= ERHIFeatureLevel::ES3_1)
			{
				Proxy->UpdateMobileUniformBuffer(RHICmdList);
			}

			checkSlow(ReflectionSceneData.RegisteredReflectionCaptures.Num() == ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Num());
		});
	}
}

void FReflectionEnvironmentSceneExtension::DestroyReflectionCaptureProxy(UReflectionCaptureComponent* Component)
{
	if (Component->SceneProxy)
	{
		FReflectionCaptureProxy* Proxy = Component->SceneProxy;

		ENQUEUE_RENDER_COMMAND(FRemoveCaptureCommand)(
			[this, Proxy] (FRHICommandListBase&)
		{
			if (Proxy->bUsingPreviewCaptureData)
			{
				FPlatformAtomics::InterlockedDecrement(&Scene.NumUnbuiltReflectionCaptures);
			}

			ReflectionSceneData.SetRegisteredReflectionCapturesHasChanged();

			// Need to clear out all reflection captures on removal to avoid dangling pointers.
			// Only mobile and desktop forward populate CachedReflectionCaptureProxy; on deferred there is nothing to clear.
			if (ShouldCacheReflectionCaptures())
			{
				RemoveCachedReflectionCaptureFromAllPrimitives(Proxy);
			}

			int32 CaptureIndex = Proxy->PackedIndex;
			if (ReflectionSceneData.RegisteredReflectionCaptures.IsValidIndex(CaptureIndex))
			{
				ReflectionSceneData.RegisteredReflectionCaptures.RemoveAtSwap(CaptureIndex);
				ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.RemoveAtSwap(CaptureIndex);

				if (ReflectionSceneData.RegisteredReflectionCaptures.IsValidIndex(CaptureIndex))
				{
					FReflectionCaptureProxyBase* OtherCapture = ReflectionSceneData.RegisteredReflectionCaptures[CaptureIndex];
					OtherCapture->PackedIndex = CaptureIndex;
				}
			}

			delete Proxy;

			checkSlow(ReflectionSceneData.RegisteredReflectionCaptures.Num() == ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Num());
		});

		// Disassociate the primitive's scene proxy.
		Component->SceneProxy = nullptr;
	}
}

void FReflectionEnvironmentSceneExtension::AddReflectionCapture(UReflectionCaptureComponent* Component)
{
	CreateReflectionCaptureProxy(Component);
}

void FReflectionEnvironmentSceneExtension::RemoveReflectionCapture(UReflectionCaptureComponent* Component)
{
	DestroyReflectionCaptureProxy(Component);
}

void FReflectionEnvironmentSceneExtension::RefreshReflectionCaptureBounds(FReflectionCaptureProxyBase* Proxy, const FMatrix& Transform, FRHICommandListBase& RHICmdList)
{
	ReflectionSceneData.SetRegisteredReflectionCapturesHasChanged();

	// A runtime capture can have a live proxy with no registry slot -- tint-only volumes, volumes disabled by
	// r.AmbientLightingVolume.AllowSceneCapture, and any the budget loop deactivated.
	if (ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.IsValidIndex(Proxy->PackedIndex))
	{
		ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius[Proxy->PackedIndex] = FSphere(Transform.GetOrigin(), Proxy->InfluenceRadius);
	}
	else
	{
		check(Proxy->IsAmbientLightingVolume());
	}

	if (Scene.GetFeatureLevel() <= ERHIFeatureLevel::ES3_1)
	{
		Proxy->UpdateMobileUniformBuffer(RHICmdList);
	}
}

void FReflectionEnvironmentSceneExtension::UpdateBakedReflectionCaptureTransform(UReflectionCaptureComponent* Component)
{
	if (Component->SceneProxy)
	{
		const FReflectionCaptureMapBuildData* MapBuildData = Component->GetMapBuildData();
		bool bUsingPreviewCaptureData = MapBuildData == NULL;

		FReflectionCaptureProxy* Proxy = Component->SceneProxy;
		FMatrix Transform = Component->GetComponentTransform().ToMatrixWithScale();
		float InfluenceRadius = Component->GetInfluenceBoundingRadius();

		ENQUEUE_RENDER_COMMAND(UpdateBakedReflectionCaptureTransformCommand)(
			[this, Proxy, Transform, InfluenceRadius, bUsingPreviewCaptureData](FRHICommandListBase& RHICmdList)
		{
			if (Proxy->bUsingPreviewCaptureData)
			{
				FPlatformAtomics::InterlockedDecrement(&Scene.NumUnbuiltReflectionCaptures);
			}

			Proxy->bUsingPreviewCaptureData = bUsingPreviewCaptureData;

			if (Proxy->bUsingPreviewCaptureData)
			{
				FPlatformAtomics::InterlockedIncrement(&Scene.NumUnbuiltReflectionCaptures);
			}

			Proxy->SetTransform(Transform);
			Proxy->InfluenceRadius = InfluenceRadius;

			RefreshReflectionCaptureBounds(Proxy, Transform, RHICmdList);
		});
	}
}

void FReflectionEnvironmentSceneExtension::ReleaseReflectionCubemap(UReflectionCaptureComponent* CaptureComponent)
{
	bool bRemoved = false;
	for (TSparseArray<UReflectionCaptureComponent*>::TIterator It(ReflectionSceneData.AllocatedReflectionCapturesGameThread); It; ++It)
	{
		UReflectionCaptureComponent* CurrentCapture = *It;

		if (CurrentCapture == CaptureComponent)
		{
			It.RemoveCurrent();
			bRemoved = true;
			break;
		}
	}

	if (bRemoved)
	{
		ENQUEUE_RENDER_COMMAND(RemoveCaptureCommand)(
			[CaptureComponent, this] (FRHICommandListBase&)
			{
				int32 IndexToFree = -1;

				const FCaptureComponentSceneState* ComponentStatePtr = ReflectionSceneData.AllocatedReflectionCaptureState.Find(CaptureComponent);
				if (ComponentStatePtr)
				{
					// We track removed captures so we can remap them when reallocating the cubemap array
					check(ComponentStatePtr->CubemapIndex != -1);
					IndexToFree = ComponentStatePtr->CubemapIndex;
				}

				const bool bDidRemove = ReflectionSceneData.AllocatedReflectionCaptureState.Remove(CaptureComponent);
				if (bDidRemove && (IndexToFree != -1))
				{
					ReflectionSceneData.CubemapArraySlotsUsed[IndexToFree] = false;
				}
			});
	}
}

const FReflectionCaptureProxyBase* FReflectionEnvironmentSceneExtension::FindClosestReflectionCapture(FVector Position) const
{
	checkSlow(IsInParallelRenderingThread());
	float ClosestDistanceSquared = FLT_MAX;
	int32 ClosestInfluencingCaptureIndex = INDEX_NONE;

	// Linear search through the scene's reflection captures
	// ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius has been packed densely to make this coherent in memory
	for (int32 CaptureIndex = 0; CaptureIndex < ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius.Num(); CaptureIndex++)
	{
		const FSphere& ReflectionCapturePositionAndRadius = ReflectionSceneData.RegisteredReflectionCapturePositionAndRadius[CaptureIndex];

		const float DistanceSquared = (ReflectionCapturePositionAndRadius.Center - Position).SizeSquared();

		// If the Position is inside the InfluenceRadius of a ReflectionCapture
		if (DistanceSquared <= FMath::Square(ReflectionCapturePositionAndRadius.W))
		{
			// Choose the closest ReflectionCapture or record the first one found.
			if (ClosestInfluencingCaptureIndex == INDEX_NONE || DistanceSquared < ClosestDistanceSquared)
			{
				const FReflectionCaptureProxyBase* Proxy = ReflectionSceneData.RegisteredReflectionCaptures[CaptureIndex];

				// The single capture per-primitive path this services only supports specular, so we should skip captures with no specular contribution
				if (!Proxy->IsAmbientLightingVolume() || static_cast<const FAmbientLightingVolumeSceneProxy*>(Proxy)->bSceneCaptureContributesSpecular)
				{
					ClosestDistanceSquared = DistanceSquared;
					ClosestInfluencingCaptureIndex = CaptureIndex;
				}
			}
		}
	}

	return ClosestInfluencingCaptureIndex != INDEX_NONE ? ReflectionSceneData.RegisteredReflectionCaptures[ClosestInfluencingCaptureIndex] : NULL;
}

const FPlanarReflectionSceneProxy* FReflectionEnvironmentSceneExtension::FindClosestPlanarReflection(const FBoxSphereBounds& Bounds) const
{
	checkSlow(IsInParallelRenderingThread());
	const FPlanarReflectionSceneProxy* ClosestPlanarReflection = NULL;
	float ClosestDistance = FLT_MAX;
	FBox PrimitiveBoundingBox(Bounds.Origin - Bounds.BoxExtent, Bounds.Origin + Bounds.BoxExtent);

	// Linear search through the scene's planar reflections
	for (int32 CaptureIndex = 0; CaptureIndex < PlanarReflections.Num(); CaptureIndex++)
	{
		FPlanarReflectionSceneProxy* CurrentPlanarReflection = PlanarReflections[CaptureIndex];
		const FBox ReflectionBounds = CurrentPlanarReflection->WorldBounds;

		if (PrimitiveBoundingBox.Intersect(ReflectionBounds))
		{
			const float Distance = FMath::Abs(CurrentPlanarReflection->ReflectionPlane.PlaneDot(Bounds.Origin));

			if (Distance < ClosestDistance)
			{
				ClosestDistance = Distance;
				ClosestPlanarReflection = CurrentPlanarReflection;
			}
		}
	}

	return ClosestPlanarReflection;
}

const FPlanarReflectionSceneProxy* FReflectionEnvironmentSceneExtension::GetForwardPassGlobalPlanarReflection() const
{
	// For the forward pass just pick first planar reflection.

	if (PlanarReflections.Num() > 0)
	{
		return PlanarReflections[0];
	}

	return nullptr;
}

void FReflectionEnvironmentSceneExtension::ApplyWorldOffset(const FVector& InOffset)
{
	for (FReflectionCaptureProxyBase* CaptureProxy : ReflectionSceneData.RegisteredReflectionCaptures)
	{
		FMatrix NewTransform = FMatrix(CaptureProxy->InverseTransform.Inverse().ConcatTranslation((FVector3f)InOffset));
		CaptureProxy->SetTransform(NewTransform);
	}

	for (FPlanarReflectionSceneProxy* PlanarReflection : PlanarReflections)
	{
		PlanarReflection->ApplyWorldOffset(InOffset);
	}
}

template<class T>
static void CreateReflectionCaptureUniformBuffer(const TArray<FReflectionCaptureSortData>& SortedCaptures, TUniformBufferRef<T>& OutReflectionCaptureUniformBuffer)
{
	T SamplePositionsBuffer;
	for (int32 CaptureIndex = 0; CaptureIndex < SortedCaptures.Num(); CaptureIndex++)
	{
		SamplePositionsBuffer.PositionHighAndRadius[CaptureIndex] = FVector4f(SortedCaptures[CaptureIndex].Position.High, SortedCaptures[CaptureIndex].Radius);

		// PositionLow.w carries the packed refresh-blend state: integer = source cubemap array index, fractional = alpha.
		// A value of 0 means no active blend; the shader skips the cross-fade with a single compare.
		SamplePositionsBuffer.PositionLow[CaptureIndex] = FVector4f(SortedCaptures[CaptureIndex].Position.Low, SortedCaptures[CaptureIndex].SmoothBlendEncoded);

		SamplePositionsBuffer.CaptureProperties[CaptureIndex] = SortedCaptures[CaptureIndex].CaptureProperties;
		SamplePositionsBuffer.CaptureOffsetAndAverageBrightness[CaptureIndex] = SortedCaptures[CaptureIndex].CaptureOffsetAndAverageBrightness;
		SamplePositionsBuffer.InverseTransform[CaptureIndex] = SortedCaptures[CaptureIndex].InverseTransform;
		SamplePositionsBuffer.CaptureScales[CaptureIndex] = SortedCaptures[CaptureIndex].CaptureScales;
		SamplePositionsBuffer.CaptureCullDistanceParams[CaptureIndex] = SortedCaptures[CaptureIndex].CaptureCullDistanceParams;
	}

	OutReflectionCaptureUniformBuffer = TUniformBufferRef<T>::CreateUniformBufferImmediate(SamplePositionsBuffer, UniformBuffer_MultiFrame);
}

static void CreateMobileReflectionCaptureData(FRHICommandListBase& RHICmdList, const TArray<FReflectionCaptureSortData>& SortedCaptures, FShaderResourceViewRHIRef& OutReflectionCaptureData)
{
	static_assert(sizeof(FMatrix44f) == 4 * sizeof(FVector4f));

	check(SortedCaptures.Num() <= MOBILE_MAX_NUM_REFLECTION_CAPTURES);

	// Sized for the full uniform block, which a real UBO binding must cover.
	TArray<FVector4f> CaptureData;
	CaptureData.SetNumZeroed(MOBILE_REFLECTION_CAPTURE_FLOAT4_COUNT);
	for (int32 CaptureIndex = 0; CaptureIndex < SortedCaptures.Num(); CaptureIndex++)
	{
		const FReflectionCaptureSortData& Capture = SortedCaptures[CaptureIndex];
		FVector4f* Dest = &CaptureData[CaptureIndex * MOBILE_REFLECTION_CAPTURE_FLOAT4_STRIDE];
		Dest[0] = FVector4f(Capture.Position.High, Capture.Radius);
		Dest[1] = FVector4f(Capture.Position.Low, Capture.SmoothBlendEncoded);
		Dest[2] = Capture.CaptureProperties;
		Dest[3] = Capture.CaptureOffsetAndAverageBrightness;
		FMemory::Memcpy(&Dest[4], &Capture.InverseTransform, sizeof(FMatrix44f));
		Dest[8] = Capture.CaptureScales;
		Dest[9] = Capture.CaptureCullDistanceParams;
	}

	const FRHIBufferCreateDesc CreateDesc =
		FRHIBufferCreateDesc::Create(TEXT("MobileReflectionCaptureData"), uint32(CaptureData.Num() * sizeof(FVector4f)), sizeof(FVector4f),
			EBufferUsageFlags::Static | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UniformBuffer)
		.SetInitialState(ERHIAccess::SRVMask);
	FBufferRHIRef Buffer = UE::RHIResourceUtils::CreateBufferWithArray(RHICmdList, CreateDesc, CaptureData);
	OutReflectionCaptureData = RHICmdList.CreateShaderResourceView(Buffer, FRHIViewDesc::CreateBufferSRV().SetTypeFromBuffer(Buffer));
}

void FReflectionEnvironmentSceneExtension::UpdateSceneData()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_UpdateReflectionSceneData)

	ReflectionSceneData.SortedCaptures.Reset(ReflectionSceneData.RegisteredReflectionCaptures.Num());
	ReflectionSceneData.NumBoxCaptures = 0;
	ReflectionSceneData.NumSphereCaptures = 0;

	const int32 MaxCubemaps = ReflectionSceneData.CubemapArray.GetMaxRegularCubemaps();
	int32_t PlatformMaxNumReflectionCaptures = FMath::Min(FMath::FloorToInt(GMaxTextureArrayLayers / 6.0f), GetMaxNumReflectionCaptures(Scene.GetShaderPlatform()));

	// Blend-in parameters for runtime captures.  When any capture is mid-fade we need to rebuild the uniform buffer
	// each frame so its CaptureProperties.a value advances even when nothing else has changed.
	const float FadeInDuration = FMath::Max(0.0f, CVarReflectionCaptureRuntimeFadeInTime.GetValueOnRenderThread());
	const double CurrentTime = FApp::GetCurrentTime();
	bool bAnyBlendInProgress = false;

	// Sweep refresh-blend slots: free any whose cross-fade has completed.  A slot's BlendStartTime is stamped by
	// StampRefreshBlendStartTime once the new render lands; before that the slot stays pinned (BlendStartTime < 0)
	// and the shader keeps the source at full strength.
	const float RefreshBlendDuration = FMath::Max(0.0f, CVarReflectionCaptureRuntimeSmoothBlendTime.GetValueOnRenderThread());
	for (FReflectionEnvironmentSceneData::FSmoothBlendEntry& Entry : ReflectionSceneData.RuntimeSmoothBlendSlots)
	{
		if (Entry.OwnerId.IsValid() && Entry.BlendStartTime >= 0.0)
		{
			const float Elapsed = (float)(CurrentTime - Entry.BlendStartTime);
			if (RefreshBlendDuration <= 0.0f || Elapsed >= RefreshBlendDuration)
			{
				Entry = {};
			}
		}
	}

	// Pack visible reflection captures into the uniform buffer, each with an index to its cubemap array entry.
	// GPUScene primitive data stores closest reflection capture as index into this buffer, so this index which must be invalidate every time OutSortData contents change.
	for (int32 ReflectionProxyIndex = 0; ReflectionProxyIndex < ReflectionSceneData.RegisteredReflectionCaptures.Num() && ReflectionSceneData.SortedCaptures.Num() < PlatformMaxNumReflectionCaptures; ReflectionProxyIndex++)
	{
		FReflectionCaptureProxyBase* CurrentCapture = ReflectionSceneData.RegisteredReflectionCaptures[ReflectionProxyIndex];

		FReflectionCaptureSortData NewSortEntry;

		NewSortEntry.CubemapIndex = -1;
		NewSortEntry.FadeAlpha = 1.0f;
		NewSortEntry.CaptureOffsetAndAverageBrightness = FVector4f(CurrentCapture->CaptureOffset, 1.0f);
		NewSortEntry.CaptureProxy = CurrentCapture;
		if (SupportsTextureCubeArray(Scene.GetFeatureLevel()))
		{
			FCaptureComponentSceneState* ComponentStatePtr = ReflectionSceneData.FindShadingState(CurrentCapture);
			if (!ComponentStatePtr)
			{
				// Skip reflection captures without built data to upload
				continue;
			}

			// Skip captures that haven't finished rendering for the current activation, to avoid sampling a stale cubemap slot.
			if (!ComponentStatePtr->bRenderedForShading)
			{
				continue;
			}

			NewSortEntry.CubemapIndex = ComponentStatePtr->CubemapIndex;
			check(NewSortEntry.CubemapIndex < MaxCubemaps || NewSortEntry.CubemapIndex == 0);
			NewSortEntry.CaptureOffsetAndAverageBrightness.W = ComponentStatePtr->AverageBrightness;

			// Match this capture against any active refresh-blend slot and pack (source cube index, alpha) into a
			// single float for PositionLow.w: integer part = SourceCubemapArrayIndex, fractional part = blend alpha.
			// Alpha is clamped strictly below 1 so floor() in the shader recovers the cube index even when the
			// fade has just started.  Setting any non-zero value forces a UB rebuild so the alpha advances per frame.
			// Only runtime volumes are re-rendered in place, so a baked capture never owns a blend slot.
			if (CurrentCapture->FillMode == EReflectionCaptureFillMode::RuntimeSceneCapture)
			{
				const FAmbientLightingVolumeCaptureId BlendOwnerId = static_cast<const FAmbientLightingVolumeSceneProxy*>(CurrentCapture)->Id;

				for (int32 SlotIdx = 0; SlotIdx < ReflectionSceneData.RuntimeSmoothBlendSlots.Num(); SlotIdx++)
				{
					const FReflectionEnvironmentSceneData::FSmoothBlendEntry& Slot = ReflectionSceneData.RuntimeSmoothBlendSlots[SlotIdx];
					if (Slot.OwnerId == BlendOwnerId && Slot.SourceCubemapArrayIndex >= 0)
					{
						float BlendAlpha = 1.0f;
						if (Slot.BlendStartTime >= 0.0)
						{
							BlendAlpha = (RefreshBlendDuration > 0.0f)
								? 1.0f - FMath::Clamp((float)(CurrentTime - Slot.BlendStartTime) / RefreshBlendDuration, 0.0f, 1.0f)
								: 0.0f;
						}
						BlendAlpha = FMath::Min(BlendAlpha, 0.99999f);
						NewSortEntry.SmoothBlendEncoded = (float)Slot.SourceCubemapArrayIndex + BlendAlpha;
						bAnyBlendInProgress = true;
						break;
					}
				}
			}

			// Compute fade alpha from the (Start, Target, StartTime) triple.  Non-steady state forces a uniform buffer rebuild
			// so CaptureProperties.a advances each frame.  Once Alpha reaches Target we latch Start = Target so the next frame
			// can skip the rebuild if no fades are active.
			const float Alpha = ComponentStatePtr->ComputeCurrentFade(CurrentTime, FadeInDuration);
			NewSortEntry.FadeAlpha = Alpha;
			if (ComponentStatePtr->FadeStartValue != ComponentStatePtr->FadeTargetValue)
			{
				bAnyBlendInProgress = true;
				if (Alpha == ComponentStatePtr->FadeTargetValue)
				{
					ComponentStatePtr->FadeStartValue = ComponentStatePtr->FadeTargetValue;
				}
			}
		}

		NewSortEntry.Guid = CurrentCapture->Guid;
		NewSortEntry.Position = CurrentCapture->Position;
		NewSortEntry.Radius = CurrentCapture->InfluenceRadius;

		// Ambient lighting volumes support non-uniform scaling for sphere volumes (ellipsoids) and use different soft transition falloff logic to match skylight tint.
		EReflectionCaptureShaderFlags CaptureFlags = EReflectionCaptureShaderFlags::None;
		if (CurrentCapture->IsAmbientLightingVolume())
		{
			const FAmbientLightingVolumeSceneProxy* Proxy = static_cast<const FAmbientLightingVolumeSceneProxy*>(CurrentCapture);
			const bool bContributesSpecular = Proxy->bSceneCaptureContributesSpecular;
			const bool bContributesDiffuse = Proxy->bSceneCaptureContributesDiffuse;

			// A capture which contributes nothing should be culled earlier and not make it this far
			checkSlow(bContributesSpecular || bContributesDiffuse);

			if (bContributesSpecular)
			{
				EnumAddFlags(CaptureFlags, EReflectionCaptureShaderFlags::ContributesSpecular);
			}

			// Only ambient lighting volume captures convolve irradiance into their low mips, so only they can be sampled for diffuse; the
			// per-volume checkbox then decides whether an eligible volume actually opts in. Baked captures never qualify.
			if (bContributesDiffuse)
			{
				EnumAddFlags(CaptureFlags, EReflectionCaptureShaderFlags::ContributesDiffuse);
			}

			EnumAddFlags(CaptureFlags, EReflectionCaptureShaderFlags::IsAmbientLightingVolume);

			if (Proxy->CullDistance > 0.0f)
			{
				// See GetReflectionCaptureViewDistanceFade.
				const float InvFadeRange = Proxy->CullDistanceFadeRange > 0.0f ? 1.0f / Proxy->CullDistanceFadeRange : UE_BIG_NUMBER;
				NewSortEntry.CaptureCullDistanceParams = FVector4f(Proxy->CullDistance, InvFadeRange, 0.0f, 0.0f);
			}
		}
		else
		{
			// ReflectionCapture components always contribute only specular
			EnumAddFlags(CaptureFlags, EReflectionCaptureShaderFlags::ContributesSpecular);
		}

		const float ShapeAndFlagsValue = PackReflectionCaptureShapeAndFlags(CurrentCapture->Shape, CaptureFlags);
		NewSortEntry.CaptureProperties = FVector4f(CurrentCapture->Brightness, NewSortEntry.CubemapIndex, ShapeAndFlagsValue, NewSortEntry.FadeAlpha);

		if (CurrentCapture->Shape == EReflectionCaptureShape::Plane)
		{
			// The plane fields live on the baked proxy only; an ambient lighting volume is always Box or Sphere.
			checkSlow(!CurrentCapture->IsAmbientLightingVolume());
			const FReflectionCaptureProxy* BakedCapture = static_cast<const FReflectionCaptureProxy*>(CurrentCapture);

			//planes count as boxes in the compute shader.
			++ReflectionSceneData.NumBoxCaptures;
			NewSortEntry.InverseTransform = FMatrix44f(
				FPlane4f(BakedCapture->LocalReflectionPlane),
				FPlane4f((FVector4f)BakedCapture->ReflectionXAxisAndYScale), // LWC_TODO: precision loss
				FPlane4f(0, 0, 0, 0),
				FPlane4f(0, 0, 0, 0));

			NewSortEntry.CaptureScales = FVector4f(0);
		}
		else if (CurrentCapture->Shape == EReflectionCaptureShape::Sphere)
		{
			++ReflectionSceneData.NumSphereCaptures;

			// Ambient lighting volumes are ellipsoids and publish their real per-axis scale and inverse transform.
			if (CurrentCapture->IsAmbientLightingVolume())
			{
				NewSortEntry.InverseTransform = CurrentCapture->InverseTransform;
				NewSortEntry.CaptureScales = FVector4f(CurrentCapture->ScaleVector, CurrentCapture->SoftTransitionDistance);
			}

			// Baked sphere captures ignore component scale entirely, instead using InfluenceRadius.
			else
			{
				const float SafeRadius = FMath::Max(CurrentCapture->InfluenceRadius, UE_KINDA_SMALL_NUMBER);
				NewSortEntry.InverseTransform = FScaleMatrix44f(1.0f / SafeRadius);
				NewSortEntry.CaptureScales = FVector4f(FVector3f(CurrentCapture->InfluenceRadius), CurrentCapture->SoftTransitionDistance);
			}
		}
		else
		{
			++ReflectionSceneData.NumBoxCaptures;
			NewSortEntry.InverseTransform = CurrentCapture->InverseTransform;
			NewSortEntry.CaptureScales = FVector4f(CurrentCapture->ScaleVector, CurrentCapture->SoftTransitionDistance);
		}

		ReflectionSceneData.SortedCaptures.Add(NewSortEntry);
	}

	ReflectionSceneData.SortedCaptures.Sort();

	for (int32 CaptureIndex = 0; CaptureIndex < ReflectionSceneData.SortedCaptures.Num(); CaptureIndex++)
	{
		ReflectionSceneData.SortedCaptures[CaptureIndex].CaptureProxy->SortedCaptureIndex = CaptureIndex;
	}

	// Create uniform buffers with sorted captures.  Also rebuild while any capture is mid blend-in, since
	// CaptureProperties.a changes every frame until the fade completes.
	if (ReflectionSceneData.bRegisteredReflectionCapturesHasChanged ||
		ReflectionSceneData.AllocatedReflectionCaptureStateHasChanged ||
		bAnyBlendInProgress)
	{
		ReflectionSceneData.ReflectionCaptureUniformBuffer.SafeRelease();
		ReflectionSceneData.MobileReflectionCaptureData.SafeRelease();

		if (IsMobilePlatform(Scene.GetShaderPlatform()))
		{
			CreateMobileReflectionCaptureData(FRHICommandListImmediate::Get(), ReflectionSceneData.SortedCaptures, ReflectionSceneData.MobileReflectionCaptureData);
		}
		else
		{
			CreateReflectionCaptureUniformBuffer(ReflectionSceneData.SortedCaptures, ReflectionSceneData.ReflectionCaptureUniformBuffer);
		}
	}

	// If SortedCaptures change, then in case of forward renderer all scene primitives need to be updated, as they 
	// store index into sorted reflection capture uniform buffer for the forward renderer.
	if (ReflectionSceneData.AllocatedReflectionCaptureStateHasChanged)
	{
		if (IsForwardShadingEnabled(Scene.GetShaderPlatform()))
		{
			Scene.PrimitiveData.PrimitivesNeedingUniformBufferUpdate.MarkAllDirty();

			Scene.GPUScene.bUpdateAllPrimitives = true;
		}
		ReflectionSceneData.AllocatedReflectionCaptureStateHasChanged = false;
	}

	// Mark all primitives for reflection proxy update
	if (ShouldCacheReflectionCaptures())
	{
		QUICK_SCOPE_CYCLE_COUNTER(STAT_MarkAllPrimitivesForReflectionProxyUpdate);

		// Mobile needs to re-cache all mesh commands when scene capture data has changed
		const bool bPlatformNeedsStaticMeshUpdate = GetFeatureLevelShadingPath(Scene.GetFeatureLevel()) == EShadingPath::Mobile;

		if (ReflectionSceneData.bRegisteredReflectionCapturesHasChanged)
		{
			// Check if the sorted capture list changed.  If it did, we need to update all primitives that point to a reflection capture.
			bool bSortedCapturesChanged = false;
			if (ReflectionSceneData.SortedCaptures.Num() != ReflectionSceneData.PreChangeSortOrder.Num())
			{
				bSortedCapturesChanged = true;
			}
			else
			{
				for (int32 CaptureIndex = 0; CaptureIndex < ReflectionSceneData.SortedCaptures.Num(); CaptureIndex++)
				{
					if (ReflectionSceneData.SortedCaptures[CaptureIndex] != ReflectionSceneData.PreChangeSortOrder[CaptureIndex])
					{
						bSortedCapturesChanged = true;
						break;
					}
				}
			}
			ReflectionSceneData.PreChangeSortOrder.Empty();

			if (bPlatformNeedsStaticMeshUpdate)
			{
				auto NeedsUpdateRW = Scene.PrimitiveData.PrimitivesNeedingStaticMeshUpdate.GetWriteView();

				// Mark all primitives as needing an update, that are affected by a capture that was updated.
				for (FPrimitiveSceneInfo* Primitive : Scene.PrimitiveData.SceneInfos.GetReadView())
				{
					const SceneData::FPrimitiveId ScenePrimitiveId = Primitive->GetSceneDataId();

					// If we have been flagged as requiring update, track that we need an update, even if CacheReflectionCaptures (which clears this flag)
					// returns false.  This handles the case where a primitive pointed to a modified reflection capture, but no longer does.  In that case,
					// CacheReflectionCaptures() will return false, since the capture pointers will already have been nulled out, and won't change.  We
					// need to generate new draw calls in that case, that don't use the reflection capture.
					bool bNeedsUpdate = NeedsCachedReflectionCaptureUpdate(ScenePrimitiveId);

					// We need to call "CacheReflectionCaptures" for every primitive, even ones not flagged as affected by a changed capture, because it's
					// possible a change to the size or location of a capture causes the primitive to now intersect it.
					if (CacheReflectionCaptures(Primitive))
					{
						bNeedsUpdate = true;
					}

					// Finally, if the sorted captures changed, any primitive pointing to a capture whatsoever must be updated, since the sort indices
					// will have changed globally.
					if (bSortedCapturesChanged && GetCachedReflectionCaptureProxy(ScenePrimitiveId))
					{
						bNeedsUpdate = true;
					}

					if (bNeedsUpdate)
					{
						NeedsUpdateRW.MarkDirty(ScenePrimitiveId);
					}
				}
			}
			else
			{
				// For platforms that don't need caching, remove the cache.
				RemoveCachedReflectionCaptureFromAllPrimitives();
				RemoveCachedPlanarReflectionFromAllPrimitives();
			}

			ReflectionSceneData.bRegisteredReflectionCapturesHasChanged = false;
		}
		
		if (ReflectionSceneData.bSkylightHasChanged)
		{
			if (bPlatformNeedsStaticMeshUpdate)
			{
				// Mark all primitives as needing an update
				// Note: Only visible primitives will actually update their reflection proxy
				Scene.PrimitiveData.PrimitivesNeedingStaticMeshUpdate.MarkAllDirty();
			}
			ReflectionSceneData.bSkylightHasChanged = false;
		}
	}
}

void FReflectionEnvironmentSceneExtension::FRenderer::UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms)
{
	SceneUniforms.Set(SceneUB::SkyLight, GetSceneParameters(&Scene));
}

void FReflectionEnvironmentSceneExtension::FRenderer::SetupSceneReflectionCaptureBuffer()
{
	const FReflectionEnvironmentSceneData& SceneReflectionData = Extension.ReflectionSceneData;
	const TArray<FReflectionCaptureSortData>& SortedCaptures = SceneReflectionData.SortedCaptures;
	const bool bIsMobilePlatform = IsMobilePlatform(Scene.GetShaderPlatform());

	for (FViewInfo& View : Views)
	{
		if (bIsMobilePlatform)
		{
			View.MobileReflectionCaptureData = SceneReflectionData.MobileReflectionCaptureData;
		}
		else
		{
			View.ReflectionCaptureUniformBuffer = SceneReflectionData.ReflectionCaptureUniformBuffer;
		}

		const FVector ViewOrigin = View.ViewMatrices.GetViewOrigin();

		View.NumBoxReflectionCaptures = 0;
		View.NumSphereReflectionCaptures = 0;
		View.FurthestReflectionCaptureDistance = 0.0f;

		if (View.Family->EngineShowFlags.As<FLightingShowFlags>().ReflectionEnvironment && !View.bIsReflectionCapture)
		{
			View.NumBoxReflectionCaptures = SceneReflectionData.NumBoxCaptures;
			View.NumSphereReflectionCaptures = SceneReflectionData.NumSphereCaptures;

			for (const FReflectionCaptureSortData& CaptureData : SortedCaptures)
			{
				const FSphere BoundingSphere(CaptureData.Position.GetVector3d(), CaptureData.Radius);

				const float CullDistance = CaptureData.CaptureCullDistanceParams.X;
				if (CullDistance > 0.0f && FVector::DistSquared(ViewOrigin, BoundingSphere.Center) >= FMath::Square(double(CullDistance)))
				{
					continue;
				}

				const float Distance = View.ViewMatrices.GetWorldToView().TransformPosition(BoundingSphere.Center).Z + BoundingSphere.W;
				View.FurthestReflectionCaptureDistance = FMath::Max(View.FurthestReflectionCaptureDistance, Distance);
			}
		}

		// Record when ALVs are within CullDistance so distant captures can be culled; runs here to cover scene captures and simple tint ALVs.
		for (FReflectionCaptureProxyBase* CaptureProxy : SceneReflectionData.RegisteredReflectionCaptures)
		{
			if (CaptureProxy->IsAmbientLightingVolume())
			{
				FAmbientLightingVolumeSceneProxy* VolumeProxy = static_cast<FAmbientLightingVolumeSceneProxy*>(CaptureProxy);
				if (VolumeProxy->CullDistance > 0.0f
					&& FVector::DistSquared(ViewOrigin, VolumeProxy->VolumeTransform.GetTranslation()) < FMath::Square(double(VolumeProxy->CullDistance)))
				{
					VolumeProxy->ViewFeedback->LastFrameWithinCullDistance.store(View.Family->FrameCounter, std::memory_order_relaxed);
				}
			}
		}
	}
}
