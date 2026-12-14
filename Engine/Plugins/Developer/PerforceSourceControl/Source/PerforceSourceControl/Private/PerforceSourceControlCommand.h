// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ISourceControlProvider.h"
#include "PerforceConnectionInfo.h"
#include "PerforceSourceControlChangelist.h"
#include "Misc/IQueuedWork.h"

DECLARE_DELEGATE_RetVal(bool, FOnIsCancelled);

namespace UE::PerforceSourceControl
{
	/**
	 * FTexts matched by identity, so a message is found only where it is the same FText, however the command moved it, and never
	 * another message with the same text. Texts are indexed by the hash of their text as they are added and confirmed with IdenticalTo.
	 */
	class FTextIdentitySet
	{
	public:
		/** Adds the text and returns its index */
		int32 Add(const FText& InText);

		/** Returns the index of the identical FText, or INDEX_NONE */
		int32 Find(const FText& InText) const;

		bool Contains(const FText& InText) const { return Find(InText) != INDEX_NONE; }
		bool IsEmpty() const { return Texts.IsEmpty(); }
		int32 Num() const { return Texts.Num(); }

	private:
		TArray<FText> Texts;
		TMultiMap<uint32, int32> IndicesByHash;
	};

	/** A message from Perforce to replace with clearer text when the results leave the command */
	struct FMessageRewrite
	{
		/** The stored message, matched by identity so other messages with the same text are left alone */
		FText Message;

		/** The text to find in the message. It and everything after it are replaced, as the rest can contain variable info such as the port or client. */
		FString MisleadingText;

		/** The text that replaces it */
		FString CorrectedText;
	};
}

/**
 * Used to execute Perforce commands multi-threaded.
 */
class FPerforceSourceControlCommand : public IQueuedWork
{
public:

	FPerforceSourceControlCommand(const TSharedRef<class ISourceControlOperation, ESPMode::ThreadSafe>& InOperation, const TSharedRef<class IPerforceSourceControlWorker, ESPMode::ThreadSafe>& InWorker, const FSourceControlOperationComplete& InOperationCompleteDelegate = FSourceControlOperationComplete() );

	/**
	 * This is where the real thread work is done. All work that is done for
	 * this queued object should be done from within the call to this function.
	 */
	bool DoWork();

	/**
	 * Tells the queued work that it is being abandoned so that it can do
	 * per object clean up as needed. This will only be called if it is being
	 * abandoned before completion. NOTE: This requires the object to delete
	 * itself using whatever heap it was allocated in.
	 */
	virtual void Abandon() override;

	/**
	 * This method is also used to tell the object to cleanup but not before
	 * the object has finished it's work.
	 */
	virtual void DoThreadedWork() override;

	/** Attempt to cancel the operation */
	void Cancel();

	/** Mark the connection to the server as successful */
	void MarkConnectionAsSuccessful();

	/** Mark as canceled while trying to connect */
	void CancelWhileTryingToConnect();

	/** Is the operation canceled? */
	bool IsCanceled() const;

	/** Was the connection to the server successful? */
	bool WasConnectionSuccessful() const;

	/** Was the operation canceled while trying to connect? */
	bool WasCanceledWhileTryingToConnect() const;

	/** Save any results and call any registered callbacks. */
	ECommandResult::Type ReturnResults();

	/**
	 * Use this, not ResultInfo.ErrorMessages, to decide whether the command succeeded. When SourceControl.Perforce.TreatWarningsAsErrors
	 * is false, warnings from Perforce stay in ResultInfo.ErrorMessages while the command runs, so it can parse them as it always has,
	 * but the ones in RecordedWarnings do not count here.
	 */
	bool HasBlockingErrors() const;

	/**
	 * Replaces a misleading message from Perforce with a clearer one when the results leave the command. The stored message keeps the
	 * server's text until then, so the rest of the command, and the handling of warnings, see what the server sent.
	 */
	void AddMessageRewrite(const FText& InMessage, const TCHAR* InMisleadingText, const TCHAR* InCorrectedText);

private:
	/** Applies SourceControl.Perforce.TreatWarningsAsErrors and the message rewrites to ResultInfo, once the worker has finished */
	void FinalizeResultInfo();

	/** Messages to replace when the results leave the command */
	TArray<UE::PerforceSourceControl::FMessageRewrite> MessageRewrites;

public:
	/** Connection parameters, reproduced here because if is not safe to access the provider's settings from another thread */
	FPerforceConnectionInfo ConnectionInfo;

	/** Operation we want to perform - contains outward-facing parameters & results */
	TSharedRef<class ISourceControlOperation, ESPMode::ThreadSafe> Operation;

	/** The object that will actually do the work */
	TSharedRef<class IPerforceSourceControlWorker, ESPMode::ThreadSafe> Worker;

	/** Delegate to notify when this operation completes */
	FSourceControlOperationComplete OperationCompleteDelegate;

	/**If true, this command has been processed by the source control thread*/
	volatile int32 bExecuteProcessed;

	/**If true, this command has been cancelled*/
	volatile int32 bCancelled;

	/**If true, the source control connection was made successfully */
	volatile int32 bConnectionWasSuccessful;

	/**If true, this command was cancelled while trying to connect */
	volatile int32 bCancelledWhileTryingToConnect;

	/**If true, the source control command succeeded*/
	bool bCommandSuccessful;

	/**If true, the source control connection was dropped while this command was being executed*/
	bool bConnectionDropped;

	/**
	 * SourceControl.Perforce.TreatWarningsAsErrors, read once so the command's results are handled the same even if the cvar changes.
	 * Connecting and disconnecting belong to the connection, which can outlive the command, so it reads the cvar once when it is formed.
	 */
	bool bTreatWarningsAsErrors;

	/** If true, this command will be automatically cleaned up in Tick() */
	bool bAutoDelete;

	/** Whether we are running multi-treaded or not*/
	EConcurrency::Type Concurrency;

	/** Files to perform this operation on */
	TArray< FString > Files;

	/** Changelist to perform this operation on */
	FPerforceSourceControlChangelist Changelist;

	/** Potential error, warning and info message storage */
	FSourceControlResultInfo ResultInfo;

	/**
	 * The warnings from Perforce in ResultInfo.ErrorMessages, as the same FTexts, recorded only when bTreatWarningsAsErrors is false.
	 * FScopedPerforceConnection has the connection record them here, so they can be told apart from errors however the command moves them.
	 */
	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;

	/** Branch names for status queries */
	TArray< FString > StatusBranchNames;

	/** Content roots for branch mapping */
	TArray<FString> ContentRoots;

};
