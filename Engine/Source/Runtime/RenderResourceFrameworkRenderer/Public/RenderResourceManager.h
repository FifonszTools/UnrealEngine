// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Queue.h"
#include "Containers/Set.h"
#include "Containers/StringFwd.h"
#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "IO/IoBuffer.h"
#include "IO/IoDispatcher.h"
#include "IO/IoHash.h"
#include "IO/IoStatus.h"
#include "Logging/LogMacros.h"
#include "Math/UnrealMathUtility.h"
#include "Memory/MemoryView.h"
#include "Misc/Optional.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderResourceHandle.h"
#include "RenderResourcePayloadSource.h"
#include "RendererModuleExtensions.h"
#include "RenderingThread.h"
#include "SceneData.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

class FRDGBuffer;
class FRDGBuilder;
class FScene;

RENDERRESOURCEFRAMEWORKRENDERER_API DECLARE_LOG_CATEGORY_EXTERN(LogRenderResourceManager, Log, All);

/** Lifecycle of one id's payload. */
enum class ERenderResourceEntryState : uint8
{
	/** The record or the payload is being read. */
	Loading,
	Resident,
	/** The name has no payload yet (its build has not completed) or a read failed; retried after a backoff, and at its next notice. A freed id also reads Unavailable until its free commits. */
	Unavailable,
	/** The payload is malformed, or its bytes did not match the record twice; it is not retried until a notice for its name. */
	Failed,
};

RENDERRESOURCEFRAMEWORKRENDERER_API const TCHAR* LexToString(ERenderResourceEntryState State);

namespace UE::RenderResource
{
	/** Uploads read bytes into Buffer, straight from Bytes, which the graph builder keeps alive until the upload ran. Render thread. */
	RENDERRESOURCEFRAMEWORKRENDERER_API void QueueBufferUpload(FRDGBuilder& GraphBuilder, FRDGBuffer* Buffer, const FIoBuffer& Bytes);
}

/** A byte range of a payload, from its start. */
struct FRenderResourceReadRange
{
	uint64 Offset = 0;
	uint64 Size = 0;
};

/** What the kind made of a staged read. Starts invalid, so an id the kind skips fails. */
struct FRenderResourceReadResult
{
	/** The kind accepted the bytes and keeps what it needs of them. */
	bool bValid = false;
	/** Header reads only: the body to read next; empty when the header alone completes the load. */
	FRenderResourceReadRange BodyRange;
};

/** A landed sub-resource read of a resident payload, staged for the kind's updater to apply. */
struct FRenderResourceSubResourceRead
{
	/** As passed to FSubResourceReadContext::Issue. */
	uint32 Tag = 0;
	/** As returned by FSubResourceReadContext::Issue. */
	uint32 ReadSerial = 0;
	TIoStatusOr<FIoBuffer> Result;
};

/**
 * Base of a renderer-global manager for one kind of render resource.
 * It gives each resource name one dense id that renderer code stores and indexes with, and loads the name's payload in the background until the id is Resident.
 * A kind derives from it to say what the payload means: how its header is parsed and what is uploaded (FUpdater).
 *
 * What code that uses a manager relies on:
 * - Binding (FBindingContext): Acquire returns the id at once, and the id has data from the manager's next async update on.
 * - An id is used for rendering only while it is Resident (IsResident). An edit of its name reloads it in place: the id stays, and is not Resident until the new payload is loaded.
 * - Changes are announced once per async update (OnResourcesChanged).
 *
 * Work is batched into async updates.
 * Each processes what accumulated since the previous one (acquires, releases, read completions, change notices, retries) in SceneData tasks between BeginAsyncUpdate and EndAsyncUpdate.
 * No async update is in progress while a scene renders, and none outlives the renderer scope that began it.
 *
 * A load reads the name's record first, then the header and the body, each checked against the record (its payload hash, or its size alone for cooked data), so one load never mixes two payloads.
 *
 * Threading: the render thread, or a SceneData task that declared what it uses; each accessor names its Declare function.
 * A task that reads the allocator state (CheckCommitted, id views, filters) declares ReadAllocations(DataManager). Access to Entries or RefCounts does not imply it.
 * Residency is read from the render begin on (OnRenderBegin and the passes after it): a read earlier in a frame with an async update in progress waits for the update's tasks, and EndAsyncUpdate waits for the read.
 *
 * Streaming kinds read further ranges of a resident payload through FSubResourceReadContext.
 *
 * ManagerTraits provides:
 *   using FId = <SceneData::TId-derived id type>;
 *   static constexpr uint32 InitialReadSize;      // Bytes of the first read; the header must fit.
 *   static const TCHAR* GetDebugName();
 *   static uint32 GetEvictionDelayFrames();       // How long an unreferenced resident id is kept.
 *   static uint32 GetAvailabilityPollFrames();    // Backoff for missing payloads and failed reads.
 */
template<typename ManagerTraits>
class TRenderResourceManager : public IRendererModuleExtension
{
public:
	using FId = typename ManagerTraits::FId;
	using FDataManager = SceneData::TDataManager<FId>;
	template<typename DataType>
	using TDataArrayDirect = typename FDataManager::template TDataArrayDirect<DataType>;
	template<typename DataType>
	using TDataArrayImmediate = typename FDataManager::template TDataArrayImmediate<DataType>;
	using FDataArrayDirty = typename FDataManager::FDataArrayDirty;
	using FOnResourcesChanged = TMulticastDelegate<void()>;

	template<typename ArrayType>
	using TWriteViewOf = decltype(DeclVal<ArrayType&>().GetWriteView());

private:
	enum class EReadStage : uint8
	{
		None,
		Header,
		Body,
	};

	/** Consecutive read errors of one load after which they are logged at Warning, once. */
	static constexpr uint32 ReadErrorsBeforeWarning = 3;

	/** Per committed id, from the async update that commits it until its free commits. */
	struct FEntry
	{
		/** Every read of the payload is checked against it. */
		FRenderResourceRecord Record;
		FRenderResourceReadRequest Request;
		EReadStage InFlight = EReadStage::None;
		/** The read in flight; completions of cancelled reads, or of a previous owner of the index, do not match. */
		uint32 ReadSerial = 0;
		/** Reads whose bytes were not of the record's payload; the second one fails the id. */
		uint8 MismatchCount = 0;
		/** Reads of the current load that failed for another reason than a mismatch. */
		uint32 ReadErrorCount = 0;
		/** A sub-resource read of this load already reported bytes of another payload at Warning. */
		bool bSubResourceMismatchReported = false;
		uint64 NextRetryFrame = 0;
		/** Set by the first sweep after the Acquire count reached 0, so a release restarts the eviction delay. */
		uint64 UnreferencedSinceFrame = MAX_uint64;
		/** Sub-resource reads in flight, by read serial; a landed read is staged only while it is tracked here. */
		TMap<uint32, FRenderResourceReadRequest> SubResourceReads;
	};

	struct FCompletion
	{
		int32 IdIndex = INDEX_NONE;
		uint32 ReadSerial = 0;
		EReadStage Stage = EReadStage::None;
		TIoStatusOr<FIoBuffer> Result;
	};

	struct FSubResourceCompletion
	{
		int32 IdIndex = INDEX_NONE;
		uint32 ReadSerial = 0;
		uint32 Tag = 0;
		TIoStatusOr<FIoBuffer> Result;
	};

	/** The read of an entry that a collected read is. */
	struct FPendingReadTarget
	{
		int32 IdIndex = INDEX_NONE;
		uint32 ReadSerial = 0;
		/** None for a sub-resource read. */
		EReadStage Stage = EReadStage::None;
	};

