// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreSourceControlClientInfo.h"
#include "LoreSourceControlChangelist.h"
#include "LoreSourceControlModule.h"
#include "LoreSourceControlState.h"
#include "LoreSourceControlAPI.h"
#include "LoreSourceControlUtils.h"
#include "LoreSourceControlCached.h"
#include "LoreSourceControlCVars.h"
#include "ISourceControlModule.h"
#include "IDirectoryWatcher.h"
#include "DirectoryWatcherModule.h"
#include "Modules/ModuleManager.h"
#include "Async/Async.h"
#include "Algo/AnyOf.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"

static FString GetTriggerFileRootUrc(const FString& ProjectDirectory)
{
	return FPaths::Combine(ProjectDirectory, TEXT(".urc"));
}
static FString GetTriggerFileRootLore(const FString& ProjectDirectory)
{
	return FPaths::Combine(ProjectDirectory, TEXT(".lore"));
}

static TArray<FString> GetTriggerFileNames()
{
	return { TEXT("urc.trigger"), TEXT("lore.trigger") };
}

static TArray<FString> GetTriggerFilePaths(const FString& ProjectDirectory)
{
	const TArray<FString> Roots = TArray{ GetTriggerFileRootUrc(ProjectDirectory), GetTriggerFileRootLore(ProjectDirectory) };
	const TArray<FString> Names = GetTriggerFileNames();

	TArray<FString> Paths;
	Paths.Reserve(Roots.Num() * Names.Num());
	for (const FString& Root : Roots)
	{
		for (const FString& Name : Names)
		{
			Paths.Add(FPaths::Combine(Root, Name));
		}
	}
	return Paths;
}

static uint64 GetSnapshotSequenceFromSnapshotId(const FString& SnapshotId)
{
	return FLoreSourceControlModule::Get().GetGuidCache().Get(SnapshotId, 0llu);
}

FLoreSourceControlClientInfo::FLoreSourceControlClientInfo()
	: OnDirectoryChangedHandles()
	, ProjectChanges()
	, ProjectDirectory()
	, SecondsLastDirectoryChange(0)
	, bHardRefreshRequested(false)
	, bHardRefreshInFlight(false)
{
	RegisterCustomProjectsChangedDelegate();
	RegisterProjectDirectoryWatchers();
}

FLoreSourceControlClientInfo::~FLoreSourceControlClientInfo()
{
	UnregisterProjectDirectoryWatchers();
	UnregisterCustomProjectsChangedDelegate();
}

