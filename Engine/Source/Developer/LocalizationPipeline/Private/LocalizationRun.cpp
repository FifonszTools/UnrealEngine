// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LocalizationRun.h"

#include "Algo/Find.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Internationalization/Text.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "LocalizationConfigReader.h"
#include "LocalizationFileUtil.h"
#include "LocalizationGeneratedConfigs.h"
#include "LocalizationImportSkip.h"
#include "LocalizationJob.h"
#include "LocalizationJobPlan.h"
#include "LocalizationPortableObjectHash.h"
#include "LocalizationSourceControlFinalize.h"
#include "LocalizationSourceControlProbe.h"
#include "LocalizationSourceControlUtil.h"
#include "LocalizationStageTimer.h"
#include "LocalizationVendor.h"
#include "LocInfoFile.h"
#include "LocTextHelper.h"
#include "Logging/LogMacros.h"
#include "Logging/StructuredLog.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/EngineBuildSettings.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "SourceControlOperations.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogLocalizationRun, Log, All);
namespace LocalizationRunPrivate
{
	static constexpr int32 LocalizationLogIdentifier = 304;

	/**
	 * Reports how the localization folders' sync went. Most targets have no Config/Localization folder, and Perforce
	 * answers a sync of a path with nothing under it with "no such file(s)": p4 calls that a warning and exits 0, and UAT,
	 * which runs p4, prints it as output, but the provider fails the sync over it. So those count as folders with nothing
	 * to sync, and only the other messages as a sync that went wrong.
	 *
	 * Only Perforce's replies are recognized for now. With another provider, its reply for a folder with nothing to sync
	 * shows as a warning instead, and the run goes on as for any sync that did not complete.
	 * TODO: recognize the equivalent replies of other providers once their sync reports them.
	 */
	static void ReportFolderSync(const bool bSynced, const FSourceControlResultInfo& ResultInfo)
	{
		int32 NumFoldersWithNothingToSync = 0;
		TArray<FString> Problems;
		for (const FText& Message : ResultInfo.ErrorMessages)
		{
			FString Text = Message.ToString().TrimStartAndEnd();
			if (Text.EndsWith(TEXT(" - no such file(s)."), ESearchCase::IgnoreCase))
			{
				++NumFoldersWithNothingToSync;
				UE_LOGF(LogLocalizationRun, Verbose, "Nothing to sync: %ls", *Text);
			}
			else if (Text.EndsWith(TEXT(" - file(s) up-to-date."), ESearchCase::IgnoreCase))
			{
				UE_LOGF(LogLocalizationRun, Verbose, "Already at head: %ls", *Text);
			}
			else if (!Text.IsEmpty())
			{
				Problems.Add(MoveTemp(Text));
			}
		}

		if (NumFoldersWithNothingToSync > 0)
		{
			UE_LOGF(LogLocalizationRun, Display, "%d localization folder(s) have nothing in revision control to sync.", NumFoldersWithNothingToSync);
		}
		// Whether or not the sync went through: the provider logs none of its messages now, so this is the only place they show
		for (const FString& Problem : Problems)
		{
			UE_LOGF(LogLocalizationRun, Warning, "Sync: %ls", *Problem);
		}
		if (!bSynced && (!Problems.IsEmpty() || NumFoldersWithNothingToSync == 0))
		{
			UE_LOGF(LogLocalizationRun, Warning, "Could not sync every localization folder to head, so some files may be out of date.");
		}
	}
}

namespace UE::Localization::Pipeline
{

bool CanRunWithoutEditor(const TArray<FString>& RequestedStepNames)
{
	// Gathering walks source and assets, which means loading them, which means an editor. It is the only
	// step that does: everything else reads and writes files, and all of it is implemented here.
	static const TCHAR* StepsNeedingEditor[] =
	{
		TEXT("Gather"),
	};

	for (const TCHAR* StepNeedingEditor : StepsNeedingEditor)
	{
		if (RequestedStepNames.Contains(StepNeedingEditor))
		{
			return false;
		}
	}

	return true;
}

namespace Private
{
	/** Runs the function on the game thread, through the host when this run is elsewhere. Revision control is driven from
	 * there only. */
	static void RunOnGameThread(const FRunRequest& Request, TFunctionRef<void()> Function)
	{
		if (Request.HostContext.IsValid())
		{
			Request.HostContext->RunOnGameThread(Function);
		}
		else
		{
			Function();
		}
	}

	/** Every target in the plan, flattened, since the vendor works per target rather than per batch. */
	struct FPlannedVendorTarget
	{
		FVendorTarget Target;
		const FProjectInfo* ProjectInfo = nullptr;
		const FProjectImportExportInfo* ImportInfo = nullptr;
		const FProjectImportExportInfo* ExportInfo = nullptr;

		/** The localization info file next to this target's manifest, which its steps record themselves in. Taken from
		 * the import settings when there are any, for every step, as UAT does: a target whose import and export write
		 * to different places records its upload beside its import too. */
		FString GetLocInfoPath() const
		{
			const FProjectImportExportInfo* Info = ImportInfo ? ImportInfo : ExportInfo;
			return Info ? UE::Localization::LocInfo::GetLocInfoPath(Target.RootWorkingDirectory / Info->DestinationPath, Info->ManifestName) : FString();
		}
	};

	static TArray<FPlannedVendorTarget> CollectVendorTargets(const FJobPlan& Plan, const FString& ProjectRoot)
	{
		TArray<FPlannedVendorTarget> Targets;
		for (const FPlannedBatch& PlannedBatch : Plan.Batches)
		{
			for (const FProjectInfo& ProjectInfo : PlannedBatch.ProjectInfos)
			{
				FPlannedVendorTarget& Planned = Targets.AddDefaulted_GetRef();
				Planned.Target.ProjectName = ProjectInfo.ProjectName;
				// The project directory, not the batch's own: a target's DestinationPath is written relative to the
				// project, so resolving it against a plugin's own directory repeats that segment.
				Planned.Target.RootWorkingDirectory = ProjectRoot / PlannedBatch.Batch.ProjectDirectory;
				Planned.Target.RemoteFilenamePrefix = PlannedBatch.Batch.RemoteFilenamePrefix;
				Planned.ProjectInfo = &ProjectInfo;
				Planned.ImportInfo = ProjectInfo.bHasImportInfo ? &ProjectInfo.ImportInfo : nullptr;
				Planned.ExportInfo = ProjectInfo.bHasExportInfo ? &ProjectInfo.ExportInfo : nullptr;
			}
		}
		return Targets;
	}

