// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"

#include "WaterCommon.generated.h"

namespace UE::Water
{
	/** Wave attenuation depth in cm for new water bodies and standalone wave inputs. */
	inline constexpr float DefaultTargetWaveMaskDepth = 2048.0f;
}

UENUM()
enum class EWaterWaveDirectionMode
{
	// Values must match the input shaders.
	Directional = 0,
	Radial = 1,
	DirectionTexture = 2,
	Spline = 3,
	// Waves follow the flow velocity from the water info texture, ramping down where flow is weak.
	FlowAligned = 4,
};

UENUM()
enum class EWaterInputBoundsMode
{
	// Values must match the WATER_INPUT_BOUNDS_MODE_* defines in Inputs/WaterInputBounds.ush.
	Radius = 0,
	FromActorBounds = 1,
	// Waves fill the area enclosed by the spline.
	AreaFromSplineComponent = 2,
	// Waves form a band along the spline. Per-point Y scale = band width (cm), Z scale = wave scale.
	RibbonFromSplineComponent = 3,
};

// Conservative global bounds on wave displacement of the water surface, padding culling bounds so geometry displaced into view is not culled.
// TODO: Could be derived from inputs in the future.
namespace WaterDisplacementBounds
{
	/** Max horizontal displacement (cm) of any surface point from its undisplaced position. */
	WATER_API float GetMaxHorizontalDisplacement();
}
