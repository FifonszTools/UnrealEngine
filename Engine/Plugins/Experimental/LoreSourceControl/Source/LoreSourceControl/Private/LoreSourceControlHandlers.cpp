// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreSourceControlHandlers.h"
#include "LoreSourceControlModule.h"
#include "Algo/AnyOf.h"
#include "UnsavedAssetsTrackerModule.h"
#include "LoreSourceControlPrivateOperations.h"
#include "FileHelpers.h"
#include "Framework/Docking/TabManager.h"
#include "Logging/MessageLog.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/StringBuilder.h"
#include "SourceControlWindows.h"
#include "SourceControlHelpers.h"
#include "SourceControlProviders.h"
#include "Editor.h"
#include "Engine/World.h"
#include "LoreSourceControlUtils.h"
#include "ILoreSourceControlBranchExplorerController.h"
#include "LoreSourceControlCached.h"
#include "LoreSourceControlCVars.h"
#include "LoreSourceControlAPI.h"
#include "LoreSourceControlPersonalBranch.h"
#include "LoreSourceControlOperations.h"
#include "LoreSourceControlChangelist.h"
#include "LoreSourceControlBranchExplorerUtils.h"
#include "SLoreRestoreAsLatest.h"
#include "SourceControlOperations.h"
#include "ISourceControlModule.h"
#include "Dialog/SMessageDialog.h"
#include "EditorModeManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Styling/AppStyle.h"
#include "Widgets/SWindow.h"
#include "UObject/Linker.h"

#define LOCTEXT_NAMESPACE "LoreSourceControlHandlers"

/** Matches the button order of the Changes Made While Rewound dialog */
enum class EChangesMadeWhileRewoundChoice : int32
{
	BringChanges = 0,
	Revert = 1,
	Cancel = 2,
};

/** Set while the check-in dialog is open, which a second request must not open again */
static bool bCheckInDialogOpen = false;

static FLoreSourceControlBranchPtr GetPersonalBranchFor(const FString& InRepositoryRoot, const FString& InParentBranchId)
{
	const TArray<FLoreSourceControlBranchRef>& Branches = LoreSourceControlCached::GetBranches(InRepositoryRoot);
	const FLoreSourceControlBranchRef* ParentBranch = Branches.FindByPredicate(
		[&InParentBranchId](const FLoreSourceControlBranchRef& Current)
		{
			return Current->Id == InParentBranchId;
		}
	);

	if (ParentBranch == nullptr)
	{
		// We couldn't find the original target branch
		return nullptr;
	}

	if (ParentBranch->Get().Category == ID_BranchCategory_Personal)
	{
		// The parent branch is actually a personal branch itself so we return directly
		return *ParentBranch;
	}

	const FString ParentBranchId = ParentBranch->Get().Id;
	const FString CurrentUserId = LoreSourceControlCached::GetUserId();
	const TArray<FLoreSourceControlBranchRef> ChildPersonalBranches = Branches.FilterByPredicate(
		[&ParentBranchId, &CurrentUserId](const FLoreSourceControlBranchRef& Current)
		{
			return Current->Category == ID_BranchCategory_Personal
				&& Current->Parent == ParentBranchId
				&& Current->CreatedById == CurrentUserId
				&& !Current->HeadLocal.IsEmpty()
				&& !Current->bDeletedRemote;
		}
	);

	if (ChildPersonalBranches.IsEmpty())
	{
		// No personal branch
		return nullptr;
	}

	if (ChildPersonalBranches.Num() == 1)
	{
		return ChildPersonalBranches[0];
	}

	// If there is more than one, take the most recent
	return *Algo::MaxElementBy(ChildPersonalBranches,
		[](const FLoreSourceControlBranchRef& Current)
		{
			return Current->CreatedAt;
		}
	);
}

bool LoreSourceControlHandlers::RevertAllChanges()
{
	FText Message = LOCTEXT("RevertAllModifiedFiles", "Are you sure you want to revert all local changes? By proceeding, your local changes will be discarded, and the state of your last synced revision will be restored.");
	FText Title = LOCTEXT("RevertAllModifiedFiles_Title", "Revert all local changes");

	if (!LoreSourceControlUtils::CanPromptUser() || FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, Message, Title) == EAppReturnType::Yes)
	{
		const bool bPromptUserToSave = false;
		const bool bSaveMapPackages = true;
		const bool bSaveContentPackages = true;
		const bool bFastSave = false;
		const bool bNotifyNoPackagesSaved = false;
		const bool bCanBeDeclined = false;
		FEditorFileUtils::SaveDirtyPackages(bPromptUserToSave, bSaveMapPackages, bSaveContentPackages, bFastSave, bNotifyNoPackagesSaved, bCanBeDeclined);

		return FSourceControlWindows::RevertAllChangesAndReloadWorld();
	}

	return false;
}

bool LoreSourceControlHandlers::CanRevertAllChanges()
{
	if (FUnsavedAssetsTrackerModule::Get().GetUnsavedAssetNum() > 0)
	{
		return true;
	}

	if (FSourceControlWindows::CanChoosePackagesToCheckIn())
	{
		return true;
	}

	return false;
}

static bool SwitchBranchImpl(const FString& InRepositoryRoot, const FString& InTargetBranch, const FString& InTargetRevisionId)
{
	if (InRepositoryRoot.IsEmpty())
	{
		return false;
	}

	// Determine revision
	FString RevisionId;
	if (InTargetRevisionId.IsEmpty())
	{
		FString BranchHeadIdLocal = LoreSourceControlCached::GetBranchHeadIdLocal(InRepositoryRoot, InTargetBranch);
		FString BranchHeadIdRemote = LoreSourceControlCached::GetBranchHeadIdRemote(InRepositoryRoot, InTargetBranch);
		if (BranchHeadIdLocal.IsEmpty() || BranchHeadIdRemote.IsEmpty())
		{
			TSharedRef<FBranchInfo> BranchInfoOperation = ISourceControlOperation::Create<FBranchInfo>();
			BranchInfoOperation->SetBranch(InTargetBranch);

			if (FLoreSourceControlModule::Get().GetProvider().Execute(BranchInfoOperation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
			{
				LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
					LOCTEXT("SwitchBranchInfoFailed", "Could not execute branch switch (branch info failed)."), SNotificationItem::CS_Fail
				);
				return false;
			}
			
			BranchHeadIdLocal = BranchInfoOperation->GetBranchInfo().FindRef(ELoreBranchInfoKeys::HeadLocal);
			BranchHeadIdRemote = BranchInfoOperation->GetBranchInfo().FindRef(ELoreBranchInfoKeys::HeadRemote);
		}

		if (!BranchHeadIdLocal.IsEmpty() && !BranchHeadIdRemote.IsEmpty() && BranchHeadIdLocal != BranchHeadIdRemote)
		{
			// A local head the remote doesn't have holds unpushed revisions, diverged or not, so the switch keeps them.
			TArray<FString> DummyMessages;
			TArray<FString> DummyWarnings;
			TArray<FString> DummyErrors;
			RevisionId = LoreSourceControlHelpers::IsRevisionPushed(InRepositoryRoot, BranchHeadIdLocal, DummyMessages, DummyWarnings, DummyErrors)
				? BranchHeadIdRemote
				: BranchHeadIdLocal;
		}
		else
		{
			RevisionId = BranchHeadIdRemote.IsEmpty() ? BranchHeadIdLocal : BranchHeadIdRemote;
		}
	}
	else
	{
		RevisionId = InTargetRevisionId;
	}

	// Preview branch switch
	TSharedRef<FBranchSwitchPreview> PreviewOperation = ISourceControlOperation::Create<FBranchSwitchPreview>();
	PreviewOperation->SetBranch(InTargetBranch);
	PreviewOperation->SetRevision(RevisionId);
	if (FLoreSourceControlModule::Get().GetProvider().Execute(PreviewOperation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("SwitchBranchPreviewFailed", "Could not execute branch switch (preview failed)."), SNotificationItem::CS_Fail
		);
		return false;
	}

	// Gather affected files
	const TArray<FString>& AffectedFiles = PreviewOperation->GetAffectedFiles();

	// Perform branch switch
	auto SwitchBranchOperation =
		[&InRepositoryRoot, &InTargetBranch, &RevisionId](const TArray<FString>& /* InFilenames */) -> bool
		{
			TSharedRef<FBranchSwitch> Operation = ISourceControlOperation::Create<FBranchSwitch>();
			Operation->SetBranch(InTargetBranch);
			Operation->SetRevision(RevisionId);
			return (FLoreSourceControlModule::Get().GetProvider().Execute(Operation, TArray<FString>{ InRepositoryRoot }) == ECommandResult::Succeeded);
		};

	if (!SourceControlHelpers::ApplyOperationAndReloadPackages(AffectedFiles, SwitchBranchOperation, /*bReloadWorld=*/true, /*bInteractive=*/false))
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("SwitchBranchFailed", "Could not execute branch switch."), SNotificationItem::CS_Fail
		);
		return false;
	}

	return true;
}

