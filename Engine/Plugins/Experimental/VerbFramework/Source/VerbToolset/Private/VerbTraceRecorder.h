// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/DateTime.h"
#include "StructUtils/StructView.h"
#include "UObject/GCObject.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerbBroadcastStats.h"
#include "VerbToolsetDelivery.h"
#include "VerbToolsetTypes.h"
#include "VerbTypes.h"

class UVerbSubsystem;
class UWorld;
struct FVerbMessageBase;

namespace UE::VerbToolset
{
	/** Bucket handles kept per entry; the rest are only counted. */
	inline constexpr int32 MaxBucketHandlesPerEntry = 32;

	/** One listener's delivery verdict, evaluated inside the broadcast before the real dispatch (VerbToolset.ExplainAtBroadcast 1). */
	struct FSnapshotVerdict
	{
		FVerbHandleKey HandleKey;
		FString HandleName;
		FString Kind;
		FString MessageType;
		FString FilterType;
		FDeliveryCheck Check;
	};

	/** One recorded broadcast with the data the read tools need beyond the public entry. */
	struct FRecordedBroadcast
	{
		/** What GetRecentVerbs returns. */
		FVerbTraceEntry Entry;

		/** Author after IVerbParticipant redirection, as broadcast. */
		TWeakObjectPtr<UObject> Author;
		FObjectKey AuthorObjectKey;

		/** Bucket key the dispatch looked up; still finds the bucket after the author is gone. */
		FVerbParticipantKey AuthorKey;

		/** Handles in the author's bucket at broadcast, at most MaxBucketHandlesPerEntry. */
		TArray<FVerbHandleKey> BucketHandles;

		/** The message native listeners received: Entry.Message; empty when Entry.bNativeDispatch is false (always for a message with a resolver). */
		FConstStructView GetResolvedMessage() const
		{
			return Entry.bNativeDispatch ? FConstStructView(Entry.Message) : FConstStructView();
		}

		/** Garbage collections started before capture; a later value means objects the copies point to may be gone. */
		uint64 GCEpoch = 0;

		/** True if delivery verdicts were evaluated at broadcast (VerbToolset.ExplainAtBroadcast was 1). */
		bool bHasSnapshot = false;

		/** Verdicts of the listeners in the author's bucket at broadcast, at most MaxBucketHandlesPerEntry. */
		TArray<FSnapshotVerdict> Snapshot;
	};

	/** Recorded broadcasts of one play world. */
	struct FWorldTrace
	{
		TWeakObjectPtr<UWorld> World;

		/** Circular buffer: Ring[Oldest] is the oldest entry once the buffer is full. */
		TArray<FRecordedBroadcast> Ring;
		int32 Oldest = 0;
		int32 RingCapacity = 0;

		int64 TotalRecorded = 0;

		/** Broadcast counters of this world, not bounded by the ring (VerbToolset.Stats). */
		FVerbBroadcastStats Stats;

		int32 Num() const { return Ring.Num(); }

		/** Index-th newest entry, 0 = newest. */
		const FRecordedBroadcast& GetNewest(int32 Index) const;
		FRecordedBroadcast& GetNewest(int32 Index);

		void Push(FRecordedBroadcast&& Broadcast, int32 Capacity);
		void SetCapacity(int32 Capacity);

		FRecordedBroadcast* FindBySequenceId(int64 SequenceId);
	};

	/**
	 * Subscribes to the core's editor-tooling broadcast delegates and keeps a ring buffer of recent broadcasts per PIE or
	 * Game world. Copies are reported to GC and dropped when their world is cleaned up. Never runs a message's resolver.
	 * Starts at the first tool call, or at module startup with VerbToolset.RecordFromStartup 1. Game thread only.
	 */
	class FVerbTraceRecorder : public FGCObject
	{
	public:
		/** What started recording. */
		enum class EStartReason : uint8
		{
			NotStarted,
			ModuleStartup,
			ToolUse,
		};

		FVerbTraceRecorder();
		virtual ~FVerbTraceRecorder() override;

		/** The live recorder, or null before it is started (by the first tool call), after shutdown, and in commandlets. */
		static FVerbTraceRecorder* Get();

		/** The recorder the module owns, started or not, or null; for tests. */
		static FVerbTraceRecorder* GetInstanceForTests();

