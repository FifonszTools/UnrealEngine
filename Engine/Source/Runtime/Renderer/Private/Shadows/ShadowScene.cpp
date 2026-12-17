// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShadowScene.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "ScenePrimitiveDataRenderer.h"
#include "Algo/ForEach.h"
#include "ShadowSceneRenderer.h"

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
#include "DynamicPrimitiveDrawing.h"
#include "Lights/LightSceneProxy.h"
#endif

TAutoConsoleVariable<int32> CVarDebugDrawLightActiveStateTracking(
	TEXT("r.Shadow.Scene.DebugDrawLightActiveStateTracking"),
	0,
	TEXT("."),
	ECVF_RenderThreadSafe
);

TAutoConsoleVariable<int32> CVarShadowSceneLightActiveFrameCount(
	TEXT("r.Shadow.Scene.LightActiveFrameCount"),
	10,
	TEXT("Number of frames before a light that has been moving (updated or transform changed) goes to inactive state.\n")
	TEXT("  This determines the number of frames that the MobilityFactor goes to zero over, and thus a higher number spreads invalidations out over a longer time."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarVirtualShadowMapFirstPersonClipmap(
	TEXT( "r.FirstPerson.Shadow.Virtual.Clipmap" ),
	true,
	TEXT( "Enable/Disable support for first-person clipmap for the world-space representation." ),
	ECVF_Scalability | ECVF_RenderThreadSafe
);

static bool IsFirstPersonVirtualShadowMapEnabled(EShaderPlatform ShaderPlatform)
{
	const bool bCVarEnabled = CVarVirtualShadowMapFirstPersonClipmap.GetValueOnRenderThread() != 0;
	const bool bGBufferBitSupported = HasFirstPersonGBufferBit(ShaderPlatform);
	return bCVarEnabled && bGBufferBitSupported;
}

DECLARE_DWORD_COUNTER_STAT(TEXT("Active Light Count"), STAT_ActiveLightCount, STATGROUP_ShadowRendering);

IMPLEMENT_SCENE_EXTENSION(FVirtualShadowScene);


void FVirtualShadowScene::FUpdater::PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet)
{
	// don't spawn async work for no good reason.
	constexpr int32 kMinWorkSizeForAsync = 64;

	auto& LightSceneData =  ShadowScene.Scene.LightSceneData;

	int32 WorkSize = LightSceneChangeSet.AddedLightIds.Num() + LightSceneData.GetIdView(LightSceneData.MakeFilter().Dirty(LightSceneData.TransformDirty)).GetUpperBoundCount();

	// Don't sync, or kick off a new job if there is no work to do.
	if (WorkSize > 0)
	{
		// Need to wait in case the update is performed several times in a row for some reason.
		ShadowScene.SceneChangeUpdateTask.Wait();

		auto Parameters = LightSceneData.MakeParameters()
			.Read(LightSceneData.LightSceneInfoCompact)
			.Read(LightSceneData.TransformDirty);

		ShadowScene.SceneChangeUpdateTask = SceneData::AddProcessingTask(Parameters, { .bCondition = WorkSize > kMinWorkSizeForAsync },
		[this, &LightSceneData, LightSceneChangeSet]
		{
			// Track active lights (those that are or were moving, and thus need updating)
			ShadowScene.ActiveLights.SetNum(FMath::Max(LightSceneChangeSet.PreUpdateMaxIndex, LightSceneChangeSet.PostUpdateMaxIndex), false);
			auto SceneLightSceneInfoCompact = LightSceneData.LightSceneInfoCompact.GetReadView();

			auto UpdateLight = [&](SceneData::FLightId SceneLightId)
			{
				const FLightSceneInfoCompact& LightSceneInfoCompact = SceneLightSceneInfoCompact[SceneLightId];
				FLightCommonData& LightCommonData = ShadowScene.GetOrAddLightCommon(SceneLightId);

				// Mark as not rendered
				LightCommonData.FirstActiveFrameNumber = INDEX_NONE;
				// Only movable lights can become "active" (i.e., having moved recently and thus needing active update)
				if (LightSceneInfoCompact.bIsMovable)
				{
					ShadowScene.ActiveLights[SceneLightId] = true;
					LightCommonData.MobilityFactor = 1.0f;
				}
				else
				{
					ShadowScene.ActiveLights[SceneLightId] = false;
					LightCommonData.MobilityFactor = 0.0f;
					// Go straight to not active
				}	
			};

			for (SceneData::FLightId SceneLightId : LightSceneChangeSet.AddedLightIds)
			{ 
				if (SceneLightSceneInfoCompact[SceneLightId].LightType == LightType_Directional)
				{
					check(ShadowScene.DirectionalLights.FindByPredicate([SceneLightId](const FDirectionalLightData& DirectionalLightData) { return DirectionalLightData.SceneLightId == SceneLightId; }) == nullptr);
					ShadowScene.DirectionalLights.Emplace(FDirectionalLightData{SceneLightId});
				}
				UpdateLight(SceneLightId);
			}

			for (SceneData::FLightId SceneLightId : LightSceneData.GetIdView(LightSceneData.MakeFilter().Dirty(LightSceneData.TransformDirty)))
			{
				UpdateLight(SceneLightId);
			}
		});
	}
}

void FVirtualShadowScene::FUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	auto& LightSceneData = ShadowScene.Scene.LightSceneData;
	// Don't sync if there is no work to do.
	if (LightSceneData.GetIdView(LightSceneData.MakeFilter().OnlyDeleted()).AreAnyValid())
	{
		auto Parameters = LightSceneData.MakeParameters()
			.Read(LightSceneData.LightSceneInfoCompact);

		// Joined by UpdateSceneLights (UnlockAllocations): later PreSceneUpdates must not touch this light state.
		ShadowScene.SceneChangeUpdateTask = SceneData::AddProcessingTask(Parameters,
			// Need to wait in case the update is performed several times in a row for some reason. TODO: should be implicit
			{.Prerequisites = {ShadowScene.SceneChangeUpdateTask} },
			[this, &LightSceneData]()
		{
			auto LightSceneInfosCompact = LightSceneData.LightSceneInfoCompact.GetReadView();
			// Oust all removed Ids.
			for (SceneData::FLightId SceneLightId : LightSceneData.GetIdView(LightSceneData.MakeFilter().OnlyDeleted()))
			{
				ShadowScene.ActiveLights[SceneLightId] = false;
				if (ShadowScene.LightsCommonData.IsValidIndex(SceneLightId))
				{
					ShadowScene.LightsCommonData.RemoveAt(SceneLightId);
				}

				if (LightSceneInfosCompact[SceneLightId].LightType == LightType_Directional)
				{
					int32 DirLightIndex = ShadowScene.DirectionalLights.IndexOfByPredicate([SceneLightId](const FDirectionalLightData& DirectionalLightData) { return DirectionalLightData.SceneLightId == SceneLightId; });
					if (DirLightIndex != INDEX_NONE)
					{
						ShadowScene.DirectionalLights.RemoveAtSwap(DirLightIndex);
					}
				}
			}
		});
	}

	// Note: if moving this to an async task, also make sure to properly sync/depend any use of `AlwaysInvalidatingPrimitives` (which is exposed in GetAlwaysInvalidatingPrimitives)
	for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.RemovedPrimitiveSceneInfos)
	{
		if (PrimitiveSceneInfo->Proxy->GetShadowCacheInvalidationBehavior() == EShadowCacheInvalidationBehavior::Always)
		{
			ShadowScene.AlwaysInvalidatingPrimitives.RemoveSwap(PrimitiveSceneInfo->GetSceneDataId());
		}
		if (ShadowScene.bEnableVirtualShadowMapFirstPersonClipmap && PrimitiveSceneInfo->Proxy->IsFirstPersonWorldSpaceRepresentation())
		{
			ShadowScene.FirstPersonWorldSpacePrimitives.RemoveSwap(PrimitiveSceneInfo);
		}
	}
}

