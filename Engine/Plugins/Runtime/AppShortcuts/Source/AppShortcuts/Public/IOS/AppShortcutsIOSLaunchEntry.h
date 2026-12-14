// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if PLATFORM_IOS && !PLATFORM_TVOS

#import <Foundation/Foundation.h>

namespace UE::AppShortcuts
{
	/**
	 * entry_type / entry_data for launch analytics (IOSInit): "normal", "longpress", "notification" or "deeplink".
	 * Safe before the engine starts: reads FIOSLaunchEntry and the prefix lists AppShortcuts_IOS_UPL.xml baked into
	 * Info.plist, never GConfig. A link matching no prefix yields "normal" with empty data.
	 */
	APPSHORTCUTS_API void ClassifyIOSLaunchEntry(NSString** OutType, NSString** OutData);
}

#endif