bool LoreSourceControlHandlers::SwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, const FString& InTargetRevisionId)
{
#if LORE_ANALYTICS
	const FDateTime Start = FDateTime::UtcNow();
#endif

	const bool bResult = SwitchBranchImpl(InRepositoryRoot, InTargetBranch, InTargetRevisionId);

#if LORE_ANALYTICS
	const FTimespan Taken = FDateTime::UtcNow() - Start;

	const bool bDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
	if (FEngineAnalytics::IsAvailable() && !bDebuggerPresent)
	{
		const float Seconds = static_cast<float>(Taken.GetTotalSeconds());

		TArray<FAnalyticsEventAttribute> Attributes;
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Name"), TEXT("Switch")));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Result"), bResult));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("SourceControlProvider"), SourceControlProviders::GetLoreProviderName()));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Duration.Seconds"), Seconds));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Environment"), FLoreSourceControlModule::Get().GetBackendEnvironment()));

		FEngineAnalytics::GetProvider().RecordEvent(
			TEXT("Editor.Usage.RevisionControl.Branch"),
			Attributes
		);
	}
#endif

	return bResult;
}

bool LoreSourceControlHandlers::BackupAndSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, const FString& InTargetRevisionId)
{
	FString TargetBranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot, InTargetBranch);
	FString TargetRevisionId = InTargetRevisionId;

	bool bIsPersonal = false;

	const FLoreSourceControlBranchPtr PersonalBranch = GetPersonalBranchFor(InRepositoryRoot, TargetBranchId);
	if (PersonalBranch.IsValid())
	{
		bIsPersonal = true;
		TargetBranchId = PersonalBranch->Id;
		TargetRevisionId = FString();
	}

	FText ErrorMessage;
	if (!CanSwitchBranch(InRepositoryRoot, TargetBranchId, bIsPersonal, &ErrorMessage))
	{
		DisplaySourceControlOperationNotification(ErrorMessage, SNotificationItem::CS_None);
		return false;
	}

	if (BackupLocalChanges(/*bInInteractive*/true))
	{
		// Perform branch switch
		return SwitchBranch(InRepositoryRoot, TargetBranchId, TargetRevisionId);
	}
	return false;
}

bool LoreSourceControlHandlers::CanSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, bool bConsiderPersonalBranches, FText* OutErrorMessage /* = nullptr*/)
{
	const FLoreSourceControlProvider& SourceControlProvider = FLoreSourceControlModule::Get().GetProvider();

	auto NotValid = [&OutErrorMessage](const FText& InErrorMessage) -> bool
		{
			if (OutErrorMessage != nullptr)
			{
				*OutErrorMessage = InErrorMessage;
			}
			return false;
		};

	if (InRepositoryRoot.IsEmpty())
	{
		return NotValid(LOCTEXT("CanSwitchBranchNoProjectRoot", "Not in valid Revision Control project."));
	}

	const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
	const FString LocalBranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, LocalBranchId);
	if (LocalBranchId.IsEmpty())
	{
		return NotValid(LOCTEXT("CanSwitchBranchNoBranch", "Current or target branch don't exist."));
	}

	const FString TargetBranch = InTargetBranch;
	const FString TargetBranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot, TargetBranch);
	const FString TargetBranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, InTargetBranch);
	if (TargetBranch.IsEmpty() || TargetBranchId.IsEmpty())
	{
		return NotValid(LOCTEXT("CanSwitchBranchNoBranch", "Current or target branch don't exist."));
	}

	// A branch can be archived by someone else while we are synced to it, so archived branches stay valid switch targets.
	const TArray<FLoreSourceControlBranchRef>& Branches = LoreSourceControlCached::GetBranches(InRepositoryRoot);
	const bool bTargetBranchFound = Branches.FindByPredicate([&TargetBranchId](const FLoreSourceControlBranchRef& InBranch) { return InBranch->Id == TargetBranchId; }) != nullptr;
	if (!bTargetBranchFound)
	{
		return NotValid(LOCTEXT("CanSwitchBranchUnknownBranch", "Target branch doesn't exist."));
	}

	// Check for same branch
	if (bConsiderPersonalBranches)
	{
		// We want to treat personal and parent branch as different branches
		// to allow switch from personal -> its own parent branch
		const FString& BranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot);
		if (TargetBranchId == BranchId)
		{
			return NotValid(LOCTEXT("CanSwitchBranchSameBranch", "Can't switch to same branch."));
		}
	}
	else
	{
		// We want to treat personal and its parent branch as the same,
		// so this includes the case for: personal branch -> its own parent branch
		if (TargetBranchId == LocalBranchId)
		{
			return NotValid(LOCTEXT("CanSwitchBranchSameBranch", "Can't switch to same branch."));
		}
	}

	// Check for conflict
	const int32 NumConflicts = SourceControlProvider.GetNumConflictsRemaining();
	if (NumConflicts > 0)
	{
		return NotValid(LOCTEXT("CanSwitchBranchConflict", "Can't switch branch while there is a pending conflict."));
	}

	return true;
}