	/**
	 * The reads one pass collects, issued together at its end; Targets[Index] is the read the entry of Reads[Index] tracks.
	 * A read the entry no longer tracks at the end of the pass, cancelled or superseded by a later step, is dropped unissued.
	 */
	struct FPendingReads
	{
		TArray<FRenderResourceRead> Reads;
		TArray<FPendingReadTarget> Targets;

		void Add(FRenderResourceRead&& Read, const FPendingReadTarget& Target)
		{
			Reads.Add(MoveTemp(Read));
			Targets.Add(Target);
		}

		bool IsEmpty() const
		{
			return Reads.IsEmpty();
		}

		/**
		 * Issues the reads IsTracked accepts in one call to the payload source and hands each its request through FindRequest, then empties.
		 * FindRequest returns where the entry keeps the read's request; it runs after the call, whose callbacks may run inline.
		 */
		template<typename IsTrackedType, typename FindRequestType>
		void Issue(IsTrackedType&& IsTracked, FindRequestType&& FindRequest)
		{
			TArray<FRenderResourceRead> IssuedReads;
			TArray<FPendingReadTarget> IssuedTargets;
			IssuedReads.Reserve(Reads.Num());
			IssuedTargets.Reserve(Targets.Num());
			for (int32 ReadIndex = 0; ReadIndex < Reads.Num(); ++ReadIndex)
			{
				if (IsTracked(Targets[ReadIndex]))
				{
					IssuedReads.Add(MoveTemp(Reads[ReadIndex]));
					IssuedTargets.Add(Targets[ReadIndex]);
				}
			}
			Reads.Reset();
			Targets.Reset();
			if (IssuedReads.IsEmpty())
			{
				return;
			}

			TArray<FRenderResourceReadRequest> Requests;
			Requests.SetNum(IssuedReads.Num());
			UE::RenderResource::GetPayloadSource().IssueReads(IssuedReads, Requests);
			for (int32 ReadIndex = 0; ReadIndex < IssuedTargets.Num(); ++ReadIndex)
			{
				if (FRenderResourceReadRequest* Request = FindRequest(IssuedTargets[ReadIndex]))
				{
					*Request = MoveTemp(Requests[ReadIndex]);
				}
			}
		}
	};

	struct FBookkeeping
	{
		TMap<FRenderResourceHandle, FId> IdsByName;
		/** The held ids whose Acquire count is 0: the only ones the sweep looks at. */
		TSet<int32> UnreferencedIndices;
		/** The ids whose count reached 0 since the last sweep, which starts their eviction delay. */
		TSet<int32> NewlyUnreferencedIndices;
		TSet<int32> RetryIndices;
		uint32 NextReadSerial = 0;
		uint64 NextTimedWorkFrame = MAX_uint64;
		bool bReleasedSinceAsyncUpdate = false;
	};

public:
	/** A header or body read that landed for an id in this async update. */
	struct FArrivedRead
	{
		FId Id;
		FIoBuffer Bytes;
		/** Written by the kind's update tasks; an id the kind leaves invalid fails. */
		FRenderResourceReadResult Result;
	};

	/** An id that becomes Resident in this async update's EndAsyncUpdate, with its body; empty for a header-only payload. */
	struct FCompletedBody
	{
		FId Id;
		FIoBuffer Bytes;
	};

	/** The sub-resource reads that landed for one id in this async update. */
	struct FArrivedSubResources
	{
		FId Id;
		TArray<FRenderResourceSubResourceRead> Reads;
	};

	/** The header and body reads of one async update. */
	struct FArrivals
	{
		/** Marked HeaderArrived. The kind parses each and writes its Result (update tasks). */
		TArray<FArrivedRead> HeaderReads;
		/** Marked BodyArrived. The kind validates each and writes its Result (update tasks). */
		TArray<FArrivedRead> BodyReads;
		/** Filled by the read-results task; marked Completed in EndAsyncUpdate, where the updater's Apply uploads them. */
		TArray<FCompletedBody> CompletedBodies;

	private:
		friend class TRenderResourceManager;

		/** What BeginAsyncUpdate drained from the inbox, for the intake. */
		TArray<FCompletion> DrainedCompletions;
		TArray<FRenderResourceHandle> DrainedNotices;
	};

	/** The sub-resource reads of one async update. */
	struct FSubResourceArrivals
	{
		/** Marked SubResourcesArrived, one element per id. The updater's Apply consumes them. */
		TArray<FArrivedSubResources> SubResources;

	private:
		friend class TRenderResourceManager;

		/** What BeginAsyncUpdate drained from the inbox, for the intake. */
		TArray<FSubResourceCompletion> DrainedCompletions;
	};

	/**
	 * One async update and its transient data, kept apart from the manager's persistent state.
	 * CreateUpdater makes it in BeginAsyncUpdate once there is work; the end of EndAsyncUpdate destroys it.
	 * A kind derives its own updater for its hooks and for transient data of its own.
	 * Each part is a SceneData resource, so a task declares Read or Write on the parts it uses and takes their views.
	 * Destroying a part waits for those tasks, so none outlives the updater.
	 */
	class FUpdater
	{
	public:
		explicit FUpdater(TRenderResourceManager& InManager)
			: Arrivals(InManager.ArrivalsHandle)
			, SubResourceArrivals(InManager.SubResourceArrivalsHandle)
		{
		}

		virtual ~FUpdater() = default;

		UE_NONCOPYABLE(FUpdater);

		/**
		 * Launches the kind's tasks, once per update, from BeginAsyncUpdate on the render thread. They run between the manager's intake and its read-results task.
		 * Arrivals is still empty here: a task that reads its HeaderReads and BodyReads and writes the Result of each declares Write(Arrivals).
		 * A task may issue sub-resource reads through an FSubResourceReadContext, and declares what that names.
		 * Only reads of the id's current load arrive, so the kind may write what it parses straight into its per-id arrays; the code bound to an id gates on Resident.
		 * A header can arrive again for the same load after a failed body read, so a header parse overwrites what the kind holds for the id and never accumulates.
		 * Iterating ids and IsValidIndex/IsLiveIndex need ReadAllocations.
		 * Record nothing on a graph builder.
		 */
		virtual void LaunchTasks(uint64 Frame)
		{
		}

		/**
		 * Called from EndAsyncUpdate on the render thread, after the update's tasks.
		 * Applies Released and Arrivals' CompletedBodies, records the uploads on the builder and consumes SubResourceArrivals.
		 */
		virtual void Apply(FRDGBuilder& GraphBuilder)
		{
		}

		/** Whether a header or body read landed for this update; without one Arrivals stays empty and its tasks are skipped. Render thread. */
		bool HasArrivedReads() const
		{
			return bHasArrivedReads;
		}

		/** Whether a sub-resource read landed for this update; without one SubResourceArrivals stays empty. Render thread. */
		bool HasSubResourceArrivals() const
		{
			return bHasSubResourceArrivals;
		}

		SceneData::TResource<FArrivals> Arrivals;
		SceneData::TResource<FSubResourceArrivals> SubResourceArrivals;

	private:
		friend class TRenderResourceManager;

		bool bHasArrivedReads = false;
		bool bHasSubResourceArrivals = false;
	};

	/**
	 * Write views on Bookkeeping, RefCounts and Handles for a batch of Acquire and Release calls, such as one scene update.
	 * Take it in a task that declared DeclareBindingAccess, which the dependencies order.
	 * On the render thread, taking it waits for the tasks still using them (an async update's, another binding task's).
	 */
	class FBindingContext
	{
	public:
		explicit FBindingContext(TRenderResourceManager& InManager)
			: Manager(InManager)
			, Views(TakeViews(InManager))
		{
		}

		UE_NONCOPYABLE(FBindingContext);