void FVirtualShadowScene::FUpdater::PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
{

	for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.AddedPrimitiveSceneInfos)
	{
		if (PrimitiveSceneInfo->Proxy->GetShadowCacheInvalidationBehavior() == EShadowCacheInvalidationBehavior::Always)
		{
			ShadowScene.AlwaysInvalidatingPrimitives.Add(PrimitiveSceneInfo->GetSceneDataId());
		}
		if (ShadowScene.bEnableVirtualShadowMapFirstPersonClipmap && PrimitiveSceneInfo->Proxy->IsFirstPersonWorldSpaceRepresentation())
		{
			ShadowScene.FirstPersonWorldSpacePrimitives.Add(PrimitiveSceneInfo);
		}
	}

	const bool bNewEnabled = IsFirstPersonVirtualShadowMapEnabled(ShadowScene.Scene.GetShaderPlatform());
	// When toggled we must find all primitives marked for this path
	if (bNewEnabled && !ShadowScene.bEnableVirtualShadowMapFirstPersonClipmap)
	{
		for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ShadowScene.Scene.PrimitiveData.SceneInfos.GetReadView())
		{
			if (PrimitiveSceneInfo->Proxy->IsFirstPersonWorldSpaceRepresentation())
			{
				ShadowScene.FirstPersonWorldSpacePrimitives.Add(PrimitiveSceneInfo);
			}
		}
	}
	ShadowScene.bEnableVirtualShadowMapFirstPersonClipmap = bNewEnabled;

	if (!ShadowScene.bEnableVirtualShadowMapFirstPersonClipmap)
	{
		ShadowScene.FirstPersonWorldSpacePrimitives.Empty();
	}
}

