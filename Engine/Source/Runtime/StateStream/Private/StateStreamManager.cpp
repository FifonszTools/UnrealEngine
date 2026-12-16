// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStreamManager.h"
#include "StateStreamConsumer.h"
#include "StateStreamCreator.h"
#include "StateStreamProducer.h"
#include "Async/UniqueLock.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "UObject/NameTypes.h"

#include <atomic>


static TAutoConsoleVariable<bool> CVarEnableStateStream(
	TEXT("r.StateStream.EnableStateStream"),
	true,
	TEXT("Use state stream instead of render commands to transfer data from GT to RT.\n")
	TEXT("Read-only. Whether the query systems (ENQUEUE_RENDER_STATE) and the scene annotations go through the state stream\n")
	TEXT("0: query systems are enqueued as render commands, and there are no scene annotations\n")
	TEXT("1: they go through the state stream\n"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

#if UE_STATESTREAM_DEBUG
// Read on every write and every interpolated entity, so cached in an atomic rather than read through the cvar.
static std::atomic<bool> GCanDebugStateStream{ false };

static void RefreshCanDebugStateStream(IConsoleVariable* Variable)
{
	GCanDebugStateStream.store(Variable->GetBool(), std::memory_order_relaxed);
}

static FAutoConsoleVariable CVarDebugStateStream(
	TEXT("r.StateStream.DebugStateStream"),
	false,
	TEXT("Enable state stream debugging.\n")
	TEXT("0: No state stream debugging\n")
	TEXT("1: Enable debugging\n"),
	FConsoleVariableDelegate::CreateStatic(&RefreshCanDebugStateStream),
	ECVF_Default
);
#endif

// FString console variables cannot be ECVF_RenderThreadSafe (no render-thread shadow copy), and most
// state-stream debug logging runs on the render thread. So we don't read the string on the RT at all:
// an OnChanged callback resolves it to an FName id on the game thread, and the RT compares that id
// (read from this atomic) against FName(EntityType::DebugName). 0 == NAME_None == no type filter.
static std::atomic<uint64> GDebugEntityNameId{ 0 };

static void RefreshDebugEntityNameId(IConsoleVariable* Variable)
{
	const FString Value = Variable->GetString();
	GDebugEntityNameId.store(Value.IsEmpty() ? 0 : FName(*Value).ToUnstableInt(), std::memory_order_relaxed);
}

static FAutoConsoleVariable CVarDebugEntityName(
	TEXT("r.StateStream.DebugEntityName"),
	TEXT(""),
	TEXT("Narrow state stream debug logging to a single entity type by DebugName.\n")
	TEXT("Empty: log all entity types\n"),
	FConsoleVariableDelegate::CreateStatic(&RefreshDebugEntityNameId),
	ECVF_Default
);

/** FAutoConsoleVariable binds its callback after registering, so a value applied during registration (ini, device
 *  profile, command line) never reaches it: seed the cached copies once from the registered values. Defined after
 *  the cvars, so static initialization runs it after they are registered. */
static struct FStateStreamDebugCVarsSeed
{
	FStateStreamDebugCVarsSeed()
	{
#if UE_STATESTREAM_DEBUG
		RefreshCanDebugStateStream(&*CVarDebugStateStream);
#endif
		RefreshDebugEntityNameId(&*CVarDebugEntityName);
	}
} GStateStreamDebugCVarsSeed;

static TAutoConsoleVariable<int32> CVarDebugEntityIndex(
	TEXT("r.StateStream.DebugEntityIndex"),
	INDEX_NONE,
	TEXT("Narrow state stream debug logging to a single entity index.\n")
	TEXT("-1: log all entities\n"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarLogPageCloses(
	TEXT("r.StateStream.LogPageCloses"),
	0,
	TEXT("Log what each producer close does, narrowed to one entity type by r.StateStream.DebugEntityName.\n")
	TEXT("0: no log\n")
	TEXT("1: per component closed, its pages changed and written, its values written, added and moved to dense blocks\n"),
	ECVF_Default
);

DEFINE_LOG_CATEGORY(LogStateStream);

CSV_DEFINE_CATEGORY_MODULE(STATESTREAM_API, StateStream, true);

namespace UE::StateStream
{

bool IsStateStreamEnabled()
{
	return CVarEnableStateStream.GetValueOnAnyThread();
}

#if UE_STATESTREAM_DEBUG
bool CanDebugStateStream()
{
	return GCanDebugStateStream.load(std::memory_order_relaxed);
}
#endif

uint64 GetDebugEntityNameId()
{
	return GDebugEntityNameId.load(std::memory_order_relaxed);
}

int32 GetDebugEntityIndex()
{
	return CVarDebugEntityIndex.GetValueOnAnyThread();
}

bool ShouldLogPageCloses()
{
	return CVarLogPageCloses.GetValueOnAnyThread() != 0;
}

void FStateStreamManager::ClaimProducerLane(uint32 LaneId, UE::StateStream::FStateStreamProducer& Producer)
{
	checkf(LaneId < Private::MaxLanes,
		TEXT("Lane id %u exceeds MaxLanes - raise the cap in StateStreamLane.h"), LaneId);
	checkf(Lanes[LaneId].LaneProducer == nullptr,
		TEXT("Lane %u already has a producer - a lane's streams must stay single-writer"), LaneId);

	Lanes[LaneId].LaneProducer = &Producer;
}

void FStateStreamManager::ReleaseProducerLane(uint32 LaneId, UE::StateStream::FStateStreamProducer& Producer)
{
	checkf(LaneId < Private::MaxLanes,
		TEXT("Lane id %u exceeds MaxLanes - raise the cap in StateStreamLane.h"), LaneId);
	checkf(Lanes[LaneId].LaneProducer == &Producer,
		TEXT("Lane %u is not owned by the releasing producer"), LaneId);

	Lanes[LaneId].LaneProducer = nullptr;
}

/** Under the lane's ConsumerLock. The proxies are created before the next close, so the producer never reclaims
 *  ticks the joining type has not read, and the newest ticks reach the consumer ahead of any later publish. */
static void JoinConsumerStreams(uint32 LaneId, Private::FStateStreamLane& Lane, TConstArrayView<IStateStream*> Streams, UE::StateStream::FStateStreamConsumer& Consumer)
{
	TArray<UE::StateStream::FPublishedProducerTick> NewestTicks;
	for (IStateStream* Stream : Streams)
	{
		Stream->AttachConsumerProxy(Consumer.GetConsumerTypeId());
		if (const UE::StateStream::FPublishedProducerTick* Newest = Lane.NewestTicks.FindByPredicate(
			[Stream](const UE::StateStream::FPublishedProducerTick& Entry) { return Entry.Stream == Stream; }))
		{
			NewestTicks.Add(*Newest);
		}
	}
	if (!NewestTicks.IsEmpty())
	{
		// At the lane's time, not the ticks': a stream with nothing new since its newest tick holds as that tick left it
		Consumer.PublishProducerTicks(LaneId, Lane.SealedTime.GetValue(), MoveTemp(NewestTicks));
	}
}

/** Under the lane's ConsumerLock. The reference is only good until the next subscription is added. */
static Private::FStreamSubscription& FindOrAddSubscription(Private::FStateStreamLane& Lane, IStateStream* Stream, uint32 ConsumerTypeId)
{
	if (Private::FStreamSubscription* Subscription = Lane.Subscriptions.FindByPredicate(
		[Stream, ConsumerTypeId](const Private::FStreamSubscription& Entry) { return Entry.Stream == Stream && Entry.ConsumerTypeId == ConsumerTypeId; }))
	{
		return *Subscription;
	}
	Stream->AddSubscription();
	return Lane.Subscriptions.Add_GetRef(Private::FStreamSubscription{Stream, ConsumerTypeId});
}

IStateStream* FStateStreamManager::FindOrCreateLaneStream(uint32 LaneId, uint32 StreamId)
{
	Private::FStateStreamLane& Lane = Lanes[LaneId];
	for (IStateStream* Stream : Lane.CreatedStreams)
	{
		if (Stream->GetStreamId() == StreamId)
		{
			return Stream;
		}
	}

	uint32 DeclaredLaneId = 0;
	const bool bIsDeclared = Private::FStateStreamCreator::FindDeclaredLaneId(StreamId, DeclaredLaneId);
	checkf(bIsDeclared && DeclaredLaneId == LaneId,
		TEXT("State stream %u is not declared on lane %u - a stream belongs to the one lane its producer type names"), StreamId, LaneId);

	IStateStream* Stream = Private::FStateStreamCreator::CreateStateStream(StreamId);
	UE_CLOGF(!Stream, LogStateStream, Fatal, "State stream %u is not declared - is the module declaring it loaded?", StreamId);
	Stream->SetLaneId(LaneId, Lane);
	Lane.CreatedStreams.Add(Stream);
	Lane.QueuedStreams.Add(Stream);
	// The lock orders the queue itself; the flag only lets the producer skip the lock while nothing waits.
	Lane.bHasQueuedStreams.store(true, std::memory_order_relaxed);
	return Stream;
}

void FStateStreamManager::AdoptQueuedStreams(uint32 LaneId, bool bOpenTick)
{
	Private::FStateStreamLane& Lane = Lanes[LaneId];
	for (IStateStream* Stream : Lane.QueuedStreams)
	{
		const uint32 Id = Stream->GetStreamId();
		checkf(Id < MaxStateStreams,
			TEXT("State stream id %u exceeds MaxStateStreams - raise the cap in StateStreamManager.h"), Id);
		checkf(StateStreamsLookup[Id].load(std::memory_order_relaxed) == nullptr,
			TEXT("State stream %u is already bound to a lane"), Id);

		if (bOpenTick)
		{
			Stream->GetProducerProxy().OpenCurrentTick();
		}
		Lane.StateStreams.Add(Stream);

		// Published once open, so a handle created through the lookup always lands in a tick.
		StateStreamsLookup[Id].store(Stream, std::memory_order_release);
	}
	Lane.QueuedStreams.Reset();
	Lane.bHasQueuedStreams.store(false, std::memory_order_relaxed);
}

TArray<FStateStreamManager::FLaneStreamIds> FStateStreamManager::GroupStreamIdsByLane(TConstArrayView<uint32> StreamIds) const
{
	TArray<FLaneStreamIds> LaneStreamIds;
	for (uint32 StreamId : StreamIds)
	{
		uint32 LaneId = 0;
		verifyf(FindStreamLaneId(StreamId, LaneId),
			TEXT("State stream %u is neither declared nor registered - is the module declaring it loaded?"), StreamId);
		checkf(LaneId < Private::MaxLanes,
			TEXT("Lane id %u exceeds MaxLanes - raise the cap in StateStreamLane.h"), LaneId);

		FLaneStreamIds* Group = LaneStreamIds.FindByPredicate([LaneId](const FLaneStreamIds& Entry) { return Entry.LaneId == LaneId; });
		if (!Group)
		{
			Group = &LaneStreamIds.Add_GetRef(FLaneStreamIds{LaneId});
		}
		Group->StreamIds.Add(StreamId);
	}
	return LaneStreamIds;
}

TArray<IStateStream*> FStateStreamManager::ClaimConsumerStreams(TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer)
{
	TArray<IStateStream*> Streams;
	for (const FLaneStreamIds& Group : GroupStreamIdsByLane(StreamIds))
	{
		ClaimLaneStreams(Group.LaneId, Group.StreamIds, Consumer, Streams);
	}
	return Streams;
}

void FStateStreamManager::ReserveConsumerStreams(TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer)
{
	for (const FLaneStreamIds& Group : GroupStreamIdsByLane(StreamIds))
	{
		ReserveLaneStreams(Group.LaneId, Group.StreamIds, Consumer);
	}
}

void FStateStreamManager::ReleaseConsumerStreams(TConstArrayView<IStateStream*> Streams, UE::StateStream::FStateStreamConsumer& Consumer)
{
	struct FLaneStreams
	{
		uint32 LaneId = 0;
		TArray<IStateStream*> Streams;
	};
	TArray<FLaneStreams, TInlineAllocator<2>> LaneStreams;
	for (IStateStream* Stream : Streams)
	{
		const uint32 LaneId = Stream->GetLaneId();
		FLaneStreams* Group = LaneStreams.FindByPredicate([LaneId](const FLaneStreams& Entry) { return Entry.LaneId == LaneId; });
		if (!Group)
		{
			Group = &LaneStreams.Add_GetRef(FLaneStreams{LaneId});
		}
		Group->Streams.Add(Stream);
	}
	for (const FLaneStreams& Group : LaneStreams)
	{
		ReleaseLaneStreams(Group.LaneId, Group.Streams, Consumer);
	}
}

void FStateStreamManager::ClaimLaneStreams(uint32 LaneId, TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer, TArray<IStateStream*>& OutStreams)
{
	const uint32 ConsumerTypeId = Consumer.GetConsumerTypeId();
	Private::FStateStreamLane& Lane = Lanes[LaneId];
	UE::TUniqueLock Lock(Lane.ConsumerLock);

	TArray<IStateStream*> JoiningStreams;
	for (uint32 StreamId : StreamIds)
	{
		IStateStream* Stream = FindOrCreateLaneStream(LaneId, StreamId);
		Private::FStreamSubscription& Subscription = FindOrAddSubscription(Lane, Stream, ConsumerTypeId);
		checkf(Subscription.Consumer == nullptr,
			TEXT("Lane %u: %s already has a consumer of type %u - its proxy keeps one set of interpolated data, which a second reader would clobber"), LaneId, Stream->GetDebugName(), ConsumerTypeId);
		checkf(Subscription.ReservedConsumer == nullptr || Subscription.ReservedConsumer == &Consumer,
			TEXT("Lane %u: %s is reserved for another consumer of type %u"), LaneId, Stream->GetDebugName(), ConsumerTypeId);

		// A reserved consumer joined at its reservation, on the producer's timeline
		if (Subscription.ReservedConsumer == nullptr)
		{
			JoiningStreams.Add(Stream);
		}
		Subscription.Consumer = &Consumer;
		Subscription.ReservedConsumer = nullptr;
		OutStreams.Add(Stream);
	}
	JoinConsumerStreams(LaneId, Lane, JoiningStreams, Consumer);
}

void FStateStreamManager::ReleaseLaneStreams(uint32 LaneId, TConstArrayView<IStateStream*> Streams, UE::StateStream::FStateStreamConsumer& Consumer)
{
	const uint32 ConsumerTypeId = Consumer.GetConsumerTypeId();
	Private::FStateStreamLane& Lane = Lanes[LaneId];
	// Blocks until any publish in flight to this consumer has returned, so the consumer can be
	// destroyed straight after unsubscribing without a producer still holding a pointer to it.
	UE::TUniqueLock Lock(Lane.ConsumerLock);
	for (IStateStream* Stream : Streams)
	{
		const int32 Index = Lane.Subscriptions.IndexOfByPredicate(
			[Stream, ConsumerTypeId](const Private::FStreamSubscription& Entry) { return Entry.Stream == Stream && Entry.ConsumerTypeId == ConsumerTypeId; });
		checkf(Index != INDEX_NONE && Lane.Subscriptions[Index].Consumer == &Consumer,
			TEXT("Lane %u: %s is not read by the releasing consumer"), LaneId, Stream->GetDebugName());

		Lane.Subscriptions[Index].Consumer = nullptr;
		if (Lane.Subscriptions[Index].ReservedConsumer == nullptr)
		{
			Stream->RemoveSubscription();
			Lane.Subscriptions.RemoveAtSwap(Index);
		}
	}
}

void FStateStreamManager::ReserveLaneStreams(uint32 LaneId, TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer)
{
	const uint32 ConsumerTypeId = Consumer.GetConsumerTypeId();
	Private::FStateStreamLane& Lane = Lanes[LaneId];
	UE::TUniqueLock Lock(Lane.ConsumerLock);

	TArray<IStateStream*> Streams;
	for (uint32 StreamId : StreamIds)
	{
		IStateStream* Stream = FindOrCreateLaneStream(LaneId, StreamId);
		Streams.Add(Stream);

		// Counted before the stream is published below: a producer creating an entity as soon as it finds the stream must see the reservation.
		Private::FStreamSubscription& Subscription = FindOrAddSubscription(Lane, Stream, ConsumerTypeId);
		checkf(Subscription.ReservedConsumer == nullptr,
			TEXT("Lane %u: %s is already reserved for a consumer of type %u"), LaneId, Stream->GetDebugName(), ConsumerTypeId);
		Subscription.ReservedConsumer = &Consumer;
	}
	// Adopted now rather than at the producer's next tick: handles created later this frame, such as by components
	// registering after their scene, would otherwise find no stream and never retry.
	AdoptQueuedStreams(LaneId, Lane.LaneProducer && Lane.LaneProducer->IsInTick());

	JoinConsumerStreams(LaneId, Lane, Streams, Consumer);
}

void FStateStreamManager::CancelConsumerReservations(UE::StateStream::FStateStreamConsumer& Consumer)
{
	// A consumer destroyed before its claim ran must not stay the target of later publishes.
	for (Private::FStateStreamLane& Lane : Lanes)
	{
		UE::TUniqueLock Lock(Lane.ConsumerLock);
		for (int32 Index = Lane.Subscriptions.Num() - 1; Index >= 0; --Index)
		{
			Private::FStreamSubscription& Subscription = Lane.Subscriptions[Index];
			if (Subscription.ReservedConsumer == &Consumer)
			{
				Subscription.ReservedConsumer = nullptr;
				if (Subscription.Consumer == nullptr)
				{
					Subscription.Stream->RemoveSubscription();
					Lane.Subscriptions.RemoveAtSwap(Index);
				}
			}
		}
	}
}

const TArray<IStateStream*>& FStateStreamManager::GetStateStreams(uint32 LaneId) const
{
	static const TArray<IStateStream*> EmptyStateStreams;
	return LaneId < Private::MaxLanes ? Lanes[LaneId].StateStreams : EmptyStateStreams;
}

TArray<uint32> FStateStreamManager::GetLaneStreamIds(uint32 LaneId)
{
	checkf(LaneId < Private::MaxLanes,
		TEXT("Lane id %u exceeds MaxLanes - raise the cap in StateStreamLane.h"), LaneId);
	TArray<uint32> StreamIds;
	Private::FStateStreamCreator::GetDeclaredStreamIds(LaneId, StreamIds);

	Private::FStateStreamLane& Lane = Lanes[LaneId];
	UE::TUniqueLock Lock(Lane.ConsumerLock);
	for (IStateStream* Stream : Lane.CreatedStreams)
	{
		StreamIds.AddUnique(Stream->GetStreamId());
	}
	return StreamIds;
}

bool FStateStreamManager::FindStreamLaneId(uint32 StreamId, uint32& OutLaneId) const
{
	// The lookup also covers registered streams, which have no declaration.
	if (StreamId < MaxStateStreams)
	{
		if (const IStateStream* Stream = StateStreamsLookup[StreamId].load(std::memory_order_acquire))
		{
			OutLaneId = Stream->GetLaneId();
			return true;
		}
	}
	return Private::FStateStreamCreator::FindDeclaredLaneId(StreamId, OutLaneId);
}

void FStateStreamManager::OpenLaneTick(uint32 LaneId, TConstArrayView<IStateStream*> ReclaimedStreams)
{
	check(LaneId < Private::MaxLanes);

	Private::FStateStreamLane& Lane = Lanes[LaneId];
	UE::TUniqueLock Lock(Lane.ConsumerLock);
	if (Lane.bHasQueuedStreams.load(std::memory_order_relaxed))
	{
		// Opened by the producer with the lane's other streams
		AdoptQueuedStreams(LaneId, false /*bOpenTick*/);
	}

	// Under the lock a consumer proxy attaches under: an attached proxy holds back every tick until it took its first ones
	// in, so no retirement unlinks the chain its first frame walks
	for (IStateStream* Stream : ReclaimedStreams)
	{
		Stream->GetProducerProxy().ReclaimRetiredTicks();
	}
}

bool FStateStreamManager::HaveConsumersReachedLatestTick()
{
	for (Private::FStateStreamLane& Lane : Lanes)
	{
		UE::TUniqueLock Lock(Lane.ConsumerLock);
		for (const Private::FStreamSubscription& Subscription : Lane.Subscriptions)
		{
			if (!Subscription.Consumer)
			{
				continue;
			}

			const UE::StateStream::FPublishedProducerTick* Newest = Lane.NewestTicks.FindByPredicate(
				[&Subscription](const UE::StateStream::FPublishedProducerTick& Entry) { return Entry.Stream == Subscription.Stream; });
			if (!Newest || !Newest->Tick)
			{
				continue;
			}

			// GC leaves the consumer retaining only the ticks its last window needed, so a frame that interpolated exactly at the
			// newest tick retains that tick alone.
			if (Subscription.Stream->GetConsumerProxy(Subscription.ConsumerTypeId).GetConsumedTickIndex() != Newest->Tick->TickIndex)
			{
				return false;
			}
		}
	}
	return true;
}

void FStateStreamManager::CheckRetainedTicks(uint32 LaneId, TConstArrayView<IStateStream*> CheckedStreams)
{
	check(LaneId < Private::MaxLanes);

	Private::FStateStreamLane& Lane = Lanes[LaneId];
	IStateStream* StalledStream = nullptr;
	int32 StalledConsumerTypeId = INDEX_NONE;
	for (IStateStream* Stream : CheckedStreams)
	{
		IProducerProxy& ProducerProxy = Stream->GetProducerProxy();
		while (ProducerProxy.HoldsManyTicks())
		{
			// Under the lock a proxy attaches under: no proxy appears while ticks are retired (see OpenLaneTick)
			UE::TUniqueLock Lock(Lane.ConsumerLock);
			const int32 SlowestConsumerTypeId = Stream->GetSlowestConsumerTypeId();
			if (SlowestConsumerTypeId == INDEX_NONE)
			{
				ProducerProxy.RetireUnconsumedTicks();
				break;
			}

			const bool bIsSlowestTypeSubscribed = Lane.Subscriptions.ContainsByPredicate(
				[Stream, SlowestConsumerTypeId](const Private::FStreamSubscription& Entry)
				{
					return Entry.Stream == Stream && static_cast<int32>(Entry.ConsumerTypeId) == SlowestConsumerTypeId;
				});
			if (bIsSlowestTypeSubscribed)
			{
				if (!StalledStream || ProducerProxy.NumProducerTicks() > StalledStream->GetProducerProxy().NumProducerTicks())
				{
					StalledStream = Stream;
					StalledConsumerTypeId = SlowestConsumerTypeId;
				}
				break;
			}

			// The dropped proxy holds back nothing anymore: the next slowest decides
			Stream->DropConsumerProxy(static_cast<uint32>(SlowestConsumerTypeId));
			ProducerProxy.ReclaimRetiredTicks();
		}
	}

	if (StalledStream)
	{
		const uint32 NumTicks = StalledStream->GetProducerProxy().NumProducerTicks();
		if (NumTicks >= 2 * Lane.WarnedRetainedTicks)
		{
			Lane.WarnedRetainedTicks = NumTicks;
			UE_LOGF(LogStateStream, Warning,
				"[Lane=%u][Stream=%ls][ConsumerType=%d]-%u ticks retained: that type's consumer stopped collecting, so the producer keeps every tick and its memory until it does",
				LaneId, StalledStream->GetDebugName(), StalledConsumerTypeId, NumTicks);
		}
	}
	else if (Lane.WarnedRetainedTicks != 0)
	{
		UE_LOGF(LogStateStream, Display, "[Lane=%u]-The stalled consumer collected again, after %u or more ticks retained", LaneId, Lane.WarnedRetainedTicks);
		Lane.WarnedRetainedTicks = 0;
	}
}

void FStateStreamManager::CloseLaneTick(uint32 LaneId, StateStreamTime Time, TConstArrayView<UE::StateStream::FPublishedProducerTick> Batch)
{
	check(LaneId < Private::MaxLanes);

	Private::FStateStreamLane& Lane = Lanes[LaneId];

	// A close with nothing to publish, at the time of the last one, tells the consumers nothing. One at another time tells them
	// the lane's streams hold as they are up to it. The producer's thread is the only writer of the lane's time.
	const bool bMovesTime = !Lane.SealedTime.IsSet() || Lane.SealedTime.GetValue() != Time;
	if (Batch.IsEmpty() && !bMovesTime)
	{
		return;
	}

	// Held across the hand-off rather than just the pointer read: releasing it in between would leave
	// a window for the consumer to be destroyed after it was chosen but before it is called.
	UE::TUniqueLock Lock(Lane.ConsumerLock);
	if (bMovesTime)
	{
		// The lane's first close starts at its own time
		Lane.StartTime = Lane.SealedTime.Get(Time);
		Lane.SealedTime = Time;
	}

	// Kept for consumers joining later, e.g. across a scene recreate. Only the newest tick per stream, since
	// a consumer walks back through the chain for the rest.
	for (const UE::StateStream::FPublishedProducerTick& Published : Batch)
	{
		// The streams closed now began to change at the time the lane was at before, set here, before a consumer sees the
		// tick. Never later than the tick's own time: after a clock gone back, the tick starts a timeline.
		Published.Tick->StartTime = FMath::Min(Lane.StartTime, Time);

		UE::StateStream::FPublishedProducerTick* Newest = Lane.NewestTicks.FindByPredicate(
			[&Published](const UE::StateStream::FPublishedProducerTick& Entry) { return Entry.Stream == Published.Stream; });
		if (Newest)
		{
			Newest->Tick = Published.Tick;
		}
		else
		{
			Lane.NewestTicks.Add(Published);
		}
	}

	// Each consumer gets only the streams it reads.
	struct FDestinationBatch
	{
		UE::StateStream::FStateStreamConsumer* Consumer = nullptr;
		TArray<UE::StateStream::FPublishedProducerTick> Ticks;
	};
	TArray<FDestinationBatch, TInlineAllocator<4>> DestinationBatches;

	// A new time is told to every consumer of the lane, also one none of whose streams is in Batch: its batch is empty
	for (const Private::FStreamSubscription& Subscription : Lane.Subscriptions)
	{
		const UE::StateStream::FPublishedProducerTick* const Published = Batch.FindByPredicate(
			[&Subscription](const UE::StateStream::FPublishedProducerTick& Entry) { return Entry.Stream == Subscription.Stream; });
		if (!Published && !bMovesTime)
		{
			continue;
		}

		// A reservation can overlap the consumer still holding the stream, e.g. across a scene recreate. Both get
		// the tick: the holder keeps reading until it releases, and the reserver must not start its claim behind.
		UE::StateStream::FStateStreamConsumer* const Destinations[] = { Subscription.Consumer,
			Subscription.ReservedConsumer != Subscription.Consumer ? Subscription.ReservedConsumer : nullptr };
		for (UE::StateStream::FStateStreamConsumer* Destination : Destinations)
		{
			if (!Destination)
			{
				continue;
			}
			FDestinationBatch* DestinationBatch = DestinationBatches.FindByPredicate(
				[Destination](const FDestinationBatch& Entry) { return Entry.Consumer == Destination; });
			if (!DestinationBatch)
			{
				// The consumer keeps its ticks past this call: one allocation, with room for the lane's whole batch
				DestinationBatch = &DestinationBatches.Add_GetRef(FDestinationBatch{Destination});
				DestinationBatch->Ticks.Reserve(Batch.Num());
			}
			if (Published)
			{
				DestinationBatch->Ticks.Add(*Published);
			}
		}
	}
	for (FDestinationBatch& DestinationBatch : DestinationBatches)
	{
		DestinationBatch.Consumer->PublishProducerTicks(LaneId, Time, MoveTemp(DestinationBatch.Ticks));
	}
}

IStateStream* FStateStreamManager::GetStreamPointer(uint32 TypeId)
{
	// A stream exists only once a consumer subscribed to it and its producer adopted it, so "no stream for this
	// id" is a normal answer (nothing reads it here) rather than a programming error.
	return TypeId < MaxStateStreams ? StateStreamsLookup[TypeId].load(std::memory_order_acquire) : nullptr;
}

void FStateStreamManager::RegisterStateStream(IStateStream* Stream, uint32 LaneId)
{
	check(Stream);
	checkf(LaneId < Private::MaxLanes,
		TEXT("Lane id %u exceeds MaxLanes - raise the cap in StateStreamLane.h"), LaneId);

	Private::FStateStreamLane& Lane = Lanes[LaneId];
	UE::TUniqueLock Lock(Lane.ConsumerLock);
	Stream->SetLaneId(LaneId, Lane);
	Lane.CreatedStreams.Add(Stream);
	Lane.QueuedStreams.Add(Stream);
	AdoptQueuedStreams(LaneId, Lane.LaneProducer && Lane.LaneProducer->IsInTick());
}

void FStateStreamManager::DisableStreamHandleAccess()
{
	for (uint32 LaneId = 0; LaneId < Private::MaxLanes; ++LaneId)
	{
		checkf(Lanes[LaneId].LaneProducer == nullptr,
			TEXT("Lane %u still has a producer - its writes would silently no-op once handle access is disabled"), LaneId);
	}

	for (Private::FStateStreamLane& Lane : Lanes)
	{
		UE::TUniqueLock Lock(Lane.ConsumerLock);
		for (IStateStream* Stream : Lane.CreatedStreams)
		{
			Stream->DisableHandleAccess();
		}
	}
}

FStateStreamManager::~FStateStreamManager()
{
	// Dropped first so a stream freed below holds the only references to its ticks, which its producer proxy
	// releases one at a time instead of as a recursive PrevTick cascade.
	for (Private::FStateStreamLane& Lane : Lanes)
	{
		Lane.NewestTicks.Empty();
	}

	// Producers and consumers share this manager, so none is left to touch the streams. Handles still alive
	// keep a stream's memory until they go, without access to it.
	for (Private::FStateStreamLane& Lane : Lanes)
	{
		for (IStateStream* Stream : Lane.CreatedStreams)
		{
			Stream->ReleaseOwnership();
		}
	}
}

}

namespace UE::StateStream::Private
{

FStateStreamCreator* FStateStreamCreator::First;

FStateStreamCreator::FStateStreamCreator(uint32 Id_, FGetProducerTypeIdFunction InGetProducerTypeIdFunc, FCreateFunction&& InCreateFunction)
:	CreateFunction(MoveTemp(InCreateFunction))
,	GetProducerTypeIdFunc(InGetProducerTypeIdFunc)
,	Id(Id_)
{
	Prev = nullptr;
	for (FStateStreamCreator* It=First; It; It=It->Next)
	{
		if (Id < It->Id)
			break;
		Prev = It;
	}

	if (!Prev)
	{
		Next = First;
		First = this;
	}
	else
	{
		Next = Prev->Next;
		Prev->Next = this;
	}

	if (Next)
	{
		Next->Prev = this;
	}
}

FStateStreamCreator::~FStateStreamCreator()
{
	if (Next)
	{
		Next->Prev = Prev;
	}

	if (Prev)
	{
		Prev->Next = Next;
	}
	else
	{
		First = Next;
	}

	Next = nullptr;
	Prev = nullptr;
}

IStateStream* FStateStreamCreator::CreateStateStream(uint32 StreamId)
{
	for (FStateStreamCreator* It=First; It; It=It->Next)
	{
		if (It->Id == StreamId)
		{
			return It->CreateFunction();
		}
	}
	return nullptr;
}

bool FStateStreamCreator::FindDeclaredLaneId(uint32 StreamId, uint32& OutLaneId)
{
	// The lane is resolved here, not in the creator's constructor, to keep GetProducerTypeId out of static init.
	for (FStateStreamCreator* It=First; It; It=It->Next)
	{
		if (It->Id == StreamId)
		{
			OutLaneId = It->GetProducerTypeIdFunc();
			return true;
		}
	}
	return false;
}

void FStateStreamCreator::GetDeclaredStreamIds(uint32 LaneId, TArray<uint32>& OutStreamIds)
{
	for (FStateStreamCreator* It=First; It; It=It->Next)
	{
		if (It->GetProducerTypeIdFunc() == LaneId)
		{
			OutStreamIds.Add(It->Id);
		}
	}
}

}