		/**
		 * The id of the handle's name, allocated by its first Acquire; every Acquire needs a Release.
		 * The id has data from the next async update on; reading it earlier is an error (CheckCommitted).
		 * It stays the name's id across edits, which reload it in place.
		 * The name may have no payload yet: the id then stays Unavailable until it does.
		 */
		FId Acquire(const FRenderResourceHandle& Handle)
		{
			check(Handle.IsValid());
			FBookkeeping& Book = Views.BookkeepingView.Get();
			if (const FId* Existing = Book.IdsByName.Find(Handle))
			{
				const FId ExistingId = *Existing;
				int32& RefCount = Views.RefCountView[ExistingId];
				if (RefCount == 0)
				{
					Book.UnreferencedIndices.Remove(ExistingId.GetIndex());
					Book.NewlyUnreferencedIndices.Remove(ExistingId.GetIndex());
				}
				++RefCount;
				return ExistingId;
			}

			const FId Id = Manager.DataManager.Allocate(0);
			Views.RefCountView[Id] = 1;
			Views.HandleView[Id] = Handle;
			Book.IdsByName.Add(Handle, Id);
			return Id;
		}

		/**
		 * Drops one Acquire of the id.
		 * The id stays valid until an async update frees it, once it is unreferenced past the eviction delay; releasing it after that is an error.
		 */
		void Release(FId Id)
		{
			int32& RefCount = Views.RefCountView[Id];
			if (ensureMsgf(RefCount > 0, TEXT("%s: released id %d more often than acquired."), ManagerTraits::GetDebugName(), Id.GetIndex()))
			{
				--RefCount;
				if (RefCount == 0)
				{
					FBookkeeping& Book = Views.BookkeepingView.Get();
					Book.UnreferencedIndices.Add(Id.GetIndex());
					Book.NewlyUnreferencedIndices.Add(Id.GetIndex());
					Book.bReleasedSinceAsyncUpdate = true;
				}
			}
		}

		/**
		 * Binds to NewHandle in place of OldId and returns the new id.
		 * Acquires first, then releases, so a resend of the same name keeps its id and count.
		 * An invalid OldId only binds; an invalid NewHandle only unbinds and returns an invalid id.
		 */
		FId Rebind(FId OldId, const FRenderResourceHandle& NewHandle)
		{
			FId NewId;
			if (NewHandle.IsValid())
			{
				NewId = Acquire(NewHandle);
			}
			if (OldId.IsValid())
			{
				Release(OldId);
			}
			return NewId;
		}

	private:
		struct FViews
		{
			typename SceneData::TResource<FBookkeeping>::FWriteView BookkeepingView;
			TWriteViewOf<TDataArrayImmediate<int32>> RefCountView;
			TWriteViewOf<TDataArrayImmediate<FRenderResourceHandle>> HandleView;
		};

		static FViews TakeViews(TRenderResourceManager& InManager)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::WaitForBindingContext);
			return FViews { InManager.Bookkeeping.GetWriteView(), InManager.RefCounts.GetWriteView(), InManager.Handles.GetWriteView() };
		}

		TRenderResourceManager& Manager;
		FViews Views;
	};

	explicit TRenderResourceManager(SceneData::FLifetimeDomain& InLifetimeDomain)
		: IRendererModuleExtension(InLifetimeDomain)
		, DataManager(InLifetimeDomain, SceneData::EAllocationMode::Deferred)
		, Handles(DataManager)
		, States(DataManager)
		, ContentChanged(DataManager, TEXT("ContentChanged"))
		, Entries(DataManager)
		, RefCounts(DataManager)
		, HeaderArrived(DataManager, TEXT("HeaderArrived"))
		, BodyArrived(DataManager, TEXT("BodyArrived"))
		, SubResourcesArrived(DataManager, TEXT("SubResourcesArrived"))
		, Completed(DataManager, TEXT("Completed"))
		, Released(DataManager, TEXT("Released"))
		, BodyReady(DataManager, TEXT("BodyReady"))
		, Inbox(MakeShared<FInbox, ESPMode::ThreadSafe>())
		, ArrivalsHandle(InLifetimeDomain, ManagerTraits::GetDebugName(), TEXT("FArrivals"))
		, SubResourceArrivalsHandle(InLifetimeDomain, ManagerTraits::GetDebugName(), TEXT("FSubResourceArrivals"))
		, Bookkeeping(InLifetimeDomain)
	{
		ChangeSubscription = UE::RenderResource::SubscribeToChanges([SharedInbox = Inbox](TConstArrayView<FRenderResourceHandle> Names)
		{
			for (const FRenderResourceHandle& Name : Names)
			{
				SharedInbox->Notices.Enqueue(Name);
			}
		});
	}

	virtual ~TRenderResourceManager()
	{
		UE::RenderResource::UnsubscribeFromChanges(ChangeSubscription);
	}

	/** Declares on a task what an FBindingContext taken in it needs: Bookkeeping, RefCounts, Handles, and the allocations an Acquire makes. */
	void DeclareBindingAccess(SceneData::FParameters& Params)
	{
		Params.Write(Bookkeeping).Write(RefCounts).Write(Handles).Allocations(DataManager);
	}

	/** Reading the data of an id before the async update that commits it is an error. Render thread, or a task that declared ReadAllocations(DataManager). */
	void CheckCommitted(FId Id) const
	{
		checkf(DataManager.IsValidIndex(Id), TEXT("%s: id %d is used before the manager's async update committed it, or after its free committed."), ManagerTraits::GetDebugName(), Id.GetIndex());
	}

	/**
	 * Whether the id is committed, not freed, and Resident.
	 * An id that is not committed is not resident: some callers ask about ids acquired since the last commit.
	 * Render thread, where it waits for the tasks of an async update in progress, or a task that declared DeclareResidencyReads.
	 */
	bool IsResident(FId Id) const
	{
		return Id.IsValid() && DataManager.IsValidIndex(Id) && DataManager.IsLiveIndex(Id) && States.GetReadView()[Id] == ERenderResourceEntryState::Resident;
	}

	/** Declares on a task what IsResident reads. */
	void DeclareResidencyReads(SceneData::FParameters& Params)
	{
		Params.ReadAllocations(DataManager).Read(States);
	}

	/**
	 * Broadcast at the end of each async update that committed ids or changed the state of any (Resident, Failed). Render thread.
	 * A handler may launch SceneData tasks that read what changed (MakeChangedFilter); the update's end orders after them.
	 */
	FOnResourcesChanged& OnResourcesChanged()
	{
		check(IsInRenderingThread());
		return ResourcesChanged;
	}

	/** The ids committed, completed or failed by the current async update. OnResourcesChanged handlers only. */
	typename FDataManager::FFilter MakeChangedFilter() const
	{
		return DataManager.MakeFilter().IncludeAdded().Dirty(ContentChanged);
	}

	/** The Acquire count of the id, 0 once freed. Render thread. */
	int32 GetRefCount(FId Id) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::GetRefCount);
		const auto RefCountView = RefCounts.GetReadView();
		return RefCountView.Contains(Id) ? RefCountView[Id] : 0;
	}

