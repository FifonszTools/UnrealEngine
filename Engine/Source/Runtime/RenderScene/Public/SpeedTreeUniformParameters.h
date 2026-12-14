// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Vector4.h"
#include "ShaderParameterMacros.h"

#define UE_API RENDERSCENE_API

/** The SpeedTree wind uniform buffer that vertex factories bind: this frame's wind values, then last frame's. */
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FSpeedTreeUniformParameters, UE_API)
	SHADER_PARAMETER(FVector4f, WindVector)
	SHADER_PARAMETER(FVector4f, WindGlobal)
	SHADER_PARAMETER(FVector4f, WindBranch)
	SHADER_PARAMETER(FVector4f, WindBranchTwitch)
	SHADER_PARAMETER(FVector4f, WindBranchWhip)
	SHADER_PARAMETER(FVector4f, WindBranchAnchor)
	SHADER_PARAMETER(FVector4f, WindBranchAdherences)
	SHADER_PARAMETER(FVector4f, WindTurbulences)
	SHADER_PARAMETER(FVector4f, WindLeaf1Ripple)
	SHADER_PARAMETER(FVector4f, WindLeaf1Tumble)
	SHADER_PARAMETER(FVector4f, WindLeaf1Twitch)
	SHADER_PARAMETER(FVector4f, WindLeaf2Ripple)
	SHADER_PARAMETER(FVector4f, WindLeaf2Tumble)
	SHADER_PARAMETER(FVector4f, WindLeaf2Twitch)
	SHADER_PARAMETER(FVector4f, WindFrondRipple)
	SHADER_PARAMETER(FVector4f, WindRollingBranch)
	SHADER_PARAMETER(FVector4f, WindRollingLeafAndDirection)
	SHADER_PARAMETER(FVector4f, WindRollingNoise)
	SHADER_PARAMETER(FVector4f, WindAnimation)
	// Straight copy of the previous members for last frame's values
	SHADER_PARAMETER(FVector4f, PrevWindVector)
	SHADER_PARAMETER(FVector4f, PrevWindGlobal)
	SHADER_PARAMETER(FVector4f, PrevWindBranch)
	SHADER_PARAMETER(FVector4f, PrevWindBranchTwitch)
	SHADER_PARAMETER(FVector4f, PrevWindBranchWhip)
	SHADER_PARAMETER(FVector4f, PrevWindBranchAnchor)
	SHADER_PARAMETER(FVector4f, PrevWindBranchAdherences)
	SHADER_PARAMETER(FVector4f, PrevWindTurbulences)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf1Ripple)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf1Tumble)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf1Twitch)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf2Ripple)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf2Tumble)
	SHADER_PARAMETER(FVector4f, PrevWindLeaf2Twitch)
	SHADER_PARAMETER(FVector4f, PrevWindFrondRipple)
	SHADER_PARAMETER(FVector4f, PrevWindRollingBranch)
	SHADER_PARAMETER(FVector4f, PrevWindRollingLeafAndDirection)
	SHADER_PARAMETER(FVector4f, PrevWindRollingNoise)
	SHADER_PARAMETER(FVector4f, PrevWindAnimation)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

#undef UE_API