void FLoreSourceControlClientInfo::Tick()
{
	const bool bLoreEnabled = FLoreSourceControlModule::Get().GetProvider().IsEnabled();
	const bool bLoreAvailable = FLoreSourceControlModule::Get().GetProvider().IsAvailable();
	if (bLoreEnabled && bLoreAvailable && !IsEngineExitRequested() && !IsRunningCommandlet())
	{
		// Update the project directory.
		UpdateProjectDirectory(LoreSourceControlUtils::GetSourceControlProjectDir());

		// Request an update on changed files when there haven't been changes in the directory for a while.
		const bool bWaitingUntilIdle = (SecondsLastDirectoryChange > 0);
		if (bWaitingUntilIdle)
		{
			const double SecondsCurr = FPlatformTime::Seconds();
			const double TimeDelta = SecondsCurr - SecondsLastDirectoryChange;

			const bool bIdle = (TimeDelta >= 2);
			if (bIdle)
			{
				if (bHardRefreshRequested && !bHardRefreshInFlight)
				{
					UE_LOGF(LogSourceControl, Warning, "Excessive I/O encountered - hard source control status refresh requested. This can affect performance.");

					bHardRefreshInFlight = true;
					bHardRefreshRequested = false;

					TSharedRef<FUpdateStatus, ESPMode::ThreadSafe> Operation = ISourceControlOperation::Create<FUpdateStatus>();
					Operation->SetForceUpdate(true);
					Operation->SetCheckingAllFiles(true);

					// Checking all files scans every directory given, so the scope is the set of directories passed.
					const int32 Scope = LoreSourceControlCVars::CVarLoreRevisionControlOverflowRescanScope.GetValueOnGameThread();
					TArray<FString> Filenames;
					if (Scope >= 2 && OverflowedDirectories.Num() > 0)
					{
						Filenames = OverflowedDirectories.Array();
					}
					else if (Scope >= 1)
					{
						Filenames = LoreSourceControlUtils::GetSourceControlLocations();
					}
					else
					{
						Filenames = LoreSourceControlUtils::GetSourceControlRepositories();
					}
					OverflowedDirectories.Reset();

					UE_LOGF(LogSourceControl, Log, "Hard refresh scans %d director%ls (Lore.OverflowRescan.Scope=%d).", Filenames.Num(), Filenames.Num() == 1 ? TEXT("y") : TEXT("ies"), Scope);

					FLoreSourceControlModule::Get().GetProvider().Execute(Operation, Filenames, EConcurrency::Asynchronous,
						FSourceControlOperationComplete::CreateLambda(
							[this](const FSourceControlOperationRef&, ECommandResult::Type)
							{
								bHardRefreshInFlight = false;
							}
						)
					);
				}

				TArray<FString> FilesToUpdate;
				TArray<FString> FilesToResolve;

				FilesToUpdate.Reserve(ProjectChanges.Num());
				FilesToResolve.Reserve(ProjectChanges.Num());

				if (ProjectChanges.Num() > 0)
				{
					TArray<FSourceControlStateRef> States;
					FLoreSourceControlModule::Get().GetProvider().GetState(ProjectChanges.Array(), States, EStateCacheUsage::Use);

					for (const FSourceControlStateRef& State : States)
					{
						FLoreSourceControlStateRef LoreState = StaticCastSharedRef<FLoreSourceControlState>(State);

						if (LoreState->IsConflicted() && LoreState->bMergeable)
						{
							FilesToResolve.Add(State->GetFilename());
						}
						else
						{
							FilesToUpdate.Add(State->GetFilename());
						}
					}
				}

				if (FilesToUpdate.Num() > 0)
				{
					TSharedRef<FUpdateStatus, ESPMode::ThreadSafe> Operation = ISourceControlOperation::Create<FUpdateStatus>();
					Operation->SetForceUpdate(true);
					Operation->SetUpdateModifiedState(true);

					FLoreSourceControlModule::Get().GetProvider().Execute(Operation, FilesToUpdate, EConcurrency::Asynchronous);
				}

				if (FilesToResolve.Num() > 0)
				{
					TSharedRef<FResolve, ESPMode::ThreadSafe> Operation = ISourceControlOperation::Create<FResolve>();

					FLoreSourceControlModule::Get().GetProvider().Execute(Operation, FilesToResolve, EConcurrency::Asynchronous);
				}

				ProjectChanges.Empty();
				SecondsLastDirectoryChange = 0;
			}
		}
	}
}

void FLoreSourceControlClientInfo::Reset()
{
	UpdateProjectDirectory(FString());
}

void FLoreSourceControlClientInfo::UpdateProjectDirectory(const FString& NewProjectDirectory)
{
	if (NewProjectDirectory != ProjectDirectory)
	{
		// The project directory changed.
		// Reset.

		UnregisterProjectDirectoryWatchers();

		ProjectDirectory = NewProjectDirectory;

		RegisterProjectDirectoryWatchers();

		SecondsLastDirectoryChange = 0;
		bHardRefreshRequested = false;
		bHardRefreshInFlight = false;
		OverflowedDirectories.Empty();
		ProjectChanges.Empty();
	}
}

void FLoreSourceControlClientInfo::RegisterCustomProjectsChangedDelegate()
{
	OnCustomProjectsChangedDelegateHandle = ISourceControlModule::Get().OnCustomProjectsChanged().AddRaw(this, &FLoreSourceControlClientInfo::OnCustomProjectsChanged);
}

void FLoreSourceControlClientInfo::UnregisterCustomProjectsChangedDelegate()
{
	if (ISourceControlModule* SourceControl = ISourceControlModule::GetPtr())
	{
		SourceControl->OnCustomProjectsChanged().Remove(OnCustomProjectsChangedDelegateHandle);
	}
	OnCustomProjectsChangedDelegateHandle.Reset();
}

