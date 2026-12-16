// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbTraceRecorder.h"

#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CoreMisc.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "VerbMessages/VerbMessageBase.h"
#include "VerbSubsystem.h"
#include "VerbToolsetWorld.h"

namespace UE::VerbToolset
{
	namespace Private
	{
		static FVerbTraceRecorder* GRecorder = nullptr;

		static int32 GTraceCapacity = 256;

		static void OnTraceCapacityChanged(IConsoleVariable*)
		{
			// Recording off drops what is held, so no message copy keeps objects alive while nothing records.
			if (GRecorder && FVerbTraceRecorder::GetTraceCapacity() <= 0)
			{
				GRecorder->DropHeldEntries();
			}
		}

		static FAutoConsoleVariableRef CVarTraceCapacity(
			TEXT("VerbToolset.TraceCapacity"),
			GTraceCapacity,
			TEXT("Verb broadcasts the VerbToolset recorder keeps per PIE/Game world (0 = recording and broadcast statistics off; setting 0 drops the held entries). Editor only."),
			FConsoleVariableDelegate::CreateStatic(&OnTraceCapacityChanged));

		static int32 GRecordFromStartup = 0;
		static FAutoConsoleVariableRef CVarRecordFromStartup(
			TEXT("VerbToolset.RecordFromStartup"),
			GRecordFromStartup,
			TEXT("1 = the VerbToolset recorder starts with the module, so broadcasts are recorded from editor startup. 0 (default) = it starts at the first VerbToolset tool call; until then verb broadcasts pay nothing for it, and broadcasts before that call are not recorded. Read at module startup. Editor only."));

		static int32 GExplainAtBroadcast = 0;
		static FAutoConsoleVariableRef CVarExplainAtBroadcast(
			TEXT("VerbToolset.ExplainAtBroadcast"),
			GExplainAtBroadcast,
			TEXT("1 = evaluate and store each listener's delivery verdict at every recorded broadcast, so ExplainVerbDelivery stays exact after a garbage collection. Runs native filters twice per broadcast. Editor only."));
	}

	// --------------------------------------------------------------------------------------------
	// FWorldTrace

	const FRecordedBroadcast& FWorldTrace::GetNewest(const int32 Index) const
	{
		check(Ring.IsValidIndex(Index));
		const int32 Num = Ring.Num();
		return Ring[(Oldest + Num - 1 - Index) % Num];
	}

	FRecordedBroadcast& FWorldTrace::GetNewest(const int32 Index)
	{
		check(Ring.IsValidIndex(Index));
		const int32 Num = Ring.Num();
		return Ring[(Oldest + Num - 1 - Index) % Num];
	}

	void FWorldTrace::SetCapacity(const int32 Capacity)
	{
		if (Capacity == RingCapacity)
		{
			return;
		}

		// Linearize oldest-first, then keep the newest Capacity entries.
		TArray<FRecordedBroadcast> Linear;
		const int32 Num = Ring.Num();
		const int32 Keep = FMath::Min(Num, Capacity);
		Linear.Reserve(Keep);
		for (int32 Index = Keep - 1; Index >= 0; --Index)
		{
			Linear.Add(MoveTemp(GetNewest(Index)));
		}
		Ring = MoveTemp(Linear);
		Oldest = 0;
		RingCapacity = Capacity;
	}

	void FWorldTrace::Push(FRecordedBroadcast&& Broadcast, const int32 Capacity)
	{
		SetCapacity(Capacity);
		if (Capacity <= 0)
		{
			return;
		}

		if (Ring.Num() < Capacity)
		{
			// Oldest is 0 until the buffer is full: SetCapacity linearizes on every change.
			Ring.Add(MoveTemp(Broadcast));
		}
		else
		{
			Ring[Oldest] = MoveTemp(Broadcast);
			Oldest = (Oldest + 1) % Capacity;
		}
	}

