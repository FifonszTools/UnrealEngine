// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Lore/LoreChangelistService.h"

#include "CommandLine/CmdLineParameters.h"
#include "Configuration/Configuration.h"
#include "Logging/SubmitToolLog.h"
#include "Logic/Services/Interfaces/IReviewService.h"
#include "Logic/Services/SubmitToolServiceProvider.h"
#include "Lore/LoreAttributes.h"
#include "Lore/LoreRuntime.h"
#include "Lore/LoreWorkspace.h"
#include "Lore/SubmitToolLore.h"
#include "LoreCoreAPI.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "SubmitToolCoreUtils.h"

#include <stdio.h>
#if PLATFORM_WINDOWS
#include <io.h>
#else
#include <unistd.h>
#endif

#define LOCTEXT_NAMESPACE "LoreChangelistService"

namespace LoreChangelistServicePrivate
{
	ESCFileState ToFileState(const lore_file_action_t InAction)
	{
		switch (InAction)
		{
		case LORE_FILE_ACTION_ADD:
		case LORE_FILE_ACTION_MOVE:
		case LORE_FILE_ACTION_COPY:
			return ESCFileState::Add;
		case LORE_FILE_ACTION_DELETE:
			return ESCFileState::Delete;
		default:
			return ESCFileState::Edit;
		}
	}

	FSCFileRef MakeFile(const FString& InRootDir, const FLoreParameters& InParameters, const FString& InRelativePath, const lore_file_action_t InAction, const FString& InFromPath)
	{
		const FString LocalPath = FPaths::Combine(InRootDir, InRelativePath);
		const FString MovedFrom = InAction == LORE_FILE_ACTION_MOVE && !InFromPath.IsEmpty() ? FPaths::Combine(InRootDir, InFromPath) : FString();
		const FString DepotPath = FLoreChangelistService::MakeDepotPath(InParameters.DepotPathPrefix, InRelativePath, LocalPath);
		return MakeShared<FSCFile>(LocalPath, DepotPath, ToFileState(InAction), FString(), MovedFrom);
	}

	void AppendResultErrors(const TCHAR* InOperation, FLoreResult& InResult, TArray<FString>& OutErrors)
	{
		// Lore's own error text is kept verbatim: an authorization refusal must reach the caller as written.
		if (InResult.Errors.IsEmpty())
		{
			OutErrors.Add(FString::Printf(TEXT("lore %s ended with status %d"), InOperation, InResult.StatusCode));
		}
		else
		{
			for (const FString& Error : InResult.Errors)
			{
				OutErrors.Add(FString::Printf(TEXT("lore %s (status %d): %s"), InOperation, InResult.StatusCode, *Error));
			}
		}
	}

	// Set and read on the game thread only: services read it when they are constructed.
	TSharedPtr<const FLoreChangelistBackend> BackendOverride;

	// LoreCore's commit and push give no sign of life in some phases (a commit on top of a large merge spends
	// minutes in its history step), so a step that runs long reports its elapsed time to the Summary.
	class FStepProgressLog
	{
	public:
		static constexpr uint64 EventIntervalMs = 5000;
		static constexpr double LogIntervalSeconds = 15.0;

		explicit FStepProgressLog(const TCHAR* InStep)
			: Step(InStep)
			, StartSeconds(FPlatformTime::Seconds())
			, LastLogSeconds(StartSeconds)
		{
		}

		void Update(const FString& InDetail = FString())
		{
			if (!InDetail.IsEmpty())
			{
				Detail = InDetail;
			}
			const double Now = FPlatformTime::Seconds();
			if (Now - LastLogSeconds < LogIntervalSeconds)
			{
				return;
			}
			LastLogSeconds = Now;
			UE_LOGF(LogSubmitTool, Display, "Lore: still %ls, %ls elapsed%ls%ls", Step, *FormatElapsed(Now - StartSeconds), Detail.IsEmpty() ? TEXT("") : TEXT(": "), *Detail);
		}

		FString GetElapsed() const
		{
			return FormatElapsed(FPlatformTime::Seconds() - StartSeconds);
		}

	private:
		static FString FormatElapsed(double InSeconds)
		{
			const int32 Seconds = FMath::FloorToInt32(InSeconds);
			return FString::Printf(TEXT("%d:%02d"), Seconds / 60, Seconds % 60);
		}

		const TCHAR* Step;
		const double StartSeconds;
		double LastLogSeconds;
		FString Detail;
	};

	void PushBranch(FLoreGlobalArgs& InGlobals, const FString& InBranchName, FLoreSubmitResult& InOutResult)
	{
		InOutResult.Failure = ELoreSubmitFailure::Push;
		UE_LOGF(LogSubmitTool, Display, "Lore: pushing branch '%ls'.", *InBranchName);
		FStepProgressLog Progress(TEXT("pushing"));
		const auto Handler = [&Progress](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreBranchPushFragmentProgressEventDataView Push = Event.AsBranchPushFragmentProgress())
			{
				Progress.Update(FString::Printf(TEXT("%llu of %llu fragments, %.1f of %.1f MB"), Push.GetComplete(), Push.GetCount(),
					Push.GetBytesTransferred() / (1024.0 * 1024.0), Push.GetBytesTotal() / (1024.0 * 1024.0)));
			}
			else if (Event.AsProgress())
			{
				Progress.Update();
			}
		};

		FLoreBranchPushArgs Args;
		Args.SetBranch(InBranchName);
		FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
		FLoreResult Result = LoreCore::LoreBranchPush(InGlobals, Args, Callback);
		if (!Result.IsSuccess())
		{
			AppendResultErrors(TEXT("push"), Result, InOutResult.Errors);
			return;
		}
		InOutResult.bPushed = true;
		InOutResult.Failure = ELoreSubmitFailure::None;
		UE_LOGF(LogSubmitToolDebug, Log, "Lore: push took %ls.", *Progress.GetElapsed());
	}

	// A revision hash branch metadata value, hash or string typed; OutValue is empty when the key is unset or not a revision id.
	bool ReadBranchRevisionMetadata(const FLoreGlobalArgs& InGlobals, const FString& InBranch, const TCHAR* InKey, FString& OutValue, FString& OutError)
	{
		OutValue.Reset();
		const auto Handler = [InKey, &OutValue](FLoreEventView Event, uint64)
		{
			if (FLoreMetadataEventDataView Metadata = Event.AsMetadata())
			{
				if (Metadata.GetKey().ToString() != InKey)
				{
					return;
				}
				const FLoreMetadataView Value = Metadata.GetValue();
				if (Value.GetType() == LORE_METADATA_TYPE_HASH)
				{
					OutValue = Value.GetHash().ToString().ToLower();
				}
				else if (Value.GetType() == LORE_METADATA_TYPE_STRING)
				{
					OutValue = Value.GetString().ToString().TrimStartAndEnd().ToLower();
				}
			}
		};

		FLoreBranchMetadataGetArgs Args;
		Args.SetBranch(InBranch).SetKey(InKey);
		FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
		FLoreResult Result = LoreCore::LoreBranchMetadataGet(InGlobals, Args, Callback);
		if (!Result.IsSuccess())
		{
			TArray<FString> Errors;
			AppendResultErrors(TEXT("branch metadata get"), Result, Errors);
			OutError = FString::Join(Errors, TEXT(" | "));
			OutValue.Reset();
			return false;
		}
		if (!FLoreAttributeMapper::IsRevisionId(OutValue))
		{
			OutValue.Reset();
		}
		return true;
	}
}

void FLoreChangelistService::SetBackendOverride(TSharedPtr<const FLoreChangelistBackend> InBackend)
{
	check(IsInGameThread());
	LoreChangelistServicePrivate::BackendOverride = MoveTemp(InBackend);
}

TSharedRef<const FLoreChangelistBackend> FLoreChangelistService::MakeLoreCoreBackend()
{
	TSharedRef<FLoreChangelistBackend> LoreCoreBackend = MakeShared<FLoreChangelistBackend>();
	LoreCoreBackend->ResolveOfficialBranch = &FLoreOfficialBranchResolver::Query;
	LoreCoreBackend->QueryWorkingState = &FLoreChangelistService::QueryWorkingState;
	LoreCoreBackend->QueryRevisionState = &FLoreChangelistService::QueryRevisionState;
	LoreCoreBackend->CommitAndPush = &FLoreChangelistService::CommitAndPush;
	LoreCoreBackend->QueryReviewRange = &FLoreChangelistService::QueryReviewRange;
	LoreCoreBackend->RecordValidatedRevision = &FLoreChangelistService::RecordValidatedRevision;
	LoreCoreBackend->ReadValidatedAnchor = &FLoreChangelistService::ReadValidatedAnchor;
	return LoreCoreBackend;
}

FLoreChangelistService::FLoreChangelistService(
	const FSubmitToolParameters& InParameters,
	const FString& InRootDir,
	const TSharedPtr<FSubmitToolServiceProvider> InServiceProvider,
	const FOnChangeListReadyDelegate& InCLReadyCallback,
	const FOnChangelistRefreshDelegate& InCLRefreshCallback)
	: Parameters(InParameters)
	, ServiceProvider(InServiceProvider)
	, CLReadyCallback(InCLReadyCallback)
	, CLRefreshCallback(InCLRefreshCallback)
	, Backend(LoreChangelistServicePrivate::BackendOverride.IsValid() ? LoreChangelistServicePrivate::BackendOverride.ToSharedRef() : MakeLoreCoreBackend())
	, RootDir(InRootDir)
{
	if (RootDir.IsEmpty())
	{
		InitError = FString::Printf(TEXT("the Lore change service needs the Lore workspace root (-%s), none was given"), *FSubmitToolCmdLine::RootDir);
	}

	if (InitError.IsEmpty() && !FLoreWorkspace::IsLoreWorkspace(RootDir))
	{
		// Only an explicit -provider lore gets here; no Lore operation runs on a directory without a marker.
		InitError = FString::Printf(TEXT("-%s '%s' is not a Lore workspace"), *FSubmitToolCmdLine::RootDir, *RootDir);
	}

	FString RuntimeError;
	if (InitError.IsEmpty() && !FLoreRuntime::Initialize(RuntimeError))
	{
		// No LoreCore call may run without the library; on Windows it is delay-loaded.
		InitError = RuntimeError;
	}

	FString RevisionValue;
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::LoreRevision, RevisionValue);
	RequestedRevision = ResolveRequestedRevision(RevisionValue);

	FString DescriptionFile;
	if (FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::DescriptionFile, DescriptionFile) && !DescriptionFile.IsEmpty())
	{
		if (IsValidatingRevision())
		{
			UE_LOGF(LogSubmitTool, Warning, "Lore: -%ls is ignored with -%ls %ls; the description is that revision's commit message.",
				*FSubmitToolCmdLine::DescriptionFile, *FSubmitToolCmdLine::LoreRevision, *RequestedRevision);
		}
		else
		{
			FString LoadError;
			if (LoadDescriptionFile(DescriptionFile, CLDescription, LoadError))
			{
				UE_LOGF(LogSubmitToolDebug, Log, "Lore: description read from %ls (%d characters).", *DescriptionFile, CLDescription.Len());
			}
			else if (InitError.IsEmpty())
			{
				InitError = LoadError;
			}
		}
	}

	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FLoreChangelistService::Tick));
	Init();
}

FLoreChangelistService::~FLoreChangelistService()
{
	// Dispose saves only while input is enabled; this keeps a message typed before the app left that state.
	SaveDraftDescription();
	*AliveToken = false;
	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	// The tasks capture copies only; waiting keeps a late Lore call from outliving the process teardown.
	// The wait is bounded because LoreCore operations cannot be cancelled and a remote can hang.
	bool bAllFinished = true;
	if (SubmitTask.IsValid())
	{
		bAllFinished &= WaitForTaskBounded(SubmitTask, ShutdownWriteWaitSeconds, TEXT("commit and push"));
	}
	if (ResolveTask.IsValid())
	{
		bAllFinished &= WaitForTaskBounded(ResolveTask, ShutdownStatusWaitSeconds, TEXT("branch chain query"));
	}
	if (StatusTask.IsValid())
	{
		bAllFinished &= WaitForTaskBounded(StatusTask, ShutdownStatusWaitSeconds, TEXT("status"));
	}
	if (!bAllFinished)
	{
		FLoreRuntime::NoteAbandonedOperation();
	}
	OnCLDescriptionUpdated.Clear();
}

void FLoreChangelistService::Init()
{
	// Failures are reported from Tick: Init runs inside the model's constructor, before the services
	// the ready callback uses exist.
	if (!InitError.IsEmpty() || RootDir.IsEmpty())
	{
		UE_LOGF(LogSubmitTool, Error, "Lore: %ls", InitError.IsEmpty() ? TEXT("no Lore workspace root") : *InitError);
		PendingReady = false;
		return;
	}

	if (IsValidatingRevision())
	{
		UE_LOGF(LogSubmitTool, Log, "Lore: validating the existing revision %ls; a submit pushes it when it is the branch's unpushed local head, and never commits.", *RequestedRevision);
	}

	FetchChangelistDataAsync();
}

void FLoreChangelistService::FetchChangelistDataAsync()
{
	if (RootDir.IsEmpty() || !InitError.IsEmpty() || (StatusTask.IsValid() && !StatusTask.IsCompleted()))
	{
		return;
	}
	// One LoreCore operation on the workspace at a time; the refresh runs once the submit completes.
	if (IsSubmitInFlight())
	{
		UE_LOGF(LogSubmitToolDebug, Log, "Lore: status refresh deferred while a commit and push runs.");
		bRefreshAfterSubmit = true;
		return;
	}

	UE_LOGF(LogSubmitToolDebug, Log, "Lore: reading the %ls of %ls", IsValidatingRevision() ? TEXT("revision") : TEXT("pending changes"), *RootDir);
	// The official branch is resolved once, and again when the current branch is not the one it was resolved for.
	ResolveTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [RootDirCopy = RootDir, LoreParameters = Parameters.LoreParameters, Cached = State.Official, TaskBackend = Backend]()
	{
		return TaskBackend->ResolveOfficialBranch(RootDirCopy, LoreParameters, &Cached);
	});
	StatusTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [RootDirCopy = RootDir, Revision = RequestedRevision, LoreParameters = Parameters.LoreParameters, Resolve = ResolveTask, TaskBackend = Backend]() mutable
	{
		FLoreOfficialBranch Official = Resolve.GetResult();
		FLoreParameters Effective = LoreParameters;
		Effective.DepotPathPrefix = FLoreOfficialBranchResolver::SelectDepotPathPrefix(LoreParameters, Official);
		FLoreWorkingState Output = Revision.IsEmpty() ? TaskBackend->QueryWorkingState(RootDirCopy, Effective) : TaskBackend->QueryRevisionState(RootDirCopy, Revision, Effective);
		Output.Official = MoveTemp(Official);
		if (TaskBackend->QueryReviewRange)
		{
			// The range takes the review base from the official branch walk.
			TaskBackend->QueryReviewRange(RootDirCopy, Effective, !Revision.IsEmpty(), Output);
		}
		return Output;
	}, UE::Tasks::Prerequisites(ResolveTask));
}

