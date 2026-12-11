// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/DateTime.h"
#include "Misc/Optional.h"
#include "Misc/Timespan.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

// A per-run JSON file that tools such as P4 clients read to show what a SubmitTool run is doing, without polling it.
//
// Location: %LOCALAPPDATA%\SubmitTool\Status\<pid>.json, or the -status-file path. The name stays the same when a
// -cl=default run learns its changelist number. Written atomically (temp file renamed over it) and only when its
// content changes, at most a few times a second; never as a heartbeat. On exit a last write sets exitedAt and the
// final phase, and the file stays so a reader sees how the run ended. exitedAt null with a dead pid, or with a pid
// whose process was created after startedAt (a pid reused after a crash or a reboot), is a run that crashed or was
// killed. startedAt is rounded up to the millisecond, so the process of the run itself never has a later creation time.
// Every SubmitTool start deletes the files of runs that ended, by any path, and were last written more than a day ago.
//
// Schema (version 1; fields are only ever added). Times are UTC ISO-8601 with a Z, null when unknown.
//   version, pid, hwnd (main window handle as a number, 0 without one), mode (gui | headless), provider (Perforce | Lore),
//   server, user, client, change (0 until a -cl=default changelist exists, and on Lore), revision (Lore, else null),
//   startedAt (the process creation time), updatedAt, exitedAt,
//   appState (SubmitTool's own state: Initializing | WaitingUserInput | Errored | P4BlockingOperation | Submitting | Finished),
//   phase (Starting | Validating | Preflight | WaitingForUser | Busy | Submitting | Submitted | IntegrationRequested |
//          Failed | Closed),
//   submittable (the Submit button would submit now), needsAttention,
//   attentionKind (dialog | error | actionRequired | validatorFailed | readyToSubmit, or null), attentionReason,
//   validators[] {id, name, state (NotRun | Queued | Running | Passed | Warnings | Failed | Skipped), required,
//                 failureReason, message (first error, else first warning; null when there is none), startedAt,
//                 finishedAt, links[] {label, url}},
//   preflights[] {hordeServer, jobId, url, template, startedAt, state (running | completed),
//                 outcome (success | warnings | failure | unspecified, or null), stepsDone, stepsTotal},
//   shelf {seenAt, shelvedAt, files[] {depotFile, action, type, digest}} or null,
//   submittedChange (the submitted changelist number, or null),
//   exitCode (the headless -validate exit code, set on exit; null for a GUI run and before exit).
// In the final write, a validator still queued or running is Skipped with failureReason "cancelled". The final phase is
// Submitted once the change landed, also when a Lore change request then could not be created (exitCode 8 says so);
// else Failed after an error, a failed last submit, or a headless exit code for a session error, timeout or failed
// submit; failed validators alone leave it Closed.
// shelf.seenAt is when this run first saw the shelf with its current files and digests; shelvedAt is the same time
// when the shelf changed during the run, and null for the shelf that was already there when the run read it first.
// An empty digest means it is not known.

struct FSubmitToolStatusLink
{
	FString Label;
	FString Url;
};

struct FSubmitToolStatusValidator
{
	FString Id;
	FString Name;
	FString State;
	bool bRequired = false;
	FString FailureReason;
	FString Message;
	TOptional<FDateTime> StartedAt;
	TOptional<FDateTime> FinishedAt;
	TArray<FSubmitToolStatusLink> Links;
};

struct FSubmitToolStatusPreflight
{
	FString HordeServer;
	FString JobId;
	FString Url;
	FString Template;
	TOptional<FDateTime> StartedAt;
	FString State;
	FString Outcome;
	int32 StepsDone = 0;
	int32 StepsTotal = 0;
};

struct FSubmitToolStatusShelfFile
{
	FString DepotFile;
	FString Action;
	FString Type;
	FString Digest;
};

struct FSubmitToolStatusShelf
{
	FDateTime SeenAt;
	TOptional<FDateTime> ShelvedAt;
	TArray<FSubmitToolStatusShelfFile> Files;
	/** Per file, the last digest known, kept while a reshelve has cleared it so the digest read after it is compared with it. Not written. */
	TArray<FString> KnownDigests;
	/** Hash of Files; the writer compares it instead of the file list, which can hold thousands of entries. */
	uint32 Signature = 0;
};

struct FSubmitToolStatus
{
	uint32 ProcessId = 0;
	uint64 WindowHandle = 0;
	FString Mode;
	FString Provider;
	FString Server;
	FString User;
	FString Client;
	int64 Change = 0;
	FString Revision;
	FDateTime StartedAt;
	FString AppState;
	FString Phase;
	bool bSubmittable = false;
	bool bNeedsAttention = false;
	FString AttentionKind;
	FString AttentionReason;
	TArray<FSubmitToolStatusValidator> Validators;
	TArray<FSubmitToolStatusPreflight> Preflights;
	/** Shared, so a snapshot taken a few times a second does not copy a shelf of thousands of files; null when there is none or it is not known. */
	TSharedPtr<const FSubmitToolStatusShelf> Shelf;
	int64 SubmittedChange = 0;
	TOptional<int32> ExitCode;
};

/** Writes one run's status file. Not thread-safe: call it from one thread. */
class FSubmitToolStatusFile
{
public:
	static constexpr int32 SchemaVersion = 1;

	explicit FSubmitToolStatusFile(FString InFilePath);

	static FString GetDefaultDirectory();
	static FString GetDefaultFilePath(uint32 InProcessId);
	/** When this process was created, rounded up to the millisecond so it is never earlier than the OS value. Falls back to now off Windows. */
	static FDateTime GetProcessStartTime();
	/**
	 * Whether the run that wrote a status file still runs: its pid is alive and that process started no later than InStartedAt,
	 * so a pid reused after a crash or a reboot does not count. A process this user may not open counts as alive. With
	 * InStartedAt MinValue only the pid is checked.
	 */
	static bool IsRunAlive(uint32 InProcessId, const FDateTime& InStartedAt);

	/**
	 * Deletes, in InDirectory, the <pid>.json files last written before InNow - InMaxAge whose run is not alive (InIsRunAlive
	 * gets the pid and the file's startedAt), and the <pid>.json.tmp files that are that old or whose pid is not alive.
	 * Returns how many files it deleted.
	 */
	static int32 DeleteStaleFiles(const FString& InDirectory, TFunctionRef<bool(uint32, const FDateTime&)> InIsRunAlive, const FDateTime& InNow, const FTimespan& InMaxAge);

	/** The document for InStatus, condensed. */
	static FString ToJson(const FSubmitToolStatus& InStatus, const FDateTime& InUpdatedAt, const TOptional<FDateTime>& InExitedAt);

	/** Writes the file when InStatus differs from what was last written. Returns true when it wrote. */
	bool Update(const FSubmitToolStatus& InStatus, const FDateTime& InNow);
	/** Writes the final document with exitedAt set, whether or not it changed. */
	bool WriteExit(const FSubmitToolStatus& InStatus, const FDateTime& InNow);

	const FString& GetFilePath() const { return FilePath; }

private:
	bool Write(const FSubmitToolStatus& InStatus, const FDateTime& InNow, const TOptional<FDateTime>& InExitedAt);
	static FString MakeSignature(const FSubmitToolStatus& InStatus);

	FString FilePath;
	FString LastSignature;
	bool bLoggedWriteFailure = false;
};
