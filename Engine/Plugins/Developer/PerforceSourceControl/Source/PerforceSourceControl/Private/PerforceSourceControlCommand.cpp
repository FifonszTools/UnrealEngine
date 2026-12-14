// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PerforceSourceControlCommand.h"

#include "IPerforceSourceControlWorker.h"
#include "PerforceConnection.h"
#include "PerforceSourceControlChangelist.h"
#include "PerforceSourceControlProvider.h"
#include "PerforceSourceControlSettings.h"

FPerforceSourceControlCommand::FPerforceSourceControlCommand(const TSharedRef<class ISourceControlOperation, ESPMode::ThreadSafe>& InOperation, const TSharedRef<class IPerforceSourceControlWorker, ESPMode::ThreadSafe>& InWorker, const FSourceControlOperationComplete& InOperationCompleteDelegate )
	: Operation(InOperation)
	, Worker(InWorker)
	, OperationCompleteDelegate(InOperationCompleteDelegate)
	, bExecuteProcessed(0)
	, bCancelled(0)
	, bConnectionWasSuccessful(0)
	, bCancelledWhileTryingToConnect(0)
	, bCommandSuccessful(false)
	, bConnectionDropped(false)
	, bTreatWarningsAsErrors(UE::PerforceSourceControl::ShouldTreatWarningsAsErrors())
	, bAutoDelete(true)
	, Concurrency(EConcurrency::Synchronous)
{
	// Grab the providers settings here, so we don't access them once the worker thread is launched
	check(IsInGameThread() || InOperation->CanBeCalledFromBackgroundThreads());
	ConnectionInfo = Worker->GetSCCProvider().AccessSettings().GetConnectionInfo();
}

bool FPerforceSourceControlCommand::DoWork()
{
	bCommandSuccessful = Worker->Execute(*this);
	FinalizeResultInfo();
	FPlatformAtomics::InterlockedExchange(&bExecuteProcessed, 1);

	return bCommandSuccessful;
}

void FPerforceSourceControlCommand::Abandon()
{
	FPlatformAtomics::InterlockedExchange(&bExecuteProcessed, 1);
}

void FPerforceSourceControlCommand::DoThreadedWork()
{
	Concurrency = EConcurrency::Asynchronous;
	DoWork();
}

void FPerforceSourceControlCommand::Cancel()
{
	FPlatformAtomics::InterlockedExchange(&bCancelled, 1);
}

void FPerforceSourceControlCommand::MarkConnectionAsSuccessful()
{
	FPlatformAtomics::InterlockedExchange(&bConnectionWasSuccessful, 1);
}

void FPerforceSourceControlCommand::CancelWhileTryingToConnect()
{
	FPlatformAtomics::InterlockedExchange(&bCancelledWhileTryingToConnect, 1);
}

bool FPerforceSourceControlCommand::IsCanceled() const
{
	return bCancelled != 0;
}

bool FPerforceSourceControlCommand::WasConnectionSuccessful() const
{
	return bConnectionWasSuccessful != 0;
}

bool FPerforceSourceControlCommand::WasCanceledWhileTryingToConnect() const
{
	return bCancelledWhileTryingToConnect != 0;
}

ECommandResult::Type FPerforceSourceControlCommand::ReturnResults()
{
	// Save any messages that have accumulated
	Operation->AppendResultInfo(ResultInfo);

	// run the completion delegate if we have one bound
	ECommandResult::Type Result = bCancelled ? ECommandResult::Cancelled : (bCommandSuccessful ? ECommandResult::Succeeded : ECommandResult::Failed);
	OperationCompleteDelegate.ExecuteIfBound(Operation, Result);

	return Result;
}

bool FPerforceSourceControlCommand::HasBlockingErrors() const
{
	return UE::PerforceSourceControl::HasBlockingErrors(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors);
}

void FPerforceSourceControlCommand::AddMessageRewrite(const FText& InMessage, const TCHAR* InMisleadingText, const TCHAR* InCorrectedText)
{
	MessageRewrites.Add({ InMessage, InMisleadingText, InCorrectedText });
}

void FPerforceSourceControlCommand::FinalizeResultInfo()
{
	// A command that failed reports its warnings as errors, as it always has, since they may be the reason it failed
	if (bCommandSuccessful)
	{
		UE::PerforceSourceControl::ApplyWarningPolicy(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors);
	}
	UE::PerforceSourceControl::ApplyMessageRewrites(ResultInfo, MessageRewrites);
}