	FRecordedBroadcast* FWorldTrace::FindBySequenceId(const int64 SequenceId)
	{
		// Newest first: lookups are almost always for a recent broadcast.
		for (int32 Index = 0; Index < Ring.Num(); ++Index)
		{
			FRecordedBroadcast& Broadcast = GetNewest(Index);
			if (Broadcast.Entry.SequenceId == SequenceId)
			{
				return &Broadcast;
			}
		}
		return nullptr;
	}

	// --------------------------------------------------------------------------------------------
	// FVerbTraceRecorder

	FVerbTraceRecorder::FVerbTraceRecorder()
	{
		check(Private::GRecorder == nullptr);
		Private::GRecorder = this;
	}

	FVerbTraceRecorder::~FVerbTraceRecorder()
	{
		Stop();
		if (Private::GRecorder == this)
		{
			Private::GRecorder = nullptr;
		}
	}

	FVerbTraceRecorder* FVerbTraceRecorder::Get()
	{
		return (Private::GRecorder && Private::GRecorder->IsStarted()) ? Private::GRecorder : nullptr;
	}

	FVerbTraceRecorder* FVerbTraceRecorder::GetInstanceForTests()
	{
		return Private::GRecorder;
	}

	void FVerbTraceRecorder::StartAtModuleStartup()
	{
		// Commandlets (cook, content worker jobs) never broadcast for anyone to inspect.
		if (Private::GRecordFromStartup != 0 && !IsRunningCommandlet())
		{
			Start(EStartReason::ModuleStartup);
		}
	}

	FVerbTraceRecorder* FVerbTraceRecorder::StartForToolUse(bool* bOutStartedNow)
	{
		const bool bStartNow = Private::GRecorder && !Private::GRecorder->IsStarted() && !IsRunningCommandlet();
		if (bStartNow)
		{
			Private::GRecorder->Start(EStartReason::ToolUse);
		}
		if (bOutStartedNow)
		{
			*bOutStartedNow = bStartNow;
		}
		return Get();
	}

	FString FVerbTraceRecorder::DescribeRecordingStart(const UWorld* World, const bool bStartedNow) const
	{
		if (bStartedNow)
		{
			return TEXT("Recording started with this call; earlier broadcasts were not recorded.");
		}
		bool bAfterWorldBegan = World && WorldsAtStart.Contains(FObjectKey(World));
		if (!World)
		{
			// Without a world, name a play world only while one that existed at the start is still alive.
			for (const FObjectKey& Key : WorldsAtStart)
			{
				const UWorld* StartWorld = Cast<UWorld>(Key.ResolveObjectPtr());
				if (StartWorld && !StartWorld->bIsTearingDown)
				{
					bAfterWorldBegan = true;
					break;
				}
			}
		}
		if (!bStarted || !bAfterWorldBegan)
		{
			return FString();
		}
		return FString::Printf(TEXT("Recording started %s (frame %llu, %s), after %s began; earlier broadcasts were not recorded."),
			StartReason == EStartReason::ToolUse ? TEXT("at the first VerbToolset tool call in this process") : TEXT("at module startup"),
			StartFrame, *StartTime.ToString(TEXT("%H:%M:%S")), World ? TEXT("this world") : TEXT("a play world"));
	}

	int32 FVerbTraceRecorder::GetTraceCapacity()
	{
		return FMath::Clamp(Private::GTraceCapacity, 0, MaxTraceCapacity);
	}

	bool FVerbTraceRecorder::IsExplainAtBroadcastEnabled()
	{
		return Private::GExplainAtBroadcast != 0;
	}

