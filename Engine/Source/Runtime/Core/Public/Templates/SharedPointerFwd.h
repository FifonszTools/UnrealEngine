// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h" // For "uint8"

/**
 * ESPMode selects the reference counting mode of shared pointer types.
 *
 * Thread-safe (atomic) reference counting is the only intended mode. ESPMode::NotThreadSafe is deprecated
 * and ESPMode itself is planned for removal, so do not specify the Mode template argument; use the default.
 */
enum class ESPMode : uint8
{
	/** Not thread-safe. Deprecated: do not use in new code. */
	NotThreadSafe = 0,

	/** Thread-safe, never spin locks. This is the default. */
	ThreadSafe = 1
};

// IWYU pragma: begin_exports

// Forward declarations. See ESPMode for the Mode argument.
template< class ObjectType, ESPMode Mode = ESPMode::ThreadSafe > class TSharedRef;
template< class ObjectType, ESPMode Mode = ESPMode::ThreadSafe > class TSharedPtr;
template< class ObjectType, ESPMode Mode = ESPMode::ThreadSafe > class TWeakPtr;
template< class ObjectType, ESPMode Mode = ESPMode::ThreadSafe > class TSharedFromThis;

// IWYU pragma: end_exports
