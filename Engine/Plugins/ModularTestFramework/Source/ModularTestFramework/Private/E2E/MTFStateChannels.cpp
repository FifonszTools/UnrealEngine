// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "E2E/MTFStateChannels.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "E2E/MTFDeferredReply.h"
#include "E2E/MTFE2ELog.h"
#include "E2E/MTFInProcessRoles.h"
#include "E2E/MTFLocalOpScope.h"
#include "E2E/MTFMetricsInternal.h"
#include "E2E/MTFOpStats.h"
#include "E2E/MTFWireMessages.h"
#include "E2E/MTFWorkerStateChannels.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MessageEndpoint.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Crc.h"
#include "Misc/DateTime.h"
#include "Misc/Timespan.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Templates/Tuple.h"
#include "Templates/TypeHash.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::MTF::Private
{
	namespace
	{
		TAutoConsoleVariable<bool> CVarStatePush(
			TEXT("MTF.E2E.StatePush"),
			true,
			TEXT("Allow workers to push state channels to the controller. 0 makes SetStateChannel refuse, so callers keep polling with ops."));

		// Controller and workers run the same build, so snapshots can skip the property tags (smaller, faster at high frame rates).
		TAutoConsoleVariable<bool> CVarStatePushUnversioned(
			TEXT("MTF.E2E.StatePushUnversioned"),
			true,
			TEXT("Workers write state channel snapshots with unversioned property serialization (values only). 0: tagged properties, e.g. to compare cost."));

		TAutoConsoleVariable<float> CVarStatePushMaxHz(
			TEXT("MTF.E2E.StatePushMaxHz"),
			0.0f,
			TEXT("Most frame pushes per second for every state channel, on top of each channel's own MaxPushHz (the lower rate wins). 0: channel settings only."));

		TAutoConsoleVariable<bool> CVarStatePushDirtyOnly(
			TEXT("MTF.E2E.StatePushDirtyOnly"),
			true,
			TEXT("Channels with bPushOnlyWhenDirty push only after MarkDirty. 0 pushes them as if always dirty, e.g. to find a missing MarkDirty call."));

		TAutoConsoleVariable<float> CVarStateKeepAliveSeconds(
			TEXT("MTF.E2E.StateKeepAliveSeconds"),
			0.1f,
			TEXT("A worker push stream that sent nothing for this long sends a keep-alive, so the controller does not read a clean channel as stalled. 0 turns keep-alives off."));

		TAutoConsoleVariable<bool> CVarInProcessStatePush(
			TEXT("MTF.InProcess.StatePush"),
			true,
			TEXT("Allow InProcess roles to keep state channels set inside their ops. 0 makes SetStateChannel refuse there, so callers keep polling with ops."));

		// Enough for a few frames of lost pushes at high frame rates; older gaps are counted and skipped.
		constexpr int32 MaxStateHistory = static_cast<int32>(FMTFStatePushStreamTracker::WorkerHistorySize);

		struct FStateChannel
		{
			TWeakObjectPtr<const UScriptStruct> Struct;
			TFunction<void(void*)> Fill;
			FMTFStateChannelSettings Settings;
			TWeakPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint;
			FMessageAddress Target;
			FGuid SessionGuid;
			FName RoleTag;
			FMTFStateChannelPushClock Clock;
			// MTF.E2E.StatePushMaxHz alone: a hook's Send is held to the floor, not to the channel's MaxPushHz that Clock also follows.
			FMTFStateChannelPushClock FloorClock;
			TSharedPtr<FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe> DirtyFlag;
			uint32 SchemaHash = 0;
			// Seconds between frame pushes for Settings.MaxPushHz; 0 when uncapped.
			double ChannelIntervalSeconds = 0.0;
			// The first snapshot is always sent; the hook decides only after it.
			bool bHasSnapshot = false;
			double LastSnapshotSeconds = 0.0;
			int64 LastSnapshotFrame = 0;
		};

		// All channels of one worker that push to one controller.
		struct FStatePushStream
		{
			FMessageAddress Target;
			FMTFStatePushStreamClock Clock;
			// Last MessageSequence sent; the controller finds lost messages by it. Kept across the per-test clear and the worker reset: the controller's tracker outlives both.
			int64 LastMessageSequence = 0;
			// The last MaxStateHistory messages sent, for the controller to fetch a lost one.
			TArray<FMTFWorkerStatePush> History;
		};

		struct FStateChannelSet
		{
			TMap<FName, FStateChannel> Channels;
			// Never reset, so a channel set again after a reset continues its sequence and the controller never mistakes a new snapshot for a replay.
			TMap<FName, int64> LastSequences;
			TArray<FStatePushStream, TInlineAllocator<2>> Streams;
		};

		struct FStateChannelRegistry
		{
			FStateChannelSet WorkerSet;
			FMTFStatePushOpScope* CurrentOpScope = nullptr;
			// InProcess: the role whose op is running (set by FMTFLocalOpScope), and the roles that have channels.
			FMTFLocalStateChannels* CurrentLocalOwner = nullptr;
			TArray<FMTFLocalStateChannels*, TInlineAllocator<4>> LocalSets;
			// A Fill is running: an op it calls must not take a nested reply snapshot.
			bool bTakingSnapshot = false;
			// The running Fill is an op reply's snapshot (IsTakingReplySnapshot).
			bool bTakingReplySnapshot = false;
			// The running reply Fill called DropReplyFill: its state is not attached. Cleared by TakeSnapshot.
			bool bDropReplyFill = false;
			// GFrameCounter of the last InProcess push visit: one visit per frame, whether it came from OnEndFrame or from an InProcess wait tick.
			int64 LastLocalPushFrame = INDEX_NONE;
			// The last end-of-frame push visit (HandleEndFrame), timed for stats: its seconds and its number (1 for the first).
			double LastEndFramePushSeconds = 0.0;
			uint64 EndFramePushCount = 0;
#if !UE_BUILD_SHIPPING
			int32 DropMessagesForTest = 0;
#endif
		};

		// Cvars, read once per frame.
		struct FFrameParams
		{
			double FloorIntervalSeconds = 0.0;
			bool bDirtyOnly = true;
			double KeepAliveSeconds = 0.0;
			int64 WorkerFrame = 0;
		};

		FStateChannelRegistry& GetRegistry()
		{
			static FStateChannelRegistry Registry;
			return Registry;
		}

		FFrameParams ReadFrameParams()
		{
			FFrameParams Params;
			Params.FloorIntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(0.0, CVarStatePushMaxHz.GetValueOnGameThread());
			Params.bDirtyOnly = CVarStatePushDirtyOnly.GetValueOnGameThread();
			Params.KeepAliveSeconds = CVarStateKeepAliveSeconds.GetValueOnGameThread();
			Params.WorkerFrame = static_cast<int64>(GFrameCounter);
			return Params;
		}

		FStatePushStream& FindOrAddStream(FStateChannelSet& Set, const FMessageAddress& Target)
		{
			FStatePushStream* Found = Set.Streams.FindByPredicate([&Target](const FStatePushStream& Stream)
			{
				return Stream.Target == Target;
			});
			if (Found != nullptr)
			{
				return *Found;
			}

			FStatePushStream& Added = Set.Streams.AddDefaulted_GetRef();
			Added.Target = Target;
			return Added;
		}

		// Most FillOlder snapshots of one channel in one visit. Only guards a hang: a normal backlog is never split.
		constexpr int32 MaxOlderSnapshotsPerVisit = 256;

		// OnOlderSnapshot takes the snapshots of Settings.FillOlder, made before the Fill one; null: FillOlder is not called.
		// bSkipFill: only the older snapshots are made; Fill, OutPayload and the channel's last snapshot stay untouched, and the result is false.
		// OutDropped: set true when the result is false because the Fill called DropReplyFill (not for a stale struct or an empty Fill).
		bool TakeSnapshot(FStateChannelSet& Set, FName ChannelName, FStateChannel& Channel, FMTFStatePushPayload& OutPayload, const TFunctionRef<void(FMTFStatePushPayload&&)>* OnOlderSnapshot = nullptr, bool bSkipFill = false, bool* OutDropped = nullptr)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(MTF_StateChannelSnapshot);

			const UScriptStruct* Struct = Channel.Struct.Get();
			if (Struct == nullptr || !Channel.Fill)
			{
				return false;
			}

			const auto WritePayload = [&Set, ChannelName, &Channel, Struct](void* StateMemory, FMTFStatePushPayload& Payload)
			{
				Payload.Channel = ChannelName;
				Payload.Sequence = ++Set.LastSequences.FindOrAdd(ChannelName);
				Payload.WorkerFrame = static_cast<int64>(GFrameCounter);
				Payload.WorkerSeconds = FPlatformTime::Seconds();
				Payload.bUnversioned = CVarStatePushUnversioned.GetValueOnGameThread();
				Payload.SchemaHash = Channel.SchemaHash;

				FMemoryWriter Writer(Payload.Payload, false);
				FObjectAndNameAsStringProxyArchive Proxy(Writer, false);
				Proxy.SetUseUnversionedPropertySerialization(Payload.bUnversioned);
				const_cast<UScriptStruct*>(Struct)->SerializeItem(Proxy, StateMemory, nullptr);
			};

			FStructOnScope State(Struct);
			{
				TGuardValue<bool> TakingSnapshot(GetRegistry().bTakingSnapshot, true);
				const UE::MTF::Private::FScopedStateChannelFill FillGuard;
				const bool bFillOlder = (OnOlderSnapshot != nullptr) && Channel.Settings.FillOlder;
				if (bFillOlder)
				{
					// One state for all fills, so a channel with nothing older costs no allocation: FillOlder leaves it untouched when it returns false
					int32 OlderCount = 0;
					while (Channel.Settings.FillOlder(State.GetStructMemory()))
					{
						FMTFStatePushPayload OlderPayload;
						WritePayload(State.GetStructMemory(), OlderPayload);
						(*OnOlderSnapshot)(MoveTemp(OlderPayload));
						Struct->DestroyStruct(State.GetStructMemory());
						Struct->InitializeStruct(State.GetStructMemory());

						// Guards a FillOlder that never returns false; the rest goes on the next visit.
						++OlderCount;
						if (OlderCount >= MaxOlderSnapshotsPerVisit)
						{
							UE_LOGF(LogMTFE2EProc, Warning, "State channel %ls: FillOlder made %d snapshots in one visit, stopped; the rest follows on the next visit", *ChannelName.ToString(), OlderCount);
							// The visit cleared the marks before this snapshot: mark again, or a dirty-only channel never sends the rest.
							Channel.DirtyFlag->bDirty = true;
							Channel.DirtyFlag->bImportant = true;
							break;
						}
					}
				}
				if (bSkipFill)
				{
					return false;
				}
				GetRegistry().bDropReplyFill = false;
				Channel.Fill(State.GetStructMemory());
			}

			// A dropped reply fill takes no sequence number and leaves the channel's last snapshot untouched.
			if (GetRegistry().bDropReplyFill)
			{
				GetRegistry().bDropReplyFill = false;
				if (OutDropped != nullptr)
				{
					*OutDropped = true;
				}
				return false;
			}

			WritePayload(State.GetStructMemory(), OutPayload);

			Channel.bHasSnapshot = true;
			Channel.LastSnapshotSeconds = OutPayload.WorkerSeconds;
			Channel.LastSnapshotFrame = OutPayload.WorkerFrame;
			return true;
		}

		// A snapshot in an op reply delivers the current state: clears the dirty mark and delays the stream's keep-alive. The frame push schedule is unchanged.
		// bOlderOnly (ReplyOlderSnapshotsOnly): only the older payloads are made; the dirty mark stays and no payload comes back, so the end-of-frame push still carries the current state.
		bool TakeReplySnapshot(FStateChannelSet& Set, FName ChannelName, FStateChannel& Channel, double NowSeconds, FMTFStatePushPayload& OutPayload, TFunctionRef<void(FMTFStatePushPayload&&)> OnOlderSnapshot, bool bOlderOnly = false)
		{
			bool bWroteOlder = false;
			const auto OnOlderWrittenLambda = [&bWroteOlder, &OnOlderSnapshot](FMTFStatePushPayload&& OlderPayload)
			{
				bWroteOlder = true;
				OnOlderSnapshot(MoveTemp(OlderPayload));
			};
			const TFunctionRef<void(FMTFStatePushPayload&&)> OnOlderWritten(OnOlderWrittenLambda);

			if (bOlderOnly)
			{
				{
					TGuardValue<bool> TakingReplySnapshot(GetRegistry().bTakingReplySnapshot, true);
					TakeSnapshot(Set, ChannelName, Channel, OutPayload, &OnOlderWritten, true);
				}
				if (bWroteOlder)
				{
					FindOrAddStream(Set, Channel.Target).Clock.NoteSent(NowSeconds);
				}
				return false;
			}

			// Cleared before Fill like the push path, so a mark made during the snapshot stays for the next frame.
			// Acquire, like the push path: the Fill below sees what the marking thread wrote before its mark.
			const bool bWasFromAnyThread = Channel.DirtyFlag->bDirtyFromAnyThread.exchange(false, std::memory_order_acquire);
			const bool bWasDirty = Channel.DirtyFlag->bDirty;
			const bool bWasImportant = Channel.DirtyFlag->bImportant;
			Channel.DirtyFlag->bDirty = false;
			Channel.DirtyFlag->bImportant = false;

			bool bTaken = false;
			bool bDropped = false;
			{
				TGuardValue<bool> TakingReplySnapshot(GetRegistry().bTakingReplySnapshot, true);
				bTaken = TakeSnapshot(Set, ChannelName, Channel, OutPayload, &OnOlderWritten, false, &bDropped);
			}
			if (!bTaken)
			{
				if (bDropped)
				{
					// Nothing was delivered (DropReplyFill): the marks stay for the end-of-frame push.
					Channel.DirtyFlag->bDirty = Channel.DirtyFlag->bDirty || bWasDirty || bWasFromAnyThread;
					Channel.DirtyFlag->bImportant = Channel.DirtyFlag->bImportant || bWasImportant;
				}
				if (bWroteOlder)
				{
					FindOrAddStream(Set, Channel.Target).Clock.NoteSent(NowSeconds);
				}
				return false;
			}

			FindOrAddStream(Set, Channel.Target).Clock.NoteSent(NowSeconds);
			return true;
		}

		// Runs for every channel every frame: flags, counters and one null check (the hook), nothing else. No Fill, no allocation, no name lookups.
		EMTFStateChannelSendDecision DecideChannelPush(const FStateChannel& Channel, const FFrameParams& Params, double IntervalSeconds, double NowSeconds)
		{
			// A mark from another thread joins the game-thread flag here. The relaxed load keeps the usual case (no mark) free of a read-modify-write.
			FMTFStateChannelDirtyFlag& DirtyFlag = *Channel.DirtyFlag;
			if (DirtyFlag.bDirtyFromAnyThread.load(std::memory_order_relaxed) && DirtyFlag.bDirtyFromAnyThread.exchange(false, std::memory_order_acquire))
			{
				DirtyFlag.bDirty = true;
			}

			if (!Channel.bHasSnapshot)
			{
				return EMTFStateChannelSendDecision::Send;
			}

			if (Channel.Settings.ShouldSend)
			{
				FMTFStateChannelSendContext Context;
				Context.bDirty = DirtyFlag.bDirty;
				Context.bImportantDirty = DirtyFlag.bImportant;
				Context.bIntervalDue = Channel.Clock.IsPushDue(false, false, false, IntervalSeconds, NowSeconds);
				Context.SecondsSinceLastSend = NowSeconds - Channel.LastSnapshotSeconds;
				Context.FramesSinceLastSend = static_cast<int32>(Params.WorkerFrame - Channel.LastSnapshotFrame);
				Context.WorkerFrame = Params.WorkerFrame;

				const EMTFStateChannelSendDecision Decision = Channel.Settings.ShouldSend(Context);
				if (Decision != EMTFStateChannelSendDecision::Send)
				{
					return Decision;
				}

				// Send stays under the global floor; SendImportant does not.
				const bool bFloorDue = Channel.FloorClock.IsPushDue(false, false, false, Params.FloorIntervalSeconds, NowSeconds);
				return bFloorDue ? EMTFStateChannelSendDecision::Send : EMTFStateChannelSendDecision::Skip;
			}

			const bool bDirtyTracked = Channel.Settings.bPushOnlyWhenDirty && Params.bDirtyOnly;
			const bool bPushDue = Channel.Clock.IsPushDue(bDirtyTracked, DirtyFlag.bDirty, DirtyFlag.bImportant, IntervalSeconds, NowSeconds);
			return bPushDue ? EMTFStateChannelSendDecision::Send : EMTFStateChannelSendDecision::Skip;
		}

		// Snapshots every channel whose push is due and calls OnSnapshot(Name, Channel, Payload&&) for each, then OnKeepAlive(Set, Stream) for every stream
		// that sent nothing for the keep-alive time. Shared by every sink, so the rate, dirty and keep-alive rules exist once.
		template <typename TOnSnapshot, typename TOnKeepAlive>
		void VisitDueChannels(FStateChannelSet& Set, double NowSeconds, const FFrameParams& Params, TOnSnapshot&& OnSnapshot, TOnKeepAlive&& OnKeepAlive)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(MTF_StatePushDecide);

			// Fill and ShouldSend must not set or clear channels (documented), so the map is iterated without a copy of its keys.
			for (TPair<FName, FStateChannel>& Pair : Set.Channels)
			{
				FStateChannel& Channel = Pair.Value;
				const double IntervalSeconds = FMath::Max(Channel.ChannelIntervalSeconds, Params.FloorIntervalSeconds);
				const EMTFStateChannelSendDecision Decision = DecideChannelPush(Channel, Params, IntervalSeconds, NowSeconds);
				if (Decision == EMTFStateChannelSendDecision::Skip)
				{
					continue;
				}

				// Cleared before Fill runs, so a MarkDirty during Fill or later in the frame is never lost.
				FMTFStateChannelDirtyFlag& DirtyFlag = *Channel.DirtyFlag;
				DirtyFlag.bDirty = false;
				DirtyFlag.bImportant = false;

				const auto SendOlder = [&OnSnapshot, &Pair, &Channel](FMTFStatePushPayload&& OlderPayload)
				{
					OnSnapshot(Pair.Key, Channel, MoveTemp(OlderPayload));
				};
				const TFunctionRef<void(FMTFStatePushPayload&&)> OnOlderSnapshot(SendOlder);

				FMTFStatePushPayload Payload;
				if (!TakeSnapshot(Set, Pair.Key, Channel, Payload, &OnOlderSnapshot))
				{
					continue;
				}

				Channel.Clock.NoteFramePush(IntervalSeconds, NowSeconds);
				Channel.FloorClock.NoteFramePush(Params.FloorIntervalSeconds, NowSeconds);
				FindOrAddStream(Set, Channel.Target).Clock.NoteSent(NowSeconds);
				OnSnapshot(Pair.Key, Channel, MoveTemp(Payload));
			}

			for (FStatePushStream& Stream : Set.Streams)
			{
				if (Stream.Clock.IsKeepAliveDue(Params.KeepAliveSeconds, NowSeconds))
				{
					OnKeepAlive(Set, Stream);
				}
			}
		}

		// Tells the controller the stream is alive and which message it reached. Not reliable: the next one follows within the keep-alive time. Does not count as a message.
		void SendKeepAlive(FStateChannelSet& Set, FStatePushStream& Stream, double NowSeconds)
		{
			// Also when nothing is sent (no channel targets the stream, or its endpoint is gone), so such a stream costs no search every frame. No test: not visible to the controller.
			Stream.Clock.NoteSent(NowSeconds);

			for (const TPair<FName, FStateChannel>& Pair : Set.Channels)
			{
				if (Pair.Value.Target != Stream.Target)
				{
					continue;
				}

				const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint = Pair.Value.Endpoint.Pin();
				if (!Endpoint.IsValid())
				{
					return;
				}

				FMTFWorkerStatePush* Message = FMessageEndpoint::MakeMessage<FMTFWorkerStatePush>();
				Message->SessionGuid = Pair.Value.SessionGuid;
				Message->RoleTag = Pair.Value.RoleTag;
				Message->MessageSequence = Stream.LastMessageSequence;

				TArray<FMessageAddress> Recipients;
				Recipients.Add(Stream.Target);
				Endpoint->Send(Message, EMessageFlags::None, nullptr, Recipients, FTimespan::Zero(), FDateTime::MaxValue());
				return;
			}
		}

		void VisitLocalSets(FStateChannelRegistry& Registry);

		// Times one end-of-frame push visit over all its returns
		struct FEndFramePushTimer
		{
			FEndFramePushTimer()
				: StartSeconds(FPlatformTime::Seconds())
			{
			}

			~FEndFramePushTimer()
			{
				FStateChannelRegistry& Registry = GetRegistry();
				Registry.LastEndFramePushSeconds = FPlatformTime::Seconds() - StartSeconds;
				++Registry.EndFramePushCount;
			}

			const double StartSeconds;
		};

		void HandleEndFrame()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(MTF_StateChannelPush);
			const FEndFramePushTimer PushTimer;

			FStateChannelRegistry& Registry = GetRegistry();
			if (!Registry.LocalSets.IsEmpty())
			{
				VisitLocalSets(Registry);
			}

			FStateChannelSet& Set = Registry.WorkerSet;
			if (Set.Channels.IsEmpty())
			{
				return;
			}

			const double NowSeconds = FPlatformTime::Seconds();
			TArray<FMTFWorkerStatePush> Messages;
			TArray<FMessageAddress> MessageTargets;
			TArray<TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe>> MessageEndpoints;

			VisitDueChannels(Set, NowSeconds, ReadFrameParams(),
				[&Messages, &MessageTargets, &MessageEndpoints](FName, const FStateChannel& Channel, FMTFStatePushPayload&& Payload)
				{
					// The snapshot is already spent (sequence, dirty mark). Only at endpoint teardown, when no controller reads the channel any more.
					TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe> Endpoint = Channel.Endpoint.Pin();
					if (!Endpoint.IsValid())
					{
						return;
					}

					int32 MessageIndex = MessageTargets.IndexOfByKey(Channel.Target);
					if (MessageIndex == INDEX_NONE)
					{
						FMTFWorkerStatePush& Message = Messages.AddDefaulted_GetRef();
						Message.SessionGuid = Channel.SessionGuid;
						Message.RoleTag = Channel.RoleTag;
						MessageIndex = MessageTargets.Add(Channel.Target);
						MessageEndpoints.Add(Endpoint);
					}
					Messages[MessageIndex].States.Add(MoveTemp(Payload));
				},
				[NowSeconds](FStateChannelSet& KeepAliveSet, FStatePushStream& Stream)
				{
					SendKeepAlive(KeepAliveSet, Stream, NowSeconds);
				});

			for (int32 Index = 0; Index < Messages.Num(); ++Index)
			{
				FMTFWorkerStatePush& Message = Messages[Index];
				int64 Bytes = 0;
				for (const FMTFStatePushPayload& State : Message.States)
				{
					Bytes += State.Payload.Num();
				}
				GetWorkerOpStats().AddStatePushes(Message.States.Num(), Bytes);

				FStatePushStream& Stream = FindOrAddStream(Set, MessageTargets[Index]);
				Message.MessageSequence = ++Stream.LastMessageSequence;
				if (Stream.History.Num() >= MaxStateHistory)
				{
					Stream.History.RemoveAt(0, (Stream.History.Num() - MaxStateHistory) + 1, EAllowShrinking::No);
				}

#if !UE_BUILD_SHIPPING
				if (GetRegistry().DropMessagesForTest > 0)
				{
					--GetRegistry().DropMessagesForTest;
					Stream.History.Add(MoveTemp(Message));
					continue;
				}
#endif

				// The bus owns the wire message, so it takes the one copy; the message itself moves into the history.
				FMTFWorkerStatePush* WireMessage = FMessageEndpoint::MakeMessage<FMTFWorkerStatePush>();
				*WireMessage = Message;
				Stream.History.Add(MoveTemp(Message));

				TArray<FMessageAddress> Recipients;
				Recipients.Add(MessageTargets[Index]);
				// Reliable, and kept in Stream.History: a lost message would lose stream data (lines consumed at snapshot time) until the controller fetches it.
				MessageEndpoints[Index]->Send(WireMessage, EMessageFlags::Reliable, nullptr, Recipients, FTimespan::Zero(), FDateTime::MaxValue());
			}
		}

		void UpdateEndFrameHook(FStateChannelRegistry& Registry)
		{
			const bool bAnyChannels = !Registry.WorkerSet.Channels.IsEmpty() || !Registry.LocalSets.IsEmpty();
			SetWorkerEndFrameStep(EMTFWorkerEndFrameStep::StatePush, bAnyChannels ? &HandleEndFrame : nullptr);
		}
	}

	// The channels of one InProcess role and the states it "received": the role is both the worker and the controller, so snapshots go straight into per-channel buffers.
	struct FMTFLocalStateChannels
	{
		FStateChannelSet Set;
		TMap<FName, FMTFStatePushBuffer> Buffers;
		// Ops of this role running now (an op can call an op of the other role that calls this role again); the reply snapshot is taken when the outermost one returns.
		int32 OpDepth = 0;
		// The role's outermost running op: SkipReplySnapshot / ReplyOlderSnapshotsOnly set its reply flags.
		FMTFLocalOpScope* OutermostOpScope = nullptr;

		~FMTFLocalStateChannels()
		{
			FStateChannelRegistry& Registry = GetRegistry();
			Registry.LocalSets.RemoveSingleSwap(this);
			if (Registry.CurrentLocalOwner == this)
			{
				Registry.CurrentLocalOwner = nullptr;
			}
			UpdateEndFrameHook(Registry);
		}
	};

	struct FStateChannelHandleAccess
	{
		static void Set(FMTFStateChannelHandle& Handle, const TSharedPtr<FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe>& DirtyFlag)
		{
			Handle.DirtyFlag = DirtyFlag;
		}
	};

	FMTFStatePushOpScope::FMTFStatePushOpScope(const TSharedPtr<FMessageEndpoint, ESPMode::ThreadSafe>& InEndpoint, const FMessageAddress& InSender, const FGuid& InSessionGuid, FName InRoleTag)
		: Endpoint(InEndpoint)
		, Sender(InSender)
		, SessionGuid(InSessionGuid)
		, RoleTag(InRoleTag)
	{
		FStateChannelRegistry& Registry = GetRegistry();
		PreviousScope = Registry.CurrentOpScope;
		Registry.CurrentOpScope = this;
	}

	FMTFStatePushOpScope::~FMTFStatePushOpScope()
	{
		GetRegistry().CurrentOpScope = PreviousScope;
	}

	void FillStateChannelsForReply(const FMessageAddress& Sender, TArray<FMTFStatePushPayload>& OutStates, int64& OutAfterMessageSequence)
	{
		EnsureMetricsChannel();

		// Also for a reply without states: it then works as a keep-alive, so the controller learns of a last push message it missed, even after a reset removed all channels.
		OutAfterMessageSequence = GetLastStatePushMessageSequence(Sender);

		// The reply flags of the op this reply belongs to (a completing deferred reply's scope carries the parked op's flags).
		const FMTFStatePushOpScope* OpScope = GetRegistry().CurrentOpScope;
		const bool bSkipSnapshots = (OpScope != nullptr) && OpScope->bSkipReplySnapshot;
		const bool bOlderOnly = (OpScope != nullptr) && OpScope->bReplyOlderOnly;
		if (bSkipSnapshots)
		{
			return;
		}

		FStateChannelSet& Set = GetRegistry().WorkerSet;
		if (Set.Channels.IsEmpty())
		{
			return;
		}

		TArray<FName, TInlineAllocator<8>> ChannelNames;
		Set.Channels.GetKeys(ChannelNames);

		const double NowSeconds = FPlatformTime::Seconds();
		int64 Bytes = 0;
		const int32 FirstIndex = OutStates.Num();
		for (const FName ChannelName : ChannelNames)
		{
			FStateChannel* Channel = Set.Channels.Find(ChannelName);
			if (Channel == nullptr || !Channel->Settings.bAttachToReplies || Channel->Target != Sender)
			{
				continue;
			}

			FMTFStatePushPayload Payload;
			const bool bTaken = TakeReplySnapshot(Set, ChannelName, *Channel, NowSeconds, Payload, [&OutStates, &Bytes](FMTFStatePushPayload&& OlderPayload)
			{
				Bytes += OlderPayload.Payload.Num();
				OutStates.Add(MoveTemp(OlderPayload));
			}, bOlderOnly);
			if (bTaken)
			{
				Bytes += Payload.Payload.Num();
				OutStates.Add(MoveTemp(Payload));
			}
		}

		if (OutStates.Num() > FirstIndex)
		{
			GetWorkerOpStats().AddStatePushes(OutStates.Num() - FirstIndex, Bytes);
		}
	}

	TArray<FMTFWorkerStatePush> GetStatePushMessagesSince(int64 AfterMessageSequence)
	{
		TArray<FMTFWorkerStatePush> Result;
		const FStateChannelRegistry& Registry = GetRegistry();
		if (Registry.CurrentOpScope == nullptr)
		{
			return Result;
		}

		for (const FStatePushStream& Stream : Registry.WorkerSet.Streams)
		{
			if (Stream.Target != Registry.CurrentOpScope->Sender)
			{
				continue;
			}

			for (const FMTFWorkerStatePush& Message : Stream.History)
			{
				if (IsMessageSequenceNewer(Message.MessageSequence, AfterMessageSequence))
				{
					Result.Add(Message);
				}
			}
		}
		return Result;
	}

	void ResetWorkerStateChannels()
	{
		FStateChannelRegistry& Registry = GetRegistry();
		Registry.WorkerSet.Channels.Reset();

		// The streams stay, so MessageSequence keeps counting up: a recycled worker keeps its controller, whose tracker would drop restarted numbers as replays.
		for (FStatePushStream& Stream : Registry.WorkerSet.Streams)
		{
			Stream.History.Reset();
		}
		UpdateEndFrameHook(Registry);
		ResetWorkerMetrics();
	}
}