bool LoreSourceControlHandlers::CanSwitchBranch(const FString& InRepositoryRoot, const FString& InTargetBranch, FText* OutErrorMessage  /* = nullptr*/)
{
	return CanSwitchBranch(InRepositoryRoot, InTargetBranch, false, OutErrorMessage);
}

bool LoreSourceControlHandlers::CanMergeBranch(const FString& InRepositoryRoot, const FString* InMergingBranch, FText* OutErrorMessage /* = nullptr*/)
{
	const FLoreSourceControlProvider& SourceControlProvider = FLoreSourceControlModule::Get().GetProvider();

	auto NotValid = [&OutErrorMessage](const FText& InErrorMessage) -> bool
		{
			if (OutErrorMessage != nullptr)
			{
				*OutErrorMessage = InErrorMessage;
			}
			return false;
		};

	if (InRepositoryRoot.IsEmpty())
	{
		return NotValid(LOCTEXT("CanMergeBranchNoProjectRoot", "Not in valid Revision Control project."));
	}

	if (InMergingBranch != nullptr)
	{
		const FString& LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
		const FString& LocalBranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, LocalBranchId);
		if (LocalBranchId.IsEmpty())
		{
			return NotValid(LOCTEXT("CanMergeBranchNoBranch", "Current or merging branch don't exist."));
		}

		const FString MergingBranch = *InMergingBranch;
		const FString MergingBranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot, MergingBranch);
		const FString MergingBranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, MergingBranchId);
		if (MergingBranch.IsEmpty() || MergingBranchId.IsEmpty())
		{
			return NotValid(LOCTEXT("CanMergeBranchNoBranch", "Current or merging branch don't exist."));
		}

		// Check for same branch
		// We want to treat personal and its parent branch as the same,
		// so this includes the case for: personal branch <-> its own parent branch
		if (MergingBranchId == LocalBranchId)
		{
			return NotValid(LOCTEXT("CanMergeBranchSameBranch", "Can't merge to same branch."));
		}
	}

	// Check for conflict
	const int32 NumConflicts = SourceControlProvider.GetNumConflictsRemaining();
	if (NumConflicts > 0)
	{
		return NotValid(LOCTEXT("CanMergeBranchConflict", "Can't merge branch while there is a pending conflict."));
	}

	return true;
}

static bool MergeBranchImpl(const FString& InRepositoryRoot, const FString& InMergingBranch)
{
	if (InRepositoryRoot.IsEmpty())
	{
		return false;
	}

	// Preview branch merge
	TSharedRef<FBranchMergePreview> PreviewOperation = ISourceControlOperation::Create<FBranchMergePreview>();
	PreviewOperation->SetBranch(InMergingBranch);

	if (FLoreSourceControlModule::Get().GetProvider().Execute(PreviewOperation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("MergeBranchPreviewFailed", "Could not execute branch merge preview."), SNotificationItem::CS_Fail
		);
		return false;
	}

	// Check if there was anything to merge.
	const TArray<FString>& AffectedFiles = PreviewOperation->GetAffectedFiles();
	if (AffectedFiles.IsEmpty())
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("MergeBranchUnnecessary", "Could not find any changes to merge."), SNotificationItem::CS_None
		);
		return false;
	}

	// Perform branch merge
	auto MergeBranchOperation =
		[&InRepositoryRoot, &InMergingBranch](const TArray<FString>& /* InFilenames */) -> bool
		{
			TSharedRef<FBranchMerge> Operation = ISourceControlOperation::Create<FBranchMerge>();
			Operation->SetBranch(InMergingBranch);
			return (FLoreSourceControlModule::Get().GetProvider().Execute(Operation, TArray<FString>{ InRepositoryRoot }) == ECommandResult::Succeeded);
		};

	if (!SourceControlHelpers::ApplyOperationAndReloadPackages(AffectedFiles, MergeBranchOperation, /*bReloadWorld=*/true, /*bInteractive=*/false))
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("MergeBranchFailed", "Could not execute branch merge."), SNotificationItem::CS_Fail
		);
		return false;
	}

	return true;
}

bool LoreSourceControlHandlers::MergeBranch(const FString& InRepositoryRoot, const FString& InMergingBranch)
{
#if LORE_ANALYTICS
	const FDateTime Start = FDateTime::UtcNow();
#endif

	const bool bResult = MergeBranchImpl(InRepositoryRoot, InMergingBranch);

#if LORE_ANALYTICS
	const FTimespan Taken = FDateTime::UtcNow() - Start;

	const bool bDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
	if (FEngineAnalytics::IsAvailable() && !bDebuggerPresent)
	{
		const float Seconds = static_cast<float>(Taken.GetTotalSeconds());

		TArray<FAnalyticsEventAttribute> Attributes;
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Name"), TEXT("Merge")));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Result"), bResult));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("SourceControlProvider"), SourceControlProviders::GetLoreProviderName()));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Duration.Seconds"), Seconds));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Environment"), FLoreSourceControlModule::Get().GetBackendEnvironment()));

		FEngineAnalytics::GetProvider().RecordEvent(
			TEXT("Editor.Usage.RevisionControl.Branch"),
			Attributes
		);
	}
#endif

	return bResult;
}

bool LoreSourceControlHandlers::CanCreateBranch(const FString& InRepositoryRoot, FText* OutErrorMessage /* = nullptr*/)
{
	if (InRepositoryRoot.IsEmpty())
	{
		if (OutErrorMessage != nullptr)
		{
			*OutErrorMessage = NSLOCTEXT("LoreSourceControlHandlers", "CanCreateBranchNoProjectRoot", "Not in valid Revision Control project.");
		}
		return false;
	}

	// We have pending conflicts.
	const int32 NumConflicts = FLoreSourceControlModule::Get().GetProvider().GetNumConflictsRemaining();
	if (NumConflicts > 0)
	{
		if (OutErrorMessage != nullptr)
		{
			*OutErrorMessage = NSLOCTEXT("LoreSourceControlHandlers", "CanCreateBranchConflict", "Can't create branch while there is a pending conflict.");
		}
		return false;
	}

	// We have changes that are not checked in yet.
	if (LoreSourceControlCached::GetLocalFileChanges(InRepositoryRoot) > 0)
	{
		if (OutErrorMessage != nullptr)
		{
			*OutErrorMessage = NSLOCTEXT("LoreSourceControlHandlers", "CanCreateBranchPendingChanges", "Can't create branch if there are changes left to commit.");
		}
		return false;
	}

	return true;
}

