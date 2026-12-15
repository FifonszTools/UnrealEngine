// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/InputEventTimestamp.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"

namespace UE::InputEventTimestamp::Private
{
	// 0 when no scope (or a scope without an OS time) is open on this thread.
	static thread_local uint64 ScopedEventCycles = 0;

	static TAutoConsoleVariable<bool> CVarUseOSEventTimestamps(
		TEXT("Input.UseOSEventTimestamps"),
		false,
		TEXT("Stamp input events with the time the OS recorded them instead of the time they are dispatched.\n")
		TEXT("Enable on a platform only once all of its input sources provide OS times: with the input thread running, ")
		TEXT("events dispatch in timestamp order, so mixing OS-stamped and dispatch-stamped sources can reorder input."),
		ECVF_Default);
}

FInputEventTimestampScope::FInputEventTimestampScope(uint64 InEventCycles)
	: PreviousEventCycles(UE::InputEventTimestamp::Private::ScopedEventCycles)
{
	using namespace UE::InputEventTimestamp::Private;

	// Checked here rather than at each platform: disabled, every scope (including the input thread's replay on the
	// game thread) records no time, so events are stamped exactly as they were before OS timestamps existed.
	// An event can't happen after it is dispatched. A future time means a bad clock conversion, and keeping it would
	// produce negative latencies and sort the event after input that really came later.
	const bool bUseEventCycles = IsEnabled() && InEventCycles <= FPlatformTime::Cycles64();
	ScopedEventCycles = bUseEventCycles ? InEventCycles : 0;
}

FInputEventTimestampScope::~FInputEventTimestampScope()
{
	UE::InputEventTimestamp::Private::ScopedEventCycles = PreviousEventCycles;
}

bool FInputEventTimestampScope::IsEnabled()
{
	return UE::InputEventTimestamp::Private::CVarUseOSEventTimestamps.GetValueOnAnyThread();
}

uint64 FInputEventTimestampScope::GetTimestampForNewEvent()
{
	const uint64 ScopedEventCycles = UE::InputEventTimestamp::Private::ScopedEventCycles;
	return ScopedEventCycles != 0 ? ScopedEventCycles : FPlatformTime::Cycles64();
}
