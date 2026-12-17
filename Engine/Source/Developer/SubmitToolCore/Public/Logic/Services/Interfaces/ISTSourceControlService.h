// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Logic/Services/Interfaces/ISubmitToolService.h"
#include "Parameters/SubmitToolParameters.h"
#include "Memory/SharedBuffer.h"
#include "Tasks/Task.h"
#include "Misc/Base64.h"
#include "Logging/SubmitToolLog.h"
#include <atomic>

struct FAuthTicket
{
public:
	FAuthTicket() = default;
	FAuthTicket(const FString& InUsername, const FString& InPassword) : Username(InUsername), Password(InPassword) {}
	FAuthTicket(FStringView TicketString)
	{
		int32 ChopIndex;
		if(TicketString.FindChar(':', ChopIndex))
		{
			Username = TicketString.Left(ChopIndex);
			Password = TicketString.RightChop(ChopIndex + 1);
		}
	}
	virtual ~FAuthTicket() {}

	virtual FString ToString() const
	{
		return TEXT("Basic ") + FBase64::Encode(Username + TEXT(":") + Password);
	}

	bool IsValid() const
	{
		return !Username.IsEmpty() && !Password.IsEmpty();
	}
	FString Username;
private:
	FString Password;
};

struct FUserData
{
	FUserData(const FString& Username, const FString& Name, const FString& Email) : Name(Name), Username(Username), Email(Email)
	{}

	FString Name;
	FString Username;
	FString Email;

	bool Contains(const FString& SubString) const
	{
		return Name.Contains(SubString, ESearchCase::IgnoreCase) ||
			Username.Contains(SubString, ESearchCase::IgnoreCase) ||
			Email.Contains(SubString, ESearchCase::IgnoreCase);
	}

	FString GetDisplayText()
	{
		return Name + " - " + Username + " - " + Email;
	}
};

struct FSCResultInfo
{
	/** Append any messages from another FSCResultInfo, ensuring to keep any already accumulated info. */
	void Append(const FSCResultInfo& InResultInfo)
	{
		InfoMessages.Append(InResultInfo.InfoMessages);
		ErrorMessages.Append(InResultInfo.ErrorMessages);
	}

	bool HasErrors() const
	{
		return !ErrorMessages.IsEmpty();
	}

	/** Info and/or warning message storage */
	TArray<FText> InfoMessages;

	/** Potential error message storage */
	TArray<FText> ErrorMessages;
};


struct FSCCStream
{
public:
	FSCCStream(const FString& InName, const FString& InParent, const FString& InType)
		: Name(InName), Parent(InParent), Type(InType)
	{}
	const FString Name;
	const FString Parent;
	const FString Type;

	TArray<const FString> AdditionalImportPaths;
};

using FSCCRecord = TMap<FString, FString>;
using FSCCRecordSet = TArray<FSCCRecord>;

struct FSCCommandConfig
{
	bool bCollectData = false;
	bool bSilentErrors = false;
	bool bCanCancel = true;
};

struct FSCCommand
{
	FSCCommand() = default;
	FSCCommand(FString&& InCommand, TArray<FString>&& InArgs, FSCCommandConfig InConfig = {})
		 : Command(MoveTemp(InCommand)), Args(MoveTemp(InArgs)), Config(MoveTemp(InConfig))
	{}
	
	// in
	FString Command;
	TArray<FString> Args;
	FSCCommandConfig Config;
	FString InputData;
	// out
	FSCCRecordSet Values;
	FSCResultInfo Results;
	TMap<FString, FSharedBuffer> Data;
	bool bSuccess = false;
	bool bDroppedConnection = false;
};

DECLARE_MULTICAST_DELEGATE_OneParam(FOnUsersGet, TArray<TSharedPtr<FUserData>>& /*Users*/)
DECLARE_MULTICAST_DELEGATE_OneParam(FOnGroupsGet, TArray<TSharedPtr<FString>>& /*Groups*/)
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnUsersAndGroupsGet, TArray<TSharedPtr<FUserData>>& /*Users*/, TArray<TSharedPtr<FString>>& /*Groups*/)

using FOnSCCCommandComplete = TDelegate<void(const FSCCommand&)>;

class ISTSourceControlService : public ISubmitToolService, public TSharedFromThis<ISTSourceControlService>
{
public:
	virtual void InitializeParameters(const FSubmitToolParameters& InParameters) = 0;

	// Which revision control system this service fronts, as reported to logs and the headless events.
	virtual FString GetProviderName() const { return TEXT("Perforce"); }
	virtual void GetUsers(const FOnUsersGet::FDelegate& Callback) = 0;
	virtual void GetGroups(const FOnGroupsGet::FDelegate& Callback) = 0;
	virtual void GetUsersAndGroups(const FOnUsersAndGroupsGet::FDelegate& Callback) = 0;