bool FLoreChangelistService::WaitForTaskBounded(const UE::Tasks::FTask& InTask, double InTimeoutSeconds, const TCHAR* InWhat)
{
	if (!InTask.IsValid() || InTask.IsCompleted())
	{
		return true;
	}

	UE_LOGF(LogSubmitTool, Display, "Lore: waiting up to %.0f s for the running %ls to finish.", InTimeoutSeconds, InWhat);
	const double Start = FPlatformTime::Seconds();
	if (InTask.Wait(FTimespan::FromSeconds(InTimeoutSeconds)))
	{
		UE_LOGF(LogSubmitToolDebug, Display, "Lore: the %ls finished after %.1f s.", InWhat, FPlatformTime::Seconds() - Start);
		return true;
	}

	UE_LOGF(LogSubmitTool, Warning, "Lore: the %ls is still running after %.0f s and is left behind; check 'lore status' in the workspace.", InWhat, InTimeoutSeconds);
	return false;
}

FString FLoreChangelistService::GetCloseWaitText(bool bInSubmitInFlight)
{
	return bInSubmitInFlight
		? TEXT("A Lore commit and push is running and cannot be cancelled. The window closes once it has finished.")
		: TEXT("A Lore status query is running. The window closes once it has finished; Lore operations cannot be cancelled.");
}

FString FLoreChangelistService::GetDepotPathPrefix() const
{
	return FLoreOfficialBranchResolver::SelectDepotPathPrefix(Parameters.LoreParameters, State.Official);
}

bool FLoreChangelistService::WaitForOfficialBranch(double InTimeoutSeconds, FLoreOfficialBranch& OutOfficial)
{
	if (State.Official.bAttempted)
	{
		OutOfficial = State.Official;
		return true;
	}
	if (!ResolveTask.IsValid())
	{
		return false;
	}
	if (!ResolveTask.Wait(FTimespan::FromSeconds(InTimeoutSeconds)))
	{
		OutOfficial = FLoreOfficialBranch();
		OutOfficial.bPending = true;
		return false;
	}
	OutOfficial = ResolveTask.GetResult();
	return true;
}

FString FLoreChangelistService::ResolveRequestedRevision(const FString& InClValue)
{
	FString Value = InClValue.TrimStartAndEnd();
	// "default" is what Perforce callers pass for the default changelist; on Lore that is the working changes.
	if (Value.Equals(TEXT("default"), ESearchCase::IgnoreCase))
	{
		Value.Reset();
	}
	return Value;
}

FString FLoreChangelistService::MakeDepotPath(const FString& InDepotPathPrefix, const FString& InRelativePath, const FString& InLocalPath)
{
	if (InDepotPathPrefix.IsEmpty())
	{
		return InLocalPath;
	}

	// Exactly one separator between prefix and path, whether or not the configured prefix ends with one.
	FString Prefix = InDepotPathPrefix.Replace(TEXT("\\"), TEXT("/"));
	while (Prefix.EndsWith(TEXT("/")))
	{
		Prefix.LeftChopInline(1);
	}
	FString Relative = InRelativePath.Replace(TEXT("\\"), TEXT("/"));
	while (Relative.StartsWith(TEXT("/")))
	{
		Relative.RightChopInline(1);
	}
	return Prefix + TEXT("/") + Relative;
}

FString FLoreChangelistService::MakeChangeArguments(const FLoreParameters& InParameters, const FString& InValidatedRevision)
{
	return InValidatedRevision.IsEmpty()
		? InParameters.PendingChangeArguments
		: InParameters.RevisionChangeArguments.Replace(TEXT("{Revision}"), *InValidatedRevision);
}

FString FLoreChangelistService::MakeRangeChangeArguments(const FLoreParameters& InParameters, const FString& InBaseRevision, const FString& InHeadRevision)
{
	return InParameters.RangeChangeArguments.Replace(TEXT("{BaseRevision}"), *InBaseRevision).Replace(TEXT("{Revision}"), *InHeadRevision);
}

FLoreReviewRange FLoreChangelistService::EvaluateReviewRange(const FLoreParameters& InParameters, const FLoreWorkingState& InState, bool bInLastValidatedInHistory)
{
	FLoreReviewRange Range;
	Range.LastValidatedRevision = InState.Review.LastValidatedRevision;
	Range.BranchPoint = InState.Review.BranchPoint;
	Range.bLastValidatedReadFailed = InState.Review.bLastValidatedReadFailed;
	Range.Warnings = InState.Review.Warnings;
	const FLoreBranchSync& Sync = InState.Sync;
	// Pending files and unpushed revisions are the commit and push paths, not a reason to report.
	if (!InParameters.bReviewOnlyWithoutChanges || !InState.bIsValid || !InState.Files.IsEmpty() || HasLocalRevisionsToPush(Sync))
	{
		return Range;
	}
	if (!Sync.bRemoteAnswered || !Sync.bRemoteBranchExists || Sync.bRemoteAhead || Sync.LocalHeadRevision.IsEmpty())
	{
		Range.Unavailable = !Sync.bRemoteAnswered
			? TEXT("the remote did not answer the status query (offline or not authorized), so the pushed head is not known")
			: !Sync.bRemoteBranchExists ? TEXT("the branch is not on the remote yet, so there is no change request to create")
			: Sync.bRemoteAhead ? TEXT("the remote branch has revisions this workspace does not have; sync first (lore sync)")
			: TEXT("the branch head is not known");
		return Range;
	}
	if (!Sync.CurrentRevision.IsEmpty() && !Sync.CurrentRevision.Equals(Sync.LocalHeadRevision, ESearchCase::IgnoreCase))
	{
		Range.Unavailable = EvaluateInstanceAtLocalHead(Sync);
		return Range;
	}
	const FString Base = FLoreOfficialBranchResolver::SelectReviewBase(InParameters.ReviewBaseBranch, InState.Official.ParentBranch);
	if (Base.IsEmpty() || Base.Equals(InState.BranchName, ESearchCase::CaseSensitive))
	{
		Range.Unavailable = Base.IsEmpty()
			? TEXT("the branch has no parent branch for a change request to target, and [SubmitTool.Lore] ReviewBaseBranch is empty")
			: TEXT("the branch is the change request base branch");
		return Range;
	}

	Range.HeadRevision = Sync.LocalHeadRevision.ToLower();
	if (!Range.LastValidatedRevision.IsEmpty() && (Range.LastValidatedRevision.Equals(Range.HeadRevision, ESearchCase::IgnoreCase) || bInLastValidatedInHistory))
	{
		Range.BaseRevision = Range.LastValidatedRevision;
		Range.BaseSource = LastValidatedRevisionKey;
	}
	else if (!Range.BranchPoint.IsEmpty() && !Range.BranchPoint.Equals(Range.HeadRevision, ESearchCase::IgnoreCase))
	{
		if (!Range.LastValidatedRevision.IsEmpty())
		{
			Range.Warnings.Add(FString::Printf(TEXT("%s %s is not an ancestor of the branch head; validating every revision since the branch point"), LastValidatedRevisionKey, *Range.LastValidatedRevision));
		}
		Range.BaseRevision = Range.BranchPoint;
		Range.BaseSource = BranchPointKey;
	}
	else
	{
		Range.HeadRevision.Reset();
		Range.Unavailable = Range.BranchPoint.IsEmpty()
			? FString::Printf(TEXT("the branch has neither %s nor %s metadata, so the revisions to validate are not known"), LastValidatedRevisionKey, BranchPointKey)
			: TEXT("the branch has no revisions since its branch point");
		return Range;
	}
	Range.bActive = true;
	return Range;
}

bool FLoreChangelistService::ExtendsValidatedChain(const FLoreReviewRange& InRange, const FString& InParent)
{
	const FString& Anchor = InRange.LastValidatedRevision.IsEmpty() ? InRange.BranchPoint : InRange.LastValidatedRevision;
	return !InRange.bLastValidatedReadFailed && !Anchor.IsEmpty() && Anchor.Equals(InParent, ESearchCase::IgnoreCase);
}

void FLoreChangelistService::QueryReviewRange(const FString& InRootDir, const FLoreParameters& InParameters, bool bInValidatingRevision, FLoreWorkingState& InOutState)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::QueryReviewRange);

	if ((!InParameters.bReviewOnlyWithoutChanges && !InParameters.bRecordLastValidatedRevision) || !InOutState.bIsValid || InOutState.BranchName.IsEmpty())
	{
		return;
	}
	// With pending files only their commit uses the metadata, and the submit reads it then.
	if (!bInValidatingRevision && !InOutState.Files.IsEmpty())
	{
		return;
	}

	ReadValidatedAnchor(InRootDir, InOutState.BranchName, InOutState.Review);
	const FLoreReviewRange& Read = InOutState.Review;

	// A revision validated with -revision is not a change request only run; the metadata is all it needs.
	if (!InParameters.bReviewOnlyWithoutChanges || bInValidatingRevision)
	{
		return;
	}

	const FLoreBranchSync& Sync = InOutState.Sync;
	const bool bCheckHistory = !Read.LastValidatedRevision.IsEmpty() && !Sync.LocalHeadRevision.IsEmpty() && !Read.LastValidatedRevision.Equals(Sync.LocalHeadRevision, ESearchCase::IgnoreCase)
		&& InOutState.Files.IsEmpty() && !HasLocalRevisionsToPush(Sync);
	const bool bInHistory = bCheckHistory && IsInLocalBranchHistory(InRootDir, Sync.LocalHeadRevision, Read.LastValidatedRevision);
	InOutState.Review = EvaluateReviewRange(InParameters, InOutState, bInHistory);
	FLoreReviewRange& Range = InOutState.Review;
	if (!Range.bActive || Range.IsHeadValidated())
	{
		return;
	}

	TArray<FString> RelativePaths;
	if (!QueryRangeFiles(InRootDir, InParameters, Range.BaseRevision, Range.HeadRevision, InOutState, RelativePaths))
	{
		return;
	}
	ApplyPendingFileLimit(InRootDir, InParameters, InOutState);
	if (!InOutState.bIsValid || RelativePaths.IsEmpty())
	{
		return;
	}
	Range.Paths = RelativePaths;

	// Validators read the files on disk, so an edit that was never marked dirty would be validated instead of the head.
	const FLoreWorkingState Scanned = QueryScannedPaths(InRootDir, InParameters, RelativePaths);
	if (!Scanned.bIsValid)
	{
		InOutState.bIsValid = false;
		InOutState.Errors.Add(TEXT("could not scan the files of the revisions to validate"));
		InOutState.Errors.Append(Scanned.Errors);
	}
	else if (!Scanned.Files.IsEmpty())
	{
		TArray<FString> Changed;
		for (const FSCFileRef& File : Scanned.Files)
		{
			Changed.Add(File->GetFilename());
		}
		InOutState.bIsValid = false;
		InOutState.Errors.Add(FString::Printf(TEXT("%d file(s) changed since %s have local changes, so the files on disk are not the branch head's: %s"),
			Changed.Num(), *Range.BaseRevision, *FString::Join(Changed, TEXT(", "))));
	}
}

void FLoreChangelistService::ReadValidatedAnchor(const FString& InRootDir, const FString& InBranchName, FLoreReviewRange& OutRange)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::ReadValidatedAnchor);

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	FString Error;
	if (!LoreChangelistServicePrivate::ReadBranchRevisionMetadata(Globals, InBranchName, LastValidatedRevisionKey, OutRange.LastValidatedRevision, Error))
	{
		OutRange.bLastValidatedReadFailed = true;
		OutRange.Warnings.Add(FString::Printf(TEXT("could not read %s of branch '%s': %s"), LastValidatedRevisionKey, *InBranchName, *Error));
	}
	if (!LoreChangelistServicePrivate::ReadBranchRevisionMetadata(Globals, InBranchName, BranchPointKey, OutRange.BranchPoint, Error))
	{
		OutRange.Warnings.Add(FString::Printf(TEXT("could not read %s of branch '%s': %s"), BranchPointKey, *InBranchName, *Error));
	}
}

bool FLoreChangelistService::QueryRangeFiles(const FString& InRootDir, const FLoreParameters& InParameters, const FString& InBaseRevision, const FString& InHeadRevision, FLoreWorkingState& InOutState, TArray<FString>& OutRelativePaths)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::QueryRangeFiles);

	const auto Handler = [&InRootDir, &InParameters, &InOutState, &OutRelativePaths](FLoreEventView Event, uint64)
	{
		if (FLoreRevisionDiffFileEventDataView Diff = Event.AsRevisionDiffFile())
		{
			const lore_file_action_t Action = Diff.GetAction();
			// Every entry differs; a file that only changed content keeps its action.
			const bool bIsFile = Action == LORE_FILE_ACTION_DELETE ? Diff.IsOldFile() : Diff.IsNewFile();
			if (!bIsFile || !HasRoomForFile(InParameters, InOutState))
			{
				return;
			}
			OutRelativePaths.Append(AddFiles(InRootDir, InParameters, Diff.GetPath().ToString(), Action, Diff.GetFromPath().ToString(), InOutState.Files));
		}
	};

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	FLoreRevisionDiffArgs Args;
	Args.SetRevisionSource(InBaseRevision).SetRevisionTarget(InHeadRevision);
	FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
	FLoreResult Result = LoreCore::LoreRevisionDiff(Globals, Args, Callback);
	if (!Result.IsSuccess())
	{
		InOutState.bIsValid = false;
		InOutState.Files.Reset();
		InOutState.Errors.Add(FString::Printf(TEXT("could not read the files changed between %s and %s"), *InBaseRevision, *InHeadRevision));
		LoreChangelistServicePrivate::AppendResultErrors(TEXT("revision diff"), Result, InOutState.Errors);
		return false;
	}
	return true;
}

FString FLoreChangelistService::RecordValidatedRevision(const FString& InRootDir, const FString& InBranchName, const FString& InRevision)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::RecordValidatedRevision);

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	const TArray<FString> Keys = { LastValidatedRevisionKey };
	const TArray<FString> Values = { InRevision.ToLower() };
	// The type branch-point has.
	const TArray<lore_metadata_type_t> Formats = { LORE_METADATA_TYPE_HASH };
	FLoreBranchMetadataSetArgs Args;
	Args.SetBranch(InBranchName).SetKeys(Keys).SetValues(Values).SetFormats(Formats);
	FLoreEventCallbackConfig Callback([](FLoreEventView, uint64) {}, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
	FLoreResult Result = LoreCore::LoreBranchMetadataSet(Globals, Args, Callback);
	if (!Result.IsSuccess())
	{
		TArray<FString> Errors;
		LoreChangelistServicePrivate::AppendResultErrors(TEXT("branch metadata set"), Result, Errors);
		return FString::Join(Errors, TEXT(" | "));
	}
	return FString();
}

