// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// UNVERIFIED: written on a Windows host with no iOS toolchain; needs an iOS compile and device pass.

#include "AppShortcutsPlatform.h"

#if PLATFORM_IOS

#include "AppShortcutsSettings.h"
#include "AppShortcutsValidation.h"
#include "IOS/AppShortcutsIOSLaunchEntry.h"
#include "IOS/IOSAppDelegate.h"
#include "IOS/IOSLaunchEntry.h"
#include "Misc/EnumRange.h"
#include "Misc/ScopeLock.h"

#import <UIKit/UIKit.h>

namespace UE::AppShortcuts::Private
{
	// Quick-action type prefix and userInfo keys; the marker distinguishes our items from static or third-party ones.
	static NSString* const TypePrefix = @"as.";
	static NSString* const KeyMarker = @"as.marker";
	static NSString* const KeyLink = @"as.link";
	static NSString* const KeyIconVersion = @"as.iconVersion";
	// The system shows at most 4, counting static (Info.plist) and dynamic together.
	constexpr int32 MaxQuickActions = 4;

	NSString* ToNS(const FString& Value)
	{
		return Value.GetNSString();
	}

	/** Our record id for a quick action, or empty. Takes the item's fields, not the item, so copies work off the main thread. */
	FString RecordIdOf(NSString* ItemType, NSDictionary* UserInfo)
	{
		if (ItemType == nil || ![ItemType hasPrefix:TypePrefix] || UserInfo[KeyMarker] == nil)
		{
			return FString();
		}
		FString Id(ItemType.UTF8String + TypePrefix.length);
		return IsValidId(Id) ? Id : FString();
	}

	/** Main thread. */
	FString RecordIdOf(UIApplicationShortcutItem* Item)
	{
		return RecordIdOf(Item.type, Item.userInfo);
	}

	FString LinkOf(NSDictionary* UserInfo)
	{
		id Link = UserInfo[KeyLink];
		return [Link isKindOfClass:[NSString class]] ? FString((NSString*)Link) : FString();
	}

	NSArray<NSString*>* PlistList(NSString* Key)
	{
		id Value = [[NSBundle mainBundle] objectForInfoDictionaryKey:Key];
		if (![Value isKindOfClass:[NSString class]])
		{
			return @[];
		}
		NSMutableArray<NSString*>* Out = [NSMutableArray array];
		for (NSString* Part in [(NSString*)Value componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceCharacterSet]])
		{
			if (Part.length > 0)
			{
				[Out addObject:Part];
			}
		}
		return Out;
	}

	TArray<FString> ToFStrings(NSArray<NSString*>* List)
	{
		TArray<FString> Out;
		for (NSString* Item in List)
		{
			Out.Add(FString(Item));
		}
		return Out;
	}

	UIApplicationShortcutIcon* MakeIcon(const FString& ResourceName)
	{
		if (ResourceName.StartsWith(TEXT("sf:")))
		{
			return [UIApplicationShortcutIcon iconWithSystemImageName:ToNS(ResourceName.RightChop(3))];
		}
		return ResourceName.IsEmpty() ? nil : [UIApplicationShortcutIcon iconWithTemplateImageName:ToNS(ResourceName)];
	}

	/** Takes resolved strings: FText is resolved on the game thread, since localization can rebuild it there meanwhile. */
	UIApplicationShortcutItem* MakeItem(const FString& Id, const FString& Label, const FString& LongLabel, const FString& Link, int64 IconVersion, const FString& ResourceName)
	{
		NSDictionary* UserInfo = @{ KeyMarker: @1, KeyLink: ToNS(Link), KeyIconVersion: @(IconVersion) };
		return [[[UIApplicationShortcutItem alloc] initWithType:[TypePrefix stringByAppendingString:ToNS(Id)]
			localizedTitle:ToNS(Label)
			localizedSubtitle:LongLabel.IsEmpty() ? nil : ToNS(LongLabel)
			icon:MakeIcon(ResourceName)
			userInfo:UserInfo] autorelease];
	}

	int32 StaticItemCount()
	{
		id Items = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"UIApplicationShortcutItems"];
		return [Items isKindOfClass:[NSArray class]] ? static_cast<int32>([(NSArray*)Items count]) : 0;
	}
}

/**
 * Quick actions. UIApplication.shortcutItems is main-thread only and immutable, so every change copies, mutates and
 * sets it on the main queue. The game thread never touches UIKit: it reads a cached id set kept in step under Lock.
 * Main-queue blocks hold a weak pointer, so a block still queued when the subsystem shuts down does nothing.
 */