namespace UE::MTF
{
	bool SetStateChannel(FName Channel, const UScriptStruct* Struct, TFunction<void(void* OutState)> Fill, const FMTFStateChannelSettings& Settings, FMTFStateChannelHandle& OutHandle)
	{
		check(IsInGameThread());

		Private::FStateChannelHandleAccess::Set(OutHandle, nullptr);
		if (!IsStatePushEnabled() || Struct == nullptr || !Fill)
		{
			return false;
		}

		Private::FStateChannelRegistry& Registry = Private::GetRegistry();
		const Private::FMTFStatePushOpScope* OpScope = Registry.CurrentOpScope;
		Private::FMTFLocalStateChannels* Local = (OpScope == nullptr) ? Registry.CurrentLocalOwner : nullptr;
		if (Local != nullptr)
		{
			if (!Private::IsInProcessStatePushEnabled())
			{
				return false;
			}
		}
		else if (OpScope == nullptr || !OpScope->Endpoint.IsValid())
		{
			return false;
		}

		Private::FStateChannelSet& Set = (Local != nullptr) ? Local->Set : Registry.WorkerSet;
		Private::FStateChannel& NewChannel = Set.Channels.FindOrAdd(Channel);
		NewChannel.Struct = Struct;
		NewChannel.Fill = MoveTemp(Fill);
		NewChannel.Settings = Settings;
		if (Local != nullptr)
		{
			// The entry may be an old one of the same name: no wire, one stream (default Target).
			NewChannel.Endpoint.Reset();
			NewChannel.Target = FMessageAddress();
			NewChannel.SessionGuid = FGuid();
			NewChannel.RoleTag = NAME_None;
			Registry.LocalSets.AddUnique(Local);
		}
		else
		{
			NewChannel.Endpoint = OpScope->Endpoint;
			NewChannel.Target = OpScope->Sender;
			NewChannel.SessionGuid = OpScope->SessionGuid;
			NewChannel.RoleTag = OpScope->RoleTag;
		}
		NewChannel.Clock = FMTFStateChannelPushClock();
		NewChannel.FloorClock = FMTFStateChannelPushClock();
		NewChannel.DirtyFlag = MakeShared<FMTFStateChannelDirtyFlag, ESPMode::ThreadSafe>();
		NewChannel.SchemaHash = GetStateSchemaHash(Struct);
		NewChannel.ChannelIntervalSeconds = FMTFStateChannelPushClock::GetIntervalSeconds(Settings.MaxPushHz, 0.0);
		NewChannel.bHasSnapshot = false;
		Private::FStateChannelHandleAccess::Set(OutHandle, NewChannel.DirtyFlag);

		Private::UpdateEndFrameHook(Registry);

		if (Local == nullptr)
		{
			UE_LOGF(LogMTFE2EProc, Log, "Worker: state channel %ls set (struct %ls, max push %.1f Hz, dirty only %d, attach to replies %d, hook %d, older %d)", *Channel.ToString(), *Struct->GetName(), Settings.MaxPushHz, Settings.bPushOnlyWhenDirty ? 1 : 0, Settings.bAttachToReplies ? 1 : 0, Settings.ShouldSend ? 1 : 0, Settings.FillOlder ? 1 : 0);
		}
		return true;
	}

