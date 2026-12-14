// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantAgentUndoStagingBackend.h"

#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "ISourceControlState.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "Modules/ModuleManager.h"
#include "SourceControlHelpers.h"
#include "SourceControlOperations.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "AIAssistantConversationTypes.h"
#include "AIAssistantLog.h"
#include "AIAssistantPendingFile.h"

namespace UE::AIAssistant
{
	using ToolsetRegistry::EAgentRecordRestoreOutcome;
	using ToolsetRegistry::FAgentRecordRestoreReport;
	using ToolsetRegistry::FAgentToolCallRollback;

	namespace AgentUndoStagingBackend
	{
		// Append files whose FullPath is not already present.
		static void AppendUniqueFiles(
			TArray<FPendingFileMetadata>& InOutFiles,
			const TArray<FPendingFileMetadata>& FilesToAdd)
		{
			for (const FPendingFileMetadata& File : FilesToAdd)
			{
				const bool bAlreadyListed = InOutFiles.ContainsByPredicate(
					[&File](const FPendingFileMetadata& Existing)
					{
						return Existing.FullPath == File.FullPath;
					});
				if (!bAlreadyListed)
				{
					InOutFiles.Add(File);
				}
			}
		}

		// Number of reports whose outcome actually reverted an object's state: a
		// pre-state applied or a creation destroyed. Every skipped record is
		// left out, so a count short of the total means records went unapplied.
		static int32 CountRolledBack(const TArray<FAgentRecordRestoreReport>& Reports)
		{
			int32 NumRolledBack = 0;
			for (const FAgentRecordRestoreReport& Report : Reports)
			{
				if (Report.Outcome == EAgentRecordRestoreOutcome::Restored
					|| Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated)
				{
					++NumRolledBack;
				}
			}
			return NumRolledBack;
		}

		// The most objects one list in a rollback note names; a Blueprint compile can
		// touch hundreds, and the agent needs the shape of the rollback, not all of it.
		static constexpr int32 MaxObjectsNamedPerList = 20;

		// Join paths for a rollback note, naming at most MaxObjectsNamedPerList.
		static FString JoinObjectPaths(const TArray<FString>& ObjectPaths)
		{
			const int32 NumNamed = FMath::Min(ObjectPaths.Num(), MaxObjectsNamedPerList);
			FString Joined = FString::Join(
				TConstArrayView<FString>(ObjectPaths.GetData(), NumNamed), TEXT(", "));
			if (ObjectPaths.Num() > NumNamed)
			{
				Joined += FString::Printf(TEXT(" and %d more"), ObjectPaths.Num() - NumNamed);
			}
			return Joined;
		}

		// Why a skipped record was not rolled back.
		static const TCHAR* DescribeSkippedOutcome(EAgentRecordRestoreOutcome Outcome)
		{
			switch (Outcome)
			{
			case EAgentRecordRestoreOutcome::SkippedExcluded:
				return TEXT("its class is never rolled back");
			case EAgentRecordRestoreOutcome::SkippedSuperseded:
				return TEXT("a later tool call changed it too");
			case EAgentRecordRestoreOutcome::SkippedDeletedWorldObject:
				return TEXT("a deleted actor or component cannot be brought back");
			case EAgentRecordRestoreOutcome::SkippedKeptByEditorReset:
				return TEXT("the editor reset undo during the call, which kept the change");
			case EAgentRecordRestoreOutcome::SkippedCaptureDiscarded:
				return TEXT("the editor discarded the call's undo records");
			case EAgentRecordRestoreOutcome::SkippedKeptCreated:
				return TEXT("the call created it and then saved it, or the editor took it over, "
					"so it was kept as the call left it");
			case EAgentRecordRestoreOutcome::SkippedInvalid:
			case EAgentRecordRestoreOutcome::Restored:
			case EAgentRecordRestoreOutcome::DestroyedCreated:
				break;
			}
			return TEXT("it could not be restored safely");
		}