	void FVerbTraceRecorder::Start(const EStartReason Reason)
	{
		if (bStarted)
		{
			return;
		}
		bStarted = true;
		StartReason = Reason;
		StartFrame = GFrameCounter;
		StartTime = FDateTime::Now();
		WorldsAtStart.Reset();
		for (TObjectIterator<UWorld> It; It; ++It)
		{
			if (IsPlayWorld(*It))
			{
				WorldsAtStart.Add(FObjectKey(*It));
			}
		}

		BroadcastHandle = UE::Verb::Debug::OnVerbMessageBroadcast().AddRaw(this, &FVerbTraceRecorder::OnBroadcast);
		DispatchedHandle = UE::Verb::Debug::OnVerbMessageDispatched().AddRaw(this, &FVerbTraceRecorder::OnDispatched);
		WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(this, &FVerbTraceRecorder::OnWorldCleanup);
		PreGCHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddRaw(this, &FVerbTraceRecorder::OnPreGarbageCollect);
		UE_LOGF(LogVerbToolset, Log, "VerbToolset recorder: recording started %ls.", Reason == EStartReason::ModuleStartup ? TEXT("at module startup (VerbToolset.RecordFromStartup 1)") : TEXT("at the first VerbToolset tool call"));
	}

	void FVerbTraceRecorder::Stop()
	{
		if (!bStarted)
		{
			return;
		}
		bStarted = false;

		UE::Verb::Debug::OnVerbMessageBroadcast().Remove(BroadcastHandle);
		UE::Verb::Debug::OnVerbMessageDispatched().Remove(DispatchedHandle);
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(PreGCHandle);
		BroadcastHandle.Reset();
		DispatchedHandle.Reset();
		WorldCleanupHandle.Reset();
		PreGCHandle.Reset();

		Worlds.Reset();
		Pending.Reset();
		StartReason = EStartReason::NotStarted;
		WorldsAtStart.Reset();
	}

	const FWorldTrace* FVerbTraceRecorder::FindWorldTrace(const UWorld* World) const
	{
		return World ? Worlds.Find(FObjectKey(World)) : nullptr;
	}

	const FRecordedBroadcast* FVerbTraceRecorder::FindBySequenceId(const int64 SequenceId, const FWorldTrace** OutTrace) const
	{
		for (const TPair<FObjectKey, FWorldTrace>& Pair : Worlds)
		{
			FWorldTrace& Trace = const_cast<FWorldTrace&>(Pair.Value);
			if (const FRecordedBroadcast* Found = Trace.FindBySequenceId(SequenceId))
			{
				if (OutTrace)
				{
					*OutTrace = &Pair.Value;
				}
				return Found;
			}
		}
		return nullptr;
	}

	void FVerbTraceRecorder::GetHeldSequenceRange(int64& OutOldest, int64& OutNewest) const
	{
		OutOldest = 0;
		OutNewest = 0;
		for (const TPair<FObjectKey, FWorldTrace>& Pair : Worlds)
		{
			const FWorldTrace& Trace = Pair.Value;
			if (Trace.Num() == 0)
			{
				continue;
			}
			const int64 Newest = Trace.GetNewest(0).Entry.SequenceId;
			const int64 Oldest = Trace.GetNewest(Trace.Num() - 1).Entry.SequenceId;
			OutOldest = OutOldest == 0 ? Oldest : FMath::Min(OutOldest, Oldest);
			OutNewest = FMath::Max(OutNewest, Newest);
		}
	}

	bool FVerbTraceRecorder::IsRecordableWorld(const UWorld* World)
	{
		// A world that is tearing down, being cleaned up or already cleaned up gets no trace: OnWorldCleanup has dropped (or
		// is about to drop) its trace, and a trace re-created after that would never be dropped again.
		return IsPlayWorld(World) && !World->bIsTearingDown && !World->IsBeingCleanedUp() && World->IsInitialized();
	}

	void FVerbTraceRecorder::DropHeldEntries()
	{
		for (TPair<FObjectKey, FWorldTrace>& Pair : Worlds)
		{
			Pair.Value.SetCapacity(0);
		}
	}

