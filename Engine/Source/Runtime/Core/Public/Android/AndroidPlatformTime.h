// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


/*=============================================================================================
	AndroidTime.h: Android platform Time functions
==============================================================================================*/

#pragma once
#include "GenericPlatform/GenericPlatformTime.h"
#include <sys/time.h>

//@todo android: this entire file

/**
 * Android implementation of the Time OS functions
 */
struct FAndroidTime : public FGenericPlatformTime
{
	// android uses BSD time code from GenericPlatformTime
	static inline double Seconds()
	{
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return ((double) ts.tv_sec) + (((double) ts.tv_nsec) / 1000000000.0);
	}

	static inline uint32 Cycles()
	{
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return (uint32) ((((uint64)ts.tv_sec) * 1000000ULL) + (((uint64)ts.tv_nsec) / 1000ULL));
	}

	static inline uint64 Cycles64()
	{
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return ((((uint64)ts.tv_sec) * 1000000ULL) + (((uint64)ts.tv_nsec) / 1000ULL));
	}

	/** Converts a CLOCK_MONOTONIC time in nanoseconds, such as AInputEvent and MotionEvent times, to the Cycles64() clock. */
	static inline uint64 MonotonicNanosToCycles64(int64 MonotonicNanos)
	{
		return MonotonicNanos > 0 ? ((uint64)MonotonicNanos) / 1000ULL : 0;
	}
};

typedef FAndroidTime FPlatformTime;
