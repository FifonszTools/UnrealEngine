// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbToolset.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "IVerbParticipant.h"
#include "Misc/CoreMisc.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/ReferencerFinder.h"
#include "UObject/UObjectIterator.h"
#include "VerbBroadcastStats.h"
#include "VerbFilter.h"
#include "VerbMessages/VerbMessageBase.h"
#include "VerbSubsystem.h"
#include "VerbToolsetDelivery.h"
#include "VerbToolsetStructArgs.h"
#include "VerbToolsetWorld.h"
#include "VerbTraceRecorder.h"
#include "VerbUtils.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerbToolset)

namespace UE::VerbToolset::Private
{
	static bool MatchesFilter(const FString& Filter, const FString& Value)
	{
		return Filter.IsEmpty() || Value.Contains(Filter, ESearchCase::IgnoreCase);
	}

	/** Appends Sentence to Note, separated by a space. */
	static void AppendNote(FString& Note, const FString& Sentence)
	{
		if (!Sentence.IsEmpty())
		{
			Note = Note.IsEmpty() ? Sentence : FString::Printf(TEXT("%s %s"), *Note, *Sentence);
		}
	}

	static FString GetStructDoc(const UStruct* Struct)
	{
#if WITH_METADATA
		return Struct->GetMetaData(TEXT("ToolTip"));
#else
		return FString();
#endif
	}

	static FString GetPropertyDoc(const FProperty* Property)
	{
#if WITH_METADATA
		return Property->GetMetaData(TEXT("ToolTip"));
#else
		return FString();
#endif
	}

	/** A struct of a test module (/Script/<Module> with Module ending in "Tests") or declared in a header under a Tests folder. */
	static bool IsTestOnlyStruct(const UScriptStruct* Struct)
	{
		const FString PackageName = Struct->GetOutermost()->GetName();
		static const FString ScriptPrefix = TEXT("/Script/");
		if (PackageName.StartsWith(ScriptPrefix) && PackageName.EndsWith(TEXT("Tests"), ESearchCase::IgnoreCase))
		{
			return true;
		}
#if WITH_METADATA
		// UHT records the declaring header relative to its module, for example "Private/Tests/Foo.h".
		FString Header = Struct->GetMetaData(TEXT("ModuleRelativePath"));
		Header.ReplaceInline(TEXT("\\"), TEXT("/"));
		if (Header.StartsWith(TEXT("Tests/"), ESearchCase::IgnoreCase) || Header.Contains(TEXT("/Tests/"), ESearchCase::IgnoreCase))
		{
			return true;
		}
#endif
		return false;
	}
}

FVerbTraceResult UVerbToolset::GetRecentVerbs(UWorld* World, const FString& MessageTypeFilter, int32 MaxEntries)
{
	using namespace UE::VerbToolset;

	bool bStartedNow = false;
	FVerbTraceRecorder::StartForToolUse(&bStartedNow);

	FVerbTraceResult Result;
	MaxEntries = FMath::Clamp(MaxEntries, 1, 256);

	FString Note;
	UWorld* const ResolvedWorld = ResolvePlayWorld(World, Note);
	if (!ResolvedWorld)
	{
		Result.Note = Note;
		return Result;
	}
	Result.WorldInfo = MakeWorldInfo(ResolvedWorld);

	const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
	if (!Recorder)
	{
		Result.Note = TEXT("The verb recorder is not running (commandlet, or the VerbToolset module is shutting down).");
		return Result;
	}

	if (!IsPlayWorld(ResolvedWorld))
	{
		Result.Note = TEXT("Only PIE and Game worlds are recorded; start PIE and pass that world.");
		return Result;
	}

	// With recording off, a note that recording started would contradict it.
	const bool bRecordingOff = FVerbTraceRecorder::GetTraceCapacity() <= 0;
	const FString StartNote = bRecordingOff ? FString() : Recorder->DescribeRecordingStart(ResolvedWorld, bStartedNow);
	const FWorldTrace* Trace = Recorder->FindWorldTrace(ResolvedWorld);
	if (bRecordingOff)
	{
		Result.Note = TEXT("Recording is off (VerbToolset.TraceCapacity is 0).");
	}
	if (!Trace)
	{
		if (Result.Note.IsEmpty())
		{
			Result.Note = StartNote.IsEmpty() ? TEXT("No verb has been broadcast in this world since it started.") : TEXT("No verb has been recorded in this world.");
		}
		Private::AppendNote(Result.Note, StartNote);
		return Result;
	}

	Result.TotalRecorded = static_cast<int32>(FMath::Min<int64>(Trace->TotalRecorded, MAX_int32));

	int32 NumMatchingHeld = 0;
	for (int32 Index = 0; Index < Trace->Num(); ++Index)
	{
		const FRecordedBroadcast& Broadcast = Trace->GetNewest(Index);
		if (!Private::MatchesFilter(MessageTypeFilter, Broadcast.Entry.MessageType))
		{
			continue;
		}
		++NumMatchingHeld;
		if (Result.Entries.Num() < MaxEntries)
		{
			Result.Entries.Add(Broadcast.Entry);
		}
	}

	Result.bTruncated = Result.Entries.Num() < NumMatchingHeld || Trace->TotalRecorded > Trace->Num();
	if (Trace->TotalRecorded > Trace->Num())
	{
		// Appended, so the "recording is off" note set above is kept.
		const FString RingNote = FString::Printf(TEXT("The ring buffer holds the newest %d of %lld broadcasts in this world."), Trace->Num(), Trace->TotalRecorded);
		Result.Note = Result.Note.IsEmpty() ? RingNote : FString::Printf(TEXT("%s %s"), *Result.Note, *RingNote);
	}
	Private::AppendNote(Result.Note, StartNote);
	return Result;
}