void FVirtualShadowScene::UpdateForRenderedFrame(FRDGBuilder& GraphBuilder)
{
	SceneChangeUpdateTask.Wait();

	const int32 ActiveFrameCount = FMath::Max(1, CVarShadowSceneLightActiveFrameCount.GetValueOnRenderThread());
	
	// 1. FScene::FrameNumber is incremented before a call to render is being dispatched to the RT.
	int32 SceneFrameNumber = Scene.GetFrameNumberRenderThread();
	// Iterate the previously active lights and update
	for (FSceneLightBitArray::FIterator BitIt(ActiveLights); BitIt; ++BitIt)
	{
		SceneData::FLightId SceneLightId = BitIt.GetIndex();
		// No need to process if we already decided it is active (i.e., it was moved again this frame)
		FLightCommonData& Light = LightsCommonData[SceneLightId];
		
		// If it was not rendered before, we record the current scene frame number
		if (Light.FirstActiveFrameNumber == INDEX_NONE)
		{
			Light.FirstActiveFrameNumber = SceneFrameNumber;
			Light.MobilityFactor = 1.0f;
		}
		else if(SceneFrameNumber - Light.FirstActiveFrameNumber  < ActiveFrameCount)
		{
			// If it was updated before, but not this frame, check how many rendered frames have elapsed and transition to the inactive state
			Light.MobilityFactor = 1.0f - FMath::Clamp(float(SceneFrameNumber - Light.FirstActiveFrameNumber) / float(ActiveFrameCount), 0.0f, 1.0f);
		}
		else
		{
			// It's not been updated for more than K frames transition to non-active state
			ActiveLights[SceneLightId] = false;
			Light.MobilityFactor = 0.0f;
		}
	}

	SET_DWORD_STAT(STAT_ActiveLightCount, ActiveLights.CountSetBits());
}



float FVirtualShadowScene::GetLightMobilityFactor(SceneData::FLightId SceneLightId) const 
{ 
	SceneChangeUpdateTask.Wait();

	if (IsActive(SceneLightId))
	{
		return LightsCommonData[SceneLightId].MobilityFactor;
	}
	return 0.0f;
}


void FVirtualShadowScene::DebugRender(TArrayView<FViewInfo> Views)
{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

	if (CVarDebugDrawLightActiveStateTracking.GetValueOnRenderThread() != 0)
	{
		SceneChangeUpdateTask.Wait();

		auto LightSceneInfosCompact = Scene.LightSceneData.LightSceneInfoCompact.GetReadView();
		for (FViewInfo& View : Views)
		{
			FViewElementPDI DebugPDI(&View, nullptr, &View.DynamicPrimitiveCollector);

			for (FSceneLightBitArray::FIterator BitIt(ActiveLights); BitIt; ++BitIt)
			{
				SceneData::FLightId SceneLightId = BitIt.GetIndex();
				const FLightSceneInfoCompact& LightSceneInfoCompact = LightSceneInfosCompact[SceneLightId];
				FLightSceneProxy* Proxy = LightSceneInfoCompact.LightSceneInfo->Proxy;
				FLinearColor Color = FMath::Lerp(FLinearColor(FColor::Yellow), FLinearColor(FColor::Blue), GetLightMobilityFactor(SceneLightId));
				switch (LightSceneInfoCompact.LightType)
				{
				case LightType_Directional:
					DrawWireSphereAutoSides(&DebugPDI, Proxy->GetLightToWorld().GetOrigin(), Color, FMath::Min(100.0f, Proxy->GetRadius()), SDPG_World);
					DrawWireSphereAutoSides(&DebugPDI, Proxy->GetLightToWorld().GetOrigin(), Color, FMath::Min(200.0f, Proxy->GetRadius()), SDPG_World);
					break;
				case LightType_Spot:
				{
					FTransform TransformNoScale = FTransform(Proxy->GetLightToWorld());
					TransformNoScale.RemoveScaling();

					DrawWireSphereCappedCone(&DebugPDI, TransformNoScale, Proxy->GetRadius(), FMath::RadiansToDegrees(Proxy->GetOuterConeAngle()), 16, 4, 8, Color, SDPG_World);
				}
				break;
				default:
				{
					DrawWireSphereAutoSides(&DebugPDI, Proxy->GetPosition(), Color, Proxy->GetRadius(), SDPG_World);
				}
				break;
				};
			}
		}
	}

#endif
}

void FVirtualShadowScene::WaitForSceneLightsUpdateTask()
{
	SceneChangeUpdateTask.Wait();
}

bool FVirtualShadowScene::ShouldCreateExtension(FScene& InScene)
{
	return true;
}

void FVirtualShadowScene::InitExtension(FScene& InScene)
{
}

ISceneExtensionUpdater* FVirtualShadowScene::CreateUpdater()
{
	return new FUpdater(*this);
}

ISceneExtensionRenderer* FVirtualShadowScene::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	if (FDeferredShadingSceneRenderer* DeferredShadingSceneRenderer = InSceneRenderer.GetDeferredShadingSceneRenderer())
	{
		return new FShadowSceneRenderer(*DeferredShadingSceneRenderer, *this);
	}

	return nullptr;
}