bool FLoreChangelistService::HasSameFiles(const TArray<FSCFileRef>& InA, const TArray<FSCFileRef>& InB)
{
	if (InA.Num() != InB.Num())
	{
		return false;
	}

	// Sorted keys, not a TMap: FString keys ignore case, and a case-only rename lists both spellings.
	const auto MakeKeys = [](const TArray<FSCFileRef>& InFiles)
	{
		TArray<FString> Keys;
		Keys.Reserve(InFiles.Num());
		for (const FSCFileRef& File : InFiles)
		{
			// Length-prefixed so a '|' inside a path cannot shift the field boundaries.
			Keys.Add(FString::Printf(TEXT("%d|%s|%d|%s"), File->GetFilename().Len(), *File->GetFilename(), static_cast<int32>(File->GetState()), *File->GetMovedFile()));
		}
		Keys.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
		return Keys;
	};
	const TArray<FString> KeysA = MakeKeys(InA);
	const TArray<FString> KeysB = MakeKeys(InB);
	for (int32 Index = 0; Index < KeysA.Num(); ++Index)
	{
		if (!KeysA[Index].Equals(KeysB[Index], ESearchCase::CaseSensitive))
		{
			return false;
		}
	}
	return true;
}

FString FLoreChangelistService::EvaluateUnpushedRevisions(const FLoreBranchSync& InSync)
{
	const TCHAR* LocalHead = InSync.LocalHeadRevision.IsEmpty() ? TEXT("(unknown)") : *InSync.LocalHeadRevision;
	if (!InSync.bRemoteAnswered)
	{
		// Without the remote's answer neither the unpushed revisions nor a remote that moved can be seen,
		// and the push after the commit could not run either.
		return FString::Printf(TEXT("the remote did not answer the status query (offline or not authorized; local head %s), so what a push would publish is not known. Re-authenticate (lore login) or reconnect, then submit again"),
			LocalHead);
	}
	if (!InSync.bRemoteBranchExists)
	{
		// Nothing on the remote can be ahead; the first push creates the branch there.
		return FString();
	}
	if (InSync.bRemoteAhead)
	{
		// The push of a commit made now would be refused, leaving a local revision behind.
		return FString::Printf(TEXT("the remote branch has revisions this workspace does not have (local head %s, remote head %s). Sync first (lore sync), validate again, then submit"),
			LocalHead, InSync.RemoteHeadRevision.IsEmpty() ? TEXT("(unknown)") : *InSync.RemoteHeadRevision);
	}
	return FString();
}

FString FLoreChangelistService::EvaluateInstanceAtLocalHead(const FLoreBranchSync& InSync)
{
	if (InSync.CurrentRevision.IsEmpty() || InSync.LocalHeadRevision.IsEmpty() || InSync.CurrentRevision.Equals(InSync.LocalHeadRevision, ESearchCase::IgnoreCase))
	{
		return FString();
	}
	return FString::Printf(TEXT("this workspace is at revision %s, behind the branch's local head %s (another workspace on the same store committed to the branch). Sync first (lore sync), validate again, then submit"),
		*InSync.CurrentRevision, *InSync.LocalHeadRevision);
}

bool FLoreChangelistService::HasLocalRevisionsToPush(const FLoreBranchSync& InSync)
{
	if (!InSync.bRemoteAnswered || InSync.bRemoteAhead || InSync.LocalHeadRevision.IsEmpty())
	{
		return false;
	}
	// The heads, not bLocalAhead: Lore measures that flag against the last sync, which a push does not move.
	return !InSync.bRemoteBranchExists || !InSync.LocalHeadRevision.Equals(InSync.RemoteHeadRevision, ESearchCase::IgnoreCase);
}

const TCHAR* FLoreChangelistService::GetFailureName(ELoreSubmitFailure InFailure)
{
	switch (InFailure)
	{
	case ELoreSubmitFailure::PreCommitCheck: return TEXT("precommit_check_failed");
	case ELoreSubmitFailure::Commit:         return TEXT("commit_failed");
	case ELoreSubmitFailure::Push:           return TEXT("push_failed");
	case ELoreSubmitFailure::None:
	default:                                 return TEXT("");
	}
}

FString FLoreChangelistService::EvaluateOfficialDepotRoot(const FLoreParameters& InParameters, const FLoreOfficialBranch& InOfficial)
{
	if (!InParameters.bRequireOfficialDepotRoot || !FLoreOfficialBranchResolver::SelectDepotPathPrefix(InParameters, InOfficial).IsEmpty())
	{
		return FString();
	}
	return FString::Printf(TEXT("no depot root is known for branch '%s' (official branch: %s), so depot-anchored validators would not apply; [SubmitTool.Lore] bRequireOfficialDepotRoot is set. Check the branch's parent chain and its p4-stream metadata, or map the official branch in OfficialBranchDepotRoots"),
		InOfficial.CurrentBranch.IsEmpty() ? TEXT("(unknown)") : *InOfficial.CurrentBranch, *FLoreOfficialBranchResolver::Describe(InOfficial));
}

FString FLoreChangelistService::EvaluateCommittedDelta(const TArray<FSCFileRef>& InValidated, const TArray<FLoreCommittedEntry>& InCommitted)
{
	const auto MakeKey = [](const FString& InPath, ESCFileState InState, const FString& InMovedFrom)
	{
		return FString::Printf(TEXT("%s (%d%s%s)"), *InPath, static_cast<int32>(InState), InMovedFrom.IsEmpty() ? TEXT("") : TEXT(" from "), *InMovedFrom);
	};
	TArray<FString> Expected;
	for (const FSCFileRef& File : InValidated)
	{
		Expected.Add(MakeKey(File->GetFilename(), File->GetState(), File->GetMovedFile()));
	}
	TArray<FString> Committed;
	TArray<FString> Nodes;
	for (const FLoreCommittedEntry& Entry : InCommitted)
	{
		if (Entry.bIsFile)
		{
			Committed.Add(MakeKey(Entry.Path, Entry.State, Entry.MovedFrom));
		}
		else
		{
			Nodes.Add(Entry.Path);
		}
	}

	// FString equality ignores case, and a case-only difference is a different path on the remote.
	const auto Less = [](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; };
	Expected.Sort(Less);
	Committed.Sort(Less);
	TArray<FString> Missing;
	TArray<FString> Extra;
	int32 ExpectedIndex = 0;
	int32 CommittedIndex = 0;
	while (ExpectedIndex < Expected.Num() || CommittedIndex < Committed.Num())
	{
		if (CommittedIndex >= Committed.Num() || (ExpectedIndex < Expected.Num() && Less(Expected[ExpectedIndex], Committed[CommittedIndex])))
		{
			Missing.Add(Expected[ExpectedIndex++]);
		}
		else if (ExpectedIndex >= Expected.Num() || Less(Committed[CommittedIndex], Expected[ExpectedIndex]))
		{
			Extra.Add(Committed[CommittedIndex++]);
		}
		else
		{
			++ExpectedIndex;
			++CommittedIndex;
		}
	}

	if (Missing.IsEmpty() && Extra.IsEmpty() && Nodes.IsEmpty())
	{
		return FString();
	}
	TArray<FString> Parts;
	if (!Extra.IsEmpty())
	{
		Parts.Add(FString::Printf(TEXT("committed but not validated: %s"), *FString::Join(Extra, TEXT(", "))));
	}
	if (!Missing.IsEmpty())
	{
		Parts.Add(FString::Printf(TEXT("validated but not committed: %s"), *FString::Join(Missing, TEXT(", "))));
	}
	if (!Nodes.IsEmpty())
	{
		Parts.Add(FString::Printf(TEXT("folders or links changed: %s"), *FString::Join(Nodes, TEXT(", "))));
	}
	return FString::Printf(TEXT("the committed revision does not hold exactly the validated files (%s)"), *FString::Join(Parts, TEXT("; ")));
}

TArray<FString> FLoreChangelistService::MakeScanFolders(const FString& InRootDir, const TArray<FSCFileRef>& InFiles)
{
	FString Root = InRootDir.Replace(TEXT("\\"), TEXT("/"));
	while (Root.EndsWith(TEXT("/")))
	{
		Root.LeftChopInline(1);
	}
	Root += TEXT("/");

	TArray<FString> Folders;
	const auto AddFolderOf = [&Root, &Folders](const FString& InLocalPath)
	{
		if (InLocalPath.IsEmpty())
		{
			return;
		}
		FString Path = InLocalPath.Replace(TEXT("\\"), TEXT("/"));
		if (!Path.StartsWith(Root, ESearchCase::CaseSensitive))
		{
			return;
		}
		const FString Folder = FPaths::GetPath(Path.RightChop(Root.Len()));
		if (!Folder.IsEmpty() && !Folders.ContainsByPredicate([&Folder](const FString& InExisting) { return InExisting.Equals(Folder, ESearchCase::CaseSensitive); }))
		{
			Folders.Add(Folder);
		}
	};
	for (const FSCFileRef& File : InFiles)
	{
		AddFolderOf(File->GetFilename());
		AddFolderOf(File->GetMovedFile());
	}
	return Folders;
}

FString FLoreChangelistService::EvaluateUnmarkedChanges(const TArray<FSCFileRef>& InValidated, const TArray<FSCFileRef>& InScanned)
{
	const TArray<FString> Outside = FindFilesOutsideValidatedSet(InValidated, InScanned);
	if (Outside.IsEmpty())
	{
		return FString();
	}
	return FString::Printf(TEXT("%d file(s) in the folders of the validated files are changed on disk but are not part of the validated change, so the commit would leave them out: %s. Mark them dirty and validate again, or revert them"),
		Outside.Num(), *FString::Join(Outside, TEXT(", ")));
}

FString FLoreChangelistService::EvaluateCommitMessage(const FString& InDescription)
{
	FString Title;
	if (!InDescription.Split(TEXT("\n"), &Title, nullptr))
	{
		Title = InDescription;
	}
	if (Title.TrimStartAndEnd().IsEmpty())
	{
		return TEXT("the description is empty or starts with an empty line; its first line is the commit and change request title");
	}
	return FString();
}

ELoreSubmitStage FLoreChangelistService::ClassifySubmitResult(const FLoreSubmitResult& InResult)
{
	if (!InResult.bCommitted)
	{
		return ELoreSubmitStage::NothingCommitted;
	}
	return InResult.bPushed ? ELoreSubmitStage::Pushed : ELoreSubmitStage::CommittedNotPushed;
}

FString FLoreChangelistService::GetUnpushedCommittedRevision(const FLoreSubmitResult& InResult)
{
	return ClassifySubmitResult(InResult) == ELoreSubmitStage::CommittedNotPushed ? InResult.Revision : FString();
}

TArray<FString> FLoreChangelistService::FindFilesOutsideValidatedSet(const TArray<FSCFileRef>& InValidated, const TArray<FSCFileRef>& InStaged)
{
	TSet<FString> Validated;
	for (const FSCFileRef& File : InValidated)
	{
		Validated.Add(FPaths::ConvertRelativePathToFull(File->GetFilename()));
		if (!File->GetMovedFile().IsEmpty())
		{
			Validated.Add(FPaths::ConvertRelativePathToFull(File->GetMovedFile()));
		}
	}
	TArray<FString> Outside;
	for (const FSCFileRef& File : InStaged)
	{
		if (!Validated.Contains(FPaths::ConvertRelativePathToFull(File->GetFilename())))
		{
			Outside.Add(File->GetFilename());
		}
	}
	return Outside;
}

FString FLoreChangelistService::DecodeDescriptionBytes(TConstArrayView<uint8> InBytes)
{
	// Some shells write a UTF-8 byte order mark ahead of piped text.
	const int32 Start = InBytes.Num() >= 3 && InBytes[0] == 0xEF && InBytes[1] == 0xBB && InBytes[2] == 0xBF ? 3 : 0;
	const FUTF8ToTCHAR Converted(reinterpret_cast<const UTF8CHAR*>(InBytes.GetData()) + Start, InBytes.Num() - Start);
	return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
}

bool FLoreChangelistService::ReadDescriptionFromStdIn(FString& OutText, FString& OutError)
{
	// A terminal would wait for typing that a headless run never gets.
#if PLATFORM_WINDOWS
	const bool bStdInIsTerminal = _isatty(_fileno(stdin)) != 0;
#else
	const bool bStdInIsTerminal = isatty(fileno(stdin)) != 0;
#endif
	if (bStdInIsTerminal)
	{
		OutError = FString::Printf(TEXT("-%s=%s reads the description from standard input, which is a terminal here; pipe the message in"), *FSubmitToolCmdLine::DescriptionFile, StdInDescriptionPath);
		return false;
	}

	TArray<uint8> Bytes;
	uint8 Buffer[4096];
	size_t NumRead = 0;
	while ((NumRead = fread(Buffer, 1, sizeof(Buffer), stdin)) > 0)
	{
		Bytes.Append(Buffer, static_cast<int32>(NumRead));
	}
	if (ferror(stdin) != 0)
	{
		OutError = FString::Printf(TEXT("-%s=%s could not read the description from standard input"), *FSubmitToolCmdLine::DescriptionFile, StdInDescriptionPath);
		return false;
	}

	OutText = DecodeDescriptionBytes(Bytes);
	return true;
}

bool FLoreChangelistService::LoadDescriptionFile(const FString& InPath, FString& OutDescription, FString& OutError)
{
	FString Text;
	if (InPath == StdInDescriptionPath)
	{
		if (!ReadDescriptionFromStdIn(Text, OutError))
		{
			return false;
		}
	}
	else if (!FFileHelper::LoadFileToString(Text, *InPath))
	{
		OutError = FString::Printf(TEXT("cannot read the description file '%s'"), *InPath);
		return false;
	}

	Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
	Text.ReplaceInline(TEXT("\r"), TEXT("\n"));
	Text.TrimEndInline();
	OutDescription = MoveTemp(Text);
	return true;
}