FVerbVocabularyResult UVerbToolset::DescribeVerbVocabulary(const FString& NameFilter, bool bIncludeFields, int32 MaxTypes, bool bIncludeTestTypes)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbVocabularyResult Result;
	MaxTypes = FMath::Clamp(MaxTypes, 1, 1000);

	const UScriptStruct* MessageBase = FVerbMessageBase::StaticStruct();
	const UScriptStruct* FilterBase = FVerbFilter::StaticStruct();

	TArray<FVerbTypeInfo> Matched;
	for (TObjectIterator<UScriptStruct> It; It; ++It)
	{
		const UScriptStruct* Struct = *It;
		if (!Struct || Struct->HasAnyFlags(RF_ClassDefaultObject) || (Struct->StructFlags & STRUCT_NewerVersionExists) != 0)
		{
			continue;
		}

		const bool bIsMessage = Struct->IsChildOf(MessageBase);
		const bool bIsFilter = !bIsMessage && Struct->IsChildOf(FilterBase);
		if (!bIsMessage && !bIsFilter)
		{
			continue;
		}

		const FString Path = Struct->GetPathName();
		if (!Private::MatchesFilter(NameFilter, Path))
		{
			continue;
		}
		if (!bIncludeTestTypes && Private::IsTestOnlyStruct(Struct))
		{
			++Result.NumTestTypesExcluded;
			continue;
		}

		FVerbTypeInfo& Info = Matched.AddDefaulted_GetRef();
		Info.Name = Struct->GetName();
		Info.Path = Path;
		Info.Parent = Struct->GetSuperStruct() ? Struct->GetSuperStruct()->GetPathName() : FString();
		Info.Kind = bIsMessage ? TEXT("Message") : TEXT("Filter");
		Info.Doc = Private::GetStructDoc(Struct);

		if (bIncludeFields)
		{
			for (TFieldIterator<FProperty> PropIt(Struct, EFieldIterationFlags::IncludeSuper); PropIt; ++PropIt)
			{
				const FProperty* Property = *PropIt;
				FVerbFieldInfo& Field = Info.Fields.AddDefaulted_GetRef();
				Field.Name = Property->GetName();
				Field.CppType = Property->GetCPPType();
				Field.Doc = Private::GetPropertyDoc(Property);
				Field.bInherited = Property->GetOwnerStruct() != Struct;
			}
		}
	}

	Matched.Sort([](const FVerbTypeInfo& A, const FVerbTypeInfo& B)
	{
		if (A.Kind != B.Kind)
		{
			return A.Kind < B.Kind;
		}
		return A.Name < B.Name;
	});

	Result.TotalMatched = Matched.Num();
	Result.bTruncated = Matched.Num() > MaxTypes;
	if (Result.bTruncated)
	{
		Matched.SetNum(MaxTypes);
	}
	Result.Types = MoveTemp(Matched);
	return Result;
}

FVerbListenerListResult UVerbToolset::ListVerbListeners(UWorld* World, const FString& MessageTypeFilter, int32 MaxListeners, int32 MaxParticipantsPerListener)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbListenerListResult Result;
	MaxListeners = FMath::Clamp(MaxListeners, 1, 500);
	MaxParticipantsPerListener = FMath::Clamp(MaxParticipantsPerListener, 1, 64);

	FString Note;
	UWorld* const ResolvedWorld = ResolvePlayWorld(World, Note);
	if (!ResolvedWorld)
	{
		Result.Note = Note;
		return Result;
	}
	Result.WorldInfo = MakeWorldInfo(ResolvedWorld);

	const UVerbSubsystem* Subsystem = ResolvedWorld->GetSubsystem<UVerbSubsystem>();
	if (!Subsystem)
	{
		Result.Note = TEXT("This world has no verb subsystem.");
		return Result;
	}

	TArray<FVerbListenerInfo> Matched;
	for (const TPair<FVerbHandleKey, const TSharedStruct<FVerbListenerBase>>& Pair : Subsystem->GetListenerCacheForTooling().HandleToListenerMap)
	{
		const TSharedStruct<FVerbListenerBase>& SharedListener = Pair.Value;

		FVerbListenerInfo Info;
		Info.HandleName = Pair.Key.ToString();
		if (SharedListener.IsValid() && !SharedListener.Get().IsValid())
		{
			// The dispatch skips a listener that fails IsValid() (dead handle, unset filter or callback) and never touches its
			// filter: a weak filter view may point at freed memory then. Report its kind and state only.
			Info.ListenerKind = GetNameSafe(SharedListener.GetScriptStruct());
			Info.Description = Pair.Key.IsValid()
				? TEXT("(invalid listener: its filter or callback is unset; the dispatch skips it and its filter is not read)")
				: TEXT("(invalid listener: its handle is gone; the dispatch skips it and its filter is not read)");
		}
		else if (SharedListener.IsValid())
		{
			const FVerbListenerBase& Listener = SharedListener.Get();
			Info.ListenerKind = GetNameSafe(SharedListener.GetScriptStruct());
			if (const UScriptStruct* MessageType = Listener.GetListenedMessageType())
			{
				Info.MessageType = MessageType->GetPathName();
			}
			const FConstStructView Filter = Listener.GetListenedFilter();
			if (Filter.IsValid())
			{
				Info.FilterType = Filter.GetScriptStruct()->GetPathName();
				Info.FilterValue.InitializeAs(Filter.GetScriptStruct(), Filter.GetMemory());
			}
			Info.Description = Listener.ToString();

			const TSet<TObjectPtr<UObject>>& Participants = Listener.GetParticipants();
			Info.NumParticipants = Participants.Num();
			for (const TObjectPtr<UObject>& Participant : Participants)
			{
				if (Info.Participants.Num() >= MaxParticipantsPerListener)
				{
					break;
				}
				Info.Participants.Add(Participant ? Participant->GetPathName() : FString(TEXT("None")));
			}
			Info.bParticipantsTruncated = Info.Participants.Num() < Info.NumParticipants;
		}
		else
		{
			Info.ListenerKind = TEXT("(invalid)");
		}

		if (!MessageTypeFilter.IsEmpty()
			&& !Private::MatchesFilter(MessageTypeFilter, Info.MessageType)
			&& !Private::MatchesFilter(MessageTypeFilter, Info.FilterType)
			&& !Private::MatchesFilter(MessageTypeFilter, Info.ListenerKind))
		{
			continue;
		}

		Matched.Add(MoveTemp(Info));
	}

	Matched.Sort([](const FVerbListenerInfo& A, const FVerbListenerInfo& B)
	{
		return A.HandleName < B.HandleName;
	});

	Result.TotalListeners = Matched.Num();
	Result.bTruncated = Matched.Num() > MaxListeners;
	if (Result.bTruncated)
	{
		Matched.SetNum(MaxListeners);
	}
	Result.Listeners = MoveTemp(Matched);
	if (Result.Listeners.IsEmpty())
	{
		Result.Note = MessageTypeFilter.IsEmpty()
			? TEXT("No listener is registered in this world.")
			: TEXT("No registered listener matches the filter in this world.");
	}
	return Result;
}

