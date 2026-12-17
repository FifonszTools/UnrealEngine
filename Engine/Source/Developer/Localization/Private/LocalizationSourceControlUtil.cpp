// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LocalizationSourceControlUtil.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "Logging/StructuredLog.h"
#include "Misc/Paths.h"
#include "SourceControlHelpers.h"
#include "SourceControlOperations.h"

DEFINE_LOG_CATEGORY_STATIC(LogLocalizationSourceControl, Log, All);
namespace LocalizationSourceControlUtil
{
	static constexpr int32 LocalizationLogIdentifier = 304;
}

#define LOCTEXT_NAMESPACE "LocalizationSourceControl"

FLocalizationSCC::FLocalizationSCC(const EInitSCC InitSCC)
{
	checkf(IsInGameThread(), TEXT("FLocalizationSCC must be created on the game-thread"));

	if (InitSCC == EInitSCC::Always || (InitSCC == EInitSCC::Commandlet && IsRunningCommandlet()))
	{
		ISourceControlModule::Get().GetProvider().Init();
		bDidInitSCC = true;
	}
}

FLocalizationSCC::~FLocalizationSCC()
{
	checkf(IsInGameThread(), TEXT("FLocalizationSCC must be destroyed on the game-thread"));

	if (CheckedOutFiles.Num() > 0)
	{
		UE_LOGF(LogLocalizationSourceControl, Log, "Revision Control wrapper shutting down with checked out files.");
	}

	if (bDidInitSCC)
	{
		ISourceControlModule::Get().GetProvider().Close();
	}
}

void FLocalizationSCC::SetGameThreadDispatcher(TFunction<void(TFunctionRef<void()>)> InDispatcher)
{
	checkf(IsInGameThread(), TEXT("FLocalizationSCC::SetGameThreadDispatcher must be called on the game-thread"));
	GameThreadDispatcher = MoveTemp(InDispatcher);
}

bool FLocalizationSCC::ShouldDispatchToGameThread() const
{
	return GameThreadDispatcher && !IsInGameThread();
}

TSharedPtr<FLocalizationSCC> FLocalizationSCC::CreateIfSCCEnabled(const EInitSCC InitSCC)
{
	checkf(IsInGameThread(), TEXT("FLocalizationSCC::CreateIfSCCEnabled must be called on the game-thread"));

	if (ISourceControlModule::Get().IsEnabled())
	{
		return MakeShared<FLocalizationSCC>(InitSCC);
	}
	
	return nullptr;
}

void FLocalizationSCC::BeginParallelTasks()
{
	++ParallelTasksCount;
}