	/** Whether the host's cancel callback may be asked from this thread: the game thread, or any thread when the host
	 * says its callbacks are thread-safe. Otherwise it is never asked, on purpose, as asking would be unsafe: a host that
	 * runs a run off the game thread and wants to cancel it marks its callbacks thread-safe. */
	static bool CanAskHostToCancel(const FRunRequest& Request)
	{
		return Request.HostContext.IsValid() && (IsInGameThread() || Request.HostContext->IsThreadSafe());
	}

	static bool WasCancelled(const FRunRequest& Request)
	{
		return CanAskHostToCancel(Request) && Request.HostContext->ShouldAbort();
	}

	/** Creates the vendor and logs in, once for the run and before any work: a download and an upload then share one
	 * login and one file list, and a vendor that is missing or refuses the login fails the run before anything changes.
	 * Authenticating and listing what the service holds are properties of the account, not of a target: per target that
	 * cost a hundred logins and seventy-five identical file-list downloads. */
	static TUniquePtr<ILocalizationVendor> CreateVendor(const FRunRequest& Request)
	{
		// A vendor talks HTTP, and the HTTP module can only be loaded on the game thread. Off it, the load is handed over
		// there, as revision control is; a run that cannot reach the game thread stops here rather than assert later.
		if (!FModuleManager::Get().IsModuleLoaded(TEXT("HTTP")))
		{
			if (!IsInGameThread() && !(Request.HostContext.IsValid() && Request.HostContext->RunOnGameThreadCallback))
			{
				UE_LOGFMT(LogLocalizationRun, Error,
					"The HTTP module has to be loaded on the game thread before this run can reach the vendor from another thread. Load it first, "
					"or give the run a host context that reaches the game thread.",
					("id", LocalizationRunPrivate::LocalizationLogIdentifier)
				);
				return nullptr;
			}
			RunOnGameThread(Request, []()
			{
				FModuleManager::Get().LoadModuleChecked(TEXT("HTTP"));
			});
		}

		FVendorContext VendorContext;
		VendorContext.LocalizationBranchName = Request.LocalizationBranchName;
		VendorContext.bIsRunningDryRun = Request.bIsRunningDryRun;
		if (CanAskHostToCancel(Request))
		{
			VendorContext.ShouldCancel = [HostContext = Request.HostContext]() { return HostContext->ShouldAbort(); };
		}

		TUniquePtr<ILocalizationVendor> Vendor = FVendorRegistry::Create(*Request.VendorId, VendorContext);
		if (!Vendor)
		{
			UE_LOGFMT(LogLocalizationRun, Error, "No localization vendor is available for '{vendorId}'. This run cannot exchange files; run it through UAT if that provider is only implemented there.",
				("vendorId", Request.VendorId),
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return nullptr;
		}

		if (!Vendor->Initialize())
		{
			return nullptr;
		}

		return Vendor;
	}

	/** Exchanges files with the vendor for every target, and says what came of each in OutResults, unset for a target
	 * with nothing to exchange. Returns false only when the run was cancelled: a target whose files did not all transfer
	 * is left for its record to show, as UAT does, and the run goes on with what did. */
	static bool ExchangeWithVendor(
		const FRunRequest& Request,
		ILocalizationVendor& Vendor,
		const TArray<FPlannedVendorTarget>& Targets,
		const bool bDownload,
		FRunResult& Result,
		TArray<TOptional<FVendorResult>>& OutResults)
	{
		OutResults.Reset();
		OutResults.SetNum(Targets.Num());

		const FStageTimer ExchangeTimer(bDownload ? TEXT("Download from vendor") : TEXT("Upload to vendor"));

		int32 NumUnchanged = 0;
		int32 NumIncompleteTargets = 0;

		for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
		{
			// Before each target and after the last, so a transfer cancelled part way fails the run rather than being
			// counted as one more incomplete target
			if (WasCancelled(Request))
			{
				UE_LOGF(LogLocalizationRun, Display, "Cancelled before the %ls finished.", bDownload ? TEXT("download") : TEXT("upload"));
				return false;
			}

			const FPlannedVendorTarget& Planned = Targets[TargetIndex];

			// Its paths are used as the config writes them, with no placeholder expanded, as UAT uses them
			const FProjectImportExportInfo* Info = bDownload ? Planned.ImportInfo : Planned.ExportInfo;
			if (!Info)
			{
				// No import or export config, so this target does not exchange files at all.
				continue;
			}

			const FVendorResult VendorResult = bDownload
				? Vendor.DownloadProject(Planned.Target, *Info)
				: Vendor.UploadProject(Planned.Target, *Info);

			(bDownload ? Result.NumFilesDownloaded : Result.NumFilesUploaded) += VendorResult.NumSucceeded;
			NumUnchanged += VendorResult.NumUnchanged;
			NumIncompleteTargets += VendorResult.IsIncomplete() ? 1 : 0;
			OutResults[TargetIndex] = VendorResult;
		}

		if (WasCancelled(Request))
		{
			UE_LOGF(LogLocalizationRun, Display, "Cancelled before the %ls finished.", bDownload ? TEXT("download") : TEXT("upload"));
			return false;
		}

		if (NumIncompleteTargets > 0)
		{
			UE_LOGF(LogLocalizationRun, Warning, "%d target(s) did not %ls every file (see the errors above). The run goes on with what did, and their records say the %ls is incomplete.",
				NumIncompleteTargets, bDownload ? TEXT("download") : TEXT("upload"), bDownload ? TEXT("download") : TEXT("upload"));
		}

		if (bDownload && NumUnchanged > 0)
		{
			Result.NumFilesUnchanged = NumUnchanged;
			UE_LOGF(LogLocalizationRun, Display, "%d of %d downloaded translation file(s) only restated the ones already held.",
				NumUnchanged, Result.NumFilesDownloaded);
		}

		return true;
	}

	/** Records what a download or upload came to in each target's localization info file, as the steps the job runs
	 * record themselves: a transfer with no failure is the step's last success, and one that changed anything is its
	 * last change. A dry run records nothing. Returns false if a record could not be written. */
	static bool RecordVendorStep(
		const FRunRequest& Request,
		const TArray<FPlannedVendorTarget>& Targets,
		const TArray<TOptional<FVendorResult>>& Results,
		const TCHAR* StepName,
		const TSharedPtr<FLocalizationSCC>& SourceControlInfo)
	{
		namespace LocInfo = UE::Localization::LocInfo;

		if (Request.bIsRunningDryRun)
		{
			return true;
		}

		const TSharedRef<ILocFileNotifies> LocFileNotifies = MakeShared<FLocFileSCCNotifies>(SourceControlInfo);
		const bool bIsDownload = FCString::Strcmp(StepName, LocInfo::StepNames::Download) == 0;

		// Their check-outs are collected and sent as one request when the block ends, rather than a round trip each
		LocFileNotifies->BeginParallelTasks();
		ON_SCOPE_EXIT
		{
			LocFileNotifies->EndParallelTasks();
		};

		bool bRecorded = true;
		for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
		{
			const TOptional<FVendorResult>& VendorResult = Results[TargetIndex];
			if (!VendorResult)
			{
				continue;
			}

			const FString LocInfoPath = Targets[TargetIndex].GetLocInfoPath();

			LocInfo::EStepRevisions Revisions = LocInfo::EStepRevisions::None;
			if (!VendorResult->IsIncomplete())
			{
				Revisions |= LocInfo::EStepRevisions::LastSucceeded;
			}
			if (VendorResult->HasChanges())
			{
				Revisions |= LocInfo::EStepRevisions::LastChanged;
			}

			// Without a revision there is nothing to date the transfer by, so what the step recorded before is cleared, as UAT
			// clears it, rather than left to vouch for a transfer it never saw
			if (Request.WorkspaceRevision.IsEmpty())
			{
				if (FPaths::FileExists(LocInfoPath))
				{
					bRecorded &= LocInfo::ClearStepRevisions(LocInfoPath, StepName, LocFileNotifies);
				}
			}
			else if (Revisions != LocInfo::EStepRevisions::None)
			{
				bRecorded &= LocInfo::RecordStepRevision(LocInfoPath, StepName, Request.WorkspaceRevision, Revisions, LocFileNotifies);
			}

			// New content leaves the import to run again rather than trusting revisions to order the two: without a
			// revision there is nothing to date it by, and a retry at the same revision would record this download and
			// an earlier import at one revision. An import that then succeeds records itself again. A missing file
			// records no import to clear.
			if (bIsDownload && VendorResult->HasChanges() && FPaths::FileExists(LocInfoPath))
			{
				bRecorded &= LocInfo::ClearStepRevisions(LocInfoPath, LocInfo::StepNames::Import, LocFileNotifies);
			}
		}

		return bRecorded;
	}

	/** Drops the import of every target whose download brought nothing new, unless something it recorded says an import
	 * is still owed. The same rule as UAT's -ImportOnlyChangedPO, so both paths skip the same imports. */
	static void SkipUnchangedImports(
		const FRunRequest& Request,
		const TArray<FPlannedVendorTarget>& Targets,
		const TArray<TOptional<FVendorResult>>& DownloadResults,
		const bool bHasSourceControl,
		FJobPlan& Plan,
		FRunResult& Result)
	{
		if (!Request.bImportOnlyChangedPO)
		{
			return;
		}

		if (!bHasSourceControl)
		{
			UE_LOGF(LogLocalizationRun, Display, "Import only changed PO: DISABLED - no revision control available to date the recorded download against. Importing everything.");
			return;
		}

		if (Request.WorkspaceRevision.IsEmpty())
		{
			UE_LOGF(LogLocalizationRun, Display, "Import only changed PO: DISABLED - no workspace revision to record what this run downloads and imports. Importing everything.");
			return;
		}

		if (!Request.RequestedStepNames.Contains(TEXT("Download")))
		{
			UE_LOGF(LogLocalizationRun, Display, "Import only changed PO: DISABLED - this run does not download, so nothing says which translations changed. Importing everything.");
			return;
		}

		// A gather can add keys that the portable object files already hold translations for, and only an import
		// puts those onto the newly gathered entries. "Nothing new from the vendor" says nothing about that. As in UAT;
		// this run refuses Gather, so this only keeps the two rules the same.
		const bool bRunGathers = Request.RequestedStepNames.Contains(TEXT("Gather"));

		// Skipping assumes the files we hold match the archives, which the recorded revisions vouch for. Should one
		// hold a download that was never imported anyway, an export here rewrites it from the archives, so the next
		// run sees it differ and imports it. Without an export it could look current indefinitely.
		const bool bRunExports = Request.RequestedStepNames.Contains(TEXT("Export"));

		if (bRunGathers || !bRunExports)
		{
			UE_LOGF(LogLocalizationRun, Display, "Import only changed PO: this run %ls, so every import is kept.", bRunGathers ? TEXT("gathers") : TEXT("does not export"));
			return;
		}

		UE_LOGF(LogLocalizationRun, Display, "Import only changed PO: ENABLED (provider: %ls).", *Request.VendorId);

		for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
		{
			const FPlannedVendorTarget& Planned = Targets[TargetIndex];
			const TOptional<FVendorResult>& DownloadResult = DownloadResults[TargetIndex];

			// Anything new, or anything the vendor could not vouch for, has to be imported
			if (!DownloadResult || !Planned.ImportInfo || DownloadResult->HasChanges() || DownloadResult->IsIncomplete())
			{
				continue;
			}

			// Only a target with its own per-step config files can have the import dropped: a monolithic target has no
			// Import config of its own to drop. It also needs its own export, which the run asking for one does not guarantee.
			const FProjectStepInfo* ImportStep = Planned.ProjectInfo->LocalizationSteps.FindByPredicate([](const FProjectStepInfo& Step) { return Step.Name == TEXT("Import"); });
			const bool bHasExportStep = Planned.ProjectInfo->LocalizationSteps.ContainsByPredicate([](const FProjectStepInfo& Step) { return Step.Name == TEXT("Export"); });
			if (!ImportStep || !bHasExportStep)
			{
				continue;
			}

			if (const TOptional<FString> UnimportedDownloadReason = FindUnimportedDownload(Planned.GetLocInfoPath()))
			{
				UE_LOGF(LogLocalizationRun, Display, "Keeping import for '%ls': %ls.", *Planned.Target.ProjectName, **UnimportedDownloadReason);
				continue;
			}

			// The plan holds its paths normalized, so the step's is too before looking for it
			if (Plan.ConfigFilePaths.Remove(FConfigCacheIni::NormalizeConfigIniPath(ImportStep->ConfigFilePath)) == 0)
			{
				UE_LOGF(LogLocalizationRun, Warning, "Keeping import for '%ls': its config '%ls' is not in the plan to drop.", *Planned.Target.ProjectName, *ImportStep->ConfigFilePath);
				continue;
			}

			++Result.NumImportsSkipped;
			UE_LOGF(LogLocalizationRun, Display, "Skipping import for '%ls': no translation is newer than the ones we hold.", *Planned.Target.ProjectName);
		}

		UE_LOGF(LogLocalizationRun, Display, "Import only changed PO summary: %d import(s) skipped.", Result.NumImportsSkipped);
	}

	/** Reads the project's copyright line. The editor takes this from UGeneralProjectSettings, which a program that
	 * does not load the project cannot reach, so read it from DefaultGame.ini where the setting lives either way.
	 * Without it every file this writes silently loses its copyright line. */
	static FString ReadProjectCopyrightNotice(const FString& ProjectDir)
	{
		FConfigFile ProjectGameConfig;
		ProjectGameConfig.Read(ProjectDir / TEXT("Config/DefaultGame.ini"));

		FString CopyrightNotice;
		ProjectGameConfig.GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("CopyrightNotice"), CopyrightNotice);

		return CopyrightNotice;
	}

