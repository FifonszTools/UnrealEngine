// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AppShortcutsTypes.h"
#include "Containers/Ticker.h"
#include "Subsystems/EngineSubsystem.h"

#include "AppShortcutsSubsystem.generated.h"

class FAppShortcutStore;
class IAppShortcutsPlatform;

/**
 * Shortcuts that put players one tap from a destination:
 *   Android - pinned (HomeScreen) and dynamic (LongPress) shortcuts via ShortcutManager.
 *   iOS     - quick actions (LongPress only; there is no home-screen API).
 *   Other   - adds resolve Unsupported, presence is Unknown; the list still works.
 *
 * Shortcut taps deliver their link through FCoreDelegates::OnActivatedByProtocol like any deep link; OnLaunch adds attribution.
 * On Android that needs android.BroadcastIntentData=1 in [ConsoleVariables] (off by default; the plugin warns at startup).
 * OnResult/OnLaunch always fire on the game thread. Anything that arrives before the first binder is held for it.
 *
 * Typical upkeep: GetShortcuts() -> per record GetPresence(Id): None -> RemoveShortcut(Id); newer icon -> UpdateShortcut(...).
 */
UCLASS()
class APPSHORTCUTS_API UAppShortcutsSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	UAppShortcutsSubsystem();
	virtual ~UAppShortcutsSubsystem();

	/** Null before the engine is initialized or on dedicated servers. */
	static UAppShortcutsSubsystem* Get();

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/**
	 * @return the id (generated if Request.Id is empty). One OnResult per requested placement follows, at the earliest on the
	 *         next tick; validation failures arrive the same way as InvalidRequest, so callers have a single code path.
	 *         Ids are lowercased (the returned id is the canonical one); every function taking an id accepts any casing.
	 *         An id whose previous request is still awaiting its result is rejected as InvalidRequest "request_pending".
	 *         A request that gets no result within an hour plus BackgroundCapMs resolves from what the OS shows: Added
	 *         "no_result_present" if the shortcut is there, else TimedOut "no_result".
	 */
	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	FString RequestAdd(const FAppShortcutRequest& Request);

	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	TArray<FAppShortcutRecord> GetShortcuts() const;

	/** Synchronous OS query. Ids not in GetShortcuts() report None. */
	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	EAppShortcutPresence GetPresence(const FString& Id) const;

	/**
	 * Synchronous OS query, for deciding whether to offer an add button. With several placements, the least available wins.
	 * Available is not a guarantee: phone makers other than Xiaomi can only be caught afterwards, as a Blocked outcome.
	 */
	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	EAppShortcutAvailability GetAvailability(UPARAM(meta = (Bitmask, BitmaskEnum = "/Script/AppShortcuts.EAppShortcutPlacement")) int32 Placement) const;

	/**
	 * Pushes a new icon (and label, unless NewLabel is empty) to the OS wherever the shortcut still exists, then updates the record.
	 * False, with the record untouched, if the id is unknown, the input is invalid, a request for it is still awaiting its
	 * result, or the OS update fails.
	 */
	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	bool UpdateShortcut(const FString& Id, int64 NewIconVersion, const FAppShortcutIcon& Icon, const FText& NewLabel);

	/**
	 * Drops the record and removes the long-press entry. A still-pinned Android shortcut is disabled, because apps cannot unpin.
	 * False, with the record kept, if the id is unknown, a request for it is still awaiting its result, or the OS removal fails.
	 */
	UFUNCTION(BlueprintCallable, Category = "App Shortcuts")
	bool RemoveShortcut(const FString& Id);

	/** Did a shortcut start this session? */
	TOptional<FAppShortcutLaunch> GetColdStartLaunch() const;

	UFUNCTION(BlueprintCallable, Category = "App Shortcuts", meta = (DisplayName = "Get Cold Start Launch"))
	bool TryGetColdStartLaunch(FAppShortcutLaunch& OutLaunch) const;

	FOnAppShortcutResult OnResult;
	FOnAppShortcutLaunch OnLaunch;

	UPROPERTY(BlueprintAssignable, Category = "App Shortcuts", meta = (DisplayName = "On Result"))
	FOnAppShortcutResultDynamic OnResultBP;

	UPROPERTY(BlueprintAssignable, Category = "App Shortcuts", meta = (DisplayName = "On Launch"))
	FOnAppShortcutLaunchDynamic OnLaunchBP;

	/** Polls the platform and flushes held events now. Normally driven by a ticker. */
	void Pump();

	/** Replaces the backend and list file. For automation tests; call right after Initialize. */
	void SetPlatformForTesting(TSharedPtr<IAppShortcutsPlatform> InPlatform, const FString& StorePath);

#if !UE_BUILD_SHIPPING
	/** Injects a result as if the platform had produced it (AppShortcuts.Simulate). */
	void SimulateResult(const FAppShortcutResult& Result);
#endif

private:
	void QueueResult(FAppShortcutResult&& Result);
	void QueueFailure(const FString& Id, EAppShortcutPlacement Placement, EAppShortcutOutcome Outcome, const FString& Detail);
	/** @return the placements still to request after applying MaxLongPressShortcuts / LongPressOverflow. */
	EAppShortcutPlacement ApplyLongPressCap(const FString& Id, EAppShortcutPlacement Placement);
	/** Logs and returns true when the id has a request awaiting its result, after resolving stale ones. */
	bool IsRequestPending(const FString& Id, const TCHAR* Operation);
	void ExpireStalePending();
	/** Applies the platform's results to the store and holds them, with any launches, for Flush. */
	void PollPlatform();
	/** ThroughSeq: the platform's highest queued result number, acknowledged only once the store holding it is saved. */
	void ApplyResults(TArray<FAppShortcutResult>&& Results, int64 ThroughSeq = 0);
	void AcknowledgeSavedResults(int64 ThroughSeq);
	void Flush();
	bool OnTick(float DeltaTime);
	bool SaveStore();

	TSharedPtr<IAppShortcutsPlatform> Platform;
	TSharedPtr<FAppShortcutStore> Store;
	TArray<FAppShortcutResult> HeldResults;
	bool bFlushingResults = false;
	TArray<FAppShortcutLaunch> HeldLaunches;
	TOptional<FAppShortcutLaunch> ColdStartLaunch;
	/** Infrequent: on Android each pump is two JNI calls, and nothing it catches is urgent. */
	static constexpr double PeriodicPumpSeconds = 60.0;
	double LastPumpSeconds = 0.0;
	FTSTicker::FDelegateHandle TickHandle;
	FDelegateHandle ForegroundHandle;
};
