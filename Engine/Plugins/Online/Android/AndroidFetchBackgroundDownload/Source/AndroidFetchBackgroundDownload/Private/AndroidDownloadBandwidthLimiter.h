// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace UE::Online::Download::Android::BandwidthLimiter
{
	/** Initializes the JNI bridge and applies startup config. Call from module startup. */
	void Initialize();

	/** Clears live bandwidth limits on module shutdown. */
	void Shutdown();

	/** True when HTTP/1.1 background download bandwidth limiting is enabled for this run. */
	bool IsEnabled();

	/** Sets the aggregate download limit in bytes/second (-1 unlimited, 0 suspended). */
	bool SetLimitBytesPerSecond(int64 BytesPerSecond);

	/** Gets the currently requested aggregate download limit in bytes/second (-1 unlimited or disabled). */
	int64 GetLimitBytesPerSecond();

	/** Monotonic network bytes received across all background downloads in this process. */
	uint64 GetTotalReceivedBytes();
}
