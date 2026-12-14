// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AppShortcutsTypes.h"

/**
 * Per-platform backend: performs OS actions and queues what the OS reports. Called on the game thread only.
 * Owns no list; UAppShortcutsSubsystem decides what to ask for and keeps the records.
 */
class IAppShortcutsPlatform
{
public:
	virtual ~IAppShortcutsPlatform() = default;

	/**
	 * Request is validated and has at least one placement. Produces exactly one result per placement, via Poll. A placement
	 * that succeeds should also refresh the id's copy in any placement not requested, since the record takes the request's
	 * values; best effort, as the result reports only the requested placement.
	 */
	virtual void RequestAdd(const FAppShortcutRequest& Request) = 0;

	virtual EAppShortcutPresence GetPresence(const FString& Id) const = 0;

	/** Placement is a single flag. */
	virtual EAppShortcutAvailability GetAvailability(EAppShortcutPlacement Placement) const = 0;

	/** Refreshes the OS shortcut(s) for Record.Id wherever they still exist. False if the OS rejected the update. */
	virtual bool Update(const FAppShortcutRecord& Record, const FAppShortcutIcon& Icon) = 0;

	/** Removes long-press entries; disables pinned ones (apps cannot unpin). */
	virtual bool Remove(const FString& Id, EAppShortcutPlacement Placements) = 0;

	/**
	 * Hands over everything queued, in order. Results a platform keeps across restarts are numbered and stay queued until
	 * AcknowledgeResults, so a process death before the caller has saved them can't lose them; those numbered AfterSeq
	 * or lower were already applied and are skipped. Everything else is moved out.
	 * @return the highest result number still queued, 0 if none.
	 */
	virtual int64 Poll(int64 AfterSeq, TArray<FAppShortcutResult>& OutResults, TArray<FAppShortcutLaunch>& OutLaunches) = 0;

	/** Drops queued results numbered ThroughSeq or lower, once the caller has saved what they changed. */
	virtual void AcknowledgeResults(int64 ThroughSeq) {}
};

/** Defined once per platform: IOS/, Android/, or AppShortcutsPlatformNull.cpp. */
TSharedPtr<IAppShortcutsPlatform> CreateAppShortcutsPlatform();

namespace UE::AppShortcuts
{
	/** Any thread. Asks the subsystem to Poll on its next tick. */
	void NotifyEventsAvailable();

	/** Game thread. Returns and clears the flag. */
	bool ConsumeEventsAvailable();
}
