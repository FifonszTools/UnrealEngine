// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/ContainersFwd.h"
#include "RHIDefinitions.h"

enum EPixelFormat : uint8;
enum EShaderPlatform : uint16;
class FRHIRayTracingShader;
class FViewInfo;

namespace LumenShortRangeAO
{
	bool ShouldCompileShaders(EShaderPlatform Platform);
	bool ShouldApplyDuringIntegration();
	bool UseBentNormal();
	EPixelFormat GetTextureFormat();
	uint32 GetDownsampleFactor();
	uint32 GetRequestedDownsampleFactor();
	bool UseTemporal();
	float GetTemporalNeighborhoodClampScale();
	float GetFoliageOcclusionStrength();

#if RHI_RAYTRACING
	void PrepareHardwareRayTracing(const FViewInfo& View, TArray<FRHIRayTracingShader*>& OutRayGenShaders);
#endif
};