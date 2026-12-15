// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

// Split screen debug (r.SplitScreenDebug.*) replaces the main game or editor view with two views. The renderer builds them;
// the code that sets up a game view gives the pivot that yawed views orbit around.
#define UE_ALLOW_SPLITSCREEN_DEBUG (!UE_BUILD_SHIPPING && 1)

#if UE_ALLOW_SPLITSCREEN_DEBUG

/** r.SplitScreenDebug.Enable: replace the main view with a pair of split screen views. */
extern RENDERSCENE_API TAutoConsoleVariable<int32> CVarSplitScreenDebugEnable;

/** r.SplitScreenDebug.Orbit: when rotating by yaw, orbit around the view target. */
extern RENDERSCENE_API TAutoConsoleVariable<int32> CVarSplitScreenDebugOrbit;

#endif // UE_ALLOW_SPLITSCREEN_DEBUG
