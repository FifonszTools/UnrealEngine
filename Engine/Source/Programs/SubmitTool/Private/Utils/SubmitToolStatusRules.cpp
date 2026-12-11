// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubmitToolStatusRules.h"

FString FSubmitToolStatusRules::DerivePhase(const FPhaseInputs& InInputs)
{
	const auto IsOutcome = [&InInputs](ESubmitOutcome InOutcome) { return InInputs.SubmitOutcome.IsSet() && InInputs.SubmitOutcome.GetValue() == InOutcome; };
	// Submitting leaves for Finished only when the submit succeeded; a failed one goes back to WaitingUserInput.
	const bool bFinished = InInputs.AppState == ESubmitToolAppState::Finished;
	const bool bSubmitted = IsOutcome(ESubmitOutcome::Submitted) || (bFinished && InInputs.bFinishedBySubmit);
	const bool bIntegrationRequested = bFinished && !InInputs.bFinishedBySubmit;
	if (InInputs.bExited)
	{
		if (bSubmitted)
		{
			return TEXT("Submitted");
		}
		if (bIntegrationRequested)
		{
			return TEXT("IntegrationRequested");
		}
		// The last submit attempt failed, or the run stopped on an error, before the window was closed.
		return InInputs.AppState == ESubmitToolAppState::Errored || IsOutcome(ESubmitOutcome::Failed) || InInputs.bExitedWithError ? TEXT("Failed") : TEXT("Closed");
	}

	switch (InInputs.AppState)
	{
	case ESubmitToolAppState::None:
	case ESubmitToolAppState::Initializing:
		return TEXT("Starting");
	case ESubmitToolAppState::Errored:
		return TEXT("Failed");
	case ESubmitToolAppState::P4BlockingOperation:
		return TEXT("Busy");
	case ESubmitToolAppState::Submitting:
		return TEXT("Submitting");
	case ESubmitToolAppState::Finished:
		return bSubmitted ? TEXT("Submitted") : TEXT("IntegrationRequested");
	case ESubmitToolAppState::WaitingUserInput:
	default:
		if (InInputs.bValidationRunningOrQueued)
		{
			return InInputs.bOnlyWaitingOnExternalWork ? TEXT("Preflight") : TEXT("Validating");
		}
		return TEXT("WaitingForUser");
	}
}

FSubmitToolStatusRules::FAttention FSubmitToolStatusRules::DeriveAttention(const FAttentionInputs& InInputs)
{
	if (InInputs.bExited)
	{
		return {};
	}
	if (!InInputs.DialogTitle.IsEmpty())
	{
		return { TEXT("dialog"), InInputs.DialogTitle };
	}
	if (InInputs.Phase == TEXT("Failed"))
	{
		return { TEXT("error"), TEXT("SubmitTool stopped on an error; its window says why.") };
	}
	if (!InInputs.ActionRequest.IsEmpty())
	{
		return { TEXT("actionRequired"), InInputs.ActionRequest };
	}
	if (InInputs.Phase == TEXT("WaitingForUser"))
	{
		if (InInputs.bLastSubmitFailed)
		{
			return { TEXT("error"), TEXT("The last submit failed; SubmitTool's window says why.") };
		}
		if (InInputs.bSubmittable)
		{
			// A run can be submittable with a failed validator only when that validator is optional.
			return { TEXT("readyToSubmit"), InInputs.FailedValidatorName.IsEmpty()
				? FString(TEXT("Validation passed; ready to submit."))
				: FString::Printf(TEXT("Ready to submit; optional %s failed."), *InInputs.FailedValidatorName) };
		}
		if (!InInputs.FailedValidatorName.IsEmpty())
		{
			return { TEXT("validatorFailed"), FString::Printf(TEXT("%s failed."), *InInputs.FailedValidatorName) };
		}
	}
	return {};
}

const TCHAR* FSubmitToolStatusRules::LexValidatorState(EValidationStates InState, bool bInHasWarnings)
{
	switch (InState)
	{
	case EValidationStates::Not_Run:        return TEXT("NotRun");
	case EValidationStates::Queued:         return TEXT("Queued");
	case EValidationStates::Running:        return TEXT("Running");
	case EValidationStates::Valid:          return bInHasWarnings ? TEXT("Warnings") : TEXT("Passed");
	case EValidationStates::Failed:
	case EValidationStates::Timeout:        return TEXT("Failed");
	case EValidationStates::Skipped:
	case EValidationStates::Not_Applicable:
	case EValidationStates::Disabled:       return TEXT("Skipped");
	}
	return TEXT("NotRun");
}

const TCHAR* FSubmitToolStatusRules::LexAppState(ESubmitToolAppState InState)
{
	switch (InState)
	{
	case ESubmitToolAppState::None:                return TEXT("None");
	case ESubmitToolAppState::Initializing:        return TEXT("Initializing");
	case ESubmitToolAppState::WaitingUserInput:    return TEXT("WaitingUserInput");
	case ESubmitToolAppState::Errored:             return TEXT("Errored");
	case ESubmitToolAppState::P4BlockingOperation: return TEXT("P4BlockingOperation");
	case ESubmitToolAppState::Submitting:          return TEXT("Submitting");
	case ESubmitToolAppState::Finished:            return TEXT("Finished");
	}
	return TEXT("None");
}