#if !UE_BUILD_SHIPPING
	/** Logs every id and the bookkeeping. Render thread. */
	void DebugDump() const
	{
		check(IsInRenderingThread());
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::DebugDump);

		int32 StateCounts[static_cast<int32>(ERenderResourceEntryState::Failed) + 1] = {};
		const auto BookkeepingView = Bookkeeping.GetReadView();
		const FBookkeeping& Book = BookkeepingView.Get();
		const auto EntryView = Entries.GetReadView();
		const auto RefCountView = RefCounts.GetReadView();
		const auto HandleView = Handles.GetReadView();
		const auto StateView = States.GetReadView();

		UE_LOGF(LogRenderResourceManager, Display, "%ls: %d ids, %d names, %d entries, async update in progress=%d",
			ManagerTraits::GetDebugName(), DataManager.Num(), Book.IdsByName.Num(), Entries.Num(), bAsyncUpdateInProgress ? 1 : 0);

		TStringBuilder<256> KindDescription;
		for (const FId Id : DataManager.GetIdView())
		{
			const ERenderResourceEntryState State = StateView[Id];
			++StateCounts[static_cast<int32>(State)];

			KindDescription.Reset();
			DebugDescribeEntry(Id, KindDescription);

			// Freed ids stay committed until the async update that returns them; their entries and handles are gone already.
			const bool bLive = EntryView.Contains(Id);
			UE_LOGF(LogRenderResourceManager, Display, "  [%d] %ls payload=%ls state=%ls refs=%d live=%d %ls",
				Id.GetIndex(), HandleView.Contains(Id) ? *LexToString(HandleView[Id]) : TEXT("-"), bLive ? *LexToString(EntryView[Id].Record.PayloadHash) : TEXT("-"),
				LexToString(State), bLive && RefCountView.Contains(Id) ? RefCountView[Id] : 0, bLive ? 1 : 0, KindDescription.ToString());
		}

		UE_LOGF(LogRenderResourceManager, Display, "%ls summary: Loading=%d Resident=%d Unavailable=%d Failed=%d",
			ManagerTraits::GetDebugName(),
			StateCounts[static_cast<int32>(ERenderResourceEntryState::Loading)],
			StateCounts[static_cast<int32>(ERenderResourceEntryState::Resident)],
			StateCounts[static_cast<int32>(ERenderResourceEntryState::Unavailable)],
			StateCounts[static_cast<int32>(ERenderResourceEntryState::Failed)]);
	}
#endif

	/**
	 * Deferred allocation: Acquire reserves an id and the next async update commits it.
	 * Declared before the arrays, which register with it on construction.
	 */
	FDataManager DataManager;

	/** The id's name, from Acquire until the free. Immediate, as RefCounts. */
	TDataArrayImmediate<FRenderResourceHandle> Handles;
	TDataArrayDirect<ERenderResourceEntryState> States;

	/** Marked when an id becomes Resident or Failed, or a notice resets it. */
	FDataArrayDirty ContentChanged;

	/** Constructed by the async update that commits the id. Immediate: Allocate, Free and the commit write it too, so access to it orders against them. */
	TDataArrayImmediate<FEntry> Entries;

	/** Acquire count per id, from Acquire until the free. Immediate, as Entries. */
	TDataArrayImmediate<int32> RefCounts;

	/**
	 * The events of one async update, as SceneData dirty bits so kinds can combine them with their own arrays in filters.
	 * Valid from BeginAsyncUpdate to EndAsyncUpdate; their data is in the updater.
	 * - HeaderArrived, BodyArrived: Arrivals' HeaderReads and BodyReads; the kind writes each Result (update tasks).
	 * - SubResourcesArrived: SubResourceArrivals (FUpdater::Apply).
	 * - Completed: the id is Resident now and Arrivals' CompletedBodies holds its body; upload it (FUpdater::Apply).
	 * - Released: the id is freed by this async update, or a notice reset it and it reloads in place. Release what the kind holds for it, such as pool slots and per-id data, without assuming the id is gone (FUpdater::Apply).
	 */
	FDataArrayDirty HeaderArrived;
	FDataArrayDirty BodyArrived;
	FDataArrayDirty SubResourcesArrived;
	FDataArrayDirty Completed;
	FDataArrayDirty Released;

private:
	/** The body is validated; the id becomes Resident in EndAsyncUpdate. */
	FDataArrayDirty BodyReady;

	/**
	 * What arrives from other threads between async updates; BeginAsyncUpdate drains it.
	 * Shared with read callbacks, which may outlive the manager.
	 */
	struct FInbox
	{
		TQueue<FCompletion, EQueueMode::Mpsc> Completions;
		TQueue<FSubResourceCompletion, EQueueMode::Mpsc> SubResourceCompletions;
		/** The names of change notices, in the order they arrived. */
		TQueue<FRenderResourceHandle, EQueueMode::Mpsc> Notices;
	};

protected:
	/** The updater of one async update; a kind returns its own, with its hooks. Render thread, from BeginAsyncUpdate. */
	virtual TUniquePtr<FUpdater> CreateUpdater()
	{
		return MakeUnique<FUpdater>(*this);
	}

#if !UE_BUILD_SHIPPING
	/** The kind's part of an id's line in DebugDump. */
	virtual void DebugDescribeEntry(FId Id, FStringBuilderBase& Out) const
	{
	}
#endif

	/** True when the kind has work for an async update although nothing arrived (queued page requests). Render thread, before BeginAsyncUpdate. */
	virtual bool HasKindWork(uint64 Frame) const
	{
		return false;
	}

	// TODO: Move the sub-resource reads out of the base into a helper a streaming kind owns; the base keeps one ranged read of a resident id's payload.
	/**
	 * Write access to Entries for a batch of sub-resource reads, taken once per update task.
	 * For the kind's update tasks only, which declared write access to Entries, read access to Handles and States, and ReadAllocations.
	 * Its reads reach the payload source together, in one call when it is destroyed.
	 */
	class FSubResourceReadContext
	{
	public:
		explicit FSubResourceReadContext(TRenderResourceManager& InManager)
			: Manager(InManager)
			, EntryView(InManager.Entries.GetWriteView())
		{
		}

		~FSubResourceReadContext()
		{
			PendingReads.Issue(
				[this](const FPendingReadTarget& Target)
				{
					return EntryView[FId(Target.IdIndex)].SubResourceReads.Contains(Target.ReadSerial);
				},
				[this](const FPendingReadTarget& Target)
				{
					return EntryView[FId(Target.IdIndex)].SubResourceReads.Find(Target.ReadSerial);
				});
		}

		UE_NONCOPYABLE(FSubResourceReadContext);

		/**
		 * Issues a ranged read of Id's payload, checked against its record, with the context's other reads, and returns its read serial, which its FRenderResourceSubResourceRead carries.
		 * The read lands at a later async update (SubResourcesArrived) unless the id is freed or Cancel runs first; a read cancelled before the context ends is never issued.
		 * Returns 0 when nothing can be read now: Id is not live and resident, or the range is outside the payload.
		 */
		uint32 Issue(FId Id, uint32 Tag, const FRenderResourceReadRange& Range)
		{
			if (!Manager.IsResident(Id))
			{
				return 0;
			}
			FEntry& Entry = EntryView[Id];
			const uint64 PayloadSize = Entry.Record.PayloadSize;
			if (Range.Size == 0 || Range.Offset > PayloadSize || Range.Size > PayloadSize - Range.Offset)
			{
				return 0;
			}

			const int32 IdIndex = Id.GetIndex();
			uint32 ReadSerial = ++Manager.NextSubResourceSerial;
			if (ReadSerial == 0)
			{
				ReadSerial = ++Manager.NextSubResourceSerial;
			}
			TSharedRef<FInbox, ESPMode::ThreadSafe> SharedInbox = Manager.Inbox;
			// Tracked before the read is issued: its callback may run inline.
			Entry.SubResourceReads.Add(ReadSerial);
			PendingReads.Add(
				FRenderResourceRead { Manager.Handles[Id], Entry.Record, Range.Offset, Range.Size, IoDispatcherPriority_Low,
					[SharedInbox, IdIndex, ReadSerial, Tag](TIoStatusOr<FIoBuffer> Result)
					{
						SharedInbox->SubResourceCompletions.Enqueue(FSubResourceCompletion { IdIndex, ReadSerial, Tag, MoveTemp(Result) });
					} },
				FPendingReadTarget { IdIndex, ReadSerial, EReadStage::None });
			return ReadSerial;
		}

		/** Cancels the sub-resource reads in flight on Id; their completions are dropped. */
		void Cancel(FId Id)
		{
			CancelEntrySubResourceReads(EntryView[Id]);
		}

	private:
		TRenderResourceManager& Manager;
		TWriteViewOf<TDataArrayImmediate<FEntry>> EntryView;
		FPendingReads PendingReads;
	};

	virtual void Shutdown() override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::Shutdown);

		UE::RenderResource::UnsubscribeFromChanges(ChangeSubscription);
		ChangeSubscription = 0;
		if (bAsyncUpdateInProgress)
		{
			// No builder to end the update on: its staged bytes and transitions go with the manager.
			bAsyncUpdateInProgress = false;
			SceneData::FSyncScope SyncScope(DataManager.GetDependencyManager());
			DataManager.EndUpdate();
		}
		Updater.Reset();

		auto BookkeepingView = Bookkeeping.GetWriteView();
		FBookkeeping& Book = BookkeepingView.Get();
		{
			auto EntryView = Entries.GetWriteView();
			for (FEntry& Entry : EntryView)
			{
				CancelRead(Entry);
				CancelEntrySubResourceReads(Entry);
			}
		}

		Book.IdsByName.Empty();
		Book.UnreferencedIndices.Empty();
		Book.NewlyUnreferencedIndices.Empty();
		Book.RetryIndices.Empty();
		ResourcesChanged.Clear();
	}

	virtual void RunPhase(FRendererModulePhaseContext& Context) override final
	{
		checkf(!bAsyncUpdateInProgress, TEXT("%s: an async update outlived the renderer scope that began it."), ManagerTraits::GetDebugName());
		BeginAsyncUpdate(Context.GraphBuilder);
	}

	/** Ends the async update of a scope that neither updates a scene nor renders; nothing if it ended already. */
	virtual void EndPhase(FRendererModulePhaseContext& Context) override final
	{
		EndAsyncUpdate(Context.GraphBuilder);
	}

	/** Commits the ids the scene's extensions acquired in this update, so the scene can render them. */
	virtual void PostSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override final
	{
		BeginAsyncUpdate(GraphBuilder);
	}

	/** Ends the async update begun in PostSceneUpdate, before the scene renders. */
	virtual void PostGPUSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder) override final
	{
		EndAsyncUpdate(GraphBuilder);
	}

	/**
	 * Ends the async update still in progress, the one RunPhase began on a render without a scene update, so none runs during the render.
	 * Begins nothing, so what the render requests waits for the next update.
	 */
	virtual void OnRenderBegin(FScene& Scene, FRDGBuilder& GraphBuilder) override final
	{
		EndAsyncUpdate(GraphBuilder);
	}

