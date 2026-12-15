// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================================
	ApplePlatformTime.h: Apple platform Time functions
==============================================================================================*/

#pragma once
#include "GenericPlatform/GenericPlatformTime.h"

#if UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_5_8
#include "CoreTypes.h"
#if PLATFORM_MAC
#include "Mac/MacSystemIncludes.h"
#elif PLATFORM_IOS
#include "IOS/IOSSystemIncludes.h"
#endif
#endif // UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_5_8

/**
 * Please see following UDN post about using rdtsc on processors that support
 * result being invariant across cores.
 *
 * https://udn.epicgames.com/lists/showpost.php?id=46794&list=unprog3
 */



/**
* Apple platform implementation of the Time OS functions
**/
struct FApplePlatformTime : public FGenericPlatformTime
{
	static CORE_API double InitTiming();

	static CORE_API double Seconds();

	static CORE_API uint32 Cycles();

	static CORE_API uint64 Cycles64();

	/**
	 * Converts seconds since boot on the mach_absolute_time clock, such as UITouch.timestamp, UIPress.timestamp and
	 * NSEvent.timestamp, to the Cycles64() clock.
	 */
	static inline uint64 SystemUptimeToCycles64(double UptimeSeconds)
	{
		return UptimeSeconds > 0.0 ? (uint64)(UptimeSeconds / GetSecondsPerCycle64()) : 0;
	}

	static CORE_API FCPUTime GetCPUTime();

	static inline double GetSecondsTimeOffset()
	{
		return 16777216.0;
	}
};

typedef FApplePlatformTime FPlatformTime;
