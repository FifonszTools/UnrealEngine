// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterSceneExtension.h"

#include "RenderGraphBuilder.h"
#include "RenderGraphEvent.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIResources.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "SceneView.h"
#include "WaterBodyManager.h"
#include "WaterCommon.h"
#include "WaterGeneration.h"
#include "WaterSubsystem.h"
#include "WaterViewDataDefinitions.h"
#include "DynamicData/WaterDataAtlas.h"
#include "DynamicData/WaterInputsProxy.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Inputs/WaterInputProxy.h"
#include "Math/Box.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Sim/WaterFoamSimulation.h"
#include "Sim/WaterHeightfieldSimulation.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectKey.h"
#include "Inputs/FFT/WaterFFT.h"

IMPLEMENT_SCENE_EXTENSION(FWaterSceneExtension);

void FWaterViewSnapshot::Merge(FWaterViewSnapshot&& InSnapshot)
{
	check(InSnapshot.ViewKeys.Num() == InSnapshot.ViewParams.Num());
	if (FrameCounter != InSnapshot.FrameCounter || InSnapshot.ViewKeys.IsEmpty())
	{
		FrameCounter = InSnapshot.FrameCounter;
		ViewKeys.Reset();
		ViewParams.Reset();
	}

	for (int32 ViewIndex = 0; ViewIndex < InSnapshot.ViewKeys.Num(); ++ViewIndex)
	{
		const uint32 ViewKey = InSnapshot.ViewKeys[ViewIndex];
		const int32 ExistingIndex = ViewKeys.Find(ViewKey);
		if (ExistingIndex == INDEX_NONE)
		{
			ViewKeys.Add(ViewKey);
			ViewParams.Add(InSnapshot.ViewParams[ViewIndex]);
		}
		else
		{
			ViewParams[ExistingIndex] = InSnapshot.ViewParams[ViewIndex];
		}
	}
}

FWaterSceneExtension::FWaterSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
{
	WaterInputsProxy = MakeShared<FWaterInputsProxy>();
	FFTSlopeVarianceCache = MakeUnique<FWaterFFTSlopeVarianceCache>();
	RegisterStages();
}

FWaterSceneExtension::~FWaterSceneExtension()
{
	AuthoredInputHandles.Reset();
}

void FWaterSceneExtension::RegisterStages()
{
	RenderStages.Register(MakeUnique<FWaterStageHeightfield>());
	RenderStages.Register(MakeUnique<FWaterStageDisplacement>());
	RenderStages.Register(MakeUnique<FWaterStageFoam>());

	for (const FWaterRenderStageRegistry::FStage& Stage : RenderStages.GetAllRegisteredStages())
	{
		GameThreadStages.Add({ Stage.Handle, Stage.TypeId, Stage.Order, Stage.Implementation.Get() });
	}
}

void FWaterSceneExtension::RegisterStage_GameThread(FWaterStageRegistrationHandle Handle, TUniquePtr<IWaterRenderStage> Stage)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	check(Handle.IsValid() && Stage);
	const FWaterStageTypeId TypeId = Stage->GetTypeId();
	const int32 Order = Stage->GetOrder();
	const bool bTypeInUse = GameThreadStages.ContainsByPredicate([TypeId](const FGameThreadStage& Entry)
	{
		return Entry.TypeId == TypeId;
	});
	const bool bAccepted = ensureMsgf(!bTypeInUse, TEXT("Water stage registration failed: stage type %s is already registered in this scene."), TypeId.GetName());
	if (bAccepted)
	{
		GameThreadStages.Add({ Handle, TypeId, Order, Stage.Get() });
		GameThreadStages.StableSort([](const FGameThreadStage& A, const FGameThreadStage& B)
		{
			return A.Order < B.Order;
		});
	}

	// Even a rejected stage is destroyed on the render thread, matching accepted stages' lifetime contract.
	ENQUEUE_RENDER_COMMAND(RegisterWaterStage)([ScenePointer = &Scene, Handle, bAccepted, Stage = MoveTemp(Stage)](FRHICommandListImmediate&) mutable
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer); Extension && bAccepted)
		{
			Extension->RenderStages.RegisterWithHandle(Handle, MoveTemp(Stage));
		}
	});
}

void FWaterSceneExtension::UnregisterStage_GameThread(FWaterStageRegistrationHandle Handle)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	GameThreadStages.RemoveAll([Handle](const FGameThreadStage& Stage)
	{
		return Stage.Handle == Handle;
	});

	ENQUEUE_RENDER_COMMAND(UnregisterWaterStage)([ScenePointer = &Scene, Handle](FRHICommandListImmediate&)
	{
		if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer))
		{
			Extension->RenderStages.Unregister(Handle);
		}
	});
}

