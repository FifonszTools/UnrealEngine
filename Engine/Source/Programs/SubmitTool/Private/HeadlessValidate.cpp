// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HeadlessValidate.h"

#include "Algo/AnyOf.h"
#include "Algo/Transform.h"
#include "Async/TaskGraphInterfaces.h"
#include "CommandLine/CmdLineParameters.h"
#include "Configuration/Configuration.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HeadlessEventStream.h"
#include "HeadlessEvents.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "Internationalization/Regex.h"
#include "Logging/SubmitToolLog.h"
#include "Logic/Services/Interfaces/IReviewService.h"
#include "Logic/JiraService.h"
#include "Logic/Services/Interfaces/ICredentialsService.h"
#include "Logic/Services/Interfaces/IDialogService.h"
#include "Logic/Services/Interfaces/IPreflightService.h"
#include "Logic/Services/Interfaces/ITelemetryService.h"
#include "Logic/TasksService.h"
#include "Logic/Validators/ValidatorBase.h"
#include "Logic/Validators/ValidatorDefinition.h"
#include "Lore/CrowdReviewService.h"
#include "Lore/HeadlessSubmitOutcome.h"
#include "Lore/LoreAttributes.h"
#include "Lore/LoreChangelistService.h"
#include "Lore/LoreReviewChoice.h"
#include "Lore/LoreOfficialBranch.h"
#include "Lore/LoreRuntime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Models/ModelInterface.h"
#include "Models/SubmitToolUserPrefs.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Stats/StatsSystem.h"


// Drives the model with no Slate application. Validators, their incremental caching, and their
// LogValidators output are identical to a GUI session - only the driver differs - so existing
// log tooling works unchanged on a headless run's -abslog. Returns an EValidateExitCode.
namespace HeadlessValidatePrivate
{
	void SetOfficialBranchFields(const TSharedRef<FJsonObject>& InEvent, const FLoreOfficialBranch& InOfficial)
	{
		InEvent->SetStringField(TEXT("official_branch"), InOfficial.Branch);
		InEvent->SetStringField(TEXT("official_stream"), InOfficial.Stream);
		InEvent->SetStringField(TEXT("official_depot_root"), InOfficial.DepotRoot);
		InEvent->SetStringField(TEXT("official_depot_root_source"), InOfficial.DepotRootSource);
		InEvent->SetStringField(TEXT("official_branch_source"), InOfficial.bPending ? TEXT("pending") : LexToString(InOfficial.Source));
		InEvent->SetStringField(TEXT("official_chain"), LexToString(InOfficial.ChainSource));
	}
}

