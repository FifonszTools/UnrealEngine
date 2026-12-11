// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubmitToolStatusTracker.h"

#include "CommandLine/CmdLineParameters.h"
#include "Configuration/Configuration.h"
#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericWindow.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HeadlessEvents.h"
#include "HeadlessValidate.h"
#include "Logging/SubmitToolLog.h"
#include "Logic/Services/DialogService.h"
#include "Logic/Services/Interfaces/IChangelistService.h"
#include "Logic/Services/Interfaces/IPreflightService.h"
#include "Logic/Validators/ValidatorDefinition.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Crc.h"
#include "Models/PreflightData.h"
#include "Models/SCFile.h"
#include "Utils/SubmitToolStatusRules.h"
#include "Widgets/SWindow.h"

namespace UE::SubmitTool::StatusTracker::Private
{
	/** How often the file is brought up to date; it is written only when its content changed. */
	constexpr float RefreshIntervalSeconds = 0.25f;
	/** Status files of dead runs older than this are deleted at startup. */
	const FTimespan StaleFileAge = FTimespan::FromDays(1.0);

	bool IsTerminal(EValidationStates InState)
	{
		switch (InState)
		{
		case EValidationStates::Valid:
		case EValidationStates::Failed:
		case EValidationStates::Timeout:
		case EValidationStates::Skipped:
		case EValidationStates::Not_Applicable:
		case EValidationStates::Disabled:
			return true;
		default:
			return false;
		}
	}

	bool IsFailed(EValidationStates InState)
	{
		return InState == EValidationStates::Failed || InState == EValidationStates::Timeout;
	}

	/** The first message, without its leading tags, and how many more there are. */
	FString SummarizeMessages(const TArray<FString>& InMessages)
	{
		if (InMessages.IsEmpty())
		{
			return FString();
		}

		FString Summary = HeadlessEvents::StripMessageTags(InMessages[0]);
		if (InMessages.Num() > 1)
		{
			Summary += FString::Printf(TEXT(" (+%d more)"), InMessages.Num() - 1);
		}
		return Summary;
	}

	const TCHAR* LexFileAction(const FSCFile& InFile)
	{
		if (InFile.IsMove())
		{
			return InFile.IsDeleted() ? TEXT("move/delete") : TEXT("move/add");
		}

		switch (InFile.GetState())
		{
		case ESCFileState::Edit:      return TEXT("edit");
		case ESCFileState::Add:       return TEXT("add");
		case ESCFileState::Delete:    return TEXT("delete");
		case ESCFileState::Integrate: return TEXT("integrate");
		default:                      return TEXT("unknown");
		}
	}

	int64 ParseChangeNumber(const FString& InText)
	{
		int64 Number = 0;
		return InText.IsNumeric() && LexTryParseString(Number, *InText) && Number > 0 ? Number : 0;
	}

	/** The first visible window with InTag among InWindows and their child windows. */
	TSharedPtr<SWindow> FindTaggedWindow(const TArray<TSharedRef<SWindow>>& InWindows, FName InTag)
	{
		for (const TSharedRef<SWindow>& Candidate : InWindows)
		{
			if (Candidate->GetTag() == InTag && Candidate->IsVisible())
			{
				return Candidate;
			}
			if (TSharedPtr<SWindow> Found = FindTaggedWindow(Candidate->GetChildWindows(), InTag))
			{
				return Found;
			}
		}
		return nullptr;
	}
}