void FLoreChangelistService::ApplyStatusEvent(FLoreEventView InEvent, const FString& InRootDir, const FLoreParameters& InParameters, FLoreWorkingState& InOutState)
{
	if (FLoreRepositoryStatusRevisionEventDataView Revision = InEvent.AsRepositoryStatusRevision())
	{
		InOutState.BranchName = Revision.GetBranchName().ToString();
		InOutState.BaseRevision = Revision.GetRevision().ToString();
		FLoreBranchSync& Sync = InOutState.Sync;
		Sync.LocalHeadRevision = Revision.GetRevisionLocal().IsZero() ? FString() : Revision.GetRevisionLocal().ToString();
		Sync.CurrentRevision = Revision.GetRevision().IsZero() ? FString() : InOutState.BaseRevision;
		// The remote head counts only when the remote answered with authority and holds the branch.
		Sync.bRemoteAnswered = Revision.IsRemoteAvailable() && Revision.IsRemoteAuthorized();
		Sync.bRemoteBranchExists = Sync.bRemoteAnswered && Revision.IsRemoteBranchExist();
		Sync.RemoteHeadRevision = Sync.bRemoteBranchExists && !Revision.GetRevisionRemote().IsZero() ? Revision.GetRevisionRemote().ToString() : FString();
		Sync.bLocalAhead = Revision.IsLocalAhead();
		Sync.bRemoteAhead = Revision.IsRemoteAhead();
	}
	else if (FLoreRepositoryStatusFileEventDataView File = InEvent.AsRepositoryStatusFile())
	{
		if (File.GetType() != LORE_NODE_TYPE_FILE)
		{
			return;
		}

		const lore_file_action_t Action = File.GetAction();
		if (!IsPendingFile(Action, File.IsDirty(), File.IsStaged(), InParameters.bStageUntrackedFiles) || !HasRoomForFile(InParameters, InOutState))
		{
			return;
		}

		AddFiles(InRootDir, InParameters, File.GetPath().ToString(), Action, File.GetFromPath().ToString(), InOutState.Files);
	}
}

TArray<FString> FLoreChangelistService::MakeStagePaths(const TArray<FSCFileRef>& InFiles)
{
	TArray<FString> MoveSources;
	for (const FSCFileRef& File : InFiles)
	{
		if (!File->GetMovedFile().IsEmpty())
		{
			MoveSources.Add(File->GetMovedFile());
		}
	}

	TArray<FString> Paths;
	Paths.Reserve(InFiles.Num());
	for (const FSCFileRef& File : InFiles)
	{
		// Case-sensitive: in a case-only rename the source and the destination differ only by case.
		const bool bMoveSource = File->IsDeleted() && MoveSources.ContainsByPredicate([&File](const FString& InSource) { return InSource.Equals(File->GetFilename(), ESearchCase::CaseSensitive); });
		if (!bMoveSource)
		{
			Paths.Add(File->GetFilename());
		}
	}
	return Paths;
}

TArray<FString, TInlineAllocator<2>> FLoreChangelistService::AddFiles(const FString& InRootDir, const FLoreParameters& InParameters, const FString& InRelativePath, int32 InAction, const FString& InFromPath, TArray<FSCFileRef>& InOutFiles)
{
	const lore_file_action_t Action = static_cast<lore_file_action_t>(InAction);
	TArray<FString, TInlineAllocator<2>> Added = { InRelativePath };
	InOutFiles.Add(LoreChangelistServicePrivate::MakeFile(InRootDir, InParameters, InRelativePath, Action, InFromPath));
	if (Action == LORE_FILE_ACTION_MOVE && !InFromPath.IsEmpty())
	{
		Added.Add(InFromPath);
		InOutFiles.Add(LoreChangelistServicePrivate::MakeFile(InRootDir, InParameters, InFromPath, LORE_FILE_ACTION_DELETE, FString()));
	}
	return Added;
}

void FLoreChangelistService::ApplyRevisionInfoEvent(FLoreEventView InEvent, const FString& InRootDir, const FLoreParameters& InParameters, FLoreWorkingState& InOutState, TArray<FString>& InOutRelativePaths)
{
	if (FLoreRevisionInfoEventDataView Info = InEvent.AsRevisionInfo())
	{
		InOutState.BaseRevision = Info.GetRevision().ToString();
		InOutState.ParentRevision = Info.GetParentFirst().IsZero() ? FString() : Info.GetParentFirst().ToString();
	}
	else if (FLoreRevisionInfoDeltaEventDataView Delta = InEvent.AsRevisionInfoDelta())
	{
		const lore_file_action_t Action = Delta.GetAction();
		// A file a merge brought in changed keeps its action and carries the merged flag instead of the modified one.
		if (!Delta.IsFile() || (Action == LORE_FILE_ACTION_KEEP && !Delta.IsModified() && !Delta.IsMerged()))
		{
			return;
		}

		InOutRelativePaths.Append(AddFiles(InRootDir, InParameters, Delta.GetPath().ToString(), Action, Delta.GetFromPath().ToString(), InOutState.Files));
	}
	else if (FLoreMetadataEventDataView Metadata = InEvent.AsMetadata())
	{
		if (Metadata.GetKey().ToString() == TEXT("message"))
		{
			InOutState.Description = Metadata.GetValue().GetString().ToString().Replace(TEXT("\r\n"), TEXT("\n"));
		}
	}
}

FLoreWorkingState FLoreChangelistService::QueryWorkingState(const FString& InRootDir, const FLoreParameters& InParameters)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::QueryWorkingState);

	FLoreWorkingState Output;
	const auto Handler = [&Output, &InRootDir, &InParameters](FLoreEventView Event, uint64 UserContext)
	{
		ApplyStatusEvent(Event, InRootDir, InParameters, Output);
	};

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	FLoreRepositoryStatusArgs Args;
	Args.SetStaged(true).SetScan(InParameters.bScanWorkingTree || InParameters.bStageUntrackedFiles);
	if (!InParameters.StatusPaths.IsEmpty())
	{
		Args.SetPaths(InParameters.StatusPaths);
	}
	FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);

	FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);
	Output.bIsValid = Result.IsSuccess();
	if (!Output.bIsValid)
	{
		LoreChangelistServicePrivate::AppendResultErrors(TEXT("status"), Result, Output.Errors);
	}
	ApplyPendingFileLimit(InRootDir, InParameters, Output);

	FLoreBranchSync& Sync = Output.Sync;
	// Lore measures both flags against the last sync, which a push does not move, so a branch pushed from
	// this workspace and committed on again reads as diverged.
	if (Output.bIsValid && Sync.bLocalAhead && Sync.bRemoteAhead && !Sync.LocalHeadRevision.IsEmpty() && !Sync.RemoteHeadRevision.IsEmpty()
		&& IsInLocalBranchHistory(InRootDir, Sync.LocalHeadRevision, Sync.RemoteHeadRevision))
	{
		UE_LOGF(LogSubmitToolDebug, Log, "Lore: remote head %ls is an ancestor of local head %ls; the branch is only ahead of the remote.", *Sync.RemoteHeadRevision, *Sync.LocalHeadRevision);
		Sync.bRemoteAhead = false;
	}

	return Output;
}

bool FLoreChangelistService::IsInLocalBranchHistory(const FString& InRootDir, const FString& InStartRevision, const FString& InRevision)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::IsInLocalBranchHistory);

	// Offline, a revision missing from the local store ends the walk instead of being fetched, so only a match is
	// trusted; anything else is walked again online.
	return WalkBranchHistory(InRootDir, InStartRevision, InRevision, true) || WalkBranchHistory(InRootDir, InStartRevision, InRevision, false);
}

bool FLoreChangelistService::WalkBranchHistory(const FString& InRootDir, const FString& InStartRevision, const FString& InRevision, bool bInOffline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::WalkBranchHistory);

	// A revision beyond the first MaxEntries entries of the walk reads as not in the history.
	constexpr uint32 MaxEntries = 256;

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	Globals.SetOffline(bInOffline);
	// A walk cannot stop early and Lore fetches each revision it has not cached from the remote, one at a time, so the
	// walk goes in doubling chunks.
	FString ChunkStart = InStartRevision;
	uint32 Walked = 0;
	for (uint32 Length = 16;; Length *= 2)
	{
		const uint32 ChunkLength = FMath::Min(Length, MaxEntries - Walked);
		bool bFound = false;
		uint32 Entries = 0;
		FString Last;
		FString BeforeLast;
		const auto Handler = [&bFound, &Entries, &Last, &BeforeLast, &InRevision](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionHistoryEntryEventDataView Entry = Event.AsRevisionHistoryEntry())
			{
				++Entries;
				BeforeLast = MoveTemp(Last);
				Last = Entry.GetRevision().ToString();
				bFound |= Last.Equals(InRevision, ESearchCase::IgnoreCase);
			}
		};

		FLoreRevisionHistoryArgs Args;
		Args.SetRevision(ChunkStart).SetOnlyBranch(true).SetLength(ChunkLength);
		FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
		const FLoreResult Result = LoreCore::LoreRevisionHistory(Globals, Args, Callback);
		// Fewer entries than asked for: the walk reached the branch point.
		if (!Result.IsSuccess() || bFound || Entries < ChunkLength || Walked + Entries >= MaxEntries)
		{
			return Result.IsSuccess() && bFound;
		}
		// The last entry can be the branch point, and a walk from there would follow the parent branch; the next
		// chunk starts one entry earlier, so it ends after two entries when it was.
		Walked += Entries - 2;
		ChunkStart = BeforeLast;
	}
}

FLoreWorkingState FLoreChangelistService::QueryUnscopedState(const FString& InRootDir, const FLoreParameters& InParameters)
{
	FLoreParameters Unscoped = InParameters;
	Unscoped.StatusPaths.Reset();
	Unscoped.bScanWorkingTree = false;
	// It would scan too, and an untracked file out of StatusPaths is not staged by the commit.
	Unscoped.bStageUntrackedFiles = false;
	return QueryWorkingState(InRootDir, Unscoped);
}

FLoreWorkingState FLoreChangelistService::QueryScannedPaths(const FString& InRootDir, const FLoreParameters& InParameters, const TArray<FString>& InRelativePaths)
{
	// No paths would make the status cover, and scan, the whole workspace.
	check(!InRelativePaths.IsEmpty());
	return QueryWorkingState(InRootDir, MakeScannedPathsParameters(InParameters, InRelativePaths));
}

FLoreParameters FLoreChangelistService::MakeScannedPathsParameters(const FLoreParameters& InParameters, const TArray<FString>& InRelativePaths)
{
	FLoreParameters Scoped = InParameters;
	Scoped.StatusPaths = InRelativePaths;
	Scoped.bScanWorkingTree = true;
	return Scoped;
}

bool FLoreChangelistService::IsPendingFile(int32 InAction, bool bInDirty, bool bInStaged, bool bInStageUntrackedFiles)
{
	if (InAction == LORE_FILE_ACTION_KEEP)
	{
		return bInDirty || bInStaged;
	}
	// Like a file not opened for add in Perforce, an untracked file (build outputs included) is not part of the change until it is staged.
	return InAction != LORE_FILE_ACTION_ADD || bInStaged || bInStageUntrackedFiles;
}

bool FLoreChangelistService::HasRoomForFile(const FLoreParameters& InParameters, FLoreWorkingState& InOutState)
{
	if (InParameters.MaxPendingFiles > 0 && InOutState.Files.Num() >= InParameters.MaxPendingFiles)
	{
		++InOutState.SkippedFiles;
		return false;
	}
	return true;
}

void FLoreChangelistService::ApplyPendingFileLimit(const FString& InRootDir, const FLoreParameters& InParameters, FLoreWorkingState& InOutState)
{
	if (InOutState.SkippedFiles == 0)
	{
		return;
	}

	const int32 Total = InOutState.Files.Num() + InOutState.SkippedFiles;
	const bool bHasIgnoreFile = FPaths::FileExists(FPaths::Combine(InRootDir, TEXT(".loreignore"))) || FPaths::FileExists(FPaths::Combine(InRootDir, TEXT(".urcignore")));
	InOutState.bIsValid = false;
	InOutState.Errors.Add(bHasIgnoreFile
		? FString::Printf(TEXT("%d changed or untracked files exceed [SubmitTool.Lore] MaxPendingFiles (%d); check that the ignore file at the workspace root covers the build outputs, or raise MaxPendingFiles"), Total, InParameters.MaxPendingFiles)
		: FString::Printf(TEXT("%d changed or untracked files exceed [SubmitTool.Lore] MaxPendingFiles (%d); the workspace root has no .loreignore or .urcignore, so Lore reports build outputs such as Intermediate folders as new files. Bring the ignore file into the workspace view, or raise MaxPendingFiles"), Total, InParameters.MaxPendingFiles));
}

bool FLoreChangelistService::QueryCommittedEntries(const FString& InRootDir, const FString& InRevision, TArray<FLoreCommittedEntry>& OutEntries, TArray<FString>& OutErrors)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::QueryCommittedEntries);

	bool bFoundRevision = false;
	const auto Handler = [&OutEntries, &bFoundRevision, &InRootDir](FLoreEventView Event, uint64 UserContext)
	{
		if (FLoreRevisionInfoEventDataView Info = Event.AsRevisionInfo())
		{
			bFoundRevision = true;
		}
		else if (FLoreRevisionInfoDeltaEventDataView Delta = Event.AsRevisionInfoDelta())
		{
			const lore_file_action_t Action = Delta.GetAction();
			// Every folder on the way to a changed file is listed unchanged; only a node that itself changed counts.
			if (Action == LORE_FILE_ACTION_KEEP && !Delta.IsModified() && !Delta.IsMerged())
			{
				return;
			}
			const FString RelativePath = Delta.GetPath().ToString();
			const FString FromPath = Delta.GetFromPath().ToString();
			const bool bMoveWithSource = Action == LORE_FILE_ACTION_MOVE && !FromPath.IsEmpty();
			FLoreCommittedEntry& Entry = OutEntries.AddDefaulted_GetRef();
			Entry.Path = FPaths::Combine(InRootDir, RelativePath);
			Entry.MovedFrom = bMoveWithSource ? FPaths::Combine(InRootDir, FromPath) : FString();
			Entry.State = LoreChangelistServicePrivate::ToFileState(Action);
			Entry.bIsFile = Delta.IsFile();
			// The delete half AddFiles lists for a validated move.
			if (bMoveWithSource && Entry.bIsFile)
			{
				FLoreCommittedEntry& Source = OutEntries.AddDefaulted_GetRef();
				Source.Path = FPaths::Combine(InRootDir, FromPath);
				Source.State = ESCFileState::Delete;
				Source.bIsFile = true;
			}
		}
	};

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	FLoreRevisionInfoArgs Args;
	Args.SetRevision(InRevision).SetDelta(true).SetMetadata(false);
	FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
	FLoreResult Result = LoreCore::LoreRevisionInfo(Globals, Args, Callback);
	if (!Result.IsSuccess() || !bFoundRevision)
	{
		LoreChangelistServicePrivate::AppendResultErrors(TEXT("revision info"), Result, OutErrors);
		return false;
	}
	return true;
}

