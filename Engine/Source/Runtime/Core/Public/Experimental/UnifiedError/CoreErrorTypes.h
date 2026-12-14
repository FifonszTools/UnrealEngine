// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UnifiedError.h"

UE_DECLARE_ERROR_MODULE(CORE_API, UE::Core);

UE_DECLARE_ERROR(CORE_API, UE::Core, 1, ArgumentError,	   "Invalid argument '{ArgumentName}', reason '{ArgumentError}'", (FString, ArgumentName, TEXT("")), (FString, ArgumentError, TEXT("")));
UE_DECLARE_ERROR(CORE_API, UE::Core, 2, CancellationError, "The operation was cancelled");
UE_DECLARE_ERROR(CORE_API, UE::Core, 3, UnsupportedError,  "The operation is not supported");
UE_DECLARE_ERROR(CORE_API, UE::Core, 4, SystemError,	   "The system call failed with error {SystemErrorCode}", (uint32, SystemErrorCode, 0));

namespace UE::Core
{

CORE_API bool IsCancellationError(const UE::UnifiedError::FError& Error);

} // namespace UE::Core