// ------------------------------------------------------------------------------------------------
// Delivery, dry-run, send, resolve and stale-listener tools

namespace UE::VerbToolset::Private
{
	static FVerbListenerDeliveryInfo MakeDeliveryInfo(const FString& HandleName, const FString& Kind, const FString& MessageType, const FString& FilterType,
		const EVerbListenerPresence Presence, const FDeliveryCheck& Check)
	{
		FVerbListenerDeliveryInfo Info;
		Info.HandleName = HandleName;
		Info.ListenerKind = Kind;
		Info.MessageType = MessageType;
		Info.FilterType = FilterType;
		Info.Presence = Presence;
		Info.bListenerValid = Check.bListenerValid;
		Info.AuthorIsParticipant = Check.AuthorIsParticipant;
		Info.TypeMatch = Check.TypeMatch;
		Info.FilterPass = Check.FilterPass;
		Info.FilterDelta = Check.FilterDelta;
		Info.Verdict = Check.Verdict;
		Info.Reason = Check.Reason;
		return Info;
	}

	/** The author a broadcast from Object carries, as UVerbSubsystem::BroadcastVerbMessage redirects it (once). */
	static UObject* RedirectOnce(UObject* Object)
	{
		if (const IVerbParticipant* Participant = Cast<IVerbParticipant>(Object))
		{
			if (UObject* Redirected = Participant->GetVerbParticipant())
			{
				return Redirected;
			}
		}
		return Object;
	}

	static UWorld* FindServerPlayWorld()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (IsPlayWorld(World) && World->GetNetMode() != NM_Client && !World->bIsTearingDown)
			{
				return World;
			}
		}
		return nullptr;
	}
}

