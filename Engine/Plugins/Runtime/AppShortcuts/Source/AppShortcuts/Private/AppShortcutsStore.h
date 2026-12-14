// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AppShortcutsTypes.h"

/**
 * The plugin's own list of shortcuts, persisted as JSON. Game thread only.
 *
 * Each entry holds the confirmed record (Placement = placements that succeeded) and a copy of the latest request.
 * Only entries with a confirmed placement are visible. A request whose every placement failed is kept hidden as a
 * tombstone (bounded count and age) so a late Android confirmation (bCorrection) can still re-create the record.
 */
class FAppShortcutStore
{
public:
	static constexpr int32 SchemaVersion = 1;
	static constexpr int32 MaxTombstones = 16;
	static constexpr int32 TombstoneMaxAgeDays = 7;
	static constexpr int32 MaxUndelivered = 64;

	explicit FAppShortcutStore(FString InFilePath);

	/** Corrupt or unknown-schema files load as empty and log an error; never fails hard. */
	void Load();
	bool Save() const;

	/** Records the request as pending for its placements. The request must already be validated. */
	void BeginRequest(const FAppShortcutRequest& Request, const FDateTime& Now);

	/**
	 * @return false when nothing awaits the result: no entry (the game removed it meanwhile), or the placement isn't
	 *         pending and the result is not a correction (removed or expired meanwhile), so it can't restore the placement.
	 */
	bool ApplyResult(const FAppShortcutResult& Result, const FDateTime& Now);

	bool HasPending(FStringView Id) const;

	/**
	 * Requests pending since before Cutoff, whose result may never arrive (lost if the process died at the wrong moment).
	 * One already pending when the list was loaded also waits until the load is older than LoadCutoff.
	 */
	TArray<TPair<FString, EAppShortcutPlacement>> FindStalePending(const FDateTime& Cutoff, const FDateTime& LoadCutoff) const;

	/** Visible records only. */
	const FAppShortcutRecord* Find(FStringView Id) const;
	TArray<FAppShortcutRecord> GetActive() const;

	/** Applies a successful OS update to the record. Empty Label keeps the current one. Callers don't update while a request is pending. */
	bool Update(FStringView Id, int64 IconVersion, const FText& Label, const FDateTime& Now);

	/** Drops the given placements; the entry goes when nothing confirmed or pending is left. */
	bool RemovePlacements(FStringView Id, EAppShortcutPlacement Placements);
	bool Remove(FStringView Id);

	/** Counts confirmed or pending entries holding the placement. */
	int32 CountWithPlacement(EAppShortcutPlacement Placement, FStringView ExcludeId) const;
	/** Placement is a single flag. Ranked by when that placement was confirmed, not when the record was created. */
	const FAppShortcutRecord* FindOldestWithPlacement(EAppShortcutPlacement Placement, FStringView ExcludeId) const;

	/** The last durable platform result applied. Saved with the records it changed, so a repeat delivery after a crash is skipped. */
	int64 GetResultSeq() const { return ResultSeq; }
	void SetResultSeq(int64 Seq) { ResultSeq = Seq; }
	/** ResultSeq as of the last successful Load or Save: only results up to here may be dropped by the platform. */
	int64 GetSavedResultSeq() const { return SavedResultSeq; }

	/**
	 * Results no listener has received yet, saved with the records they changed: the platform drops a result once it is
	 * saved, so this copy is what survives a restart before the game binds OnResult. Keeps the newest MaxUndelivered.
	 */
	const TArray<FAppShortcutResult>& GetUndelivered() const { return Undelivered; }
	void SetUndelivered(TConstArrayView<FAppShortcutResult> Results);

	const FString& GetFilePath() const { return FilePath; }

private:
	/**
	 * One record per id, not per placement, by design: an id is one shortcut. UpdateShortcut refreshes every placement
	 * at once. A successful add also refreshes the id's other placement, best effort: if that is missed (refresh failed,
	 * process died during a pin dialog), the other copy keeps its old values until the next UpdateShortcut.
	 */
	struct FEntry
	{
		FAppShortcutRecord Record;
		FAppShortcutRecord Request;
		/** Placements, not attempts: only one request per id is in flight (request_pending), and a late confirmation reports what the OS has pinned. */
		EAppShortcutPlacement Pending = EAppShortcutPlacement::None;
		/** When the latest request began. Persisted, so short sessions can't keep a lost request from ever expiring. */
		FDateTime PendingSince;
		/** Loads this entry has been carried through since its request began (persisted). Cleared by a new request. */
		int32 CarriedLoads = 0;
		/** When each confirmed placement was first confirmed (persisted). A record can gain LongPress long after it was created. */
		TMap<EAppShortcutPlacement, FDateTime> ConfirmedUtc;

		bool IsVisible() const { return Record.GetPlacement() != EAppShortcutPlacement::None; }
		bool IsTombstone() const { return !IsVisible() && Pending == EAppShortcutPlacement::None; }
		EAppShortcutPlacement Held() const { return Record.GetPlacement() | Pending; }
		FDateTime ConfirmedSince(EAppShortcutPlacement Single) const
		{
			// Entries saved before per-placement times existed fall back to the record's creation.
			const FDateTime* Time = ConfirmedUtc.Find(Single);
			return Time ? *Time : Record.CreatedUtc;
		}
	};

	FEntry* FindEntry(FStringView Id);
	const FEntry* FindEntry(FStringView Id) const;
	void PruneTombstones(const FDateTime& Now);

	FString FilePath;
	FDateTime LoadedUtc;
	int64 ResultSeq = 0;
	/** Tracks the file, not the logical state, so a const Save may update it. */
	mutable int64 SavedResultSeq = 0;
	TArray<FEntry> Entries;
	TArray<FAppShortcutResult> Undelivered;
};
