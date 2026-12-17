// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderGraphFwd.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "DynamicData/WaterRenderTargetInputDispatch.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"

enum class EWaterProfilingCategory : uint8;
class FWaterInputProxy;
class FWaterProfilingCollector;
struct FWaterRenderTargetPlacement;

namespace WaterRenderTarget
{
	inline constexpr uint32 TileSize = 8;
	uint32 AlignResolution(uint32 Resolution);
}

/** One input's clipped coverage. The list can be reused across updates of the same placement in one graph. */
struct FWaterRenderTargetVisibleInput
{
	const FWaterInputProxy* Proxy = nullptr;
	FWaterRenderTargetInputDispatchData RenderTarget;
};

/** Builds tile lists for inputs visible in the target view and zone, preserving compositing order. */
TArray<FWaterRenderTargetVisibleInput> BuildWaterRenderTargetInputs(
	FRDGBuilder& GraphBuilder,
	const FWaterRenderTargetPlacement& Placement,
	uint32 Resolution,
	uint32 ViewKey,
	TConstArrayView<const FWaterInputProxy*> Inputs,
	TConstArrayView<FVector> ObserverPositions,
	EWaterProfilingCategory InputCategory = {},
	TSharedPtr<FWaterProfilingCollector> TimingCollector = nullptr);
