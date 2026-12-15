// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

#define UE_API RENDERASSETS_API

/** r.Streaming.UseNewMetrics: whether texture streaming uses the improved set of metrics and heuristics. */
extern UE_API TAutoConsoleVariable<int32> CVarStreamingUseNewMetrics;

/** r.Streaming.UseMaterialData: whether texture streaming uses the material texture scales and coordinates. */
extern UE_API TAutoConsoleVariable<int32> CVarStreamingUseMaterialData;

#undef UE_API