FSubmitToolStatusTracker::FSubmitToolStatusTracker(FModelInterface& InModel, FString InFilePath, bool bInHeadless)
	: Model(InModel)
	, File(MoveTemp(InFilePath))
	, bHeadless(bInHeadless)
	, StartedAt(FSubmitToolStatusFile::GetProcessStartTime())
	, LastAppState(FModelInterface::GetState())
{
	using namespace UE::SubmitTool::StatusTracker::Private;

	SubmitFinishedHandle = Model.SubmitFinishedCallback.AddRaw(this, &FSubmitToolStatusTracker::OnSubmitFinished);
	// The headless modes call Finish before their forced exit; Windows also broadcasts this from its console control
	// thread on Ctrl+C, a closed console, logoff and shutdown.
	WillTerminateHandle = FCoreDelegates::GetApplicationWillTerminateDelegate().AddLambda([this]() { Finish(); });
	// A state change is read at once, so a run that ends right after one still reports it.
	StateChangedHandle = FModelInterface::OnStateChanged.AddRaw(this, &FSubmitToolStatusTracker::OnStateChanged);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FSubmitToolStatusTracker::Tick), RefreshIntervalSeconds);
	// A modal dialog runs its own loop, which does not tick the core ticker; the dialog is what the file most needs to report.
	if (FSlateApplication::IsInitialized())
	{
		ModalTickHandle = FSlateApplication::Get().GetOnModalLoopTickEvent().AddRaw(this, &FSubmitToolStatusTracker::OnModalLoopTick);
	}
	UE_LOGF(LogSubmitTool, Log, "Writing the run status to %ls.", *File.GetFilePath());
	Refresh();
}

FSubmitToolStatusTracker::~FSubmitToolStatusTracker()
{
	Finish();
}

FString FSubmitToolStatusTracker::GetFilePath()
{
	FString Path;
	if (FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::StatusFile, Path) && !Path.IsEmpty())
	{
		return FPaths::ConvertRelativePathToFull(Path);
	}
	return FSubmitToolStatusFile::GetDefaultFilePath(FPlatformProcess::GetCurrentProcessId());
}

void FSubmitToolStatusTracker::DeleteStaleFiles()
{
	using namespace UE::SubmitTool::StatusTracker::Private;
	const int32 NumDeleted = FSubmitToolStatusFile::DeleteStaleFiles(FSubmitToolStatusFile::GetDefaultDirectory(), &FSubmitToolStatusFile::IsRunAlive, FDateTime::UtcNow(), StaleFileAge);
	UE_CLOGF(NumDeleted > 0, LogSubmitTool, Log, "Deleted %d status file(s) of runs that ended more than a day ago.", NumDeleted);
}

void FSubmitToolStatusTracker::Finish(TOptional<int32> InExitCode)
{
	const bool bOnGameThread = IsInGameThread();
	{
		FScopeLock ScopeLock(&Lock);
		if (!bFinished)
		{
			bFinished = true;
			WriteFinalState(bOnGameThread, InExitCode);
		}
	}

	// Off the game thread the process is terminating; the tickers and delegates are game-thread state, removed by the destructor.
	if (bOnGameThread)
	{
		Unregister();
	}
}

void FSubmitToolStatusTracker::Unregister()
{
	if (bUnregistered)
	{
		return;
	}
	bUnregistered = true;

	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	if (ModalTickHandle.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().GetOnModalLoopTickEvent().Remove(ModalTickHandle);
	}
	Model.SubmitFinishedCallback.Remove(SubmitFinishedHandle);
	FCoreDelegates::GetApplicationWillTerminateDelegate().Remove(WillTerminateHandle);
	FModelInterface::OnStateChanged.Remove(StateChangedHandle);
}

