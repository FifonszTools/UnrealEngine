// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Misc/Optional.h"
#include "Misc/ScopeRWLock.h"
#include "Templates/SharedPointer.h"
#include "Trace/MassTraceTypes.h"

namespace TraceServices
{
class IAnalysisSession;
}

namespace UE::Mass::Trace
{
class IMassTraceProvider;
/**
 * Caches entity events indexed by entity and archetype for efficient sub-track querying.
 * The IMassTraceProvider only offers sequential enumeration, so this cache builds
 * per-entity and per-archetype indices to avoid O(N) scans in every sub-track update.
 * Updates are incremental: only events appended since the previous update are indexed.
 */
class FEntityEventCache
{
public:
	/** Extended event record with frame index resolved at cache build time. */
	struct FCachedEntityEventRecord : FEntityEventRecord
	{
		/** Game frame index this event belongs to. Events in the same frame share the same index. */
		uint32 FrameIndex = 0;
	};

	/**
	 * Indexes the events the provider appended since the previous call.
	 * Falls back to a full rebuild for a new analysis session, or when the provider holds fewer events than last seen.
	 * Indexes nothing before the first game frame is analyzed.
	 * Afterwards it indexes the leading run of new events that precede the newest analyzed game frame start,
	 * or all of them once analysis is complete.
	 */
	void Update(const IMassTraceProvider& Provider,
		const TSharedRef<const TraceServices::IAnalysisSession>& Session);

	/**
	 * Returns cached events for EntityId.
	 * When OwnerId is non-zero, returns that owner's events, falling back to legacy key 0 only if the cache contains untagged key-0 events exclusively.
	 * When OwnerId is 0 (used by standalone FEntityTrack instances that lack an owner ID), checks key 0 first and then returns the first matching owner.
	 */
	TConstArrayView<FCachedEntityEventRecord> GetEntityEvents(uint64 EntityId, uint64 OwnerId = 0) const;

	/** Returns the number of distinct owner indices in the cache that have events for EntityId. */
	int32 CountOwnersForEntity(uint64 EntityId) const;

	/**
	 * Returns entity IDs referencing ArchetypeId for OwnerId.
	 * A non-zero OwnerId falls back to legacy key 0 only when the cache contains untagged key-0 events exclusively.
	 * OwnerId 0 queries only the key-0 index.
	 */
	const TSet<uint64>* GetEntitiesForArchetype(uint64 ArchetypeId, uint64 OwnerId) const;

	/**
	 * Returns all archetype IDs that appear in the event data for OwnerId.
	 * A non-zero OwnerId falls back to legacy key 0 only when the cache contains untagged key-0 events exclusively.
	 * OwnerId 0 queries only the key-0 index.
	 */
	const TSet<uint64>& GetActiveArchetypeIds(uint64 OwnerId) const;

	/** @return a value that changes whenever Update indexes new events or drops the indices. */
	uint64 GetVersion() const
	{
		FReadScopeLock ReadLock(CacheLock);
		return Version;
	}

	/** Whether any data has been cached across all owners. */
	bool HasData() const;

private:
	/**
	 * Per-owner event indices keyed by the owning Mass subsystem ObjectTrace ID or override.
	 * Key 0 holds legacy or ownerless events.
	 */
	struct FOwnerEventIndex
	{
		/** Entity ID -> array of events, sorted by ascending ProfileTime after Update(). */
		TMap<uint64, TArray<FCachedEntityEventRecord>> EntityEvents;

		/** Archetype ID -> set of entity IDs that reference it. */
		TMap<uint64, TSet<uint64>> ArchetypeEntities;

		/** All archetype IDs that appear in this owner's event data. */
		TSet<uint64> ActiveArchetypeIds;
	};

	/**
	 * Resolves the index for OwnerId (caller must hold CacheLock).
	 * For non-zero OwnerId, returns the exact match when present.
	 * Falls back to key 0 only when the cache contains untagged legacy events exclusively.
	 */
	const FOwnerEventIndex* FindOwnerIndex(uint64 OwnerId) const;

	/**
	 * (OwnerId, EntityId) pair to the index of its first event appended by the current Update.
	 * Time conversion visits only that tail, and sorting visits only the entities listed here.
	 */
	using FAppendedRanges = TMap<TPair<uint64, uint64>, int32>;

	/**
	 * Resolves frame indices from ProfileTime and puts Event.Time in ElapsedTime (recording time) space,
	 * for the events appended by the current Update only.
	 * New traces already carry ElapsedTime from emission.
	 * Old traces lacking the RecordingTime field have Time == ProfileTime,
	 * and are normalized against FirstGameFrameStartTime as a backward-compatibility fallback.
	 */
	void ConvertTimesToRecordingTime(const TraceServices::IAnalysisSession& Session, const FAppendedRanges& AppendedRanges);

	/** OwnerId -> per-owner entity and archetype indices. */
	TMap<uint64, FOwnerEventIndex> OwnerIndices;

	/** Last seen update counter from the provider */
	uint64 LastUpdateCounter = 0;

	/** Number of provider events already indexed, so the next Update enumerates only the events past it. */
	uint64 IndexedEventCount = 0;

	/** Session the indices were built from, which expires with it so a later session never matches. */
	TWeakPtr<const TraceServices::IAnalysisSession> IndexedSession;

	/**
	 * Indexing bound of the previous Update, the newest frame start or the double maximum once analysis completed.
	 * A change in it makes the next Update enumerate the pending events again.
	 */
	double LastIndexBeforeTime = -1.0;

	/** Advanced whenever the indices change, see GetVersion(). */
	uint64 Version = 0;

	/**
	 * Start time of the session's first game frame, which old-trace event times are normalized against.
	 * Unset until analysis reaches it.
	 */
	TOptional<double> FirstGameFrameStartTime;

	/** Protects the indices from concurrent readers, while Update itself only runs on the game thread. */
	mutable FRWLock CacheLock;
};
} // namespace UE::Mass::Trace
