// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IOS/IOSLaunchEntry.h"

#if PLATFORM_IOS && !PLATFORM_TVOS

#include "IOS/IOSAppDelegate.h"

#import <UserNotifications/UserNotifications.h>

// IOSAppDelegate.cpp; backs ios.notification.activationProtocolKey.
extern FString GNotificationActivationProtocolKey;

namespace UE::IOSLaunchEntry::Private
{
	// Written once on the main thread before the game thread exists, then only read. All immutable copies.
	bool bCaptured = false;
	FIOSLaunchEntry::EType Type = FIOSLaunchEntry::EType::Normal;
	NSArray<NSString*>* Links = nil;
	NSDictionary* NotificationUserInfo = nil;
	NSString* ShortcutType = nil;
	NSDictionary* ShortcutUserInfo = nil;
	// Main thread only.
	UIApplicationShortcutItem* UnhandledShortcutItem = nil;
	// Without scenes UIKit also passes the cold-start item to performActionForShortcutItem:; that first repeat is dropped.
	UIApplicationShortcutItem* ColdLaunchShortcutItem = nil;

	static bool BeginCapture()
	{
		check([NSThread isMainThread]);
		if (bCaptured)
		{
			return false;
		}
		bCaptured = true;
		return true;
	}

	static void CaptureShortcut(UIApplicationShortcutItem* Item)
	{
		Type = FIOSLaunchEntry::EType::ShortcutItem;
		ShortcutType = [Item.type copy];
		ShortcutUserInfo = [Item.userInfo copy];
	}

	static void CaptureNotification(NSDictionary* UserInfo)
	{
		Type = FIOSLaunchEntry::EType::Notification;
		// Copied whole: the payload key is resolved when read, after this runs.
		NotificationUserInfo = [UserInfo copy];
	}

	static bool CaptureLinks(NSMutableArray<NSString*>* Found)
	{
		if (Found.count == 0)
		{
			return false;
		}
		Type = FIOSLaunchEntry::EType::Link;
		Links = [Found copy];
		return true;
	}

	static void AddWebpageURL(NSUserActivity* Activity, NSMutableArray<NSString*>* Out)
	{
		if ([Activity.activityType isEqualToString:NSUserActivityTypeBrowsingWeb] && Activity.webpageURL != nil)
		{
			[Out addObject:Activity.webpageURL.absoluteString];
		}
	}
}

bool FIOSLaunchEntry::Capture(UISceneConnectionOptions* Options)
{
	using namespace UE::IOSLaunchEntry::Private;
	if (!BeginCapture())
	{
		return false;
	}
	if (Options == nil)
	{
		return true;
	}

	if (Options.shortcutItem != nil)
	{
		CaptureShortcut(Options.shortcutItem);
		return true;
	}

	// Under scene lifecycle UIKit delivers the cold-start notification here, before didReceiveNotificationResponse:.
	if (Options.notificationResponse != nil)
	{
		CaptureNotification(Options.notificationResponse.notification.request.content.userInfo);
		return true;
	}

	NSMutableArray<NSString*>* Found = [NSMutableArray array];
	for (UIOpenURLContext* Context in Options.URLContexts)
	{
		if (Context.URL != nil)
		{
			[Found addObject:Context.URL.absoluteString];
		}
	}
	for (NSUserActivity* Activity in Options.userActivities)
	{
		AddWebpageURL(Activity, Found);
	}
	CaptureLinks(Found);
	return true;
}