void FSubmitToolStatusTracker::WriteFinalState(bool bInOnGameThread, TOptional<int32> InExitCode)
{
	const FDateTime Now = FDateTime::UtcNow();
	// On the game thread the model is still alive and is read again, so validators that ended since the last tick show
	// their result. Elsewhere the model and Slate may be changing under this thread; the last state read stands in.
	FSubmitToolStatus Status = bInOnGameThread ? BuildStatus(Now) : (LastStatus.IsSet() ? MoveTemp(*LastStatus) : FSubmitToolStatus());
	FSubmitToolStatusRules::FPhaseInputs PhaseInputs;
	PhaseInputs.AppState = bInOnGameThread ? FModelInterface::GetState() : LastAppState;
	PhaseInputs.SubmitOutcome = SubmitOutcome;
	PhaseInputs.bFinishedBySubmit = bFinishedBySubmit;
	PhaseInputs.bExited = true;
	// Failed validators are reported per validator; these codes say the run itself did not complete. ReviewFailed is not
	// one: the change was committed and pushed, so the phase stays Submitted and exitCode says the review failed.
	PhaseInputs.bExitedWithError = InExitCode.IsSet() && (InExitCode.GetValue() == static_cast<int32>(EValidateExitCode::SessionError)
		|| InExitCode.GetValue() == static_cast<int32>(EValidateExitCode::Timeout)
		|| InExitCode.GetValue() == static_cast<int32>(EValidateExitCode::SubmitFailed));
	Status.AppState = FSubmitToolStatusRules::LexAppState(PhaseInputs.AppState);
	Status.Phase = FSubmitToolStatusRules::DerivePhase(PhaseInputs);
	Status.WindowHandle = 0;
	Status.bSubmittable = false;
	Status.bNeedsAttention = false;
	Status.AttentionKind.Reset();
	Status.AttentionReason.Reset();
	Status.ExitCode = InExitCode;
	// Work still going when the run ends was stopped by the exit; the file does not show it as running.
	for (FSubmitToolStatusValidator& Validator : Status.Validators)
	{
		if (Validator.State == TEXT("Running") || Validator.State == TEXT("Queued"))
		{
			Validator.State = TEXT("Skipped");
			Validator.FailureReason = TEXT("cancelled");
			Validator.FinishedAt = Now;
		}
	}
	File.WriteExit(Status, Now);
	LastStatus.Reset();
}

bool FSubmitToolStatusTracker::Tick(float InDeltaTime)
{
	Refresh();
	return true;
}

void FSubmitToolStatusTracker::OnModalLoopTick(float InDeltaTime)
{
	using namespace UE::SubmitTool::StatusTracker::Private;
	const double Now = FPlatformTime::Seconds();
	if (Now - LastModalRefreshTime >= RefreshIntervalSeconds)
	{
		LastModalRefreshTime = Now;
		Refresh();
	}
}

void FSubmitToolStatusTracker::OnStateChanged(ESubmitToolAppState InFrom, ESubmitToolAppState InTo)
{
	{
		FScopeLock ScopeLock(&Lock);
		LastAppState = InTo;
		if (InTo == ESubmitToolAppState::Finished)
		{
			// A submit reaches Finished from Submitting; an integration request reaches it from a blocking operation.
			bFinishedBySubmit = InFrom == ESubmitToolAppState::Submitting;
		}
		else if (InTo == ESubmitToolAppState::Submitting)
		{
			// A new attempt: the last one's outcome no longer describes the run.
			SubmitOutcome.Reset();
			bLastSubmitFailed = false;
		}
	}
	Refresh();
}

void FSubmitToolStatusTracker::OnSubmitFinished(const FSubmitResult& InResult)
{
	{
		FScopeLock ScopeLock(&Lock);
		// A dry run that could not put the shelf back left the changelist worse than it found it.
		SubmitOutcome = InResult.bShelfNotRestored ? ESubmitOutcome::Failed : InResult.Outcome;
		bLastSubmitFailed = SubmitOutcome == ESubmitOutcome::Failed;
	}
	Refresh();
}

void FSubmitToolStatusTracker::Refresh()
{
	// The model and Slate are read on the game thread only; a change raised elsewhere is read at the next tick.
	if (!IsInGameThread())
	{
		return;
	}

	FScopeLock ScopeLock(&Lock);
	if (bFinished)
	{
		return;
	}

	const FDateTime Now = FDateTime::UtcNow();
	FSubmitToolStatus Status = BuildStatus(Now);
	File.Update(Status, Now);
	LastStatus = MoveTemp(Status);
}

