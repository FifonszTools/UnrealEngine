// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/UnrealString.h"
#include "Logic/Validators/ValidatorBase.h"
#include "Misc/Optional.h"
#include "Models/ModelInterface.h"

/** How a run's state reads in its status file (see SubmitToolStatusFile.h): the phase, why it needs the user, and the state names. */
struct FSubmitToolStatusRules
{
	struct FPhaseInputs
	{
		ESubmitToolAppState AppState = ESubmitToolAppState::None;
		/** Outcome of the last submit or dry run; reset when a new one starts. */
		TOptional<ESubmitOutcome> SubmitOutcome;
		/** Finished was entered from Submitting, by a submit; from a blocking operation it was an integration request. */
		bool bFinishedBySubmit = false;
		bool bValidationRunningOrQueued = false;
		/** Every running or queued validator only waits on work outside SubmitTool, such as a preflight. */
		bool bOnlyWaitingOnExternalWork = false;
		bool bExited = false;
		/** A headless run exited with a code that says the run itself went wrong: a session error, a timeout or a failed submit. A change that landed stays Submitted. */
		bool bExitedWithError = false;
	};

	struct FAttentionInputs
	{
		FString Phase;
		bool bExited = false;
		bool bSubmittable = false;
		/** The last submit or dry run failed, or could not restore the shelf; cleared when the next one starts. */
		bool bLastSubmitFailed = false;
		/** Title of the dialog that waits for an answer, empty when none does. */
		FString DialogTitle;
		/** What a validator waits for the user to do outside SubmitTool, such as starting a preflight. */
		FString ActionRequest;
		/** Name of a failed validator, a required one first; empty when none failed. */
		FString FailedValidatorName;
	};

	/** Kind and Reason are empty when the run does not need the user. */
	struct FAttention
	{
		FString Kind;
		FString Reason;
	};

	static FString DerivePhase(const FPhaseInputs& InInputs);
	/** Priority: an open dialog, an error, an action outside SubmitTool, then, once nothing runs, a failed submit, a run ready to submit or a failed validator. */
	static FAttention DeriveAttention(const FAttentionInputs& InInputs);
	static const TCHAR* LexValidatorState(EValidationStates InState, bool bInHasWarnings);
	static const TCHAR* LexAppState(ESubmitToolAppState InState);
};