void FWaterSceneExtension::UpdateStages_GameThread(const FWaterStageUpdateContext& Context)
{
	check(IsInGameThread() && !bUpdatingStages_GT);
	TRACE_CPUPROFILER_EVENT_SCOPE(WaterStageUpdate);
	TGuardValue<bool> UpdatingStages(bUpdatingStages_GT, true);

	const FWaterBodyManager* Manager = UWaterSubsystem::GetWaterBodyManager(Context.World);
	const float MaxWaveHeight = Manager ? Manager->GetGlobalMaxWaveHeight() : 0.0f;
	if (MaxWaveHeight != LastMaxWaveHeight_GT)
	{
		LastMaxWaveHeight_GT = MaxWaveHeight;
		ENQUEUE_RENDER_COMMAND(UpdateWaterMaxWaveHeight)([ScenePointer = &Scene, MaxWaveHeight](FRHICommandListImmediate&)
		{
			if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(ScenePointer))
			{
				Extension->StaticInfo.Global.MaxWaveHeight = MaxWaveHeight;
			}
		});
	}

	for (const FGameThreadStage& Stage : GameThreadStages)
	{
		Stage.Implementation->Update_GameThread(Context);
	}
}

IWaterRenderStage* FWaterSceneExtension::FindStageByType_RT(FWaterStageTypeId TypeId) const
{
	check(IsInRenderingThread());
	return RenderStages.Find(TypeId);
}

FWaterSceneExtension* FWaterSceneExtension::Get(FSceneInterface* SceneInterface)
{
	FScene* RenderScene = SceneInterface ? SceneInterface->GetRenderScene() : nullptr;
	return RenderScene ? RenderScene->GetExtensionPtr<FWaterSceneExtension>() : nullptr;
}

void FWaterSceneExtension::SetWaterInputProxy_RenderThread(uint64 RegistrationId, TUniquePtr<FWaterInputProxy> Proxy)
{
	check(IsInRenderingThread());
	if (!ensureMsgf(WaterInputsProxy->InputConsumptionDepth == 0, TEXT("Cannot update authored water inputs while input lists are in use.")))
	{
		return;
	}

	AuthoredInputHandles.Remove(RegistrationId);
	if (Proxy)
	{
		AuthoredInputHandles.Add(RegistrationId, WaterInputsProxy->RegisterInput(MakeShareable(Proxy.Release()), RegistrationId));
	}
}

void FWaterSceneExtension::SetZoneStaticInfos_RenderThread(const FWaterZoneStaticInfoUpdate& InUpdate)
{
	check(IsInRenderingThread());

	StaticInfo.UpdateZones(InUpdate);
}

ISceneExtensionRenderer* FWaterSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	// Water generation is disabled because the renderer lacks the water height at each view.
	return nullptr;
}

void FWaterSceneExtension::FRenderer::PreInitViews(FRDGBuilder& GraphBuilder)
{
	// No view family on the bare scene-primitive-rendering path.
	if (GetSceneRenderer().GetViewFamily() == nullptr)
	{
		return;
	}

	FSceneRenderer& SceneRenderer = static_cast<FSceneRenderer&>(GetSceneRenderer());
	if (SceneRenderer.Views.IsEmpty())
	{
		return;
	}

	// Families without water views keep the default water info index.
	bHasWaterViews = SceneRenderer.Views[0].WaterInfoTextureViewIndex != INDEX_NONE;
	if (!bHasWaterViews || Extension.ViewSnapshot.FrameCounter != SceneRenderer.ViewFamily.FrameCounter)
	{
		return;
	}

	// Only the regular perspective views selected for this family drive simulation.
	WriterViews.Reset();
	for (FViewInfo& View : SceneRenderer.Views)
	{
		if (!View.bIsSceneCapture && !View.bIsSceneCaptureCube && !View.bIsReflectionCapture && !View.bIsPlanarReflection
			&& !View.bIsVirtualTexture && View.IsPerspectiveProjection() && View.GetViewKey() != 0 && Extension.ViewSnapshot.ViewKeys.Contains(View.GetViewKey()))
		{
			WriterViews.Add(&View);
		}
	}

	if (!WriterViews.IsEmpty())
	{
		TArray<FWaterAtlasViewParams, TInlineAllocator<4>> WriterParams;
		for (const FSceneView* View : WriterViews)
		{
			WriterParams.Add(Extension.ViewSnapshot.ViewParams[Extension.ViewSnapshot.ViewKeys.Find(View->GetViewKey())]);
		}

		FFTCache = GraphBuilder.AllocObject<FWaterFFTCache>(GraphBuilder, *Extension.FFTSlopeVarianceCache);
		FWaterGenerationContext Context(WriterViews, Extension.StaticInfo, WriterParams, Extension.WaterInputsProxy, *FFTCache, Extension, FWaterGenerationContext::EPhase::Prepare);

		for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
		{
			Stage.Implementation->Prepare_RenderThread(GraphBuilder, Context);
		}
	}
}

static TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> BuildZoneViewVisibility(TConstArrayView<const FSceneView*> WriterViews, const FWaterStaticInfoData& StaticInfo, const FWaterInputsProxy* Inputs)
{
	TArray<FBox, TInlineAllocator<4>> ZoneBounds;
	for (int32 ZoneIndex = 0; ZoneIndex < StaticInfo.Zones.Num(); ++ZoneIndex)
	{
		const FWaterZoneStaticInfo& Zone = StaticInfo.Zones[ZoneIndex];
		FBox Bounds = Zone.SurfaceBounds;
		if (Inputs && Zone.ZoneObjectKey != FObjectKey())
		{
			// Explicitly assigned inputs can extend beyond the zone actor's bounds.
			for (const FWaterInputProxy* Input : Inputs->GetAllInputs())
			{
				if (Input->GetZoneIndex() == ZoneIndex)
				{
					Bounds += Input->GetBoundsAABB();
				}
			}
		}

		ZoneBounds.Add(Bounds);
	}

	const double HorizontalDisplacement = WaterDisplacementBounds::GetMaxHorizontalDisplacement();
	const FVector DisplacementMargin(HorizontalDisplacement, HorizontalDisplacement, StaticInfo.Global.MaxWaveHeight);
	TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> ViewVisibility;

	for (const FSceneView* View : WriterViews)
	{
		FWaterZoneViewVisibility& Visibility = ViewVisibility.AddDefaulted_GetRef();
		Visibility.View = View;
		GetViewFrustumBounds(Visibility.Frustum, View->ViewMatrices.GetWorldToClip(), /*bUseNearPlane=*/ true);

		for (int32 ZoneSlot = 0; ZoneSlot < ZoneBounds.Num(); ++ZoneSlot)
		{
			const FBox& Bounds = ZoneBounds[ZoneSlot];
			if (Bounds.IsValid && Visibility.Frustum.IntersectBox(Bounds.GetCenter(), Bounds.GetExtent() + DisplacementMargin))
			{
				Visibility.ZoneIndices.Add(ZoneSlot);
			}
		}
	}

	return ViewVisibility;
}

void FWaterSceneExtension::FRenderer::PreRender(FRDGBuilder& GraphBuilder)
{
	const FWaterStageDisplacement* DisplacementStage = Extension.FindStage_RT<FWaterStageDisplacement>();
	FWaterDataAtlas* DisplacementAtlas = DisplacementStage ? DisplacementStage->GetDisplacementAtlas() : nullptr;

	if (!bHasWaterViews)
	{
		return;
	}

	const bool bGenerate = DisplacementAtlas && !WriterViews.IsEmpty();
	if (bGenerate)
	{
		// Water info is shared with the legacy renderer; keep it readable outside this generation graph.
		TArray<FRHITexture*, TInlineAllocator<4>> WaterInfoTextures;
		WaterInfoTextures.Add(GBlackArrayTexture->TextureRHI.GetReference());
		for (const FWaterZoneStaticInfo& Zone : Extension.StaticInfo.Zones)
		{
			if (Zone.TextureArray)
			{
				WaterInfoTextures.AddUnique(Zone.TextureArray.GetReference());
			}
		}

		for (FRHITexture* WaterInfoTexture : WaterInfoTextures)
		{
			FRDGTextureRef Texture = RegisterExternalTexture(GraphBuilder, WaterInfoTexture, TEXT("Water.Info"));
			GraphBuilder.UseInternalAccessMode(Texture);
			GraphBuilder.UseExternalAccessMode(Texture, ERHIAccess::SRVMask);
		}

		RDG_EVENT_SCOPE(GraphBuilder, "WaterGeneration");

		TArray<FWaterAtlasViewParams, TInlineAllocator<4>> WriterParams;
		for (const FSceneView* View : WriterViews)
		{
			WriterParams.Add(Extension.ViewSnapshot.ViewParams[Extension.ViewSnapshot.ViewKeys.Find(View->GetViewKey())]);
		}

		check(FFTCache);
		FWaterGenerationContext Context(WriterViews, Extension.StaticInfo, WriterParams, Extension.WaterInputsProxy, *FFTCache, Extension, FWaterGenerationContext::EPhase::Generate);
		const TArray<FWaterZoneViewVisibility, TInlineAllocator<4>> ZoneViewVisibility = BuildZoneViewVisibility(WriterViews, Extension.StaticInfo, Extension.WaterInputsProxy.Get());

		for (const FWaterRenderStageRegistry::FStage& Stage : Extension.RenderStages.GetAllRegisteredStages())
		{
			Stage.Implementation->Render_RenderThread(GraphBuilder, Context, ZoneViewVisibility);
		}

		FFTCache = nullptr;
	}
}
