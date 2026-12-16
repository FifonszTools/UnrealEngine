// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace UE::Online::Trace
{

class FTracingInstaller;

/** Null while the module is not loaded. */
FTracingInstaller* GetModuleTracingInstaller();

#if UE_ONLINE_TRACING_TEST_SEAMS
/** On the calling thread. Tests only. */
ONLINETRACING_API int32 GetNumModuleTracingInstallerLookupsOnThisThread();
#endif

} // UE::Online::Trace