FSubmitToolStatus FSubmitToolStatusTracker::BuildStatus(const FDateTime& InNow)
{
	using namespace UE::SubmitTool::StatusTracker::Private;

	FSubmitToolStatus Status;
	Status.ProcessId = FPlatformProcess::GetCurrentProcessId();
	Status.Mode = bHeadless ? TEXT("headless") : TEXT("gui");
	Status.Provider = Model.IsLoreMode() ? TEXT("Lore") : TEXT("Perforce");
	Status.StartedAt = StartedAt;

	const FCmdLineParameters& CmdLine = FCmdLineParameters::Get();
	CmdLine.GetValue(FSubmitToolCmdLine::P4Server, Status.Server);
	CmdLine.GetValue(FSubmitToolCmdLine::P4User, Status.User);
	CmdLine.GetValue(FSubmitToolCmdLine::P4Client, Status.Client);
	if (Model.IsLoreMode())
	{
		Status.Revision = Model.GetCLID();
	}
	else
	{
		Status.Change = ParseChangeNumber(Model.GetCLID());
	}
	Status.WindowHandle = GetWindowHandle();

	FString ActionRequest;
	FString FailedValidatorName;
	bool bOnlyExternal = false;
	FillValidators(Status, InNow, ActionRequest, FailedValidatorName, bOnlyExternal);
	FillPreflights(Status);
	FillShelf(Status, InNow);

	const ESubmitToolAppState AppState = FModelInterface::GetState();
	LastAppState = AppState;
	FSubmitToolStatusRules::FPhaseInputs PhaseInputs;
	PhaseInputs.AppState = AppState;
	PhaseInputs.SubmitOutcome = SubmitOutcome;
	PhaseInputs.bFinishedBySubmit = bFinishedBySubmit;
	PhaseInputs.bValidationRunningOrQueued = Model.IsValidationRunningOrQueued();
	PhaseInputs.bOnlyWaitingOnExternalWork = bOnlyExternal;
	Status.AppState = FSubmitToolStatusRules::LexAppState(AppState);
	Status.Phase = FSubmitToolStatusRules::DerivePhase(PhaseInputs);
	// The same conditions that enable the Submit button for a submit (SubmitToolWidget), with nothing left running. On a
	// locked-down stream the button requests an integration instead, unless the user is allowlisted.
	Status.bSubmittable = AppState == ESubmitToolAppState::WaitingUserInput
		&& !PhaseInputs.bValidationRunningOrQueued
		&& !(Model.IsIntegrationRequired() && !Model.LockdownStatus.bIsAllowlisted)
		&& !Model.IsPreflightRequestInProgress()
		&& !Model.IsSubmissionBlocked()
		&& !Model.IsLoreRefreshInFlight()
		&& (Model.IsCLValid() || Model.IsLorePushWithoutChanges());

	FSubmitToolStatusRules::FAttentionInputs AttentionInputs;
	AttentionInputs.Phase = Status.Phase;
	AttentionInputs.bSubmittable = Status.bSubmittable;
	AttentionInputs.bLastSubmitFailed = bLastSubmitFailed;
	AttentionInputs.ActionRequest = MoveTemp(ActionRequest);
	AttentionInputs.FailedValidatorName = MoveTemp(FailedValidatorName);
	AttentionInputs.DialogTitle = GetDialogTitle();
	const FSubmitToolStatusRules::FAttention Attention = FSubmitToolStatusRules::DeriveAttention(AttentionInputs);
	Status.bNeedsAttention = !Attention.Kind.IsEmpty();
	Status.AttentionKind = Attention.Kind;
	Status.AttentionReason = Attention.Reason;

	if (Status.Phase == TEXT("Submitted") && !Model.IsLoreMode())
	{
		Status.SubmittedChange = ParseChangeNumber(FConfiguration::Substitute(TEXT("$(SubmittedCL)")));
	}
	return Status;
}

