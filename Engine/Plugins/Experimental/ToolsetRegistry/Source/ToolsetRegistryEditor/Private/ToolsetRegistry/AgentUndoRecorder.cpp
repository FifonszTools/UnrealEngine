// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistry/AgentUndoRecorder.h"

#include "BlueprintCompilationManager.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "EditorSupportDelegates.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Dom/JsonObject.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Guid.h"
#include "ToolsetRegistry/ToolAccessMode.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "ToolsetRegistry/UndoCaptureParticipant.h"
#include "UObject/Package.h"
#include "UObject/PackageReload.h"
#include "UObject/UObjectGlobals.h"

#include "AgentUndo/AgentCaptureTransaction.h"
#include "AgentUndo/AgentUndoRecords.h"
#include "AgentUndo/AgentUndoTransBuffer.h"
#include "ToolsetRegistryEditor/Module.h"

namespace UE::ToolsetRegistry
{
	namespace AgentUndoRecorder
	{
		static constexpr int32 DefaultMaxQueuedMb = 64;

		static SIZE_T GetConfiguredMaxQueuedBytes()
		{
			int32 MaxQueuedMb = -1;
			if (!GConfig
				|| !GConfig->GetInt(TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"),
					MaxQueuedMb, GEditorPerProjectIni)
				|| MaxQueuedMb < 0)
			{
				MaxQueuedMb = DefaultMaxQueuedMb;
			}
			return static_cast<SIZE_T>(MaxQueuedMb) * 1024 * 1024;
		}

		// Hand the assets a rollback touched to the undo capture participants, so editor
		// state they keep out of captures is rebuilt from what was restored.
		static void NotifyRolledBack(TConstArrayView<FAgentUndoRecordStore*> Stores)
		{
			UE::ToolsetRegistry::NotifyUndoCaptureRolledBack(
				FAgentUndoRecordStore::GetTouchedAssets(Stores));
		}

		// Report records dropped without restore, each named by where its object
		// is now, since it may have moved since the records were dropped.
		static void AppendUnrestoredReports(
			TConstArrayView<FAgentUnrestoredRecord> Unrestored,
			EAgentRecordRestoreOutcome Outcome,
			TArray<FAgentRecordRestoreReport>& OutReports)
		{
			for (const FAgentUnrestoredRecord& Record : Unrestored)
			{
				FAgentRecordRestoreReport& Report = OutReports.AddDefaulted_GetRef();
				const UObject* Object = Record.Object.Get();
				Report.ObjectPath = Object ? Object->GetPathName() : Record.ObjectPathWhenDropped;
				Report.Outcome = Outcome;
			}
		}

		// Point dropped records at the instances that replaced their objects, so a later
		// rollback names each object where it is rather than where the reinstancer moved the
		// old instance it is about to destroy.
		static int32 RemapReinstancedUnrestoredRecords(
			TArray<FAgentUnrestoredRecord>& Unrestored,
			const TMap<UObject*, UObject*>& OldToNewInstances)
		{
			int32 NumRemapped = 0;
			for (FAgentUnrestoredRecord& Record : Unrestored)
			{
				UObject* const OldInstance = Record.Object.Get(/*bEvenIfGarbage=*/true);
				UObject* const* NewInstance =
					OldInstance ? OldToNewInstances.Find(OldInstance) : nullptr;
				if (NewInstance && *NewInstance)
				{
					Record.Object = *NewInstance;
					++NumRemapped;
				}
			}
			return NumRemapped;
		}

		// A tool the registry annotates as only reading changes nothing an entry could undo.
		static bool ShouldRecordTool(const FString& ToolName)
		{
			FToolsetRegistry* Registry = FToolsetRegistry::Get();
			return !Registry || Registry->FindToolAccessMode(ToolName) != EToolAccessMode::Read;
		}

		// One call's recording. Holds the recorder weakly, so a host that outlives the editor's
		// recorder closes nothing.
		class FAgentUndoRecording final : public IToolCallRecording
		{
		public:
			FAgentUndoRecording(TWeakPtr<FAgentUndoRecorder> InRecorder, FString InToolCallId)
				: Recorder(MoveTemp(InRecorder))
				, ToolCallId(MoveTemp(InToolCallId))
			{
			}

			virtual ~FAgentUndoRecording() override
			{
				if (const TSharedPtr<FAgentUndoRecorder> PinnedRecorder = Recorder.Pin())
				{
					PinnedRecorder->DiscardToolCall(ToolCallId);
				}
			}

			virtual TWeakObjectPtr<UTransactor> GetCaptureBuffer() const override
			{
				if (const TSharedPtr<FAgentUndoRecorder> PinnedRecorder = Recorder.Pin())
				{
					return PinnedRecorder->GetCaptureBuffer(ToolCallId);
				}
				return nullptr;
			}