		/** Called by the module at startup: starts recording only with VerbToolset.RecordFromStartup 1, and never in a commandlet. */
		void StartAtModuleStartup();

		/**
		 * Called by every tool before it does anything else: the first call in the process starts recording (never in a
		 * commandlet). Returns the live recorder, or null. bOutStartedNow is set when this call started it.
		 */
		static FVerbTraceRecorder* StartForToolUse(bool* bOutStartedNow = nullptr);

		/** Binds the core delegates. */
		void Start(EStartReason Reason = EStartReason::ToolUse);
		void Stop();
		bool IsStarted() const { return bStarted; }
		EStartReason GetStartReason() const { return StartReason; }

		/** True while a core debug delegate is bound to this recorder; for tests. */
		bool AreCoreDelegatesBoundForTests() const { return BroadcastHandle.IsValid() || DispatchedHandle.IsValid(); }

		/**
		 * A sentence for a tool's notes when part of the answer was never recorded: bStartedNow (the calling tool started
		 * recording), or recording started after World began (World null: after any play world began). Empty otherwise.
		 */
		FString DescribeRecordingStart(const UWorld* World, bool bStartedNow) const;

		/** VerbToolset.TraceCapacity, clamped to 0..MaxTraceCapacity. 0 = recording off. */
		static int32 GetTraceCapacity();
		static constexpr int32 MaxTraceCapacity = 4096;

		/** VerbToolset.ExplainAtBroadcast != 0: delivery verdicts are evaluated and stored at each recorded broadcast. */
		static bool IsExplainAtBroadcastEnabled();

		/** Recorded broadcasts of World, or null if none were recorded or the world was cleaned up. */
		const FWorldTrace* FindWorldTrace(const UWorld* World) const;

		/** True if a trace is held for the world with this key; usable after the world is gone. */
		bool HasWorldTrace(const FObjectKey& WorldKey) const { return Worlds.Contains(WorldKey); }

		/** Entry with this id in any world, and the trace that holds it. */
		const FRecordedBroadcast* FindBySequenceId(int64 SequenceId, const FWorldTrace** OutTrace = nullptr) const;

		/** Oldest and newest ids still held, over all worlds; 0 when none. */
		void GetHeldSequenceRange(int64& OutOldest, int64& OutNewest) const;

		/** Id the next recorded broadcast gets. */
		int64 PeekNextSequenceId() const { return NextSequenceId; }

		/** Broadcasts that started and have not finished dispatching (nested broadcasts count each). */
		int32 GetBroadcastDepth() const { return Pending.Num(); }

		/** Garbage collections started since the recorder was created. */
		uint64 GetGCEpoch() const { return GCEpoch; }

		/** Number of worlds holding a trace; for tests. */
		int32 GetNumTracedWorlds() const { return Worlds.Num(); }

		/** True for a PIE or Game world that is initialized and neither tearing down nor being cleaned up: the worlds that get a trace. */
		static bool IsRecordableWorld(const UWorld* World);

		/** Empties every world's ring (VerbToolset.TraceCapacity set to 0); statistics and totals are kept. */
		void DropHeldEntries();

		//~ FGCObject
		virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		virtual FString GetReferencerName() const override;

	private:
		struct FPendingBroadcast
		{
			FObjectKey WorldKey;
			int64 SequenceId = 0;

			/** Key the stats counted this broadcast under; valid only when bCounted. */
			FObjectKey StatsTypeKey;
			bool bCounted = false;
		};

		void OnBroadcast(const UVerbSubsystem& Subsystem, TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData);
		void OnDispatched(const UVerbSubsystem& Subsystem, TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData, int32 NumDelivered);
		void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);
		void OnPreGarbageCollect();

		TMap<FObjectKey, FWorldTrace> Worlds;
		TArray<FPendingBroadcast> Pending;
		int64 NextSequenceId = 1;
		uint64 GCEpoch = 0;
		bool bStarted = false;

		EStartReason StartReason = EStartReason::NotStarted;
		uint64 StartFrame = 0;
		FDateTime StartTime;

		/** Play worlds that existed when recording started: their earlier broadcasts were not recorded. */
		TSet<FObjectKey> WorldsAtStart;

		FDelegateHandle BroadcastHandle;
		FDelegateHandle DispatchedHandle;
		FDelegateHandle WorldCleanupHandle;
		FDelegateHandle PreGCHandle;
	};
}
