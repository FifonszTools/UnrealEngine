// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "PerforceSourceControlPrivate.h"
#include "PerforceSourceControlCommand.h"
#include "Memory/SharedBuffer.h"

class FP4ClientUser;
class FPerforceSourceControlProvider;
struct FScWorkspaceInfo;

/** A map containing result of running Perforce command */
class FP4Record : public TMap<FString, FString>
{
public:
	virtual ~FP4Record() = default;

	const FString& operator()(const FString& Key) const
	{
		if (const FString* Found = Find(Key))
		{
			return *Found;
		}
		return EmptyStr;
	}

	const FString& operator()(const TCHAR* Key) const
	{
		if (const FString* Found = FindByHash(FCrc::Strihash_DEPRECATED(Key), Key))
		{
			return *Found;
		}
		return EmptyStr;
	}

private:
	static const FString EmptyStr;
};

typedef TArray<FP4Record> FP4RecordSet;

/** The Perforce file actions (the "action"/"headAction" field of a record) that the plugin treats alike */
namespace UE::PerforceSourceControl
{
	/** Returns true if the action adds the file, which corresponds to EPerforceState::OpenForAdd */
	inline bool IsAddAction(const FString& Action)
	{
		return Action == TEXT("add") || Action == TEXT("move/add");
	}

	/**
	 * Returns true if the action removes the file, which corresponds to EPerforceState::MarkedForDelete.
	 * A revision with one of these actions has no content, so commands like p4 print report it but send no data for it.
	 * "deleted" is not an action Perforce reports today. It is kept because it was always accepted here.
	 */
	inline bool IsDeleteAction(const FString& Action)
	{
		return Action == TEXT("delete") || Action == TEXT("move/delete") || Action == TEXT("deleted");
	}
}

/** Options to be used with FPerforceConnection::EnsureValidConnection */
enum class EConnectionOptions : uint8
{
	/** No options are applied */
	None				= 0,
	/** The connection does not require a workspace to be considered valid */
	WorkspaceOptional	= 1 << 0,
	/** Errors will not be logged but will still be returned to the caller */
	SuppressErrorLogging	= 1 << 1
};
ENUM_CLASS_FLAGS(EConnectionOptions);

/** Optional flags that can be passed in when a command is run */
enum class ERunCommandFlags : uint32
{
	/** No special options selected */
	Default					= 0,
	/** Prevents us writing the full perforce command (once evaluated) to the log file */
	DisableCommandLogging		= 1 << 0,
	/** The same as passing -q to a perforce command as part of the g-opts. Prevents info output from being printed to stdout */
	Quiet					= 1 << 1
};
ENUM_CLASS_FLAGS(ERunCommandFlags);

/**
 * SourceControl.Perforce.TreatWarningsAsErrors decides whether warnings from Perforce fail a command.
 *
 * Warnings are always stored in FSourceControlResultInfo::ErrorMessages while a command runs, because the plugin reads file state
 * from them and filters them by their text. When the cvar is false, each warning is also recorded in a separate list, as the same
 * FText, so it can be recognized later. Success checks use HasBlockingErrors, and ApplyWarningPolicy moves the recorded warnings
 * that are still in ErrorMessages to WarningMessages when the command finishes, only if it succeeded. A failed command reports its
 * warnings as errors, as they may be why it failed. Connecting works the same way: warnings are reported once the outcome is known.
 * Each unit is judged by its own outcome: a command, a connection test, and a connection, which can outlive the command that formed it,
 * so a connection that succeeded reports its warnings as warnings even if a command using it later fails.
 * RunCommand still fails when no records are returned, as callers rely on records being there when it succeeds.
 */
namespace UE::PerforceSourceControl
{
	/** Reads SourceControl.Perforce.TreatWarningsAsErrors */
	bool ShouldTreatWarningsAsErrors();

	/** Returns true if the result has errors other than the recorded warnings that bTreatWarningsAsErrors being false tolerates */
	bool HasBlockingErrors(const FSourceControlResultInfo& ResultInfo, const FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors);

	/** Returns the errors of the result other than the recorded warnings that bTreatWarningsAsErrors being false tolerates */
	TArray<FText> GetBlockingErrors(const FSourceControlResultInfo& ResultInfo, const FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors);

	/**
	 * When bTreatWarningsAsErrors is false, moves the recorded warnings still in ErrorMessages to WarningMessages. Warnings the command
	 * already removed or moved to InfoMessages are not repeated, and messages already in WarningMessages are kept.
	 */
	void ApplyWarningPolicy(FSourceControlResultInfo& ResultInfo, const FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors);

