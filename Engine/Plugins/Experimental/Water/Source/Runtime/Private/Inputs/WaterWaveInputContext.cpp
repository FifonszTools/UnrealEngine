// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Inputs/WaterWaveInputContext.h"

#include "GlobalRenderResources.h"
#include "RHIResources.h"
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

FWaterWaveInfoParameters FWaterWaveInputContext::MakeWaterInfoParameters() const
{
	FWaterWaveInfoParameters Parameters;
	FRHITexture* InfoTexture = Zone->TextureArray;
	Parameters.InWaterInfoTexture = InfoTexture ? InfoTexture : GBlackArrayTexture->TextureRHI.GetReference();
	Parameters.InWaterInfoTextureSize = FVector2f(InfoTexture ? InfoTexture->GetDesc().Extent : FIntPoint(1, 1));
	Parameters.InWaterInfoNumSlices = InfoTexture ? static_cast<uint32>(Zone->NumSlices) : 0u;
	Parameters.InWaterInfoHeightExtent = Zone->HeightExtents;
	Parameters.InWaterInfoGroundZMin = Zone->GroundZMin;

	// Translate in double precision to match the atlas positions used for the depth lookup.
	const FVector3d& PreViewTranslation = Atlas->PreViewTranslation;
	for (int32 SliceIndex = 0; SliceIndex < WATER_INFO_MAX_SLICES; ++SliceIndex)
	{
		const FVector4d& SliceAABB = Zone->SliceAABBs[SliceIndex];
		Parameters.InWaterInfoAABBsViewRelative[SliceIndex] = FVector4f(
			static_cast<float>(SliceAABB.X + PreViewTranslation.X),
			static_cast<float>(SliceAABB.Y + PreViewTranslation.Y),
			static_cast<float>(SliceAABB.Z + PreViewTranslation.X),
			static_cast<float>(SliceAABB.W + PreViewTranslation.Y));
	}

	return Parameters;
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