FLoreWorkingState FLoreChangelistService::QueryRevisionState(const FString& InRootDir, const FString& InRevision, const FLoreParameters& InParameters)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::QueryRevisionState);

	FLoreWorkingState Output;
	TArray<FString> RelativePaths;
	const auto Handler = [&Output, &RelativePaths, &InRootDir, &InParameters](FLoreEventView Event, uint64 UserContext)
	{
		ApplyRevisionInfoEvent(Event, InRootDir, InParameters, Output, RelativePaths);
	};

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	FLoreRevisionInfoArgs Args;
	Args.SetRevision(InRevision).SetDelta(true).SetMetadata(false);
	FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);

	FLoreResult Result = LoreCore::LoreRevisionInfo(Globals, Args, Callback);
	Output.bIsValid = Result.IsSuccess() && !Output.BaseRevision.IsEmpty();
	if (!Result.IsSuccess())
	{
		LoreChangelistServicePrivate::AppendResultErrors(TEXT("revision info"), Result, Output.Errors);
		if (InRevision.IsNumeric())
		{
			Output.Errors.Add(FString::Printf(TEXT("revision number %s was not resolved; numbers resolve on the current branch only, pass the revision hash for another branch"), *InRevision));
		}
	}
	else if (Output.BaseRevision.IsEmpty())
	{
		Output.Errors.Add(FString::Printf(TEXT("revision '%s' was not found"), *InRevision));
	}

	// Validators read the files from disk, so the revision is only validated when the disk holds it.
	// The revision's own paths are scanned: an edit that was never marked dirty is a local change too.
	// Paths Lore cannot find on disk (files the revision deletes) are ignored by the scan.
	if (Output.bIsValid)
	{
		const FLoreWorkingState Workspace = RelativePaths.IsEmpty() ? QueryUnscopedState(InRootDir, InParameters) : QueryScannedPaths(InRootDir, InParameters, RelativePaths);
		if (!Workspace.bIsValid)
		{
			Output.bIsValid = false;
			Output.Errors.Add(TEXT("could not read the workspace status to compare it with the revision"));
			Output.Errors.Append(Workspace.Errors);
		}
		else
		{
			Output.BranchName = Workspace.BranchName;
			// A submit of the revision pushes the branch, which the gate measures against the remote.
			Output.Sync = Workspace.Sync;
			const FString Mismatch = EvaluateRevisionWorkspaceMatch(Output.BaseRevision, Workspace.BaseRevision, Output.Files, Workspace.Files);
			if (!Mismatch.IsEmpty())
			{
				Output.bIsValid = false;
				Output.Errors.Add(Mismatch);
			}
		}
	}

	return Output;
}

FString FLoreChangelistService::EvaluateRevisionWorkspaceMatch(const FString& InRevision, const FString& InWorkspaceRevision, const TArray<FSCFileRef>& InRevisionFiles, const TArray<FSCFileRef>& InPendingFiles)
{
	if (InWorkspaceRevision.IsEmpty() || !InWorkspaceRevision.Equals(InRevision, ESearchCase::IgnoreCase))
	{
		return FString::Printf(TEXT("-%s: the workspace is at revision %s, not at the requested revision %s. Validators read the files on disk, so sync the workspace to that revision first"),
			*FSubmitToolCmdLine::LoreRevision, InWorkspaceRevision.IsEmpty() ? TEXT("(unknown)") : *InWorkspaceRevision, *InRevision);
	}

	TSet<FString> RevisionPaths;
	for (const FSCFileRef& File : InRevisionFiles)
	{
		RevisionPaths.Add(FPaths::ConvertRelativePathToFull(File->GetFilename()));
	}
	TArray<FString> Changed;
	for (const FSCFileRef& File : InPendingFiles)
	{
		if (RevisionPaths.Contains(FPaths::ConvertRelativePathToFull(File->GetFilename())))
		{
			Changed.Add(File->GetFilename());
		}
	}
	if (!Changed.IsEmpty())
	{
		return FString::Printf(TEXT("-%s %s: %d file(s) of that revision have local changes, so the files on disk are not the revision's content: %s"),
			*FSubmitToolCmdLine::LoreRevision, *InRevision, Changed.Num(), *FString::Join(Changed, TEXT(", ")));
	}
	return FString();
}

FLoreSubmitResult FLoreChangelistService::CommitAndPush(const FString& InRootDir, const FString& InBranchName, const FLoreParameters& InParameters, const TArray<FSCFileRef>& InExpectedFiles, const FString& InMessage, const FLoreCommitOptions& InOptions)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLoreChangelistService::CommitAndPush);

	FLoreSubmitResult Output;
	Output.Failure = ELoreSubmitFailure::PreCommitCheck;

	if (InOptions.bCommit)
	{
		const FString MessageProblem = EvaluateCommitMessage(InMessage);
		if (!MessageProblem.IsEmpty())
		{
			Output.Errors.Add(MessageProblem);
			return Output;
		}
	}

	// The validated set must be the committed set: anything that changed since validation stops the submit.
	FLoreWorkingState Fresh = QueryWorkingState(InRootDir, InParameters);
	if (!Fresh.bIsValid)
	{
		Output.Errors.Add(TEXT("could not re-read the workspace status before committing or pushing"));
		Output.Errors.Append(MoveTemp(Fresh.Errors));
		return Output;
	}
	if (Fresh.BranchName != InBranchName)
	{
		Output.Errors.Add(FString::Printf(TEXT("the workspace moved from branch '%s' to '%s' after validation"), *InBranchName, *Fresh.BranchName));
		return Output;
	}
	if (InOptions.bCommit && !HasSameFiles(InExpectedFiles, Fresh.Files))
	{
		Output.Errors.Add(FString::Printf(TEXT("the pending files changed after validation (%d validated, %d now); validate again"), InExpectedFiles.Num(), Fresh.Files.Num()));
		return Output;
	}
	if (InOptions.bCommit)
	{
		const FString Behind = EvaluateInstanceAtLocalHead(Fresh.Sync);
		if (!Behind.IsEmpty())
		{
			Output.Errors.Add(Behind);
			return Output;
		}
	}
	if (InOptions.bPush)
	{
		const FString Unpushed = EvaluateUnpushedRevisions(Fresh.Sync);
		if (!Unpushed.IsEmpty())
		{
			Output.Errors.Add(Unpushed);
			return Output;
		}
	}

	FLoreGlobalArgs Globals = FSubmitToolLore::MakeGlobalArgs(InRootDir);
	Globals.SetEventIntervalMs(LoreChangelistServicePrivate::FStepProgressLog::EventIntervalMs);

	if (!InOptions.bCommit && !InOptions.bPush)
	{
		// The change request shows the remote head, which must still be the head that was validated.
		const FLoreBranchSync& Sync = Fresh.Sync;
		const bool bSameHead = Sync.LocalHeadRevision.Equals(InOptions.ExpectedHead, ESearchCase::IgnoreCase)
			&& Sync.RemoteHeadRevision.Equals(InOptions.ExpectedHead, ESearchCase::IgnoreCase)
			&& (Sync.CurrentRevision.IsEmpty() || Sync.CurrentRevision.Equals(InOptions.ExpectedHead, ESearchCase::IgnoreCase));
		// The status does not scan, so an edit to a validated file that was never marked dirty needs the scan.
		const FLoreWorkingState Scanned = InOptions.ScanPaths.IsEmpty() ? FLoreWorkingState() : QueryScannedPaths(InRootDir, InParameters, InOptions.ScanPaths);
		if (!Fresh.Files.IsEmpty())
		{
			Output.Errors.Add(FString::Printf(TEXT("%d pending file(s) appeared after validation; commit them, or validate again"), Fresh.Files.Num()));
		}
		else if (!Sync.bRemoteAnswered || !Sync.bRemoteBranchExists || Sync.bRemoteAhead || !bSameHead)
		{
			Output.Errors.Add(FString::Printf(TEXT("branch '%s' is no longer at the validated head %s on both the workspace and the remote (local %s, remote %s); validate again"),
				*InBranchName, *InOptions.ExpectedHead, Sync.LocalHeadRevision.IsEmpty() ? TEXT("(unknown)") : *Sync.LocalHeadRevision,
				Sync.RemoteHeadRevision.IsEmpty() ? TEXT("(unknown)") : *Sync.RemoteHeadRevision));
		}
		else if (!InOptions.ScanPaths.IsEmpty() && !Scanned.bIsValid)
		{
			Output.Errors.Add(TEXT("could not scan the validated files again"));
			Output.Errors.Append(Scanned.Errors);
		}
		else if (!Scanned.Files.IsEmpty())
		{
			Output.Errors.Add(FString::Printf(TEXT("%d validated file(s) have local changes, so the files on disk are not the branch head's; revert them, or validate again"), Scanned.Files.Num()));
		}
		else
		{
			Output.Revision = InOptions.ExpectedHead;
			Output.Failure = ELoreSubmitFailure::None;
		}
		return Output;
	}

	if (!InOptions.bCommit)
	{
		if (!Fresh.Sync.LocalHeadRevision.Equals(InOptions.ExpectedHead, ESearchCase::IgnoreCase))
		{
			Output.Errors.Add(FString::Printf(TEXT("the local head of branch '%s' moved from %s to %s after validation; validate again"),
				*InBranchName, *InOptions.ExpectedHead, Fresh.Sync.LocalHeadRevision.IsEmpty() ? TEXT("(unknown)") : *Fresh.Sync.LocalHeadRevision));
			return Output;
		}
		if (!HasLocalRevisionsToPush(Fresh.Sync))
		{
			Output.Errors.Add(FString::Printf(TEXT("branch '%s' has nothing to push: the remote already holds its local head %s"), *InBranchName, *Fresh.Sync.LocalHeadRevision));
			return Output;
		}
		// The revision already exists locally; only the push is left.
		Output.bCommitted = true;
		Output.Revision = Fresh.Sync.LocalHeadRevision;
		LoreChangelistServicePrivate::PushBranch(Globals, InBranchName, Output);
		return Output;
	}

	// The commit takes everything staged in the workspace, while StatusPaths narrow what was validated.
	if (!InParameters.StatusPaths.IsEmpty())
	{
		FLoreWorkingState Whole = QueryUnscopedState(InRootDir, InParameters);
		if (!Whole.bIsValid)
		{
			Output.Errors.Add(TEXT("could not read the staged files of the whole workspace before committing"));
			Output.Errors.Append(MoveTemp(Whole.Errors));
			return Output;
		}
		const TArray<FString> Outside = FindFilesOutsideValidatedSet(InExpectedFiles, Whole.Files);
		if (!Outside.IsEmpty())
		{
			Output.Errors.Add(FString::Printf(TEXT("%d file(s) outside [SubmitTool.Lore] StatusPaths are staged or changed and were not validated: %s; unstage or revert them, or widen StatusPaths"),
				Outside.Num(), *FString::Join(Outside, TEXT(", "))));
			return Output;
		}
	}

	// Dirty tracking only lists files marked dirty, so an unmarked edit next to them would silently stay out of the commit.
	{
		const TArray<FString> Folders = MakeScanFolders(InRootDir, InExpectedFiles);
		if (!Folders.IsEmpty())
		{
			FLoreWorkingState Scanned = QueryScannedPaths(InRootDir, InParameters, Folders);
			if (!Scanned.bIsValid)
			{
				Output.Errors.Add(TEXT("could not scan the folders of the validated files before committing"));
				Output.Errors.Append(MoveTemp(Scanned.Errors));
				return Output;
			}
			const FString Unmarked = EvaluateUnmarkedChanges(InExpectedFiles, Scanned.Files);
			if (!Unmarked.IsEmpty())
			{
				Output.Errors.Add(Unmarked);
				return Output;
			}
		}
	}

	Output.Failure = ELoreSubmitFailure::Commit;
	{
		FLoreFileStageArgs Args;
		Args.SetPaths(MakeStagePaths(InExpectedFiles));
		FLoreEventCallbackConfig Callback([](FLoreEventView, uint64) {}, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
		FLoreResult Result = LoreCore::LoreFileStage(Globals, Args, Callback);
		if (!Result.IsSuccess())
		{
			LoreChangelistServicePrivate::AppendResultErrors(TEXT("stage"), Result, Output.Errors);
			return Output;
		}
	}

	{
		LoreChangelistServicePrivate::FStepProgressLog Progress(TEXT("committing"));
		const auto Handler = [&Output, &Progress](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionCommitRevisionEventDataView Commit = Event.AsRevisionCommitRevision())
			{
				Output.Revision = Commit.GetRevision().ToString();
				Output.RevisionNumber = Commit.GetRevisionNumber();
			}
			else if (FLoreRevisionCommitProgressEventDataView CommitProgress = Event.AsRevisionCommitProgress())
			{
				const FLoreRevisionCommitCountDataView Count = CommitProgress.GetCount();
				Progress.Update(Count.IsDiscoveryComplete()
					? FString::Printf(TEXT("%llu of %llu files processed"), Count.GetFileCount(), Count.GetFileTotal())
					: FString::Printf(TEXT("%llu files processed"), Count.GetFileCount()));
			}
			else if (FLoreRevisionCommitEndEventDataView CommitEnd = Event.AsRevisionCommitEnd())
			{
				Progress.Update(FString::Printf(TEXT("%llu files processed, Lore is finishing the commit"), CommitEnd.GetCount().GetFileCount()));
			}
			else if (Event.AsProgress())
			{
				Progress.Update();
			}
		};

		// Checked at the local head above, so the commit sits on it.
		Output.ParentRevision = Fresh.Sync.LocalHeadRevision;
		FLoreRevisionCommitArgs Args;
		Args.SetMessage(InMessage);
		FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::Errors | ELoreFoldChannels::Warnings);
		FLoreResult Result = LoreCore::LoreRevisionCommit(Globals, Args, Callback);
		if (!Result.IsSuccess())
		{
			LoreChangelistServicePrivate::AppendResultErrors(TEXT("commit"), Result, Output.Errors);
			// A commit that reported its revision exists even if the call then failed.
			Output.bCommitted = !Output.Revision.IsEmpty();
			return Output;
		}
		Output.bCommitted = true;
		UE_LOGF(LogSubmitTool, Display, "Lore: committed revision %ls (%llu) in %ls.", *Output.Revision, Output.RevisionNumber, *Progress.GetElapsed());
	}

	{
		// The commit takes what Lore holds staged, which can differ from the validated set (nodes the
		// status does not list, a stage by another process in between). Reported only: the commit exists
		// either way, and keeping it local would leave it for a push outside SubmitTool.
		TArray<FLoreCommittedEntry> Committed;
		TArray<FString> DeltaErrors;
		if (!QueryCommittedEntries(InRootDir, Output.Revision, Committed, DeltaErrors))
		{
			Output.Warnings.Add(FString::Printf(TEXT("could not read the committed revision to compare it with the validated files: %s"), *FString::Join(DeltaErrors, TEXT(" | "))));
		}
		else
		{
			const FString DeltaMismatch = EvaluateCommittedDelta(InExpectedFiles, Committed);
			Output.bCommitMatchesValidated = DeltaMismatch.IsEmpty();
			if (!DeltaMismatch.IsEmpty())
			{
				Output.Warnings.Add(DeltaMismatch);
			}
		}
	}

	if (!InOptions.bPush)
	{
		Output.Failure = ELoreSubmitFailure::None;
		return Output;
	}
	LoreChangelistServicePrivate::PushBranch(Globals, InBranchName, Output);
	return Output;
}