	void ClearStateChannel(FName Channel)
	{
		check(IsInGameThread());

		Private::FStateChannelRegistry& Registry = Private::GetRegistry();
		Private::FMTFLocalStateChannels* Local = (Registry.CurrentOpScope == nullptr) ? Registry.CurrentLocalOwner : nullptr;
		if (Local != nullptr)
		{
			Local->Set.Channels.Remove(Channel);
			if (Local->Set.Channels.IsEmpty())
			{
				Registry.LocalSets.RemoveSingleSwap(Local);
			}
		}
		else if (Registry.WorkerSet.Channels.Remove(Channel) > 0)
		{
			UE_LOGF(LogMTFE2EProc, Log, "Worker: state channel %ls cleared", *Channel.ToString());
		}
		Private::UpdateEndFrameHook(Registry);
	}

	bool IsStatePushEnabled()
	{
		return Private::CVarStatePush.GetValueOnAnyThread();
	}

	bool UnmarshalStatePayload(const UScriptStruct* Struct, const TArray<uint8>& Payload, void* OutState, bool bUnversioned)
	{
		if (Struct == nullptr || OutState == nullptr)
		{
			return false;
		}

		FMemoryReader Reader(Payload, false);
		FObjectAndNameAsStringProxyArchive Proxy(Reader, true);
		Proxy.SetUseUnversionedPropertySerialization(bUnversioned);
		const_cast<UScriptStruct*>(Struct)->SerializeItem(Proxy, OutState, nullptr);
		return !Reader.IsError();
	}
}