void FLoreSourceControlClientInfo::OnCustomProjectsChanged()
{
	UnregisterProjectDirectoryWatchers();
	RegisterProjectDirectoryWatchers();
}

void FLoreSourceControlClientInfo::RegisterProjectDirectoryWatchers()
{
	if (ProjectDirectory != FString())
	{
		const TArray<FString> Locations = LoreSourceControlUtils::GetSourceControlLocations();
		for (const FString& Location : Locations)
		{
			if (IFileManager::Get().DirectoryExists(*Location))
			{
				RegisterProjectDirectoryWatcher(Location);
			}
		}

		const TArray<FString> TriggerFilePaths = GetTriggerFilePaths(ProjectDirectory);
		for (const FString& TriggerFilePath : TriggerFilePaths)
		{
			FPlatformFileManager::Get().GetPlatformFile().DeleteFile(*TriggerFilePath);
		}
	}
}

void FLoreSourceControlClientInfo::RegisterProjectDirectoryWatcher(const FString& InDirectory)
{
	const FString UrcDirectory = FPaths::Combine(InDirectory, TEXT(".urc"));
	const FString LoreDirectory = FPaths::Combine(InDirectory, TEXT(".lore"));
	if (FPaths::DirectoryExists(UrcDirectory) || FPaths::DirectoryExists(LoreDirectory))
	{
		RegisterProjectDirectoryWatcherExcludingLore(InDirectory);
	}
	else
	{
		RegisterProjectDirectoryWatcherHierarchical(InDirectory);
	}
}

void FLoreSourceControlClientInfo::RegisterProjectDirectoryWatcherHierarchical(const FString& InDirectory)
{
	if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
	{
		FDelegateHandle OnDirectoryChangedHandle;
		DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(
			InDirectory,
			IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FLoreSourceControlClientInfo::OnProjectSubFolderChanged),
			OnDirectoryChangedHandle, 0);
		OnDirectoryChangedHandles.Add(InDirectory, OnDirectoryChangedHandle);
	}
}

void FLoreSourceControlClientInfo::RegisterProjectDirectoryWatcherExcludingLore(const FString& InDirectory)
{
	if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
	{
		// Monitor root folder for directory changes only.
		FDelegateHandle OnRootChangedHandle;
		DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(
			InDirectory,
			IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FLoreSourceControlClientInfo::OnProjectRootChanged),
			OnRootChangedHandle, IDirectoryWatcher::IgnoreChangesInSubtree | IDirectoryWatcher::IncludeDirectoryChanges);
		OnDirectoryChangedHandles.Add(InDirectory, OnRootChangedHandle);

		// Monitor subfolders.
		IFileManager::Get().IterateDirectory(*InDirectory,
			[this, InDirectory, DirectoryWatcher](const TCHAR* Pathname, bool bIsDirectory) -> bool
			{
				if (bIsDirectory)
				{
					FString Directory(Pathname);
					FPaths::NormalizeDirectoryName(Directory);

					FString TriggerRootUrc = GetTriggerFileRootUrc(InDirectory);
					FPaths::NormalizeDirectoryName(TriggerRootUrc);

					FString TriggerRootLore = GetTriggerFileRootLore(InDirectory);
					FPaths::NormalizeDirectoryName(TriggerRootLore);

					uint32 Flags = 0;
					if (Directory == TriggerRootUrc || Directory == TriggerRootLore)
					{
						// Do not monitor the '/.urc' or '/.lore' folder recursively - it overflows the watcher's buffer.
						Flags = IDirectoryWatcher::IgnoreChangesInSubtree;
					};

					FDelegateHandle OnSubFolderChangedHandle;
					DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(
						Directory,
						IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FLoreSourceControlClientInfo::OnProjectSubFolderChanged),
						OnSubFolderChangedHandle, Flags);
					OnDirectoryChangedHandles.Add(Directory, OnSubFolderChangedHandle);
				}

				return true; // Iterate to next file.
			}
		);
	}
}

void FLoreSourceControlClientInfo::UnregisterProjectDirectoryWatchers()
{
	if (OnDirectoryChangedHandles.Num() > 0)
	{
		if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
		{
			for (const TPair<FString, FDelegateHandle>& Entry : OnDirectoryChangedHandles)
			{
				DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Entry.Key, Entry.Value);
			}
			OnDirectoryChangedHandles.Empty();
		}
	}
}

