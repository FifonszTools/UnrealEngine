// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once


#include "CoreMinimal.h"

#include "Logging/SubmitToolLog.h"
#include "Logic/ProcessWrapper.h"
#include "Parameters/SubmitToolParameters.h" 

#include "Models/SCFile.h"
#include "Logic/Services/SubmitToolServiceProvider.h"
#include "Logic/Validators/FailureResolution.h"
#include "Logic/Validators/ValidatorDefinition.h"
#include "Logic/Validators/ValidatorOptionsProvider.h"

#include "ValidatorBase.generated.h"

class FTag;
class SWidget;
struct FAnalyticsEventAttribute;

UENUM()
enum class EValidationStates : uint8
{
	Not_Run,
	Skipped,
	Not_Applicable,
	Running,
	Valid,
	Failed,
	Timeout,
	Queued,
	Disabled
};


UENUM()
enum class EFailureReason : uint8
{
	None,
	InvalidSetup,
	OutOfMemory,
	SkippedOOM,
	Cancelled,
	InvalidExitCode,
	Errors,
	UnspecifiedFailure,
	// The validator could not produce a result, such as a service that refused or never answered the request.
	NoResult
};


template<class T>
concept DerivedFromDefinition = std::is_base_of<FValidatorDefinition, T>::value;

class FValidatorBase;
DECLARE_MULTICAST_DELEGATE_OneParam(FOnValidatorFinished, const FValidatorBase& /*Validator*/)
DECLARE_MULTICAST_DELEGATE_OneParam(FOnLockdownIdsChanged, const FValidatorBase& /*Validator*/)

/// A page about a validator's run, such as the review it started.
struct FValidatorLink
{
	FString Label;
	FString Url;
};
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnValidatorLinkAdded, const FValidatorBase& /*Validator*/, const FValidatorLink& /*Link*/)

/**
 * @brief Base class for validator.
 */
class FValidatorBase
{
public:
	FValidatorBase() = delete;
	// if signature changes, need to update FValidatorFactory
	FValidatorBase(const FName& InNameId, const FSubmitToolParameters& InParameters, const TWeakPtr<FSubmitToolServiceProvider> InServiceProvider, const FString& InDefinition);
	virtual ~FValidatorBase();

	virtual void ParseDefinition(const FString& InDefinition);

	virtual const FString& GetValidatorTypeName() const = 0;
	const FName& GetValidatorNameId() const
	{
		return ValidatorNameID;
	}
	const FString& GetValidatorName() const
	{
		return ValidatorName;
	}

	virtual void StartValidation();

	virtual void ToggleEnabled();

	void Invalidate(bool bForce = false)
	{
		if (State == EValidationStates::Disabled)
		{
			return;
		}

		if(State == EValidationStates::Running)
		{
			CancelValidation();
		}
		else if(State != EValidationStates::Queued || bForce)
		{
			State = EValidationStates::Not_Run;
		}
	}

	bool GetHasPassed() const
	{
		return IsPassedState(State);
	}

	static bool IsPassedState(EValidationStates InState)
	{
		return InState == EValidationStates::Valid || InState == EValidationStates::Skipped || InState == EValidationStates::Not_Applicable || InState == EValidationStates::Disabled;
	}

	EValidationStates GetStealthState() const
	{
		return StealthState;
	}

	bool GetIsRunningOrQueued() const
	{
		return GetIsRunning() || GetIsQueued();
	}

	bool GetIsRunning() const
	{
		return State == EValidationStates::Running;
	}

	bool GetIsQueued() const
	{
		return State == EValidationStates::Queued;
	}

	float GetRunTime() const
	{
		return RunTime;
	}

	/** UTC time the last run started, or was skipped; changes with every run, so a rerun is told from the run before it. */
	const FDateTime& GetStartTime() const
	{
		return Start;
	}

	EValidationStates GetState() const
	{
		return State;
	}

	EFailureReason GetFailureReason() const
	{
		return FailureReason;
	}

	virtual void Tick(float InDeltaTime);

	virtual void CancelValidation(const bool bInAsFailed = false);

	virtual void SetQueued(bool InbForceRun = false)
	{
		bForceRun = InbForceRun;
		if(State == EValidationStates::Running)
		{
			StopInternalValidations();
		}

		State = EValidationStates::Queued;
	}

	void SetNotApplicable()
	{
		State = EValidationStates::Not_Applicable;
	}

