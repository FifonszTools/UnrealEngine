// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "Logic/Validators/ValidatorBase.h"

class FModelInterface;

// Process exit codes for the headless modes; what each code means is per-mode.
enum class EValidateExitCode : int32
{
	Passed         = 0,
	OptionalFailed = 1,
	RequiredFailed = 2,
	SessionError   = 3,
	Timeout        = 4,
	SubmitFailed   = 5,
	NotSubmitted   = 6,
	UpdateStaged   = 7,
	// Lore only: the change was committed and pushed, but the change request could not be created.
	ReviewFailed   = 8,
	NeedsInput     = 9,
	DryRun         = 10,
};

// Runs the headless -validate (optionally -auto-submit) flow: drives validation with no Slate UI,
// streams machine-readable JSON Lines events (schema documented in HeadlessEvents.h), and
// returns the process exit code. Call only when -validate is on the command line.
// InBeforeDispose gets the exit code once the verdict is settled, before the model is disposed and before the forced
// exit, which skips everything after this call on Linux and Mac. A return before the verdict does not call it.
int32 HeadlessValidateLoop(FModelInterface* ModelInterface, TFunctionRef<void(int32)> InBeforeDispose);

/// How one validator counts in the headless -validate results.
struct FValidatorTally
{
	bool bRequiredFailed = false;
	bool bOptionalFailed = false;
	bool bRequiredNotPassed = false;
	bool bSubmitBlocker = false;
	/// The VALIDATOR: line's result column: PASS, FAIL or ----.
	const TCHAR* Label = TEXT("----");

	bool IsFailed() const
	{
		return bRequiredFailed || bOptionalFailed;
	}
};

/// True when InState is Skipped and InListed holds InId or InName, case-insensitively.
inline bool IsSkipCountedAsFailure(EValidationStates InState, const FString& InId, const FString& InName, const TArray<FString>& InListed)
{
	return InState == EValidationStates::Skipped && (InListed.Contains(InId) || InListed.Contains(InName));
}

/// The entries of InListed that equal none of InIds or InNames, case-insensitively, in input order.
inline TArray<FString> GetUnmatchedEntries(const TArray<FString>& InListed, const TArray<FString>& InIds, const TArray<FString>& InNames)
{
	return InListed.FilterByPredicate([&InIds, &InNames](const FString& InEntry)
	{
		return !InIds.Contains(InEntry) && !InNames.Contains(InEntry);
	});
}

/// Tallies one validator; a skip listed in InSkippedAsFailed is an optional failure and a submit blocker, even when required.
inline FValidatorTally TallyValidator(EValidationStates InState, bool bInRequired, bool bInNeedsSubmitDecision, const FString& InId, const FString& InName, const TArray<FString>& InSkippedAsFailed)
{
	const bool bPassed = FValidatorBase::IsPassedState(InState);
	const bool bFailed = InState == EValidationStates::Failed || InState == EValidationStates::Timeout;
	const bool bSkipFailed = IsSkipCountedAsFailure(InState, InId, InName, InSkippedAsFailed);

	FValidatorTally Tally;
	Tally.bRequiredNotPassed = bInRequired && !bPassed;
	Tally.bRequiredFailed = bFailed && bInRequired;
	Tally.bOptionalFailed = (bFailed && !bInRequired) || bSkipFailed;
	Tally.bSubmitBlocker = bFailed || bSkipFailed || bInNeedsSubmitDecision;
	Tally.Label = bFailed || bSkipFailed ? TEXT("FAIL") : (bPassed ? TEXT("PASS") : TEXT("----"));
	return Tally;
}
