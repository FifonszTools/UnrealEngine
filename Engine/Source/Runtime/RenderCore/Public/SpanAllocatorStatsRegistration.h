// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SpanAllocator.h"	// FSpanAllocatorStats + SPAN_ALLOCATOR_STATS

#if SPAN_ALLOCATOR_STATS

#include "Templates/Function.h"

namespace UE::SpanAllocatorStats
{
	// Registration for the on-screen overlay (SpanAllocator.Stats.*). Any allocator that can produce an
	// FSpanAllocatorStats snapshot can register, not just FSpanAllocator. StatsGetter is invoked on the
	// render-thread capture, so it must be safe to call there. Owner is an opaque identity key (typically `this`).
	RENDERCORE_API void Register(const void* Owner, TFunction<FSpanAllocatorStats()> StatsGetter, FName DebugName, uint32 BytesPerElement, FName Context, bool bIsPrimary);
	RENDERCORE_API void Unregister(const void* Owner);
}

#endif // SPAN_ALLOCATOR_STATS