FVerbDeliveryExplanation UVerbToolset::ExplainVerbDelivery(int64 SequenceId, int32 MaxListeners)
{
	using namespace UE::VerbToolset;

	FVerbDeliveryExplanation Result;
	Result.SequenceId = SequenceId;
	MaxListeners = FMath::Clamp(MaxListeners, 1, 256);

	bool bStartedNow = false;
	const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::StartForToolUse(&bStartedNow);
	if (!Recorder || FVerbTraceRecorder::GetTraceCapacity() <= 0)
	{
		RaiseToolError(TEXT("The verb recorder is off (VerbToolset.TraceCapacity is 0, or this is a commandlet); nothing can be explained."));
		return Result;
	}

	const FWorldTrace* Trace = nullptr;
	const FRecordedBroadcast* Broadcast = Recorder->FindBySequenceId(SequenceId, &Trace);
	if (!Broadcast || !Trace)
	{
		int64 Oldest = 0;
		int64 Newest = 0;
		Recorder->GetHeldSequenceRange(Oldest, Newest);
		FString Error = Newest > 0
			? FString::Printf(TEXT("Broadcast %lld is not recorded (evicted, from a cleaned-up world, or never recorded). Held ids: %lld..%lld."), SequenceId, Oldest, Newest)
			: FString::Printf(TEXT("Broadcast %lld is not recorded; the recorder holds no broadcast. Use GetRecentVerbs to find ids."), SequenceId);
		Private::AppendNote(Error, Recorder->DescribeRecordingStart(nullptr, bStartedNow));
		RaiseToolError(Error);
		return Result;
	}

	UWorld* World = Trace->World.Get();
	if (!World || World->bIsTearingDown)
	{
		RaiseToolError(FString::Printf(TEXT("The world of broadcast %lld has been cleaned up."), SequenceId));
		return Result;
	}
	const UVerbSubsystem* Subsystem = World->GetSubsystem<UVerbSubsystem>();
	if (!Subsystem)
	{
		RaiseToolError(FString::Printf(TEXT("The world of broadcast %lld has no verb subsystem."), SequenceId));
		return Result;
	}

	const FVerbTraceEntry& Entry = Broadcast->Entry;
	Result.WorldInfo = MakeWorldInfo(World);
	Result.MessageType = Entry.MessageType;
	Result.ResolvedMessageType = Entry.ResolvedMessageType;
	Result.AuthorName = Entry.AuthorName;
	UObject* Author = Broadcast->Author.Get();
	Result.bAuthorAlive = Author != nullptr;
	Result.ParticipantKeyObject = GetPathNameSafe(Broadcast->AuthorKey.ResolveParticipant());
	Result.bNativeDispatch = Entry.bNativeDispatch;
	Result.bEventObjectDispatch = Entry.bEventObjectDispatch;
	Result.bGarbageCollectedSinceCapture = Recorder->GetGCEpoch() != Broadcast->GCEpoch;
	Result.RecordedNumDelivered = Entry.NumDelivered;
	Result.Source = Broadcast->bHasSnapshot ? TEXT("Snapshot") : TEXT("Reconstructed");

	const FVerbListenerCacheContainer& Cache = Subsystem->GetListenerCacheForTooling();

	// Handles in the bucket now.
	TArray<FVerbHandleKey> NowHandles;
	if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundBucket = Cache.ParticipantToListenersMap.Find(Broadcast->AuthorKey))
	{
		if (FoundBucket->IsValid())
		{
			for (const TSharedStruct<FVerbListenerBase>& Listener : **FoundBucket)
			{
				if (Listener.IsValid())
				{
					NowHandles.AddUnique(Listener.Get().GetHandleKey());
				}
			}
		}
	}

	FDeliveryInputs Inputs;
	Inputs.Author = Author;
	Inputs.AuthorObjectKey = Broadcast->AuthorObjectKey;
	Inputs.bNativeDispatch = Entry.bNativeDispatch;
	Inputs.ResolvedMessage = Broadcast->GetResolvedMessage();
	Inputs.bResolverNotRun = Entry.bHasResolver;
	Inputs.bEvaluateFilter = !Result.bGarbageCollectedSinceCapture;

	auto AddListener = [&Result, MaxListeners](FVerbListenerDeliveryInfo&& Info)
	{
		if (Result.Listeners.Num() >= MaxListeners)
		{
			Result.bTruncated = true;
			return;
		}
		Result.Listeners.Add(MoveTemp(Info));
	};

	// Listeners in the bucket at broadcast: snapshot verdicts if recorded, else reconstructed now.
	if (Broadcast->bHasSnapshot)
	{
		for (const FSnapshotVerdict& Snapshot : Broadcast->Snapshot)
		{
			const EVerbListenerPresence Presence = NowHandles.Contains(Snapshot.HandleKey) ? EVerbListenerPresence::AtBroadcastAndNow : EVerbListenerPresence::AtBroadcastOnly;
			if (Snapshot.Check.Verdict == EVerbDeliveryVerdict::Delivered)
			{
				++Result.PredictedNumDelivered;
			}
			AddListener(Private::MakeDeliveryInfo(Snapshot.HandleName, Snapshot.Kind, Snapshot.MessageType, Snapshot.FilterType, Presence, Snapshot.Check));
		}
	}
	else
	{
		for (const FVerbHandleKey& HandleKey : Broadcast->BucketHandles)
		{
			const TSharedStruct<FVerbListenerBase>* Listener = Cache.HandleToListenerMap.Find(HandleKey);
			FString Kind, MessageType, FilterType;
			if (Listener)
			{
				DescribeListener(*Listener, Kind, MessageType, FilterType);
			}
			const FDeliveryCheck Check = CheckDelivery(Listener, Inputs);
			if (Check.Verdict == EVerbDeliveryVerdict::Delivered)
			{
				++Result.PredictedNumDelivered;
			}
			const EVerbListenerPresence Presence = NowHandles.Contains(HandleKey) ? EVerbListenerPresence::AtBroadcastAndNow : EVerbListenerPresence::AtBroadcastOnly;
			AddListener(Private::MakeDeliveryInfo(HandleKey.ToString(), Kind, MessageType, FilterType, Presence, Check));
		}
	}

	// Listeners added to the bucket since: what would happen now.
	for (const FVerbHandleKey& HandleKey : NowHandles)
	{
		const bool bAtBroadcast = Broadcast->bHasSnapshot
			? Broadcast->Snapshot.ContainsByPredicate([&HandleKey](const FSnapshotVerdict& Snapshot) { return Snapshot.HandleKey == HandleKey; })
			: Broadcast->BucketHandles.Contains(HandleKey);
		if (bAtBroadcast)
		{
			continue;
		}
		const TSharedStruct<FVerbListenerBase>* Listener = Cache.HandleToListenerMap.Find(HandleKey);
		FString Kind, MessageType, FilterType;
		if (Listener)
		{
			DescribeListener(*Listener, Kind, MessageType, FilterType);
		}
		AddListener(Private::MakeDeliveryInfo(HandleKey.ToString(), Kind, MessageType, FilterType, EVerbListenerPresence::NowOnly, CheckDelivery(Listener, Inputs)));
	}

	Result.bNoListenerForAuthorKey = Entry.NumInBucketAtBroadcast == 0 && NowHandles.IsEmpty() && Result.Listeners.IsEmpty();
	if (Result.bNoListenerForAuthorKey)
	{
		Result.Notes.Add(FString::Printf(TEXT("No listener is registered for this author's participant key (%s): its bucket was empty at the broadcast and is empty now, so no listener could receive this broadcast. A listener hears an author only after the author (or the object it keys to) is added as a participant."),
			Result.ParticipantKeyObject.IsEmpty() ? *Entry.AuthorName : *Result.ParticipantKeyObject));
	}
	if (Entry.NumInBucketAtBroadcast > Broadcast->BucketHandles.Num())
	{
		Result.Notes.Add(FString::Printf(TEXT("The bucket held %d listeners at broadcast; only the first %d were recorded."), Entry.NumInBucketAtBroadcast, Broadcast->BucketHandles.Num()));
	}
	if (Entry.bHasResolver)
	{
		Result.Notes.Add(TEXT("The message has a resolver. The recorder never runs resolvers, so the message native listeners received is unknown: ResolvedMessageType is empty and native listeners are NotReproducible."));
	}
	if (!Broadcast->bHasSnapshot && Result.bGarbageCollectedSinceCapture)
	{
		Result.Notes.Add(TEXT("A garbage collection ran since the broadcast: filters were not re-evaluated. Set VerbToolset.ExplainAtBroadcast 1 before the broadcast to record verdicts."));
	}
	if (!Broadcast->bHasSnapshot)
	{
		Result.Notes.Add(TEXT("Reconstructed: filters were evaluated now, with their current values; a shared or weak filter may have changed since the broadcast."));
	}
	if (Entry.NumDelivered >= 0 && Result.PredictedNumDelivered != Entry.NumDelivered)
	{
		Result.Notes.Add(FString::Printf(TEXT("The dispatch delivered to %d listeners but this explanation marks %d Delivered (bridge listeners, changes since the broadcast, or callbacks that changed listeners mid-dispatch)."),
			Entry.NumDelivered, Result.PredictedNumDelivered));
	}
	if (!Result.bAuthorAlive)
	{
		Result.Notes.Add(TEXT("The author is gone; participants were matched by object identity."));
	}
	return Result;
}