void FIOSLaunchEntry::CaptureLaunchOptions(NSDictionary* LaunchOptions)
{
	using namespace UE::IOSLaunchEntry::Private;
	if (!BeginCapture() || LaunchOptions == nil)
	{
		return;
	}

	id Shortcut = LaunchOptions[UIApplicationLaunchOptionsShortcutItemKey];
	if ([Shortcut isKindOfClass:[UIApplicationShortcutItem class]])
	{
		CaptureShortcut((UIApplicationShortcutItem*)Shortcut);
		ColdLaunchShortcutItem = [(UIApplicationShortcutItem*)Shortcut retain];
		return;
	}

	id Remote = LaunchOptions[UIApplicationLaunchOptionsRemoteNotificationKey];
	if ([Remote isKindOfClass:[NSDictionary class]])
	{
		CaptureNotification((NSDictionary*)Remote);
		return;
	}

	NSMutableArray<NSString*>* Found = [NSMutableArray array];
	id URL = LaunchOptions[UIApplicationLaunchOptionsURLKey];
	if ([URL isKindOfClass:[NSURL class]])
	{
		[Found addObject:((NSURL*)URL).absoluteString];
	}
	// The activity sits in a nested dictionary under an undocumented key, so take any NSUserActivity in it.
	id Activities = LaunchOptions[UIApplicationLaunchOptionsUserActivityDictionaryKey];
	if ([Activities isKindOfClass:[NSDictionary class]])
	{
		for (id Value in [(NSDictionary*)Activities allValues])
		{
			if ([Value isKindOfClass:[NSUserActivity class]])
			{
				AddWebpageURL((NSUserActivity*)Value, Found);
			}
		}
	}
	CaptureLinks(Found);
}

FIOSLaunchEntry::EType FIOSLaunchEntry::GetType()
{
	return UE::IOSLaunchEntry::Private::Type;
}

NSArray<NSString*>* FIOSLaunchEntry::GetLinks()
{
	using namespace UE::IOSLaunchEntry::Private;
	if (Type == EType::Notification)
	{
		// Can run before ini loads (from a config-rules provider), when the key is still its default; a project overriding it in ini then loses
		// only that event's entry_data. Link delivery reads the key later, through the engine's existing path.
		id Link = NotificationUserInfo[GNotificationActivationProtocolKey.GetNSString()];
		return [Link isKindOfClass:[NSString class]] ? @[ (NSString*)Link ] : @[];
	}
	return Links ?: @[];
}

NSString* FIOSLaunchEntry::GetShortcutItemType()
{
	return UE::IOSLaunchEntry::Private::ShortcutType;
}

NSDictionary* FIOSLaunchEntry::GetShortcutItemUserInfo()
{
	return UE::IOSLaunchEntry::Private::ShortcutUserInfo;
}

void FIOSLaunchEntry::RouteShortcutItem(UIApplicationShortcutItem* Item)
{
	using namespace UE::IOSLaunchEntry::Private;
	check([NSThread isMainThread]);
	if (ColdLaunchShortcutItem != nil)
	{
		// The repeat comes before any real tap, so only the first routed item is checked. By value: UIKit may hand over a
		// different object, and doesn't document isEqual: for shortcut items.
		NSDictionary* UserInfo = Item.userInfo;
		NSDictionary* ColdUserInfo = ColdLaunchShortcutItem.userInfo;
		const bool bRepeat = [Item.type isEqualToString:ColdLaunchShortcutItem.type]
			&& (UserInfo == ColdUserInfo || [UserInfo isEqualToDictionary:ColdUserInfo]);
		[ColdLaunchShortcutItem release];
		ColdLaunchShortcutItem = nil;
		if (bRepeat)
		{
			return;
		}
	}
	// Listeners bind on the main thread, so IsBound can't change before the broadcast.
	if (FIOSCoreDelegates::OnPerformShortcutItem.IsBound())
	{
		FIOSCoreDelegates::OnPerformShortcutItem.Broadcast(Item);
		return;
	}
	[Item retain];
	[UnhandledShortcutItem release];
	UnhandledShortcutItem = Item;
}

UIApplicationShortcutItem* FIOSLaunchEntry::TakeUnhandledShortcutItem()
{
	using namespace UE::IOSLaunchEntry::Private;
	check([NSThread isMainThread]);
	UIApplicationShortcutItem* Item = [UnhandledShortcutItem autorelease];
	UnhandledShortcutItem = nil;
	return Item;
}

#endif