class FIOSAppShortcuts final : public IAppShortcutsPlatform, public TSharedFromThis<FIOSAppShortcuts, ESPMode::ThreadSafe>
{
public:
	/** Game thread, right after construction (AsWeak needs the shared reference to exist). */
	void Init()
	{
		// Cold start: captured on the main thread before the game thread existed, as copies safe to read here.
		if (NSString* ItemType = FIOSLaunchEntry::GetShortcutItemType())
		{
			HandleLaunch(ItemType, FIOSLaunchEntry::GetShortcutItemUserInfo(), true);
		}

		TWeakPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> Weak = AsWeak();
		dispatch_async(dispatch_get_main_queue(), ^{
			TSharedPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> This = Weak.Pin();
			if (!This)
			{
				return;
			}
			This->RefreshCache();
			// The broadcast comes on the main thread, so binding here can't race it.
			FIOSCoreDelegates::OnPerformShortcutItem.AddSP(This.ToSharedRef(), &FIOSAppShortcuts::OnPerform);
			// A tap that arrived while the engine was still starting.
			if (UIApplicationShortcutItem* Item = FIOSLaunchEntry::TakeUnhandledShortcutItem())
			{
				This->HandleLaunch(Item.type, Item.userInfo, false);
			}
		});
	}

	virtual ~FIOSAppShortcuts()
	{
		// The weak binding already stops calls into this object; drop the dead entry on the thread that broadcasts.
		const void* Key = this;
		dispatch_async(dispatch_get_main_queue(), ^{
			FIOSCoreDelegates::OnPerformShortcutItem.RemoveAll(Key);
		});
	}

	virtual void RequestAdd(const FAppShortcutRequest& Request) override
	{
		using namespace UE::AppShortcuts::Private;
		const double StartSeconds = FPlatformTime::Seconds();
		if (EnumHasAnyFlags(Request.GetPlacement(), EAppShortcutPlacement::HomeScreen))
		{
			Queue(Request.Id, EAppShortcutOutcome::Unsupported, EAppShortcutPlacement::HomeScreen, TEXT("ios_no_home_screen_api"), StartSeconds);
		}
		if (!EnumHasAnyFlags(Request.GetPlacement(), EAppShortcutPlacement::LongPress))
		{
			return;
		}

		{
			FScopeLock ScopeLock(&Lock);
			InFlightIds.Add(Request.Id);
		}
		const FAppShortcutRequest Copy = Request;
		const FString Label = Request.Label.ToString();
		const FString LongLabel = Request.LongLabel.ToString();
		TWeakPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> Weak = AsWeak();
		dispatch_async(dispatch_get_main_queue(), ^{
			TSharedPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> This = Weak.Pin();
			if (!This)
			{
				return;
			}
			UIApplication* App = [UIApplication sharedApplication];
			NSMutableArray<UIApplicationShortcutItem*>* Items = [[App.shortcutItems mutableCopy] autorelease] ?: [NSMutableArray array];
			// Ownership, not just the type, so an item we didn't create is never replaced.
			NSUInteger Existing = [Items indexOfObjectPassingTest:^BOOL(UIApplicationShortcutItem* Item, NSUInteger, BOOL*) { return RecordIdOf(Item) == Copy.Id; }];
			UIApplicationShortcutItem* NewItem = MakeItem(Copy.Id, Label, LongLabel, Copy.Link, Copy.IconVersion, Copy.Icon.ResourceName);

			EAppShortcutOutcome Outcome;
			const TCHAR* Detail = TEXT("");
			if (Existing != NSNotFound)
			{
				// Replaced, so the OS shows the request's values, which the record is about to take.
				[Items replaceObjectAtIndex:Existing withObject:NewItem];
				Outcome = EAppShortcutOutcome::AlreadyPresent;
			}
			else if (static_cast<int32>(Items.count) + StaticItemCount() >= MaxQuickActions)
			{
				Outcome = EAppShortcutOutcome::LimitReached;
				Detail = TEXT("ios_max_4");
			}
			else
			{
				[Items addObject:NewItem];
				Outcome = EAppShortcutOutcome::Added;
			}
			if (Outcome != EAppShortcutOutcome::LimitReached)
			{
				App.shortcutItems = Items;
			}
			This->RefreshCache(&Copy.Id);
			This->Queue(Copy.Id, Outcome, EAppShortcutPlacement::LongPress, Detail, StartSeconds);
		});
	}

	/** Unknown until the first main-queue refresh, and for an id whose add or update hasn't reached UIKit yet. */
	virtual EAppShortcutPresence GetPresence(const FString& Id) const override
	{
		FScopeLock ScopeLock(&Lock);
		if (!bCacheReady || InFlightIds.Contains(Id))
		{
			return EAppShortcutPresence::Unknown;
		}
		return CachedIds.Contains(Id) ? EAppShortcutPresence::LongPress : EAppShortcutPresence::None;
	}