FVerbFilterDryRunResult UVerbToolset::DryRunVerbFilter(const FInstancedStruct& Filter, const FInstancedStruct& Message, bool bExplainFields)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbFilterDryRunResult Result;
	if (!ValidateStructArgument(Filter, FVerbFilter::StaticStruct(), TEXT("Filter"), /*bAllowBase*/ true)
		|| !ValidateStructArgument(Message, FVerbMessageBase::StaticStruct(), TEXT("Message"), /*bAllowBase*/ true))
	{
		return Result;
	}

	// A message with a resolver carries its payload outside reflection, so a copy built from JSON holds
	// none, and resolving it can ensure. Refused as SendTestVerb refuses it.
	const TConstStructView<FVerbMessageBase> MessageView = MakeConstStructView<FVerbMessageBase>(Message.GetScriptStruct(), Message.GetMemory());
	if (MessageView.Get().WithVerbMessageResolver())
	{
		RaiseToolError(FString::Printf(TEXT("%s resolves into another message at broadcast; its payload cannot come from JSON. Dry-run the resolved message type instead."),
			*Message.GetScriptStruct()->GetName()));
		return Result;
	}

	Result.FilterType = Filter.GetScriptStruct()->GetPathName();
	Result.MessageType = Message.GetScriptStruct()->GetPathName();

	// Resolve as dispatch does. ResolveNative never reads the author, so any object serves.
	FVerbBroadcastContext Context(GetTransientPackage(), MessageView);
	const FVerbBroadcastContext::FNativeResolution& Resolution = Context.ResolveNative();
	Result.bReachesNativeFilters = Resolution.bCanDispatch && Resolution.DesiredMessageData.IsValid();
	if (!Result.bReachesNativeFilters)
	{
		Result.Note = TEXT("The message never reaches native filters: SupportNativeListeners is false. The filter was not evaluated.");
		return Result;
	}

	const TConstStructView<FVerbMessageBase> Resolved = Resolution.DesiredMessageData;
	Result.ResolvedMessageType = Resolved.GetScriptStruct()->GetPathName();

	auto EvaluateFilter = [](const FConstStructView FilterView, const TConstStructView<FVerbMessageBase>& MessageData)
	{
		return MakeConstStructView<FVerbFilter>(FilterView.GetScriptStruct(), FilterView.GetMemory()).Get().Evaluate(MessageData);
	};

	const FConstStructView FilterView(Filter);
	const FVerbFilter& FilterRef = MakeConstStructView<FVerbFilter>(FilterView.GetScriptStruct(), FilterView.GetMemory()).Get();
	Result.bPassed = EvaluateFilter(FilterView, Resolved);
	if (Result.bPassed)
	{
		Result.Delta = FilterRef.GetDelta(Resolved);
	}

	// Reflection does not record which virtuals a struct overrides, so the base default is detected by behaviour: a pass with
	// delta 1.0 that an empty base message also gets. Dispatch hands a filter listener every message type its participants
	// broadcast, so a filter must already accept a message of any type without asserting.
	FString DefaultNote;
	if (Result.bPassed && Result.Delta == 1.0)
	{
		const FVerbMessageBase ProbeMessage;
		const TConstStructView<FVerbMessageBase> ProbeView(ProbeMessage);
		Result.bMatchesBaseFilterDefault = FilterRef.Evaluate(ProbeView) && FilterRef.GetDelta(ProbeView) == 1.0;
		if (Result.bMatchesBaseFilterDefault)
		{
			DefaultNote = FString::Printf(TEXT("bMatchesBaseFilterDefault: %s passed this message and also an empty FVerbMessageBase, both with delta 1.0, which is FVerbFilter's default (pass everything). It probably does not implement Evaluate; its real matching, if any, runs elsewhere. bPassed does not show that the filter matches this message."),
				*Filter.GetScriptStruct()->GetName());
		}
	}

	if (bExplainFields)
	{
		AblateFields(FilterView, TEXT("Filter"), Result.bPassed,
			[&EvaluateFilter, &Resolved](const FConstStructView FilterCopy) { return EvaluateFilter(FilterCopy, Resolved); },
			Result.DecisiveFields);
		AblateFields(FConstStructView(Resolved.GetScriptStruct(), Resolved.GetMemory()), TEXT("Message"), Result.bPassed,
			[&EvaluateFilter, &FilterView](const FConstStructView MessageCopy)
			{
				return EvaluateFilter(FilterView, MakeConstStructView<FVerbMessageBase>(MessageCopy.GetScriptStruct(), MessageCopy.GetMemory()));
			},
			Result.DecisiveFields);
		Result.Note = TEXT("DecisiveFields is a counterfactual: each non-default top-level field was reset alone to its default and the filter re-run. bFlipsVerdict marks a field whose reset alone flips the verdict; a result that needs two fields changed together, or a field already at its default, is not detected. Message fields are those of the resolved message.");
	}
	if (!DefaultNote.IsEmpty())
	{
		Result.Note = Result.Note.IsEmpty() ? DefaultNote : FString::Printf(TEXT("%s %s"), *DefaultNote, *Result.Note);
	}
	return Result;
}