			virtual void Keep() override
			{
				if (const TSharedPtr<FAgentUndoRecorder> PinnedRecorder = Recorder.Pin())
				{
					PinnedRecorder->FinalizeToolCall(ToolCallId);
				}
				Recorder.Reset();
			}

			virtual void Discard() override
			{
				if (const TSharedPtr<FAgentUndoRecorder> PinnedRecorder = Recorder.Pin())
				{
					PinnedRecorder->DiscardToolCall(ToolCallId);
				}
				Recorder.Reset();
			}

		private:
			/** The recorder until the recording is kept or discarded. */
			TWeakPtr<FAgentUndoRecorder> Recorder;

			/** Id the recorder captures the call under. */
			FString ToolCallId;
		};
	}

	FAgentUndoRecorder::FAgentUndoRecorder()
		: MaxQueuedBytes(AgentUndoRecorder::GetConfiguredMaxQueuedBytes())
	{
		check(IsInGameThread());

		ObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(
			this, &FAgentUndoRecorder::HandleObjectsReinstanced);
		PreBeginPIEHandle = UE::Editor::PIE::OnPreBegin.AddRaw(
			this, &FAgentUndoRecorder::HandlePreBeginPIE);
		PrepareToCleanseHandle = FEditorSupportDelegates::PrepareToCleanseEditorObject.AddRaw(
			this, &FAgentUndoRecorder::HandlePrepareToCleanse);
		MapChangeHandle = FEditorDelegates::MapChange.AddRaw(
			this, &FAgentUndoRecorder::HandleMapChange);
		MapOpenedHandle = FEditorDelegates::OnMapOpened.AddRaw(
			this, &FAgentUndoRecorder::HandleMapOpened);
		PackageReloadedHandle = FCoreUObjectDelegates::OnPackageReloaded.AddRaw(
			this, &FAgentUndoRecorder::HandlePackageReloaded);
	}

	FAgentUndoRecorder::~FAgentUndoRecorder()
	{
		check(IsInGameThread());

		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReinstancedHandle);
		UE::Editor::PIE::OnPreBegin.Remove(PreBeginPIEHandle);
		FEditorSupportDelegates::PrepareToCleanseEditorObject.Remove(PrepareToCleanseHandle);
		FEditorDelegates::MapChange.Remove(MapChangeHandle);
		FEditorDelegates::OnMapOpened.Remove(MapOpenedHandle);
		FCoreUObjectDelegates::OnPackageReloaded.Remove(PackageReloadedHandle);

		// Owner teardown: DropAll must not call back into a client that may
		// itself be mid-destruction.
		EntriesChanged.Clear();