	virtual UE::Tasks::TTask<bool> DownloadFiles(TArray<FString>&& FilePaths, TSharedPtr<TMap<FString, FSharedBuffer>> OutFileBuffers, bool bSilentErrors = false) = 0;
	virtual const TArray<TSharedPtr<FUserData>>& GetRecentUsers() const = 0;
	virtual void AddRecentUser(TSharedPtr<FUserData>& User) = 0;
	virtual const TArray<TSharedPtr<FString>>& GetRecentGroups() const = 0;
	virtual void AddRecentGroup(TSharedPtr<FString>& Group) = 0;

	virtual TSharedPtr<FUserData> GetUserDataFromCache(const FString& Username) const = 0;

	// For a provider whose GetUsers is not the full directory: checks a typed login with the server.
	// Answers null when nobody has it.
	virtual void FindUserByLogin(const FString& InLogin, TFunction<void(TSharedPtr<FUserData>)> InOnComplete) { InOnComplete(GetUserDataFromCache(InLogin)); }

	virtual const TArray<FSCCStream*>& GetClientStreams() const = 0;
	virtual const FSCCStream* GetSCCStream(const FString& InStreamName) = 0;
	virtual const FString GetRootStreamName() = 0;
	virtual const FString GetCurrentStreamName() = 0;
	
	// The P4 stream the active client maps to, regardless of any working-tree
	// abstraction the provider exposes via GetCurrentStreamName().
	virtual const FString GetP4StreamName() { return GetCurrentStreamName(); }

	// Stream key for the config service, available before the stream hierarchy is parsed. Empty when unknown.
	virtual UE::Tasks::TTask<FString> GetStartupStreamKey() { return UE::Tasks::MakeCompletedTask<FString>(); }

	virtual int32 GetDepotStreamDepth(const FString& InDepotName) = 0;
	// By value: implementations cache this from a task thread, so a reference into their member would race the caller.
	virtual FAuthTicket GetAuthTicket() = 0;
	virtual void RequestCancel() = 0;
	virtual bool CanCancel() const = 0;
	virtual bool IsBusy() const = 0;

	TSharedPtr<ISTSourceControlService> KeepAliveWhileRunning()
	{
		return DoesSharedInstanceExist() ? AsShared().ToSharedPtr() : nullptr;
	}

	// Completion callbacks bind raw pointers into services the model owns.
	void StopCompletionCallbacks() { bDispatchCompletionCallbacks = false; }

	void RunCommand(FSCCommand&& InCommand, FOnSCCCommandComplete InCompleteCallback)
	{
		check(InCompleteCallback.IsBound());
		TSharedRef<FSCCommand> Command = MakeShared<FSCCommand>(MoveTemp(InCommand));

		UE::Tasks::FTask CommandTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning(), Command, InCompleteCallback]
		{
			Command->bSuccess = RunCommandInternal(*Command);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self, InCompleteCallback, Command]
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*FString::Printf(TEXT("RunP4Command_%s_Callback"), *Command->Command));

				if (!Self.IsValid())
				{
					UE_LOGF(LogSubmitToolP4, Warning, "Dropped the completion callback for p4 %ls, the source control service has no shared reference.", *Command->Command);
					return;
				}

				if (Self->bDispatchCompletionCallbacks)
				{
					InCompleteCallback.Execute(*Command);
				}
			}, LowLevelTasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		});
	}

	// Runs the command in a task thread and the provided callback in a dependent GT task.
	void RunCommand(FString&& InCommand, TArray<FString>&& InAdditionalArgs, FOnSCCCommandComplete InCompleteCallback, const FSCCommandConfig& AdditionalConfig = FSCCommandConfig())
	{
		check(InCompleteCallback.IsBound());
		RunCommand(FSCCommand(MoveTemp(InCommand), MoveTemp(InAdditionalArgs), AdditionalConfig), InCompleteCallback);
	}

	// Runs the command in a task thread, calling GetResult() will wait until the task is completed and return the command data.
	UE::Tasks::TTask<TSharedRef<FSCCommand>> RunCommand(FString&& InCommand, TArray<FString>&& InAdditionalArgs, const FSCCommandConfig& AdditionalConfig = FSCCommandConfig())
	{
		TSharedRef<FSCCommand> Command = MakeShared<FSCCommand>(MoveTemp(InCommand), MoveTemp(InAdditionalArgs), AdditionalConfig);
		return UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning(), Command]
		{
			Command->bSuccess = RunCommandInternal(*Command);
			return Command;
		});
	}

	// Runs the command synchronously and returns the command data
	FSCCommand RunSyncCommand(FString&& InCommand, TArray<FString>&& InAdditionalArgs, const FSCCommandConfig& AdditionalConfig = FSCCommandConfig())
	{
		FSCCommand Command(MoveTemp(InCommand), MoveTemp(InAdditionalArgs), AdditionalConfig);
		Command.bSuccess = RunCommandInternal(Command);
		return MoveTemp(Command);
	}

	void RunSyncCommand(FSCCommand& InCommand)
	{
		InCommand.bSuccess = RunCommandInternal(InCommand);
	}
protected:
	virtual bool RunCommandInternal(FSCCommand& InCommand) = 0;

private:
	std::atomic<bool> bDispatchCompletionCallbacks = true;
};

Expose_TNameOf(ISTSourceControlService);