	/** Replaces the messages of the result that the rewrites name, wherever the command moved them */
	void ApplyMessageRewrites(FSourceControlResultInfo& ResultInfo, TConstArrayView<FMessageRewrite> Rewrites);
}

class FPerforceConnection
{
public:
	//This constructor is strictly for internal questions to perforce (get client spec list, etc)
	// When OutResultInfo is set, errors encountered will be added to it and when not set (nullptr) errors will be logged immediately
	// bInTreatWarningsAsErrors is SourceControl.Perforce.TreatWarningsAsErrors as read by the caller, used for connecting, logging in and disconnecting
	FPerforceConnection(const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& InSCCProvider, FSourceControlResultInfo* OutResultInfo,
		bool bInTreatWarningsAsErrors = UE::PerforceSourceControl::ShouldTreatWarningsAsErrors());
	/** API Specific close of source control project*/
	~FPerforceConnection();

	/** 
	 * Attempts to automatically detect the workspace to use based on the working directory.
	 * Warnings that bTreatWarningsAsErrors being false tolerates are added to OutToleratedWarnings instead of OutErrorMessages.
	 */
	static bool AutoDetectWorkspace(const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& SCCProvider, bool bTreatWarningsAsErrors, FString& OutWorkspaceName,
		TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings);

	/**
	 * Set up a connection to the server with the given credentials. The function can attempt to autodetect missing credentials or fix incorrect ones with
	 * the final credentials being returned to the caller.
	 * 
	 * @param InSettings			The initial connection credentials.
	 * @param SCCProvider			The provider that is setting up the connection.
	 * @param Options				Used to specialize initialization behavior, @see EConnectionOptions.
	 * @param OutSettings			The finalized connection credentials. If the connection failed then this will contain the credentials that were 
	 *								used for the step that failed.
	 * @param OutConnectionErrors	A collection of errors encountered.
	 * 
	 * @return - True if a valid connection was established, otherwise false.
	 */
	static bool EnsureValidConnection(	const FPerforceConnectionInfo& InSettings, FPerforceSourceControlProvider& SCCProvider, EConnectionOptions Options,
										FPerforceConnectionInfo& OutSettings, ISourceControlProvider::FInitResult::FConnectionErrors& OutConnectionErrors);

	/**
	 * Get all Perforce workspaces for the current host
	 * @param InConnectionInfo	Connection credentials
	 * @param InOnIsCancelled	Delegate called to check for operation cancellation.
	 * @param OutWorkspaceInfos	Workspace infos output.
	 * @param OutErrorMessages	Any error messages output.
	 * @return - True if successful
	 */
	bool GetWorkspaces(const FPerforceConnectionInfo& InConnectionInfo, FOnIsCancelled InOnIsCancelled, TArray<FScWorkspaceInfo>& OutWorkspaceInfos, FSourceControlResultInfo& OutResultInfo);

	/**
	 * Get Perforce workspaces under which of the current project is located
	 * @param InConnectionInfo	Connection credentials
	 * @param InOnIsCancelled	Delegate called to check for operation cancellation.
	 * @param OutWorkspaceNames	Workspace names output.
	 * @param OutErrorMessages	Any error messages output.
	 * @return - True if successful
	 */
	bool GetProjectWorkspaces(const FPerforceConnectionInfo& InConnectionInfo, FOnIsCancelled InOnIsCancelled, TArray<FString>& OutWorkspaceNames, FSourceControlResultInfo& OutResultInfo);

	/** Returns true if connection is currently active */
	bool IsValidConnection();

	/**
	 * Checks that the server still answers on this connection, for connections that sat idle in a pool.
	 * Also refreshes the client root, which may have changed on the server since the connection was formed.
	 * Errors are not reported, a failure just means the connection should be discarded.
	 *
	 * @return true if the connection can be used
	 */
	bool Revalidate();

	/** Returns true if file is ignored through p4ignore */
	bool IsIgnored(const FString& InFile);

	/** If the connection is valid, disconnect from the server */
	void Disconnect();

	/** Returns the platform time of the last time the connection successfully communicated with the server */
	double GetLatestCommuncationTime() const;

	/** Returns an id unique to this connection, which a later connection at the same address does not share */
	uint64 GetId() const { return Id; }