	virtual bool CanStartTask() const;

	virtual bool Activate();

	virtual void InvalidateLocalFileModifications();
	/// Returns the first file this validator applies to that was modified after its last run started, or empty.
	FString FindFileModifiedSinceStart() const;
	virtual bool EvaluateTagSkip();
	virtual bool IsRelevantToCL() const;

	virtual bool GetShowPopupWhenFailed() const
	{
		return IsEnabled() && !Definition->PopupMessageWhenFailed.IsEmpty();
	}

	virtual const FString GetPopupMessageWhenFailedText() const
	{
		return Definition->PopupMessageWhenFailed;
	}

	///
	/// Reason shown alongside the Queued state, for gates a validator applies in its own CanStartTask
	///
	virtual FString GetQueuedStatusDetail() const
	{
		return FString();
	}

	///
	/// Non-empty while the task is queued on something only an operator can change
	///
	virtual FString GetOperatorBlockReason() const
	{
		return FString();
	}

	///
	/// Non-empty while the task is queued on something the operator does outside SubmitTool, such as starting a
	/// preflight. Headless fails the task, as for GetOperatorBlockReason, and reports it as an operator action.
	///
	virtual FString GetOperatorActionRequest() const
	{
		return FString();
	}

	///
	/// The page where the operator does what GetOperatorActionRequest asks, such as Horde's start page for a preflight;
	/// empty when there is none.
	///
	virtual FString GetOperatorActionUrl() const
	{
		return FString();
	}

	///
	/// True while the task waits on work outside SubmitTool, such as a preflight running in Horde or one the operator has
	/// yet to start. Headless leaves this time out of its run time limit.
	///
	virtual bool IsWaitingOnExternalWork() const
	{
		return false;
	}

	void FailBlockedTask(const FString& InReason);

	virtual bool IsEnabled() const
	{
		return !Definition->bIsDisabled;
	}

	virtual const TSet<FString>& GetLockdownIds() const
	{
		return LockdownIds;
	}

	const FString GetStatusText() const;
	const EValidationStates GetValidatorState() const
	{
		return State;
	}

	const TMap<FString, TMap<FString, FString>>& GetValidatorOptions() const
	{
		return OptionsProvider.GetValidatorOptions();
	}

	const FString GetSelectedOptionValue(const FString& InOptionName) const
	{
		return OptionsProvider.GetSelectedOptionValue(InOptionName);
	}
	const FString GetSelectedOptionKey(const FString& InOptionName) const
	{
		return OptionsProvider.GetSelectedOptionKey(InOptionName);
	}
	EValidatorOptionType GetOptionType(const FString& InOptionName) const
	{
		return OptionsProvider.GetOptionType(InOptionName);
	}

	void SetSelectedOption(const FString& InOptionName, const FString& InOptionValue);

	// Optional: return a custom Slate widget to display in this validator's row. Default returns null (no custom UI).
	virtual TSharedPtr<SWidget> GetValidatorUI() const { return nullptr; }

	/// Whether this validator gets a tab in the failed-validations window at submit. Default: it has a popup message and has not passed.
	virtual bool NeedsSubmitDecision() const
	{
		return GetShowPopupWhenFailed() && !GetHasPassed();
	}

	/// The options on this validator's tab; headless -accept-failed picks the first one. Default: a single "Submit anyway".
	virtual TArray<FFailureResolutionOption> GetFailureResolutionOptions() const;

	/// The body of this validator's tab. Default: the popup message followed by the options. InState records the choice.
	virtual TSharedRef<SWidget> MakeFailureView(const TSharedRef<FFailureResolutionState>& InState) const;

	/// One selectable row per GetFailureResolutionOptions() entry, writing the choice into InState. For views that add content around it.
	TSharedRef<SWidget> MakeFailureResolutionOptionsWidget(const TSharedRef<FFailureResolutionState>& InState) const;

	virtual const TArray<FAnalyticsEventAttribute> GetTelemetryAttributes() const;
	
	bool CanPrintErrors() const;
	void PrintErrorSummary() const;

