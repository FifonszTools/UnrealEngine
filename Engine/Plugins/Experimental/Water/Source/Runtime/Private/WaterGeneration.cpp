// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterGeneration.h"

#include "RenderingThread.h"
#include "WaterRenderStageRegistry.h"
#include "WaterSceneExtension.h"
#include "DynamicData/WaterDataAtlasTypes.h"
#include "DynamicData/WaterInputsProxy.h"

FWaterGenerationContext::FWaterGenerationContext(TConstArrayView<const FSceneView*> InWriterViews, const FWaterStaticInfoData& InStaticInfo, TConstArrayView<FWaterAtlasViewParams> InViewParams,
	TSharedPtr<FWaterInputsProxy> InInputs, FWaterFFTCache& InFFTCache, FWaterSceneExtension& InScene, EPhase InPhase)
	: WriterViews(InWriterViews)
	, ViewParams(InViewParams)
	, StaticInfo(InStaticInfo)
	, Inputs(MoveTemp(InInputs))
	, FFTCache(InFFTCache)
	, Scene(InScene)
	, Phase(InPhase)
{
	check(IsInRenderingThread());
	check(ViewParams.Num() == WriterViews.Num());
	if (Phase == EPhase::Generate && Inputs)
	{
		Inputs->BeginInputConsumption();
	}
}

FWaterGenerationContext::~FWaterGenerationContext()
{
	if (Phase == EPhase::Generate && Inputs)
	{
		Inputs->EndInputConsumption();
	}
}

FWaterInputHandle FWaterGenerationContext::RegisterInput(TSharedRef<FWaterInputProxy> Input) const
{
	check(IsInRenderingThread());
	if (!ensureMsgf(Phase == EPhase::Prepare, TEXT("Water inputs can only be registered during preparation.")))
	{
		return nullptr;
	}

	return Inputs->RegisterInput(MoveTemp(Input));
}

TConstArrayView<const FWaterInputProxy*> FWaterGenerationContext::GetInputsByType(FWaterStageTypeId StageType) const
{
	return Inputs ? Inputs->GetInputs(StageType) : TConstArrayView<const FWaterInputProxy*>();
}

void WaterGeneration::UnregisterStage(FSceneInterface& Scene, FWaterStageRegistrationHandle Handle)
{
	check(IsInGameThread());
	if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(&Scene))
	{
		Extension->UnregisterStage_GameThread(Handle);
	}
}

IWaterRenderStage* FWaterGenerationContext::FindStageByType(FWaterStageTypeId StageType) const
{
	return Scene.FindStageByType_RT(StageType);
}

FWaterStageRegistrationHandle WaterGeneration::Private::RegisterStageInstance(FSceneInterface& Scene, TUniquePtr<IWaterRenderStage> Stage)
{
	check(IsInGameThread());
	check(Stage);
	const FWaterStageRegistrationHandle Handle = FWaterRenderStageRegistry::GenerateHandle();
	if (FWaterSceneExtension* Extension = FWaterSceneExtension::Get(&Scene))
	{
		Extension->RegisterStage_GameThread(Handle, MoveTemp(Stage));
	}
	else
	{
		ENQUEUE_RENDER_COMMAND(DeleteUnregisteredWaterStage)([Stage = MoveTemp(Stage)](FRHICommandListImmediate&) {});
	}

	return Handle;
}

float FWaterGenerationContext::GetTime() const
{
	return StaticInfo.Global.Time;
}

void FWaterGenerationContext::RefreshInputBounds() const
{
	check(IsInRenderingThread());
	if (ensureMsgf(Phase == EPhase::Prepare, TEXT("Water input bounds can only be refreshed during preparation.")))
	{
		Inputs->RefreshInputBounds();
	}
}

const TSharedPtr<FWaterProfilingCollector>& FWaterGenerationContext::GetTimingCollector() const
{
	return Scene.GetTimingCollector();
}