	/** iOS has no API for an app to place a Home Screen icon; quick actions are always available. */
	virtual EAppShortcutAvailability GetAvailability(EAppShortcutPlacement Placement) const override
	{
		return Placement == EAppShortcutPlacement::LongPress ? EAppShortcutAvailability::Available : EAppShortcutAvailability::Unsupported;
	}

	/** False only when the item is known to be gone, so the subsystem leaves the record untouched. */
	virtual bool Update(const FAppShortcutRecord& Record, const FAppShortcutIcon& Icon) override
	{
		using namespace UE::AppShortcuts::Private;
		{
			FScopeLock ScopeLock(&Lock);
			if (bCacheReady && !InFlightIds.Contains(Record.Id) && !CachedIds.Contains(Record.Id))
			{
				return false;
			}
			InFlightIds.Add(Record.Id);
		}
		const FAppShortcutRecord Copy = Record;
		const FString Label = Record.Label.ToString();
		const FString LongLabel = Record.LongLabel.ToString();
		const FString ResourceName = Icon.ResourceName;
		TWeakPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> Weak = AsWeak();
		dispatch_async(dispatch_get_main_queue(), ^{
			TSharedPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> This = Weak.Pin();
			if (!This)
			{
				return;
			}
			UIApplication* App = [UIApplication sharedApplication];
			NSMutableArray<UIApplicationShortcutItem*>* Items = [[App.shortcutItems mutableCopy] autorelease];
			for (NSUInteger Index = 0; Index < Items.count; ++Index)
			{
				if (RecordIdOf(Items[Index]) == Copy.Id)
				{
					Items[Index] = MakeItem(Copy.Id, Label, LongLabel, Copy.Link, Copy.IconVersion, ResourceName);
				}
			}
			App.shortcutItems = Items;
			This->RefreshCache(&Copy.Id);
		});
		return true;
	}

	virtual bool Remove(const FString& Id, EAppShortcutPlacement Placements) override
	{
		using namespace UE::AppShortcuts::Private;
		if (!EnumHasAnyFlags(Placements, EAppShortcutPlacement::LongPress))
		{
			return true;
		}
		{
			FScopeLock ScopeLock(&Lock);
			CachedIds.Remove(Id);
		}
		const FString Copy = Id;
		TWeakPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> Weak = AsWeak();
		dispatch_async(dispatch_get_main_queue(), ^{
			// Remove even if the subsystem is gone: the record it belonged to is already deleted.
			UIApplication* App = [UIApplication sharedApplication];
			App.shortcutItems = [App.shortcutItems filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(UIApplicationShortcutItem* Item, NSDictionary*)
			{
				return RecordIdOf(Item) != Copy;
			}]];
			if (TSharedPtr<FIOSAppShortcuts, ESPMode::ThreadSafe> This = Weak.Pin())
			{
				This->RefreshCache();
			}
		});
		return true;
	}

	virtual int64 Poll(int64 AfterSeq, TArray<FAppShortcutResult>& OutResults, TArray<FAppShortcutLaunch>& OutLaunches) override
	{
		FScopeLock ScopeLock(&Lock);
		OutResults.Append(MoveTemp(Results));
		Results.Reset();
		OutLaunches.Append(MoveTemp(Launches));
		Launches.Reset();
		// Not durable: a result lost with the process leaves its request pending, and the stale sweep settles it from the
		// quick-action list, which iOS persists.
		return 0;
	}