bool FMTFStatePushBuffer::Add(FMTFStatePushPayload&& State, double NowSeconds)
{
	if (State.Sequence <= LastDrainedSequence)
	{
		return false;
	}

	int32 InsertIndex = Pending.Num();
	while ((InsertIndex > 0) && (Pending[InsertIndex - 1].Sequence > State.Sequence))
	{
		--InsertIndex;
	}

	// Replayed cached replies and gap repair can deliver a sequence twice.
	const bool bDuplicate = (InsertIndex > 0) && (Pending[InsertIndex - 1].Sequence == State.Sequence);
	if (bDuplicate)
	{
		return false;
	}

	if (State.Sequence > LatestSequence)
	{
		LatestSequence = State.Sequence;
		LatestWorkerFrame = State.WorkerFrame;
	}
	LastReceiveSeconds = NowSeconds;
	Pending.Insert(MoveTemp(State), InsertIndex);
	return true;
}

int32 FMTFStatePushBuffer::Drain(TArray<FMTFStatePushPayload>& OutStates)
{
	const int32 DrainedCount = Pending.Num();
	OutStates.Reserve(OutStates.Num() + DrainedCount);
	for (FMTFStatePushPayload& State : Pending)
	{
		LastDrainedSequence = State.Sequence;
		OutStates.Add(MoveTemp(State));
	}
	Pending.Reset();
	return DrainedCount;
}