bool FLocalizationSCC::EndParallelTasks(FText& OutError)
{
	const uint16 PrevParallelTasksCount = ParallelTasksCount--;
	checkf(PrevParallelTasksCount > 0, TEXT("FLocalizationSCC::EndParallelTasks was called while no parallel tasks are running"));
	if (PrevParallelTasksCount > 1)
	{
		return true;
	}

	// Closing the final block is what reaches the provider. Reopened so the game thread closes it, once, in this same call.
	if (ShouldDispatchToGameThread())
	{
		++ParallelTasksCount;
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &OutError]() { bResult = EndParallelTasks(OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::EndParallelTasks must be called on the game-thread when closing the final block"));

	if (DeferredCheckedOutFiles.IsEmpty())
	{
		return true;
	}

	TArray<FString> DeferredCheckedOutFilesArray = DeferredCheckedOutFiles.Array();
	DeferredCheckedOutFiles.Reset();

	if (!IsReady(OutError))
	{
		return false;
	}

	// Try and apply the deferred check-out requests
	if (!USourceControlHelpers::CheckOutOrAddFiles(DeferredCheckedOutFilesArray))
	{
		ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

		// Figure out which files failed to check-out or add
		if (TArray<FSourceControlStateRef> SourceControlStates;
			SourceControlProvider.GetState(DeferredCheckedOutFilesArray, SourceControlStates, EStateCacheUsage::ForceUpdate) == ECommandResult::Succeeded)
		{
			check(DeferredCheckedOutFilesArray.Num() == SourceControlStates.Num());

			TArray<FString> FilesToForceSync;
			for (int32 Index = 0; Index < DeferredCheckedOutFilesArray.Num(); ++Index)
			{
				FString& DeferredCheckedOutFile = DeferredCheckedOutFilesArray[Index];
				const FSourceControlStateRef& SourceControlState = SourceControlStates[Index];

				if (SourceControlState->IsCheckedOut() || SourceControlState->IsAdded())
				{
					CheckedOutFiles.Add(MoveTemp(DeferredCheckedOutFile));
				}
				else
				{
					FilesToForceSync.Add(MoveTemp(DeferredCheckedOutFile));
				}
			}

			if (FilesToForceSync.Num() > 0)
			{
				// Failed the deferred check-out, so try and restore the on-disk file to the source controlled state
				TSharedRef<FSync> ForceSyncOperation = ISourceControlOperation::Create<FSync>();
				ForceSyncOperation->SetForce(true);
				ForceSyncOperation->SetLastSyncedFlag(true);

				SourceControlProvider.Execute(ForceSyncOperation, FilesToForceSync);
			}

			OutError = FText::Format(LOCTEXT("EndParallelTasksFailed.WithFiles", "FLocalizationSCC::EndParallelTasks failed to check-out or add: {0}"), FText::FromString(FString::Join(FilesToForceSync, TEXT(", "))));
		}
		else
		{
			OutError = LOCTEXT("EndParallelTasksFailed.Generic", "FLocalizationSCC::EndParallelTasksFailed failed to check-out or add some files, but querying the file states also failed");
		}
		return false;
	}
	else
	{
		for (FString& DeferredCheckedOutFile : DeferredCheckedOutFilesArray)
		{
			CheckedOutFiles.Add(MoveTemp(DeferredCheckedOutFile));
		}
	}

	return true;
}

bool FLocalizationSCC::CheckOutFile(const FString& InFile, FText& OutError)
{
	if (InFile.IsEmpty())
	{
		OutError = LOCTEXT("InvalidFileSpecified", "Could not checkout file at invalid path.");
		return false;
	}

	if (InFile.StartsWith(TEXT("\\\\")))
	{
		// We can't check out a UNC path, but don't say we failed
		return true;
	}

	FString AbsoluteFilename = FPaths::ConvertRelativePathToFull(InFile);

	// Already open, and someone else's: it stays out of what this wrapper submits or reverts
	{
		UE::TScopeLock _(FilesMutex);
		if (FilesNotToTrack.Contains(AbsoluteFilename))
		{
			return true;
		}
	}

	if (ParallelTasksCount > 0)
	{
		UE::TScopeLock _(FilesMutex);

		if (CheckedOutFiles.Contains(AbsoluteFilename) || DeferredCheckedOutFiles.Contains(AbsoluteFilename))
		{
			return true;
		}

		// Make the file writable on-disk and add it to the deferred set
		if (IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
			PlatformFile.IsReadOnly(*AbsoluteFilename))
		{
			if (PlatformFile.SetReadOnly(*AbsoluteFilename, false))
			{
				DeferredCheckedOutFiles.Add(MoveTemp(AbsoluteFilename));
			}
			else
			{
				OutError = FText::Format(LOCTEXT("FailedToCheckOutFile", "Failed to make file writable '{0}'."), FText::FromString(AbsoluteFilename));
				return false;
			}
		}
		else
		{
			DeferredCheckedOutFiles.Add(MoveTemp(AbsoluteFilename));
		}

		return true;
	}

	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &AbsoluteFilename, &OutError]() { bResult = CheckOutFile(AbsoluteFilename, OutError); });
		return bResult;
	}

	if (!IsReady(OutError))
	{
		return false;
	}

	if (CheckedOutFiles.Contains(AbsoluteFilename))
	{
		return true;
	}

	if (!USourceControlHelpers::CheckOutOrAddFile(AbsoluteFilename))
	{
		OutError = USourceControlHelpers::LastErrorMsg();
		return false;
	}

	// Make sure the file is actually writable, as adding a read-only file to source control may leave it read-only
	if (IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		PlatformFile.IsReadOnly(*AbsoluteFilename))
	{
		PlatformFile.SetReadOnly(*AbsoluteFilename, false);
	}

	CheckedOutFiles.Add(MoveTemp(AbsoluteFilename));

	return true;
}