FVerbSendResult UVerbToolset::SendTestVerb(const FInstancedStruct& Message, UObject* Author, UWorld* World)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbSendResult Result;

	// Never from a commandlet.
	if (IsRunningCommandlet())
	{
		RaiseToolError(TEXT("SendTestVerb is refused in a commandlet."));
		return Result;
	}

	if (!Author)
	{
		RaiseToolError(TEXT("Author is required: pass the object path of a live object in the target world."));
		return Result;
	}

	// The world: explicit, else the author's; a mismatch is refused.
	UWorld* AuthorWorld = Author->GetWorld();
	UWorld* TargetWorld = World ? World : AuthorWorld;
	if (!TargetWorld)
	{
		RaiseToolError(FString::Printf(TEXT("Author %s has no world; pass an object that lives in a PIE world."), *Author->GetPathName()));
		return Result;
	}
	if (World && AuthorWorld != World)
	{
		RaiseToolError(FString::Printf(TEXT("Author %s is not in world %s (its world is %s)."), *Author->GetPathName(), *DescribeWorld(World), *DescribeWorld(AuthorWorld)));
		return Result;
	}

	// Only PIE and Game worlds: never the editor world.
	if (!IsPlayWorld(TargetWorld))
	{
		RaiseToolError(FString::Printf(TEXT("World %s is not a PIE or Game world; SendTestVerb only broadcasts in PIE or Game worlds."),
			*DescribeWorld(TargetWorld)));
		return Result;
	}

	// A running world.
	if (TargetWorld->bIsTearingDown || !TargetWorld->HasBegunPlay())
	{
		RaiseToolError(FString::Printf(TEXT("World %s is not playing (tearing down, or BeginPlay has not run)."), *DescribeWorld(TargetWorld)));
		return Result;
	}

	// Authority only: listeners register on the server.
	if (TargetWorld->GetNetMode() == NM_Client)
	{
		const UWorld* ServerWorld = Private::FindServerPlayWorld();
		RaiseToolError(FString::Printf(TEXT("World %s is a client world; verbs must be sent on the server. Use %s and an author in it."),
			*DescribeWorld(TargetWorld), ServerWorld ? *FString::Printf(TEXT("the server world %s, passed as World {\"refPath\": \"%s\"},"), *DescribeWorld(ServerWorld), *ServerWorld->GetPathName()) : TEXT("a server PIE world")));
		return Result;
	}

	// The author.
	if (!IsValid(Author) || Author->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		RaiseToolError(FString::Printf(TEXT("Author %s is destroyed, a class default object or an archetype."), *Author->GetPathName()));
		return Result;
	}

	// The message.
	if (!ValidateStructArgument(Message, FVerbMessageBase::StaticStruct(), TEXT("Message"), /*bAllowBase*/ false))
	{
		return Result;
	}
	const TConstStructView<FVerbMessageBase> MessageView = MakeConstStructView<FVerbMessageBase>(Message.GetScriptStruct(), Message.GetMemory());
	if (MessageView.Get().WithVerbMessageResolver())
	{
		RaiseToolError(FString::Printf(TEXT("%s resolves into another message at broadcast; its payload cannot come from JSON. Send the resolved message type instead."),
			*Message.GetScriptStruct()->GetName()));
		return Result;
	}

	// Not from inside a broadcast.
	const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
	if (Recorder && Recorder->GetBroadcastDepth() > 0)
	{
		RaiseToolError(TEXT("SendTestVerb is refused while a verb broadcast is dispatching."));
		return Result;
	}

	UVerbSubsystem* Subsystem = TargetWorld->GetSubsystem<UVerbSubsystem>();
	if (!Subsystem)
	{
		RaiseToolError(FString::Printf(TEXT("World %s has no verb subsystem."), *DescribeWorld(TargetWorld)));
		return Result;
	}

	UObject* ResolvedAuthor = Private::RedirectOnce(Author);
	Result.WorldInfo = MakeWorldInfo(TargetWorld);
	Result.ResolvedAuthor = GetPathNameSafe(ResolvedAuthor);
	if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundBucket =
		Subsystem->GetListenerCacheForTooling().ParticipantToListenersMap.Find(FVerbParticipantKey(ResolvedAuthor)))
	{
		Result.NumListenersInBucket = FoundBucket->IsValid() ? (*FoundBucket)->Num() : 0;
	}

	// Count this broadcast's deliveries: the outermost dispatched notification after ours is ours.
	int32 Depth = 0;
	int32 NumDelivered = -1;
	const FDelegateHandle BroadcastHandle = UE::Verb::Debug::OnVerbMessageBroadcast().AddLambda(
		[&Depth](const UVerbSubsystem&, TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&) { ++Depth; });
	const FDelegateHandle DispatchedHandle = UE::Verb::Debug::OnVerbMessageDispatched().AddLambda(
		[&Depth, &NumDelivered](const UVerbSubsystem&, TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, int32 InNumDelivered)
		{
			if (--Depth == 0)
			{
				NumDelivered = InNumDelivered;
			}
		});

	const int64 ExpectedSequenceId = Recorder ? Recorder->PeekNextSequenceId() : -1;
	UE_LOGF(LogVerbToolset, Display, "SendTestVerb: broadcasting %ls from %ls in world %ls.",
		*Message.GetScriptStruct()->GetPathName(), *Author->GetPathName(), *TargetWorld->GetPathName());
	Subsystem->BroadcastVerbMessage(Author, MessageView);

	UE::Verb::Debug::OnVerbMessageBroadcast().Remove(BroadcastHandle);
	UE::Verb::Debug::OnVerbMessageDispatched().Remove(DispatchedHandle);

	Result.NumDelivered = FMath::Max(0, NumDelivered);
	if (Recorder && Recorder->FindBySequenceId(ExpectedSequenceId))
	{
		Result.SequenceId = ExpectedSequenceId;
	}
	else
	{
		Result.Note = TEXT("The recorder did not record this broadcast (VerbToolset.TraceCapacity is 0), so it has no sequence id.");
	}
	return Result;
}

FVerbParticipantResolution UVerbToolset::ResolveVerbParticipant(UObject* Object, int32 MaxListeners)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbParticipantResolution Result;
	MaxListeners = FMath::Clamp(MaxListeners, 1, 500);
	if (!Object)
	{
		RaiseToolError(TEXT("Object is required: pass the object path of a live object."));
		return Result;
	}

	Result.ObjectPath = Object->GetPathName();
	Result.ObjectClass = GetNameSafe(Object->GetClass());

	UObject* Redirect = nullptr;
	if (const IVerbParticipant* Participant = Cast<IVerbParticipant>(Object))
	{
		Result.bImplementsVerbParticipant = true;
		Redirect = Participant->GetVerbParticipant();
		Result.RedirectTarget = GetPathNameSafe(Redirect);
	}

	// Broadcast (VerbSubsystem.cpp, BroadcastVerbMessage) and AddListenerParticipant apply the same single redirect.
	UObject* AsAuthor = Redirect ? Redirect : Object;
	Result.AsAuthor = AsAuthor->GetPathName();
	Result.AsParticipant = Result.AsAuthor;

	// Both then look the bucket up with FVerbParticipantKey(AsAuthor), which redirects again or standardizes.
	const FVerbParticipantKey Key(AsAuthor);
	UObject* KeyObject = Key.ResolveParticipant();
	Result.ParticipantKey = GetPathNameSafe(KeyObject);
	if (const IVerbParticipant* AuthorParticipant = Cast<IVerbParticipant>(AsAuthor))
	{
		Result.KeyRule = AuthorParticipant->GetVerbParticipant() ? TEXT("Redirect") : TEXT("Self (IVerbParticipant returned null, so standardization is skipped)");
	}
	else if (Cast<APlayerState>(AsAuthor))
	{
		Result.KeyRule = TEXT("PlayerState");
	}
	else if (KeyObject == AsAuthor || !KeyObject)
	{
		Result.KeyRule = TEXT("Self");
	}
	else if (Cast<AController>(AsAuthor))
	{
		Result.KeyRule = TEXT("PlayerState via Controller");
	}
	else if (Cast<APawn>(AsAuthor))
	{
		Result.KeyRule = TEXT("PlayerState via Pawn");
	}
	else
	{
		Result.KeyRule = TEXT("PlayerState via Outer");
	}
	Result.PlayerState = GetPathNameSafe(VerbUtils::GetPlayerStateFromObject(AsAuthor));
	Result.Controller = GetPathNameSafe(VerbUtils::GetControllerFromObject(AsAuthor));

	UWorld* World = Object->GetWorld();
	Result.WorldInfo = MakeWorldInfo(World);
	const UVerbSubsystem* Subsystem = World ? World->GetSubsystem<UVerbSubsystem>() : nullptr;
	if (!Subsystem)
	{
		Result.Notes.Add(TEXT("The object has no world with a verb subsystem: only the resolution is reported."));
		return Result;
	}

	if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundBucket = Subsystem->GetListenerCacheForTooling().ParticipantToListenersMap.Find(Key))
	{
		if (FoundBucket->IsValid())
		{
			for (const TSharedStruct<FVerbListenerBase>& Listener : **FoundBucket)
			{
				if (!Listener.IsValid())
				{
					continue;
				}
				if (Result.ExactListeners.Num() + Result.BucketOnlyListeners.Num() >= MaxListeners)
				{
					Result.bTruncated = true;
					break;
				}

				FVerbParticipantListenerRef Ref;
				Ref.HandleName = Listener.Get().GetHandleKey().ToString();
				DescribeListener(Listener, Ref.ListenerKind, Ref.MessageType, Ref.FilterType);

				const TSet<TObjectPtr<UObject>>& Participants = Listener.Get().GetParticipants();
				if (Participants.Contains(AsAuthor))
				{
					Ref.HeldParticipant = AsAuthor->GetPathName();
					Result.ExactListeners.Add(MoveTemp(Ref));
				}
				else
				{
					for (const TObjectPtr<UObject>& Held : Participants)
					{
						if (Held && FVerbParticipantKey(Held.Get()) == Key)
						{
							Ref.HeldParticipant = Held->GetPathName();
							break;
						}
					}
					Result.BucketOnlyListeners.Add(MoveTemp(Ref));
				}
			}
		}
	}

	Result.Notes.Add(TEXT("Participant conversion done by a bridge module is not reproduced; bridge listeners are listed by bucket only."));
	return Result;
}

