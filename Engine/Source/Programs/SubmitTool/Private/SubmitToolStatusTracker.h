// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/CriticalSection.h"
#include "Logic/Validators/ValidatorBase.h"
#include "Misc/Optional.h"
#include "Models/ModelInterface.h"
#include "Templates/SharedPointer.h"
#include "Utils/SubmitToolStatusFile.h"

class SWindow;

/** Keeps a run's status file (see SubmitToolStatusFile.h) current from the model, a few times a second, and writes the final state on Finish. */
class FSubmitToolStatusTracker
{
public:
	FSubmitToolStatusTracker(FModelInterface& InModel, FString InFilePath, bool bInHeadless);
	~FSubmitToolStatusTracker();

	FSubmitToolStatusTracker(const FSubmitToolStatusTracker&) = delete;
	FSubmitToolStatusTracker& operator=(const FSubmitToolStatusTracker&) = delete;

	/** The status file path for this run: -status-file when given, else the default per-process path. */
	static FString GetFilePath();
	/** Deletes the status files of runs that ended more than a day ago. */
	static void DeleteStaleFiles();

	/** Brings the file up to date now, as after the window opens with no tick due for a while. Game thread only; a call from another thread does nothing. */
	void Refresh();
	/**
	 * Writes the final state with exitedAt, once, and stops tracking. On the game thread the state is read from the model
	 * again, so the tracker must be destroyed before the model; on another thread the last state read is used.
	 * InExitCode is the headless exit code, unset for a GUI run.
	 */
	void Finish(TOptional<int32> InExitCode = {});

private:
	struct FValidatorHistory
	{
		EValidationStates State = EValidationStates::Not_Run;
		/** The validator's own start time for the run this history describes. */
		FDateTime RunStart;
		TOptional<FDateTime> StartedAt;
		TOptional<FDateTime> FinishedAt;
		bool bHasWarnings = false;
		FString Message;
	};

	bool Tick(float InDeltaTime);
	void OnModalLoopTick(float InDeltaTime);
	void OnStateChanged(ESubmitToolAppState InFrom, ESubmitToolAppState InTo);
	/** Removes the tickers and delegates; game thread only. */
	void Unregister();
	/** Called under Lock, once. */
	void WriteFinalState(bool bInOnGameThread, TOptional<int32> InExitCode);
	FSubmitToolStatus BuildStatus(const FDateTime& InNow);
	uint64 GetWindowHandle();
	FString GetDialogTitle() const;
	void FillValidators(FSubmitToolStatus& OutStatus, const FDateTime& InNow, FString& OutActionRequest, FString& OutFailedValidatorName, bool& bOutOnlyExternal);
	void FillPreflights(FSubmitToolStatus& OutStatus) const;
	void FillShelf(FSubmitToolStatus& OutStatus, const FDateTime& InNow);
	void OnSubmitFinished(const FSubmitResult& InResult);

	FModelInterface& Model;
	FSubmitToolStatusFile File;
	/** The main window, found among the top-level windows once it exists. */
	TWeakPtr<SWindow> Window;
	const bool bHeadless;
	const FDateTime StartedAt;
	TMap<FName, FValidatorHistory> ValidatorHistory;
	TSharedPtr<const FSubmitToolStatusShelf> Shelf;
	bool bShelfRead = false;
	/** The fields below are written on the thread a model event comes from; all are read and written under Lock. */
	TOptional<ESubmitOutcome> SubmitOutcome;
	bool bLastSubmitFailed = false;
	bool bFinishedBySubmit = false;
	/** The model's state as last seen, read in place of the model when Finish runs off the game thread. */
	ESubmitToolAppState LastAppState = ESubmitToolAppState::None;
	TOptional<FSubmitToolStatus> LastStatus;
	FTSTicker::FDelegateHandle TickHandle;
	FDelegateHandle ModalTickHandle;
	FDelegateHandle SubmitFinishedHandle;
	FDelegateHandle WillTerminateHandle;
	FDelegateHandle StateChangedHandle;
	double LastModalRefreshTime = 0.0;
	/** Finish can run on Windows' console control thread while the game thread refreshes; this keeps the two writes apart. */
	FCriticalSection Lock;
	bool bFinished = false;
	bool bUnregistered = false;
};
