// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Templates/SharedPointer.h"

#define UE_API IOSTOREONDEMANDCORE_API

namespace UE
{

class IIoHttpLocalChunkSource;

namespace HttpIoDispatcher::Private
{

/** Whether a local chunk source is registered. One relaxed atomic load. */
UE_API bool HasLocalChunkSource();

/** The registered local chunk source, or an empty pointer. */
[[nodiscard]] UE_API TSharedPtr<IIoHttpLocalChunkSource> GetLocalChunkSource();

/** Unregisters Source if it is still the registered source and is empty. */
UE_API void UnregisterLocalChunkSourceIfEmpty(const IIoHttpLocalChunkSource& Source);

} // namespace HttpIoDispatcher::Private

} // namespace UE

#undef UE_API
