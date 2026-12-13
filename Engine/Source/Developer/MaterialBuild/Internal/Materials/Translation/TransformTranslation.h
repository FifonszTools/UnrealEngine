// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Translation of the transforms between the spaces of a material: tangent, local, world, view, camera, instance,
// particle, periodic world and first person.

#pragma once

#if WITH_EDITOR

#include "MaterialShared.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRValues.h"

#define UE_API MATERIALBUILD_API

class FMaterialEmitter;

namespace MaterialTranslation
{

// Transforms InputValue, a vector or a position (bIsPositionTransform), from TransformSourceBasis to TransformDestBasis.
// A scalar in tangent space is a height along the normal. Returns a float3, or a double3 for a position in world space.
// The periodic world and first person bases need PeriodicWorldTileSizeValue and FirstPersonInterpolationAlphaValue.
// Positions have no tangent basis, and the first person basis is only a destination.
UE_API MIR::FValueRef EmitTransformVector(FMaterialEmitter& Em, MIR::FValueRef InputValue, EMaterialCommonBasis TransformSourceBasis, EMaterialCommonBasis TransformDestBasis,
	bool bIsPositionTransform, MIR::FValueRef PeriodicWorldTileSizeValue = {}, MIR::FValueRef FirstPersonInterpolationAlphaValue = {});

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