static bool CreateBranchImpl(const FString& InRepositoryRoot, const FString& InBranchName, const FString& InParentBranchId)
{
	if (InRepositoryRoot.IsEmpty())
	{
		return false;
	}

	FString PreviousBranchId;

	// Switch to parent branch if we are in a personal one
	if (LoreSourceControlPersonalBranch::IsActive(InRepositoryRoot))
	{
		// We are in a personal branch, switch to parent branch and create the new one from there
		PreviousBranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot);

		const FString ParentBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);

		FText ErrorMessage;
		if (!LoreSourceControlHandlers::CanSwitchBranch(InRepositoryRoot, ParentBranchId, /*bConsiderPersonalBranches*/true, &ErrorMessage))
		{
			const FText DefaultMessage = LOCTEXT("SwitchParentBranchCantSwitch", "Could not create new branch: {0}");
			LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
				FText::Format(DefaultMessage, ErrorMessage), SNotificationItem::CS_Fail
			);
			return false;
		}
		if (!LoreSourceControlHandlers::SwitchBranch(InRepositoryRoot, ParentBranchId))
		{
			LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
				LOCTEXT("SwitchParentBranchError", "Could not create new branch."), SNotificationItem::CS_Fail
			);
			return false;
		}
	}

	// Create new branch
	TSharedRef<FBranchCreate> Operation = ISourceControlOperation::Create<FBranchCreate>();
	Operation->SetBranchName(InBranchName);

	const ECommandResult::Type CreateResult = FLoreSourceControlModule::Get().GetProvider().Execute(Operation, TArray<FString>{ InRepositoryRoot }, EConcurrency::Synchronous);
	if (CreateResult != ECommandResult::Succeeded)
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("CreateBranchError", "Could not create new branch."), SNotificationItem::CS_Fail
		);

		if (PreviousBranchId.Len() > 0)
		{
			LoreSourceControlHandlers::SwitchBranch(InRepositoryRoot, PreviousBranchId);
		}

		return false;
	}

	return true;
}

bool LoreSourceControlHandlers::CreateBranch(const FString& InRepositoryRoot, const FString& InBranchName, const FString& InParentBranchId)
{
#if LORE_ANALYTICS
	const FDateTime Start = FDateTime::UtcNow();
#endif

	const bool bResult = CreateBranchImpl(InRepositoryRoot, InBranchName, InParentBranchId);

#if LORE_ANALYTICS
	const FTimespan Taken = FDateTime::UtcNow() - Start;

	const bool bDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
	if (FEngineAnalytics::IsAvailable() && !bDebuggerPresent)
	{
		const float Seconds = static_cast<float>(Taken.GetTotalSeconds());

		TArray<FAnalyticsEventAttribute> Attributes;
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Name"), TEXT("Create")));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Result"), bResult));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("SourceControlProvider"), SourceControlProviders::GetLoreProviderName()));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Duration.Seconds"), Seconds));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Environment"), FLoreSourceControlModule::Get().GetBackendEnvironment()));

		FEngineAnalytics::GetProvider().RecordEvent(
			TEXT("Editor.Usage.RevisionControl.Branch"),
			Attributes
		);
	}
#endif

	return bResult;
}

void LoreSourceControlHandlers::DisplaySourceControlOperationNotification(const FText& Message, SNotificationItem::ECompletionState CompletionState)
{
	if (Message.IsEmpty())
	{
		return;
	}

	FNotificationInfo NotificationInfo(Message);
	NotificationInfo.ExpireDuration = 10.0f;
	NotificationInfo.Hyperlink = FSimpleDelegate::CreateLambda([]() { FGlobalTabmanager::Get()->TryInvokeTab(FName("OutputLog")); });
	NotificationInfo.HyperlinkText = NSLOCTEXT("SourceControlChangelist", "ShowOutputLogHyperlink", "Show Output Log");

	FMessageLog("SourceControl").Message(CompletionState == SNotificationItem::ECompletionState::CS_Fail ? EMessageSeverity::Error : EMessageSeverity::Info, NotificationInfo.Text.Get());

	FSlateNotificationManager::Get().AddNotification(NotificationInfo)->SetCompletionState(CompletionState);
}

bool LoreSourceControlHandlers::CanBackupLocalChanges()
{
	if (FUnsavedAssetsTrackerModule::Get().GetUnsavedAssetNum() > 0)
	{
		return true;
	}

	const int32 NumSavesUpcoming = FLoreSourceControlModule::Get().GetProvider().GetNumSavesUpcoming();
	if (NumSavesUpcoming > 0)
	{
		return true;
	}

	return false;
}

bool LoreSourceControlHandlers::BackupLocalChanges(bool bInInteractive)
{
	// Ask to save dirty packages
	bool bThereWereDirtyPackages = false;
	const bool bPromptUserToSave = bInInteractive && LoreSourceControlUtils::CanPromptUser();
	const bool bSaveMapPackages = true;
	const bool bSaveContentPackages = true;
	const bool bFastSave = false;
	const bool bNotifyNoPackagesSaved = false;
	const bool bCanBeDeclined = false;
	const bool bSaveSucceeded = FEditorFileUtils::SaveDirtyPackages(bPromptUserToSave, bSaveMapPackages, bSaveContentPackages, bFastSave, bNotifyNoPackagesSaved, bCanBeDeclined, &bThereWereDirtyPackages);
	if (!bSaveSucceeded)
	{
		DisplaySourceControlOperationNotification(
			LOCTEXT("SaveFailed", "Modified files not saved."),
			SNotificationItem::CS_None
		);
		return false;
	}

	// Back up pending changes
	const TArray<FString> SavesUpcoming = FLoreSourceControlModule::Get().GetProvider().GetCachedSavesUpcoming();
	if (SavesUpcoming.Num() > 0)
	{
		TSharedRef<FSave> SaveOperation = ISourceControlOperation::Create<FSave>();
		if (!FLoreSourceControlModule::Get().GetProvider().Execute(SaveOperation, SavesUpcoming))
		{
			DisplaySourceControlOperationNotification(
				LOCTEXT("BackupFailed", "Could not save modified files to source control."),
				SNotificationItem::CS_Fail
			);
			return false;
		}

		// Remove them from the upcoming saves cache
		FLoreSourceControlModule::Get().GetProvider().UpdateSavesCache(TArray<FString>(), SavesUpcoming);
	}

	return true;
}

bool LoreSourceControlHandlers::CanArchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId, FText* OutErrorMessage)
{
	auto NotValid = [&OutErrorMessage](const FText& InErrorMessage) -> bool
	{
		if (OutErrorMessage != nullptr)
		{
			*OutErrorMessage = InErrorMessage;
		}
		return false;
	};

	if (InRepositoryRoot.IsEmpty())
	{
		return NotValid(LOCTEXT("CanArchiveBranchNoProjectRoot", "Not in valid Revision Control project."));
	}

	if (LoreSourceControlCached::GetBranchCategory(InRepositoryRoot, InTargetBranchId) == ID_BranchCategory_Personal)
	{
		// Can't archive if the personal branch is from another user.
		if (LoreSourceControlCached::GetBranchCreator(InRepositoryRoot, InTargetBranchId) != LoreSourceControlCached::GetUserId())
		{
			return NotValid(LOCTEXT("CanArchiveBranchPersonalNotOwned", "Can't archive a personal branch owned by another user."));
		}

		// Can't archive if the personal branch is in use.
		if (InTargetBranchId == LoreSourceControlCached::GetBranchId(InRepositoryRoot))
		{
			return NotValid(LOCTEXT("CanArchiveBranchPersonalIsCurrent", "Can't archive the personal branch you are currently on."));
		}
	}
	else
	{
		// Can't archive if the branch is in use.
		const FString& LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
		if (InTargetBranchId == LocalBranchId)
		{
			return NotValid(LOCTEXT("CanArchiveBranchIsCurrent", "Can't archive the currently synced branch."));
		}

		// Can't archive if there is a personal branch with pending changes related to this branch.
		if (GetPersonalBranchFor(InRepositoryRoot, InTargetBranchId).IsValid())
		{
			return NotValid(LOCTEXT("CanArchiveBranchPersonalPending", "Can't archive a branch if there are pending changes."));
		}
	}

	return true;
}

