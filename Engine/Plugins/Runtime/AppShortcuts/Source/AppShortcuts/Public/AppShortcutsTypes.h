// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "AppShortcutsTypes.generated.h"

APPSHORTCUTS_API DECLARE_LOG_CATEGORY_EXTERN(LogAppShortcuts, Log, All);

USTRUCT(BlueprintType)
struct FAppShortcutIcon
{
	GENERATED_BODY()

	/** Android: drawable/mipmap name in the APK. iOS: asset-catalog template image, or "sf:<symbol>" for an SF Symbol. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FString ResourceName;

	/**
	 * PNG/JPEG/WebP of the full 108 dp adaptive canvas (432x432 recommended), key art inside the central 56 dp circle.
	 * Android only, and preferred over ResourceName there; iOS quick actions cannot show arbitrary bitmaps.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	TArray<uint8> ImageData;
};

UENUM(BlueprintType, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EAppShortcutPlacement : uint8
{
	None = 0 UMETA(Hidden),
	/** Android pinned shortcut. Not available on iOS. */
	HomeScreen = 1 << 0,
	/** Android dynamic shortcut / iOS quick action. */
	LongPress = 1 << 1,
};
ENUM_CLASS_FLAGS(EAppShortcutPlacement);

/** Low two bits mirror EAppShortcutPlacement, so presence and placement can be compared with bit math. */
UENUM(BlueprintType)
enum class EAppShortcutPresence : uint8
{
	None = 0,
	HomeScreen = 1,
	LongPress = 2,
	HomeScreenAndLongPress = 3,
	/** The platform cannot tell right now (desktop/editor; iOS before its first refresh or while a change is queued). Don't act on it. */
	Unknown = 4,
};

UENUM(BlueprintType)
enum class EAppShortcutOutcome : uint8
{
	Added,
	/** The OS already had it; the plugin refreshed it with the request's label, icon and link. */
	AlreadyPresent,
	/** Cancelled, dismissed, or declined by the launcher. The platforms cannot tell these apart. */
	NotAdded,
	/** Android: the app stayed in the background past BackgroundCapMs and the shortcut was not pinned. */
	TimedOut,
	Unsupported,
	InvalidRequest,
	LimitReached,
	NotForeground,
	/** Android: the id belongs to a shortcut that was disabled by RemoveShortcut and is still pinned. */
	Disabled,
	/**
	 * Android: the launcher refused without asking the player, usually because the phone maker's shortcut permission is
	 * off. Detail is "oem_permission_denied" when the permission was read as off, "no_dialog" when no dialog appeared.
	 */
	Blocked,
	Error,
};

/** Order matters: GetAvailability reports the highest value across the requested placements. */
UENUM(BlueprintType)
enum class EAppShortcutAvailability : uint8
{
	Available,
	/** Android: the launcher can pin, but the phone maker's shortcut permission is off for this app. Known on Xiaomi only. */
	Blocked,
	Unsupported,
};

UENUM(BlueprintType)
enum class EAppShortcutLongPressOverflow : uint8
{
	/** Adding past MaxLongPressShortcuts reports LimitReached. */
	Reject,
	/** The plugin removes its oldest long-press entry, then adds. */
	ReplaceOldest,
};

USTRUCT(BlueprintType)
struct FAppShortcutRequest
{
	GENERATED_BODY()

	/** Optional; empty -> the plugin generates a GUID. 1-64 chars of [A-Za-z0-9._-], stored lowercased. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FString Id;

	/** Android short label (10 chars or fewer recommended); iOS title. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FText Label;

	/** Optional. Android long label; iOS subtitle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FText LongLabel;

	/** Delivered through FCoreDelegates::OnActivatedByProtocol on launch. Must start with an AllowedLinkPrefixes entry. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FString Link;

	/** Caller-defined, compared by the game to decide when to call UpdateShortcut. Range 0..MAX_uint32 (int64 for Blueprint). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	int64 IconVersion = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts")
	FAppShortcutIcon Icon;

	/** int32, not uint8: Blueprint shows a byte pin with an enum as a single choice, so both placements couldn't be picked. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "App Shortcuts", meta = (Bitmask, BitmaskEnum = "/Script/AppShortcuts.EAppShortcutPlacement"))
	int32 Placement = static_cast<int32>(EAppShortcutPlacement::HomeScreen);

	/** Truncates to the enum's byte; ValidateRequest rejects any bit outside it first. */
	EAppShortcutPlacement GetPlacement() const { return static_cast<EAppShortcutPlacement>(static_cast<uint8>(Placement)); }
};

USTRUCT(BlueprintType)
struct FAppShortcutRecord
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Id;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Link;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	int64 IconVersion = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FText Label;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FText LongLabel;

	/** Only the placements that succeeded. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts", meta = (Bitmask, BitmaskEnum = "/Script/AppShortcuts.EAppShortcutPlacement"))
	uint8 Placement = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FDateTime CreatedUtc;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FDateTime UpdatedUtc;

	EAppShortcutPlacement GetPlacement() const { return static_cast<EAppShortcutPlacement>(Placement); }
};

USTRUCT(BlueprintType)
struct FAppShortcutResult
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Id;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	EAppShortcutOutcome Outcome = EAppShortcutOutcome::Error;

	/** The single placement this result is for; None only for a request that named no placement. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts", meta = (Bitmask, BitmaskEnum = "/Script/AppShortcuts.EAppShortcutPlacement"))
	uint8 Placement = 0;

	/** Request -> resolution. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	int64 LatencyMs = 0;

	/** A late Android confirmation overriding an earlier NotAdded/TimedOut for the same request. Always Added. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	bool bCorrection = false;

	/** Resolved while the process was dead and delivered on a later launch. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	bool bAfterRestart = false;

	/** Platform message for logs and analytics. Never user-facing. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Detail;

	EAppShortcutPlacement GetPlacement() const { return static_cast<EAppShortcutPlacement>(Placement); }
	bool IsSuccess() const { return Outcome == EAppShortcutOutcome::Added || Outcome == EAppShortcutOutcome::AlreadyPresent; }
};

UENUM(BlueprintType)
enum class EAppShortcutLaunchSource : uint8
{
	HomeScreen,
	LongPress,
	/** Android: a long-press entry the user dragged onto the home screen. */
	Ambiguous,
};

USTRUCT(BlueprintType)
struct FAppShortcutLaunch
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Id;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	FString Link;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	EAppShortcutLaunchSource Source = EAppShortcutLaunchSource::HomeScreen;

	/** This launch started the process, as opposed to resuming a running game. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "App Shortcuts")
	bool bColdStart = false;
};

DECLARE_MULTICAST_DELEGATE_OneParam(FOnAppShortcutResult, const FAppShortcutResult&);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnAppShortcutResultDynamic, const FAppShortcutResult&, Result);
DECLARE_MULTICAST_DELEGATE_OneParam(FOnAppShortcutLaunch, const FAppShortcutLaunch&);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnAppShortcutLaunchDynamic, const FAppShortcutLaunch&, Launch);