int32 HeadlessValidateLoop(FModelInterface* ModelInterface, TFunctionRef<void(int32)> InBeforeDispose)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(HeadlessValidateLoop);

	FString EventsFilePath;
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::EventsFile, EventsFilePath);
	FHeadlessEventStream EventStream(EventsFilePath);
	FValidatorLogCapture ValidatorLog(EventsFilePath.IsEmpty() ? FString() : FPaths::Combine(FPaths::GetPath(EventsFilePath), TEXT("validator-logs")));

	if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::AlwaysShelve) && FSubmitToolUserPrefs::Get() != nullptr)
	{
		FSubmitToolUserPrefs::Get()->bAutoStompShelf = true;
		FSubmitToolUserPrefs::Save();
		UE_LOGF(LogSubmitTool, Display, "Headless -validate: saved the consent to shelve without asking.");
	}

	FString CLId;
	FCmdLineParameters::Get().GetValue(ModelInterface->IsLoreMode() ? FSubmitToolCmdLine::LoreRevision : FSubmitToolCmdLine::P4ChangeList, CLId);
	const FSubmitToolProviderSelection ProviderSelection = FCmdLineParameters::Get().GetProviderSelection();

	const TSharedPtr<ISTSourceControlService> SourceControlService = ModelInterface->GetServiceProvider()->GetService<ISTSourceControlService>();
	// The resolution session_start reported; result falls back to it when the session ended before the changelist state applied it.
	FLoreOfficialBranch SessionOfficial;
	const FString ProviderName = SourceControlService.IsValid() ? SourceControlService->GetProviderName() : FString();

	const bool bListValidators = FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::ListValidators);
	TArray<FName> SelectedIds;
	{
		TArray<FString> Ids;
		FCmdLineParameters::Get().GetValueArray(FSubmitToolCmdLine::Validators, Ids);
		for (const FString& Id : Ids)
		{
			SelectedIds.AddUnique(FName(*Id));
		}
	}
	const bool bPartial = !SelectedIds.IsEmpty();
	TArray<FString> SkippedAsFailed;
	FCmdLineParameters::Get().GetValueArray(FSubmitToolCmdLine::SkippedAsFailed, SkippedAsFailed);
	const TSharedRef<FTasksService> ValidationService = ModelInterface->GetValidationService().Pin().ToSharedRef();

	{
		TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("session_start"));
		Event->SetNumberField(TEXT("schema_version"), 1);
		Event->SetStringField(TEXT("tool"), TEXT("SubmitTool"));
		Event->SetStringField(TEXT("mode"), TEXT("validate"));
		Event->SetStringField(TEXT("provider"), ProviderName);
		Event->SetStringField(TEXT("provider_reason"), FSubmitToolProviderSelector::GetReasonName(ProviderSelection.Reason));
		Event->SetStringField(TEXT("cl"), CLId);
		Event->SetStringField(TEXT("state"), HeadlessEvents::LexAppState(FModelInterface::GetState()));
		if (ModelInterface->IsLoreMode())
		{
			const FLoreReviewChoice& ReviewChoice = ModelInterface->GetLoreReviewChoice();
			Event->SetBoolField(TEXT("create_review"), ReviewChoice.bCreateReview);
			Event->SetStringField(TEXT("create_review_source"), FLoreReviewChoiceResolver::GetSourceName(ReviewChoice.Source));
			constexpr double OfficialBranchWaitSeconds = 60.0;
			SessionOfficial = ModelInterface->WaitForLoreOfficialBranch(OfficialBranchWaitSeconds);
			const FLoreOfficialBranch& Official = SessionOfficial;
			HeadlessValidatePrivate::SetOfficialBranchFields(Event, Official);
			// A resolution still running is left to the submit gate, which refuses until it is known.
			const FString NoDepotRoot = Official.bAttempted ? FLoreChangelistService::EvaluateOfficialDepotRoot(ModelInterface->GetParameters().LoreParameters, Official) : FString();
			if (!NoDepotRoot.IsEmpty())
			{
				UE_LOGF(LogSubmitTool, Error, "Lore: %ls.", *NoDepotRoot);
				FModelInterface::SetErrorState();
			}
		}
		EventStream.Emit(Event);
	}

	// A real submit transitions through Submitting; a submit declined by a gate (incompatible files,
	// an unaccepted confirm) returns from StartSubmitProcess without ever reaching it. Tracking this
	// lets the submit-wait below tell "declined, never started" (NOT_SUBMITTED) from "started then
	// fell back" (SUBMIT_FAILED).
	bool bEnteredSubmitting = false;
	const FDelegateHandle StateChangedHandle = FModelInterface::OnStateChanged.AddLambda(
		[&EventStream, &bEnteredSubmitting](const ESubmitToolAppState InFrom, const ESubmitToolAppState InTo)
		{
			if (InTo == ESubmitToolAppState::Submitting)
			{
				bEnteredSubmitting = true;
			}
			TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("session_state"));
			Event->SetStringField(TEXT("from"), HeadlessEvents::LexAppState(InFrom));
			Event->SetStringField(TEXT("to"), HeadlessEvents::LexAppState(InTo));
			EventStream.Emit(Event);
		});

	// A selection's validators and the ones they depend on: what the run queues, reports and tallies.
	TSet<FName> Selection;
	TSet<FName> ReportedValidators;
	const FDelegateHandle SingleFinishedHandle = ModelInterface->AddSingleValidatorFinishedCallback(
		FOnSingleTaskFinished::FDelegate::CreateLambda([&EventStream, &ValidatorLog, &ReportedValidators, &Selection, &SelectedIds, bPartial, ValidationService](const FValidatorBase& InValidator)
		{
			// A selection reports only its own validators, also those that finish before validation starts or are cancelled by it.
			if (bPartial && !(Selection.IsEmpty() ? ValidationService->GetSelectionWithDependencies(SelectedIds) : Selection).Contains(InValidator.GetValidatorNameId()))
			{
				return;
			}
			ReportedValidators.Add(InValidator.GetValidatorNameId());
			EventStream.Emit(HeadlessEvents::MakeValidatorEvent(InValidator, &ValidatorLog));
		}));
	const FDelegateHandle LinkAddedHandle = ModelInterface->AddValidatorLinkCallback(
		FOnValidatorLinkAdded::FDelegate::CreateLambda([&EventStream](const FValidatorBase& InValidator, const FValidatorLink& InLink)
		{
			EventStream.Emit(HeadlessEvents::MakeValidatorLinkEvent(InValidator, InLink));
		}));

	// Raised only under -request-input. Stays subscribed through the submit phase, whose prompts are questions too.
	int32 InputRequestCount = 0;
	const TSharedRef<IDialogService> DialogService = ModelInterface->GetServiceProvider()->GetService<IDialogService>().ToSharedRef();
	const FDelegateHandle InputRequestedHandle = DialogService->OnInputRequested.AddLambda([&EventStream, &InputRequestCount](const FInputRequest& InRequest)
		{
			++InputRequestCount;
			EventStream.Emit(HeadlessEvents::MakeInputRequestEvent(InRequest));
		});

	const auto IsWaitingOnExternalWork = [&ValidationService]()
		{
			return Algo::AnyOf(ValidationService->GetTasks(), [](const TWeakPtr<const FValidatorBase>& InTask) { return InTask.IsValid() && InTask.Pin()->IsWaitingOnExternalWork(); });
		};

	const TSharedRef<IPreflightService> PreflightService = ModelInterface->GetServiceProvider()->GetService<IPreflightService>().ToSharedRef();
	TMap<FString, FString> LastPreflightStatus;
	const FDelegateHandle PreflightUpdateHandle = ModelInterface->AddPreflightUpdateCallback(FOnPreflightDataUpdated::FDelegate::CreateLambda(
		[&EventStream, &LastPreflightStatus, PreflightService, ModelInterface, &IsWaitingOnExternalWork](const TUniquePtr<FPreflightList>&, const TMap<FString, FPreflightData>&)
		{
			// Swarm up-votes fill the SwarmApproved tags only when the review is fetched, so it is refetched at each preflight fetch while the run waits.
			if (ModelInterface->IsSwarmServiceValid() && IsWaitingOnExternalWork())
			{
				ModelInterface->RefreshSwarmReview();
			}

			for (const FPreflightData* Preflight : PreflightService->GetTaggedPreflights())
			{
				const TSharedRef<FJsonObject> Fields = HeadlessEvents::MakePreflightStatusFields(*Preflight, PreflightService->GetHordeServerAddress());
				FString Signature;
				const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Signature);
				FJsonSerializer::Serialize(Fields, Writer);
				if (LastPreflightStatus.FindRef(Preflight->ID) == Signature)
				{
					continue;
				}
				LastPreflightStatus.Add(Preflight->ID, Signature);
				TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("preflight_status"));
				Event->Values.Append(Fields->Values);
				EventStream.Emit(Event);
			}
		}));

	double DeltaTime = 0.0;
	double LastTime = FPlatformTime::Seconds();
	const double StartTime = LastTime;
	constexpr float FrameTime = 1.0f / 30;
	constexpr double TimeoutSeconds = 7200.0;
	constexpr double SettleTimeoutSeconds = 120.0;
	constexpr double SubmitTimeoutSeconds = 600.0;
	// Files listed in result.files[]; a larger change sets files_truncated.
	constexpr int32 MaxResultFiles = 1000;

	// The Lore changelist service; null for Perforce.
	const TSharedPtr<FLoreChangelistService> LoreChangelist = ModelInterface->IsLoreMode()
		? StaticCastSharedPtr<FLoreChangelistService>(ModelInterface->GetServiceProvider()->GetService<IChangelistService>())
		: nullptr;
	bool bReviewPhaseTimedOut = false;
	bool bAttributePhaseTimedOut = false;
	// Time a task spent waiting on work outside SubmitTool, left out of TimeoutSeconds.
	double ExternalWaitSeconds = 0.0;
	double LastTimeoutCheck = StartTime;

	// Shared by the tick loops below so they cannot drift apart.
	const auto EndFrame = [&DeltaTime, &LastTime, FrameTime]()
	{
		FPlatformProcess::Sleep(FMath::Max<float>(0.f, FrameTime - static_cast<float>(FPlatformTime::Seconds() - LastTime)));
		DeltaTime = FPlatformTime::Seconds() - LastTime;
		LastTime = FPlatformTime::Seconds();
		UE::Stats::FStats::AdvanceFrame(false);
		FCoreDelegates::OnEndFrame.Broadcast();
	};

	bool bValidationStarted = false;
	// -request-review waits for the load-time Swarm fetch, so an existing review is never duplicated.
	bool bReviewRequestPending = FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::RequestReview);
	double ReviewWaitStart = 0.0;
	// Why -request-review made no review when the request never reached the model.
	FString ReviewWaitError;
	// True while validation is held for -request-review: until Swarm reports the CL's review, and while the review request's
	// shelve and Swarm calls run.
	const auto IsReviewRequestHolding = [&bReviewRequestPending, &ReviewWaitStart, &ReviewWaitError, ModelInterface, SettleTimeoutSeconds]()
		{
			if (ModelInterface->IsSwarmReviewRequestInFlight())
			{
				return true;
			}
			if (!bReviewRequestPending)
			{
				return false;
			}
			ReviewWaitStart = ReviewWaitStart > 0.0 ? ReviewWaitStart : FPlatformTime::Seconds();
			if (!ModelInterface->IsSwarmReviewPending())
			{
				bReviewRequestPending = false;
				if (ModelInterface->HasSwarmReview())
				{
					return false;
				}
				UE_LOGF(LogSubmitTool, Display, "Headless -validate: requesting a Swarm review.");
				ModelInterface->RequestSwarmReview(ModelInterface->GetSwarmTagUsers());
				return true;
			}
			if (FPlatformTime::Seconds() - ReviewWaitStart > SettleTimeoutSeconds)
			{
				UE_LOGF(LogSubmitTool, Error, "Headless -validate: Swarm did not report the CL's review within %.0fs; no review was requested.", SettleTimeoutSeconds);
				ReviewWaitError = FString::Printf(TEXT("Swarm did not report the changelist's review within %.0fs, so no review was requested."), SettleTimeoutSeconds);
				bReviewRequestPending = false;
				return false;
			}
			return true;
		};
	bool bListed = false;
	TArray<FName> UnknownIds;
	TArray<FString> UnknownSkippedAsFailed;
	bool bQueueFinished = false;
	const FDelegateHandle QueueFinishedHandle = ModelInterface->AddValidationFinishedCallback(
		FOnTaskFinished::FDelegate::CreateLambda([&bQueueFinished](bool) { bQueueFinished = true; }));

	EValidateExitCode ExitCode = EValidateExitCode::Passed;
	const TCHAR* Verdict = TEXT("GREEN");
	// The caller asked for machine-readable output; a verdict it cannot read would look like success.
	const bool bRunValidation = !EventStream.HasOpenFailed();
	if (!bRunValidation)
	{
		UE_LOGF(LogSubmitTool, Error, "Headless -validate: no events file, aborting before validation.");
		ExitCode = EValidateExitCode::SessionError;
		Verdict = TEXT("SESSION_ERRORED");
	}
	while (bRunValidation)
	{
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FTSTicker::GetCoreTicker().Tick(DeltaTime);

		const ESubmitToolAppState State = FModelInterface::GetState();
		if (State == ESubmitToolAppState::Errored)
		{
			UE_LOGF(LogSubmitTool, Error, "Headless -validate: session errored before validation completed; see the errors above.");
			ExitCode = EValidateExitCode::SessionError;
			Verdict = TEXT("SESSION_ERRORED");
			break;
		}
		if (IsEngineExitRequested())
		{
			UE_LOGF(LogSubmitTool, Error, "Headless -validate: exit requested before validation completed.");
			ExitCode = EValidateExitCode::SessionError;
			Verdict = TEXT("SESSION_ERRORED");
			break;
		}

		if (!bValidationStarted)
		{
			// WaitingUserInput is reached once the CL data is fetched and validators can run.
			if (State == ESubmitToolAppState::WaitingUserInput && !IsReviewRequestHolding() && ModelInterface->IsLoreReviewWithoutValidation())
			{
				UE_LOGF(LogSubmitTool, Display, "Headless -validate: nothing to commit or push, and no file changed since the branch's last validated revision; only the description is validated.");
			}
			if (State == ESubmitToolAppState::WaitingUserInput && !IsReviewRequestHolding())
			{
				if (bListValidators)
				{
					UE_LOGF(LogSubmitTool, Display, "Headless -validate: CL ready, listing validators.");
					EventStream.Emit(HeadlessEvents::MakeValidatorListEvent(*ValidationService));
					bListed = true;
					break;
				}
				UnknownIds = ValidationService->GetUnknownTaskIds(SelectedIds);
				if (!UnknownIds.IsEmpty())
				{
					UE_LOGF(LogSubmitTool, Error, "Headless -validate: -%ls names no validator: %ls.", *FSubmitToolCmdLine::Validators, *FString::JoinBy(UnknownIds, TEXT(", "), [](const FName& InId) { return InId.ToString(); }));
					ExitCode = EValidateExitCode::SessionError;
					Verdict = TEXT("SESSION_ERRORED");
					break;
				}
				TArray<FString> TaskIds;
				TArray<FString> TaskNames;
				for (const TWeakPtr<const FValidatorBase>& WeakValidator : ValidationService->GetTasks())
				{
					if (const TSharedPtr<const FValidatorBase> Validator = WeakValidator.Pin())
					{
						TaskIds.Add(Validator->GetValidatorNameId().ToString());
						TaskNames.Add(Validator->GetValidatorName());
					}
				}
				Algo::Transform(ValidationService->GetDisabledTaskIds(), TaskIds, [](const FName& InId) { return InId.ToString(); });
				UnknownSkippedAsFailed = GetUnmatchedEntries(SkippedAsFailed, TaskIds, TaskNames);
				if (!UnknownSkippedAsFailed.IsEmpty())
				{
					UE_LOGF(LogSubmitTool, Error, "Headless -validate: -%ls names no configured validator: %ls. Each entry must match a loaded validator's id or name, which -%ls lists, or a disabled validator's id.", *FSubmitToolCmdLine::SkippedAsFailed, *FString::Join(UnknownSkippedAsFailed, TEXT(", ")), *FSubmitToolCmdLine::ListValidators);
					ExitCode = EValidateExitCode::SessionError;
					Verdict = TEXT("SESSION_ERRORED");
					break;
				}
				UE_LOGF(LogSubmitTool, Display, "Headless -validate: CL ready, starting validation.");
				EventStream.Emit(FHeadlessEventStream::MakeEvent(TEXT("validation_start")));
				Selection = ValidationService->GetSelectionWithDependencies(SelectedIds);
				// A queue that finished before validation started, such as a startup Tag re-run, does not end this run.
				bQueueFinished = false;
				ModelInterface->ValidateChangelist(SelectedIds);
				bValidationStarted = true;
			}
		}
		else if (bQueueFinished || !ModelInterface->IsValidationRunningOrQueued())
		{
			// bQueueFinished is the normal signal, but FTasksService only broadcasts it on a
			// running->idle transition. If ValidateChangelist queued nothing - an already-green
			// re-run (incremental cache), every validator Not_Applicable, or a stream with no
			// validators - that transition never happens, so also treat "nothing running or
			// queued" as done. Otherwise a genuinely green CL would spin to the 2h timeout.
			break;
		}

		const double Now = FPlatformTime::Seconds();
		if (IsWaitingOnExternalWork())
		{
			ExternalWaitSeconds += Now - LastTimeoutCheck;
		}
		LastTimeoutCheck = Now;
		if (Now - StartTime - ExternalWaitSeconds > TimeoutSeconds)
		{
			UE_LOGF(LogSubmitTool, Error, "Headless -validate: timed out after %.0fs, not counting %.0fs waiting on a preflight.", TimeoutSeconds, ExternalWaitSeconds);
			ModelInterface->CancelValidations();
			ExitCode = EValidateExitCode::Timeout;
			Verdict = TEXT("TIMEOUT");
			break;
		}

		EndFrame();
	}

	// The GUI does this on focus gain; headless never regains focus and would report a stale green.
	if (ExitCode == EValidateExitCode::Passed && !bListed)
	{
		ModelInterface->CheckForFileEdits();
	}

	// Unsubscribe the validator callbacks BEFORE teardown: Dispose()'s cancellations rebroadcast
	// task-finished for every task, which would land teardown noise in the stream after the result
	// event and break the "last line is the result" contract. OnStateChanged stays subscribed
	// through the submit phase (so those transitions are captured) and is removed just before the
	// result event below.
	ModelInterface->RemoveValidationFinishedCallback(QueueFinishedHandle);
	ModelInterface->RemoveSingleValidatorFinishedCallback(SingleFinishedHandle);
	ModelInterface->RemoveValidatorLinkCallback(LinkAddedHandle);
	ModelInterface->RemovePreflightUpdateCallback(PreflightUpdateHandle);

	// A tag skip (EvaluateTagSkip) sets Skipped without a finish broadcast; its event carries the reason it logged.
	if (!bListed && bValidationStarted)
	{
		for (const TWeakPtr<const FValidatorBase>& WeakValidator : ModelInterface->GetValidators())
		{
			const TSharedPtr<const FValidatorBase> Validator = WeakValidator.Pin();
			if (Validator.IsValid() && Validator->GetState() == EValidationStates::Skipped && !ReportedValidators.Contains(Validator->GetValidatorNameId())
				&& (!bPartial || Selection.Contains(Validator->GetValidatorNameId())))
			{
				EventStream.Emit(HeadlessEvents::MakeValidatorEvent(*Validator, &ValidatorLog));
			}
		}
	}

	// Tallied even on timeout/session error. Not-applicable/disabled are listed and counted in Skipped.
	int32 RequiredFailed = 0;
	int32 RequiredNotPassed = 0;
	int32 OptionalFailed = 0;
	int32 Skipped = 0;
	// Validators the -accept-failed gate must clear: anything Failed/Timeout or a skip listed in -skipped-as-failed,
	// plus anything that would get a tab in the failed-validations window (NeedsSubmitDecision).
	TArray<TPair<FString, FString>> SubmitBlockers; // (name, id)
	TArray<FString> FailedValidatorNames;
	TArray<TSharedPtr<FJsonValue>> ValidatorSummaries;
	UE_LOGF(LogSubmitTool, Display, "=== VALIDATE RESULTS ===");
	for (const TWeakPtr<const FValidatorBase>& WeakValidator : ModelInterface->GetValidators())
	{
		const TSharedPtr<const FValidatorBase> Validator = WeakValidator.Pin();
		if (!Validator.IsValid())
		{
			continue;
		}
		const EValidationStates ValidatorState = Validator->GetState();
		// A listing ran nothing; a selection reports only its validators and the ones they depend on.
		if (bListed)
		{
			UE_LOGF(LogSubmitTool, Display, "VALIDATOR: [LISTED] [%ls] %ls | %ls", Validator->Definition->IsRequired ? TEXT("required") : TEXT("optional"), *Validator->GetValidatorName(), *Validator->GetValidatorNameId().ToString());
			continue;
		}
		if (bPartial && !Selection.Contains(Validator->GetValidatorNameId()))
		{
			continue;
		}
		const bool bRequired = Validator->Definition->IsRequired;
		TSharedRef<FJsonObject> Summary = MakeShared<FJsonObject>();
		Summary->SetStringField(TEXT("id"), Validator->GetValidatorNameId().ToString());
		Summary->SetStringField(TEXT("name"), Validator->GetValidatorName());
		Summary->SetStringField(TEXT("state"), HeadlessEvents::LexValidationState(ValidatorState));
		Summary->SetBoolField(TEXT("required"), bRequired);
		ValidatorSummaries.Add(MakeShared<FJsonValueObject>(Summary));
		if (ValidatorState == EValidationStates::Not_Applicable || ValidatorState == EValidationStates::Disabled)
		{
			++Skipped;
			continue;
		}
		const FString ValidatorId = Validator->GetValidatorNameId().ToString();
		const FValidatorTally Tally = TallyValidator(ValidatorState, bRequired, Validator->NeedsSubmitDecision(), ValidatorId, Validator->GetValidatorName(), SkippedAsFailed);
		RequiredNotPassed += Tally.bRequiredNotPassed || (Validator->Definition->bRequireCompleteWhenOptional && (Validator->GetIsRunningOrQueued() || ValidatorState == EValidationStates::Not_Run)) ? 1 : 0;
		RequiredFailed += Tally.bRequiredFailed ? 1 : 0;
		OptionalFailed += Tally.bOptionalFailed ? 1 : 0;
		if (Tally.IsFailed())
		{
			FailedValidatorNames.Add(Validator->GetValidatorName());
		}
		if (Tally.bSubmitBlocker)
		{
			SubmitBlockers.Emplace(Validator->GetValidatorName(), ValidatorId);
		}
		UE_LOGF(LogSubmitTool, Display, "VALIDATOR: [%ls] [%ls] %ls | %ls",
			Tally.Label,
			bRequired ? TEXT("required") : TEXT("optional"),
			*Validator->GetValidatorName(),
			*Validator->GetStatusText());
	}

	// Derive the verdict from the SAME authoritative check the GUI's submit gate uses
	// (FModelInterface::IsCLValid -> FTasksService::GetIsRunSuccessful): every required validator
	// must have passed - which, unlike a naive Failed/Timeout count, also rejects a required
	// validator left Not_Run because an upstream dependency failed - and any optional validator
	// flagged bRequireCompleteWhenOptional must have completed. The Failed/Timeout tally above is
	// for the human-readable table only. Timeout/session-error keep the code already set in the
	// loop but now carry the same per-validator detail.
	// Sampled once here: the submit phase below re-runs CheckForFileEdits, so a later call can differ
	// and the result event would carry a verdict and a submittable flag taken from different states.
	const bool bSubmittable = !bListed && !bPartial && ModelInterface->IsCLValid();
	if (ExitCode == EValidateExitCode::Passed && bListed)
	{
		Verdict = TEXT("LISTED");
	}
	else if (ExitCode == EValidateExitCode::Passed)
	{
		// IsCLValid counts the validators left out of a selection, so a selection is judged on its own validators.
		if (bPartial ? RequiredNotPassed > 0 : !bSubmittable)
		{
			ExitCode = EValidateExitCode::RequiredFailed;
			Verdict = TEXT("VALIDATION_FAILED");
			if (RequiredFailed == 0)
			{
				UE_LOGF(LogSubmitTool, Warning, "A required validator did not pass or did not complete (see the table above); the CL is not submittable.");
			}
		}
		else if (OptionalFailed > 0)
		{
			ExitCode = EValidateExitCode::OptionalFailed;
			Verdict = TEXT("GREEN_WITH_WARNINGS");
		}
	}
	// Code that still fails needs fixing before any question is worth answering.
	if (ExitCode == EValidateExitCode::RequiredFailed && InputRequestCount > 0 && GetPreflightReadiness(*ValidationService) == EPreflightReadiness::Ready)
	{
		ExitCode = EValidateExitCode::NeedsInput;
		Verdict = TEXT("NEEDS_INPUT");
	}
	UE_LOGF(LogSubmitTool, Display, "VALIDATE_RESULT: %ls (required-failed=%d, optional-failed=%d, skipped=%d). Exit %d.",
		Verdict, RequiredFailed, OptionalFailed, Skipped, static_cast<int32>(ExitCode));

	// -auto-submit: submit when the CL is valid (exit 0/1). Required failures never reach here
	// (exit 2). Any optional validator that failed must be explicitly accepted via -accept-failed
	// (the auditable equivalent of the GUI's confirm-failed-validations checkbox). Streams in
	// hardcore lockdown need the integration flow, which stays GUI-only.
	FString SubmittedCL;
	// result.failure_reason (Lore): why -auto-submit did not submit.
	FString FailureReason;
	bool bLoreSubmitInFlight = false;
	if (LoreChangelist.IsValid())
	{
		// The push is the submit; the change request gets its own phase and deadline below.
		LoreChangelist->SetCompleteSubmitAtPush(true);
	}
	if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::AutoSubmit) && (ExitCode == EValidateExitCode::Passed || ExitCode == EValidateExitCode::OptionalFailed))
	{
		TArray<FString> AcceptedFailures;
		FCmdLineParameters::Get().GetValueArray(FSubmitToolCmdLine::AcceptFailed, AcceptedFailures);

		bool bEligible = true;
		for (const TPair<FString, FString>& Blocker : SubmitBlockers)
		{
			// Matched as -skipped-as-failed matches, ignoring case.
			if (!AcceptedFailures.ContainsByPredicate([&Blocker](const FString& InAccepted) { return InAccepted.Equals(Blocker.Key, ESearchCase::IgnoreCase) || InAccepted.Equals(Blocker.Value, ESearchCase::IgnoreCase); }))
			{
				UE_LOGF(LogSubmitTool, Warning,
					"Headless -auto-submit: '%ls' requires operator confirmation and is not in -accept-failed; not submitting.",
					*Blocker.Key);
				bEligible = false;
				FailureReason = TEXT("not_accepted");
			}
		}
		// Allowlisted submitters on a hardcore-locked stream still submit directly, same as the GUI.
		if (ModelInterface->IsIntegrationRequired() && !ModelInterface->LockdownStatus.bIsAllowlisted)
		{
			UE_LOGF(LogSubmitTool, Error, "Headless -auto-submit: stream lockdown requires the integration flow; not submitting.");
			bEligible = false;
			FailureReason = TEXT("integration_required");
		}

		// Only submit from a genuinely idle/ready state. A swarm or jira request loaded with the CL
		// can still be in flight (FModelInterface::Tick moves WaitingUserInput -> P4BlockingOperation
		// while it runs), and StartSubmitProcess from there desyncs the state machine and trips a
		// check(). Give any such request a bounded chance to settle first.
		if (bEligible && FModelInterface::GetState() != ESubmitToolAppState::WaitingUserInput)
		{
			UE_LOGF(LogSubmitTool, Display, "Headless -auto-submit: waiting for blocking operations to settle before submitting...");
			const double SettleDeadline = FPlatformTime::Seconds() + SettleTimeoutSeconds;
			LastTime = FPlatformTime::Seconds();
			while (FModelInterface::GetState() != ESubmitToolAppState::WaitingUserInput
				&& FModelInterface::GetState() != ESubmitToolAppState::Errored
				&& FPlatformTime::Seconds() < SettleDeadline)
			{
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				FTSTicker::GetCoreTicker().Tick(DeltaTime);
				EndFrame();
			}
			if (FModelInterface::GetState() != ESubmitToolAppState::WaitingUserInput)
			{
				UE_LOGF(LogSubmitTool, Error,
					"Headless -auto-submit: app not in a submittable state ('%ls'); not submitting.",
					HeadlessEvents::LexAppState(FModelInterface::GetState()));
				bEligible = false;
				FailureReason = TEXT("not_ready");
			}
		}

		if (bEligible)
		{
			bool bSubmitDone = false;
			FSubmitResult SubmitResult;
			bool bSubmitAborted = false;
			bool bPresubmitFailed = false;
			const FDelegateHandle SubmitHandle = ModelInterface->SubmitFinishedCallback.AddLambda(
				[&bSubmitDone, &SubmitResult](const FSubmitResult& InResult) { bSubmitDone = true; SubmitResult = InResult; });

			// A failing presubmit operation leaves the app in Submitting with NO SubmitFinishedCallback
			// (OnPresubmitOperationsComplete just logs + ResetStates), which the state check below can't
			// see. Watch the presubmit queue directly so we stop instead of burning the whole timeout.
			FDelegateHandle PresubmitHandle;
			TSharedPtr<FTasksService> PresubmitOps = ModelInterface->GetPreSubmitOperationsService().Pin();
			if (PresubmitOps.IsValid())
			{
				PresubmitHandle = PresubmitOps->OnTasksQueueFinished.Add(
					FOnTaskFinished::FDelegate::CreateLambda([&bPresubmitFailed](bool bPresubmitValid) { if (!bPresubmitValid) { bPresubmitFailed = true; } }));
			}

			EventStream.Emit(FHeadlessEventStream::MakeEvent(TEXT("submit_start")));
			UE_LOGF(LogSubmitTool, Display, "Headless -auto-submit: verdict %ls, proceeding with submission.", Verdict);
			// A change request only submit creates or updates the change request inside the submit, so it gets that phase's deadline too.
			double SubmitDeadlineSeconds = SubmitTimeoutSeconds;
			if (ModelInterface->IsLoreReviewOnly())
			{
				const TSharedPtr<IReviewService> Reviewer = ModelInterface->GetServiceProvider()->GetService<IReviewService>();
				SubmitDeadlineSeconds += FHeadlessSubmitOutcomeMapper::GetReviewPhaseDeadlineSeconds(ModelInterface->GetParameters().LoreParameters.RequestTimeoutSeconds,
					FCrowdReviewService::GetMaxRequestsPerCreate(true, Reviewer.IsValid() ? Reviewer->GetUsersInSwarmTag().Num() : 0));
			}
			// Same entry the GUI auto-submit path uses.
			ModelInterface->StartSubmitProcess(/*bSkipShelfDialog*/ true);

			const double SubmitStart = FPlatformTime::Seconds();
			LastTime = FPlatformTime::Seconds();
			bool bWriteWaitLogged = false;
			while (!bSubmitDone && !bPresubmitFailed)
			{
				const double Elapsed = FPlatformTime::Seconds() - SubmitStart;
				if (Elapsed >= SubmitDeadlineSeconds)
				{
					// A LoreCore commit or push cannot be cancelled; exiting under it could cut it halfway,
					// so it gets a bounded extra wait and its outcome is still reported.
					const bool bLoreWrite = ModelInterface->IsLoreSubmitInFlight();
					if (!bLoreWrite || Elapsed >= SubmitDeadlineSeconds + FLoreChangelistService::ShutdownWriteWaitSeconds)
					{
						break;
					}
					if (!bWriteWaitLogged)
					{
						bWriteWaitLogged = true;
						UE_LOGF(LogSubmitTool, Warning, "Headless -auto-submit: the submit did not finish within %.0fs; a Lore commit or push is still running, waiting up to %.0fs more for it.",
							SubmitDeadlineSeconds, FLoreChangelistService::ShutdownWriteWaitSeconds);
					}
				}
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				FTSTicker::GetCoreTicker().Tick(DeltaTime);

				// A submit can also fall back to an idle/errored state without broadcasting the
				// callback; catch that too rather than waiting out the timeout.
				const ESubmitToolAppState SubmitState = FModelInterface::GetState();
				if (!bSubmitDone && (SubmitState == ESubmitToolAppState::WaitingUserInput || SubmitState == ESubmitToolAppState::Errored))
				{
					// A submit declined before Submitting leaves the state it was already in, which is not
					// an abort; the NOT_SUBMITTED path below reports it.
					if (bEnteredSubmitting)
					{
						bSubmitAborted = true;
						UE_LOGF(LogSubmitTool, Warning,
							"Headless -auto-submit: submission aborted before completion (state '%ls'); not waiting for the timeout.",
							HeadlessEvents::LexAppState(SubmitState));
					}
					break;
				}

				EndFrame();
			}
			ModelInterface->SubmitFinishedCallback.Remove(SubmitHandle);
			if (PresubmitOps.IsValid())
			{
				PresubmitOps->OnTasksQueueFinished.Remove(PresubmitHandle);
			}
			// The HTTP flush before exit waits for every request without a limit.
			if (!bSubmitDone && bEnteredSubmitting && LoreChangelist.IsValid() && LoreChangelist->GetLastSubmitReviewOnly())
			{
				if (const TSharedPtr<IReviewService> TimedOutReviewService = ModelInterface->GetServiceProvider()->GetService<IReviewService>())
				{
					bReviewPhaseTimedOut = true;
					UE_LOGF(LogSubmitTool, Error, "Headless -auto-submit: the change request was not created or updated within %.0fs; cancelling its requests.", SubmitDeadlineSeconds);
					TimedOutReviewService->CancelOperations();
				}
			}

			if (bSubmitDone || bPresubmitFailed || bSubmitAborted)
			{
				// A submit that never reported its end has no p4 messages; the error names where it stopped.
				TArray<FString> SubmitErrors = SubmitResult.Errors;
				if (!bSubmitDone)
				{
					SubmitErrors.Add(bPresubmitFailed
						? FString(TEXT("Presubmit operations failed, so the changelist was not submitted."))
						: FString::Printf(TEXT("The submit stopped before it reported an outcome (state '%s')."), HeadlessEvents::LexAppState(FModelInterface::GetState())));
				}
				TSharedRef<FJsonObject> Finished = FHeadlessEventStream::MakeEvent(TEXT("submit_finished"));
				Finished->SetStringField(TEXT("outcome"), HeadlessEvents::LexSubmitOutcome(SubmitResult.Outcome));
				Finished->SetArrayField(TEXT("errors"), HeadlessEvents::MakeStringArray(SubmitErrors));
				EventStream.Emit(Finished);
			}

			FHeadlessSubmitObservation Observation;
			Observation.bEnteredSubmitting = bEnteredSubmitting;
			Observation.bSubmitDone = bSubmitDone;
			Observation.bSubmitSuccess = bSubmitDone && SubmitResult.Outcome == ESubmitOutcome::Submitted;
			Observation.bDryRun = bSubmitDone && SubmitResult.Outcome == ESubmitOutcome::DryRun;
			Observation.bShelfNotRestored = bSubmitDone && SubmitResult.bShelfNotRestored;
			Observation.bSubmitAborted = bSubmitAborted;
			Observation.bPresubmitFailed = bPresubmitFailed;
			Observation.bLoreSubmitInFlight = ModelInterface->IsLoreSubmitInFlight();
			Observation.bLorePushed = LoreChangelist.IsValid() && LoreChangelist->GetLastSubmitResult().bPushed;
			Observation.bLoreMode = LoreChangelist.IsValid();
			Observation.bLoreCommitOnly = LoreChangelist.IsValid() && !ModelInterface->GetLorePushOnSubmit();
			// Read only once Submitting began: a submit refused before it leaves the last submit's value.
			Observation.bLoreReviewOnly = LoreChangelist.IsValid() && bEnteredSubmitting && LoreChangelist->GetLastSubmitReviewOnly();
			Observation.LoreFailure = LoreChangelist.IsValid() ? LoreChangelist->GetLastSubmitResult().Failure : ELoreSubmitFailure::None;
			bLoreSubmitInFlight = Observation.bLoreSubmitInFlight;
			FReviewOutcome SubmitReviewOutcome;
			if (LoreChangelist.IsValid() && Observation.bLorePushed && LoreChangelist->IsReviewPhaseInFlight())
			{
				const TSharedPtr<IReviewService> PhaseReviewer = ModelInterface->GetServiceProvider()->GetService<IReviewService>();
				const double ReviewDeadlineSeconds = FHeadlessSubmitOutcomeMapper::GetReviewPhaseDeadlineSeconds(
					ModelInterface->GetParameters().LoreParameters.RequestTimeoutSeconds,
					FCrowdReviewService::GetMaxRequestsPerCreate(ModelInterface->GetParameters().LoreParameters.bUpdateReviewOnResubmit, PhaseReviewer.IsValid() ? PhaseReviewer->GetUsersInSwarmTag().Num() : 0));
				UE_LOGF(LogSubmitTool, Display, "Headless -auto-submit: revision %ls is pushed; creating its change request (up to %.0fs).",
					*LoreChangelist->GetLastSubmitResult().Revision, ReviewDeadlineSeconds);
				const double ReviewStart = FPlatformTime::Seconds();
				LastTime = FPlatformTime::Seconds();
				while (LoreChangelist->IsReviewPhaseInFlight() && FPlatformTime::Seconds() - ReviewStart < ReviewDeadlineSeconds)
				{
					FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
					FTSTicker::GetCoreTicker().Tick(DeltaTime);
					EndFrame();
				}
				if (LoreChangelist->IsReviewPhaseInFlight())
				{
					bReviewPhaseTimedOut = true;
					UE_LOGF(LogSubmitTool, Error, "Headless -auto-submit: the change request was not created within %.0fs; cancelling its requests.", ReviewDeadlineSeconds);
					if (const TSharedPtr<IReviewService> PhaseReviewService = ModelInterface->GetServiceProvider()->GetService<IReviewService>())
					{
						PhaseReviewService->CancelOperations();
					}
				}
			}
			// After the change request: its id is one of the subjects. Also after a -commit-only commit.
			if (LoreChangelist.IsValid() && LoreChangelist->IsAttributePhaseInFlight())
			{
				const FLoreParameters& LoreParameters = ModelInterface->GetParameters().LoreParameters;
				const double AttributeDeadlineSeconds = FLoreAttributeService::GetMaxDurationSeconds(LoreParameters.RequestTimeoutSeconds, LoreParameters.AttributeMaxAttempts,
					LoreParameters.bWriteTagAttributesOnChangeRequest ? 3 : 1);
				UE_LOGF(LogSubmitTool, Display, "Headless -auto-submit: recording the tags as attributes (up to %.0fs).", AttributeDeadlineSeconds);
				const double AttributeStart = FPlatformTime::Seconds();
				LastTime = FPlatformTime::Seconds();
				while (LoreChangelist->IsAttributePhaseInFlight() && FPlatformTime::Seconds() - AttributeStart < AttributeDeadlineSeconds)
				{
					FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
					FTSTicker::GetCoreTicker().Tick(DeltaTime);
					EndFrame();
				}
				if (LoreChangelist->IsAttributePhaseInFlight())
				{
					bAttributePhaseTimedOut = true;
					UE_LOGF(LogSubmitTool, Warning, "Headless -auto-submit: the tag attributes were not recorded within %.0fs; cancelling their requests.", AttributeDeadlineSeconds);
					if (const TSharedPtr<FLoreAttributeService> PhaseAttributeService = ModelInterface->GetServiceProvider()->GetService<FLoreAttributeService>())
					{
						PhaseAttributeService->CancelOperations();
					}
				}
			}
			if (Observation.IsSubmitted())
			{
				// The submitted CL number is the RENUMBERED post-submit change, published as
				// $(SubmittedCL). GetCLID() would report the stale pending number, so if the
				// substitution is unresolved, omit submitted_cl rather than emit a wrong value.
				// OnSubmitOperationComplete publishes "0" when p4 reported no submittedChange, so a
				// resolved substitution is not by itself a usable CL number.
				SubmittedCL = FConfiguration::Substitute(TEXT("$(SubmittedCL)"));
				if (Observation.bLorePushed)
				{
					// The pushed revision itself, also when the submit callback did not publish it.
					SubmittedCL = LoreChangelist->GetLastSubmitResult().Revision;
				}
				const bool bIsLoreRevision = ModelInterface->IsLoreMode() && FCmdLineParameters::IsLoreRevisionId(SubmittedCL);
				if (!bIsLoreRevision && (!SubmittedCL.IsNumeric() || SubmittedCL == TEXT("0")))
				{
					UE_LOGF(LogSubmitTool, Warning, "Headless -auto-submit: submitted, but the renumbered CL could not be resolved; omitting submitted_cl.");
					SubmittedCL.Reset();
				}
				const TSharedPtr<IReviewService> SubmitReviewService = ModelInterface->IsLoreMode() ? ModelInterface->GetServiceProvider()->GetService<IReviewService>() : nullptr;
				SubmitReviewOutcome = SubmitReviewService.IsValid() ? SubmitReviewService->GetLastOutcome() : FReviewOutcome();
				Observation.bReviewAttempted = SubmitReviewOutcome.bAttempted;
				Observation.bReviewSucceeded = SubmitReviewOutcome.bSucceeded;
			}

			const FHeadlessSubmitOutcome Outcome = FHeadlessSubmitOutcomeMapper::Map(Observation);
			ExitCode = Outcome.ExitCode;
			Verdict = Outcome.Verdict;
			FailureReason = FHeadlessSubmitOutcomeMapper::GetSubmitFailureReason(Observation);
			switch (ExitCode)
			{
			case EValidateExitCode::DryRun:
				UE_LOGF(LogSubmitTool, Display, "VALIDATE_RESULT: DRY_RUN - reached the p4 submit and did not run it. Exit 10.");
				break;
			case EValidateExitCode::ReviewFailed:
				UE_LOGF(LogSubmitTool, Error, "VALIDATE_RESULT: SUBMITTED_REVIEW_FAILED revision %ls; create the change request by hand: %ls. Exit 8.",
					*SubmittedCL, *SubmitReviewOutcome.FallbackCreateUrl);
				break;
			case EValidateExitCode::Passed:
				if (Observation.bLoreReviewOnly)
				{
					UE_LOGF(LogSubmitTool, Display, "VALIDATE_RESULT: REVIEW_UPDATED change request of revision %ls. Exit 0.", *LoreChangelist->GetLastSubmitResult().Revision);
					break;
				}
				if (!Observation.IsSubmitted())
				{
					UE_LOGF(LogSubmitTool, Display, "VALIDATE_RESULT: COMMITTED revision %ls locally, not pushed (-%ls). Exit 0.",
						*ModelInterface->GetLoreUnpushedRevision(), *FSubmitToolCmdLine::CommitOnly);
					break;
				}
				UE_LOGF(LogSubmitTool, Display, "VALIDATE_RESULT: SUBMITTED%ls. Exit 0.",
					SubmittedCL.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" CL %ls"), *SubmittedCL));
				break;
			case EValidateExitCode::NotSubmitted:
				// StartSubmitProcess declined before ever entering Submitting (a submit-time gate such
				// as incompatible files or an unaccepted confirm). Nothing was submitted.
				FailureReason = ModelInterface->GetLastLoreSubmitRefusal().IsEmpty() ? TEXT("declined") : TEXT("submit_refused");
				UE_LOGF(LogSubmitTool, Warning, "VALIDATE_RESULT: NOT_SUBMITTED - submission declined before it started (see reasons above). Exit 6.");
				break;
			default:
				if (bLoreSubmitInFlight)
				{
					UE_LOGF(LogSubmitTool, Error, "Headless -auto-submit: a Lore commit or push is still running; its outcome is not reported here. Check 'lore status' and the branch on the remote.");
				}
				UE_LOGF(LogSubmitTool, Error, "VALIDATE_RESULT: %ls - see errors above. Exit 5.", Verdict);
				break;
			}
		}
		else if (FModelInterface::GetState() == ESubmitToolAppState::Errored)
		{
			ExitCode = EValidateExitCode::SessionError;
			Verdict = TEXT("SESSION_ERRORED");
			UE_LOGF(LogSubmitTool, Error, "VALIDATE_RESULT: SESSION_ERRORED - the app errored before submission. Exit 3.");
		}
		else
		{
			// Distinct from Passed so an exit-code-only caller can't mistake a declined submit
			// (integration required, a blocker not in -accept-failed, or the app never settled) for
			// a completed one: under -auto-submit, exit 0 then means SUBMITTED and nothing else.
			ExitCode = EValidateExitCode::NotSubmitted;
			Verdict = TEXT("NOT_SUBMITTED");
			UE_LOGF(LogSubmitTool, Warning, "VALIDATE_RESULT: NOT_SUBMITTED - validation passed but -auto-submit did not submit (see reasons above). Exit 6.");
		}
	}

	FModelInterface::OnStateChanged.Remove(StateChangedHandle);
	DialogService->OnInputRequested.Remove(InputRequestedHandle);

	{
		// One-line human/LLM recap alongside the structured fields, so a consumer can act on the
		// last line alone without joining the per-validator events.
		const FString FailedNames = FString::Join(FailedValidatorNames, TEXT(", "));
		FString Summary = FString::Printf(TEXT("%ls (exit %d): %d required + %d optional validator(s) failed, %d skipped"),
			Verdict, static_cast<int32>(ExitCode), RequiredFailed, OptionalFailed, Skipped);
		if (!FailedNames.IsEmpty())
		{
			Summary += FString::Printf(TEXT(" [%ls]"), *FailedNames);
		}
		if (!SubmittedCL.IsEmpty())
		{
			Summary += FString::Printf(TEXT("; submitted as CL %ls"), *SubmittedCL);
		}
		else if (!ModelInterface->GetLoreUnpushedRevision().IsEmpty())
		{
			Summary += FString::Printf(TEXT("; revision %ls is committed locally, not pushed"), *ModelInterface->GetLoreUnpushedRevision());
		}
		const bool bLorePushed = LoreChangelist.IsValid() && LoreChangelist->GetLastSubmitResult().bPushed;
		if (bLorePushed && LoreChangelist->GetLastSubmitPushesEarlierRevisions())
		{
			Summary += TEXT("; the push also published earlier local revisions");
		}
		if (LoreChangelist.IsValid() && !LoreChangelist->GetLastSubmitResult().Warnings.IsEmpty())
		{
			Summary += FString::Printf(TEXT("; %d submit warning(s)"), LoreChangelist->GetLastSubmitResult().Warnings.Num());
		}
		const TSharedPtr<FLoreAttributeService> AttributeService = LoreChangelist.IsValid() ? ModelInterface->GetServiceProvider()->GetService<FLoreAttributeService>() : nullptr;
		const FLoreAttributeOutcome AttributeOutcome = AttributeService.IsValid() ? AttributeService->GetLastOutcome() : FLoreAttributeOutcome();
		if (AttributeOutcome.bAttempted && !AttributeOutcome.IsSuccess())
		{
			Summary += TEXT("; the tags were not recorded as attributes");
		}

		TSharedRef<FJsonObject> Event = FHeadlessEventStream::MakeEvent(TEXT("result"));
		Event->SetNumberField(TEXT("schema_version"), 1);
		Event->SetStringField(TEXT("cl"), CLId);
		Event->SetStringField(TEXT("provider"), ProviderName);
		Event->SetStringField(TEXT("stream"), ModelInterface->GetCurrentStream());
		Event->SetStringField(TEXT("verdict"), Verdict);
		Event->SetNumberField(TEXT("exit_code"), static_cast<int32>(ExitCode));
		// Authoritative "is this CL OK to submit" for an agent - the same required-validators-passed
		// check the GUI's submit button uses. Independent of whether -auto-submit actually submitted.
		Event->SetBoolField(TEXT("submittable"), bSubmittable);
		Event->SetStringField(TEXT("summary"), Summary);
		Event->SetNumberField(TEXT("required_failed"), RequiredFailed);
		Event->SetNumberField(TEXT("optional_failed"), OptionalFailed);
		Event->SetNumberField(TEXT("skipped"), Skipped);
		if (!SubmittedCL.IsEmpty())
		{
			Event->SetStringField(TEXT("submitted_cl"), SubmittedCL);
		}
		{
			// Only a revision that did not reach the remote: a pushed one is on the branch already.
			const FString CommittedRevision = ModelInterface->GetLoreUnpushedRevision();
			if (SubmittedCL.IsEmpty() && !CommittedRevision.IsEmpty())
			{
				Event->SetStringField(TEXT("committed_revision"), CommittedRevision);
			}
			if (bLoreSubmitInFlight)
			{
				Event->SetBoolField(TEXT("submit_in_flight"), true);
			}
		}
		if (ModelInterface->IsLoreMode())
		{
			const FLoreOfficialBranch Applied = ModelInterface->GetLoreOfficialBranch();
			HeadlessValidatePrivate::SetOfficialBranchFields(Event, Applied.bAttempted || !SessionOfficial.bAttempted ? Applied : SessionOfficial);
		}
		if (bLorePushed)
		{
			Event->SetStringField(TEXT("pushed_revision"), LoreChangelist->GetLastSubmitResult().Revision);
			Event->SetBoolField(TEXT("earlier_revisions_pushed"), LoreChangelist->GetLastSubmitPushesEarlierRevisions());
			Event->SetStringField(TEXT("remote_head_before_push"), LoreChangelist->GetLastSubmitRemoteHead());
		}
		if (LoreChangelist.IsValid())
		{
			if (!FailureReason.IsEmpty() && (ExitCode == EValidateExitCode::NotSubmitted || ExitCode == EValidateExitCode::SubmitFailed))
			{
				Event->SetStringField(TEXT("failure_reason"), FailureReason);
			}
			if (!LoreChangelist->GetLastSubmitResult().RecordedValidatedRevision.IsEmpty())
			{
				Event->SetStringField(TEXT("last_validated_revision"), LoreChangelist->GetLastSubmitResult().RecordedValidatedRevision);
			}
			if (!LoreChangelist->GetLastSubmitResult().Warnings.IsEmpty())
			{
				TArray<TSharedPtr<FJsonValue>> Warnings;
				for (const FString& Warning : LoreChangelist->GetLastSubmitResult().Warnings)
				{
					Warnings.Add(MakeShared<FJsonValueString>(Warning));
				}
				Event->SetArrayField(TEXT("submit_warnings"), Warnings);
			}
		}
		if (bPartial)
		{
			Event->SetArrayField(TEXT("selected"), HeadlessEvents::MakeStringArray(SelectedIds));
		}
		if (!UnknownIds.IsEmpty())
		{
			Event->SetArrayField(TEXT("unknown_validators"), HeadlessEvents::MakeStringArray(UnknownIds));
		}
		if (!UnknownSkippedAsFailed.IsEmpty())
		{
			Event->SetArrayField(TEXT("unknown_skipped_as_failed"), HeadlessEvents::MakeStringArray(UnknownSkippedAsFailed));
		}
		Event->SetArrayField(TEXT("validators"), ValidatorSummaries);

		{
			TArray<TSharedPtr<FJsonValue>> Files;
			const TArray<FSCFileRef>& FilesInCL = ModelInterface->GetFilesInCL();
			if (FHeadlessSubmitOutcomeMapper::BuildResultFiles(FilesInCL, MaxResultFiles, Files))
			{
				Event->SetBoolField(TEXT("files_truncated"), true);
				Event->SetNumberField(TEXT("files_total"), FilesInCL.Num());
			}
			Event->SetArrayField(TEXT("files"), Files);
		}

		const TSharedPtr<IReviewService> ReviewService = ModelInterface->GetServiceProvider()->GetService<IReviewService>();
		const FReviewOutcome ReviewOutcome = ReviewService.IsValid() ? ReviewService->GetLastOutcome() : FReviewOutcome();
		if (ReviewOutcome.bAttempted)
		{
			TSharedRef<FJsonObject> ReviewObject = MakeShared<FJsonObject>();
			ReviewObject->SetBoolField(TEXT("succeeded"), ReviewOutcome.bSucceeded);
			ReviewObject->SetBoolField(TEXT("reused"), ReviewOutcome.bReused);
			ReviewObject->SetStringField(TEXT("id"), ReviewOutcome.Id);
			ReviewObject->SetStringField(TEXT("url"), ReviewOutcome.Url);
			ReviewObject->SetStringField(TEXT("create_url"), ReviewOutcome.FallbackCreateUrl);
			ReviewObject->SetStringField(TEXT("error"), ReviewOutcome.ErrorMessage);
			if (bReviewPhaseTimedOut)
			{
				ReviewObject->SetBoolField(TEXT("timed_out"), true);
			}
			Event->SetObjectField(TEXT("review"), ReviewObject);
		}
		if (AttributeOutcome.bAttempted)
		{
			Event->SetObjectField(TEXT("attributes"), FHeadlessSubmitOutcomeMapper::BuildResultAttributes(AttributeOutcome, bAttributePhaseTimedOut));
		}
		Event->SetBoolField(TEXT("shelving_allowed"), FSubmitToolUserPrefs::Get() != nullptr && FSubmitToolUserPrefs::Get()->bAutoStompShelf);
		const TSharedPtr<FJiraService> Jira = ModelInterface->GetServiceProvider()->GetService<FJiraService>();
		const TSharedPtr<ICredentialsService> Credentials = ModelInterface->GetServiceProvider()->GetService<ICredentialsService>();
		if (Jira.IsValid() && Credentials.IsValid() && Jira->CanRequestLogin())
		{
			Event->SetBoolField(TEXT("jira_logged_in"), Credentials->HasJiraCredentials());
		}
		FString SwarmReviewUrl;
		if (!(ModelInterface->IsSwarmServiceValid() && ModelInterface->HasSwarmReview() && ModelInterface->GetSwarmReviewUrl(SwarmReviewUrl)))
		{
			// Swarm can report a created review whose local copy did not convert; the URL it returned still names it.
			SwarmReviewUrl = ModelInterface->GetCreatedSwarmReviewUrl();
		}
		if (!SwarmReviewUrl.IsEmpty())
		{
			Event->SetStringField(TEXT("swarm_review_url"), SwarmReviewUrl);
		}
		else if (FCmdLineParameters::Get().Contains(FSubmitToolCmdLine::RequestReview))
		{
			const FString& RequestError = ModelInterface->GetSwarmReviewRequestError();
			Event->SetStringField(TEXT("swarm_review_error"), !RequestError.IsEmpty() ? RequestError
				: !ReviewWaitError.IsEmpty() ? ReviewWaitError : FString(TEXT("No review was created before the run ended.")));
		}
		EventStream.Emit(Event);
	}

	// Drain in-flight HTTP while the services its callbacks capture are still alive: a
	// Preflight fetch response landing during the post-Dispose telemetry flush executes a
	// callback over dead services (crashed the first smoke test and ate the exit code).
	// FullFlush, not Shutdown: Shutdown asserts on still-bound delegates by design.
	FHttpModule::Get().GetHttpManager().Flush(EHttpFlushReason::FullFlush);

	// The verdict is settled and Dispose resets the validators: the last moment the model holds the run's final state.
	InBeforeDispose(static_cast<int32>(ExitCode));

	// Held across Dispose: task cancellation in there emits telemetry, and the provider is gone after.
	TSharedPtr<ITelemetryService> TelemetryService = ModelInterface->GetServiceProvider()->GetService<ITelemetryService>();
	if (TelemetryService.IsValid())
	{
		TelemetryService->Exit();
	}
	ModelInterface->Dispose();
	ModelInterface->WaitForSCCDrain();
	if (LoreChangelist.IsValid())
	{
		// The forced exit below skips every destructor: cancel change request requests and let a running
		// LoreCore write finish (bounded) before the SDK is shut down.
		if (const TSharedPtr<IReviewService> ExitReviewService = ModelInterface->GetServiceProvider()->GetService<IReviewService>())
		{
			ExitReviewService->CancelOperations();
		}
		const double WriteWaitStart = FPlatformTime::Seconds();
		if (ModelInterface->IsLoreSubmitInFlight())
		{
			UE_LOGF(LogSubmitTool, Warning, "Headless: a Lore commit or push is still running; waiting up to %.0fs before exiting.", FLoreChangelistService::ShutdownWriteWaitSeconds);
		}
		while ((ModelInterface->IsLoreSubmitInFlight() || LoreChangelist->HasP4OperationsRunning())
			&& FPlatformTime::Seconds() - WriteWaitStart < FLoreChangelistService::ShutdownWriteWaitSeconds)
		{
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			FTSTicker::GetCoreTicker().Tick(DeltaTime);
			EndFrame();
		}
		if (LoreChangelist->HasP4OperationsRunning())
		{
			UE_LOGF(LogSubmitTool, Warning, "Headless: a Lore operation is still running after %.0fs; exiting without it.", FLoreChangelistService::ShutdownWriteWaitSeconds);
			FLoreRuntime::NoteAbandonedOperation();
		}
		// After the wait: a push that lands during it starts an attribute write too.
		if (const TSharedPtr<FLoreAttributeService> ExitAttributeService = ModelInterface->GetServiceProvider()->GetService<FLoreAttributeService>())
		{
			ExitAttributeService->CancelOperations();
		}
		FLoreRuntime::Shutdown();
	}
	if (TelemetryService.IsValid())
	{
		TelemetryService->BlockFlush(5.f);
	}

	// The forced exit delivers the code on the platforms whose RequestExitWithStatus honours it; the
	// return below covers the others. It skips destructors, so the validator logs are closed here.
	ValidatorLog.Close();
	GLog->Flush();
	FPlatformMisc::RequestExitWithStatus(/*Force*/ true, static_cast<uint8>(ExitCode));
	return static_cast<int32>(ExitCode);
}