double FMTFStatePushBuffer::GetSecondsSinceReceive(double NowSeconds) const
{
	return (LatestSequence == 0) ? TNumericLimits<double>::Max() : (NowSeconds - FMath::Max(LastReceiveSeconds, LastRolePushSeconds));
}

namespace UE::MTF::Private
{
	namespace
	{
		uint32 HashStructSchema(const UStruct* Struct, TArray<const UStruct*>& Visiting, bool bIncludeStructName = true);

		// String CRCs, not FName hashes: FName hashes differ between processes. Lower case, because a cooked build can keep another casing of the same name than the editor does.
		uint32 HashName(const FString& Name)
		{
			return FCrc::StrCrc32(*Name.ToLower());
		}

		uint32 HashPropertySchema(const FProperty* Property, TArray<const UStruct*>& Visiting)
		{
			uint32 Hash = HashName(Property->GetName());
			Hash = HashCombine(Hash, HashName(Property->GetCPPType()));
			Hash = HashCombine(Hash, static_cast<uint32>(Property->ArrayDim));

			const UEnum* Enum = nullptr;
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				Hash = HashCombine(Hash, HashStructSchema(StructProperty->Struct, Visiting));
			}
			else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
			{
				Hash = HashCombine(Hash, HashPropertySchema(ArrayProperty->Inner, Visiting));
			}
			else if (const FSetProperty* SetProperty = CastField<FSetProperty>(Property))
			{
				Hash = HashCombine(Hash, HashPropertySchema(SetProperty->ElementProp, Visiting));
			}
			else if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
			{
				Hash = HashCombine(Hash, HashPropertySchema(MapProperty->KeyProp, Visiting));
				Hash = HashCombine(Hash, HashPropertySchema(MapProperty->ValueProp, Visiting));
			}
			else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				Enum = EnumProperty->GetEnum();
			}
			else if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
			{
				Enum = ByteProperty->Enum;
			}

			if (Enum != nullptr)
			{
				for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
				{
					Hash = HashCombine(Hash, HashName(Enum->GetNameStringByIndex(Index)));
					Hash = HashCombine(Hash, ::GetTypeHash(Enum->GetValueByIndex(Index)));
				}
			}
			return Hash;
		}

		uint32 HashStructSchema(const UStruct* Struct, TArray<const UStruct*>& Visiting, bool bIncludeStructName)
		{
			uint32 Hash = bIncludeStructName ? HashName(Struct->GetName()) : 0;
			if (Visiting.Contains(Struct))
			{
				return Hash;
			}

			Visiting.Push(Struct);
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				Hash = HashCombine(Hash, HashPropertySchema(*It, Visiting));
			}
			Visiting.Pop(EAllowShrinking::No);
			return Hash;
		}

		TSet<TPair<const UScriptStruct*, uint32>>& GetWarnedSchemaMismatches()
		{
			static TSet<TPair<const UScriptStruct*, uint32>> WarnedMismatches;
			return WarnedMismatches;
		}
	}
}

namespace UE::MTF
{
	uint32 GetStateSchemaHash(const UScriptStruct* Struct)
	{
		check(IsInGameThread());

		if (Struct == nullptr)
		{
			return 0;
		}

		static TMap<const UScriptStruct*, uint32> Cache;
		if (const uint32* Found = Cache.Find(Struct))
		{
			return *Found;
		}

		TArray<const UStruct*> Visiting;
		const uint32 Hash = Private::HashStructSchema(Struct, Visiting);
		Cache.Add(Struct, Hash);
		return Hash;
	}

	bool UnmarshalStatePayload(const UScriptStruct* Struct, const FMTFStatePushPayload& Snapshot, void* OutState)
	{
		if (Struct == nullptr)
		{
			return false;
		}

		// Tagged payloads match properties by name, so only values-only payloads need the same layout on both sides.
		if (Snapshot.bUnversioned)
		{
			const uint32 LocalHash = GetStateSchemaHash(Struct);
			if (Snapshot.SchemaHash != LocalHash)
			{
				bool bAlreadyWarned = false;
				Private::GetWarnedSchemaMismatches().Add(TPair<const UScriptStruct*, uint32>(Struct, Snapshot.SchemaHash), &bAlreadyWarned);
				UE_CLOGF(!bAlreadyWarned, LogMTFE2EProc, Warning, "Controller: dropped %ls state %lld: struct %ls layout differs from the worker's (schema hash %u here, %u from the worker). Rebuild so controller and workers match, or set MTF.E2E.StatePushUnversioned=0 on the workers.",
					*Snapshot.Channel.ToString(), Snapshot.Sequence, *Struct->GetName(), LocalHash, Snapshot.SchemaHash);
				return false;
			}
		}

		return UnmarshalStatePayload(Struct, Snapshot.Payload, OutState, Snapshot.bUnversioned);
	}
}