private:
	struct FAsyncUpdateViews
	{
		explicit FAsyncUpdateViews(TRenderResourceManager& Manager)
			: EntryView(Manager.Entries.GetWriteView())
			, HandleView(Manager.Handles.GetWriteView())
			, StateView(Manager.States.GetWriteView())
			, ContentChangedView(Manager.ContentChanged.GetWriteView())
			, HeaderArrivedView(Manager.HeaderArrived.GetWriteView())
			, BodyArrivedView(Manager.BodyArrived.GetWriteView())
			, SubResourcesArrivedView(Manager.SubResourcesArrived.GetWriteView())
			, CompletedView(Manager.Completed.GetWriteView())
			, ReleasedView(Manager.Released.GetWriteView())
			, BodyReadyView(Manager.BodyReady.GetWriteView())
		{
		}

		~FAsyncUpdateViews()
		{
			checkf(PendingReads.IsEmpty(), TEXT("A task of the async update collected reads and did not issue them (IssuePendingReads)."));
		}

		UE_NONCOPYABLE(FAsyncUpdateViews);

		TWriteViewOf<TDataArrayImmediate<FEntry>> EntryView;
		TWriteViewOf<TDataArrayImmediate<FRenderResourceHandle>> HandleView;
		TWriteViewOf<TDataArrayDirect<ERenderResourceEntryState>> StateView;
		TWriteViewOf<FDataArrayDirty> ContentChangedView;
		TWriteViewOf<FDataArrayDirty> HeaderArrivedView;
		TWriteViewOf<FDataArrayDirty> BodyArrivedView;
		TWriteViewOf<FDataArrayDirty> SubResourcesArrivedView;
		TWriteViewOf<FDataArrayDirty> CompletedView;
		TWriteViewOf<FDataArrayDirty> ReleasedView;
		TWriteViewOf<FDataArrayDirty> BodyReadyView;
		/** The header and body reads of the task, issued at its end by IssuePendingReads. */
		FPendingReads PendingReads;
	};

	/** Render thread, after any EndAsyncUpdate, so no async update is in progress; waits for binding tasks and page requests still writing its inputs. */
	bool HasWork() const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::WaitForAsyncUpdateInputs);
		const uint64 Frame = GFrameCounterRenderThread;
		if (DataManager.HasDeferredAllocations() || !Inbox->Completions.IsEmpty() || !Inbox->SubResourceCompletions.IsEmpty() || !Inbox->Notices.IsEmpty()
			|| HasKindWork(Frame))
		{
			return true;
		}
		const auto BookkeepingView = Bookkeeping.GetReadView();
		const FBookkeeping& Book = BookkeepingView.Get();
		return Book.bReleasedSinceAsyncUpdate || Frame >= Book.NextTimedWorkFrame;
	}

	/**
	 * Begins an async update if there is work: commits the ids acquired so far, then launches the manager's intake, the kind's tasks (FUpdater::LaunchTasks) and the manager's read-results task.
	 * Runs at the renderer's resource phase and after each scene update. EndAsyncUpdate must follow before the results are used for rendering.
	 * Unlike Nanite's, it first ends an async update still in progress, for a scope that begins two. Render thread.
	 */
	void BeginAsyncUpdate(FRDGBuilder& GraphBuilder)
	{
		check(IsInRenderingThread());
		EndAsyncUpdate(GraphBuilder);
		if (!HasWork())
		{
			return;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::BeginAsyncUpdate);

		const uint64 Frame = GFrameCounterRenderThread;

		{
			// Waits for the tasks still using the manager, such as binding tasks.
			TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::WaitForCommit);

			check(!Updater.IsValid());
			Updater = CreateUpdater();
			check(Updater.IsValid());
			{
				auto ArrivalsView = Updater->Arrivals.GetWriteView();
				FCompletion Completion;
				while (Inbox->Completions.Dequeue(Completion))
				{
					Updater->bHasArrivedReads |= Completion.Stage == EReadStage::Header || Completion.Stage == EReadStage::Body;
					ArrivalsView->DrainedCompletions.Add(MoveTemp(Completion));
				}
				FRenderResourceHandle Notice;
				while (Inbox->Notices.Dequeue(Notice))
				{
					ArrivalsView->DrainedNotices.Add(Notice);
				}
				auto SubResourceArrivalsView = Updater->SubResourceArrivals.GetWriteView();
				FSubResourceCompletion SubResourceCompletion;
				while (Inbox->SubResourceCompletions.Dequeue(SubResourceCompletion))
				{
					SubResourceArrivalsView->DrainedCompletions.Add(MoveTemp(SubResourceCompletion));
				}
				Updater->bHasSubResourceArrivals = !SubResourceArrivalsView->DrainedCompletions.IsEmpty();
			}

			// Commits the frees and the reservations made since the previous async update.
			DataManager.BeginPreUpdate();
			DataManager.EndPreUpdate();
			DataManager.UnlockAllocations();
			DataManager.LockAllocations();
			bAsyncUpdateInProgress = true;
		}

		// The updater outlives these tasks: destroying its parts waits for them.
		FUpdater* CurrentUpdater = Updater.Get();

		// WriteAll of a deferred manager implies Allocations: the allocator reads and the sweep's frees.
		{
			auto Params = DataManager.MakeParameters()
				.Write(Bookkeeping)
				.Write(CurrentUpdater->Arrivals)
				.Write(CurrentUpdater->SubResourceArrivals)
				.WriteAll(DataManager);
			SceneData::AddProcessingTask(Params, SceneData::FOptionalTaskArgs { .DebugName = TEXT("RenderResourceManager.Intake") },
				[this, CurrentUpdater, Frame]()
			{
				RunIntake(*CurrentUpdater, Frame);
			});
		}

		CurrentUpdater->LaunchTasks(Frame);

		if (CurrentUpdater->HasArrivedReads())
		{
			auto Params = DataManager.MakeParameters()
				.Write(Bookkeeping)
				.Write(CurrentUpdater->Arrivals)
				.WriteAll(DataManager);
			SceneData::AddProcessingTask(Params, SceneData::FOptionalTaskArgs { .DebugName = TEXT("RenderResourceManager.ReadResults") },
				[this, CurrentUpdater]()
			{
				RunReadResults(*CurrentUpdater);
			});
		}
	}

	/**
	 * Ends the async update in progress: the ids whose body is ready become Resident, the kind records its uploads (FUpdater::Apply) and OnResourcesChanged broadcasts.
	 * Runs at the first of: the PostGPUSceneUpdate of the scope's scene update, the render begin of a render without one, the scope's next BeginAsyncUpdate, the scope's end phase.
	 * Nothing if no async update is in progress. Render thread.
	 */
	void EndAsyncUpdate(FRDGBuilder& GraphBuilder)
	{
		check(IsInRenderingThread());
		if (!bAsyncUpdateInProgress)
		{
			return;
		}
		bAsyncUpdateInProgress = false;
		TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::EndAsyncUpdate);

		{
			// One wait for the update's tasks, the kind's included, and every task reading what it writes, such as binding tasks.
			TRACE_CPUPROFILER_EVENT_SCOPE(TRenderResourceManager::WaitForAsyncUpdateTasks);
			SceneData::Wait(DataManager.MakeParameters().Write(Bookkeeping).Write(Updater->Arrivals).Write(Updater->SubResourceArrivals).WriteAll(DataManager));
		}

		{
			auto BookkeepingView = Bookkeeping.GetWriteView();
			FBookkeeping& Book = BookkeepingView.Get();
			FAsyncUpdateViews Views(*this);
			for (const FId Id : DataManager.GetIdView(DataManager.MakeFilter().Dirty(BodyReady)))
			{
				Book.RetryIndices.Remove(Id.GetIndex());
				Views.StateView[Id] = ERenderResourceEntryState::Resident;
				Views.ContentChangedView.MarkDirty(Id);
				Views.CompletedView.MarkDirty(Id);
			}
		}

		Updater->Apply(GraphBuilder);

		if (!DataManager.DirtyState.AddedMask.IsEmpty() || DataManager.AreAnyDirty(ContentChanged.GetRegistrationId()))
		{
			ResourcesChanged.Broadcast();
		}

		Updater.Reset();
		DataManager.EndUpdate();
	}

	/** The async update's first task. */
	void RunIntake(FUpdater& CurrentUpdater, uint64 Frame)
	{
		auto BookkeepingView = Bookkeeping.GetWriteView();
		FBookkeeping& Book = BookkeepingView.Get();
		FAsyncUpdateViews Views(*this);
		auto ArrivalsView = CurrentUpdater.Arrivals.GetWriteView();
		auto SubResourceArrivalsView = CurrentUpdater.SubResourceArrivals.GetWriteView();
		Book.NextTimedWorkFrame = MAX_uint64;

		InitCommitted(Book, Views, Frame);
		// Before the completions, so the ids it frees stage nothing.
		Sweep(Book, Views, Frame);
		// Before the completions too: a notice drops the load it supersedes, whose completions may be among them.
		ApplyNotices(Book, Views, ArrivalsView.Get(), Frame);
		IngestCompletions(Book, Views, ArrivalsView.Get(), Frame);
		IngestSubResourceCompletions(Views, SubResourceArrivalsView.Get());
		RetryDue(Book, Views, Frame);
		IssuePendingReads(Views);
		Book.bReleasedSinceAsyncUpdate = false;
	}

	/** The async update's last task, after the kind's: acts on the Results the kind wrote. */
	void RunReadResults(FUpdater& CurrentUpdater)
	{
		auto BookkeepingView = Bookkeeping.GetWriteView();
		FBookkeeping& Book = BookkeepingView.Get();
		FAsyncUpdateViews Views(*this);
		auto ArrivalsView = CurrentUpdater.Arrivals.GetWriteView();
		FArrivals& Update = ArrivalsView.Get();

		for (FArrivedRead& Read : Update.HeaderReads)
		{
			const FId Id = Read.Id;
			Read.Bytes = FIoBuffer();
			const uint64 PayloadSize = Views.EntryView[Id].Record.PayloadSize;
			const FRenderResourceReadResult& Result = Read.Result;
			const FRenderResourceReadRange& BodyRange = Result.BodyRange;
			if (!Result.bValid || BodyRange.Offset > PayloadSize || BodyRange.Size > PayloadSize - BodyRange.Offset)
			{
				FailLoad(Views, Id);
				continue;
			}
			if (BodyRange.Size == 0)
			{
				Views.BodyReadyView.MarkDirty(Id);
				Update.CompletedBodies.Add(FCompletedBody { Id, FIoBuffer() });
				continue;
			}
			IssueRead(Book, Views, Id, EReadStage::Body, BodyRange.Offset, BodyRange.Size);
		}

		for (FArrivedRead& Read : Update.BodyReads)
		{
			if (Read.Result.bValid)
			{
				Views.BodyReadyView.MarkDirty(Read.Id);
				Update.CompletedBodies.Add(FCompletedBody { Read.Id, MoveTemp(Read.Bytes) });
			}
			else
			{
				Read.Bytes = FIoBuffer();
				FailLoad(Views, Read.Id);
			}
		}

		IssuePendingReads(Views);
	}

	static void RequestTimedWork(FBookkeeping& Book, uint64 Frame)
	{
		Book.NextTimedWorkFrame = FMath::Min(Book.NextTimedWorkFrame, Frame);
	}

	static void CancelRead(FEntry& Entry)
	{
		if (Entry.InFlight != EReadStage::None)
		{
			Entry.Request.Cancel();
		}
		Entry.Request = FRenderResourceReadRequest();
		Entry.InFlight = EReadStage::None;
	}

	static void CancelEntrySubResourceReads(FEntry& Entry)
	{
		for (TPair<uint32, FRenderResourceReadRequest>& SubResourceRead : Entry.SubResourceReads)
		{
			SubResourceRead.Value.Cancel();
		}
		Entry.SubResourceReads.Empty();
	}

	/** Constructs the entries of the ids committed by this async update and starts their load. */
	void InitCommitted(FBookkeeping& Book, FAsyncUpdateViews& Views, uint64 Frame)
	{
		for (const FId Id : DataManager.GetIdView(DataManager.MakeFilter().IncludeAdded()))
		{
			Views.EntryView[Id] = FEntry();
			Views.StateView[Id] = ERenderResourceEntryState::Loading;
			// Released again before its first async update: the sweep frees it without a read.
			if (Views.HandleView[Id].IsValid() && RefCounts[Id] > 0)
			{
				StartLoad(Book, Views, Id, Frame);
			}
		}
	}

	/**
	 * Resets the ids of the noticed names in place, since their payloads changed: cancels their reads, marks them Released and ContentChanged, and restarts their load at the record.
	 * An unreferenced id, kept only for its eviction delay, is freed instead of reloaded.
	 * Ids committed by this async update are skipped, since their first record resolve already follows the table change; so are ids acquired after the commit, which have no entry yet.
	 */
	void ApplyNotices(FBookkeeping& Book, FAsyncUpdateViews& Views, FArrivals& Update, uint64 Frame)
	{
		TSet<FRenderResourceHandle> Applied;
		for (const FRenderResourceHandle& Name : Update.DrainedNotices)
		{
			bool bAlreadyApplied = false;
			Applied.Add(Name, &bAlreadyApplied);
			const FId* Found = Book.IdsByName.Find(Name);
			if (bAlreadyApplied || Found == nullptr)
			{
				continue;
			}
			const FId Id = *Found;
			const int32 IdIndex = Id.GetIndex();
			const bool bAddedThisUpdate = DataManager.DirtyState.AddedMask.IsValidIndex(IdIndex) && DataManager.DirtyState.AddedMask[IdIndex];
			if (!DataManager.IsValidIndex(Id) || bAddedThisUpdate)
			{
				continue;
			}

			if (RefCounts[Id] == 0)
			{
				Book.UnreferencedIndices.Remove(IdIndex);
				FreeCommitted(Book, Views, Id);
				continue;
			}

			FEntry& Entry = Views.EntryView[Id];
			CancelRead(Entry);
			CancelEntrySubResourceReads(Entry);
			Entry = FEntry();
			Book.RetryIndices.Remove(IdIndex);
			Views.ReleasedView.MarkDirty(Id);
			Views.ContentChangedView.MarkDirty(Id);
			StartLoad(Book, Views, Id, Frame);
		}
		Update.DrainedNotices.Empty();
	}

	/**
	 * Resolves the id's record and issues the first read of its payload.
	 * Without a record the id is Unavailable and retried after the backoff; a record that cannot be served fails it until a notice for its name.
	 * Runs in the intake, so a slow record resolve, such as Zen streaming's, delays it.
	 */
	void StartLoad(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id, uint64 Frame)
	{
		const FRenderResourceRecord Record = UE::RenderResource::GetPayloadSource().ResolveRecord(Views.HandleView[Id]);
		if (Record.Status == ERenderResourceRecordStatus::Error)
		{
			UE_LOGF(LogRenderResourceManager, Warning, "%ls: the record of %ls cannot be served; the id loads again after a notice for its name.",
				ManagerTraits::GetDebugName(), *LexToString(Views.HandleView[Id]));
			Views.StateView[Id] = ERenderResourceEntryState::Failed;
			Views.ContentChangedView.MarkDirty(Id);
			return;
		}
		if (Record.Status != ERenderResourceRecordStatus::Ok)
		{
			UE_LOGF(LogRenderResourceManager, Verbose, "%ls: no payload for %ls yet, retrying after the backoff.", ManagerTraits::GetDebugName(), *LexToString(Views.HandleView[Id]));
			RetryLater(Book, Views, Id, Frame);
			return;
		}
		if (Record.PayloadSize == 0)
		{
			FailLoad(Views, Id);
			return;
		}
		Views.EntryView[Id].Record = Record;
		IssueHeaderRead(Book, Views, Id);
	}

	void IssueHeaderRead(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id)
	{
		const FEntry& Entry = Views.EntryView[Id];
		const uint64 ReadSize = FMath::Min<uint64>(Entry.Record.PayloadSize, ManagerTraits::InitialReadSize);
		Views.StateView[Id] = ERenderResourceEntryState::Loading;
		IssueRead(Book, Views, Id, EReadStage::Header, 0, ReadSize);
	}

	/** The entry tracks the read from here on; the payload source sees it at the task's IssuePendingReads. */
	void IssueRead(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id, EReadStage Stage, uint64 Offset, uint64 Size)
	{
		FEntry& Entry = Views.EntryView[Id];
		const int32 IdIndex = Id.GetIndex();
		const uint32 ReadSerial = ++Book.NextReadSerial;
		TSharedRef<FInbox, ESPMode::ThreadSafe> SharedInbox = Inbox;

		Entry.ReadSerial = ReadSerial;
		Entry.InFlight = Stage;
		Entry.Request = FRenderResourceReadRequest();
		Views.PendingReads.Add(
			FRenderResourceRead { Views.HandleView[Id], Entry.Record, Offset, Size, IoDispatcherPriority_Medium,
				[SharedInbox, IdIndex, ReadSerial, Stage](TIoStatusOr<FIoBuffer> Result)
				{
					FCompletion Completion;
					Completion.IdIndex = IdIndex;
					Completion.ReadSerial = ReadSerial;
					Completion.Stage = Stage;
					Completion.Result = MoveTemp(Result);
					SharedInbox->Completions.Enqueue(MoveTemp(Completion));
				} },
			FPendingReadTarget { IdIndex, ReadSerial, Stage });
	}

	/** Hands the reads the task collected to the payload source in one call. */
	void IssuePendingReads(FAsyncUpdateViews& Views)
	{
		Views.PendingReads.Issue(
			[&Views](const FPendingReadTarget& Target)
			{
				const FEntry& Entry = Views.EntryView[FId(Target.IdIndex)];
				return Entry.ReadSerial == Target.ReadSerial && Entry.InFlight == Target.Stage;
			},
			[&Views](const FPendingReadTarget& Target)
			{
				return &Views.EntryView[FId(Target.IdIndex)].Request;
			});
	}

	/** Restarts the load at its record after the backoff. Not a failure: a record that does not exist yet is waited for this way. */
	void RetryLater(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id, uint64 Frame)
	{
		FEntry& Entry = Views.EntryView[Id];
		Entry.NextRetryFrame = Frame + ManagerTraits::GetAvailabilityPollFrames();
		Book.RetryIndices.Add(Id.GetIndex());
		RequestTimedWork(Book, Entry.NextRetryFrame);
		Views.StateView[Id] = ERenderResourceEntryState::Unavailable;
	}

	/** The payload is malformed; the id loads again only after a notice for its name. */
	void FailLoad(FAsyncUpdateViews& Views, FId Id)
	{
		UE_LOGF(LogRenderResourceManager, Warning, "%ls: payload of %ls failed validation.", ManagerTraits::GetDebugName(), *LexToString(Handles[Id]));
		CancelRead(Views.EntryView[Id]);
		Views.StateView[Id] = ERenderResourceEntryState::Failed;
		Views.ContentChangedView.MarkDirty(Id);
	}

	/** A read returned bytes of another payload than the record named: the load restarts at the record once, then fails. */
	void OnPayloadMismatch(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id, uint64 Frame)
	{
		FEntry& Entry = Views.EntryView[Id];
		++Entry.MismatchCount;
		if (Entry.MismatchCount >= 2)
		{
			UE_LOGF(LogRenderResourceManager, Error, "%ls: %ls served bytes of another payload than its record again; the load fails.",
				ManagerTraits::GetDebugName(), *LexToString(Handles[Id]));
			Views.StateView[Id] = ERenderResourceEntryState::Failed;
			Views.ContentChangedView.MarkDirty(Id);
			return;
		}
		UE_LOGF(LogRenderResourceManager, Warning, "%ls: %ls served bytes of another payload than its record; the load restarts at the record.",
			ManagerTraits::GetDebugName(), *LexToString(Handles[Id]));
		RetryLater(Book, Views, Id, Frame);
	}

	/** Stages the bytes of the reads still current for the kind in the update's arrivals, marking HeaderArrived or BodyArrived. */
	void IngestCompletions(FBookkeeping& Book, FAsyncUpdateViews& Views, FArrivals& Update, uint64 Frame)
	{
		for (FCompletion& Completion : Update.DrainedCompletions)
		{
			// The id may have been freed since the read was issued.
			const FId Id(Completion.IdIndex);
			if (!Entries.Contains(Id))
			{
				continue;
			}
			FEntry& Entry = Views.EntryView[Id];
			if (Entry.ReadSerial != Completion.ReadSerial || Entry.InFlight != Completion.Stage)
			{
				continue;
			}

			Entry.InFlight = EReadStage::None;
			Entry.Request = FRenderResourceReadRequest();

			if (!Completion.Result.IsOk())
			{
				if (Completion.Result.Status().GetErrorCode() == EIoErrorCode::SignatureError)
				{
					OnPayloadMismatch(Book, Views, Id, Frame);
				}
				else
				{
					// The record is resolved again: the read may have failed because the name's payload changed or the store lost it.
					if (++Entry.ReadErrorCount == ReadErrorsBeforeWarning)
					{
						UE_LOGF(LogRenderResourceManager, Warning, "%ls: %u reads of %ls failed in one load; it keeps restarting at the record after the backoff.",
							ManagerTraits::GetDebugName(), ReadErrorsBeforeWarning, *LexToString(Views.HandleView[Id]));
					}
					else
					{
						UE_LOGF(LogRenderResourceManager, Verbose, "%ls: read of id %d failed, restarting at the record after the backoff.", ManagerTraits::GetDebugName(), Completion.IdIndex);
					}
					RetryLater(Book, Views, Id, Frame);
				}
				continue;
			}

			if (Completion.Stage == EReadStage::Header)
			{
				Update.HeaderReads.Add(FArrivedRead { Id, Completion.Result.ConsumeValueOrDie(), FRenderResourceReadResult() });
				Views.HeaderArrivedView.MarkDirty(Id);
			}
			else
			{
				Update.BodyReads.Add(FArrivedRead { Id, Completion.Result.ConsumeValueOrDie(), FRenderResourceReadResult() });
				Views.BodyArrivedView.MarkDirty(Id);
			}
		}
		Update.DrainedCompletions.Empty();
	}

	/** Stages the tracked sub-resource reads for the kind in the update's sub-resource arrivals, one element per id, marking SubResourcesArrived. */
	void IngestSubResourceCompletions(FAsyncUpdateViews& Views, FSubResourceArrivals& Update)
	{
		TMap<int32, int32> ElementByIndex;
		for (FSubResourceCompletion& Completion : Update.DrainedCompletions)
		{
			// The id may have been freed, or its index reused, since the read was issued; a reused index's entry does not track the serial.
			const FId Id(Completion.IdIndex);
			if (!Entries.Contains(Id) || !DataManager.IsValidIndex(Id))
			{
				continue;
			}
			FEntry& Entry = Views.EntryView[Id];
			if (Entry.SubResourceReads.Remove(Completion.ReadSerial) == 0)
			{
				continue;
			}
			if (!Completion.Result.IsOk() && Completion.Result.Status().GetErrorCode() == EIoErrorCode::SignatureError)
			{
				if (!Entry.bSubResourceMismatchReported)
				{
					Entry.bSubResourceMismatchReported = true;
					UE_LOGF(LogRenderResourceManager, Warning, "%ls: sub-resource %u of %ls was not of the record's payload; dropped, and later ones of this load are logged at Verbose.",
						ManagerTraits::GetDebugName(), Completion.Tag, *LexToString(Handles[Id]));
				}
				else
				{
					UE_LOGF(LogRenderResourceManager, Verbose, "%ls: sub-resource %u of %ls was not of the record's payload; dropped.",
						ManagerTraits::GetDebugName(), Completion.Tag, *LexToString(Handles[Id]));
				}
			}
			int32& Element = ElementByIndex.FindOrAdd(Completion.IdIndex, INDEX_NONE);
			if (Element == INDEX_NONE)
			{
				Element = Update.SubResources.Add(FArrivedSubResources { Id, {} });
				Views.SubResourcesArrivedView.MarkDirty(Id);
			}
			Update.SubResources[Element].Reads.Add(FRenderResourceSubResourceRead { Completion.Tag, Completion.ReadSerial, MoveTemp(Completion.Result) });
		}
		Update.DrainedCompletions.Empty();
	}

	void RetryDue(FBookkeeping& Book, FAsyncUpdateViews& Views, uint64 Frame)
	{
		TArray<int32> DueIndices;
		for (const int32 Index : Book.RetryIndices)
		{
			const FEntry& Entry = Views.EntryView[FId(Index)];
			if (Entry.NextRetryFrame <= Frame)
			{
				DueIndices.Add(Index);
			}
			else
			{
				RequestTimedWork(Book, Entry.NextRetryFrame);
			}
		}

		for (const int32 Index : DueIndices)
		{
			Book.RetryIndices.Remove(Index);
			StartLoad(Book, Views, FId(Index), Frame);
		}
	}

	/**
	 * Frees unreferenced ids, resident ones after the eviction delay, marking the committed ones Released.
	 * The free commits, and destructs the entry, at a following async update; until then the id stays committed but is not live.
	 */
	void Sweep(FBookkeeping& Book, FAsyncUpdateViews& Views, uint64 Frame)
	{
		const uint64 EvictionDelay = ManagerTraits::GetEvictionDelayFrames();
		for (auto It = Book.UnreferencedIndices.CreateIterator(); It; ++It)
		{
			const int32 IdIndex = *It;
			const FId Id(IdIndex);
			check(RefCounts[Id] == 0);
			if (!DataManager.IsValidIndex(Id))
			{
				// Acquired after this async update's commit: no entry yet.
				Book.IdsByName.Remove(Views.HandleView[Id]);
				It.RemoveCurrent();
				DataManager.Free(Id);
				continue;
			}

			FEntry& Entry = Views.EntryView[Id];
			if (Book.NewlyUnreferencedIndices.Contains(IdIndex))
			{
				Entry.UnreferencedSinceFrame = Frame;
			}
			if (States[Id] == ERenderResourceEntryState::Resident && Frame - Entry.UnreferencedSinceFrame < EvictionDelay)
			{
				RequestTimedWork(Book, Entry.UnreferencedSinceFrame + EvictionDelay);
				continue;
			}

			It.RemoveCurrent();
			FreeCommitted(Book, Views, Id);
		}
		Book.NewlyUnreferencedIndices.Reset();
	}

	/** Frees a committed id: drops its reads and its name and marks it Released. It reads Unavailable, not its last state, until the free commits. */
	void FreeCommitted(FBookkeeping& Book, FAsyncUpdateViews& Views, FId Id)
	{
		FEntry& Entry = Views.EntryView[Id];
		CancelRead(Entry);
		CancelEntrySubResourceReads(Entry);
		Views.StateView[Id] = ERenderResourceEntryState::Unavailable;
		Views.ReleasedView.MarkDirty(Id);
		Book.RetryIndices.Remove(Id.GetIndex());
		Book.IdsByName.Remove(Views.HandleView[Id]);
		DataManager.Free(Id);
	}

	TSharedRef<FInbox, ESPMode::ThreadSafe> Inbox;

	FOnResourcesChanged ResourcesChanged;

	/** BeginAsyncUpdate launched tasks and EndAsyncUpdate has not run for them yet. Render thread. */
	bool bAsyncUpdateInProgress = false;

	/** Sub-resource read serials; one monotonic counter, so a reused index never tracks a stale read. Under Entries. */
	uint32 NextSubResourceSerial = 0;

	/** The change notice subscription that feeds Inbox; 0 once Shutdown ended it. */
	uint64 ChangeSubscription = 0;

	/** The resource ids of the updater's parts: allocated once with the manager, bound by each updater while it lives. */
	SceneData::FResourceHandle ArrivalsHandle;
	SceneData::FResourceHandle SubResourceArrivalsHandle;

	/** The async update in progress, null outside one; declared after the handles it binds, so it is destroyed first. Render thread. */
	TUniquePtr<FUpdater> Updater;

public:
	/** The payload map and the async update state; binding calls and async updates are ordered by its dependencies. */
	SceneData::TResource<FBookkeeping> Bookkeeping;
};
