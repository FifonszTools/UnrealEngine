// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SplitScreenDebug.h"

#if UE_ALLOW_SPLITSCREEN_DEBUG

TAutoConsoleVariable<int32> CVarSplitScreenDebugEnable(
	TEXT("r.SplitScreenDebug.Enable"),
	0,
	TEXT("Debug feature to replace the main view with a pair of split screen views for testing purposes."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarSplitScreenDebugOrbit(
	TEXT("r.SplitScreenDebug.Orbit"),
	1,
	TEXT("When rotating by yaw, orbit around camera target actor, to keep third person character visible."),
	ECVF_Default);

#endif // UE_ALLOW_SPLITSCREEN_DEBUG