void FLoreSourceControlClientInfo::OnProjectRootChanged(const TArray<FFileChangeData>& InChanges)
{
	TArray<FFileChangeData> FileChanges;

	if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
	{
		FString TriggerRootUrc = GetTriggerFileRootUrc(ProjectDirectory);
		FPaths::NormalizeDirectoryName(TriggerRootUrc);

		FString TriggerRootLore = GetTriggerFileRootLore(ProjectDirectory);
		FPaths::NormalizeDirectoryName(TriggerRootLore);

		for (const FFileChangeData& Change : InChanges)
		{
			if (Change.Action == FFileChangeData::FCA_RescanRequired)
			{
				// The root watcher lost events: folders may have been added without a watcher, and files directly in the root changed.
				IFileManager::Get().IterateDirectory(*Change.Filename,
					[this, &TriggerRootUrc, &TriggerRootLore, DirectoryWatcher](const TCHAR* Pathname, bool bIsDirectory) -> bool
					{
						FString Directory(Pathname);
						FPaths::NormalizeDirectoryName(Directory);
						if (bIsDirectory && !OnDirectoryChangedHandles.Contains(Directory))
						{
							const uint32 Flags = (Directory == TriggerRootUrc || Directory == TriggerRootLore) ? IDirectoryWatcher::IgnoreChangesInSubtree : 0;
							FDelegateHandle OnSubFolderChangedHandle;
							DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(
								Directory,
								IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FLoreSourceControlClientInfo::OnProjectSubFolderChanged),
								OnSubFolderChangedHandle, Flags);
							OnDirectoryChangedHandles.Add(Directory, OnSubFolderChangedHandle);
						}
						return true;
					}
				);
				FileChanges.Emplace(Change);
				continue;
			}

			FString Directory = Change.Filename;
			FPaths::NormalizeDirectoryName(Directory);

			const bool bExistsOnDisk = FPaths::DirectoryExists(Directory);
			const bool bExistsInMap = OnDirectoryChangedHandles.Contains(Directory);

			if (bExistsOnDisk && !bExistsInMap)
			{
				// Directory added in project root.
				uint32 Flags = 0;
				if (Directory == TriggerRootUrc || Directory == TriggerRootLore)
				{
					// Do not monitor the '/.urc' or '/.lore' folder recursively - it overflows the watcher's buffer.
					Flags = IDirectoryWatcher::IgnoreChangesInSubtree;
				};

				FDelegateHandle OnSubFolderChangedHandle;
				DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(
					Directory,
					IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FLoreSourceControlClientInfo::OnProjectSubFolderChanged),
					OnSubFolderChangedHandle, Flags);
				OnDirectoryChangedHandles.Add(Directory, OnSubFolderChangedHandle);
			}
			else if (!bExistsOnDisk && bExistsInMap)
			{
				if (FDelegateHandle* Handle = OnDirectoryChangedHandles.Find(Directory))
				{
					// Directory removed from project root.
					DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Directory, *Handle);
					OnDirectoryChangedHandles.Remove(Directory);
				}
			}
			else if (!bExistsOnDisk && !bExistsInMap)
			{
				FileChanges.Emplace(Change);
			}
		}
	}

	if (FileChanges.Num() > 0)
	{
		OnProjectSubFolderChanged(InChanges);
	}
}