uint64 FSubmitToolStatusTracker::GetWindowHandle()
{
	if (bHeadless || !FSlateApplication::IsInitialized())
	{
		return 0;
	}

	TSharedPtr<SWindow> MainWindow = Window.Pin();
	if (!MainWindow.IsValid())
	{
		// The main window is the regular top-level one; dialogs open as its native children. Looked up here rather than
		// taken from the UI at startup, where the tab that holds the UI is not yet in its window.
		for (const TSharedRef<SWindow>& TopLevelWindow : FSlateApplication::Get().GetTopLevelWindows())
		{
			if (TopLevelWindow->IsRegularWindow())
			{
				MainWindow = TopLevelWindow;
				Window = MainWindow;
				break;
			}
		}
	}

	if (MainWindow.IsValid())
	{
		if (const TSharedPtr<FGenericWindow> NativeWindow = MainWindow->GetNativeWindow())
		{
			return static_cast<uint64>(reinterpret_cast<UPTRINT>(NativeWindow->GetOSWindowHandle()));
		}
	}
	return 0;
}

FString FSubmitToolStatusTracker::GetDialogTitle() const
{
	using namespace UE::SubmitTool::StatusTracker::Private;

	if (!FSlateApplication::IsInitialized())
	{
		return FString();
	}

	FSlateApplication& SlateApplication = FSlateApplication::Get();
	// A modal dialog blocks the run; a dialog opened with ShowDialogAsync, such as the Jira login prompt, waits without blocking it.
	TSharedPtr<SWindow> Dialog = SlateApplication.GetActiveModalWindow();
	if (!Dialog.IsValid())
	{
		Dialog = FindTaggedWindow(SlateApplication.GetTopLevelWindows(), FDialogService::GetAsyncDialogTag());
	}
	if (!Dialog.IsValid())
	{
		return FString();
	}

	FString Title = Dialog->GetTitle().ToString();
	return Title.IsEmpty() ? FString(TEXT("A SubmitTool dialog is waiting for an answer.")) : Title;
}

void FSubmitToolStatusTracker::FillValidators(FSubmitToolStatus& OutStatus, const FDateTime& InNow, FString& OutActionRequest, FString& OutFailedValidatorName, bool& bOutOnlyExternal)
{
	using namespace UE::SubmitTool::StatusTracker::Private;

	bool bAnyRunningOrQueued = false;
	bool bAllExternal = true;
	bool bFailedIsRequired = false;
	for (const TWeakPtr<const FValidatorBase>& WeakValidator : Model.GetValidators())
	{
		const TSharedPtr<const FValidatorBase> Validator = WeakValidator.Pin();
		if (!Validator.IsValid())
		{
			continue;
		}

		// Counted before stealth validators are left out: their local work still keeps the run validating.
		if (Validator->GetIsRunningOrQueued())
		{
			bAnyRunningOrQueued = true;
			bAllExternal &= Validator->IsWaitingOnExternalWork();
		}

		// Stealth validators run without showing in the window, so a reader does not show them either.
		if (Validator->Definition->bIsStealthMode)
		{
			continue;
		}

		const EValidationStates State = Validator->GetState();
		FValidatorHistory& History = ValidatorHistory.FindOrAdd(Validator->GetValidatorNameId());
		// A rerun changes the validator's start time, even when it ends in the same state between two reads.
		const bool bNewRun = History.RunStart != Validator->GetStartTime();
		if (History.State != State || bNewRun)
		{
			History.RunStart = Validator->GetStartTime();
			if (State == EValidationStates::Running)
			{
				History.StartedAt = Validator->GetStartTime();
				History.FinishedAt.Reset();
				History.Message.Reset();
				History.bHasWarnings = false;
			}
			else if (IsTerminal(State))
			{
				// The finish is read a few times a second, so it is within that interval of the real one.
				History.FinishedAt = InNow;
				const TArray<FString> Warnings = Validator->GetWarningMessages();
				History.bHasWarnings = !Warnings.IsEmpty();
				// An optional validator logs its failures as warnings, so a failure without errors is described by its warnings.
				// With neither the message stays empty, written as null; the state already says it failed.
				const TArray<FString> Errors = IsFailed(State) ? Validator->GetErrorMessages() : TArray<FString>();
				History.Message = SummarizeMessages(!Errors.IsEmpty() ? Errors : Warnings);
			}
			else
			{
				History.StartedAt.Reset();
				History.FinishedAt.Reset();
				History.Message.Reset();
				History.bHasWarnings = false;
			}
			History.State = State;
		}

		FSubmitToolStatusValidator& Entry = OutStatus.Validators.AddDefaulted_GetRef();
		Entry.Id = Validator->GetValidatorNameId().ToString();
		Entry.Name = Validator->GetValidatorName();
		Entry.State = FSubmitToolStatusRules::LexValidatorState(State, History.bHasWarnings);
		Entry.bRequired = Validator->Definition->IsRequired;
		if (State == EValidationStates::Timeout)
		{
			Entry.FailureReason = TEXT("timeout");
		}
		else if (State == EValidationStates::Failed)
		{
			Entry.FailureReason = HeadlessEvents::LexFailureReason(Validator->GetFailureReason());
		}
		Entry.Message = State == EValidationStates::Queued ? Validator->GetQueuedStatusDetail() : History.Message;
		Entry.StartedAt = History.StartedAt;
		Entry.FinishedAt = History.FinishedAt;
		for (const FValidatorLink& Link : Validator->GetLinks())
		{
			Entry.Links.Add({ Link.Label, Link.Url });
		}

		if (Validator->GetIsRunningOrQueued() && OutActionRequest.IsEmpty())
		{
			OutActionRequest = Validator->GetOperatorActionRequest();
		}

		if (IsFailed(State) && (OutFailedValidatorName.IsEmpty() || (Entry.bRequired && !bFailedIsRequired)))
		{
			OutFailedValidatorName = Entry.Name;
			bFailedIsRequired = Entry.bRequired;
		}
	}
	bOutOnlyExternal = bAnyRunningOrQueued && bAllExternal;
}