private:
	/** Main thread. */
	void OnPerform(UIApplicationShortcutItem* Item)
	{
		HandleLaunch(Item.type, Item.userInfo, false);
	}

	/** Main thread, or the game thread in Init. Routes the link like a universal link and records the attribution. */
	void HandleLaunch(NSString* ItemType, NSDictionary* UserInfo, bool bColdStart)
	{
		using namespace UE::AppShortcuts::Private;
		const FString Id = RecordIdOf(ItemType, UserInfo);
		const FString Link = LinkOf(UserInfo);
		if (Id.IsEmpty() || !UE::AppShortcuts::IsAllowedLink(Link, GetDefault<UAppShortcutsSettings>()->AllowedLinkPrefixes))
		{
			return;
		}

		NSString* NSLink = ToNS(Link);
		dispatch_async(dispatch_get_main_queue(), ^{
			[[IOSAppDelegate GetDelegate] SetPendingActivationProtocol:NSLink];
		});

		FAppShortcutLaunch Launch;
		Launch.Id = Id;
		Launch.Link = Link;
		Launch.Source = EAppShortcutLaunchSource::LongPress;
		Launch.bColdStart = bColdStart;
		{
			FScopeLock ScopeLock(&Lock);
			Launches.Add(MoveTemp(Launch));
		}
		UE::AppShortcuts::NotifyEventsAvailable();
	}

	/** Main thread. Settled is the id whose queued add or update has just reached UIKit. */
	void RefreshCache(const FString* Settled = nullptr)
	{
		using namespace UE::AppShortcuts::Private;
		TSet<FString> Ids;
		for (UIApplicationShortcutItem* Item in [UIApplication sharedApplication].shortcutItems)
		{
			const FString Id = RecordIdOf(Item);
			if (!Id.IsEmpty())
			{
				Ids.Add(Id);
			}
		}
		FScopeLock ScopeLock(&Lock);
		CachedIds = MoveTemp(Ids);
		bCacheReady = true;
		if (Settled)
		{
			// One entry per queued operation, so a second in-flight add or update of the same id stays Unknown.
			InFlightIds.RemoveSingle(*Settled);
		}
	}

	/** Any thread. */
	void Queue(const FString& Id, EAppShortcutOutcome Outcome, EAppShortcutPlacement Placement, const TCHAR* Detail, double StartSeconds)
	{
		FAppShortcutResult Result;
		Result.Id = Id;
		Result.Outcome = Outcome;
		Result.Placement = static_cast<uint8>(Placement);
		Result.LatencyMs = FMath::Max<int64>(0, FMath::RoundToInt64((FPlatformTime::Seconds() - StartSeconds) * 1000.0));
		Result.Detail = Detail;
		{
			FScopeLock ScopeLock(&Lock);
			Results.Add(MoveTemp(Result));
		}
		UE::AppShortcuts::NotifyEventsAvailable();
	}

	mutable FCriticalSection Lock;
	bool bCacheReady = false;
	TSet<FString> CachedIds;
	/** Ids with an add or update queued for the main thread. An array, not a set: the same id can be queued twice. */
	TArray<FString> InFlightIds;
	TArray<FAppShortcutResult> Results;
	TArray<FAppShortcutLaunch> Launches;
};

TSharedPtr<IAppShortcutsPlatform> CreateAppShortcutsPlatform()
{
	TSharedRef<FIOSAppShortcuts, ESPMode::ThreadSafe> Platform = MakeShared<FIOSAppShortcuts>();
	Platform->Init();
	return Platform;
}

namespace UE::AppShortcuts
{
	void ClassifyIOSLaunchEntry(NSString** OutType, NSString** OutData)
	{
		using namespace Private;
		NSString* Type = @"normal";
		NSString* Data = @"";
		const TArray<FString> Allowed = ToFStrings(PlistList(@"AppShortcutsAllowedLinkPrefixes"));
		TArray<FString> DeepLink = ToFStrings(PlistList(@"AppShortcutsDeepLinkPrefixes"));
		if (DeepLink.IsEmpty())
		{
			DeepLink = Allowed;
		}
		const TArray<FString> Notification = ToFStrings(PlistList(@"AppShortcutsNotificationLinkPrefixes"));

		// One connection can deliver several URLs; report the first that matches, not an arbitrary one.
		auto FirstAllowed = [](const TArray<FString>& Prefixes) -> NSString*
		{
			for (NSString* Candidate in FIOSLaunchEntry::GetLinks())
			{
				if (IsAllowedLink(FString(Candidate), Prefixes))
				{
					return Candidate;
				}
			}
			return nil;
		};

		switch (FIOSLaunchEntry::GetType())
		{
		case FIOSLaunchEntry::EType::ShortcutItem:
		{
			NSDictionary* UserInfo = FIOSLaunchEntry::GetShortcutItemUserInfo();
			const FString ItemLink = LinkOf(UserInfo);
			// Static or third-party quick actions are not ours to report.
			if (!RecordIdOf(FIOSLaunchEntry::GetShortcutItemType(), UserInfo).IsEmpty())
			{
				Type = @"longpress";
				Data = IsAllowedLink(ItemLink, Allowed) ? ToNS(ItemLink) : @"";
			}
			break;
		}
		case FIOSLaunchEntry::EType::Notification:
			Type = @"notification";
			if (NSString* Link = FirstAllowed(Notification) ?: FirstAllowed(DeepLink))
			{
				Data = Link;
			}
			break;
		case FIOSLaunchEntry::EType::Link:
			if (NSString* Link = FirstAllowed(Notification))
			{
				Type = @"notification";
				Data = Link;
			}
			else if (NSString* DeepLinkMatch = FirstAllowed(DeepLink))
			{
				Type = @"deeplink";
				Data = DeepLinkMatch;
			}
			break;
		default:
			break;
		}
		if (OutType)
		{
			*OutType = Type;
		}
		if (OutData)
		{
			*OutData = Data;
		}
	}
}

#endif