bool FLoreChangelistService::Tick(float InDeltaTime)
{
	if (PendingReady.IsSet() && !bReadyBroadcast)
	{
		bReadyBroadcast = true;
		const bool bIsValid = PendingReady.GetValue();
		PendingReady.Reset();
		CLReadyCallback.ExecuteIfBound(bIsValid);
	}

	if (StatusTask.IsValid() && StatusTask.IsCompleted())
	{
		FLoreWorkingState NewState = MoveTemp(StatusTask.GetResult());
		StatusTask = {};
		ApplyWorkingState(MoveTemp(NewState));
	}

	if (SubmitTask.IsValid() && SubmitTask.IsCompleted())
	{
		FLoreSubmitResult Result = MoveTemp(SubmitTask.GetResult());
		SubmitTask = {};
		if (bSubmitReviewOnly)
		{
			LastSubmit = MoveTemp(Result);
			OnReviewOnlyChecked();
		}
		else
		{
			OnCommitAndPushFinished(MoveTemp(Result), bSubmitCreatesReview, bSubmitPushes, bSubmitPushOnly);
		}
	}

	return true;
}

void FLoreChangelistService::ApplyWorkingState(FLoreWorkingState&& InState)
{
	const FLoreOfficialBranch& Previous = State.Official;
	const FLoreOfficialBranch& Official = InState.Official;
	if (!Previous.bAttempted || Previous.CurrentBranchId != Official.CurrentBranchId || Previous.Branch != Official.Branch
		|| Previous.DepotRoot != Official.DepotRoot || Previous.Source != Official.Source || Previous.Error != Official.Error)
	{
		if (Official.Source == ELoreOfficialBranchSource::None)
		{
			UE_LOGF(LogSubmitTool, Warning, "Lore: official branch: %ls", *FLoreOfficialBranchResolver::Describe(Official));
		}
		else
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: official branch: %ls", *FLoreOfficialBranchResolver::Describe(Official));
		}
		for (const FString& Warning : Official.Warnings)
		{
			UE_LOGF(LogSubmitTool, Warning, "Lore: official branch: %ls", *Warning);
		}
		const FString Prefix = FLoreOfficialBranchResolver::SelectDepotPathPrefix(Parameters.LoreParameters, Official);
		if (!Parameters.LoreParameters.DepotPathPrefix.IsEmpty())
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: depot paths use [SubmitTool.Lore] DepotPathPrefix '%ls', which replaces the official branch's depot root.", *Prefix);
		}
		else if (Prefix.IsEmpty())
		{
			UE_LOGF(LogSubmitTool, Warning, "Lore: no depot root is known for this branch; files are reported with their local paths, so depot-anchored validator patterns do not match.");
		}
		else
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: depot paths use the official branch's depot root '%ls'.", *Prefix);
		}
	}

	if (!InState.bIsValid)
	{
		UE_LOGF(LogSubmitTool, Error, "Lore: could not read the %ls: %ls", IsValidatingRevision() ? TEXT("revision") : TEXT("pending changes"), *FString::Join(InState.Errors, TEXT(" | ")));
	}
	else
	{
		if (IsValidatingRevision())
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: revision %ls changes %d file(s).", *InState.BaseRevision, InState.Files.Num());
		}
		else if (InState.Review.bActive)
		{
			const FLoreReviewRange& Range = InState.Review;
			if (Range.IsHeadValidated())
			{
				UE_LOGF(LogSubmitTool, Display, "Lore: nothing to commit or push on branch '%ls', and its head %ls is the last validated revision; Submit creates or updates its change request without validating.", *InState.BranchName, *Range.HeadRevision);
			}
			else if (InState.Files.IsEmpty())
			{
				UE_LOGF(LogSubmitTool, Display, "Lore: nothing to commit or push on branch '%ls', and the revisions after %ls (%ls) up to the head %ls change no file; Submit creates or updates its change request without validating.",
					*InState.BranchName, *Range.BaseRevision, *Range.BaseSource, *Range.HeadRevision);
			}
			else
			{
				UE_LOGF(LogSubmitTool, Display, "Lore: nothing to commit or push on branch '%ls'; validating the %d file(s) changed after %ls (%ls) up to the head %ls before creating or updating its change request.",
					*InState.BranchName, InState.Files.Num(), *Range.BaseRevision, *Range.BaseSource, *Range.HeadRevision);
			}
		}
		else
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore: branch '%ls' at %ls has %d pending file(s).", *InState.BranchName, *InState.BaseRevision, InState.Files.Num());
			if (InState.Sync.bRemoteAnswered && !InState.Sync.bRemoteBranchExists)
			{
				UE_LOGF(LogSubmitTool, Log, "Lore: branch '%ls' is not on the remote yet.", *InState.BranchName);
			}
			if (!InState.Review.Unavailable.IsEmpty())
			{
				UE_LOGF(LogSubmitTool, Log, "Lore: no change request only submit: %ls.", *InState.Review.Unavailable);
			}
		}
		for (const FString& Warning : InState.Review.Warnings)
		{
			UE_LOGF(LogSubmitTool, Warning, "Lore: %ls.", *Warning);
		}
		constexpr int32 MaxLoggedFiles = 200;
		for (int32 Index = 0; Index < FMath::Min(InState.Files.Num(), MaxLoggedFiles); ++Index)
		{
			const FSCFileRef& File = InState.Files[Index];
			const TCHAR* Action = File->IsAdded() ? TEXT("add") : File->IsDeleted() ? TEXT("delete") : TEXT("edit");
			UE_LOGF(LogSubmitToolDebug, Log, "Lore:   %ls %ls (%ls)", Action, *File->GetFilename(), *File->GetDepotPath());
		}
		if (InState.Files.Num() > MaxLoggedFiles)
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Lore:   ... and %d more file(s).", InState.Files.Num() - MaxLoggedFiles);
		}
	}

	// Another branch with the same files is another change: its validators apply by branch.
	bool bFilesChanged = State.Files.Num() != InState.Files.Num() || (bHasState && !State.BranchName.Equals(InState.BranchName, ESearchCase::CaseSensitive));
	for (int32 Index = 0; !bFilesChanged && Index < InState.Files.Num(); ++Index)
	{
		// The depot path too: a branch switched outside SubmitTool can keep the files and change their depot root.
		bFilesChanged = State.Files[Index]->GetFilename() != InState.Files[Index]->GetFilename()
			|| State.Files[Index]->GetState() != InState.Files[Index]->GetState()
			|| State.Files[Index]->GetDepotPath() != InState.Files[Index]->GetDepotPath()
			|| !State.Files[Index]->GetMovedFile().Equals(InState.Files[Index]->GetMovedFile(), ESearchCase::CaseSensitive);
	}

	const bool bWasPushOnly = bHasState && IsPushOnly();
	const bool bWasReviewOnly = bHasState && IsReviewOnly();
	const bool bWasWithoutValidation = bWasReviewOnly && IsReviewOnlyWithoutValidation();
	const FString WasRangeBase = bWasReviewOnly ? State.Review.BaseRevision : FString();
	const FString WasRangeHead = bWasReviewOnly ? State.Review.HeadRevision : FString();
	State = MoveTemp(InState);
	bHasState = true;
	// Push without pending files depends on the sync state too, so a sync alone can turn it on or off.
	// A range with other ends is other revisions to validate, whatever its files.
	const bool bPushOnlyChanged = IsPushOnly() != bWasPushOnly || IsReviewOnly() != bWasReviewOnly || IsReviewOnlyWithoutValidation() != bWasWithoutValidation
		|| (IsReviewOnly() && (!State.Review.BaseRevision.Equals(WasRangeBase, ESearchCase::IgnoreCase) || !State.Review.HeadRevision.Equals(WasRangeHead, ESearchCase::IgnoreCase)));
	const bool bRange = IsReviewOnly() && !State.Review.IsHeadValidated();
	if (!State.BranchName.IsEmpty())
	{
		// Every refresh, so a branch switched outside SubmitTool shows up in the source control service too.
		// Validators that compare an edited file with its previous version read it at the revision the change
		// sits on: the parent of the revision validated with -revision, the start of a change request only
		// range, else the base.
		const FString& PendingRevision = IsValidatingRevision() ? State.ParentRevision : bRange ? State.Review.BaseRevision : State.BaseRevision;
		FSubmitToolLore::PublishPendingBase(RootDir, { State.BranchName, PendingRevision, GetDepotPathPrefix() });
	}
	// The hash, not the -revision value: a commandlet takes a revision number as something else.
	const FString& ValidatedRevision = State.BaseRevision.IsEmpty() ? RequestedRevision : State.BaseRevision;
	FString ChangeArguments = bRange ? MakeRangeChangeArguments(Parameters.LoreParameters, State.Review.BaseRevision, State.Review.HeadRevision)
		: MakeChangeArguments(Parameters.LoreParameters, IsValidatingRevision() ? ValidatedRevision : FString());
	if (!PublishedChangeArguments.IsSet() || !PublishedChangeArguments->Equals(ChangeArguments, ESearchCase::CaseSensitive))
	{
		FConfiguration::AddOrUpdateEntry(TEXT("$(LoreChangeArgs)"), ChangeArguments);
		PublishedChangeArguments = MoveTemp(ChangeArguments);
	}

	bool bDescriptionChanged = false;
	if (IsValidatingRevision() && State.bIsValid)
	{
		bDescriptionChanged = SetCLDescription(State.Description);
	}

	if (!bReadyBroadcast)
	{
		bReadyBroadcast = true;
		CLReadyCallback.ExecuteIfBound(State.bIsValid);
	}
	else
	{
		ETaskArea Changes = bFilesChanged || bPushOnlyChanged ? ETaskArea::LocalFiles : ETaskArea::None;
		if (bDescriptionChanged)
		{
			Changes |= ETaskArea::Changelist;
		}
		CLRefreshCallback.ExecuteIfBound(Changes);
	}
}

bool FLoreChangelistService::HasP4OperationsRunning() const
{
	return (StatusTask.IsValid() && !StatusTask.IsCompleted()) || (SubmitTask.IsValid() && !SubmitTask.IsCompleted());
}

const FString FLoreChangelistService::GetUserFacingId() const
{
	if (IsValidatingRevision())
	{
		return RequestedRevision;
	}
	if (IsReviewOnly())
	{
		return FString::Printf(TEXT("Change request of %s"), *State.BranchName);
	}

	return State.BranchName.IsEmpty() ? FString(TEXT("Local changes")) : FString::Printf(TEXT("Local changes on %s"), *State.BranchName);
}

FText FLoreChangelistService::GetUserFacingIdLabel() const
{
	return LOCTEXT("RevisionLabel", "Revision");
}

FString FLoreChangelistService::BuildIncrementalCacheKey() const
{
	if (IsReviewOnly())
	{
		return FString::Printf(TEXT("lore:%s..%s"), *State.Review.BaseRevision, *State.Review.HeadRevision);
	}
	return FString::Printf(TEXT("lore:%s"), IsValidatingRevision() ? *RequestedRevision : *State.BaseRevision);
}

bool FLoreChangelistService::SetCLDescription(const FString& NewDescription, bool bNotifyEvent)
{
	const FString Normalized = NewDescription.Replace(TEXT("\r\n"), TEXT("\n"));
	if (CLDescription.Equals(Normalized, ESearchCase::CaseSensitive))
	{
		return false;
	}

	CLDescription = Normalized;
	if (bNotifyEvent)
	{
		OnCLDescriptionUpdated.Broadcast();
	}

	return true;
}

FString FLoreChangelistService::GetDraftDescriptionPath(const FString& InRootDir)
{
	FString Key = FPaths::ConvertRelativePathToFull(InRootDir);
	FPaths::NormalizeDirectoryName(Key);
	return FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), TEXT("SubmitTool"), TEXT("LoreDrafts"), FMD5::HashAnsiString(*Key.ToLower()) + TEXT(".txt"));
}

FString FLoreChangelistService::GetDraftRevisionPath(const FString& InRootDir)
{
	return GetDraftDescriptionPath(InRootDir) + TEXT(".revision");
}

FString FLoreChangelistService::RestoreDraftDescription()
{
	if (RootDir.IsEmpty() || IsValidatingRevision() || !bHasState || !State.bIsValid || State.BaseRevision.IsEmpty())
	{
		return FString();
	}
	bDraftEnabled = true;

	const FString DraftPath = GetDraftDescriptionPath(RootDir);
	FString Draft;
	FString LoadError;
	if (!FPaths::FileExists(DraftPath) || !LoadDescriptionFile(DraftPath, Draft, LoadError))
	{
		return FString();
	}
	FString DraftRevision;
	FFileHelper::LoadFileToString(DraftRevision, *GetDraftRevisionPath(RootDir));
	DraftRevision.TrimStartAndEndInline();
	if (!DraftRevision.Equals(State.BaseRevision, ESearchCase::IgnoreCase))
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: the commit message of the last session was written on %ls, not on %ls; starting with an empty one.",
			DraftRevision.IsEmpty() ? TEXT("an unknown revision") : *DraftRevision, *State.BaseRevision);
		return FString();
	}
	UE_LOGF(LogSubmitTool, Display, "Lore: restored the commit message of the last session from %ls.", *DraftPath);
	return Draft;
}

bool FLoreChangelistService::HasNothingToCommitOrPush() const
{
	// A change request only state lists the files of the range it validates, none of them pending.
	return IsReviewOnly() || (!IsValidatingRevision() && bHasState && State.bIsValid && State.Files.IsEmpty() && !HasLocalRevisionsToPush(State.Sync));
}