void FSubmitToolStatusTracker::FillPreflights(FSubmitToolStatus& OutStatus) const
{
	const TSharedPtr<IPreflightService> PreflightService = Model.GetServiceProvider()->GetService<IPreflightService>();
	if (!PreflightService.IsValid())
	{
		return;
	}

	const FString& HordeServer = PreflightService->GetHordeServerAddress();
	for (const FPreflightData* Preflight : PreflightService->GetTaggedPreflights())
	{
		if (Preflight == nullptr)
		{
			continue;
		}

		// Shares the headless preflight_status reading, so both report the same state, outcome and step counts.
		const TSharedRef<FJsonObject> Fields = HeadlessEvents::MakePreflightStatusFields(*Preflight, HordeServer);
		FSubmitToolStatusPreflight& Entry = OutStatus.Preflights.AddDefaulted_GetRef();
		Entry.HordeServer = HordeServer;
		Entry.JobId = Preflight->ID;
		Entry.Url = Fields->GetStringField(TEXT("url"));
		Entry.Template = Preflight->TemplateId;
		if (Preflight->CreateTime > FDateTime(1970, 1, 1))
		{
			Entry.StartedAt = Preflight->CreateTime;
		}
		Entry.State = Fields->GetStringField(TEXT("state"));
		Fields->TryGetStringField(TEXT("outcome"), Entry.Outcome);
		Entry.StepsDone = static_cast<int32>(Fields->GetNumberField(TEXT("steps_done")));
		Entry.StepsTotal = static_cast<int32>(Fields->GetNumberField(TEXT("steps_total")));
	}
}