	/** Keeps an internal build's changelist out of the GitHub export, as UAT does. Localization changelists have always
	 * carried this; a run that stopped adding it would publish every translation change, and nothing would say so. */
	static FString AppendGitHubExclusion(FString Description)
	{
		if (FEngineBuildSettings::IsInternalBuild())
		{
			Description += TEXT("\n#okforgithub ignore");
		}

		return Description;
	}

	/** Keeps a changelist from triggering continuous integration, matching what the UAT path submits under. A
	 * localization changelist carries only translated text, so those builds have nothing in it to build. */
	static FString AppendSkipContinuousIntegration(FString Description)
	{
		Description += TEXT("\n#skipci");
		return Description;
	}

	/** Describes the change as UAT's localization command does, so a changelist from this run reads like every other
	 * localization changelist rather than announcing which tool made it. */
	static FString MakeChangelistDescription(const FString& WorkspaceRevision)
	{
		return WorkspaceRevision.IsEmpty()
			? FString(TEXT("Localization Automation"))
			: FString::Printf(TEXT("Localization Automation using CL %s"), *WorkspaceRevision);
	}
}

FRunResult RunLocalization(const FRunRequest& Request)
{
	FRunResult Result;

	const double StartTime = FPlatformTime::Seconds();

	if (!CanRunWithoutEditor(Request.RequestedStepNames))
	{
		UE_LOGFMT(LogLocalizationRun, Error, "A gather was requested, which needs an editor to load the assets it walks. Run the gather through the editor and the remaining steps here.",
			("id", LocalizationRunPrivate::LocalizationLogIdentifier)
		);
		return Result;
	}

	// Everything a request can get wrong is refused here, before any work, rather than part way through the run. None of
	// these would succeed under UAT either, so this changes when a bad request fails, not whether it does.
	// Off the game thread, only through a host that can hand work over to it, and with a connection the host made: a
	// connection is made and released on the game thread too.
	const bool bUsesSourceControl = Request.SourceControlInfo.IsValid() || Request.bEnableSourceControl;
	const bool bHostReachesGameThread = Request.HostContext.IsValid() && Request.HostContext->RunOnGameThreadCallback;
	if (bUsesSourceControl && !IsInGameThread() && (!bHostReachesGameThread || !Request.SourceControlInfo.IsValid()))
	{
		UE_LOGFMT(LogLocalizationRun, Error,
			"Revision control was requested off the game thread, where it cannot be driven. Run it on the game thread, or give the run a connection "
			"made there and a host context that reaches the game thread.",
			("id", LocalizationRunPrivate::LocalizationLogIdentifier)
		);
		return Result;
	}

	if (Request.bSubmitChanges && !bUsesSourceControl)
	{
		UE_LOGFMT(LogLocalizationRun, Error, "Submitting was requested without revision control, so there would be nothing to submit through.",
			("id", LocalizationRunPrivate::LocalizationLogIdentifier)
		);
		return Result;
	}

	const bool bWillDownload = Request.RequestedStepNames.Contains(TEXT("Download")) && !Request.bScheduleOnly;
	const bool bWillUpload = Request.RequestedStepNames.Contains(TEXT("Upload")) && !Request.bScheduleOnly && !Request.bIsRunningDryRun;
	if ((bWillDownload || bWillUpload) && Request.VendorId.IsEmpty())
	{
		UE_LOGFMT(LogLocalizationRun, Error, "A download or upload was requested but no localization provider was named.",
			("id", LocalizationRunPrivate::LocalizationLogIdentifier)
		);
		return Result;
	}

	for (const FString& StepName : Request.RequestedStepNames)
	{
		static const TCHAR* KnownStepNames[] = { TEXT("Download"), TEXT("Gather"), TEXT("Import"), TEXT("Export"), TEXT("Compile"), TEXT("GenerateReports"), TEXT("Upload"), MonolithicStepName };
		if (!Algo::FindByPredicate(KnownStepNames, [&StepName](const TCHAR* KnownStepName) { return StepName.Equals(KnownStepName); }))
		{
			UE_LOGF(LogLocalizationRun, Warning, "'%ls' is not a localization step, so it selects nothing.", *StepName);
		}
	}

	// One run at a time in a process: the project base path below is process-wide, so a second run would move it under
	// the first
	static std::atomic<bool> bIsRunInProgress = false;
	if (bIsRunInProgress.exchange(true))
	{
		UE_LOGFMT(LogLocalizationRun, Error, "Another localization run is already in progress in this process, and runs cannot overlap.",
			("id", LocalizationRunPrivate::LocalizationLogIdentifier)
		);
		return Result;
	}
	ON_SCOPE_EXIT
	{
		bIsRunInProgress = false;
	};

	// Every relative path in a config file resolves against the project being localized, which is not
	// necessarily the project this process belongs to - in a standalone tool it never is.
	const FScopedProjectBasePath ProjectBasePath(Request.BatchRequest.ProjectRoot / Request.BatchRequest.ProjectDirectory);

	if (Request.bIsRunningDryRun)
	{
		UE_LOGF(LogLocalizationRun, Display, "Running a dry run: steps write _dryrun files beside the real ones and read them in their place, and nothing is sent to the vendor or opened in revision control.");
	}

	// Which targets exist, which is all that deciding whose config files to generate needs. Separate
	// from planning on purpose: a plugin set to generate its config automatically has none on disk, so
	// planning before generating would fail looking for a file that is about to be written.
	FBatchResult BatchResult;
	{
		const FStageTimer Timer(TEXT("Discover localization targets"));
		BatchResult = BuildLocalizationBatches(Request.BatchRequest);
	}

	if (!BatchResult.bSucceeded)
	{
		return Result;
	}

	// Connected even in a dry run. A dry run opens nothing and changes nothing, but it can still read -
	// and reading is what tells it whether a real run would have been able to check its work in.
	TSharedPtr<FLocalizationSCC> SourceControlConnection = Request.SourceControlInfo;

	// From another thread, everything the connection does on the provider goes to the game thread, for this run only.
	if (SourceControlConnection.IsValid() && !IsInGameThread())
	{
		const TSharedPtr<const FJobHostContext> HostContext = Request.HostContext;
		Private::RunOnGameThread(Request, [&SourceControlConnection, HostContext]()
		{
			SourceControlConnection->SetGameThreadDispatcher([HostContext](TFunctionRef<void()> Function)
			{
				HostContext->RunOnGameThread(Function);
			});
		});
	}
	ON_SCOPE_EXIT
	{
		if (SourceControlConnection.IsValid() && !IsInGameThread())
		{
			Private::RunOnGameThread(Request, [&SourceControlConnection]()
			{
				SourceControlConnection->SetGameThreadDispatcher(nullptr);
			});
		}
	};

	if (SourceControlConnection.IsValid())
	{
		// One the caller made is asked too: not connected, the probe would see nothing and the run fail only at the end
		if (FText SourceControlError;
			!SourceControlConnection->IsReady(SourceControlError))
		{
			UE_LOGFMT(LogLocalizationRun, Error, "The revision control connection given to the run is not available: {error}",
				("error", SourceControlError.ToString()),
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return Result;
		}
	}
	else if (Request.bEnableSourceControl)
	{
		// Always, not Commandlet: this is a program rather than a commandlet, so the provider would
		// otherwise never be initialised and every check-out would quietly do nothing.
		SourceControlConnection = MakeShared<FLocalizationSCC>(FLocalizationSCC::EInitSCC::Always);

		if (FText SourceControlError;
			!SourceControlConnection->IsReady(SourceControlError))
		{
			UE_LOGFMT(LogLocalizationRun, Error, "Revision control was requested but is not available: {error}",
				("error", SourceControlError.ToString()),
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return Result;
		}

		// Recorded once, up front. When an operation later fails without the provider saying why, the
		// first question is what it was connected to and whether it ever was - and by then the run is
		// too far along to ask.
		const ISourceControlProvider& Provider = ISourceControlModule::Get().GetProvider();
		UE_LOGF(LogLocalizationRun, Display, "Revision control is '%ls': %ls",
			*Provider.GetName().ToString(),
			*Provider.GetStatusText().ToString().Replace(TEXT("\n"), TEXT(" ")));
	}

	// Each batch's Config/Localization and Content/Localization synced to head before anything is read. Intentional,
	// same as UAT, which syncs them in a dry run too ("we still run this in a dry run"): a dry run then rehearses
	// against what revision control holds. Syncing changes nothing in revision control, only the workspace.
	if (SourceControlConnection.IsValid() && !Request.bScheduleOnly)
	{
		TArray<FString> DirectoriesToSync;
		for (const FLocalizationBatch& Batch : BatchResult.Batches)
		{
			for (const TCHAR* Folder : { TEXT("Config"), TEXT("Content") })
			{
				// A trailing slash, which the provider syncs as everything below it
				DirectoriesToSync.Add(FPaths::ConvertRelativePathToFull(Request.BatchRequest.ProjectRoot / Batch.LocalizationTargetDirectory / Folder / TEXT("Localization")) / TEXT(""));
			}
		}

		const FStageTimer Timer(TEXT("Sync localization folders"));
		// Its messages are reported below rather than by the provider, which logs each as an error
		const TSharedRef<FSync> SyncOperation = ISourceControlOperation::Create<FSync>();
		SyncOperation->SetEnableErrorLogging(false);
		bool bSynced = false;
		Private::RunOnGameThread(Request, [&DirectoriesToSync, &bSynced, &SyncOperation]()
		{
			bSynced = ISourceControlModule::Get().GetProvider().Execute(SyncOperation, DirectoriesToSync) == ECommandResult::Succeeded;
		});
		LocalizationRunPrivate::ReportFolderSync(bSynced, SyncOperation->GetResultInfo());
	}

	// Written for the run and removed afterwards - they are not the plugin's to keep. Declared here so
	// that clean-up happens however this function returns.
	FGeneratedConfigFiles GeneratedConfigFiles;

	if (!BatchResult.PluginsAdded.IsEmpty())
	{
		if (!GeneratedConfigFiles.GenerateForPlugins(
			Request.BatchRequest.ProjectRoot,
			Request.BatchRequest.ProjectDirectory,
			BatchResult.PluginsAdded,
			Request.TemplateConfigFiles))
		{
			return Result;
		}
	}

	if (Request.bPreserveGeneratedConfigFiles)
	{
		GeneratedConfigFiles.Release();
	}

	FJobPlan Plan;
	{
		const FStageTimer Timer(TEXT("Plan steps"));
		if (!BuildJobPlan(BatchResult, Request.BatchRequest.ProjectRoot, Request.RequestedStepNames, Plan))
		{
			return Result;
		}
	}

	const TArray<Private::FPlannedVendorTarget> VendorTargets = Private::CollectVendorTargets(Plan, Request.BatchRequest.ProjectRoot);

	// UAT runs every step a monolithic config declares unless -FilterMonolithicConfigSteps is given, gathers included,
	// which need an editor this run does not have. So without the option a monolithic config cannot run here as it would
	// under UAT, and the run refuses it rather than run it differently.
	if (!Request.bFilterMonolithicConfigSteps)
	{
		for (const Private::FPlannedVendorTarget& Planned : VendorTargets)
		{
			if (const FProjectStepInfo* MonolithicStep = Planned.ProjectInfo->LocalizationSteps.FindByPredicate([](const FProjectStepInfo& Step) { return Step.Name == MonolithicStepName; });
				MonolithicStep && Plan.ConfigFilePaths.Contains(FConfigCacheIni::NormalizeConfigIniPath(MonolithicStep->ConfigFilePath)))
			{
				UE_LOGFMT(LogLocalizationRun, Error, "'{target}' has a monolithic config, whose every step, gathers included, UAT runs unless asked to filter them. This run has no editor to gather with, so it needs bFilterMonolithicConfigSteps to run only the requested steps.",
					("target", Planned.Target.ProjectName),
					("id", LocalizationRunPrivate::LocalizationLogIdentifier)
				);
				return Result;
			}
		}
	}

	// Gated on targets rather than on config files: Download and Upload are driven by a target's import
	// and export settings, not by a config file of their own, so a download-only run legitimately has no
	// config files to execute and still has every file to fetch.
	if (VendorTargets.IsEmpty())
	{
		UE_LOGF(LogLocalizationRun, Warning, "Nothing to do: no localization target was found for the requested steps.");
		Result.bSucceeded = true;
		return Result;
	}

	Result.NumTargets = VendorTargets.Num();

	// Hashed before anything writes, so that afterwards the run can tell a .po file whose translations
	// changed from one an export rewrote with nothing but a new timestamp in it.
	TArray<FLocalizationBatch> Batches;
	Batches.Reserve(Plan.Batches.Num());
	for (const FPlannedBatch& PlannedBatch : Plan.Batches)
	{
		Batches.Add(PlannedBatch.Batch);
	}

	// Only the write path gets the connection. A dry run holds one for reading, but handing it to the
	// job would make every write try to check a file out - and a dry run's writes are redirected inside
	// the file layer, which is one guarantee too few to rest a promise like this on.
	const TSharedPtr<FLocalizationSCC> SourceControlInfo = Request.bIsRunningDryRun ? nullptr : SourceControlConnection;

	// A run that fails leaves what it opened open, as UAT leaves its pending changelist: this mimics UAT for now rather
	// than doing better, so whoever looks next finds the half-made change.

	// Asked before any work is done, because check-outs otherwise happen as each file is written and a run that cannot
	// open its files would find out only after producing them all. Intentional, same scope as UAT's finalize: each
	// batch's Content/Localization. Outputs a config writes elsewhere are opened as they are written.
	if (SourceControlConnection.IsValid() && !Request.bScheduleOnly)
	{
		FSourceControlProbeResult ProbeResult;
		Private::RunOnGameThread(Request, [&ProbeResult, &Batches, &Request]()
		{
			ProbeResult = ProbeOutputFiles(Batches, Request.BatchRequest.ProjectRoot);
		});

		// A file already open is someone's own change. Intentional, same result as UAT: its commandlets write such a file
		// too, as it is writable, and its own changelist never takes it in, so the edit is neither submitted nor
		// reverted. This run, which opens files in the default changelist, gets that result by never tracking them.
		if (SourceControlInfo.IsValid() && !ProbeResult.FilesOpenBeforeRun.IsEmpty())
		{
			UE_LOGF(LogLocalizationRun, Display, "%d localization file(s) were already open in this workspace, so this run leaves them out of its change, for example '%ls'.",
				ProbeResult.FilesOpenBeforeRun.Num(), *ProbeResult.FilesOpenBeforeRun[0]);
			SourceControlInfo->SetFilesNotToTrack(ProbeResult.FilesOpenBeforeRun);
		}

		for (const FString& Problem : ProbeResult.DescribeProblems())
		{
			UE_LOGF(LogLocalizationRun, Warning, "Revision control: %ls.", *Problem);
		}

		if (ProbeResult.WouldBlockCheckIn())
		{
			if (Request.bIsRunningDryRun)
			{
				// Carries on deliberately. A dry run submits nothing, so nothing it does can go wrong
				// here, and being able to run one against files an official job currently holds is most
				// of the reason to have a dry run at all.
				UE_LOGF(LogLocalizationRun, Warning, "A run that checks its work in would have stopped here. This is a dry run, so it continues; it will change nothing in revision control either way.");
			}
			else
			{
				UE_LOGFMT(LogLocalizationRun, Error, "Stopping before any work is done: revision control will not let this run check in the files it would produce. Another job may be holding them - check whether an official localization job is running against this branch.",
					("id", LocalizationRunPrivate::LocalizationLogIdentifier)
				);
				return Result;
			}
		}

		// Not as UAT, which has no probe: this run opens files in the default changelist and reverts the unchanged ones
		// itself, so without knowing which files were already open it could revert someone's own edits.
		if (ProbeResult.bStatusUnknown && !Request.bIsRunningDryRun)
		{
			UE_LOGFMT(LogLocalizationRun, Error, "Stopping before any work is done: the revision control state of the localization files could not be read, so this run cannot tell which ones are already open in this workspace.",
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return Result;
		}
	}

	// This run schedules the jobs, so the cleanup is entirely its own: once here, before anything is downloaded, and once
	// at the end, after every job. The jobs it runs clean up nothing (see where their requests are built).
	// Cleared before anything is downloaded, so this run reads nothing a previous one left behind, and kept at the end
	// unless asked, so what each step produced can be inspected
	if (Request.bIsRunningDryRun && !Request.bScheduleOnly && !Request.bDisableDryRunStartCleanup)
	{
		int32 NumFailed = 0;
		const int32 NumDeleted = DeleteDryRunFiles(Batches, Request.BatchRequest.ProjectRoot, &NumFailed);
		UE_LOGF(LogLocalizationRun, Display, "Dry run: deleted %d _dryrun file(s), could not delete %d.", NumDeleted, NumFailed);

		// One left behind would be read in place of its real file, so the run would not show what a real one does
		if (NumFailed > 0)
		{
			UE_LOGFMT(LogLocalizationRun, Error,
				"Dry run: could not delete the _dryrun files a previous run left (see the warnings above), which this run would read in place of the real files.",
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return Result;
		}
	}
	// The end of this run's cleanup (see the start), done once every job has run
	ON_SCOPE_EXIT
	{
		if (Request.bIsRunningDryRun && !Request.bScheduleOnly && Request.bEnableDryRunEndCleanup)
		{
			UE_LOGF(LogLocalizationRun, Display, "Dry run: deleted %d _dryrun file(s).", DeleteDryRunFiles(Batches, Request.BatchRequest.ProjectRoot));
		}
	};

	TUniquePtr<ILocalizationVendor> Vendor;
	if (bWillDownload || bWillUpload)
	{
		Vendor = Private::CreateVendor(Request);
		if (!Vendor)
		{
			return Result;
		}
	}

	FPortableObjectHashes InitialHashes;
	// Not when only scheduling: nothing runs, so there is nothing to finalize, and a .po merely not yet in the depot
	// would otherwise be added and submitted
	const bool bWillFinalizeSourceControl = SourceControlInfo.IsValid() && !Request.bIsRunningDryRun && !Request.bScheduleOnly;
	if (bWillFinalizeSourceControl)
	{
		const FStageTimer Timer(TEXT("Hash .po files (before)"));
		InitialHashes = HashPortableObjectFiles(Batches, Request.BatchRequest.ProjectRoot);
	}

	if (bWillDownload)
	{
		TArray<TOptional<FVendorResult>> DownloadResults;
		if (!Private::ExchangeWithVendor(Request, *Vendor, VendorTargets, /*bDownload*/true, Result, DownloadResults))
		{
			return Result;
		}

		// Before any step, so nothing is submitted: the downloaded files would no longer match what their localization
		// info files record, and a later run could skip importing them
		if (!Private::RecordVendorStep(Request, VendorTargets, DownloadResults, UE::Localization::LocInfo::StepNames::Download, SourceControlInfo))
		{
			UE_LOGFMT(LogLocalizationRun, Error, "Could not record the download in every localization info file, so the run stops before any step.",
				("id", LocalizationRunPrivate::LocalizationLogIdentifier)
			);
			return Result;
		}

		Private::SkipUnchangedImports(Request, VendorTargets, DownloadResults, SourceControlConnection.IsValid(), Plan, Result);
	}

	// After the skip, so the summary counts only the config files that run
	Result.NumConfigFiles = Plan.ConfigFilePaths.Num();

	// Import, Export, Compile and GenerateReports all run here. Skipped entirely when the requested steps are only
	// vendor exchanges, which have no config files. Targets whose steps did not all succeed are not uploaded.
	TSet<const FProjectInfo*> FailedTargets;
	if (!Plan.ConfigFilePaths.IsEmpty())
	{
		FJobRequest JobRequest;
		// The steps are filtered only when asked, as UAT forwards them only with -FilterMonolithicConfigSteps: otherwise
		// every step a config declares runs, as under UAT
		if (Request.bFilterMonolithicConfigSteps)
		{
			JobRequest.RequestedStepNames = Request.RequestedStepNames;
		}
		JobRequest.AdditionalStepArguments = Request.AdditionalStepArguments;
		JobRequest.DefaultCopyrightNotice = Request.CopyrightNotice.IsEmpty()
			? Private::ReadProjectCopyrightNotice(Request.BatchRequest.ProjectRoot / Request.BatchRequest.ProjectDirectory)
			: Request.CopyrightNotice;

		// Logged either way. An empty one is not an error - a project is allowed to have none - but it
		// silently strips a line from every file this writes, and that is worth seeing before the diff.
		if (JobRequest.DefaultCopyrightNotice.IsEmpty())
		{
			UE_LOGF(LogLocalizationRun, Warning, "No copyright notice was found for this project, so generated files will not carry one.");
		}
		else
		{
			UE_LOGF(LogLocalizationRun, Display, "Copyright notice for generated files: '%ls'.", *JobRequest.DefaultCopyrightNotice);
		}
		JobRequest.WorkspaceRevision = Request.WorkspaceRevision;
		JobRequest.bIsRunningDryRun = Request.bIsRunningDryRun;
		// With a scheduler, the cleanup is the scheduler's alone, and this run schedules the jobs: it knows every batch and
		// cleans up for all of them. A job cleaning up at its start would delete what was downloaded, and one cleaning up
		// at its end would delete what a later job reads.
		JobRequest.bDeleteDryRunFilesAtStart = false;
		JobRequest.bDeleteDryRunFilesAtEnd = false;
		JobRequest.bScheduleOnly = Request.bScheduleOnly;
		JobRequest.SourceControlInfo = SourceControlInfo;
		// The job calls the host from the thread it runs on, so off the game thread only a host that says it is safe there
		// is handed over; the job then runs without progress or cancellation rather than calling an unsafe one
		JobRequest.HostContext = (IsInGameThread() || Private::CanAskHostToCancel(Request)) ? Request.HostContext : nullptr;

		const FStageTimer Timer(TEXT("Run steps"));

		// As UAT launches its commandlets, which this mimics: one job for every target's config files, in phase order
		// across them, when consolidating (-ConsolidateConfigFiles), or one job per target otherwise. A job that fails is a
		// warning, as a commandlet that fails is to UAT: the run goes on, finalizes and submits, and only skips the upload
		// of the targets that job covered.
		auto RunJob = [&JobRequest](TArray<FString> ConfigFilePaths)
		{
			FJobRequest TargetJobRequest = JobRequest;
			TargetJobRequest.ConfigFilePaths = MoveTemp(ConfigFilePaths);
			FLocalizationJob Job(MoveTemp(TargetJobRequest));
			return Job.Run();
		};

		if (Request.bConsolidateConfigFiles)
		{
			if (!RunJob(Plan.ConfigFilePaths))
			{
				UE_LOGF(LogLocalizationRun, Warning, "The localization steps for the consolidated targets failed, so none of them will be uploaded.");
				for (const Private::FPlannedVendorTarget& Planned : VendorTargets)
				{
					FailedTargets.Add(Planned.ProjectInfo);
				}
			}
		}
		else
		{
			for (const Private::FPlannedVendorTarget& Planned : VendorTargets)
			{
				// This target's config files, as the plan holds them, so an import the run dropped stays dropped
				TArray<FString> TargetConfigFilePaths;
				for (const FString& ConfigFilePath : Planned.ProjectInfo->GetConfigFilesToRun(Request.RequestedStepNames))
				{
					if (FString NormalizedPath = FConfigCacheIni::NormalizeConfigIniPath(ConfigFilePath); Plan.ConfigFilePaths.Contains(NormalizedPath))
					{
						TargetConfigFilePaths.Add(MoveTemp(NormalizedPath));
					}
				}

				if (TargetConfigFilePaths.IsEmpty())
				{
					continue;
				}

				if (!RunJob(MoveTemp(TargetConfigFilePaths)))
				{
					UE_LOGF(LogLocalizationRun, Warning, "The localization steps for '%ls' failed, so it will not be uploaded.", *Planned.Target.ProjectName);
					FailedTargets.Add(Planned.ProjectInfo);
				}
			}
		}
	}

	// Skipped in a dry run, as UAT does, so nothing reaches the vendor: what the export wrote is in _dryrun files, which
	// are not what an upload would send
	if (Request.RequestedStepNames.Contains(TEXT("Upload")) && Request.bIsRunningDryRun && !Request.bScheduleOnly)
	{
		UE_LOGF(LogLocalizationRun, Display, "Dry run: skipping the upload, so nothing is sent to the vendor.");
	}
	else if (bWillUpload)
	{
		// Worked out again, as UAT does, because the export may have split a target into platforms it had not been. Against
		// the same root as UAT, which for a plugin is the plugin: its split platforms are not found, in either path. That
		// is a known limit to fix in both together, as fixing it changes what is uploaded.
		for (FPlannedBatch& PlannedBatch : Plan.Batches)
		{
			for (FProjectInfo& ProjectInfo : PlannedBatch.ProjectInfos)
			{
				if (ProjectInfo.bHasExportInfo)
				{
					ProjectInfo.ExportInfo.CalculateSplitPlatformNames(PlannedBatch.RootLocalizationTargetDirectory);
				}
			}
		}

		// Every target but those whose steps failed, as UAT skips them
		TArray<Private::FPlannedVendorTarget> TargetsToUpload;
		for (const Private::FPlannedVendorTarget& Planned : VendorTargets)
		{
			if (FailedTargets.Contains(Planned.ProjectInfo))
			{
				UE_LOGF(LogLocalizationRun, Warning, "Skipping upload to the localization provider for '%ls' due to an earlier failure of its steps.", *Planned.Target.ProjectName);
				continue;
			}
			TargetsToUpload.Add(Planned);
		}

		TArray<TOptional<FVendorResult>> UploadResults;
		if (!Private::ExchangeWithVendor(Request, *Vendor, TargetsToUpload, /*bDownload*/false, Result, UploadResults))
		{
			return Result;
		}

		// The upload has already happened, so a record that cannot be written is reported rather than failing the run
		Private::RecordVendorStep(Request, TargetsToUpload, UploadResults, UE::Localization::LocInfo::StepNames::Upload, SourceControlInfo);
	}

	if (bWillFinalizeSourceControl)
	{
		// Hashes every .po a second time, to compare against the set taken before the job.
		FStageTimer FinalizeTimer(TEXT("Finalize revision control"));
		FSourceControlFinalizeResult FinalizeResult;
		Private::RunOnGameThread(Request, [&FinalizeResult, &Batches, &Request, &InitialHashes, &SourceControlInfo]()
		{
			FinalizeResult = FinalizeSourceControlState(Batches, Request.BatchRequest.ProjectRoot, InitialHashes, SourceControlInfo);
		});
		FinalizeTimer.Report();

		Result.NumPortableObjectFilesChanged = FinalizeResult.FilesAdded.Num()
			+ FinalizeResult.FilesEdited.Num()
			+ FinalizeResult.FilesAlreadyOpen.Num();
		if (!FinalizeResult.bSucceeded)
		{
			return Result;
		}

		if (Request.bSubmitChanges)
		{
			FString DescriptionText = Request.ChangelistDescription.IsEmpty()
				? Private::MakeChangelistDescription(Request.WorkspaceRevision)
				: Request.ChangelistDescription;

			DescriptionText = Private::AppendGitHubExclusion(MoveTemp(DescriptionText));

			if (Request.bSkipContinuousIntegration)
			{
				DescriptionText = Private::AppendSkipContinuousIntegration(MoveTemp(DescriptionText));
			}

			const FText Description = FText::FromString(MoveTemp(DescriptionText));

			// Checks in everything opened along the way - what the steps wrote, and what the download brought back - once
			// whatever turned out unchanged is reverted, which can leave nothing to submit
			FStageTimer CheckinTimer(TEXT("Check in"));

			FText SourceControlError;
			int32 NumCheckedIn = 0;
			const bool bCheckedIn = SourceControlInfo->CheckinFiles(Description, SourceControlError, NumCheckedIn);
			CheckinTimer.Report();

			if (!bCheckedIn)
			{
				UE_LOGFMT(LogLocalizationRun, Error, "Could not check in the localization changes: {error}",
					("error", SourceControlError.ToString()),
					("id", LocalizationRunPrivate::LocalizationLogIdentifier)
				);
				return Result;
			}

			Result.bSubmitted = NumCheckedIn > 0;
			if (Result.bSubmitted)
			{
				UE_LOGF(LogLocalizationRun, Display, "Checked in %d localization file(s).", NumCheckedIn);
			}
			else
			{
				UE_LOGF(LogLocalizationRun, Display, "Nothing changed, so there is nothing to check in.");
			}
		}
		else
		{
			// As UAT, whose finalize reverts unchanged files whether it submits or not: what a step rewrote identically
			// would otherwise stay open. Only the files this run opened, never those already open before it.
			FText SourceControlError;
			if (!SourceControlInfo->RevertUnchangedFiles(SourceControlError))
			{
				UE_LOGF(LogLocalizationRun, Warning, "Could not revert the unchanged localization files, so they stay open: %ls",
					*SourceControlError.ToString());
			}
		}
	}

	Result.bSucceeded = true;

	UE_LOGF(LogLocalizationRun, Display, "Localization run finished in %.2f seconds: %d target(s), %d config file(s), %d file(s) downloaded, %d uploaded, %d .po file(s) changed, %d import(s) skipped.",
		FPlatformTime::Seconds() - StartTime,
		Result.NumTargets, Result.NumConfigFiles,
		Result.NumFilesDownloaded, Result.NumFilesUploaded, Result.NumPortableObjectFilesChanged, Result.NumImportsSkipped);

	return Result;
}


int32 DeleteDryRunFiles(const TArray<FLocalizationBatch>& Batches, const FString& ProjectRoot, int32* OutNumFailed)
{
	int32 NumDeleted = 0;
	int32 NumFailed = 0;
	for (const FLocalizationBatch& Batch : Batches)
	{
		int32 NumFailedInDirectory = 0;
		NumDeleted += UE::Localization::FileUtil::DeleteDryRunFiles(ProjectRoot / Batch.LocalizationTargetDirectory / TEXT("Content") / TEXT("Localization"), /*bRecursive*/true, &NumFailedInDirectory);
		NumFailed += NumFailedInDirectory;
	}
	if (OutNumFailed)
	{
		*OutNumFailed = NumFailed;
	}
	return NumDeleted;
}

}