FVerbStaleListenerResult UVerbToolset::FindStaleVerbListeners(UWorld* World, int32 MaxFindings, bool bFindHandleReferencers)
{
	using namespace UE::VerbToolset;

	FVerbTraceRecorder::StartForToolUse();

	FVerbStaleListenerResult Result;
	MaxFindings = FMath::Clamp(MaxFindings, 1, 1000);
	Result.CannotDecide = {
		TEXT("Whether a listener's owner is gone: every handle is outered to the verb subsystem, so the outer says nothing. An owner that dropped its handle shows as HandleDead after a garbage collection."),
		TEXT("What a callback captured (a raw this inside a TFunction, or a script closure)."),
		TEXT("Whether a listener with no participant is intentional (it may be waiting for one)."),
		TEXT("Bridge filter liveness beyond IsValid()."),
	};
	if (const IConsoleVariable* ValidationFrequency = IConsoleManager::Get().FindConsoleVariable(TEXT("VerbFramework.ValidationFrequency")))
	{
		Result.ValidationIntervalSeconds = ValidationFrequency->GetFloat();
	}

	FString Note;
	UWorld* const ResolvedWorld = ResolvePlayWorld(World, Note);
	if (!ResolvedWorld)
	{
		Result.Note = Note;
		return Result;
	}
	Result.WorldInfo = MakeWorldInfo(ResolvedWorld);
	const UVerbSubsystem* Subsystem = ResolvedWorld->GetSubsystem<UVerbSubsystem>();
	if (!Subsystem)
	{
		Result.Note = TEXT("This world has no verb subsystem.");
		return Result;
	}

	const FVerbListenerCacheContainer& Cache = Subsystem->GetListenerCacheForTooling();
	Result.NumListeners = Cache.HandleToListenerMap.Num();
	Result.NumBuckets = Cache.ParticipantToListenersMap.Num();

	// Returns the finding's index (INDEX_NONE when MaxFindings cut it); indices stay valid as Findings grows.
	auto AddFinding = [&Result, MaxFindings](const EVerbStaleKind Kind, const FString& HandleName, const FString& ListenerKind, const FString& Detail, const bool bTickerWillClean) -> int32
	{
		if (Result.Findings.Num() >= MaxFindings)
		{
			Result.bTruncated = true;
			return INDEX_NONE;
		}
		FVerbStaleFinding& Finding = Result.Findings.AddDefaulted_GetRef();
		Finding.Kind = Kind;
		Finding.HandleName = HandleName;
		Finding.ListenerKind = ListenerKind;
		Finding.Detail = Detail;
		Finding.bTickerWillClean = bTickerWillClean;
		return Result.Findings.Num() - 1;
	};

	int32 NumReferencerSearches = 0;
	for (const TPair<FVerbHandleKey, const TSharedStruct<FVerbListenerBase>>& Pair : Cache.HandleToListenerMap)
	{
		const FVerbHandleKey& HandleKey = Pair.Key;
		const TSharedStruct<FVerbListenerBase>& Listener = Pair.Value;
		FString Kind, MessageType, FilterType;
		DescribeListener(Listener, Kind, MessageType, FilterType);

		if (!HandleKey.IsValid())
		{
			AddFinding(EVerbStaleKind::HandleDead, FString(), Kind, TEXT("The handle object was garbage collected without unregistering; the validation ticker removes this listener."), true);
			continue;
		}

		const FString HandleName = HandleKey.ToString();
		TArray<int32> HandleFindings;
		if (!Listener.IsValid() || !Listener.Get().IsValid())
		{
			HandleFindings.Add(AddFinding(EVerbStaleKind::ListenerInvalid, HandleName, Kind, TEXT("The listener fails IsValid() (filter or callback unset); the validation ticker removes it."), true));
		}
		else
		{
			const FVerbListenerBase& Base = Listener.Get();
			const TSet<TObjectPtr<UObject>>& Participants = Base.GetParticipants();
			if (Participants.IsEmpty())
			{
				HandleFindings.Add(AddFinding(EVerbStaleKind::NoParticipants, HandleName, Kind, TEXT("No participant: the listener cannot fire until one is added. Idle, not necessarily stale."), false));
			}
			for (const TObjectPtr<UObject>& Participant : Participants)
			{
				UObject* Object = Participant.Get();
				if (!Object)
				{
					HandleFindings.Add(AddFinding(EVerbStaleKind::ParticipantNull, HandleName, Kind, TEXT("A participant slot is null (its object was garbage collected). Nothing removes it, and UnregisterListener skips it."), false));
					continue;
				}
				if (!IsValid(Object))
				{
					HandleFindings.Add(AddFinding(EVerbStaleKind::ParticipantGarbage, HandleName, Kind, FString::Printf(TEXT("Participant %s is destroyed (garbage). Nothing removes it."), *Object->GetPathName()), false));
					continue;
				}
				const UWorld* ParticipantWorld = Object->GetWorld();
				if (ParticipantWorld && ParticipantWorld != ResolvedWorld)
				{
					HandleFindings.Add(AddFinding(EVerbStaleKind::ParticipantOtherWorld, HandleName, Kind, FString::Printf(TEXT("Participant %s belongs to world %s."), *Object->GetPathName(), *DescribeWorld(ParticipantWorld)), false));
					continue;
				}

				const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundBucket = Cache.ParticipantToListenersMap.Find(FVerbParticipantKey(Object));
				if (!FoundBucket || !FoundBucket->IsValid() || !(*FoundBucket)->Contains(Listener))
				{
					HandleFindings.Add(AddFinding(EVerbStaleKind::BucketMissingListener, HandleName, Kind,
						FString::Printf(TEXT("Participant %s's bucket (%s) does not hold this listener: index drift (for example, possession changed after the participant was added) or an internal inconsistency. Broadcasts from it are not delivered."),
							*Object->GetPathName(), *GetPathNameSafe(FVerbParticipantKey(Object).ResolveParticipant())), false));
				}
			}
		}

		if (bFindHandleReferencers && NumReferencerSearches < 32)
		{
			HandleFindings.Remove(INDEX_NONE);
			if (!HandleFindings.IsEmpty())
			{
				++NumReferencerSearches;
				const TArray<UObject*> Referencees = { HandleKey.Resolve() };
				const TArray<UObject*> Referencers = FReferencerFinder::GetAllReferencers(Referencees, nullptr);
				for (const int32 FindingIndex : HandleFindings)
				{
					for (const UObject* Referencer : Referencers)
					{
						Result.Findings[FindingIndex].HandleReferencers.Add(GetPathNameSafe(Referencer));
					}
				}
			}
		}
	}

	for (const TPair<FVerbParticipantKey, TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>>& Pair : Cache.ParticipantToListenersMap)
	{
		const FString BucketName = Pair.Key.IsValid() ? GetPathNameSafe(Pair.Key.ResolveParticipant()) : FString(TEXT("(dead key)"));
		if (!Pair.Key.IsValid())
		{
			AddFinding(EVerbStaleKind::BucketKeyDead, FString(), FString(),
				FString::Printf(TEXT("A participant bucket's key object is gone; it still holds %d listener(s)."), Pair.Value.IsValid() ? Pair.Value->Num() : 0), false);
		}
		if (!Pair.Value.IsValid())
		{
			continue;
		}
		const TVerbListenerArray<TSharedStruct<FVerbListenerBase>>& Bucket = *Pair.Value;
		if (Bucket.IsEmpty() && !Bucket.IsLocked())
		{
			AddFinding(EVerbStaleKind::BucketEmpty, FString(), FString(), FString::Printf(TEXT("Bucket %s is empty."), *BucketName), false);
		}
		for (const TSharedStruct<FVerbListenerBase>& Listener : Bucket)
		{
			if (!Listener.IsValid())
			{
				continue;
			}
			const FVerbHandleKey& HandleKey = Listener.Get().GetHandleKey();
			const TSharedStruct<FVerbListenerBase>* Registered = Cache.HandleToListenerMap.Find(HandleKey);
			if (!Registered || !(*Registered == Listener))
			{
				FString Kind, MessageType, FilterType;
				DescribeListener(Listener, Kind, MessageType, FilterType);
				// ToString only for a listener the dispatch would still process; otherwise its filter view may point at freed memory.
				const FString ListenerText = Listener.Get().IsValid()
					? Listener.Get().ToString()
					: FString::Printf(TEXT("%s, invalid: %s"), *Kind, HandleKey.IsValid() ? TEXT("filter or callback unset") : TEXT("handle gone"));
				AddFinding(EVerbStaleKind::BucketOrphanListener, HandleKey.ToString(), Kind,
					FString::Printf(TEXT("Bucket %s holds a listener (%s) whose handle is not registered: it was unregistered but stayed in this bucket, and nothing removes it."),
						*BucketName, *ListenerText), false);
			}
		}
	}

	if (Result.Findings.IsEmpty())
	{
		Result.Note = TEXT("No stale or suspicious listener state found.");
	}
	return Result;
}