#if !UE_BUILD_SHIPPING
uint32 UE::MTF::GetStateSchemaNameHashForTest(const FString& Name)
{
	return Private::HashName(Name);
}

uint32 UE::MTF::GetStateSchemaHashIgnoringStructNameForTest(const UScriptStruct* Struct)
{
	TArray<const UStruct*> Visiting;
	return Private::HashStructSchema(Struct, Visiting, /*bIncludeStructName=*/false);
}

void UE::MTF::ResetStateSchemaWarningsForTest()
{
	Private::GetWarnedSchemaMismatches().Reset();
}
#endif

bool UE::MTF::SetStateChannel(FName Channel, const UScriptStruct* Struct, TFunction<void(void* OutState)> Fill, const FMTFStateChannelSettings& Settings)
{
	FMTFStateChannelHandle UnusedHandle;
	return SetStateChannel(Channel, Struct, MoveTemp(Fill), Settings, UnusedHandle);
}

double FMTFStateChannelPushClock::GetIntervalSeconds(double ChannelMaxPushHz, double FloorMaxPushHz)
{
	const bool bChannelCapped = ChannelMaxPushHz > 0.0;
	const bool bFloorCapped = FloorMaxPushHz > 0.0;
	if (!bChannelCapped && !bFloorCapped)
	{
		return 0.0;
	}

	const double LowerMaxPushHz = bChannelCapped && bFloorCapped ? FMath::Min(ChannelMaxPushHz, FloorMaxPushHz) : (bChannelCapped ? ChannelMaxPushHz : FloorMaxPushHz);
	return 1.0 / LowerMaxPushHz;
}

bool FMTFStateChannelPushClock::IsPushDue(bool bDirtyTracked, bool bDirty, bool bImportant, double IntervalSeconds, double NowSeconds) const
{
	const bool bIntervalElapsed = (IntervalSeconds <= 0.0) || (NowSeconds >= NextDueSeconds);
	if (!bDirtyTracked)
	{
		// An important mark pushes inside the interval also on a channel that is not dirty-tracked (or with MTF.E2E.StatePushDirtyOnly 0).
		return bIntervalElapsed || (bDirty && bImportant);
	}

	return bDirty && (bImportant || bIntervalElapsed);
}

void FMTFStateChannelPushClock::NoteFramePush(double IntervalSeconds, double NowSeconds)
{
	const bool bInsideInterval = NowSeconds < NextDueSeconds;
	if ((IntervalSeconds <= 0.0) || bInsideInterval)
	{
		return;
	}

	const bool bMoreThanOneIntervalBehind = (NowSeconds - NextDueSeconds) >= IntervalSeconds;
	NextDueSeconds = bMoreThanOneIntervalBehind ? (NowSeconds + IntervalSeconds) : (NextDueSeconds + IntervalSeconds);
}

void FMTFStatePushBuffer::NoteRolePush(double NowSeconds)
{
	LastRolePushSeconds = NowSeconds;
}

void UE::MTF::Private::ClearWorkerStateChannelsKeepMetrics()
{
	FStateChannelRegistry& Registry = GetRegistry();
	FStateChannelSet& Set = Registry.WorkerSet;
	for (TMap<FName, FStateChannel>::TIterator It(Set.Channels); It; ++It)
	{
		if (It.Key() != GetMetricsChannelName())
		{
			It.RemoveCurrent();
		}
	}

	// The streams stay, so MessageSequence keeps counting up; their history held the cleared channels' states.
	for (FStatePushStream& Stream : Set.Streams)
	{
		Stream.History.Reset();
	}

	UpdateEndFrameHook(Registry);
}

bool FMTFStatePushStreamTracker::NoteMessage(int64 MessageSequence)
{
	const bool bReplay = !UE::MTF::IsMessageSequenceNewer(MessageSequence, LastContiguousSequence) || ReceivedAhead.Contains(MessageSequence);
	if (bReplay)
	{
		return false;
	}

	if (UE::MTF::IsMessageSequenceNewer(MessageSequence, KnownLatestSequence))
	{
		KnownLatestSequence = MessageSequence;
	}

	int32 InsertIndex = ReceivedAhead.Num();
	while ((InsertIndex > 0) && UE::MTF::IsMessageSequenceNewer(ReceivedAhead[InsertIndex - 1], MessageSequence))
	{
		--InsertIndex;
	}
	ReceivedAhead.Insert(MessageSequence, InsertIndex);
	SkipMessagesOutOfWorkerHistory();

	// The next expected message and the ones that arrived ahead of it close the gap from the front.
	while (!ReceivedAhead.IsEmpty() && (ReceivedAhead[0] == (LastContiguousSequence + 1)))
	{
		LastContiguousSequence = ReceivedAhead[0];
		ReceivedAhead.RemoveAt(0, 1, EAllowShrinking::No);
	}

	if (!UE::MTF::IsMessageSequenceNewer(KnownLatestSequence, LastContiguousSequence))
	{
		GapSinceSeconds = 0.0;
	}
	return true;
}

void FMTFStatePushStreamTracker::NoteKeepAlive(int64 MessageSequence)
{
	if (UE::MTF::IsMessageSequenceNewer(MessageSequence, KnownLatestSequence))
	{
		KnownLatestSequence = MessageSequence;
		SkipMessagesOutOfWorkerHistory();
	}
}

FMTFStatePushStreamTracker::EGap FMTFStatePushStreamTracker::CheckGap(double NowSeconds)
{
	const bool bGapOpen = UE::MTF::IsMessageSequenceNewer(KnownLatestSequence, LastContiguousSequence);
	if (!bGapOpen && (OutOfHistoryMissingCount == 0))
	{
		GapSinceSeconds = 0.0;
		return EGap::None;
	}

	if (GapSinceSeconds <= 0.0)
	{
		GapSinceSeconds = NowSeconds;
	}

	// Messages already given up on are reported at once by the SkipGap that follows a stale gap.
	const bool bGapStale = ((NowSeconds - GapSinceSeconds) >= GapRepairSeconds) || (OutOfHistoryMissingCount > 0);
	return bGapStale ? EGap::Stale : EGap::Waiting;
}

int64 FMTFStatePushStreamTracker::SkipGap()
{
	const int64 MissingCount = FMath::Max<int64>((KnownLatestSequence - LastContiguousSequence) - ReceivedAhead.Num(), 0) + OutOfHistoryMissingCount;
	LastContiguousSequence = KnownLatestSequence;
	ReceivedAhead.Reset();
	GapSinceSeconds = 0.0;
	OutOfHistoryMissingCount = 0;
	return MissingCount;
}

#if !UE_BUILD_SHIPPING
void UE::MTF::DropNextStatePushMessagesForTest(int32 Count)
{
	Private::GetRegistry().DropMessagesForTest = Count;
}
#endif

bool FMTFStatePushStreamTracker::HoldReplyStates(int64 AfterMessageSequence, TArray<FMTFStatePushPayload>& InOutStates)
{
	if (!UE::MTF::IsMessageSequenceNewer(AfterMessageSequence, LastContiguousSequence))
	{
		return false;
	}

	NoteKeepAlive(AfterMessageSequence);
	FHeldReply& Held = HeldReplies.AddDefaulted_GetRef();
	Held.AfterMessageSequence = AfterMessageSequence;
	Held.States = MoveTemp(InOutStates);
	return true;
}

void FMTFStatePushStreamTracker::ReleaseReplyStates(TArray<FMTFStatePushPayload>& OutStates)
{
	for (int32 Index = 0; Index < HeldReplies.Num();)
	{
		FHeldReply& Held = HeldReplies[Index];
		if (UE::MTF::IsMessageSequenceNewer(Held.AfterMessageSequence, LastContiguousSequence))
		{
			++Index;
			continue;
		}

		OutStates.Append(MoveTemp(Held.States));
		HeldReplies.RemoveAt(Index);
	}
}

namespace UE::MTF::Private
{
	namespace
	{
		constexpr int32 WorkerEndFrameStepCount = static_cast<int32>(EMTFWorkerEndFrameStep::Count);
		FMTFWorkerEndFrameStepFn GWorkerEndFrameSteps[WorkerEndFrameStepCount] = {};
		FDelegateHandle GWorkerEndFrameHandle;