int32 FLocalizationSCC::GetNumCheckedOutFiles() const
{
	UE::TScopeLock _(FilesMutex);
	return CheckedOutFiles.Num();
}

bool FLocalizationSCC::IsTrackedFile(const FString& InFile) const
{
	const FString AbsoluteFilename = FPaths::ConvertRelativePathToFull(InFile);

	UE::TScopeLock _(FilesMutex);
	return CheckedOutFiles.Contains(AbsoluteFilename) || DeferredCheckedOutFiles.Contains(AbsoluteFilename);
}

void FLocalizationSCC::TrackCheckedOutFiles(const TArray<FString>& InFiles)
{
	UE::TScopeLock _(FilesMutex);

	// Into the same set CheckOutFile fills, and made absolute for the same reason it makes them
	// absolute: CheckinFiles matches these against what the provider reports, which is never relative.
	CheckedOutFiles.Reserve(CheckedOutFiles.Num() + InFiles.Num());
	for (const FString& File : InFiles)
	{
		if (FString AbsoluteFilename = FPaths::ConvertRelativePathToFull(File); !FilesNotToTrack.Contains(AbsoluteFilename))
		{
			CheckedOutFiles.Add(MoveTemp(AbsoluteFilename));
		}
	}
}

void FLocalizationSCC::SetFilesNotToTrack(const TArray<FString>& InFiles)
{
	UE::TScopeLock _(FilesMutex);

	FilesNotToTrack.Reset();
	for (const FString& File : InFiles)
	{
		FString AbsoluteFilename = FPaths::ConvertRelativePathToFull(File);
		CheckedOutFiles.Remove(AbsoluteFilename);
		DeferredCheckedOutFiles.Remove(AbsoluteFilename);
		FilesNotToTrack.Add(MoveTemp(AbsoluteFilename));
	}
}

bool FLocalizationSCC::CheckinFiles(const FText& InChangeDescription, FText& OutError)
{
	int32 NumCheckedIn = 0;
	return CheckinFiles(InChangeDescription, OutError, NumCheckedIn);
}

bool FLocalizationSCC::CheckinFiles(const FText& InChangeDescription, FText& OutError, int32& OutNumCheckedIn)
{
	OutNumCheckedIn = 0;

	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &InChangeDescription, &OutError, &OutNumCheckedIn]() { bResult = CheckinFiles(InChangeDescription,
			OutError, OutNumCheckedIn); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::CheckinFiles must be called on the game-thread"));
	checkf(ParallelTasksCount == 0, TEXT("FLocalizationSCC::CheckinFiles was called while parallel tasks are running"));

	if (CheckedOutFiles.IsEmpty())
	{
		return true;
	}

	if (!IsReady(OutError))
	{
		return false;
	}

	ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

	RevertUnchangedTrackedFiles();

	if (CheckedOutFiles.Num() > 0)
	{
		TSharedRef<FCheckIn> CheckInOperation = ISourceControlOperation::Create<FCheckIn>();
		CheckInOperation->SetDescription(InChangeDescription);
		if (!SourceControlProvider.Execute(CheckInOperation, CheckedOutFiles.Array()))
		{
			OutError = LOCTEXT("FailedToCheckInFiles", "The checked out localization files could not be checked in.");
			return false;
		}
		// Intentional: the count of files handed to the check-in, which is what was submitted for a provider that opens
		// files (Perforce, the one localization runs use). For Git, which does not, it is every tracked file given: an
		// upper bound, only used to tell "something" from "nothing", never as an exact count.
		OutNumCheckedIn = CheckedOutFiles.Num();
		CheckedOutFiles.Reset();
	}

	return true;
}