		// The sentences of a rollback note naming which created objects the agent
		// could refer to are gone and whether their names are free yet, and what
		// was not rolled back and why; empty when there is nothing to name.
		// Creator names what created the objects, such as "the call".
		static FString DescribeRolledBackObjects(
			const TArray<FAgentRecordRestoreReport>& Reports, const TCHAR* Creator)
		{
			TArray<FString> DestroyedWithNameFree;
			TArray<FString> DestroyedWithNameTaken;
			TArray<FString> NotRolledBack;
			for (const FAgentRecordRestoreReport& Report : Reports)
			{
				switch (Report.Outcome)
				{
				case EAgentRecordRestoreOutcome::Restored:
					break;
				case EAgentRecordRestoreOutcome::DestroyedCreated:
					// Still counted as undone; naming them would only bury the ones
					// the agent can act on.
					if (!Report.bAddressableByAgent)
					{
						break;
					}
					if (Report.bNameReleased)
					{
						DestroyedWithNameFree.Add(Report.ObjectPath);
					}
					else
					{
						DestroyedWithNameTaken.Add(Report.ObjectPath);
					}
					break;
				case EAgentRecordRestoreOutcome::SkippedInvalid:
				case EAgentRecordRestoreOutcome::SkippedSuperseded:
				case EAgentRecordRestoreOutcome::SkippedExcluded:
				case EAgentRecordRestoreOutcome::SkippedDeletedWorldObject:
				case EAgentRecordRestoreOutcome::SkippedKeptByEditorReset:
				case EAgentRecordRestoreOutcome::SkippedCaptureDiscarded:
				case EAgentRecordRestoreOutcome::SkippedKeptCreated:
					// Still counted in the total, as the destroyed ones are.
					if (!Report.bAddressableByAgent)
					{
						break;
					}
					NotRolledBack.Add(FString::Printf(TEXT("%s (%s)"),
						*Report.ObjectPath, DescribeSkippedOutcome(Report.Outcome)));
					break;
				}
			}

			FString Details;
			if (!DestroyedWithNameFree.IsEmpty())
			{
				Details += FString::Printf(TEXT(" Objects %s created were destroyed, and their "
					"names are free to use again: %s."),
					Creator, *JoinObjectPaths(DestroyedWithNameFree));
			}
			if (!DestroyedWithNameTaken.IsEmpty())
			{
				Details += FString::Printf(TEXT(" Objects %s created were destroyed but keep "
					"their names until garbage collection: %s."),
					Creator, *JoinObjectPaths(DestroyedWithNameTaken));
			}
			if (!NotRolledBack.IsEmpty())
			{
				Details += TEXT(" These were not rolled back: ")
					+ JoinObjectPaths(NotRolledBack) + TEXT(".");
			}
			return Details;
		}

		// Describe a failed call's rollback for the agent: how much was undone,
		// which created objects it could refer to are gone and whether their
		// names are free yet, what was not rolled back and why, and what the
		// editor kept it from tracking at all.
		static FString DescribeRollbackForAgent(const FAgentToolCallRollback& Rollback)
		{
			const TArray<FAgentRecordRestoreReport>& Reports = Rollback.Reports;
			if (Reports.IsEmpty()
				&& !Rollback.bEditorResetDuringCall
				&& Rollback.CaptureDiscardedReason.IsEmpty())
			{
				return FString();
			}

			FString Note;
			if (!Rollback.CaptureDiscardedReason.IsEmpty())
			{
				Note = FString::Printf(
					TEXT("The tool call failed, but the editor had discarded the call's undo "
						"records first (%s), so none of its changes were undone and changes it "
						"made after that were not tracked."),
					*Rollback.CaptureDiscardedReason);
			}
			else if (Reports.IsEmpty())
			{
				// Only an editor reset during the call gets here, and the sentence for it
				// below says why there was nothing to roll back.
				Note = TEXT("The tool call failed, and the editor held no undo records of its "
					"changes, so none of them were rolled back.");
			}
			else
			{
				Note = FString::Printf(
					TEXT("Because the tool call failed, the editor rolled back its changes: "
						"%d of %d change(s) were undone."),
					CountRolledBack(Reports), Reports.Num());
			}
			if (Rollback.bEditorResetDuringCall)
			{
				Note += TEXT(" The editor reset undo during the call, so changes the call made "
					"after that may not have been tracked and can still be in effect.");
			}
			return Note + DescribeRolledBackObjects(Reports, TEXT("the call"));
		}

