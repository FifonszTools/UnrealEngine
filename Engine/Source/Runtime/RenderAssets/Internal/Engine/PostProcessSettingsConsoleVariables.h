// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

// The project defaults that FPostProcessSettings and FCameraExposureSettings start from. The settings' constructors read
// them, so they are registered here with the settings rather than with the views that also read them.

/** r.DefaultFeature.AutoExposure.Bias: the default auto exposure bias. */
extern RENDERASSETS_API TAutoConsoleVariable<float> CVarDefaultAutoExposureBias;

/** r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange: whether the default auto exposure values are in EV100. */
extern RENDERASSETS_API TAutoConsoleVariable<int32> CVarDefaultAutoExposureExtendDefaultLuminanceRange;