void FLoreChangelistService::SaveDraftDescription() const
{
	if (!bDraftEnabled)
	{
		return;
	}

	const FString DraftPath = GetDraftDescriptionPath(RootDir);
	const FString RevisionPath = GetDraftRevisionPath(RootDir);
	const FString Draft = CLDescription.TrimStartAndEnd();
	if (Draft.IsEmpty() || CLDescription.Equals(CommittedMessage, ESearchCase::CaseSensitive))
	{
		IFileManager::Get().Delete(*DraftPath, false, false, true);
		IFileManager::Get().Delete(*RevisionPath, false, false, true);
		return;
	}
	if (!FFileHelper::SaveStringToFile(CLDescription, *DraftPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOGF(LogSubmitToolDebug, Warning, "Lore: could not save the commit message draft to %ls.", *DraftPath);
	}
	// A status that failed keeps the revision the draft was last saved on.
	if (bHasState && State.bIsValid && !State.BaseRevision.IsEmpty() && !FFileHelper::SaveStringToFile(State.BaseRevision, *RevisionPath))
	{
		UE_LOGF(LogSubmitToolDebug, Warning, "Lore: could not save the revision of the commit message draft to %ls.", *RevisionPath);
	}
}

bool FLoreChangelistService::IsSubmitInFlight() const
{
	return (SubmitTask.IsValid() && !SubmitTask.IsCompleted()) || bool(PendingSubmitComplete);
}

FString FLoreChangelistService::GetSubmitRefusalReason() const
{
	FLoreSubmitGate Gate;
	Gate.RequestedRevision = RequestedRevision;
	Gate.bStateKnown = !RootDir.IsEmpty() && bHasState && State.bIsValid;
	Gate.NumFiles = State.Files.Num();
	Gate.BranchName = State.BranchName;
	Gate.bStatusInFlight = StatusTask.IsValid() && !StatusTask.IsCompleted();
	Gate.bSubmitInFlight = IsSubmitInFlight();
	Gate.Description = CLDescription;
	Gate.Sync = State.Sync;
	Gate.Official = State.Official;
	Gate.bPush = bPushOnSubmit;
	Gate.bPushOnly = IsPushOnly();
	Gate.bReviewOnly = IsReviewOnly();
	Gate.ValidatedRevision = IsValidatingRevision() ? State.BaseRevision : FString();
	Gate.bCreateReview = bCreateReviewOnSubmit;
	// CommitAndPush re-reads the status on the worker, so a branch state that changed since is caught there.
	return EvaluateSubmitRefusal(Gate, Parameters.LoreParameters);
}

bool FLoreChangelistService::IsPushOnly() const
{
	if (IsValidatingRevision())
	{
		return true;
	}
	return bAllowPushWithoutChanges && bHasState && State.bIsValid && State.Files.IsEmpty() && HasLocalRevisionsToPush(State.Sync);
}

bool FLoreChangelistService::IsReviewOnly() const
{
	return !IsValidatingRevision() && bHasState && State.bIsValid && State.Review.bActive;
}

FString FLoreChangelistService::BuildPushHint(const FString& InRevision)
{
	return FString::Printf(TEXT("push it from SubmitTool: Push (shown while there are no pending files), or -%s -%s -%s %s"),
		*FSubmitToolCmdLine::Validate, *FSubmitToolCmdLine::AutoSubmit, *FSubmitToolCmdLine::LoreRevision, *InRevision);
}

FString FLoreChangelistService::EvaluateSubmitRefusal(const FLoreSubmitGate& InGate, const FLoreParameters& InParameters)
{
	if (!InGate.RequestedRevision.IsEmpty() && !InGate.bPushOnly)
	{
		return FString::Printf(TEXT("-%s %s names an existing revision; that mode is validate-only"), *FSubmitToolCmdLine::LoreRevision, *InGate.RequestedRevision);
	}
	if (InGate.bSubmitInFlight)
	{
		return TEXT("a commit is already in progress");
	}
	if (InGate.bStatusInFlight)
	{
		return TEXT("the pending changes are being refreshed; submit again once the refresh completes");
	}
	if (!InGate.bStateKnown)
	{
		return TEXT("the pending changes of the Lore workspace are not known");
	}
	if (InGate.bReviewOnly)
	{
		if (!InGate.bCreateReview)
		{
			return FString::Printf(TEXT("there is nothing to commit or push on branch '%s'. To create or update its change request, choose the change request submit mode (or pass -%s)"),
				*InGate.BranchName, *FSubmitToolCmdLine::CreateReview);
		}
		const FString NoRoot = EvaluateOfficialDepotRoot(InParameters, InGate.Official);
		if (!NoRoot.IsEmpty())
		{
			return NoRoot;
		}
		if (InGate.Description.TrimStartAndEnd().IsEmpty())
		{
			return TEXT("the change request takes its title and description from the description, which is empty. Type it first");
		}
		return FString();
	}
	if (InGate.NumFiles == 0 && !InGate.bPushOnly)
	{
		if (InGate.bPush && HasLocalRevisionsToPush(InGate.Sync))
		{
			return FString::Printf(TEXT("there are no pending files to commit. To push the branch's unpushed local revisions, validate its local head with -%s %s"),
				*FSubmitToolCmdLine::LoreRevision, *InGate.Sync.LocalHeadRevision);
		}
		return TEXT("there are no pending files to commit");
	}

	const FString NoDepotRoot = EvaluateOfficialDepotRoot(InParameters, InGate.Official);
	if (!NoDepotRoot.IsEmpty())
	{
		return NoDepotRoot;
	}

	if (!InGate.bPushOnly)
	{
		const FString Behind = EvaluateInstanceAtLocalHead(InGate.Sync);
		if (!Behind.IsEmpty())
		{
			return Behind;
		}
	}

	if (InGate.bPush || InGate.bPushOnly)
	{
		const FString Unpushed = EvaluateUnpushedRevisions(InGate.Sync);
		if (!Unpushed.IsEmpty())
		{
			return Unpushed;
		}
	}

	if (InGate.bPushOnly)
	{
		if (!HasLocalRevisionsToPush(InGate.Sync))
		{
			return FString::Printf(TEXT("branch '%s' has nothing to push: the remote already holds its local head %s"),
				*InGate.BranchName, InGate.Sync.LocalHeadRevision.IsEmpty() ? TEXT("(unknown)") : *InGate.Sync.LocalHeadRevision);
		}
		// A push publishes the branch up to its local head, so only the head can be the revision validated for it.
		if (!InGate.ValidatedRevision.IsEmpty() && !InGate.ValidatedRevision.Equals(InGate.Sync.LocalHeadRevision, ESearchCase::IgnoreCase))
		{
			return FString::Printf(TEXT("revision %s is not the local head of branch '%s' (%s), and a push publishes the branch up to its head. Validate the head instead: -%s %s"),
				*InGate.ValidatedRevision, *InGate.BranchName, *InGate.Sync.LocalHeadRevision, *FSubmitToolCmdLine::LoreRevision, *InGate.Sync.LocalHeadRevision);
		}
		if (InGate.bCreateReview && InGate.Description.TrimStartAndEnd().IsEmpty())
		{
			return TEXT("the change request takes its title from the description, which is empty. Type it first, or push without creating the change request");
		}
		return FString();
	}

	return EvaluateCommitMessage(InGate.Description);
}

void FLoreChangelistService::Submit(const FString& InDescriptionAddendum, TFunction<void(const FSCCommand&)> OnComplete)
{
	const FString RefusalReason = GetSubmitRefusalReason();
	if (!RefusalReason.IsEmpty())
	{
		UE_LOGF(LogSubmitTool, Error, "Lore: not %ls: %ls.", IsReviewOnly() ? TEXT("creating the change request") : IsPushOnly() ? TEXT("pushing") : TEXT("committing"), *RefusalReason);
		if (OnComplete)
		{
			FSCCommand Command(TEXT("lore-commit"), {});
			Command.bSuccess = false;
			Command.Results.ErrorMessages.Add(FText::FromString(RefusalReason));
			OnComplete(Command);
		}
		return;
	}

	bSubmitReviewOnly = IsReviewOnly();
	bSubmitPushOnly = !bSubmitReviewOnly && IsPushOnly();
	const FString Message = bSubmitPushOnly ? FString() : CLDescription + InDescriptionAddendum;
	bSubmitPushes = !bSubmitReviewOnly && (bSubmitPushOnly || bPushOnSubmit);
	bSubmitCreatesReview = bSubmitReviewOnly || (bSubmitPushes && bCreateReviewOnSubmit);
	FLoreCommitOptions Options;
	Options.bPush = bSubmitPushes;
	Options.bCommit = !bSubmitPushOnly && !bSubmitReviewOnly;
	Options.ExpectedHead = bSubmitReviewOnly ? State.Review.HeadRevision : bSubmitPushOnly ? State.Sync.LocalHeadRevision : FString();
	if (bSubmitReviewOnly)
	{
		Options.ScanPaths = State.Review.Paths;
	}

	// Only a revision whose every predecessor on the branch was validated is recorded, so the metadata always
	// starts a range that holds all the unvalidated revisions. A change request only submit records the head
	// it validated now; a GUI Push of revisions nobody validated records nothing.
	const FString& NewRevisionParentForChain = IsValidatingRevision() ? State.ParentRevision : State.Sync.LocalHeadRevision;
	const bool bValidatedRevision = bSubmitReviewOnly ? !State.Review.IsHeadValidated() : (!bSubmitPushOnly || IsValidatingRevision());
	// The status skips the metadata reads while files are pending, so a commit reads it in the submit task.
	const bool bChainInTask = Options.bCommit && Backend->ReadValidatedAnchor;
	const bool bRecord = Parameters.LoreParameters.bRecordLastValidatedRevision && bValidatedRevision && (bSubmitReviewOnly || bChainInTask || ExtendsValidatedChain(State.Review, NewRevisionParentForChain));
	if (Parameters.LoreParameters.bRecordLastValidatedRevision && bValidatedRevision && !bRecord)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: %ls is left at %ls: revisions of branch '%ls' before this one were not validated by SubmitTool. A change request only submit validates them.",
			LastValidatedRevisionKey, State.Review.LastValidatedRevision.IsEmpty() ? TEXT("(unset)") : *State.Review.LastValidatedRevision, *State.BranchName);
	}
	// What the change request head will be, as the attributes judge it.
	bSubmitHeadValidated = bSubmitReviewOnly || bRecord || (!Parameters.LoreParameters.bRecordLastValidatedRevision && bValidatedRevision)
		|| (bSubmitPushOnly && State.Sync.LocalHeadRevision.Equals(State.Review.LastValidatedRevision, ESearchCase::IgnoreCase) && !State.Review.LastValidatedRevision.IsEmpty());

	LastSubmitRemoteHead = State.Sync.bRemoteBranchExists ? State.Sync.RemoteHeadRevision : FString();
	// A push-only submit of a validated revision publishes nothing else when its parent is the remote head.
	const FString& NewRevisionParent = bSubmitPushOnly ? State.ParentRevision : State.Sync.LocalHeadRevision;
	bLastSubmitPushesEarlier = bSubmitPushes && (!State.Sync.bRemoteBranchExists || NewRevisionParent.IsEmpty() || !NewRevisionParent.Equals(State.Sync.RemoteHeadRevision, ESearchCase::IgnoreCase));
	if (bLastSubmitPushesEarlier)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: the push also publishes local revisions of branch '%ls' that %ls (local head %ls, remote head %ls).",
			*State.BranchName, bSubmitPushOnly ? TEXT("were not validated in this session") : TEXT("were committed before this one"),
			*State.Sync.LocalHeadRevision, LastSubmitRemoteHead.IsEmpty() ? TEXT("(branch not on the remote yet)") : *LastSubmitRemoteHead);
	}
	if (bSubmitReviewOnly)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: creating or updating the change request of branch '%ls' at its head %ls, without a commit. Please wait...", *State.BranchName, *State.Review.HeadRevision);
	}
	else if (bSubmitPushOnly)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: pushing branch '%ls' up to its local head %ls without a new commit%ls. Please wait...", *State.BranchName, *State.Sync.LocalHeadRevision,
			bSubmitCreatesReview ? TEXT(", then creating or updating its change request") : TEXT(" (change request creation is off)"));
	}
	else if (bSubmitPushes)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: committing %d file(s) on branch '%ls' and pushing it%ls. Please wait...", State.Files.Num(), *State.BranchName,
			bSubmitCreatesReview ? TEXT(", then creating or updating its change request") : TEXT(" (change request creation is off)"));
	}
	else
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: committing %d file(s) on branch '%ls' without pushing. Please wait...", State.Files.Num(), *State.BranchName);
	}

	PendingSubmitComplete = MoveTemp(OnComplete);
	LastSubmit = FLoreSubmitResult();
	SubmittedBranch = State.BranchName;
	if (!bSubmitPushOnly)
	{
		// The committed message becomes the description, so the change request title and body match the commit.
		SetCLDescription(Message);
	}
	SubmitTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [RootDirCopy = RootDir, Branch = State.BranchName, LoreParameters = Parameters.LoreParameters, Files = State.Files, Message, TaskBackend = Backend, Options, bRecord, bChainInTask, ChainParent = NewRevisionParentForChain]()
	{
		FLoreSubmitResult Result = TaskBackend->CommitAndPush(RootDirCopy, Branch, LoreParameters, Files, Message, Options);
		// A commit whose push failed was validated all the same; a revision validated with -revision is recorded once pushed.
		const bool bHasRevision = !Result.Revision.IsEmpty() && (Options.bCommit ? Result.bCommitted : Options.bPush ? Result.bPushed : Result.Errors.IsEmpty());
		// The commit can sit on another revision than the validated one, or hold other files.
		const bool bAsValidated = !Options.bCommit || (Result.bCommitMatchesValidated && Result.ParentRevision.Equals(ChainParent, ESearchCase::IgnoreCase));
		Result.bNotAsValidated = bHasRevision && !bAsValidated;
		if (bRecord && bHasRevision && bAsValidated && bChainInTask)
		{
			FLoreReviewRange Anchor;
			TaskBackend->ReadValidatedAnchor(RootDirCopy, Branch, Anchor);
			Result.Warnings.Append(Anchor.Warnings);
			if (!ExtendsValidatedChain(Anchor, ChainParent))
			{
				Result.bNotOnValidatedChain = true;
				Result.Warnings.Add(FString::Printf(TEXT("%s is left at %s: revisions of branch '%s' before this one were not validated by SubmitTool. A change request only submit validates them."),
					LastValidatedRevisionKey, Anchor.LastValidatedRevision.IsEmpty() ? TEXT("(unset)") : *Anchor.LastValidatedRevision, *Branch));
			}
		}
		if (bRecord && bHasRevision && !bAsValidated)
		{
			Result.bRecordRefused = true;
			Result.Warnings.Add(FString::Printf(TEXT("not recorded as %s of branch '%s': %s"), LastValidatedRevisionKey, *Branch,
				Result.bCommitMatchesValidated ? *FString::Printf(TEXT("it was committed on %s, not on the validated %s"), *Result.ParentRevision, *ChainParent)
				: TEXT("its files could not be confirmed to be the validated ones")));
		}
		else if (bRecord && bHasRevision && !Result.bNotOnValidatedChain && TaskBackend->RecordValidatedRevision)
		{
			const FString Error = TaskBackend->RecordValidatedRevision(RootDirCopy, Branch, Result.Revision);
			if (Error.IsEmpty())
			{
				Result.RecordedValidatedRevision = Result.Revision;
			}
			else
			{
				Result.Warnings.Add(FString::Printf(TEXT("could not record it as %s of branch '%s': %s"), LastValidatedRevisionKey, *Branch, *Error));
			}
		}
		return Result;
	});
}