	/**
	 * Runs internal perforce command, catches exceptions, returns results
	 */
	bool RunCommand(const FString& InCommand, const TArray<FString>& InParameters, FP4RecordSet& OutRecordSet, FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped)
	{
		return RunCommand(InCommand, InParameters, OutRecordSet, nullptr, OutResultInfo, InIsCancelled, OutConnectionDropped);
	}

	/**
	 * Runs internal perforce command, catches exceptions, returns results
	 */
	bool RunCommand(const FString& InCommand, const TArray<FString>& InParameters, FP4RecordSet& OutRecordSet, TArray<FSharedBuffer>* OutData, FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags = ERunCommandFlags::Default);

	/**
	 * Runs 'p4 print -q' on a single file and writes its contents to a local file as they are received.
	 * The local path is never sent to the server, so it can hold characters that the server's charset cannot,
	 * and the file is written in chunks rather than held in memory as a whole.
	 * Text files get the line endings, encoding and BOM that 'p4 print -o' would have written them with.
	 * The file is first written to a .tmp file next to InLocalFilePath, so that it can be renamed into place on the same volume.
	 * Executable file types get the executable bit on Linux and Mac. Unlike 'p4 print -o', a symlink is written as a file holding its target.
	 *
	 * @param InDepotFile			The file to print, as passed to 'p4 print'.
	 * @param InLocalFilePath		The local file to write, created along with its directory if needed.
	 * @param OutRecordSet			The tagged output of 'p4 print', one record for the printed file.
	 * @param OutResultInfo			Struct that will end up containing info and error messages for the command.
	 * @param InIsCancelled			Delegate allowing the canceling of the command if needed.
	 * @param OutConnectionDropped	Set to true if the connection was dropped while the command ran.
	 * @param RunFlags				Options for running the command, @see ERunCommandFlags.
	 *
	 * @return True if the whole file was written to InLocalFilePath, replacing it even if read-only, and the print had no blocking errors.
	 *         On failure InLocalFilePath is left as it was, as far as the file system allows.
	 */
	bool PrintToFile(const FString& InDepotFile, const FString& InLocalFilePath, FP4RecordSet& OutRecordSet, FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags = ERunCommandFlags::Default);

	/**
	 * Creates a changelist with the specified description
	 */
	int32 CreatePendingChangelist(const FText &Description, const TArray<FString>& InFiles, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo);

	/**
	 * Edits a changelist with a new description
	 */
	int32 EditPendingChangelist(const FText& NewDescription, int32 ChangelistNumber, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo);

	/** 
	 * Creates a workspace based on the spec provided via the WorkspaceSpec.
	 * 
	 * @param WorkspaceSpec		The specification of the workspace to create
	 * @param InIsCancelled		Delegate allowing the canceling of the command if needed
	 * @param OutResultInfo		Struct that will end up containing info and error messages for the operation
	 * 
	 * @return Returns true if no errors were encountered, otherwise false
	 */
	bool CreateWorkspace(FStringView WorkspaceSpec, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo);

	/**
	 * Attempt to login - some servers will require this 
	 * @param	InConnectionInfo		Credentials to use
	 * @return true if successful
	 */
	bool Login(const FPerforceConnectionInfo& InConnectionInfo);

	/**
	 * Make a valid connection if possible
	 * @param InConnectionInfo		Connection credentials
	 * @param OutResultInfo Optional structure to store errors encountered while establishing the connection.
	 *                      When set to nullptr, errors will be immediately logged.
	 */
	void EstablishConnection(const FPerforceConnectionInfo& InConnectionInfo, FSourceControlResultInfo* OutResultInfo);

	/** 
	 * Return the user of the connection
	 * 
	 * @return The current perforce user, this will be blank if the connect failed.
	 */
	FString GetUser();

	/** The credentials this connection was established with */
	const FPerforceConnectionInfo& GetConnectionInfo() const { return ConnectionInfo; }

	/** How the commands run over a connection handle warnings from Perforce */
	struct FWarningPolicy
	{
		/** When set, each warning is also added here, see FPerforceSourceControlCommand::RecordedWarnings */
		UE::PerforceSourceControl::FTextIdentitySet* RecordedWarnings = nullptr;

		/** SourceControl.Perforce.TreatWarningsAsErrors as read by the command using the connection */
		bool bTreatWarningsAsErrors = true;
	};