void FSubmitToolStatusTracker::FillShelf(FSubmitToolStatus& OutStatus, const FDateTime& InNow)
{
	const TSharedPtr<IChangelistService> ChangelistService = Model.GetServiceProvider()->GetService<IChangelistService>();
	// The model leaves Initializing once it has read the changelist and its shelf; before that, and while a fetch, shelve or
	// digest refresh runs, the shelf list is not settled and the last one read stays.
	const ESubmitToolAppState AppState = FModelInterface::GetState();
	const bool bChangelistRead = AppState != ESubmitToolAppState::None && AppState != ESubmitToolAppState::Initializing;
	if (!ChangelistService.IsValid() || Model.IsLoreMode() || !bChangelistRead || !ChangelistService->IsChangelistReady() || ChangelistService->HasP4OperationsRunning())
	{
		OutStatus.Shelf = Shelf;
		return;
	}

	const TArray<FSCFileRef>& ShelvedFiles = ChangelistService->GetShelvedFilesInCL();
	if (ShelvedFiles.IsEmpty())
	{
		// The last shelf stays cached: when the same files come back, as after a refresh that briefly empties the list, it is not a new shelf.
		bShelfRead = true;
		OutStatus.Shelf.Reset();
		return;
	}

	// Hashing first keeps the common case, an unchanged shelf, free of allocations.
	uint32 Signature = 0;
	for (const FSCFileRef& ShelvedFile : ShelvedFiles)
	{
		Signature = FCrc::StrCrc32(*ShelvedFile->GetDepotPath(), Signature);
		Signature = FCrc::StrCrc32(*ShelvedFile->GetFileType(), Signature);
		Signature = FCrc::StrCrc32(*ShelvedFile->GetShelvedDigest(), Signature);
		const int64 Action = static_cast<int64>(ShelvedFile->GetState()) | (ShelvedFile->IsMove() ? 0x100 : 0);
		Signature = FCrc::MemCrc32(&Action, sizeof(Action), Signature);
	}

	if (!Shelf.IsValid() || Shelf->Signature != Signature)
	{
		TSharedRef<FSubmitToolStatusShelf> NewShelf = MakeShared<FSubmitToolStatusShelf>();
		NewShelf->Signature = Signature;
		NewShelf->Files.Reserve(ShelvedFiles.Num());
		for (const FSCFileRef& ShelvedFile : ShelvedFiles)
		{
			NewShelf->Files.Add({ ShelvedFile->GetDepotPath(), UE::SubmitTool::StatusTracker::Private::LexFileAction(*ShelvedFile), ShelvedFile->GetFileType(), ShelvedFile->GetShelvedDigest() });
		}

		// Same files and actions: a digest read for the first time, or a type refresh, does not make it a new shelf; a digest
		// that differs from the last one known does, also when a reshelve cleared it in between.
		bool bNewContent = !Shelf.IsValid() || Shelf->Files.Num() != NewShelf->Files.Num();
		NewShelf->KnownDigests.Reserve(NewShelf->Files.Num());
		for (int32 Index = 0; Index < NewShelf->Files.Num(); ++Index)
		{
			const FSubmitToolStatusShelfFile& New = NewShelf->Files[Index];
			const FString* KnownDigest = !bNewContent ? &Shelf->KnownDigests[Index] : nullptr;
			if (KnownDigest != nullptr)
			{
				const FSubmitToolStatusShelfFile& Old = Shelf->Files[Index];
				bNewContent = Old.DepotFile != New.DepotFile || Old.Action != New.Action
					|| (!KnownDigest->IsEmpty() && !New.Digest.IsEmpty() && *KnownDigest != New.Digest);
			}
			NewShelf->KnownDigests.Add(New.Digest.IsEmpty() && KnownDigest != nullptr && !bNewContent ? *KnownDigest : New.Digest);
		}

		if (bNewContent)
		{
			// Digests a later, unchanged list would be compared with: only this list's own.
			for (int32 Index = 0; Index < NewShelf->Files.Num(); ++Index)
			{
				NewShelf->KnownDigests[Index] = NewShelf->Files[Index].Digest;
			}
			NewShelf->SeenAt = InNow;
			// The shelf found when the run first read the changelist was made before the run, at a time it does not know.
			if (bShelfRead)
			{
				NewShelf->ShelvedAt = InNow;
			}
		}
		else
		{
			NewShelf->SeenAt = Shelf->SeenAt;
			NewShelf->ShelvedAt = Shelf->ShelvedAt;
		}
		Shelf = MoveTemp(NewShelf);
	}
	bShelfRead = true;
	OutStatus.Shelf = Shelf;
}