static bool ArchiveBranchImpl(const FString& InRepositoryRoot, const FString& InTargetBranchId)
{
	FText ErrorMessage;
	if (!LoreSourceControlHandlers::CanArchiveBranch(InRepositoryRoot, InTargetBranchId, &ErrorMessage))
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(ErrorMessage, SNotificationItem::CS_None);
		return false;
	}

	FLoreSourceControlProvider& SourceControlProvider = FLoreSourceControlModule::Get().GetProvider();
	TSharedRef<FBranchDelete> Operation = ISourceControlOperation::Create<FBranchDelete>();
	Operation->SetBranch(InTargetBranchId);
	if (SourceControlProvider.Execute(Operation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("ArchiveBranchError", "Could not archive the branch."), SNotificationItem::CS_Fail
		);
		return false;
	}

	return true;
}

bool LoreSourceControlHandlers::ArchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId)
{
#if LORE_ANALYTICS
	const FDateTime Start = FDateTime::UtcNow();
#endif

	const bool bResult = ArchiveBranchImpl(InRepositoryRoot, InTargetBranchId);

#if LORE_ANALYTICS
	const FTimespan Taken = FDateTime::UtcNow() - Start;

	const bool bDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
	if (FEngineAnalytics::IsAvailable() && !bDebuggerPresent)
	{
		const float Seconds = static_cast<float>(Taken.GetTotalSeconds());

		TArray<FAnalyticsEventAttribute> Attributes;
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Name"), TEXT("Archive")));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Result"), bResult));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("SourceControlProvider"), SourceControlProviders::GetLoreProviderName()));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Duration.Seconds"), Seconds));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Environment"), FLoreSourceControlModule::Get().GetBackendEnvironment()));

		FEngineAnalytics::GetProvider().RecordEvent(
			TEXT("Editor.Usage.RevisionControl.Branch"),
			Attributes
		);
	}
#endif

	return bResult;
}

bool LoreSourceControlHandlers::CanUnarchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId, FText* OutErrorMessage)
{
	auto NotValid = [&OutErrorMessage](const FText& InErrorMessage) -> bool
	{
		if (OutErrorMessage != nullptr)
		{
			*OutErrorMessage = InErrorMessage;
		}
		return false;
	};

	if (InRepositoryRoot.IsEmpty())
	{
		return NotValid(LOCTEXT("CanUnarchiveBranchNoProjectRoot", "Not in valid Revision Control project."));
	}

	if (InTargetBranchId.IsEmpty())
	{
		return NotValid(LOCTEXT("CanUnarchiveBranchNoBranch", "Target branch doesn't exist."));
	}

	// Can't restore a personal branch.
	if (LoreSourceControlCached::GetBranchCategory(InRepositoryRoot, InTargetBranchId) == ID_BranchCategory_Personal)
	{
		return NotValid(LOCTEXT("CanUnarchiveBranchPersonal", "Can't restore a personal branch."));
	}

	return true;
}

static bool UnarchiveBranchImpl(const FString& InRepositoryRoot, const FString& InTargetBranchId)
{
	FText ErrorMessage;
	if (!LoreSourceControlHandlers::CanUnarchiveBranch(InRepositoryRoot, InTargetBranchId, &ErrorMessage))
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(ErrorMessage, SNotificationItem::CS_None);
		return false;
	}

	FLoreSourceControlProvider& SourceControlProvider = FLoreSourceControlModule::Get().GetProvider();
	TSharedRef<FBranchRestore> Operation = ISourceControlOperation::Create<FBranchRestore>();
	Operation->SetBranch(InTargetBranchId);
	const ECommandResult::Type UnarchiveResult = SourceControlProvider.Execute(Operation, TArray<FString>{ InRepositoryRoot });
	const bool bResult = UnarchiveResult == ECommandResult::Succeeded;

	if (!bResult)
	{
		LoreSourceControlHandlers::DisplaySourceControlOperationNotification(
			LOCTEXT("UnarchiveBranchError", "Could not restore the branch."), SNotificationItem::CS_Fail
		);
	}

	return bResult;
}

bool LoreSourceControlHandlers::UnarchiveBranch(const FString& InRepositoryRoot, const FString& InTargetBranchId)
{
#if LORE_ANALYTICS
	const FDateTime Start = FDateTime::UtcNow();
#endif

	const bool bResult = UnarchiveBranchImpl(InRepositoryRoot, InTargetBranchId);

#if LORE_ANALYTICS
	const FTimespan Taken = FDateTime::UtcNow() - Start;

	const bool bDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
	if (FEngineAnalytics::IsAvailable() && !bDebuggerPresent)
	{
		const float Seconds = static_cast<float>(Taken.GetTotalSeconds());

		TArray<FAnalyticsEventAttribute> Attributes;
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Name"), TEXT("Unarchive")));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Result"), bResult));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("SourceControlProvider"), SourceControlProviders::GetLoreProviderName()));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Duration.Seconds"), Seconds));
		Attributes.Add(FAnalyticsEventAttribute(TEXT("Environment"), FLoreSourceControlModule::Get().GetBackendEnvironment()));

		FEngineAnalytics::GetProvider().RecordEvent(
			TEXT("Editor.Usage.RevisionControl.Branch"),
			Attributes
		);
	}
#endif

	return bResult;
}