		void RunWorkerEndFrameSteps()
		{
			for (int32 StepIndex = 0; StepIndex < WorkerEndFrameStepCount; ++StepIndex)
			{
				// Read each time: an earlier step may have cleared a later one.
				if (GWorkerEndFrameSteps[StepIndex] != nullptr)
				{
					GWorkerEndFrameSteps[StepIndex]();
				}
			}
		}
	}

	void SetWorkerEndFrameStep(EMTFWorkerEndFrameStep Step, FMTFWorkerEndFrameStepFn Callback)
	{
		GWorkerEndFrameSteps[static_cast<int32>(Step)] = Callback;

		bool bAnyStep = false;
		for (int32 StepIndex = 0; StepIndex < WorkerEndFrameStepCount; ++StepIndex)
		{
			bAnyStep |= (GWorkerEndFrameSteps[StepIndex] != nullptr);
		}

		if (bAnyStep && !GWorkerEndFrameHandle.IsValid())
		{
			GWorkerEndFrameHandle = FCoreDelegates::OnEndFrame.AddStatic(&RunWorkerEndFrameSteps);
		}
		else if (!bAnyStep && GWorkerEndFrameHandle.IsValid())
		{
			FCoreDelegates::OnEndFrame.Remove(GWorkerEndFrameHandle);
			GWorkerEndFrameHandle.Reset();
		}
	}
}

int64 UE::MTF::Private::GetLastStatePushMessageSequence(const FMessageAddress& Sender)
{
	// Find, not FindOrAdd: a stream made here would have no channel and still be visited for keep-alives.
	const FStatePushStream* Stream = GetRegistry().WorkerSet.Streams.FindByPredicate([&Sender](const FStatePushStream& Candidate)
	{
		return Candidate.Target == Sender;
	});
	return (Stream != nullptr) ? Stream->LastMessageSequence : 0;
}

namespace UE::MTF::Private
{
	namespace
	{
		// An op handler is owned by its role, so the role is the object itself or its outer.
		FMTFLocalStateChannels* FindLocalStateChannels(UObject* Object)
		{
			for (int32 Level = 0; (Level < 2) && (Object != nullptr); ++Level, Object = Object->GetOuter())
			{
				if (UMTFServerRole_InProcess* Server = Cast<UMTFServerRole_InProcess>(Object))
				{
					return &Server->GetLocalStateChannels();
				}

				if (UMTFClientRole_InProcess* Client = Cast<UMTFClientRole_InProcess>(Object))
				{
					return &Client->GetLocalStateChannels();
				}
			}
			return nullptr;
		}

		// The role pushed something (states or a keep-alive): a clean channel is not read as stalled.
		void NoteLocalRolePush(FMTFLocalStateChannels& Local, double NowSeconds)
		{
			for (TPair<FName, FMTFStatePushBuffer>& Pair : Local.Buffers)
			{
				Pair.Value.NoteRolePush(NowSeconds);
			}
		}

		// The InProcess op reply: the channels that attach to replies get a snapshot into the role's buffers, no wire and no frame in between.
		// Replies do not count as push messages, like on a worker.
		void SnapshotLocalReplyChannels(FMTFLocalStateChannels& Local, bool bSkipSnapshots, bool bOlderOnly)
		{
			if (bSkipSnapshots)
			{
				return;
			}

			// Every op of the role passes here: the cheap check first.
			if (Local.Set.Channels.IsEmpty() || !IsInProcessStatePushEnabled())
			{
				return;
			}

			const double NowSeconds = FPlatformTime::Seconds();
			bool bAnySnapshot = false;
			for (TPair<FName, FStateChannel>& Pair : Local.Set.Channels)
			{
				FStateChannel& Channel = Pair.Value;
				if (!Channel.Settings.bAttachToReplies)
				{
					continue;
				}

				FMTFStatePushPayload Payload;
				const bool bTaken = TakeReplySnapshot(Local.Set, Pair.Key, Channel, NowSeconds, Payload, [&Local, &Pair, NowSeconds, &bAnySnapshot](FMTFStatePushPayload&& OlderPayload)
				{
					Local.Buffers.FindOrAdd(Pair.Key).Add(MoveTemp(OlderPayload), NowSeconds);
					bAnySnapshot = true;
				}, bOlderOnly);
				if (bTaken)
				{
					Local.Buffers.FindOrAdd(Pair.Key).Add(MoveTemp(Payload), NowSeconds);
					bAnySnapshot = true;
				}
			}

			if (bAnySnapshot)
			{
				NoteLocalRolePush(Local, NowSeconds);
			}
		}

		// The InProcess end-of-frame push: the same rules as a worker (VisitDueChannels), the sink is the role's buffers. One message per frame, numbered like a worker's.
		void VisitLocalSets(FStateChannelRegistry& Registry)
		{
			if (!IsInProcessStatePushEnabled())
			{
				return;
			}

			const FFrameParams Params = ReadFrameParams();
			if (Registry.LastLocalPushFrame == Params.WorkerFrame)
			{
				return;
			}
			Registry.LastLocalPushFrame = Params.WorkerFrame;

			const double NowSeconds = FPlatformTime::Seconds();
			for (FMTFLocalStateChannels* Local : Registry.LocalSets)
			{
				bool bSentStates = false;
				bool bSentKeepAlive = false;
				VisitDueChannels(Local->Set, NowSeconds, Params,
					[Local, NowSeconds, &bSentStates](FName ChannelName, const FStateChannel&, FMTFStatePushPayload&& Payload)
					{
						Local->Buffers.FindOrAdd(ChannelName).Add(MoveTemp(Payload), NowSeconds);
						bSentStates = true;
					},
					[NowSeconds, &bSentKeepAlive](FStateChannelSet&, FStatePushStream& Stream)
					{
						Stream.Clock.NoteSent(NowSeconds);
						bSentKeepAlive = true;
					});

				if (bSentStates)
				{
					++FindOrAddStream(Local->Set, FMessageAddress()).LastMessageSequence;
				}

				if (bSentStates || bSentKeepAlive)
				{
					NoteLocalRolePush(*Local, NowSeconds);
				}
			}
		}
	}

	FMTFLocalOpScope::FMTFLocalOpScope(UObject* RoleOrHandler)
	{
		FStateChannelRegistry& Registry = GetRegistry();
		if (Registry.CurrentOpScope != nullptr)
		{
			return;
		}

		Owner = FindLocalStateChannels(RoleOrHandler);
		if (Owner == nullptr)
		{
			return;
		}

		PreviousOwner = Registry.CurrentLocalOwner;
		Registry.CurrentLocalOwner = Owner;
		if (Owner->OpDepth == 0)
		{
			PreviousOutermostScope = Owner->OutermostOpScope;
			Owner->OutermostOpScope = this;
		}
		++Owner->OpDepth;
	}

	FMTFLocalOpScope::~FMTFLocalOpScope()
	{
		if (Owner == nullptr)
		{
			return;
		}

		FStateChannelRegistry& Registry = GetRegistry();
		Registry.CurrentLocalOwner = PreviousOwner;
		const bool bOutermostOp = (--Owner->OpDepth == 0);
		const bool bCanSnapshot = !Registry.bTakingSnapshot;
		if (Owner->OutermostOpScope == this)
		{
			Owner->OutermostOpScope = PreviousOutermostScope;
		}
		// Flags set inside a Fill (no snapshot here) end with this scope.
		if (bOutermostOp && bCanSnapshot)
		{
			SnapshotLocalReplyChannels(*Owner, bSkipReplySnapshot, bReplyOlderOnly);
		}
	}

	bool IsInProcessStatePushEnabled()
	{
		return UE::MTF::IsStatePushEnabled() && CVarInProcessStatePush.GetValueOnAnyThread();
	}

	TSharedPtr<FMTFLocalStateChannels> MakeLocalStateChannels()
	{
		return MakeShared<FMTFLocalStateChannels>();
	}

	void ClearLocalStateChannels(FMTFLocalStateChannels& Local)
	{
		FStateChannelRegistry& Registry = GetRegistry();
		Local.Set.Channels.Reset();
		Local.Buffers.Reset();
		Registry.LocalSets.RemoveSingleSwap(&Local);
		UpdateEndFrameHook(Registry);
	}