bool FLocalizationSCC::RevertUnchangedFiles(FText& OutError)
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &OutError]() { bResult = RevertUnchangedFiles(OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::RevertUnchangedFiles must be called on the game-thread"));
	checkf(ParallelTasksCount == 0, TEXT("FLocalizationSCC::RevertUnchangedFiles was called while parallel tasks are running"));

	if (CheckedOutFiles.IsEmpty())
	{
		return true;
	}

	if (!IsReady(OutError))
	{
		return false;
	}

	RevertUnchangedTrackedFiles();
	return true;
}

void FLocalizationSCC::RevertUnchangedTrackedFiles()
{
	ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

	TArray<FString> CheckedOutFilesArray = CheckedOutFiles.Array();
	USourceControlHelpers::RevertUnchangedFiles(SourceControlProvider, CheckedOutFilesArray);

	// Update CheckedOutFiles with the files that are still actually checked-out or added
	if (TArray<FSourceControlStateRef> SourceControlStates;
		SourceControlProvider.GetState(CheckedOutFilesArray, SourceControlStates, EStateCacheUsage::ForceUpdate) == ECommandResult::Succeeded)
	{
		check(CheckedOutFilesArray.Num() == SourceControlStates.Num());

		CheckedOutFiles.Reset();
		for (int32 Index = 0; Index < CheckedOutFilesArray.Num(); ++Index)
		{
			FString& CheckedOutFile = CheckedOutFilesArray[Index];
			const FSourceControlStateRef& SourceControlState = SourceControlStates[Index];

			if (SourceControlState->IsCheckedOut() || SourceControlState->IsAdded())
			{
				CheckedOutFiles.Add(MoveTemp(CheckedOutFile));
			}
		}
	}
}

bool FLocalizationSCC::CleanUp(FText& OutError)
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &OutError]() { bResult = CleanUp(OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::CleanUp must be called on the game-thread"));
	checkf(ParallelTasksCount == 0, TEXT("FLocalizationSCC::CleanUp was called while parallel tasks are running"));

	if (CheckedOutFiles.IsEmpty())
	{
		return true;
	}

	if (!IsReady(OutError))
	{
		return false;
	}

	TArray<FString> CheckedOutFilesArray = CheckedOutFiles.Array();
	CheckedOutFiles.Reset();

	// Try and revert everything
	if (!USourceControlHelpers::RevertFiles(CheckedOutFilesArray))
	{
		ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

		// Update CheckedOutFiles with the files that are still actually checked-out or added
		if (TArray<FSourceControlStateRef> SourceControlStates;
			SourceControlProvider.GetState(CheckedOutFilesArray, SourceControlStates, EStateCacheUsage::ForceUpdate) == ECommandResult::Succeeded)
		{
			check(CheckedOutFilesArray.Num() == SourceControlStates.Num());

			for (int32 Index = 0; Index < CheckedOutFilesArray.Num(); ++Index)
			{
				FString& CheckedOutFile = CheckedOutFilesArray[Index];
				const FSourceControlStateRef& SourceControlState = SourceControlStates[Index];

				if (SourceControlState->IsCheckedOut() || SourceControlState->IsAdded())
				{
					CheckedOutFiles.Add(MoveTemp(CheckedOutFile));
				}
			}

			OutError = FText::Format(LOCTEXT("CleanUpFailed.WithFiles", "FLocalizationSCC::CleanUp failed to revert: {0}"), FText::FromString(FString::Join(CheckedOutFiles, TEXT(", "))));
		}
		else
		{
			OutError = LOCTEXT("CleanUpFailed.Generic", "FLocalizationSCC::CleanUp failed to revert some files, but querying the file states also failed");
		}
		return false;
	}

	return true;
}

bool FLocalizationSCC::IsReady(FText& OutError) const
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &OutError]() { bResult = IsReady(OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::IsReady must be called on the game-thread"));
	checkf(ParallelTasksCount == 0, TEXT("FLocalizationSCC::IsReady was called while parallel tasks are running"));

	if (!ISourceControlModule::Get().IsEnabled())
	{
		OutError = LOCTEXT("SourceControlNotEnabled", "Revision control is not enabled.");
		return false;
	}

	if (!ISourceControlModule::Get().GetProvider().IsAvailable())
	{
		OutError = LOCTEXT("SourceControlNotAvailable", "Revision control server is currently not available.");
		return false;
	}

	return true;
}

bool FLocalizationSCC::IsRevisionNewer(const FString& InRevision, const FString& InOtherRevision, bool& bOutIsNewer, FText& OutError) const
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &InRevision, &InOtherRevision, &bOutIsNewer, &OutError]() { bResult = IsRevisionNewer(InRevision,
			InOtherRevision, bOutIsNewer, OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::IsRevisionNewer must be called on the game-thread"));

	bOutIsNewer = false;

	if (!IsReady(OutError))
	{
		return false;
	}

	ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

	TSharedRef<FCompareRevisions> CompareRevisionsOperation = ISourceControlOperation::Create<FCompareRevisions>();
	CompareRevisionsOperation->SetRevisions(InRevision, InOtherRevision);
	if (SourceControlProvider.Execute(CompareRevisionsOperation) != ECommandResult::Succeeded)
	{
		const TArray<FText>& ErrorMessages = CompareRevisionsOperation->GetResultInfo().ErrorMessages;
		OutError = ErrorMessages.Num() > 0
			? ErrorMessages.Last()
			: FText::Format(LOCTEXT("CompareRevisionsFailed", "Failed to compare revisions '{0}' and '{1}' with revision control provider '{2}'."), FText::FromString(InRevision), FText::FromString(InOtherRevision), FText::FromName(SourceControlProvider.GetName()));
		return false;
	}

	bOutIsNewer = CompareRevisionsOperation->GetOrder() == FCompareRevisions::EOrder::Newer;
	return true;
}

bool FLocalizationSCC::GetChangedFiles(const FString& InBaseRevision, const FString& InTargetRevision, const TArray<FString>& InFiles, TArray<FGetChangedFiles::FChangedFile>& OutChangedFiles, FText& OutError) const
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &InBaseRevision, &InTargetRevision, &InFiles, &OutChangedFiles,
			&OutError]() { bResult = GetChangedFiles(InBaseRevision, InTargetRevision, InFiles, OutChangedFiles, OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::GetChangedFiles must be called on the game-thread"));

	OutChangedFiles.Reset();

	if (!IsReady(OutError))
	{
		return false;
	}

	ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

	TSharedRef<FGetChangedFiles> GetChangedFilesOperation = ISourceControlOperation::Create<FGetChangedFiles>();
	GetChangedFilesOperation->SetRevisions(InBaseRevision, InTargetRevision);
	if (SourceControlProvider.Execute(GetChangedFilesOperation, InFiles) != ECommandResult::Succeeded)
	{
		const TArray<FText>& ErrorMessages = GetChangedFilesOperation->GetResultInfo().ErrorMessages;
		OutError = ErrorMessages.Num() > 0
			? ErrorMessages.Last()
			: FText::Format(LOCTEXT("GetChangedFilesFailed", "Failed to list the files changed from revision '{0}' to revision '{1}' with revision control provider '{2}'."), FText::FromString(InBaseRevision), FText::FromString(InTargetRevision), FText::FromName(SourceControlProvider.GetName()));
		return false;
	}

	OutChangedFiles = GetChangedFilesOperation->GetChangedFiles();
	return true;
}

bool FLocalizationSCC::RevertFile(const FString& InFile, FText& OutError)
{
	if (ShouldDispatchToGameThread())
	{
		bool bResult = false;
		GameThreadDispatcher([this, &bResult, &InFile, &OutError]() { bResult = RevertFile(InFile, OutError); });
		return bResult;
	}

	checkf(IsInGameThread(), TEXT("FLocalizationSCC::RevertFile must be called on the game-thread"));
	checkf(ParallelTasksCount == 0, TEXT("FLocalizationSCC::RevertFile was called while parallel tasks are running"));

	if (InFile.IsEmpty() || InFile.StartsWith(TEXT("\\\\")))
	{
		OutError = LOCTEXT("CouldNotRevertFile", "Could not revert file.");
		return false;
	}

	if (!IsReady(OutError))
	{
		return false;
	}

	FString AbsoluteFilename = FPaths::ConvertRelativePathToFull(InFile);

	if (!USourceControlHelpers::RevertFile(AbsoluteFilename))
	{
		OutError = USourceControlHelpers::LastErrorMsg();
		return false;
	}

	CheckedOutFiles.Remove(AbsoluteFilename);

	return true;
}

void FLocFileSCCNotifies::BeginParallelTasks()
{
	if (SourceControlInfo)
	{
		SourceControlInfo->BeginParallelTasks();
	}
}

void FLocFileSCCNotifies::EndParallelTasks()
{
	if (SourceControlInfo)
	{
		FText ErrorMsg;
		if (!SourceControlInfo->EndParallelTasks(ErrorMsg))
		{
			UE_LOGFMT(LogLocalizationSourceControl, Error, "{error}",
				("error", ErrorMsg.ToString()),
				("id", LocalizationSourceControlUtil::LocalizationLogIdentifier)
			);
		}
	}
}

void FLocFileSCCNotifies::PreFileWrite(const FString& InFilename)
{
	if (SourceControlInfo && FPaths::FileExists(InFilename))
	{
		// File already exists, so check it out before writing to it
		FText ErrorMsg;
		if (!SourceControlInfo->CheckOutFile(InFilename, ErrorMsg))
		{
			UE_LOGFMT(LogLocalizationSourceControl, Error, "Failed to check out file '{file}'. {error}",
				("file", InFilename),
				("error", ErrorMsg.ToString()),
				("id", LocalizationSourceControlUtil::LocalizationLogIdentifier)
			);
		}
	}
}

void FLocFileSCCNotifies::PostFileWrite(const FString& InFilename)
{
	if (SourceControlInfo)
	{
		// If the file didn't exist before then this will add it, otherwise it will do nothing
		FText ErrorMsg;
		if (!SourceControlInfo->CheckOutFile(InFilename, ErrorMsg))
		{
			UE_LOGFMT(LogLocalizationSourceControl, Error, "Failed to check out file '{file}'. {error}",
				("file", InFilename),
				("error", ErrorMsg.ToString()),
				("id", LocalizationSourceControlUtil::LocalizationLogIdentifier)
			);
		}
	}
}

FLocalizationReadOnlySCC::FLocalizationReadOnlySCC(const EInitSCC InitSCC)
	: FLocalizationSCC(InitSCC)
{
}

bool FLocalizationReadOnlySCC::CheckOutFile(const FString& InFile, FText& OutError)
{
	return true;
}

void FLocalizationReadOnlySCC::TrackCheckedOutFiles(const TArray<FString>& InFiles)
{
}

bool FLocalizationReadOnlySCC::CheckinFiles(const FText& InChangeDescription, FText& OutError, int32& OutNumCheckedIn)
{
	OutNumCheckedIn = 0;
	return true;
}

bool FLocalizationReadOnlySCC::RevertUnchangedFiles(FText& OutError)
{
	return true;
}

bool FLocalizationReadOnlySCC::CleanUp(FText& OutError)
{
	return true;
}

bool FLocalizationReadOnlySCC::RevertFile(const FString& InFile, FText& OutError)
{
	return true;
}

#undef LOCTEXT_NAMESPACE
