// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

/**
 * Stamps input events created on this thread, inside the scope, with the time the OS recorded the input instead of
 * the time it was dispatched, so events from different sources order by when they happened. Platform layers open one
 * around each message handler call.
 *
 * A scope rather than a message handler parameter: every handler wrapper (proxies, recorders, screen reader) forwards
 * the timestamp without being changed. Unlike FInputDeviceScope this is per event, not per device, so
 * FInputDeviceRegistry cannot replace it; and it is thread-local, so it is valid on any thread.
 */
class FInputEventTimestampScope
{
public:
	/**
	 * @param InEventCycles When the OS recorded the input, on the FPlatformTime::Cycles64() clock. 0 means unknown.
	 * Ignored unless Input.UseOSEventTimestamps is set.
	 */
	APPLICATIONCORE_API explicit FInputEventTimestampScope(uint64 InEventCycles);
	APPLICATIONCORE_API ~FInputEventTimestampScope();

	FInputEventTimestampScope(const FInputEventTimestampScope&) = delete;
	FInputEventTimestampScope& operator=(const FInputEventTimestampScope&) = delete;

	/** Whether Input.UseOSEventTimestamps is set. Safe on any thread. */
	static APPLICATIONCORE_API bool IsEnabled();

	/** The innermost scope's OS time on this thread, or FPlatformTime::Cycles64() when there is none. */
	static APPLICATIONCORE_API uint64 GetTimestampForNewEvent();

private:
	uint64 PreviousEventCycles;
};