	void FVerbTraceRecorder::OnBroadcast(const UVerbSubsystem& Subsystem, TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData)
	{
		// Every broadcast pushes one pending record so OnDispatched pairs correctly, traced or not, and GetBroadcastDepth
		// stays exact. Filled in at the end by index: the message virtuals below may re-enter and grow Pending.
		const int32 PendingIndex = Pending.AddDefaulted();

		// Recording off: nothing else, not even the statistics.
		const int32 Capacity = GetTraceCapacity();
		if (Capacity <= 0)
		{
			return;
		}

		UWorld* World = Subsystem.GetWorld();
		if (!IsRecordableWorld(World) || !MessageData.IsValid())
		{
			return;
		}

		FPendingBroadcast PendingBroadcast;
		PendingBroadcast.WorldKey = FObjectKey(World);

		FWorldTrace& Trace = Worlds.FindOrAdd(FObjectKey(World));
		Trace.World = World;

		// The bucket the dispatch is about to look up (VerbSubsystem.cpp BroadcastVerbMessage: ParticipantToListenersMap.Find(Author)).
		const FVerbParticipantKey AuthorKey(Author);
		const FVerbListenerCacheContainer& Cache = Subsystem.GetListenerCacheForTooling();
		const TVerbListenerArray<TSharedStruct<FVerbListenerBase>>* Bucket = nullptr;
		if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundBucket = Cache.ParticipantToListenersMap.Find(AuthorKey))
		{
			Bucket = FoundBucket->Get();
		}

		// Statistics are not bounded by the ring, but they count only while recording is on (capacity above 0).
		if (FVerbBroadcastStats::IsEnabled())
		{
			PendingBroadcast.StatsTypeKey = Trace.Stats.OnBroadcast(MessageData.GetScriptStruct(), Author.Get(), World->GetTimeSeconds(), Bucket != nullptr);
			PendingBroadcast.bCounted = true;
		}

		FRecordedBroadcast Broadcast;
		FVerbTraceEntry& Entry = Broadcast.Entry;
		Entry.SequenceId = NextSequenceId++;
		Entry.MessageType = MessageData.GetScriptStruct()->GetPathName();
		Entry.AuthorName = GetNameSafe(Author.Get());
		Entry.AuthorClass = GetNameSafe(Author->GetClass());
		Entry.WorldTimeSeconds = World->GetTimeSeconds();
		Entry.FrameNumber = static_cast<int64>(GFrameCounter);
		Entry.Message.InitializeAs(MessageData.GetScriptStruct(), MessageData.GetMemory());

		// Calls the message's virtuals now: a bridge message may point at stack data that is gone after the broadcast.
		const FVerbMessageBase& Message = MessageData.Get();
		Entry.MessageText = Message.ToString();
		Entry.bEventObjectDispatch = Message.SupportEventObjectListeners();
		Entry.bHasResolver = Message.WithVerbMessageResolver();
		if (!Entry.bHasResolver)
		{
			// What FVerbBroadcastContext::ResolveNative gives for a message without a resolver: the message itself, if it
			// supports native listeners. The entry's copy is the resolved message.
			Entry.bNativeDispatch = Message.SupportNativeListeners();
			if (Entry.bNativeDispatch)
			{
				Entry.ResolvedMessageType = Entry.MessageType;
			}
		}
		// A message with a resolver is recorded as broadcast and never resolved here: a resolver may have side effects, and
		// running it again would change the game's behaviour whenever recording is on.

		Broadcast.Author = Author.Get();
		Broadcast.AuthorObjectKey = FObjectKey(Author.Get());
		Broadcast.AuthorKey = AuthorKey;
		Broadcast.GCEpoch = GCEpoch;

		if (Bucket)
		{
			Entry.NumInBucketAtBroadcast = Bucket->Num();
			for (const TSharedStruct<FVerbListenerBase>& Listener : *Bucket)
			{
				if (Broadcast.BucketHandles.Num() >= MaxBucketHandlesPerEntry)
				{
					break;
				}
				if (Listener.IsValid())
				{
					Broadcast.BucketHandles.Add(Listener.Get().GetHandleKey());
				}
			}
		}