/** Asks the server, as the branch cache can lag behind an archive made elsewhere; a failed request reads as not archived */
static bool IsBranchRemotelyArchived(const FString& InRepositoryRoot, const FString& InBranchId)
{
	if (InRepositoryRoot.IsEmpty() || InBranchId.IsEmpty())
	{
		return false;
	}

	TSharedRef<FBranchInfo> Operation = ISourceControlOperation::Create<FBranchInfo>();
	Operation->SetBranch(InBranchId);

	if (FLoreSourceControlModule::Get().GetProvider().Execute(Operation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
	{
		return false;
	}

	return Operation->GetBranchInfo().FindRef(ELoreBranchInfoKeys::DeletedRemote).ToBool();
}

/** Falls back to the editor's project directory when no source control projects are registered */
static TArray<FString> GetProjectDirectories()
{
	TArray<FString> ProjectDirectories;

	const TArray<FSourceControlProjectInfo>& Projects = LoreSourceControlUtils::GetSourceControlProjects();
	if (Projects.Num() > 0)
	{
		for (const FSourceControlProjectInfo& Project : Projects)
		{
			if (Project.ProjectDirectory.Len() > 0)
			{
				ProjectDirectories.Add(Project.ProjectDirectory);
			}
		}
	}
	else
	{
		const FString ProjectDirectory = LoreSourceControlUtils::GetSourceControlProjectDir();
		if (ProjectDirectory.Len() > 0)
		{
			ProjectDirectories.Add(ProjectDirectory);
		}
	}

	return ProjectDirectories;
}

/** One compatible project is enough to let the sync go through */
static bool HasCompatibleLatestRevision()
{
	const TArray<FString> ProjectDirectories = GetProjectDirectories();
	for (const FString& ProjectDirectory : ProjectDirectories)
	{
		const FString RepositoryRoot = LoreSourceControlUtils::FindRepositoryRoot(ProjectDirectory);
		const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(RepositoryRoot);
		const FString RemoteBranchHead = LoreSourceControlCached::GetBranchHeadIdRemote(RepositoryRoot, LocalBranchId);
		if (LoreSourceControlHandlers::IsCompatibleWithEditor(LoreSourceControlCached::GetRevisionCompatibilityVersion(RepositoryRoot, RemoteBranchHead)))
		{
			return true;
		}
	}

	return ProjectDirectories.IsEmpty();
}

static EChangesMadeWhileRewoundChoice ShowChangesMadeWhileRewoundDialog(TConstArrayView<FString> InRewoundRepositoryRoots)
{
	if (!LoreSourceControlUtils::CanPromptUser())
	{
		UE_LOGF(LogSourceControl, Warning, "Not syncing while rewound: that would discard changes made while rewound.");
		return EChangesMadeWhileRewoundChoice::Cancel;
	}

	FText Message;
	if (InRewoundRepositoryRoots.Num() == 1)
	{
		const uint64 RewoundNumber = LoreSourceControlCached::GetRevisionNumber(LoreSourceControlCached::GetLocalRevisionId(InRewoundRepositoryRoots[0]));
		Message = FText::Format(LOCTEXT("SyncLatestWhileRewoundMessage",
			"You have made changes while rewound to revision {0}. You can either bring your changes "
			"forward alongside the latest revision, or revert your changes and sync a clean copy of the latest revision."), RewoundNumber);
	}
	else
	{
		TStringBuilder<1024> Builder;
		Builder.Append(LOCTEXT("SyncLatestWhileRewoundMultipleMessage1", "You have made changes while these projects are rewound:\n").ToString());
		for (const FString& RepositoryRoot : InRewoundRepositoryRoots)
		{
			const uint64 RewoundNumber = LoreSourceControlCached::GetRevisionNumber(LoreSourceControlCached::GetLocalRevisionId(RepositoryRoot));
			Builder.Append(FText::Format(LOCTEXT("SyncLatestWhileRewoundMultipleEntry", "- '{0}' at revision {1}\n"), FText::FromString(FPaths::GetCleanFilename(RepositoryRoot)), RewoundNumber).ToString());
		}
		Builder.Append(TEXT("\n"));
		Builder.Append(LOCTEXT("SyncLatestWhileRewoundMultipleMessage2",
			"You can either bring your changes forward alongside the latest revisions, "
			"or revert your changes and sync a clean copy of the latest revisions.").ToString());
		Message = FText::FromString(Builder.ToString());
	}

	const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
		.Title(LOCTEXT("SyncLatestWhileRewoundTitle", "Changes Made While Rewound"))
		.Message(Message)
		.Icon(FAppStyle::GetBrush("Icons.WarningWithColor.Large"))
		.Buttons({
			SMessageDialog::FButton(LOCTEXT("SyncLatestWhileRewoundDialog_CheckinText", "Bring my changes and sync"))
			.SetPrimary(true),
			SMessageDialog::FButton(LOCTEXT("SyncLatestWhileRewound_RevertText", "Revert my changes and sync")),
			SMessageDialog::FButton(LOCTEXT("SyncLatestWhileRewound_CancelText", "Cancel"))
			});

	return static_cast<EChangesMadeWhileRewoundChoice>(Dialog->ShowModal(static_cast<int32>(EChangesMadeWhileRewoundChoice::Cancel)));
}

/** Returns whether the sync goes ahead, which it does with no changes made while rewound, or once the user brings them along or reverts them */
static bool ResolveChangesMadeWhileRewound(TConstArrayView<FString> InRepositoryRoots)
{
	const TArray<FString> RewoundRepositoryRoots = InRepositoryRoots.FilterByPredicate(
		[](const FString& RepositoryRoot)
		{
			return LoreSourceControlCached::GetLocalRewound(RepositoryRoot);
		}
	);
	if (RewoundRepositoryRoots.IsEmpty())
	{
		return true;
	}

	if (LoreSourceControlHandlers::CanBackupLocalChanges())
	{
		LoreSourceControlHandlers::BackupLocalChanges(/*bInInteractive*/false);
	}

	// Changes in a project that isn't rewound sync as usual, so only the rewound ones need a decision
	const bool bHasChangesToCheckIn = Algo::AnyOf(RewoundRepositoryRoots,
		[](const FString& RepositoryRoot)
		{
			return LoreSourceControlStatus::HasChangesToCheckIn(RepositoryRoot);
		}
	);
	if (!bHasChangesToCheckIn)
	{
		return true;
	}

	const EChangesMadeWhileRewoundChoice Choice = ShowChangesMadeWhileRewoundDialog(RewoundRepositoryRoots);
	if (Choice == EChangesMadeWhileRewoundChoice::BringChanges)
	{
		return true;
	}

	if (Choice == EChangesMadeWhileRewoundChoice::Revert)
	{
		return LoreSourceControlHandlers::RevertAllChanges();
	}

	return false;
}

static bool SyncAndRefocusBranchHistory(TFunctionRef<bool()> InSync)
{
	// The world reload takes the focus away from the panel
	const bool bBranchHistoryActive = FLoreSourceControlModule::Get().IsBranchHistoryActive();
	if (!InSync())
	{
		return false;
	}

	if (bBranchHistoryActive && !FLoreSourceControlModule::Get().IsConflictResolutionActive())
	{
		FLoreSourceControlModule::Get().RequestBranchHistoryPanelFocus();
	}
	return true;
}

bool LoreSourceControlHandlers::CanSyncLatest()
{
	return GLevelEditorModeTools().CanAutoSave();
}

bool LoreSourceControlHandlers::SyncLatest()
{
	if (!HasCompatibleLatestRevision())
	{
		ShowNotCompatibleDialog(0, FString());
		return false;
	}

	const TArray<FString> RepositoryRoots = LoreSourceControlUtils::GetSourceControlRepositories();
	if (!ResolveChangesMadeWhileRewound(RepositoryRoots))
	{
		return false;
	}

	return SyncAndRefocusBranchHistory([]() { return FSourceControlWindows::SyncLatest(); });
}

bool LoreSourceControlHandlers::SyncToLatestRevision(const FString& InRepositoryRoot, const FString& InLatestRevisionId)
{
	if (!ResolveChangesMadeWhileRewound(MakeArrayView(&InRepositoryRoot, 1)))
	{
		return false;
	}

	return SyncToRevision(InLatestRevisionId);
}

bool LoreSourceControlHandlers::SyncToRevision(const FString& InRevisionId)
{
	return SyncAndRefocusBranchHistory([&InRevisionId]() { return FSourceControlWindows::SyncRevision(InRevisionId); });
}

bool LoreSourceControlHandlers::IsCompatibleWithEditor(const FString& InCompatibilityVersion)
{
	if (InCompatibilityVersion.IsEmpty())
	{
		return true;
	}

	if (!LoreSourceControlCVars::CVarLoreRevisionControlCompatibilityCheckV2.GetValueOnAnyThread())
	{
		return true;
	}

	if (!FLoreSourceControlModule::Get().OnVersionCompatible().IsBound())
	{
		return true;
	}

	return FLoreSourceControlModule::Get().OnVersionCompatible().Execute(InCompatibilityVersion);
}

void LoreSourceControlHandlers::ShowNotCompatibleDialog(uint64 InRevisionNumber, const FString& InRevisionCompatibilityVersion)
{
	const FString EditorVersion = FLoreSourceControlModule::Get().GetCompatibilityVersion();

	const FText Message = InRevisionNumber == 0
		? FText::Format(LOCTEXT("SyncNotCompatibleMessageWithoutContext",
			"Your editor version ({0}) is not compatible with the version that the latest revision was created in. Please update your editor."),
			FText::FromString(EditorVersion))
		: FText::Format(LOCTEXT("SyncNotCompatibleMessage",
			"Your editor version ({0}) is not compatible with the version that revision {1} was created in ({2}). Please update your editor."),
			FText::FromString(EditorVersion),
			InRevisionNumber,
			FText::FromString(InRevisionCompatibilityVersion));

	if (!LoreSourceControlUtils::CanPromptUser())
	{
		UE_LOGF(LogSourceControl, Warning, "%ls", *Message.ToString());
		return;
	}

	const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
		.Title(LOCTEXT("SyncNotCompatibleTitle", "Editor version not compatible"))
		.Message(Message)
		.Icon(FAppStyle::GetBrush("Icons.WarningWithColor.Large"))
		.Buttons({
			SMessageDialog::FButton(LOCTEXT("SyncNotCompatibleTitle_DismissText", "Dismiss"))
			.SetPrimary(true)
			});

	Dialog->ShowModal();
}

bool LoreSourceControlHandlers::CanCheckInChanges()
{
	return GLevelEditorModeTools().CanAutoSave();
}

/** Pairs of repository root and branch id, for every project whose local branch is archived on the server */
static TArray<TPair<FString, FString>> FindBranchesToUnarchive()
{
	TArray<TPair<FString, FString>> BranchesToUnarchive;
	for (const FString& ProjectDirectory : GetProjectDirectories())
	{
		const FString RepositoryRoot = LoreSourceControlUtils::FindRepositoryRoot(ProjectDirectory);
		const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(RepositoryRoot);
		if (IsBranchRemotelyArchived(RepositoryRoot, LocalBranchId))
		{
			BranchesToUnarchive.AddUnique(TPair<FString, FString>(RepositoryRoot, LocalBranchId));
		}
	}

	return BranchesToUnarchive;
}

static bool ShowUnarchiveOnCheckInDialog(TConstArrayView<TPair<FString, FString>> InBranchesToUnarchive)
{
	if (!LoreSourceControlUtils::CanPromptUser())
	{
		return true;
	}

	enum { Unarchive_Continue = 0, Unarchive_Cancel = 1 };

	TStringBuilder<4096> Builder;
	Builder.Append(LOCTEXT("UnarchiveOnCheckInMessage1", "The following branch(es) are currently archived on the server:\n").ToString());
	for (const TPair<FString, FString>& Entry : InBranchesToUnarchive)
	{
		const FString& RepositoryRoot = Entry.Key;
		const FString& LocalBranchId = Entry.Value;
		Builder.Append(FString::Printf(TEXT("- '%s' on '%s'\n"), *LoreSourceControlCached::GetBranchName(RepositoryRoot, LocalBranchId), *FPaths::GetCleanFilename(RepositoryRoot)));
	}
	Builder.Append(TEXT("\n"));
	Builder.Append(LOCTEXT("UnarchiveOnCheckInMessage2",
		"To commit your changes, the branch(es) must first be restored. "
		"If you continue, the branch(es) will be restored before committing the changes.\n\n"
		"Do you want to restore the branch(es) and continue?").ToString());

	const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
		.Title(LOCTEXT("UnarchiveOnCheckInTitle", "Target Branch is Archived"))
		.Message(FText::FromString(Builder.ToString()))
		.Icon(FAppStyle::GetBrush("Icons.WarningWithColor.Large"))
		.Buttons({
			SMessageDialog::FButton(LOCTEXT("UnarchiveOnCheckInDialog_ContinueText", "Restore and Continue"))
			.SetPrimary(true),
			SMessageDialog::FButton(LOCTEXT("UnarchiveOnCheckInDialog_CancelText", "Cancel"))
			});

	return Dialog->ShowModal(Unarchive_Cancel) == Unarchive_Continue;
}

void LoreSourceControlHandlers::CheckInChanges()
{
	if (bCheckInDialogOpen)
	{
		return;
	}

	const TArray<TPair<FString, FString>> BranchesToUnarchive = FindBranchesToUnarchive();
	if (!BranchesToUnarchive.IsEmpty())
	{
		if (!ShowUnarchiveOnCheckInDialog(BranchesToUnarchive))
		{
			return;
		}

		for (const TPair<FString, FString>& Entry : BranchesToUnarchive)
		{
			// UnarchiveBranch notifies its own failure
			if (!UnarchiveBranch(Entry.Key, Entry.Value))
			{
				return;
			}
		}
	}

	bCheckInDialogOpen = FSourceControlWindows::ChoosePackagesToCheckIn(FSourceControlWindowsOnCheckInComplete::CreateLambda(
		[](const FCheckinResultInfo&)
		{
			bCheckInDialogOpen = false;
		}
	));
}

bool LoreSourceControlHandlers::CanRestoreAsLatest()
{
	return GLevelEditorModeTools().CanAutoSave();
}

static bool ShowUnarchiveOnRestoreAsLatestDialog(const FString& InRepositoryRoot)
{
	if (!LoreSourceControlUtils::CanPromptUser())
	{
		return true;
	}

	enum { Unarchive_Continue = 0, Unarchive_Cancel = 1 };

	const FText Message = FText::Format(LOCTEXT("UnarchiveOnRestoreAsLatestMessage",
		"The branch '{0}' is currently archived on the server.\n\n"
		"To restore a revision as the latest, the branch must first be restored. "
		"If you continue, the branch will be restored before restoring the revision.\n\n"
		"Do you want to restore the branch and continue?"),
		FText::FromString(LoreSourceControlCached::GetLocalBranchName(InRepositoryRoot)));

	const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
		.Title(LOCTEXT("UnarchiveOnRestoreAsLatestTitle", "Target Branch is Archived"))
		.Message(Message)
		.Icon(FAppStyle::GetBrush("Icons.WarningWithColor.Large"))
		.Buttons({
			SMessageDialog::FButton(LOCTEXT("UnarchiveOnRestoreAsLatestDialog_ContinueText", "Restore and Continue"))
			.SetPrimary(true),
			SMessageDialog::FButton(LOCTEXT("UnarchiveOnRestoreAsLatestDialog_CancelText", "Cancel"))
			});

	return Dialog->ShowModal(Unarchive_Cancel) == Unarchive_Continue;
}

/** Lists, newest first, the revisions above the synced one on the local branch, which promoting it sets aside */
static bool FetchRevisionsToSkip(const FString& InRepositoryRoot, uint64 InSyncedNumber, TArray<TSharedPtr<FLoreBranchExplorerRevisionData>>& OutRevisions)
{
	const FString BranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
	const uint64 RemoteHeadNumber = LoreSourceControlCached::GetRevisionNumber(LoreSourceControlCached::GetBranchHeadIdRemote(InRepositoryRoot, BranchId));
	if (RemoteHeadNumber <= InSyncedNumber)
	{
		return true;
	}

	// Sequence numbers jump whenever a check-in merges a personal branch, so the range is only an upper bound
	// on how many revisions it holds. Asking for the whole of it in one request overshoots, never falls short.
	TSharedRef<FGetSubmittedChangelists> Operation = ISourceControlOperation::Create<FGetSubmittedChangelists>();
	Operation->SetBranch(BranchId);
	Operation->SetPaginationLimit(static_cast<int32>(RemoteHeadNumber - InSyncedNumber));
	if (FLoreSourceControlModule::Get().GetProvider().Execute(Operation, TArray<FString>{ InRepositoryRoot }) != ECommandResult::Succeeded)
	{
		return false;
	}

	for (const FSourceControlChangelistRef& Changelist : Operation->GetSubmittedChangelists())
	{
		// Past the branch point the history runs into the parent branch
		const FLoreSourceControlSnapshot& Snapshot = StaticCastSharedRef<FLoreSourceControlChangelist>(Changelist)->GetSnapshot();
		if (Snapshot.BranchId == BranchId && static_cast<uint64>(Snapshot.Sequence) > InSyncedNumber)
		{
			OutRevisions.Add(LoreSourceControlBranchExplorerUtils::MakeRevisionData(Snapshot));
		}
	}

	return true;
}

/** Returns false when the user cancels, otherwise the description they confirmed */
static bool ShowRestoreAsLatestDialog(uint64 InSyncedNumber, const TArray<TSharedPtr<FLoreBranchExplorerRevisionData>>& InRevisionsToSkip, FString& OutDescription)
{
	if (!LoreSourceControlUtils::CanPromptUser())
	{
		OutDescription = FText::Format(LOCTEXT("RestoreAsLatestDefaultDescription", "Restore revision {0} as Latest"), InSyncedNumber).ToString();
		return true;
	}

	TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(FText::Format(LOCTEXT("RestoreAsLatestWindowTitle", "Restore revision {0} as Latest"), InSyncedNumber))
		.SizingRule(ESizingRule::Autosized)
		.SupportsMaximize(false)
		.SupportsMinimize(false);

	TSharedRef<SLoreRestoreAsLatestWidget> RestoreAsLatestWidget = SNew(SLoreRestoreAsLatestWidget)
		.ParentWindow(Window)
		.Items(InRevisionsToSkip)
		.RevisionNumber(InSyncedNumber);

	Window->SetContent(RestoreAsLatestWidget);

	FSlateApplication::Get().AddModalWindow(Window, nullptr);

	OutDescription = RestoreAsLatestWidget->GetDescription().ToString();
	return RestoreAsLatestWidget->GetResult() == ERestoreAsLatestResults::RESTOREASLATEST_OK;
}

bool LoreSourceControlHandlers::RestoreAsLatest(const FString& InRepositoryRoot)
{
	const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
	if (IsBranchRemotelyArchived(InRepositoryRoot, LocalBranchId))
	{
		if (!ShowUnarchiveOnRestoreAsLatestDialog(InRepositoryRoot))
		{
			return false;
		}

		// UnarchiveBranch notifies its own failure
		if (!UnarchiveBranch(InRepositoryRoot, LocalBranchId))
		{
			return false;
		}
	}

	const uint64 SyncedNumber = LoreSourceControlCached::GetRevisionNumber(LoreSourceControlCached::GetLocalRevisionId(InRepositoryRoot));

	TArray<TSharedPtr<FLoreBranchExplorerRevisionData>> RevisionsToSkip;
	if (!FetchRevisionsToSkip(InRepositoryRoot, SyncedNumber, RevisionsToSkip))
	{
		// Promoting without showing which revisions get skipped would hide the consequence, so stop instead
		DisplaySourceControlOperationNotification(
			LOCTEXT("RestoreAsLatestRevisionsToSkipError", "Could not complete Restore as Latest because the revision list could not be retrieved. See the log for further information."), SNotificationItem::CS_Fail
		);
		return false;
	}

	FString Description;
	if (!ShowRestoreAsLatestDialog(SyncedNumber, RevisionsToSkip, Description))
	{
		return false;
	}

	ISourceControlProvider& SourceControlProvider = FLoreSourceControlModule::Get().GetProvider();
	if (!SourceControlProvider.IsAvailable())
	{
		return false;
	}

	TSharedRef<FRestore> PromoteOperation = ISourceControlOperation::Create<FRestore>();
	PromoteOperation->SetDescription(MoveTemp(Description));

	if (SourceControlProvider.Execute(PromoteOperation, TArray<FString>{ InRepositoryRoot }) == ECommandResult::Succeeded)
	{
		return true;
	}

	if (LoreSourceControlUtils::CanPromptUser())
	{
		const TArray<FString>& Tags = PromoteOperation->GetResultInfo().Tags;
		if (Tags.Contains(TEXT("HttpStatusCode.Conflict")))
		{
			FSourceControlWindows::FCheckedOutSetupInfo SetupInfo;
			SetupInfo.TitleText = LOCTEXT("RestoreAsLatestErrorTitle", "Restore as Latest failed");
			SetupInfo.MessageText = LOCTEXT("RestoreAsLatestLockedByOtherUserError", "Could not complete Restore as Latest because some of the affected files are locked by other users.\r\nAsk your team members to release their locks and try again.");
			SetupInfo.CloseText = LOCTEXT("RestoreAsLatestErrorOk", "Ok");

			FSourceControlWindows::PromptForCheckedOut(/*bUseSourceControlStateCache*/true, PromoteOperation->GetCheckedOut(), SetupInfo);
		}
		else if (Tags.Contains(TEXT("HttpStatusCode.NotAtLatest")))
		{
			DisplaySourceControlOperationNotification(
				LOCTEXT("RestoreAsLatestSnapshotStaleError", "Could not complete Restore as Latest because the latest known revision provided is no longer the most recent.\r\nPlease try again."), SNotificationItem::CS_Fail
			);
		}
		else
		{
			DisplaySourceControlOperationNotification(
				LOCTEXT("RestoreAsLatestGenericError", "Could not complete Restore as Latest. See the log for further information."), SNotificationItem::CS_Fail
			);
		}
	}

	return false;
}

#undef LOCTEXT_NAMESPACE