	int32 DrainLocalStatePushes(FMTFLocalStateChannels* Local, FName Channel, TArray<FMTFStatePushPayload>& OutStates)
	{
		FMTFStatePushBuffer* Buffer = (Local != nullptr) ? Local->Buffers.Find(Channel) : nullptr;
		return (Buffer != nullptr) ? Buffer->Drain(OutStates) : 0;
	}

	int64 GetLocalStatePushSequence(const FMTFLocalStateChannels* Local, FName Channel)
	{
		const FMTFStatePushBuffer* Buffer = (Local != nullptr) ? Local->Buffers.Find(Channel) : nullptr;
		return (Buffer != nullptr) ? Buffer->GetLatestSequence() : 0;
	}

	int64 GetLocalStatePushWorkerFrame(const FMTFLocalStateChannels* Local, FName Channel)
	{
		const FMTFStatePushBuffer* Buffer = (Local != nullptr) ? Local->Buffers.Find(Channel) : nullptr;
		return (Buffer != nullptr) ? Buffer->GetLatestWorkerFrame() : 0;
	}

	double GetSecondsSinceLocalStatePush(const FMTFLocalStateChannels* Local, FName Channel)
	{
		const FMTFStatePushBuffer* Buffer = (Local != nullptr) ? Local->Buffers.Find(Channel) : nullptr;
		return (Buffer != nullptr) ? Buffer->GetSecondsSinceReceive(FPlatformTime::Seconds()) : TNumericLimits<double>::Max();
	}

	void RunLocalStatePushFrameEnd()
	{
		FStateChannelRegistry& Registry = GetRegistry();
		if (Registry.LocalSets.IsEmpty() || Registry.bTakingSnapshot)
		{
			return;
		}

		const FEndFramePushTimer PushTimer;
		VisitLocalSets(Registry);
	}
}

void FMTFStatePushBuffer::ClearKeepSequenceFloor()
{
	const int64 SequenceFloor = FMath::Max(LastDrainedSequence, LatestSequence);
	*this = FMTFStatePushBuffer();
	LastDrainedSequence = SequenceFloor;
}

bool UE::MTF::Private::HasWorkerStateChannelsOtherThanMetrics()
{
	const TMap<FName, FStateChannel>& Channels = GetRegistry().WorkerSet.Channels;
	const int32 MetricsChannelCount = Channels.Contains(GetMetricsChannelName()) ? 1 : 0;
	return Channels.Num() > MetricsChannelCount;
}

#if !UE_BUILD_SHIPPING
void UE::MTF::ResetWorkerStateChannelsForTest()
{
	Private::ResetWorkerStateChannels();
}
#endif

UE::MTF::Private::FMTFLocalWaitScope::FMTFLocalWaitScope()
{
	FStateChannelRegistry& Registry = GetRegistry();
	Owner = Registry.CurrentLocalOwner;
	if (Owner == nullptr)
	{
		return;
	}

	OwnerOpDepth = Owner->OpDepth;
	Owner->OpDepth = 0;
	Registry.CurrentLocalOwner = nullptr;
}

UE::MTF::Private::FMTFLocalWaitScope::~FMTFLocalWaitScope()
{
	if (Owner == nullptr)
	{
		return;
	}

	Owner->OpDepth = OwnerOpDepth;
	GetRegistry().CurrentLocalOwner = Owner;
}

bool UE::MTF::Private::FMTFLocalWaitScope::RunAsWaitingOp(TFunctionRef<bool()> Predicate) const
{
	if (Owner == nullptr)
	{
		return Predicate();
	}

	// On a worker the predicate runs under the deferred op's scope: SetStateChannel works there, and an op it calls directly is nested.
	TGuardValue<FMTFLocalStateChannels*> OwnerGuard(GetRegistry().CurrentLocalOwner, Owner);
	TGuardValue<int32> DepthGuard(Owner->OpDepth, OwnerOpDepth);
	return Predicate();
}

void FMTFStatePushStreamTracker::SkipMessagesOutOfWorkerHistory()
{
	// The worker keeps only its last WorkerHistorySize messages: an older missing one can never be repaired, and waiting for it would grow ReceivedAhead and the held replies without bound.
	const bool bGapBeyondHistory = (KnownLatestSequence - LastContiguousSequence) > WorkerHistorySize;
	if (!bGapBeyondHistory)
	{
		return;
	}

	const int64 NewContiguousSequence = KnownLatestSequence - WorkerHistorySize;
	int32 ReceivedOutOfHistoryCount = 0;
	while ((ReceivedOutOfHistoryCount < ReceivedAhead.Num()) && !UE::MTF::IsMessageSequenceNewer(ReceivedAhead[ReceivedOutOfHistoryCount], NewContiguousSequence))
	{
		++ReceivedOutOfHistoryCount;
	}
	OutOfHistoryMissingCount += (NewContiguousSequence - LastContiguousSequence) - ReceivedOutOfHistoryCount;
	ReceivedAhead.RemoveAt(0, ReceivedOutOfHistoryCount, EAllowShrinking::No);
	LastContiguousSequence = NewContiguousSequence;

	while (!ReceivedAhead.IsEmpty() && (ReceivedAhead[0] == (LastContiguousSequence + 1)))
	{
		LastContiguousSequence = ReceivedAhead[0];
		ReceivedAhead.RemoveAt(0, 1, EAllowShrinking::No);
	}
}

double UE::MTF::GetLastEndFramePushSeconds(uint64& OutVisitIndex)
{
	const UE::MTF::Private::FStateChannelRegistry& Registry = UE::MTF::Private::GetRegistry();
	OutVisitIndex = Registry.EndFramePushCount;
	return Registry.LastEndFramePushSeconds;
}

bool UE::MTF::IsTakingReplySnapshot()
{
	return UE::MTF::Private::GetRegistry().bTakingReplySnapshot;
}

void UE::MTF::SkipReplySnapshot()
{
	UE::MTF::Private::SetCurrentOpReplyFlag(UE::MTF::Private::EMTFOpReplyFlag::SkipSnapshot);
}

void UE::MTF::ReplyOlderSnapshotsOnly()
{
	UE::MTF::Private::SetCurrentOpReplyFlag(UE::MTF::Private::EMTFOpReplyFlag::OlderOnly);
}

void UE::MTF::DropReplyFill()
{
	UE::MTF::Private::FStateChannelRegistry& Registry = UE::MTF::Private::GetRegistry();
	if (Registry.bTakingReplySnapshot)
	{
		Registry.bDropReplyFill = true;
	}
}

UE::MTF::Private::FMTFStatePushOpScope* UE::MTF::Private::GetCurrentStatePushOpScope()
{
	return GetRegistry().CurrentOpScope;
}

void UE::MTF::Private::SetCurrentOpReplyFlag(EMTFOpReplyFlag Flag)
{
	const bool bSkip = (Flag == EMTFOpReplyFlag::SkipSnapshot);
	FStateChannelRegistry& Registry = GetRegistry();
	// A Fill (or an op it calls) is not the op whose reply comes next: that reply's flags were already read, or an outer op of another role would take it.
	FMTFStatePushOpScope* OpScope = Registry.bTakingSnapshot ? nullptr : Registry.CurrentOpScope;
	if (OpScope != nullptr)
	{
		bool& OpFlag = bSkip ? OpScope->bSkipReplySnapshot : OpScope->bReplyOlderOnly;
		OpFlag = true;
		return;
	}

	const bool bInLocalOp = !Registry.bTakingSnapshot && (Registry.CurrentLocalOwner != nullptr);
	FMTFLocalOpScope* LocalScope = bInLocalOp ? Registry.CurrentLocalOwner->OutermostOpScope : nullptr;
	if (LocalScope != nullptr)
	{
		bool& LocalFlag = bSkip ? LocalScope->bSkipReplySnapshot : LocalScope->bReplyOlderOnly;
		LocalFlag = true;
		return;
	}

	// Not an ensure: MTF fails any test that trips one, and the ignored call harms no reply.
	UE_LOGF(LogMTFE2EProc, Warning, "%ls called outside an op: ignored, no op reply takes it", bSkip ? TEXT("SkipReplySnapshot") : TEXT("ReplyOlderSnapshotsOnly"));
}