		// Describe a rejected conversation's rollback for the agent, as
		// DescribeRollbackForAgent does a failed call's; empty when the
		// conversation had no changes to roll back.
		static FString DescribeRejectForAgent(const TArray<FAgentRecordRestoreReport>& Reports)
		{
			if (Reports.IsEmpty())
			{
				return FString();
			}
			return FString::Printf(
				TEXT("The user rejected the conversation's changes, so the editor rolled back "
					"the ones it still tracked: %d of %d change(s) were undone."),
				CountRolledBack(Reports), Reports.Num())
				+ DescribeRolledBackObjects(Reports, TEXT("the conversation's tool calls"));
		}
	}

// Tool-call scope pairing a capture window with the wrapped backend's scope.
// Holds the backend weakly: a tool call can outlive the web application's
// teardown, in which case the window is already gone and only the inner scope
// still needs its lifecycle calls.
class FAgentUndoStagingBackend::FScope final : public IToolCallScope
{
public:
	FScope(
		TWeakPtr<FAgentUndoStagingBackend> InBackend,
		TUniquePtr<IToolCallScope> InInnerScope,
		FString InCapturingToolCallId,
		TWeakObjectPtr<UTransactor> InCaptureBuffer,
		FString InCaptureUnavailableReason)
		: Backend(MoveTemp(InBackend))
		, InnerScope(MoveTemp(InInnerScope))
		, CapturingToolCallId(MoveTemp(InCapturingToolCallId))
		, CaptureBuffer(MoveTemp(InCaptureBuffer))
		, CaptureUnavailableReason(MoveTemp(InCaptureUnavailableReason))
	{
	}

	virtual ~FScope() override
	{
		// Destroyed without Complete or Abort: discard the window without
		// restoring, matching the interface contract.
		if (!CapturingToolCallId.IsEmpty())
		{
			if (TSharedPtr<FAgentUndoStagingBackend> PinnedBackend = Backend.Pin())
			{
				PinnedBackend->GetUndoRecorder().DiscardToolCall(CapturingToolCallId);
			}
		}
	}

	virtual void Complete() override
	{
		if (!CapturingToolCallId.IsEmpty())
		{
			if (TSharedPtr<FAgentUndoStagingBackend> PinnedBackend = Backend.Pin())
			{
				PinnedBackend->GetUndoRecorder().FinalizeToolCall(CapturingToolCallId);
			}
			CapturingToolCallId.Reset();
			CaptureBuffer.Reset();
		}
		if (InnerScope)
		{
			InnerScope->Complete();
		}
	}

	virtual FString Abort() override
	{
		TArray<FString> Notes;
		if (!CapturingToolCallId.IsEmpty())
		{
			if (TSharedPtr<FAgentUndoStagingBackend> PinnedBackend = Backend.Pin())
			{
				const FAgentToolCallRollback Rollback =
					PinnedBackend->GetUndoRecorder().AbortToolCall(CapturingToolCallId);
				if (!Rollback.Reports.IsEmpty())
				{
					UE_LOGF(LogAIAssistant, Log,
						"Agent undo: rolled back %d of %d change(s) from a failed tool call",
						AgentUndoStagingBackend::CountRolledBack(Rollback.Reports),
						Rollback.Reports.Num());
				}
				FString RollbackNote = AgentUndoStagingBackend::DescribeRollbackForAgent(Rollback);
				if (!RollbackNote.IsEmpty())
				{
					Notes.Add(MoveTemp(RollbackNote));
				}
			}
			CapturingToolCallId.Reset();
			CaptureBuffer.Reset();
		}
		else if (!CaptureUnavailableReason.IsEmpty())
		{
			// The tool ran all the same, so whatever it changed is still in effect.
			Notes.Add(FString::Printf(
				TEXT("The tool call failed, but the editor could not track its changes (%s), "
					"so none of them were rolled back and any it made are still in effect."),
				*CaptureUnavailableReason));
			CaptureUnavailableReason.Reset();
		}
		if (InnerScope)
		{
			FString InnerNote = InnerScope->Abort();
			if (!InnerNote.IsEmpty())
			{
				Notes.Add(MoveTemp(InnerNote));
			}
		}
		return FString::Join(Notes, TEXT("\n"));
	}

	virtual TWeakObjectPtr<UTransactor> GetCaptureBuffer() const override
	{
		return CaptureBuffer;
	}

private:
	TWeakPtr<FAgentUndoStagingBackend> Backend;
	TUniquePtr<IToolCallScope> InnerScope;

	/** This call's id while it is capturing; empty once it is not. */
	FString CapturingToolCallId;

	/** Buffer this call's edits are captured into; dropped when the call ends. */
	TWeakObjectPtr<UTransactor> CaptureBuffer;