FVerbBroadcastStatsResult UVerbToolset::GetVerbBroadcastStats(UWorld* World, int32 MaxTypes, int32 MaxAuthors)
{
	using namespace UE::VerbToolset;

	bool bStartedNow = false;
	FVerbTraceRecorder::StartForToolUse(&bStartedNow);

	FVerbBroadcastStatsResult Result;
	MaxTypes = FMath::Clamp(MaxTypes, 1, 500);
	MaxAuthors = FMath::Clamp(MaxAuthors, 1, 200);

	FString Note;
	UWorld* const ResolvedWorld = ResolvePlayWorld(World, Note);
	if (!ResolvedWorld)
	{
		Result.Note = Note;
		return Result;
	}
	Result.WorldInfo = MakeWorldInfo(ResolvedWorld);
	Result.NowWorldTime = ResolvedWorld->GetTimeSeconds();

	const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
	if (!Recorder)
	{
		Result.Note = TEXT("The verb recorder is not running (commandlet, or the VerbToolset module is shutting down).");
		return Result;
	}
	Result.SequenceIdAtSnapshot = Recorder->PeekNextSequenceId() - 1;
	if (!FVerbBroadcastStats::IsEnabled())
	{
		Result.Note = TEXT("Broadcast statistics are off (VerbToolset.Stats is 0).");
	}
	else if (FVerbTraceRecorder::GetTraceCapacity() <= 0)
	{
		Result.Note = TEXT("Broadcast statistics are not counting: recording is off (VerbToolset.TraceCapacity is 0).");
	}

	const FString StartNote = Recorder->DescribeRecordingStart(ResolvedWorld, bStartedNow);
	const FWorldTrace* Trace = Recorder->FindWorldTrace(ResolvedWorld);
	if (!Trace || Trace->Stats.GetTotalBroadcasts() == 0)
	{
		if (Result.Note.IsEmpty())
		{
			if (!IsPlayWorld(ResolvedWorld))
			{
				Result.Note = TEXT("Only PIE and Game worlds are counted.");
			}
			else
			{
				Result.Note = StartNote.IsEmpty() ? TEXT("No verb has been broadcast in this world since it started.") : TEXT("No verb has been counted in this world.");
			}
		}
		Private::AppendNote(Result.Note, StartNote);
		return Result;
	}

	Trace->Stats.Fill(Result, Result.NowWorldTime, MaxTypes, MaxAuthors);
	Private::AppendNote(Result.Note, StartNote);
	return Result;
}
