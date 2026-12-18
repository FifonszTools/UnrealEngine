// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Inputs/WaterWaveInputContext.h"

#include "DynamicData/WaterRenderData.h"

FWaterWaveInputContext::FWaterWaveInputContext(const FWaterInputDispatchData& Dispatch)
{
	if (Dispatch.GetStageType() == GetWaterStageTypeId<FWaterStageFoam>())
	{
		Foam = &Dispatch.Get<FWaterFoamInputDispatchData>();
		Atlas = ShapeAtlas = Foam->ShapeAtlas;
		NormalsAtlas = Foam->NormalsAtlas;
		Global = &Foam->Context.GetStaticInfo().Global;
		Zone = &Foam->Context.GetStaticInfo().GetZone(Foam->ZoneIndex);
		FFTCache = &Foam->Context.GetFFTCache();
	}
	else
	{
		const FWaterDisplacementInputDispatchData& Data = Dispatch.Get<FWaterDisplacementInputDispatchData>();
		Displacement = &Data.GenerateData;
		Atlas = &Displacement->GetAtlasData();
		ShapeAtlas = &Displacement->ShapeAtlasData;
		NormalsAtlas = Displacement->NormalsAtlasData.IsSet() ? &Displacement->NormalsAtlasData.GetValue() : nullptr;
		Global = &Data.GlobalInfo;
		Zone = &Data.ZoneInfo;
		FFTCache = &Data.FFTCache;
	}
}

FWaterWaveFoamParameters FWaterWaveInputContext::MakeFoamParameters(FRDGBuilder& GraphBuilder, float Strength) const
{
	const FWaterRenderTargetInputDispatchData& Target = Foam->RenderTarget;
	FWaterWaveFoamParameters Parameters;
	Parameters.Tiles = MakeWaterRenderTargetTileParameters(GraphBuilder, Target);
	Parameters.FoamSourceTiles = AddWaterRenderTargetCopyToScratchPass(GraphBuilder, Target);
	Parameters.OutputFoam = Target.OutputUAV;
	Parameters.FoamCenterTranslated = Target.CenterTranslated;
	Parameters.FoamGridCenterTranslated = FVector2f(Atlas->LadderGridAnchors.PerLOD[0].X, Atlas->LadderGridAnchors.PerLOD[0].Y);
	Parameters.FoamWorldExtent = Target.WorldExtent;
	Parameters.FoamTexelSize = Target.WorldExtent / Target.Resolution;
	Parameters.FoamGenerationAmount = Strength * Foam->GenerationStrength * Foam->DeltaTime;
	Parameters.FoamPinchThreshold = Foam->PinchThreshold;
	Parameters.FoamVarianceScale = Foam->UnresolvedVarianceScale;
	return Parameters;
}