	/** Why this call could not capture, when it could not; empty when it could. */
	FString CaptureUnavailableReason;
};

FAgentUndoStagingBackend::FAgentUndoStagingBackend(
	TSharedRef<ToolsetRegistry::FAgentUndoRecorder> InUndoRecorder,
	TSharedPtr<IAgentStagingBackend> InInnerBackend)
	: InnerBackend(MoveTemp(InInnerBackend))
	, UndoRecorder(MoveTemp(InUndoRecorder))
{
	// Raw is safe: the recorder broadcasts on the game thread, as does this
	// object's destruction, which removes the binding first.
	UndoEntriesChangedHandle = UndoRecorder->OnEntriesChanged().AddRaw(
		this, &FAgentUndoStagingBackend::HandleUndoEntriesChanged);

	// Raw is safe: the hook requires the game thread, as does this object's
	// destruction, so Remove below can never race a broadcast in flight.
	PreSavePackageHandle = UPackage::PreSavePackageWithContextEvent.AddRaw(
		this, &FAgentUndoStagingBackend::HandlePackagePreSave);

	// Reads the provider's cache only; RequestRevisionControlRefresh asks
	// for a refresh when the cache may be stale.
	RevisionControlStateQuery = [](const FString& LongPackageName)
	{
		ISourceControlModule& SourceControl = ISourceControlModule::Get();
		if (!SourceControl.IsEnabled() || !SourceControl.GetProvider().IsAvailable())
		{
			return ERevisionControlState::Unknown;
		}
		ISourceControlProvider& Provider = SourceControl.GetProvider();
		const FSourceControlStatePtr State = Provider.GetState(
			USourceControlHelpers::PackageFilename(LongPackageName), EStateCacheUsage::Use);
		if (!State.IsValid() || State->IsUnknown())
		{
			return ERevisionControlState::Unknown;
		}
		FRevisionControlFileStatus Status;
		Status.bProviderUsesCheckout = Provider.UsesCheckout();
		Status.bCheckedOut = State->IsCheckedOut();
		Status.bAdded = State->IsAdded();
		Status.bDeleted = State->IsDeleted();
		Status.bModified = State->IsModified();
		Status.bSourceControlled = State->IsSourceControlled();
		return ClassifyRevisionControlState(Status);
	};

	RevisionControlRefreshRequest =
		[](const TArray<FString>& LongPackageNames, TFunction<void()> OnRefreshed)
	{
		ISourceControlModule& SourceControl = ISourceControlModule::Get();
		if (!SourceControl.IsEnabled() || !SourceControl.GetProvider().IsAvailable())
		{
			return false;
		}
		TArray<FString> Filenames;
		Filenames.Reserve(LongPackageNames.Num());
		for (const FString& LongPackageName : LongPackageNames)
		{
			Filenames.Add(USourceControlHelpers::PackageFilename(LongPackageName));
		}
		// A plain status update replaces each file's cached state, which a
		// submit can leave showing the file opened or modified.
		SourceControl.GetProvider().Execute(
			ISourceControlOperation::Create<FUpdateStatus>(),
			Filenames,
			EConcurrency::Asynchronous,
			FSourceControlOperationComplete::CreateLambda(
				[OnRefreshed = MoveTemp(OnRefreshed)](
					const FSourceControlOperationRef&, ECommandResult::Type)
				{
					OnRefreshed();
				}));
		return true;
	};

	// Raw is safe for the same reason as the pre-save hook: provider broadcasts
	// come from its game-thread tick.
	ISourceControlModule& SourceControl = ISourceControlModule::Get();
	RevisionControlStateChangedHandle =
		SourceControl.GetProvider().RegisterSourceControlStateChanged_Handle(
			FSourceControlStateChanged::FDelegate::CreateRaw(
				this, &FAgentUndoStagingBackend::HandleRevisionControlStateChanged));
	RevisionControlProviderChangedHandle = SourceControl.RegisterProviderChanged(
		FSourceControlProviderChanged::FDelegate::CreateRaw(
			this, &FAgentUndoStagingBackend::HandleRevisionControlProviderChanged));
}

FAgentUndoStagingBackend::~FAgentUndoStagingBackend()
{
	UndoRecorder->OnEntriesChanged().Remove(UndoEntriesChangedHandle);
	UPackage::PreSavePackageWithContextEvent.Remove(PreSavePackageHandle);
	if (ISourceControlModule* SourceControl =
			FModuleManager::GetModulePtr<ISourceControlModule>(TEXT("SourceControl")))
	{
		SourceControl->GetProvider().UnregisterSourceControlStateChanged_Handle(
			RevisionControlStateChangedHandle);
		SourceControl->UnregisterProviderChanged(RevisionControlProviderChangedHandle);
	}
	// The recorder outlives this backend, and nothing would decide on these
	// conversations' entries once it is gone.
	ForgetOwnConversations();
}

FAgentUndoStagingBackend::ERevisionControlState
FAgentUndoStagingBackend::ClassifyRevisionControlState(const FRevisionControlFileStatus& Status)
{
	// A provider without checkout (Git) reports every tracked file as checked out, so
	// only its local changes say the file is opened.
	const bool bOpenedForEdit = Status.bProviderUsesCheckout && Status.bCheckedOut;
	if (bOpenedForEdit || Status.bAdded || Status.bDeleted || Status.bModified)
	{
		return ERevisionControlState::Opened;
	}
	return Status.bSourceControlled
		? ERevisionControlState::NotOpened
		: ERevisionControlState::NotControlled;
}

ToolsetRegistry::FAgentUndoRecorder& FAgentUndoStagingBackend::GetUndoRecorder()
{
	return *UndoRecorder;
}

FName FAgentUndoStagingBackend::GetBackendName() const
{
	return FName(TEXT("AgentUndo"));
}

TValueOrError<TUniquePtr<IToolCallScope>, FString> FAgentUndoStagingBackend::BeginToolCall(
	const FString& ToolCallName,
	const TOptional<FString>& ToolCallId,
	const FString& ConversationId)
{
	OwnConversationIds.Add(ConversationId);

	// Calls are keyed by id, so one is needed even when the caller has none of
	// its own; a serial is enough, since nothing outside this object reads it.
	// Ids must be unique for the session: a scope closes its capture by id, so
	// a reused one would close whichever call holds it at that moment.
	static uint64 NextUnnamedToolCallSerial = 0;
	const FString CaptureId = ToolCallId.IsSet() && !ToolCallId.GetValue().IsEmpty()
		? ToolCallId.GetValue()
		: FString::Printf(TEXT("unnamed-%llu"), ++NextUnnamedToolCallSerial);

	FString CapturingToolCallId;
	FString CaptureUnavailableReason;
	{
		TValueOrError<void, FString> CaptureResult =
			UndoRecorder->BeginToolCall(CaptureId, ConversationId, ToolCallName);
		if (CaptureResult.HasError())
		{
			// The undo queue must never block a tool; run without rollback.
			UE_LOGF(LogAIAssistant, Warning,
				"Agent undo: capture unavailable for tool call '%ls' (%ls); "
				"the call runs without rollback support",
				*ToolCallName, *CaptureResult.GetError());
			CaptureUnavailableReason = CaptureResult.StealError();
		}
		else
		{
			CapturingToolCallId = CaptureId;
		}
	}

	TUniquePtr<IToolCallScope> InnerScope;
	if (InnerBackend)
	{
		TValueOrError<TUniquePtr<IToolCallScope>, FString> InnerResult =
			InnerBackend->BeginToolCall(ToolCallName, ToolCallId, ConversationId);
		if (InnerResult.HasError())
		{
			// The tool will not run; nothing was captured yet.
			if (!CapturingToolCallId.IsEmpty())
			{
				UndoRecorder->DiscardToolCall(CapturingToolCallId);
			}
			return MakeError(InnerResult.StealError());
		}
		InnerScope = InnerResult.StealValue();
	}

	TWeakObjectPtr<UTransactor> CaptureBuffer;
	if (!CapturingToolCallId.IsEmpty())
	{
		CaptureBuffer = UndoRecorder->GetCaptureBuffer(CapturingToolCallId);
	}

	return MakeValue(TUniquePtr<IToolCallScope>(MakeUnique<FScope>(
		AsWeak(), MoveTemp(InnerScope), MoveTemp(CapturingToolCallId),
		MoveTemp(CaptureBuffer), MoveTemp(CaptureUnavailableReason))));
}

FPendingFileDecisionResult FAgentUndoStagingBackend::OnPendingFileDecision(
	const FOnPendingFileDecisionOptions& Options)
{
	const FString& ConversationId = Options.ConversationId.Id;
	if (UndoRecorder->IsConversationCapturing(ConversationId))
	{
		// Deciding now would drop or roll back entries while one of this
		// conversation's tools is still editing, and a reject would restore over
		// edits that call has not finished making. Refused whole rather than in
		// part, so the wrapped backend does not act on a decision this layer
		// did not.
		UE_LOGF(LogAIAssistant, Warning,
			"Agent undo: ignoring the pending-file decision for conversation '%ls'; "
			"one of its tool calls is still running",
			*ConversationId);
		// Not queued for later: the decision is refused, so the rows stay
		// pending and the user decides again once the call finishes. Re-emitted
		// so the list the user is looking at matches what is still held.
		EmitPendingFileList(ConversationId);
		FPendingFileDecisionResult Refused;
		Refused.bApplied = false;
		Refused.ReasonCode = PendingFileDecisionReasonCode::ToolCallRunning;
		return Refused;
	}
	FPendingFileDecisionResult Result;
	if (InnerBackend)
	{
		// Asked before this layer forgets anything: a refusal leaves every row
		// pending, so the conversation's entries must survive it for the next
		// decision. This layer rolls nothing back here, so the wrapped backend's
		// answer is the whole one.
		Result = InnerBackend->OnPendingFileDecision(Options);
		if (!Result.bApplied)
		{
			return Result;
		}
	}
	const TSet<FString> DecidedPackageNames = UndoRecorder->GetTouchedPackageNames(ConversationId);
	for (auto It = PackagesCreatedByAgent.CreateIterator(); It; ++It)
	{
		// A package that has since been discarded can never name a row again,
		// so drop it here rather than letting stale entries accumulate.
		const UPackage* Package = It->Get();
		if (!Package || DecidedPackageNames.Contains(Package->GetName()))
		{
			It.RemoveCurrent();
		}
	}
	if (Options.bAccepted || InnerBackend)
	{
		// Accept keeps the work. On reject with a file-level backend wrapped,
		// that backend owns rollback (disk state is authoritative); replaying
		// our in-memory records on top of its revert would fight it.
		UndoRecorder->DropConversation(ConversationId);
	}
	else
	{
		// No file-level backend: the undo queue is the rollback mechanism.
		const TArray<FAgentRecordRestoreReport> Reports =
			UndoRecorder->UndoAllEntries(ConversationId);
		UE_LOGF(LogAIAssistant, Log,
			"Agent undo: rejected conversation '%ls'; rolled back %d of %d change(s)",
			*ConversationId, AgentUndoStagingBackend::CountRolledBack(Reports), Reports.Num());
		FString Note = AgentUndoStagingBackend::DescribeRejectForAgent(Reports);
		if (!Note.IsEmpty())
		{
			Result.OutcomeNote = MoveTemp(Note);
		}
	}
	return Result;
}

void FAgentUndoStagingBackend::SetOnUpdatePendingFileList(
	FOnUpdatePendingFileList InOnUpdatePendingFileList)
{
	OnUpdatePendingFileList = MoveTemp(InOnUpdatePendingFileList);
	if (!InnerBackend)
	{
		return;
	}
	if (!OnUpdatePendingFileList)
	{
		InnerBackend->SetOnUpdatePendingFileList(nullptr);
		return;
	}
	// Route the inner backend's updates through the merge so both layers'
	// files stay visible in every emission.
	InnerBackend->SetOnUpdatePendingFileList(
		[WeakThis = AsWeak()](FUpdatePendingFileListOptions Options)
		{
			TSharedPtr<FAgentUndoStagingBackend> This = WeakThis.Pin();
			if (!This || !This->OnUpdatePendingFileList)
			{
				return;
			}
			if (Options.ConversationId.IsSet())
			{
				AgentUndoStagingBackend::AppendUniqueFiles(
					Options.Files,
					This->GetOwnPendingFiles(Options.ConversationId->Id));
			}
			This->OnUpdatePendingFileList(MoveTemp(Options));
		});
}

TArray<FPendingFileMetadata> FAgentUndoStagingBackend::GetPendingFiles(
	const FString& ConversationId) const
{
	TArray<FPendingFileMetadata> Files;
	if (InnerBackend)
	{
		// The file-level backend's metadata is authoritative for shared files.
		Files = InnerBackend->GetPendingFiles(ConversationId);
	}
	AgentUndoStagingBackend::AppendUniqueFiles(Files, GetOwnPendingFiles(ConversationId));
	return Files;
}

void FAgentUndoStagingBackend::Reset()
{
	ForgetOwnConversations();
	PackagesCreatedByAgent.Reset();
	if (InnerBackend)
	{
		InnerBackend->Reset();
	}
}

TArray<FPendingFileMetadata> FAgentUndoStagingBackend::GetOwnPendingFiles(
	const FString& ConversationId) const
{
	TArray<FPendingFileMetadata> Files;
	for (const FString& PackageName : UndoRecorder->GetTouchedPackageNames(ConversationId))
	{
		TOptional<EPendingFileStatus> KnownStatus;
		if (WasPackageCreatedByAgent(PackageName))
		{
			KnownStatus = EPendingFileStatus::Added;
		}
		if (TOptional<FPendingFileMetadata> File =
				MakePendingFileForPackage(PackageName, KnownStatus))
		{
			Files.Add(MoveTemp(*File));
		}
	}
	return Files;
}

void FAgentUndoStagingBackend::RecordPackageCreatedByAgent(UPackage& Package)
{
	PackagesCreatedByAgent.Add(&Package);
}

bool FAgentUndoStagingBackend::WasPackageCreatedByAgent(const FString& LongPackageName) const
{
	// Enforced rather than only documented: FindPackage is fatal while garbage
	// collection holds the UObject hash tables or while package data is being
	// serialized, so reaching this from inside a save is the easy mistake.
	check(IsInGameThread());

	UPackage* Package = FindPackage(nullptr, *LongPackageName);
	return Package && PackagesCreatedByAgent.Contains(Package);
}

void FAgentUndoStagingBackend::HandlePackagePreSave(
	UPackage* Package, FObjectPreSaveContext Context)
{
	// The undo recorder, the created-package set, and this object's own
	// destruction all belong to the game thread. A save raised on a worker
	// cannot be served here, so the package reports Modified rather than
	// Added; ensure rather than check because the engine's only broadcaster
	// is documented game-thread-only and this is not known to happen.
	if (!ensure(IsInGameThread()))
	{
		return;
	}

	// A procedural save carries no user or agent edit, so it should not be
	// treated as an agent edit.
	if (!Package
		|| Context.IsProceduralSave()
		|| !IsAnyOwnConversationCapturing()
		|| !Package->HasAnyPackageFlags(PKG_NewlyCreated))
	{
		return;
	}
	RecordPackageCreatedByAgent(*Package);
}

void FAgentUndoStagingBackend::HandleRevisionControlStateChanged()
{
	ResampleRevisionControlStates();
	RequestRevisionControlRefresh();
}

void FAgentUndoStagingBackend::RequestRevisionControlRefresh()
{
	const bool bReportsOwnRefresh = RevisionControlRefreshCompletedFrame.IsSet()
		&& RevisionControlRefreshCompletedFrame.GetValue() == GFrameCounter;
	if (bRevisionControlRefreshInFlight || bReportsOwnRefresh)
	{
		return;
	}
	// Every touched package, not only those seen opened: a clean state in the
	// cache can be stale, and an opened state never seen makes a later submit
	// look like a file that was never checked out.
	const TArray<FString> PackagesToRefresh = UndoRecorder->GetAllTouchedPackageNames().Array();
	if (PackagesToRefresh.IsEmpty())
	{
		return;
	}
	bRevisionControlRefreshInFlight = true;
	// The provider can complete the request before Execute returns, so the flag
	// is set first and cleared by whichever of the two ends the request.
	const bool bRequested = RevisionControlRefreshRequest(
		PackagesToRefresh,
		[WeakThis = AsWeak()]
		{
			if (const TSharedPtr<FAgentUndoStagingBackend> This = WeakThis.Pin())
			{
				This->HandleRevisionControlRefreshed();
			}
		});
	if (!bRequested)
	{
		bRevisionControlRefreshInFlight = false;
	}
}

void FAgentUndoStagingBackend::HandleRevisionControlRefreshed()
{
	check(IsInGameThread());
	bRevisionControlRefreshInFlight = false;
	RevisionControlRefreshCompletedFrame = GFrameCounter;
	// The provider raises its state-changed broadcast only when the refresh
	// updated a cached state, so the result is read here.
	ResampleRevisionControlStates();
}

void FAgentUndoStagingBackend::ResampleRevisionControlStates()
{
	check(IsInGameThread());
	TSet<FString> StillOpened;
	TSet<FString> SubmittedPackageNames;
	for (const FString& PackageName : UndoRecorder->GetAllTouchedPackageNames())
	{
		const bool bWasOpened = PackagesOpenedInRevisionControl.Contains(PackageName);
		switch (RevisionControlStateQuery(PackageName))
		{
		case ERevisionControlState::Opened:
			StillOpened.Add(PackageName);
			break;
		case ERevisionControlState::NotOpened:
		case ERevisionControlState::NotControlled:
			// Not controlled after being opened: a committed deletion or a
			// reverted add.
			if (bWasOpened)
			{
				SubmittedPackageNames.Add(PackageName);
			}
			break;
		case ERevisionControlState::Unknown:
			// A provider that disconnected or cleared its cache says nothing
			// about the file, so what was last seen still stands.
			if (bWasOpened)
			{
				StillOpened.Add(PackageName);
			}
			break;
		}
	}
	// Set before forgetting: ForgetPackages notifies, which runs this again.
	PackagesOpenedInRevisionControl = MoveTemp(StillOpened);
	if (SubmittedPackageNames.IsEmpty())
	{
		return;
	}

	UE_LOGF(LogAIAssistant, Log,
		"Agent undo: no longer tracking %d package(s) that left revision control's "
		"pending changes: %ls",
		SubmittedPackageNames.Num(), *FString::Join(SubmittedPackageNames, TEXT(", ")));
	for (auto It = PackagesCreatedByAgent.CreateIterator(); It; ++It)
	{
		const UPackage* Package = It->Get();
		if (!Package || SubmittedPackageNames.Contains(Package->GetName()))
		{
			It.RemoveCurrent();
		}
	}
	UndoRecorder->ForgetPackages(SubmittedPackageNames);
}

void FAgentUndoStagingBackend::HandleRevisionControlProviderChanged(
	ISourceControlProvider& OldProvider, ISourceControlProvider& NewProvider)
{
	OldProvider.UnregisterSourceControlStateChanged_Handle(RevisionControlStateChangedHandle);
	// What the old provider showed opened says nothing about the new one's states.
	PackagesOpenedInRevisionControl.Reset();
	RevisionControlStateChangedHandle = NewProvider.RegisterSourceControlStateChanged_Handle(
		FSourceControlStateChanged::FDelegate::CreateRaw(
			this, &FAgentUndoStagingBackend::HandleRevisionControlStateChanged));
}

void FAgentUndoStagingBackend::HandleUndoEntriesChanged(
	const TArray<FString>& ChangedConversationIds)
{
	// The provider's cache may not show a tool call's saves yet: without
	// checkout (Git), nothing re-reads a saved file, and an opened state
	// never seen makes its later submit unrecognizable.
	ResampleRevisionControlStates();
	for (const FString& ConversationId : ChangedConversationIds)
	{
		if (OwnConversationIds.Contains(ConversationId))
		{
			EmitPendingFileList(ConversationId);
		}
	}
	RequestRevisionControlRefresh();
}

bool FAgentUndoStagingBackend::IsAnyOwnConversationCapturing() const
{
	for (const FString& ConversationId : OwnConversationIds)
	{
		if (UndoRecorder->IsConversationCapturing(ConversationId))
		{
			return true;
		}
	}
	return false;
}

void FAgentUndoStagingBackend::ForgetOwnConversations()
{
	// Iterated over a copy and cleared after: dropping notifies, and the
	// conversations still count as this backend's while their emptied pending
	// file lists are emitted.
	for (const FString& ConversationId : OwnConversationIds.Array())
	{
		UndoRecorder->DiscardConversationToolCalls(ConversationId);
		UndoRecorder->DropConversation(ConversationId);
	}
	OwnConversationIds.Reset();
}

void FAgentUndoStagingBackend::EmitPendingFileList(const FString& ConversationId)
{
	if (!OnUpdatePendingFileList)
	{
		return;
	}
	FUpdatePendingFileListOptions Options;
	Options.ConversationId.Emplace(MakeConversationId(ConversationId));
	Options.Files = GetPendingFiles(ConversationId);
	OnUpdatePendingFileList(MoveTemp(Options));
}

} // namespace UE::AIAssistant