void FLoreChangelistService::OnCommitAndPushFinished(FLoreSubmitResult&& InResult, bool bInCreateReview, bool bInPush, bool bInPushOnly)
{
	LastSubmit = MoveTemp(InResult);
	if (LastSubmit.bNotAsValidated || LastSubmit.bNotOnValidatedChain)
	{
		bSubmitHeadValidated = false;
	}
	SubmitReviewUrl.Reset();
	// Submit made the committed message the description; a push-only submit keeps the validated revision's message.
	SubmittedDescription = CLDescription;
	// Only a revision this session committed or validated with -revision gets the tags.
	const bool bTagRevision = !bInPushOnly || IsValidatingRevision();
	const FString Errors = FString::Join(LastSubmit.Errors, TEXT(" | "));
	const ELoreSubmitStage Stage = ClassifySubmitResult(LastSubmit);
	if (Stage != ELoreSubmitStage::NothingCommitted && !bInPushOnly)
	{
		CommittedMessage = CLDescription;
		SaveDraftDescription();
	}
	for (const FString& Warning : LastSubmit.Warnings)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: revision %ls: %ls", *LastSubmit.Revision, *Warning);
	}
	const FString PushHint = BuildPushHint(LastSubmit.Revision);

	if (!LastSubmit.RecordedValidatedRevision.IsEmpty())
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: recorded %ls as %ls of branch '%ls'.", *LastSubmit.RecordedValidatedRevision, LastValidatedRevisionKey, *SubmittedBranch);
	}

	if (!bInPush && Stage == ELoreSubmitStage::CommittedNotPushed && LastSubmit.Errors.IsEmpty())
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: committed revision %ls (%llu) on branch '%ls'. It was not pushed; once it is ready, %ls.", *LastSubmit.Revision, LastSubmit.RevisionNumber, *SubmittedBranch, *PushHint);
		CompleteWithTagAttributes(true, FString(), false, bSubmitHeadValidated);
		return;
	}

	if (Stage == ELoreSubmitStage::NothingCommitted)
	{
		UE_LOGF(LogSubmitTool, Error, "Lore: nothing was %ls: %ls", bInPushOnly ? TEXT("pushed") : TEXT("committed"), *Errors);
		CompleteSubmit(false, Errors);
		return;
	}

	if (Stage == ELoreSubmitStage::CommittedNotPushed)
	{
		// The local commit is kept on purpose: undoing it could lose work, and a later push can still publish it.
		if (bInPushOnly)
		{
			UE_LOGF(LogSubmitTool, Error, "Lore: could not push branch '%ls' (local head %ls): %ls. Once the cause is fixed, %ls.", *SubmittedBranch, *LastSubmit.Revision, *Errors, *PushHint);
			CompleteSubmit(false, FString::Printf(TEXT("%s was not pushed: %s"), *LastSubmit.Revision, *Errors));
			return;
		}
		UE_LOGF(LogSubmitTool, Error, "Lore: committed revision %ls (%llu) locally on '%ls', but it was not pushed: %ls. The commit is kept; once the cause is fixed, %ls.",
			*LastSubmit.Revision, LastSubmit.RevisionNumber, *SubmittedBranch, *Errors, *PushHint);
		CompleteSubmit(false, FString::Printf(TEXT("committed %s locally but it was not pushed: %s"), *LastSubmit.Revision, *Errors));
		return;
	}

	if (bInPushOnly)
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: pushed branch '%ls' up to revision %ls.", *SubmittedBranch, *LastSubmit.Revision);
	}
	else
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: committed and pushed revision %ls (%llu) on branch '%ls'.", *LastSubmit.Revision, LastSubmit.RevisionNumber, *SubmittedBranch);
	}

	if (!bInCreateReview)
	{
		UE_LOGF(LogSubmitToolDebug, Display, "Lore: change request creation is off for this submit; no change request was requested.");
		// The push updates the branch's open change request, if there is one.
		const TSharedPtr<FSubmitToolServiceProvider> Provider = ServiceProvider.Pin();
		FString ChangeRequestId;
		if (const TSharedPtr<IReviewService> ReviewService = Provider.IsValid() ? Provider->GetService<IReviewService>() : nullptr)
		{
			ReviewService->GetReviewForBranch(SubmittedBranch, SubmitReviewUrl, ChangeRequestId);
		}
		// Its head moved, so a passed marker it holds may no longer be earned; nothing else is written to it.
		CompleteWithTagAttributes(bTagRevision, ChangeRequestId, false, bSubmitHeadValidated, true);
		return;
	}
	RequestReview(bTagRevision, false, bSubmitHeadValidated);
}

void FLoreChangelistService::OnReviewOnlyChecked()
{
	SubmitReviewUrl.Reset();
	SubmittedDescription = CLDescription;
	for (const FString& Warning : LastSubmit.Warnings)
	{
		UE_LOGF(LogSubmitTool, Warning, "Lore: revision %ls: %ls", *LastSubmit.Revision, *Warning);
	}
	if (!LastSubmit.Errors.IsEmpty())
	{
		const FString Errors = FString::Join(LastSubmit.Errors, TEXT(" | "));
		UE_LOGF(LogSubmitTool, Error, "Lore: the change request was not created or updated: %ls", *Errors);
		CompleteSubmit(false, Errors);
		return;
	}
	if (!LastSubmit.RecordedValidatedRevision.IsEmpty())
	{
		UE_LOGF(LogSubmitTool, Display, "Lore: recorded %ls as %ls of branch '%ls'.", *LastSubmit.RecordedValidatedRevision, LastValidatedRevisionKey, *SubmittedBranch);
	}
	RequestReview(false, true, bSubmitHeadValidated);
}

void FLoreChangelistService::RequestReview(bool bInTagRevision, bool bInUpdateExisting, bool bInHeadValidated)
{
	const TSharedPtr<FSubmitToolServiceProvider> Provider = ServiceProvider.Pin();
	const TSharedPtr<IReviewService> ReviewService = Provider.IsValid() ? Provider->GetService<IReviewService>() : nullptr;
	if (!ReviewService.IsValid())
	{
		UE_LOGF(LogSubmitToolDebug, Warning, "Lore: no review service is registered; no change request was requested.");
		if (bSubmitReviewOnly)
		{
			CompleteSubmit(false, TEXT("no change request service is available"));
			return;
		}
		CompleteWithTagAttributes(bInTagRevision, FString(), false, bInHeadValidated);
		return;
	}

	// The pushed branch, not the one the review service saw at startup: the workspace can change branch in between.
	// A change request only submit has nothing but the change request, so it completes with it.
	const bool bReviewOnly = bSubmitReviewOnly;
	const bool bSeparatePhase = bCompleteSubmitAtPush && !bReviewOnly;
	bReviewPhaseInFlight = bSeparatePhase;
	ReviewService->CreateReviewForBranch(SubmittedBranch, CLDescription, bInUpdateExisting, ReviewService->GetUsersInSwarmTag(), OnCreateReviewComplete::CreateLambda([this, Alive = TWeakPtr<bool>(AliveToken), WeakReview = ReviewService.ToWeakPtr(), bSeparatePhase, bReviewOnly, bInTagRevision, bInHeadValidated](bool bInSuccess, const FString& InMessage)
	{
		if (!Alive.IsValid() || !*Alive.Pin())
		{
			return;
		}

		const TSharedPtr<IReviewService> Review = WeakReview.Pin();
		if (bInSuccess && Review.IsValid())
		{
			SubmitReviewUrl = Review->GetLastOutcome().Url;
		}
		const FString ChangeRequestId = bInSuccess && Review.IsValid() ? Review->GetLastOutcome().BackendId : FString();

		if (bInSuccess)
		{
			UE_LOGF(LogSubmitTool, Display, "Lore: change request ready. %ls", *InMessage);
			if (bReviewOnly)
			{
				// The description now lives in the change request, like a committed message.
				CommittedMessage = SubmittedDescription;
				SaveDraftDescription();
			}
		}
		else if (bReviewOnly)
		{
			const FString Error = InMessage.IsEmpty() && Review.IsValid() ? Review->GetLastOutcome().ErrorMessage : InMessage;
			UE_LOGF(LogSubmitTool, Error, "Lore: the change request of branch '%ls' could not be created or updated: %ls", *SubmittedBranch, *Error);
			CompleteSubmit(false, FString::Printf(TEXT("the change request could not be created or updated: %s"), *Error));
			return;
		}
		else
		{
			// The revision is pushed either way; the review outcome reports the failure separately.
			UE_LOGF(LogSubmitTool, Error, "Lore: revision %ls is pushed, but the change request could not be created: %ls", *LastSubmit.Revision, *InMessage);
		}

		if (bSeparatePhase)
		{
			bReviewPhaseInFlight = false;
		}
		CompleteWithTagAttributes(bInTagRevision, ChangeRequestId, bSeparatePhase, bInHeadValidated);
	}));

	if (bSeparatePhase)
	{
		// The push is the submit; the change request is reported by the review phase.
		UE_LOGF(LogSubmitToolDebug, Display, "Lore: submit complete at the push; the change request %ls.", bReviewPhaseInFlight ? TEXT("is being created") : TEXT("call has already answered"));
		CompleteSubmit(true, FString());
	}
}

void FLoreChangelistService::CompleteWithTagAttributes(bool bInRevision, const FString& InChangeRequestId, bool bInSubmitCompleted, bool bInHeadValidated, bool bInMarkerOnly)
{
	const TSharedPtr<FSubmitToolServiceProvider> Provider = ServiceProvider.Pin();
	const TSharedPtr<FLoreAttributeService> Attributes = Provider.IsValid() ? Provider->GetService<FLoreAttributeService>() : nullptr;
	const FString Revision = bInRevision ? LastSubmit.Revision : FString();
	const FString ChangeRequestId = Attributes.IsValid() && Attributes->WritesChangeRequest() && !(bInMarkerOnly && bInHeadValidated) ? InChangeRequestId : FString();
	if (!Attributes.IsValid() || !Attributes->IsEnabled() || (Revision.IsEmpty() && ChangeRequestId.IsEmpty()))
	{
		if (!bInSubmitCompleted)
		{
			CompleteSubmit(true, FString());
		}
		return;
	}

	bool bCompleteAfterWrite = !bInSubmitCompleted;
	if (bCompleteAfterWrite && bCompleteSubmitAtPush)
	{
		CompleteSubmit(true, FString());
		bCompleteAfterWrite = false;
	}
	bAttributePhaseInFlight = true;
	Attributes->Write(Revision, ChangeRequestId, SubmittedDescription, bInHeadValidated, bInMarkerOnly, [this, Alive = TWeakPtr<bool>(AliveToken), bCompleteAfterWrite](const FLoreAttributeOutcome&)
	{
		if (!Alive.IsValid() || !*Alive.Pin())
		{
			return;
		}
		bAttributePhaseInFlight = false;
		if (bCompleteAfterWrite)
		{
			CompleteSubmit(true, FString());
		}
	});
}

void FLoreChangelistService::CompleteSubmit(bool bInSuccess, const FString& InErrorMessage)
{
	TFunction<void(const FSCCommand&)> OnComplete = MoveTemp(PendingSubmitComplete);
	PendingSubmitComplete = nullptr;
	// The GUI goes back to input after a failed submit, and its main button (Commit and Push or Push) reads
	// the cached status, which can predate a commit or a remote that moved. Headless waits for a running status read at exit.
	if (bAllowPushWithoutChanges && !bInSuccess)
	{
		bRefreshAfterSubmit = true;
	}
	if (bRefreshAfterSubmit)
	{
		bRefreshAfterSubmit = false;
		FetchChangelistDataAsync();
	}
	if (!OnComplete)
	{
		return;
	}

	FSCCommand Command(TEXT("lore-commit"), {});
	Command.bSuccess = bInSuccess;
	if (bInSuccess)
	{
		FSCCRecord& Record = Command.Values.AddDefaulted_GetRef();
		Record.Add(TEXT("submittedChange"), LastSubmit.Revision);
		Record.Add(TEXT("submittedRevisionNumber"), LexToString(LastSubmit.RevisionNumber));
	}
	else
	{
		Command.Results.ErrorMessages.Add(FText::FromString(InErrorMessage));
	}
	OnComplete(Command);
}

void FLoreChangelistService::CreateCLFromDefaultCL()
{
	// The working changes already are the changelist on Lore.
	FetchChangelistDataAsync();
}

void FLoreChangelistService::RevertUnchangedFiles(TFunction<void(const FSCCommand&)> OnComplete)
{
	CompleteWithoutShelf(TEXT("revert-unchanged"), OnComplete);
}

void FLoreChangelistService::DeleteShelvedFiles(TFunction<void(const FSCCommand&)> OnComplete)
{
	CompleteWithoutShelf(TEXT("shelve -d"), OnComplete);
}

void FLoreChangelistService::ReplaceShelvedFiles(TFunction<void(const FSCCommand&)> OnComplete)
{
	CompleteWithoutShelf(TEXT("shelve -r"), OnComplete);
}

void FLoreChangelistService::CreateShelvedFiles(TFunction<void(const FSCCommand&)> OnComplete)
{
	CompleteWithoutShelf(TEXT("shelve"), OnComplete);
}

void FLoreChangelistService::UpdateShelvedFiles(TArray<FString> InFiles, TFunction<void(const FSCCommand&)> OnComplete)
{
	CompleteWithoutShelf(TEXT("shelve -f"), OnComplete);
}

void FLoreChangelistService::CheckShelfIsUpToDate(TFunction<void(bool, TArray<FString>)> OnComplete)
{
	if (OnComplete)
	{
		OnComplete(true, {});
	}
}

void FLoreChangelistService::EnsureShelfIsCurrent(TFunction<void(bool)> OnShelfReady)
{
	if (OnShelfReady)
	{
		OnShelfReady(true);
	}
}

void FLoreChangelistService::RefreshShelvedDigests(TFunction<void(bool)> OnComplete)
{
	if (OnComplete)
	{
		OnComplete(true);
	}
}

void FLoreChangelistService::CompleteWithoutShelf(const TCHAR* InOperation, TFunction<void(const FSCCommand&)>& OnComplete) const
{
	UE_LOGF(LogSubmitToolDebug, Warning, "Lore: '%ls' has no Lore equivalent (no shelves).", InOperation);
	if (OnComplete)
	{
		FSCCommand Command(InOperation, {});
		Command.bSuccess = false;
		OnComplete(Command);
	}
}

#undef LOCTEXT_NAMESPACE