	/** Sets the warning policy, as FScopedPerforceConnection does for the command using the connection, and returns the previous one */
	FWarningPolicy SetWarningPolicy(const FWarningPolicy& InWarningPolicy);

public:
	
	/** Perforce API client object */
	ClientApi P4Client;

	/** The current root for the client workspace */
	FString ClientRoot;

	/** true if connection was successfully established */
	bool bEstablishedConnection;

	/** Is this a connection to a unicode server? */ 
	bool bIsUnicode;

	/** A record of the last time the connection was used */
	double LatestCommunicateTime;

	/** The number of commands that have communicated with the server over this connection.
	 * The server holds on to memory for as long as a connection is open, so this is used to retire busy connections. */
	int32 CommandCount;

private:
	/** Runs a command on the server and records it for idle expiry and for retiring busy connections */
	void RunClientCommand(const char* InCommand, ClientUser* InUser);

	/** Runs a perforce command, passing its results to InUser, and returns true if the command returned any records */
	bool RunCommandWithClientUser(const FString& InCommand, const TArray<FString>& InParameters, FP4ClientUser& InUser, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags);

	/** Replaces InFilePath, even if read-only, with InNewFilePath. On failure InFilePath is left as it was, as far as the file system allows. */
	static bool ReplaceFile(const FString& InFilePath, const FString& InNewFilePath, FSourceControlResultInfo& OutResultInfo);

	/** Sets ClientRoot from the value reported by the server, normalized so that it ends with a separator or is null */
	void SetClientRoot(const FString& InClientRoot);

	/**
	 * Returns the LineEnd option of the client workspace, which decides how PrintToFile writes text files, or "local" if it can't be read.
	 * Errors are only added to OutResultInfo when the connection dropped.
	 */
	const FString& GetClientLineEnd(FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped);

	TOptional<FString> ClientLineEnd;

	/** Returns true if the result has errors other than warnings the warning policy tolerates */
	bool HasBlockingErrors(const FSourceControlResultInfo& InResultInfo) const;

	/** How the command using the connection handles warnings from Perforce, see SetWarningPolicy */
	FWarningPolicy WarningPolicy;

	/** SourceControl.Perforce.TreatWarningsAsErrors as read when the connection was formed, used for connecting, logging in and disconnecting */
	bool bTreatConnectionWarningsAsErrors = true;

	/** See GetId */
	uint64 Id = 0;

	/** The credentials this connection was established with */
	FPerforceConnectionInfo ConnectionInfo;

	/** The source control provider that the connection is working from */
	FPerforceSourceControlProvider& SCCProvider;
};

/**
 * Connection that is used within specific scope
 */
class FScopedPerforceConnection
{
public:
	/** 
	 * Constructor - establish a connection.
	 * The concurrency of the passed in command determines whether the persistent connection is 
	 * used or another connection is established (connections cannot safely be used across different
	 * threads).
	 */
	FScopedPerforceConnection( class FPerforceSourceControlCommand& InCommand);

	/** 
	 * Constructor - establish a connection.
	 * The concurrency passed in determines whether the persistent connection is used or another 
	 * connection is established (connections cannot safely be used across different threads).
	 */
	FScopedPerforceConnection( EConcurrency::Type InConcurrency, FPerforceSourceControlProvider& SCCProvider);

	/**
	 * Destructor - temporary connections are returned to the provider's pool of idle connections
	 * for reuse by a later command or disconnected if they cannot be reused
	 */
	~FScopedPerforceConnection();

	/** Get the connection wrapped by this class */
	FPerforceConnection& GetConnection() const
	{
		return *Connection;
	}

	/** Check if this connection is valid */
	bool IsValid() const
	{
		return Connection != NULL;
	}

private:
	/** Set up the connection */
	void Initialize(const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& SCCProvider, FSourceControlResultInfo* OutResultInfo);

private:
	/** The perforce connection we are using */
	FPerforceConnection* Connection;

	/** The provider the connection came from and is returned to */
	FPerforceSourceControlProvider* Provider;

	/** The concurrency of this connection */
	EConcurrency::Type Concurrency;

	/** The provider's pool generation from before the connection was taken from the pool or formed */
	uint32 PoolGeneration = 0;

	/** The connection's warning policy from before a command set its own, restored when the scope ends */
	TOptional<FPerforceConnection::FWarningPolicy> PreviousWarningPolicy;

	/** The id of the persistent connection, to tell whether a nested scope replaced it */
	uint64 PersistentConnectionId = 0;
};