		DropAll(TEXT("agent undo recorder shutting down"));
	}

	TValueOrError<void, FString> FAgentUndoRecorder::BeginToolCall(
		const FString& ToolCallId,
		const FString& ConversationId,
		const FString& ToolCallName)
	{
		check(IsInGameThread());

		if (ToolCallId.IsEmpty())
		{
			return MakeError(FString(TEXT("A tool call id is required to capture")));
		}
		if (ToolCallCaptures.Contains(ToolCallId))
		{
			return MakeError(FString::Printf(
				TEXT("Tool call '%s' is already capturing"), *ToolCallId));
		}
		if (GIsTransacting)
		{
			return MakeError(FString(
				TEXT("Cannot capture while an undo or redo is being applied")));
		}
		if (IsEditorsOwnTransactionActive())
		{
			return MakeError(FString(
				TEXT("Cannot capture while another transaction is active")));
		}
		DiscardedToolCalls.Remove(ToolCallId);

		// Stale assets resolved by the tool would otherwise compile-on-load and
		// reinstance inside this call; drain that work first. Whichever buffer
		// is installed now takes the drained work, so a call beginning inside
		// another call's span drains into that call.
		FBlueprintCompilationManager::FlushCompilationQueueAndReinstance();

		TUniquePtr<FToolCallCapture> Capture = MakeUnique<FToolCallCapture>();
		Capture->ConversationId = ConversationId;
		Capture->ToolCallName = ToolCallName;

		// One buffer per call, so a creation can be attributed by which buffer
		// is installed and one call's edits cannot land in another's store. Its
		// engine-side records exist only to make Modify() fire; the rollback
		// records live in the store below.
		Capture->Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
		Capture->Store = MakeShared<FAgentUndoRecordStore>();

		// Wired before any span installs the buffer, so the first span's
		// transaction begins with the store already in place.
		Capture->Buffer->SetRecordStore(Capture->Store);
		Capture->Buffer->SetEditorBuffer(FindEditorsOwnBuffer());
		// The editor resets undo once what came before can no longer be undone, as when a Level Instance edit is entered.
		Capture->Buffer->SetOnReset([this, ToolCallId]
		{
			DropToolCallRecordsSoFar(ToolCallId);
		});
		Capture->Tracker = MakeUnique<FAgentCreatedObjectTracker>(Capture->Buffer.Get());

		ToolCallCaptures.Add(ToolCallId, MoveTemp(Capture));
		return MakeValue();
	}

	void FAgentUndoRecorder::FinalizeToolCall(const FString& ToolCallId)
	{
		check(IsInGameThread());
		DiscardedToolCalls.Remove(ToolCallId);
		const TUniquePtr<FToolCallCapture>* Capture = ToolCallCaptures.Find(ToolCallId);
		if (!Capture)
		{
			return;
		}

		const FString ConversationId = (*Capture)->ConversationId;
		const FString ToolCallName = (*Capture)->ToolCallName;
		TSharedPtr<FAgentUndoRecordStore> Store = CloseToolCall(ToolCallId);
		if (!Store)
		{
			return;
		}
		Store->DropUnchangedRecords(CollectHeldCaptures());
		if (Store->IsEmpty())
		{
			return;
		}
		TUniquePtr<FAgentUndoEntry> Entry = MakeUnique<FAgentUndoEntry>();
		Entry->ConversationId = ConversationId;
		Entry->ToolCallName = ToolCallName;
		Entry->Records = MoveTemp(Store);
		Entries.Add(MoveTemp(Entry));
		EnforceQueueBudget();
		NotifyEntriesChanged({ConversationId});
	}

	FAgentToolCallRollback FAgentUndoRecorder::AbortToolCall(const FString& ToolCallId)
	{
		check(IsInGameThread());
		FAgentToolCallRollback Rollback;
		FDiscardedToolCall DiscardedCall;
		if (DiscardedToolCalls.RemoveAndCopyValue(ToolCallId, DiscardedCall))
		{
			Rollback.CaptureDiscardedReason = MoveTemp(DiscardedCall.Reason);
			Rollback.bEditorResetDuringCall = DiscardedCall.bEditorResetDuringCall;
			AgentUndoRecorder::AppendUnrestoredReports(
				DiscardedCall.KeptByEditorReset,
				EAgentRecordRestoreOutcome::SkippedKeptByEditorReset,
				Rollback.Reports);
			AgentUndoRecorder::AppendUnrestoredReports(
				DiscardedCall.Discarded,
				EAgentRecordRestoreOutcome::SkippedCaptureDiscarded,
				Rollback.Reports);
			return Rollback;
		}

		const TUniquePtr<FToolCallCapture>* Capture = ToolCallCaptures.Find(ToolCallId);
		if (!Capture)
		{
			return Rollback;
		}
		Rollback.bEditorResetDuringCall = (*Capture)->bEditorResetDuringCall;
		AgentUndoRecorder::AppendUnrestoredReports(
			(*Capture)->KeptByEditorReset,
			EAgentRecordRestoreOutcome::SkippedKeptByEditorReset,
			Rollback.Reports);
		TSharedPtr<FAgentUndoRecordStore> Store = CloseToolCall(ToolCallId);
		if (!Store)
		{
			return Rollback;
		}
		const FAgentHeldCaptures HeldCaptures = CollectHeldCaptures();
		Store->DropUnchangedRecords(HeldCaptures);
		Store->BlockSupersededRestores(HeldCaptures);
		Rollback.Reports.Append(Store->RestoreAll());
		AgentUndoRecorder::NotifyRolledBack({Store.Get()});
		return Rollback;
	}

	void FAgentUndoRecorder::DiscardToolCall(const FString& ToolCallId)
	{
		check(IsInGameThread());
		DiscardedToolCalls.Remove(ToolCallId);
		const TUniquePtr<FToolCallCapture>* Capture = ToolCallCaptures.Find(ToolCallId);
		if (!Capture)
		{
			return;
		}
		UE_LOGF(LogToolsetRegistryEditor, Verbose,
			"Agent undo: discarding the capture for tool call '%ls'",
			*(*Capture)->ToolCallName);
		TSharedPtr<FAgentUndoRecordStore> Store = CloseToolCall(ToolCallId);
		if (Store)
		{
			BlockRestoresOverKeptWork(*Store);
		}
	}

	TUniquePtr<IToolCallRecording> FAgentUndoRecorder::BeginRecording(
		const FString& ConversationId,
		const FString& ToolName)
	{
		check(IsInGameThread());

		if (ConversationId.IsEmpty())
		{
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: tool call '%ls' names no conversation, so it runs without "
				"rollback support",
				*ToolName);
			return nullptr;
		}
		if (!AgentUndoRecorder::ShouldRecordTool(ToolName))
		{
			return nullptr;
		}

		// Unique across hosts and recorder lifetimes, so it never matches an id another host
		// passes to BeginToolCall, nor a discarded recording's id still held by its scope.
		FString ToolCallId = FString::Printf(TEXT("recording-%ls"),
			*FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower));
		const TValueOrError<void, FString> BeginResult =
			BeginToolCall(ToolCallId, ConversationId, ToolName);
		if (BeginResult.HasError())
		{
			// Recording must never block a tool; the call runs without rollback.
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: capture unavailable for tool call '%ls' (%ls); "
				"the call runs without rollback support",
				*ToolName, *BeginResult.GetError());
			return nullptr;
		}
		return MakeUnique<AgentUndoRecorder::FAgentUndoRecording>(AsWeak(), MoveTemp(ToolCallId));
	}

	void FAgentUndoRecorder::DiscardConversationToolCalls(const FString& ConversationId)
	{
		check(IsInGameThread());
		TArray<FString> ConversationToolCallIds;
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->ConversationId == ConversationId)
			{
				ConversationToolCallIds.Add(Pair.Key);
			}
		}
		for (const FString& ToolCallId : ConversationToolCallIds)
		{
			DiscardToolCall(ToolCallId);
		}
	}

	bool FAgentUndoRecorder::IsToolCallOpen(const FString& ToolCallId) const
	{
		check(IsInGameThread());
		return ToolCallCaptures.Contains(ToolCallId);
	}

	TWeakObjectPtr<UTransactor> FAgentUndoRecorder::GetCaptureBuffer(
		const FString& ToolCallId) const
	{
		check(IsInGameThread());
		const TUniquePtr<FToolCallCapture>* Capture = ToolCallCaptures.Find(ToolCallId);
		return Capture ? (*Capture)->Buffer.Get() : nullptr;
	}

	bool FAgentUndoRecorder::IsAnyToolCallOpen() const
	{
		check(IsInGameThread());
		return !ToolCallCaptures.IsEmpty();
	}

	bool FAgentUndoRecorder::IsConversationCapturing(const FString& ConversationId) const
	{
		check(IsInGameThread());
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->ConversationId == ConversationId)
			{
				return true;
			}
		}
		return false;
	}

	bool FAgentUndoRecorder::IsEditorsOwnTransactionActive() const
	{
		if (!GEditor || !GEditor->Trans || !GEditor->Trans->IsActive())
		{
			return false;
		}

		// A span of another call has its buffer installed, and that call's
		// transaction is no reason to refuse this one.
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (GEditor->Trans == Pair.Value->Buffer.Get())
			{
				return false;
			}
		}
		return true;
	}

	TOptional<TArray<FAgentRecordRestoreReport>> FAgentUndoRecorder::UndoLastEntry(
		const FString& ConversationId)
	{
		check(IsInGameThread());
		for (int32 EntryIndex = Entries.Num() - 1; EntryIndex >= 0; --EntryIndex)
		{
			if (Entries[EntryIndex]->ConversationId != ConversationId)
			{
				continue;
			}
			TUniquePtr<FAgentUndoEntry> Entry = MoveTemp(Entries[EntryIndex]);
			Entries.RemoveAt(EntryIndex);
			Entry->Records->BlockSupersededRestores(CollectHeldCaptures());
			TArray<FAgentRecordRestoreReport> Reports = Entry->Records->RestoreAll();
			AgentUndoRecorder::NotifyRolledBack({Entry->Records.Get()});
			NotifyEntriesChanged({ConversationId});
			return Reports;
		}
		return {};
	}

	TArray<FAgentRecordRestoreReport> FAgentUndoRecorder::UndoAllEntries(
		const FString& ConversationId)
	{
		check(IsInGameThread());
		TArray<TUniquePtr<FAgentUndoEntry>> UndoneEntries;
		for (int32 EntryIndex = Entries.Num() - 1; EntryIndex >= 0; --EntryIndex)
		{
			if (Entries[EntryIndex]->ConversationId == ConversationId)
			{
				UndoneEntries.Add(MoveTemp(Entries[EntryIndex]));
				Entries.RemoveAt(EntryIndex);
			}
		}
		if (UndoneEntries.IsEmpty())
		{
			return {};
		}

		// Taken out first, so what is left to outrank these records is only
		// other conversations' entries and the calls still capturing.
		const FAgentHeldCaptures HeldCaptures = CollectHeldCaptures();
		TArray<FAgentUndoRecordStore*> Stores;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : UndoneEntries)
		{
			Entry->Records->BlockSupersededRestores(HeldCaptures);
			Stores.Add(Entry->Records.Get());
		}
		TArray<FAgentRecordRestoreReport> Reports =
			FAgentUndoRecordStore::RestoreAllNewestFirst(Stores);
		AgentUndoRecorder::NotifyRolledBack(Stores);
		NotifyEntriesChanged({ConversationId});
		return Reports;
	}

	TSet<FString> FAgentUndoRecorder::GetTouchedPackageNames(const FString& ConversationId) const
	{
		TSet<FString> PackageNames;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			if (Entry->ConversationId == ConversationId)
			{
				PackageNames.Append(Entry->Records->GetTouchedPackageNames());
			}
		}
		return PackageNames;
	}

	TSet<FString> FAgentUndoRecorder::GetAllTouchedPackageNames() const
	{
		TSet<FString> PackageNames;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			PackageNames.Append(Entry->Records->GetTouchedPackageNames());
		}
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->Store)
			{
				PackageNames.Append(Pair.Value->Store->GetTouchedPackageNames());
			}
		}
		return PackageNames;
	}

	FOnAgentUndoEntriesChanged& FAgentUndoRecorder::OnEntriesChanged()
	{
		return EntriesChanged;
	}

	int32 FAgentUndoRecorder::GetEntryCount(const FString& ConversationId) const
	{
		int32 Count = 0;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			if (Entry->ConversationId == ConversationId)
			{
				++Count;
			}
		}
		return Count;
	}

	void FAgentUndoRecorder::DropConversation(const FString& ConversationId)
	{
		check(IsInGameThread());
		TArray<TUniquePtr<FAgentUndoEntry>> DroppedEntries;
		for (int32 EntryIndex = Entries.Num() - 1; EntryIndex >= 0; --EntryIndex)
		{
			if (Entries[EntryIndex]->ConversationId == ConversationId)
			{
				DroppedEntries.Add(MoveTemp(Entries[EntryIndex]));
				Entries.RemoveAt(EntryIndex);
			}
		}
		if (DroppedEntries.IsEmpty())
		{
			return;
		}
		for (const TUniquePtr<FAgentUndoEntry>& Entry : DroppedEntries)
		{
			BlockRestoresOverKeptWork(*Entry->Records);
		}
		NotifyEntriesChanged({ConversationId});
	}

	void FAgentUndoRecorder::ForgetPackages(const TSet<FString>& LongPackageNames)
	{
		check(IsInGameThread());
		TArray<TUniquePtr<FAgentUndoRecordStore>> KeptRecords;
		TArray<FString> AffectedConversations;
		for (int32 EntryIndex = Entries.Num() - 1; EntryIndex >= 0; --EntryIndex)
		{
			FAgentUndoEntry& Entry = *Entries[EntryIndex];
			TUniquePtr<FAgentUndoRecordStore> Extracted =
				Entry.Records->ExtractRecordsInPackages(LongPackageNames);
			if (Extracted->IsEmpty())
			{
				continue;
			}
			AffectedConversations.AddUnique(Entry.ConversationId);
			KeptRecords.Add(MoveTemp(Extracted));
			if (Entry.Records->IsEmpty())
			{
				Entries.RemoveAt(EntryIndex);
			}
		}
		// A capturing call's records of the packages predate the submit too, and
		// its creations have no record to extract until flushed.
		FlushCapturingCallsCreations();
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (!Pair.Value->Store)
			{
				continue;
			}
			TUniquePtr<FAgentUndoRecordStore> Extracted =
				Pair.Value->Store->ExtractRecordsInPackages(LongPackageNames);
			if (!Extracted->IsEmpty())
			{
				KeptRecords.Add(MoveTemp(Extracted));
			}
		}
		for (const TUniquePtr<FAgentUndoRecordStore>& Kept : KeptRecords)
		{
			BlockRestoresOverKeptWork(*Kept);
		}
		NotifyEntriesChanged(AffectedConversations);
	}

	void FAgentUndoRecorder::DropAll(const FString& Reason)
	{
		check(IsInGameThread());
		TArray<FString> CapturingIds;
		ToolCallCaptures.GetKeys(CapturingIds);
		for (const FString& CapturingId : CapturingIds)
		{
			// Never restore into a world that is changing underneath us.
			DiscardRunningCapture(CapturingId, Reason);
		}
		if (!Entries.IsEmpty())
		{
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: dropping %d queued entr%ls (%ls)",
				Entries.Num(), Entries.Num() == 1 ? TEXT("y") : TEXT("ies"), *Reason);
			TArray<FString> AffectedConversations;
			for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
			{
				AffectedConversations.AddUnique(Entry->ConversationId);
			}
			Entries.Reset();
			NotifyEntriesChanged(AffectedConversations);
		}
	}

	TSharedPtr<FAgentUndoRecordStore> FAgentUndoRecorder::DiscardRunningCapture(
		const FString& ToolCallId,
		const FString& Reason)
	{
		const TUniquePtr<FToolCallCapture>* Found = ToolCallCaptures.Find(ToolCallId);
		if (!Found)
		{
			return nullptr;
		}
		FToolCallCapture& Capture = **Found;
		UE_LOGF(LogToolsetRegistryEditor, Warning,
			"Agent undo: discarding the capture for tool call '%ls' (%ls); "
			"its changes can no longer be rolled back",
			*Capture.ToolCallName, *Reason);
		FDiscardedToolCall DiscardedCall;
		DiscardedCall.Reason = Reason;
		DiscardedCall.KeptByEditorReset = MoveTemp(Capture.KeptByEditorReset);
		DiscardedCall.bEditorResetDuringCall = Capture.bEditorResetDuringCall;
		TSharedPtr<FAgentUndoRecordStore> Store = CloseToolCall(ToolCallId);
		if (Store)
		{
			DiscardedCall.Discarded = Store->CollectUnrestoredRecords();
		}
		DiscardedToolCalls.Add(ToolCallId, MoveTemp(DiscardedCall));
		return Store;
	}

	TSharedPtr<FAgentUndoRecordStore> FAgentUndoRecorder::CloseToolCall(const FString& ToolCallId)
	{
		TUniquePtr<FToolCallCapture>* Found = ToolCallCaptures.Find(ToolCallId);
		if (!Found)
		{
			return nullptr;
		}
		TUniquePtr<FToolCallCapture> Capture = MoveTemp(*Found);
		ToolCallCaptures.Remove(ToolCallId);

		if (Capture->Tracker && Capture->Store)
		{
			Capture->Tracker->FlushTo(*Capture->Store);
		}
		Capture->Tracker.Reset();

		// Unwired rather than ended: the transaction belongs to whichever span
		// installed the buffer, and a span still running would otherwise go on
		// recording into a call that has finished.
		if (UAgentUndoTransBuffer* Buffer = Capture->Buffer.Get())
		{
			Buffer->SetRecordStore({});
			Buffer->SetOnReset(nullptr);
			if (GEditor && GEditor->Trans == Buffer)
			{
				// A span still has it installed, so its override ends the
				// transaction and drops the last reference. Until a collection
				// takes it, handles copied into tool call contexts still
				// resolve, and a later span can reinstall it and record into no
				// store.
				Capture->Buffer.Reset();
			}
			else
			{
				// Handles handed out by GetCaptureBuffer were copied into tool
				// call contexts, so a released buffer stops resolving here
				// rather than lingering until a collection. Any transaction
				// left on it is left too: Cancel acts on GUndo, and nothing
				// here can prove GUndo is this buffer's rather than whoever
				// displaced it.
				Capture->Buffer.Reset();
				Buffer->MarkAsGarbage();
			}
		}
		return MoveTemp(Capture->Store);
	}

	// TODO: a record blocked by these captures is never restored, so the edit
	// being rejected stays applied for good, whichever entry or capturing call
	// holds the later capture.
	FAgentHeldCaptures FAgentUndoRecorder::CollectHeldCaptures()
	{
		FAgentHeldCaptures HeldCaptures;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			Entry->Records->AppendHeldCaptures(HeldCaptures);
		}
		// A capturing call may still be editing objects the restore would touch,
		// so what it has taken so far counts as held.
		FlushCapturingCallsCreations();
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->Store)
			{
				Pair.Value->Store->AppendHeldCaptures(HeldCaptures);
			}
		}
		return HeldCaptures;
	}

	void FAgentUndoRecorder::BlockRestoresOverKeptWork(const FAgentUndoRecordStore& Kept)
	{
		FAgentHeldCaptures KeptCaptures;
		Kept.AppendHeldCaptures(KeptCaptures);
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			Entry->Records->BlockSupersededRestores(KeptCaptures);
		}
		// A capturing call's creations have no record to block until flushed,
		// and its later abort would otherwise destroy what the kept work edited.
		FlushCapturingCallsCreations();
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->Store)
			{
				Pair.Value->Store->BlockSupersededRestores(KeptCaptures);
			}
			// What the flush left tracked has no record to block yet.
			if (Pair.Value->Tracker)
			{
				Pair.Value->Tracker->ForgetObjectsHolding(KeptCaptures);
			}
		}
	}

	void FAgentUndoRecorder::FlushCapturingCallsCreations()
	{
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			const TUniquePtr<FToolCallCapture>& Capture = Pair.Value;
			// Flushing early is what closing would do, and the tracker keeps
			// only objects not yet transactional, so the flush at close sees
			// those and what came later.
			if (Capture->Tracker && Capture->Store)
			{
				Capture->Tracker->FlushTo(*Capture->Store);
			}
		}
	}

	void FAgentUndoRecorder::EnforceQueueBudget()
	{
		SIZE_T TotalBytes = 0;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			TotalBytes += Entry->Records->GetApproximateSizeBytes();
		}
		TArray<FString> AffectedConversations;
		// Never evict the newest entry: dropping the change just committed
		// would silently turn its reject into a no-op. The budget still bounds
		// steady state - an oversized entry is evicted by the next commit.
		while (TotalBytes > MaxQueuedBytes && Entries.Num() > 1)
		{
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: dropping the oldest entry ('%ls') to stay within the %llu MB budget",
				*Entries[0]->ToolCallName,
				static_cast<uint64>(MaxQueuedBytes / (1024 * 1024)));
			TUniquePtr<FAgentUndoEntry> Evicted = MoveTemp(Entries[0]);
			Entries.RemoveAt(0);
			TotalBytes -= Evicted->Records->GetApproximateSizeBytes();
			AffectedConversations.AddUnique(Evicted->ConversationId);
			// Eviction keeps the entry's changes for good, as DropConversation does.
			BlockRestoresOverKeptWork(*Evicted->Records);
		}
		if (TotalBytes > MaxQueuedBytes && !Entries.IsEmpty())
		{
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: the newest entry ('%ls', %llu bytes) alone exceeds the %llu MB "
				"budget; keeping it so the tool call can still be rejected",
				*Entries.Last()->ToolCallName,
				static_cast<uint64>(Entries.Last()->Records->GetApproximateSizeBytes()),
				static_cast<uint64>(MaxQueuedBytes / (1024 * 1024)));
		}
		NotifyEntriesChanged(AffectedConversations);
	}

	void FAgentUndoRecorder::DropHoldersOfObjectsWithin(const UObject& Outer, const FString& Reason)
	{
		check(IsInGameThread());

		// A creation still waiting in a tracker is invisible to its store's check.
		FlushCapturingCallsCreations();
		TArray<FString> HoldingCallIds;
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			if (Pair.Value->Store && Pair.Value->Store->HoldsAnyObjectWithin(Outer))
			{
				HoldingCallIds.Add(Pair.Key);
			}
		}
		for (const FString& CallId : HoldingCallIds)
		{
			const TSharedPtr<FAgentUndoRecordStore> Store = DiscardRunningCapture(CallId, Reason);
			if (Store)
			{
				BlockRestoresOverKeptWork(*Store);
			}
		}

		TArray<TUniquePtr<FAgentUndoEntry>> DroppedEntries;
		for (int32 EntryIndex = Entries.Num() - 1; EntryIndex >= 0; --EntryIndex)
		{
			if (Entries[EntryIndex]->Records->HoldsAnyObjectWithin(Outer))
			{
				DroppedEntries.Add(MoveTemp(Entries[EntryIndex]));
				Entries.RemoveAt(EntryIndex);
			}
		}
		if (DroppedEntries.IsEmpty())
		{
			return;
		}
		UE_LOGF(LogToolsetRegistryEditor, Log,
			"Agent undo: dropping %d queued entr%ls (%ls)",
			DroppedEntries.Num(), DroppedEntries.Num() == 1 ? TEXT("y") : TEXT("ies"), *Reason);
		TArray<FString> AffectedConversations;
		for (const TUniquePtr<FAgentUndoEntry>& Entry : DroppedEntries)
		{
			BlockRestoresOverKeptWork(*Entry->Records);
			AffectedConversations.AddUnique(Entry->ConversationId);
		}
		NotifyEntriesChanged(AffectedConversations);
	}

	UTransactor* FAgentUndoRecorder::FindEditorsOwnBuffer() const
	{
		if (!GEditor)
		{
			return nullptr;
		}
		if (const UAgentUndoTransBuffer* InstalledCallBuffer =
			Cast<UAgentUndoTransBuffer>(GEditor->Trans))
		{
			return InstalledCallBuffer->GetEditorBuffer();
		}
		return GEditor->Trans;
	}

	void FAgentUndoRecorder::DropToolCallRecordsSoFar(const FString& ToolCallId)
	{
		check(IsInGameThread());
		const TUniquePtr<FToolCallCapture>* Found = ToolCallCaptures.Find(ToolCallId);
		if (!Found || !(*Found)->Store)
		{
			return;
		}
		FToolCallCapture& Capture = **Found;
		// A reset inside a span cancels the span's transaction, so nothing the
		// span modifies from here on reaches the store.
		if (GEditor && GEditor->Trans == Capture.Buffer.Get())
		{
			Capture.bEditorResetDuringCall = true;
		}
		if (Capture.Tracker)
		{
			Capture.Tracker->FlushTo(*Capture.Store);
			// Made before the reset, so kept like the rest even if it becomes
			// transactional later.
			Capture.Tracker->ForgetTrackedObjects();
		}
		if (Capture.Store->IsEmpty())
		{
			return;
		}
		UE_LOGF(LogToolsetRegistryEditor, Warning, "Agent undo: the editor reset undo during tool call '%ls', so its changes so far can no longer be rolled back", *Capture.ToolCallName);
		BlockRestoresOverKeptWork(*Capture.Store);
		Capture.KeptByEditorReset.Append(Capture.Store->CollectUnrestoredRecords());
		Capture.Store->Reset();
	}

	void FAgentUndoRecorder::NotifyEntriesChanged(const TArray<FString>& ConversationIds)
	{
		if (!ConversationIds.IsEmpty())
		{
			EntriesChanged.Broadcast(ConversationIds);
		}
	}

	void FAgentUndoRecorder::HandleObjectsReinstanced(
		const TMap<UObject*, UObject*>& OldToNewInstances)
	{
		// Mirrors UTransBuffer::OnObjectsReinstanced: skip loading-thread
		// callbacks; loaded objects cannot be in a live capture.
		if (!IsInGameThread() || OldToNewInstances.IsEmpty())
		{
			return;
		}

		int32 NumRemapped = 0;
		for (const TPair<FString, TUniquePtr<FToolCallCapture>>& Pair : ToolCallCaptures)
		{
			const TUniquePtr<FToolCallCapture>& Capture = Pair.Value;
			if (Capture->Store)
			{
				NumRemapped += Capture->Store->RemapReinstancedObjects(OldToNewInstances);
			}
			if (Capture->Tracker)
			{
				Capture->Tracker->HandleObjectsReinstanced(OldToNewInstances);
			}
			NumRemapped += AgentUndoRecorder::RemapReinstancedUnrestoredRecords(
				Capture->KeptByEditorReset, OldToNewInstances);
		}
		for (TPair<FString, FDiscardedToolCall>& Pair : DiscardedToolCalls)
		{
			NumRemapped += AgentUndoRecorder::RemapReinstancedUnrestoredRecords(
				Pair.Value.KeptByEditorReset, OldToNewInstances);
			NumRemapped += AgentUndoRecorder::RemapReinstancedUnrestoredRecords(
				Pair.Value.Discarded, OldToNewInstances);
		}
		for (const TUniquePtr<FAgentUndoEntry>& Entry : Entries)
		{
			NumRemapped += Entry->Records->RemapReinstancedObjects(OldToNewInstances);
		}
		if (NumRemapped > 0)
		{
			UE_LOGF(LogToolsetRegistryEditor, Verbose,
				"Agent undo: remapped %d record(s) to reinstanced objects", NumRemapped);
		}
	}

	void FAgentUndoRecorder::HandlePreBeginPIE(const bool bIsSimulating)
	{
		DropAll(TEXT("PIE is starting"));
	}

	void FAgentUndoRecorder::HandlePrepareToCleanse(UObject* Object)
	{
		// Broadcast before the old world is destroyed and garbage collected, so
		// the records must let go of it here: MapChange fires only after the new
		// map has loaded, past the engine's world-leak check.
		if (Object && Object->IsA<UWorld>())
		{
			DropAll(TEXT("the editor is cleansing the outgoing world"));
		}
		// Removing a single sublevel, as committing a Level Instance edit does,
		// leaves the edited world in place, but the world in the level's own
		// package goes through the same leak check, so whatever keeps anything
		// inside it alive has to let go.
		else if (const ULevel* Level = Cast<ULevel>(Object))
		{
			if (const UWorld* LevelWorld = Level->GetTypedOuter<UWorld>())
			{
				DropHoldersOfObjectsWithin(
					*LevelWorld, TEXT("the editor is removing a sublevel they hold objects in"));
			}
		}
	}

	void FAgentUndoRecorder::HandleMapChange(uint32 MapChangeFlags)
	{
		DropAll(TEXT("the map is changing"));
	}

	void FAgentUndoRecorder::HandleMapOpened(const FString& Filename, bool bAsTemplate)
	{
		DropAll(TEXT("a map was opened"));
	}

	void FAgentUndoRecorder::HandlePackageReloaded(
		EPackageReloadPhase Phase, FPackageReloadedEvent* Event)
	{
		if (Phase == EPackageReloadPhase::PostPackageFixup)
		{
			DropAll(TEXT("a package was reloaded"));
		}
	}

} // namespace UE::ToolsetRegistry
