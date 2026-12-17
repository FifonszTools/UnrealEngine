// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DynamicData/WaterRenderTargetInputs.h"

#include "PixelFormat.h"
#include "RenderGraphBuilder.h"
#include "WaterProfiling.h"
#include "DynamicData/WaterRenderTargetPlacement.h"
#include "Inputs/WaterInputProxy.h"
#include "Inputs/WaterInputTileCull.h"
#include "Math/Box.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/AlignmentTemplates.h"

uint32 WaterRenderTarget::AlignResolution(uint32 Resolution)
{
	return Align(FMath::Max(Resolution, TileSize), TileSize);
}

static void AddWaterRenderTargetTileCullPass(FRDGBuilder& GraphBuilder, const FWaterInputProxy& Proxy, FWaterRenderTargetInputDispatchData& Input, const FVector2D& WorldOrigin, double TexelSize)
{
	const FIntPoint TileMin = Input.TexelRect.Min / WaterRenderTarget::TileSize;
	const FIntPoint TileMax = FIntPoint::DivideAndRoundUp(Input.TexelRect.Max, WaterRenderTarget::TileSize);
	const FIntPoint TileCount = TileMax - TileMin;
	Input.TileCapacity = FMath::Max(1, TileCount.X * TileCount.Y);
	Input.TileIndices = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Input.TileCapacity), TEXT("WaterRenderTarget.TileIndices"));
	Input.GenerateArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc(sizeof(uint32), 4), TEXT("WaterRenderTarget.GenerateArgs"));
	// The fourth word holds the exact count, excluding padding introduced by wrapped dispatch dimensions.
	const uint32 InitialArgs[] = {0, 1, 1, 0};
	GraphBuilder.QueueBufferUpload(Input.GenerateArgs, InitialArgs, sizeof(InitialArgs));

	FWaterInputTileCullData CullData;
	CullData.WorldOrigin = WorldOrigin;
	CullData.WorldUnitsPerCullUnit = TexelSize;

	FWaterInputRenderTargetTileCullParameters& Parameters = CullData.Parameters.Get<FWaterInputRenderTargetTileCullParameters>();
	Parameters.CandidateTileMin = TileMin;
	Parameters.CandidateTileCount = TileCount;
	Parameters.TilesPerSide = Input.Resolution / WaterRenderTarget::TileSize;
	// Outward-rounded bounds retain boundary texels and match the injection shaders' clipped rectangle.
	Parameters.InputBounds = FVector4f(Input.TexelRect.Min.X, Input.TexelRect.Min.Y, Input.TexelRect.Max.X, Input.TexelRect.Max.Y);
	Parameters.OutTileIndices = GraphBuilder.CreateUAV(Input.TileIndices, PF_R32_UINT);
	Parameters.OutGenerateArgs = GraphBuilder.CreateUAV(Input.GenerateArgs, PF_R32_UINT);

	Proxy.CullTiles_RenderThread(GraphBuilder, CullData);
}

TArray<FWaterRenderTargetVisibleInput> BuildWaterRenderTargetInputs(
	FRDGBuilder& GraphBuilder,
	const FWaterRenderTargetPlacement& Placement,
	uint32 Resolution,
	uint32 ViewKey,
	TConstArrayView<const FWaterInputProxy*> Inputs,
	TConstArrayView<FVector> ObserverPositions,
	EWaterProfilingCategory InputCategory,
	TSharedPtr<FWaterProfilingCollector> TimingCollector)
{
	check(Resolution > 0 && Resolution % WaterRenderTarget::TileSize == 0 && Placement.WorldExtent > 0.0f);

	const double TexelSize = Placement.WorldExtent / static_cast<double>(Resolution);
	TArray<FWaterRenderTargetVisibleInput> VisibleInputs;
	const FVector2D WorldMin = Placement.WorldPosition - FVector2D(Placement.WorldExtent * 0.5);
	const FVector2D WorldMax = Placement.WorldPosition + FVector2D(Placement.WorldExtent * 0.5);

	for (const FWaterInputProxy* Input : Inputs)
	{
		if (!Input->AppliesToView(ViewKey) || Input->GetZoneIndex() != Placement.ZoneIndex)
		{
			continue;
		}

		const float InputWeight = Input->ComputeWeight(ObserverPositions);
		const FBox& Bounds = Input->GetBoundsAABB();

		const FVector2D ClippedMin(FMath::Max(Bounds.Min.X, WorldMin.X), FMath::Max(Bounds.Min.Y, WorldMin.Y));
		const FVector2D ClippedMax(FMath::Min(Bounds.Max.X, WorldMax.X), FMath::Min(Bounds.Max.Y, WorldMax.Y));

		if (InputWeight <= 0.0f || !Bounds.IsValid || ClippedMin.X >= ClippedMax.X || ClippedMin.Y >= ClippedMax.Y)
		{
			continue;
		}

		const FVector2D TexelMin = (ClippedMin - WorldMin) / TexelSize;
		const FVector2D TexelMax = (ClippedMax - WorldMin) / TexelSize;

		// Round outwards so boundary texels reach the shader, which evaluates the actual input footprint.
		const FIntRect TexelRect(
			FMath::Clamp(FMath::FloorToInt(TexelMin.X), 0, int32(Resolution)),
			FMath::Clamp(FMath::FloorToInt(TexelMin.Y), 0, int32(Resolution)),
			FMath::Clamp(FMath::CeilToInt(TexelMax.X), 0, int32(Resolution)),
			FMath::Clamp(FMath::CeilToInt(TexelMax.Y), 0, int32(Resolution)));

		if (!TexelRect.IsEmpty())
		{
			FWaterRenderTargetVisibleInput& VisibleInput = VisibleInputs.AddDefaulted_GetRef();
			VisibleInput.Proxy = Input;
			VisibleInput.RenderTarget.TexelRect = TexelRect;
			VisibleInput.RenderTarget.Resolution = Resolution;
			VisibleInput.RenderTarget.InputWeight = InputWeight;
		}
	}

	for (FWaterRenderTargetVisibleInput& Input : VisibleInputs)
	{
		WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, InputCategory, WaterProfiling::InputLabel(*Input.Proxy));
		AddWaterRenderTargetTileCullPass(GraphBuilder, *Input.Proxy, Input.RenderTarget, WorldMin, TexelSize);
	}

	return VisibleInputs;
}