		// Snapshot mode: run the delivery mirror now, before the real dispatch, on the recorded copy. A message with a
		// resolver gets no filter verdict.
		if (IsExplainAtBroadcastEnabled())
		{
			Broadcast.bHasSnapshot = true;
			if (Bucket)
			{
				FDeliveryInputs Inputs;
				Inputs.Author = Author.Get();
				Inputs.AuthorObjectKey = Broadcast.AuthorObjectKey;
				Inputs.bNativeDispatch = Entry.bNativeDispatch;
				Inputs.ResolvedMessage = Broadcast.GetResolvedMessage();
				Inputs.bResolverNotRun = Entry.bHasResolver;
				Inputs.bEvaluateFilter = true;
				for (const TSharedStruct<FVerbListenerBase>& Listener : *Bucket)
				{
					if (Broadcast.Snapshot.Num() >= MaxBucketHandlesPerEntry)
					{
						break;
					}
					if (!Listener.IsValid())
					{
						continue;
					}
					FSnapshotVerdict& Verdict = Broadcast.Snapshot.AddDefaulted_GetRef();
					Verdict.HandleKey = Listener.Get().GetHandleKey();
					Verdict.HandleName = Verdict.HandleKey.ToString();
					DescribeListener(Listener, Verdict.Kind, Verdict.MessageType, Verdict.FilterType);
					Verdict.Check = CheckDelivery(&Listener, Inputs);
				}
			}
		}

		PendingBroadcast.SequenceId = Entry.SequenceId;
		if (Pending.IsValidIndex(PendingIndex))
		{
			Pending[PendingIndex] = PendingBroadcast;
		}

		// Found again: a nested broadcast from the message virtuals or filters above may have added a world and moved the map.
		if (FWorldTrace* FinalTrace = Worlds.Find(PendingBroadcast.WorldKey))
		{
			++FinalTrace->TotalRecorded;
			FinalTrace->Push(MoveTemp(Broadcast), Capacity);
		}
	}

	void FVerbTraceRecorder::OnDispatched(const UVerbSubsystem& Subsystem, TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData, const int32 NumDelivered)
	{
		if (Pending.IsEmpty())
		{
			// Bound in the middle of a broadcast; nothing to pair with.
			return;
		}

		const FPendingBroadcast PendingBroadcast = Pending.Pop(EAllowShrinking::No);
		FWorldTrace* Trace = Worlds.Find(PendingBroadcast.WorldKey);
		if (!Trace)
		{
			return;
		}

		if (PendingBroadcast.bCounted)
		{
			Trace->Stats.OnDispatched(PendingBroadcast.StatsTypeKey, NumDelivered);
		}

		if (PendingBroadcast.SequenceId > 0)
		{
			if (FRecordedBroadcast* Broadcast = Trace->FindBySequenceId(PendingBroadcast.SequenceId))
			{
				Broadcast->Entry.NumDelivered = NumDelivered;
			}
		}
	}

	void FVerbTraceRecorder::OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
	{
		if (World)
		{
			Worlds.Remove(FObjectKey(World));
		}
	}

	void FVerbTraceRecorder::OnPreGarbageCollect()
	{
		++GCEpoch;
	}

	void FVerbTraceRecorder::AddReferencedObjects(FReferenceCollector& Collector)
	{
		for (TPair<FObjectKey, FWorldTrace>& Pair : Worlds)
		{
			for (FRecordedBroadcast& Broadcast : Pair.Value.Ring)
			{
				Broadcast.Entry.Message.AddStructReferencedObjects(Collector);
			}
		}
	}

	FString FVerbTraceRecorder::GetReferencerName() const
	{
		return TEXT("UE::VerbToolset::FVerbTraceRecorder");
	}
}