	TArray<FString> GetErrorMessages() const
	{
		FScopeLock Lock(&ErrorLogsMutex);
		return ErrorListCache;
	}
	TArray<FString> GetWarningMessages() const
	{
		FScopeLock Lock(&ErrorLogsMutex);
		return WarningListCache;
	}
	/// The messages logged with LogNote: findings that neither fail the validator nor warn, each carrying its own severity.
	TArray<FString> GetNoteMessages() const
	{
		FScopeLock Lock(&ErrorLogsMutex);
		return NoteListCache;
	}
	/// The messages logged with LogFailureDetail: also in the error or warning list, they describe the run, not a finding.
	TArray<FString> GetFailureDetailMessages() const
	{
		FScopeLock Lock(&ErrorLogsMutex);
		return FailureDetailCache;
	}
	/// The pages this run published, in the order it published them.
	const TArray<FValidatorLink>& GetLinks() const { return Links; }

	const FString GetValidationConfigId() const;

	template<DerivedFromDefinition T>
	const T* GetTypedDefinition() const;

	TArray<FName> Dependants;
	TUniquePtr<const FValidatorDefinition> Definition;
	TMap<FString, TArray<FString>> PathsPerExtension; // Digested from Definition->IncludeFilesInDirectoryPerExtension
	FOnValidatorFinished OnValidationFinished;
	/// Broadcast as the run publishes each link.
	FOnValidatorLinkAdded OnLinkAdded;
	FOnLockdownIdsChanged OnLockdownIdsChanged;

	FGuid CorrelationId; // Automatically set to a new GUID each time before Validate is called

protected:
	FName ValidatorNameID;
	FString ValidatorName;
	EFailureReason FailureReason = EFailureReason::None;
	FValidatorOptionsProvider OptionsProvider;
	TWeakPtr<FSubmitToolServiceProvider> ServiceProvider;
	TArray<FSCFileRef> FilteredFiles;
	TArray<FString> ActivationErrors;
	mutable TArray<FString> ErrorListCache;
	mutable TArray<FString> WarningListCache;
	mutable TArray<FString> NoteListCache;
	mutable TArray<FString> FailureDetailCache;
	TArray<FValidatorLink> Links;
	bool bIsValidSetup = false;
	TSet<FString> LockdownIds;
	bool bForceRun = false;
	const FSubmitToolParameters& SubmitToolParameters;
	bool bStealthFailure = false;
	EValidationStates StealthState = EValidationStates::Not_Run;
	FDateTime Start;
	float RunTime = 0;

	/**
	 * @brief Starts the validator.
	 * @param SubmitSettings The submit settings to use for this validation cycle.
	 * @return Returns true if validation has started successfully, false if validation failed.
	 */
	virtual bool Validate(const FString& CLDescription, const TArray<FSCFileRef>& FilteredFilesInCL, const TArray<const FTag*>& Tags) = 0;
	virtual bool IsSkipForbidden(bool bSilent = false) const;

	virtual bool AppliesToFile(const FSCFileRef InFile, bool InbAllowIncremental, bool& OutbIsIncrementalSkip) const;
	virtual bool AppliesToCL(const FString& CLDescription, const TArray<FSCFileRef>& FilesInCL, const TArray<const FTag*>& Tags, TArray<FSCFileRef>& OutFilteredFiles, TArray<FSCFileRef>& OutIncrementalSkips, bool InbAllowIncremental) const;
	virtual void StopInternalValidations()
	{};
	virtual void ValidationFinished(const bool bHasPassed);

	virtual void LogFailure(const FString& FormattedMsg, bool bForceWarning = false) const;
	/// Logs a failure message that describes the run (exit code, command, output location) rather than a finding.
	void LogFailureDetail(const FString& FormattedMsg) const;
	/// Logs a finding that neither fails the validator nor warns, such as a suggestion.
	void LogNote(const FString& FormattedMsg) const;
	/// Publishes a page about this run; a new run starts with none.
	void AddLink(const FString& InLabel, const FString& InUrl);

	virtual void Skip();
	virtual TArray<FString> ProcessMessagesForTelemetry(const TArray<FString>& InMessages) const;
	virtual void ProcessSingleMessageForTelemetry(FString& InOutMessage) const;
	virtual TArray<FAnalyticsEventAttribute> GetSingleMessageTelemetryAttributes(const FString& InMessage) const;


	EValidationStates State = EValidationStates::Not_Run;


	mutable TMap<uint32, bool> FileHashes;
	mutable FCriticalSection ErrorLogsMutex;

private:
	void SetValidationFinished(EValidationStates NewState);
};

template<DerivedFromDefinition T>
inline const T* FValidatorBase::GetTypedDefinition() const
{
	return  static_cast<const T*>(Definition.Get());
}
