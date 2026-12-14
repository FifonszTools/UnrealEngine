// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if PLATFORM_IOS && !PLATFORM_TVOS

#import <UIKit/UIKit.h>

/**
 * How this process was launched, captured once on the main thread before the game thread starts, so pre-engine code
 * (analytics during PlatformPreInit, which runs on the game thread) can read it without touching UIKit.
 * Only immutable Foundation copies are kept, so every getter is safe from any thread after capture.
 * Classification against project link prefixes is left to the caller; this only records what UIKit delivered.
 */
struct FIOSLaunchEntry
{
	enum class EType : uint8
	{
		Normal,
		/** A home-screen quick action. */
		ShortcutItem,
		/** The user tapped a notification. */
		Notification,
		/** A URL (custom scheme) or universal link. */
		Link,
	};

	/**
	 * Main thread, from scene:willConnectToSession:options:. Only the first capture (either overload) counts; returns
	 * false for later ones, whose quick action the caller should pass to RouteShortcutItem as a warm tap.
	 */
	static APPLICATIONCORE_API bool Capture(UISceneConnectionOptions* Options);

	/**
	 * Main thread, once, from application:didFinishLaunchingWithOptions: when the app doesn't use scenes.
	 * Local notification taps don't arrive in launchOptions on that path, so they report Normal.
	 */
	static APPLICATIONCORE_API void CaptureLaunchOptions(NSDictionary* LaunchOptions);

	static APPLICATIONCORE_API EType GetType();

	/**
	 * Link: every URL UIKit delivered (one scene connection can carry several, as an unordered set).
	 * Notification: the activation link under ios.notification.activationProtocolKey, if present. The key is read at
	 * call time, so a value set from ini is only honoured once ini has been applied.
	 */
	static APPLICATIONCORE_API NSArray<NSString*>* GetLinks();

	/** The cold-start quick action's type and userInfo, or nil. */
	static APPLICATIONCORE_API NSString* GetShortcutItemType();
	static APPLICATIONCORE_API NSDictionary* GetShortcutItemUserInfo();

	/**
	 * Main thread. A quick action chosen after launch: broadcasts FIOSCoreDelegates::OnPerformShortcutItem, or, while
	 * nothing listens yet (the engine is still starting), keeps it for TakeUnhandledShortcutItem. Only the latest is
	 * kept: the user's last tap is the one they expect to act on.
	 */
	static APPLICATIONCORE_API void RouteShortcutItem(UIApplicationShortcutItem* Item);

	/** Main thread. Returns the unhandled item once (autoreleased) and clears it; nil if there is none. */
	static APPLICATIONCORE_API UIApplicationShortcutItem* TakeUnhandledShortcutItem();
};

#endif