void FLoreSourceControlClientInfo::OnProjectSubFolderChanged(const TArray<FFileChangeData>& InChanges)
{
	const TArray<FString> TriggerFileNames = GetTriggerFileNames();

	TArray<FString> Filenames;
	Filenames.Reserve(InChanges.Num());

	bool bIsTriggerChange = false;
	bool bIsRelevantChange = false;
	bool bIsOverflowChange = false;
	for (const FFileChangeData& Change : InChanges)
	{
		if (Change.Action != FFileChangeData::FCA_RescanRequired)
		{
			const bool bIsLikelyFolder = FPaths::GetExtension(Change.Filename, false).IsEmpty();
			const bool bIsInsideDataFolder =
				Change.Filename.Contains(TEXT("/.urc/")) || Change.Filename.EndsWith(TEXT("/.urc")) ||
				Change.Filename.Contains(TEXT("/.lore/")) || Change.Filename.EndsWith(TEXT("/.lore"));
			const bool bIsConflictDataFile =
				Change.Filename.EndsWith(TEXT("~theirs")) || Change.Filename.EndsWith(TEXT("~mine")) || Change.Filename.EndsWith(TEXT("~base"));
			if (!bIsLikelyFolder && !bIsInsideDataFolder && !bIsConflictDataFile)
			{
				if (FPaths::IsRelative(Change.Filename))
				{
					Filenames.Add(FPaths::ConvertRelativePathToFull(Change.Filename));
				}
				else
				{
					Filenames.Add(Change.Filename);
				}
				bIsRelevantChange = true;
			}

			const bool bIsTrigger = Algo::AnyOf(TriggerFileNames, [&Change](const FString& TriggerFileName) { return Change.Filename.EndsWith(TriggerFileName); });
			if (bIsTrigger && bIsInsideDataFolder)
			{
				bIsTriggerChange = true;
			}
		}
		else
		{
			bIsTriggerChange = true;

			// The watcher reports the overflow against the directory it watches; that's what the hard refresh has to scan.
			// An empty name arrives as the process's base directory (FFileChangeData standardizes it), so a directory outside
			// every source control location falls back to scanning all of them.
			FString OverflowedDirectory = FPaths::ConvertRelativePathToFull(Change.Filename);
			FPaths::NormalizeDirectoryName(OverflowedDirectory);

			// Lore's own data folder holds no files to report; only its trigger file needs checking.
			const bool bIsDataFolder =
				OverflowedDirectory.EndsWith(TEXT("/.urc")) || OverflowedDirectory.Contains(TEXT("/.urc/")) ||
				OverflowedDirectory.EndsWith(TEXT("/.lore")) || OverflowedDirectory.Contains(TEXT("/.lore/"));
			if (!bIsDataFolder)
			{
				const TArray<FString> Locations = LoreSourceControlUtils::GetSourceControlLocations();
				const bool bIsInLocation = Algo::AnyOf(Locations, [&OverflowedDirectory](const FString& Location) { return FPathViews::IsParentPathOf(Location, OverflowedDirectory); });
				if (bIsInLocation)
				{
					OverflowedDirectories.Add(MoveTemp(OverflowedDirectory));
				}
				else
				{
					OverflowedDirectories.Append(Locations);
				}
				bIsOverflowChange = true;
			}
		}
	}

	if (bIsOverflowChange || bIsRelevantChange)
	{
		// Keep track of the time of the last change so we can trigger scc operations when I/O has stopped.
		SecondsLastDirectoryChange = FPlatformTime::Seconds();
	}
	if (bIsOverflowChange)
	{
		// Requires a scan of the overflowed directories.
		bHardRefreshRequested = true;
	}

	if (bIsTriggerChange)
	{
		// If a change to the trigger file is detected, do the following:
		// - Safety check on file size since it's user input.
		// - Read string from trigger file.
		// - Attempt to delete trigger file
		// - Upon success, the command can be executed.
		// - Upon failure, the command was executed by another editor instance.

		const TArray<FString> TriggerFilePaths = GetTriggerFilePaths(ProjectDirectory);
		for (const FString& TriggerFilePath : TriggerFilePaths)
		{
			const int64 FileSize = FPlatformFileManager::Get().GetPlatformFile().FileSize(*TriggerFilePath);
			if (FileSize > 0 && FileSize <= 32 * 1024)
			{
				FString Command;
				if (FFileHelper::LoadFileToString(Command, *TriggerFilePath))
				{
					if (FPlatformFileManager::Get().GetPlatformFile().DeleteFile(*TriggerFilePath))
					{
						FLoreSourceControlModule::Get().Exec(*Command.TrimStartAndEnd());
					}
				}
			}
		}
	}

	if (bIsRelevantChange)
	{
		for (const FString& Filename : Filenames)
		{
			ProjectChanges.Add(Filename);
		}

		FLoreSourceControlModule::Get().GetProvider().UpdateSavesCache(Filenames, TArray<FString>());
	}
}