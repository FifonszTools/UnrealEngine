// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SLoreSourceControlBranchExplorer.h"
#include "LoreSourceControlBranchExplorer.h"
#include "ILoreSourceControlBranchExplorerRevisionDetailsController.h"
#include "LoreSourceControlBranchExplorerHooks.h"
#include "LoreSourceControlModuleMenuBuilder.h"
#include "LoreSourceControlWeb.h"
#include "SLoreSourceControlBranchExplorerRevisionHistory.h"
#include "SLoreSourceControlBranchExplorerRevisionDetails.h"
#include "SLoreSourceControlBranchExplorerSidebar.h"
#include "SLoreSourceControlBranchTree.h"
#include "SWebBrowser.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Notifications/SErrorText.h"
#include "Dialog/SCustomDialog.h"
#include "Fonts/UnicodeBlockRange.h"
#include "Internationalization/Regex.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "RevisionControlStyle/RevisionControlStyle.h"
#include "WebBrowserModule.h"
#include "Misc/CommandLine.h"
#include "IWebBrowserWindow.h"

DEFINE_LOG_CATEGORY_STATIC(LogLoreBranchExplorerWindow, Log, All);

#define LOCTEXT_NAMESPACE "SLoreSourceControlBranchExplorer"

namespace BranchExplorerUtil
{

/** Bounds of Revision Details beside the table, the minimum wins when the splitter is too narrow to honour both */
static constexpr float RevisionDetailsMinWidth = 320.f;
static constexpr float RevisionTableMinWidth = 500.f;

/** Narrower Branch Explorers use the vertical layout; a starting value, to be tuned with UX */
static constexpr float VerticalLayoutWidthThreshold = 800.f;

/** Unicode blocks the editor's font stack has real coverage for, beyond printable ASCII. */
static const EUnicodeBlockRange RenderableBranchNameBlocks[] =
{
	EUnicodeBlockRange::Latin1Supplement,
	EUnicodeBlockRange::LatinExtendedA,
	EUnicodeBlockRange::LatinExtendedB,
	EUnicodeBlockRange::LatinExtendedAdditional,
	EUnicodeBlockRange::GreekAndCoptic,
	EUnicodeBlockRange::Cyrillic,
	EUnicodeBlockRange::CyrillicSupplementary,
	EUnicodeBlockRange::Hiragana,
	EUnicodeBlockRange::Katakana,
	EUnicodeBlockRange::CJKUnifiedIdeographs,
	EUnicodeBlockRange::CJKUnifiedIdeographsExtensionA,
	EUnicodeBlockRange::HangulJamo,
	EUnicodeBlockRange::HangulCompatibilityJamo,
	EUnicodeBlockRange::HangulSyllables,
};

/** Returns whether every character is one the editor can actually draw. */
static bool IsRenderableBranchName(const FString& InString)
{
	for (const TCHAR Char : InString)
	{
		const int32 CharCode = Char;
		if (CharCode >= 0x20 && CharCode <= 0x7E)
		{
			continue;
		}

		bool bIsRenderable = false;
		for (const EUnicodeBlockRange Block : RenderableBranchNameBlocks)
		{
			if (FUnicodeBlockRange::GetUnicodeBlockRange(Block).GetRange().Contains(CharCode))
			{
				bIsRenderable = true;
				break;
			}
		}

		if (!bIsRenderable)
		{
			return false;
		}
	}

	return true;
}

/** Helper to determine the initial URL */
static FString GetInitialURL()
{
#if !UE_BUILD_SHIPPING
	FString InitialURL;
	if (FParse::Value(FCommandLine::Get(), TEXT("-BranchExplorerURL="), InitialURL))
	{
		return InitialURL;
	}
#endif

	return TEXT("lorefs://localhost/index.html");
}

} // namespace BranchExplorerUtil

enum class EBranchNameValidity
{
	Valid, // The branch name may be used
	Empty, // The branch name is empty
	TooLong, // The branch name is too long
	Invalid // The branch name is using invalid characters
};

/** What Revision Details showed before a revision link was followed, restored by Back */
struct FRevisionDetailsBackStep
{
	ELoreBranchExplorerView View = ELoreBranchExplorerView::RevisionHistory;
	/** The branch the revision was shown from, which can differ from its own, as a child branch shows its branch point */
	FString BranchId;
	FString RevisionId;
	/** Names the step in the Back tooltip */
	int64 RevisionNumber = 0;
};

/** CreateBranchDialog */
class FLoreBranchExplorerCreateBranchDialog : public TSharedFromThis<FLoreBranchExplorerCreateBranchDialog>
{
public:
	void Initialize(TSharedPtr<ILoreSourceControlBranchExplorerController> InController)
	{
		Controller = InController;
		RepositoryRoots = Controller->GetRepositoryRoots();
		RepositoryRootAutoSelect = Controller->GetRepositoryRoot();

		const FText TextTitle = LOCTEXT("CreateBranch_Title", "Create Branch");
		const FText TextConfirm = LOCTEXT("CreateBranch_Confirm", "Create Branch");
		const FText TextCancel = LOCTEXT("CreateBranch_Cancel", "Cancel");

		// Create and config buttons
		TArray<SCustomDialog::FButton> DialogButtons = TArray<SCustomDialog::FButton>();
		DialogButtons.EmplaceAt(ConfirmButtonIndex,
			SCustomDialog::FButton(TextConfirm, FSimpleDelegate(), SCustomDialog::EButtonRole::Confirm)
			.SetPrimary(true)
			.SetIsEnabled(TAttribute<bool>::CreateSP(this, &FLoreBranchExplorerCreateBranchDialog::IsFormValid)));
		DialogButtons.EmplaceAt(CancelButtonIndex,
			SCustomDialog::FButton(TextCancel, FSimpleDelegate(), SCustomDialog::EButtonRole::Cancel));

		SAssignNew(Dialog, SCustomDialog)
		.Title(TextTitle)
		.Buttons(DialogButtons)
		.GetWidgetToFocusOnActivate(FGetFocusWidget::CreateSPLambda(this, [this]() { return EditBox; }))
		.Content()
		[
			SNew(SBox)
			.MinDesiredWidth(500.f)
			.MaxDesiredWidth(500.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.Padding(8.0f, 0.0f, 8.0f, 0.0f)
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(LOCTEXT("CreateBranch_Message", "Enter the name of the new branch you want to create."))
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f)
				.AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SAssignNew(EditBox, SEditableTextBox)
						.MaximumLength(MaxBranchNameLength)
						.HintText(LOCTEXT("CreateBranch_BranchName_Hint", "Branch name"))
						.OnTextChanged_Lambda([this](const FText& NewText)
							{
								NewBranchName = NewText.ToString();
								OnBranchNameChanged();
							}
						)
					]
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f, 8.0f, 8.0f, 0.0f)
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(LOCTEXT("CreateBranch_OtherProjects_Heading", "Select one or more projects in which you want to create that branch."))
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f, 0.0f, 8.0f, 0.0f)
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(LOCTEXT("CreateBranch_OtherProjects_Subtitle", "Each selected project creates the branch from its current branch."))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f)
				.AutoHeight()
				[
					SNew(SComboButton)
					.ContentPadding(FMargin(6.0f, 2.0f))
					.IsEnabled_Lambda([this]() { return RepositoryRoots.Num() == RepositoryCanCreate.Num(); })
					.OnGetMenuContent(this, &FLoreBranchExplorerCreateBranchDialog::GenerateModuleListContextMenu)
					.ButtonContent()
					[
						SNew(STextBlock)
						.Text(this, &FLoreBranchExplorerCreateBranchDialog::GetModuleListText)
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
				+ SVerticalBox::Slot()
				.Padding(FMargin(8, 8, 8, 0))
				.AutoHeight()
				[
					SNew(SBorder)
					.Padding(5)
					[
						SAssignNew(Error, SErrorText)
					]
				]
			]
		];

		ValidateBranchName();
	}

public:
	void Show()
	{
		if (Dialog->ShowModal(CancelButtonIndex) == ConfirmButtonIndex)
		{
			OnCreateBranchClicked();
			Dialog.Reset();
		}
	}

private:
	void ValidateBranchName()
	{
		EBranchNameValidity NewValidity = EBranchNameValidity::Valid;
		FText NewValidityReason;

		if (NewBranchName.IsEmpty())
		{
			NewValidity = EBranchNameValidity::Empty;
			NewValidityReason = LOCTEXT("CreateBranchButton_EmptyName", "Enter a name for the new branch.");
		}
		else if (NewBranchName.Len() > MaxBranchNameLength)
		{
			NewValidity = EBranchNameValidity::TooLong;
			NewValidityReason = LOCTEXT("CreateBranchButton_NameTooLong", "Enter a shorter name for the new branch.");
		}
		else if (!BranchExplorerUtil::IsRenderableBranchName(NewBranchName))
		{
			NewValidity = EBranchNameValidity::Invalid;
			NewValidityReason = LOCTEXT("CreateBranchButton_NameNotRenderable", "This branch name contains characters that cannot be displayed. Use letters, numbers and basic punctuation.");
		}
		else
		{
			static const FString InvalidCharacters = TEXT("\t\r\n <>,?;:\"'\\|=*&^%$#@!~`");
			if (!FName::IsValidXName(NewBranchName, InvalidCharacters, &NewValidityReason))
			{
				NewValidity = EBranchNameValidity::Invalid;
			}
		}

		Validity = NewValidity;
		ValidityReason = NewValidityReason;

		OnErrorRefresh();
	}

	bool IsFormValid() const
	{
		return Validity == EBranchNameValidity::Valid
			&& RepositoryRoots.Num() == RepositoryCanCreate.Num()
			&& RepositoryRootsSelected.Num() > 0;
	}

	void OnErrorRefresh()
	{
		Error->SetError(GetErrorText());
	}

	void OnBranchNameChanged()
	{
		++CanCreateRequestId;

		RepositoryCanCreate.Empty();
		RepositoryCanCreateReason.Empty();

		if (CanCreateDelayTimer.IsValid())
		{
			Dialog->UnRegisterActiveTimer(CanCreateDelayTimer.ToSharedRef());
			CanCreateDelayTimer.Reset();
		}
		if (CanCreateProgressTimer.IsValid())
		{
			Dialog->UnRegisterActiveTimer(CanCreateProgressTimer.ToSharedRef());
			CanCreateProgressTimer.Reset();
		}

		ValidateBranchName();
		if (Validity != EBranchNameValidity::Valid)
		{
			return;
		}

		// When the user stops typing, call CanCreateBranchWithNameAsync for each repository root.
		CanCreateDelayTimer = Dialog->RegisterActiveTimer(0.4f,
			FWidgetActiveTimerDelegate::CreateSP(this, &FLoreBranchExplorerCreateBranchDialog::OnQueryBranchValidity)
		);
	}

	EActiveTimerReturnType OnQueryBranchValidity(double InCurrentTime, float InDeltaTime)
	{
		const uint32 RequestId = CanCreateRequestId;
		for (const FString& RepositoryRoot : RepositoryRoots)
		{
			Controller->CanCreateBranchWithNameAsync(RepositoryRoot, NewBranchName, FOnCanCreateBranch::CreateSPLambda(this,
				[this, RepositoryRoot, RequestId](bool bInCanCreateBranch, const FText& InErrorMessage)
				{
					OnQueryBranchValidityCompleted(RepositoryRoot, bInCanCreateBranch, InErrorMessage, RequestId);
				})
			);
		}

		// When the requests are in flight, we need to tick the controller so source control operations progress.
		CanCreateProgressTimer = Dialog->RegisterActiveTimer(0.0f,
			FWidgetActiveTimerDelegate::CreateSP(this, &FLoreBranchExplorerCreateBranchDialog::OnQueryBranchValidityProgress)
		);

		CanCreateDelayTimer.Reset();
		return EActiveTimerReturnType::Stop;
	}

	EActiveTimerReturnType OnQueryBranchValidityProgress(double InCurrentTime, float InDeltaTime)
	{
		if (RepositoryRoots.Num() == RepositoryCanCreate.Num())
		{
			CanCreateProgressTimer.Reset();
			return EActiveTimerReturnType::Stop;
		}
		else
		{
			Controller->TickSourceControl();
			return EActiveTimerReturnType::Continue;
		}
	}

	void OnQueryBranchValidityCompleted(const FString& InRepositoryRoot, bool bInCanCreateBranch, const FText& InErrorMessage, uint32 InRequestId)
	{
		if (InRequestId != CanCreateRequestId)
		{
			return;
		}

		if (!bInCanCreateBranch)
		{
			RepositoryRootsSelected.Remove(InRepositoryRoot);
		}
		else if (InRepositoryRoot == RepositoryRootAutoSelect)
		{
			RepositoryRootsSelected.Add(InRepositoryRoot);
		}

		RepositoryCanCreate.Add(InRepositoryRoot, bInCanCreateBranch);
		RepositoryCanCreateReason.Add(InRepositoryRoot, InErrorMessage);

		OnErrorRefresh();
	}

	void OnCreateBranchClicked()
	{
		for (const FString& RepositoryRoot : RepositoryRootsSelected)
		{
			Controller->CreateBranch(RepositoryRoot, NewBranchName, Controller->GetLocalBranchId(RepositoryRoot));
		}
	}

private:
	TSharedRef<SWidget> GenerateModuleListContextMenu()
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/false, nullptr);

		MenuBuilder.AddSearchWidget();
		MenuBuilder.BeginSection(NAME_None, LOCTEXT("CreateBranch_OtherProjects_SectionHeader", "Projects"));
		for (const FString& RepositoryRoot : RepositoryRoots)
		{
			bool bCanCreate = false;
			if (const bool* Value = RepositoryCanCreate.Find(RepositoryRoot))
			{
				bCanCreate = *Value;
			}
			FText CanCreateReason;
			if (const FText* Value = RepositoryCanCreateReason.Find(RepositoryRoot))
			{
				CanCreateReason = *Value;
			}

			const FText ModuleName = FText::FromString(FPaths::GetCleanFilename(RepositoryRoot));
			const FText ModuleBranchName = GetModuleBranchName(RepositoryRoot);
			const FText ModuleFromBranchLabel = ModuleBranchName.IsEmpty()
				? FText::GetEmpty()
				: FText::Format(LOCTEXT("CreateBranch_OtherProjects_FromBranch", "from {0}"), ModuleBranchName);

			MenuBuilder.AddMenuEntry(
				ModuleName,
				bCanCreate ? FText::FromString(RepositoryRoot) : CanCreateReason,
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateSPLambda(this,
						[this, RepositoryRoot]()
						{
							if (RepositoryRootsSelected.Contains(RepositoryRoot))
							{
								RepositoryRootsSelected.Remove(RepositoryRoot);

								// Once deselected, no longer auto add it.
								if (RepositoryRootAutoSelect == RepositoryRoot)
								{
									RepositoryRootAutoSelect.Empty();
								}
							}
							else
							{
								RepositoryRootsSelected.Add(RepositoryRoot);
							}

							OnErrorRefresh();
						}),
					FCanExecuteAction::CreateSPLambda(this, [bCanCreate]() { return bCanCreate; }),
					FIsActionChecked::CreateSPLambda(this,
						[this, RepositoryRoot]()
						{
							return RepositoryRootsSelected.Contains(RepositoryRoot);
						})
				),
				NAME_None,
				EUserInterfaceActionType::ToggleButton,
				NAME_None,
				ModuleFromBranchLabel);
		}
		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}

	FText GetModuleBranchName(const FString& InRepositoryRoot) const
	{
		return Controller->GetBranchDisplayName(InRepositoryRoot, Controller->GetBranchId(InRepositoryRoot));
	}

	FText GetModuleListText() const
	{
		if (RepositoryRootsSelected.Num() == 0)
		{
			return LOCTEXT("CreateBranch_OtherProjects_NoneSelected", "Select projects");
		}
		if (RepositoryRootsSelected.Num() == 1)
		{
			return FText::FromString(FPaths::GetCleanFilename(*RepositoryRootsSelected.FindArbitraryElement()));
		}

		FFormatNamedArguments Args;
		Args.Add(TEXT("Count"), RepositoryRootsSelected.Num());
		return FText::Format(LOCTEXT("CreateBranch_OtherProjects_SelectedCount", "{Count} {Count}|plural(one=project,other=projects) selected"), Args);
	}

	FText GetErrorText() const
	{
		if (Validity != EBranchNameValidity::Valid)
		{
			return ValidityReason;
		}

		if (RepositoryRoots.Num() != RepositoryCanCreate.Num())
		{
			return FText::GetEmpty();
		}

		if (RepositoryRootsSelected.Num() == 0)
		{
			return LOCTEXT("CreateBranch_NoProjectSelected", "Select at least one project to create the branch in.");
		}

		return FText::GetEmpty();
	}

private:
	TSharedPtr<ILoreSourceControlBranchExplorerController> Controller;
	TSharedPtr<SCustomDialog> Dialog;
	TSharedPtr<SErrorText> Error;
	TSharedPtr<SEditableTextBox> EditBox;

	TArray<FString> RepositoryRoots;
	TSet<FString> RepositoryRootsSelected;

	TMap<FString, bool> RepositoryCanCreate;
	TMap<FString, FText> RepositoryCanCreateReason;

	TSharedPtr<FActiveTimerHandle> CanCreateDelayTimer;
	TSharedPtr<FActiveTimerHandle> CanCreateProgressTimer;
	uint32 CanCreateRequestId = 0;

	FString RepositoryRootAutoSelect;
	FString NewBranchName;

	EBranchNameValidity Validity = EBranchNameValidity::Valid;
	FText ValidityReason;

private:
	const int32 ConfirmButtonIndex = 0;
	const int32 CancelButtonIndex = 1;
	const int32 MaxBranchNameLength = 64;
};

/** MergeBranchDialog */
class FLoreBranchExplorerMergeBranchDialog : public TSharedFromThis<FLoreBranchExplorerMergeBranchDialog>
{
public:
	void Initialize(TSharedPtr<ILoreSourceControlBranchExplorerController> InController, TSharedPtr<FLoreBranchExplorerBranchData> InLocalBranch)
	{
		Controller = InController;
		LocalBranch = InLocalBranch;

		BuildSourceBranchLists();

		// Allow only our current branch as merge target
		AvailableTargetBranches = { LocalBranch };

		// Set parent branch as the default selected target
		SelectedSourceBranch = Controller->GetBranchData(LocalBranch->ParentId);

		// Create and config buttons
		TArray<SCustomDialog::FButton> DialogButtons = TArray<SCustomDialog::FButton>();
		DialogButtons.EmplaceAt(ConfirmButtonIndex,
			SCustomDialog::FButton(LOCTEXT("MergeBranch_Confirm", "Merge"), FSimpleDelegate(), SCustomDialog::EButtonRole::Confirm)
			.SetPrimary(true)
			.SetIsEnabled(TAttribute<bool>::CreateSP(this, &FLoreBranchExplorerMergeBranchDialog::IsFormValid)));
		DialogButtons.EmplaceAt(CancelButtonIndex,
			SCustomDialog::FButton(LOCTEXT("MergeBranch_Cancel", "Cancel"), FSimpleDelegate(), SCustomDialog::EButtonRole::Cancel));

		const FText TextTitle = LOCTEXT("MergeBranch_Title", "Merge Branch From");
		const FText TextMessage = FText::Format(LOCTEXT("MergeBranch_Message", "Select the branch to merge into '{0}'.\n\nMerged changes will land on a personal backup first, so you can test them before committing them to the destination branch."), FText::FromString(LocalBranch->Name));

		SAssignNew(Dialog, SCustomDialog)
		.Title(TextTitle)
		.Buttons(DialogButtons)
		.Content()
		[
			SNew(SBox)
			.MinDesiredWidth(500.f)
			.MaxDesiredWidth(500.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.Padding(8.0f)
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(TextMessage)
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f, 8.0f, 8.0f, 5.0f)
				.AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("MergeBranch_FromLabel", "Merge from:"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(2.0f)
					[
						SNew(SComboButton)
						.ButtonContent()
						[
							SNew(STextBlock)
							.Text_Lambda([this]()
								{
									const FString Name = SelectedSourceBranch.IsValid() ? SelectedSourceBranch->Name : "";
									return FText::FromString(Name);
								}
							)
						]
						.MenuContent()
						[
							GenerateDropdownMenu().ToSharedRef()
						]
					]
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f, 0.0f, 8.0f, 8.0f)
				.AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("MergeBranch_ToLabel", "To:"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(2.0f)
					[
						SNew(SComboBox<TSharedPtr<FLoreBranchExplorerBranchData>>)
						.IsEnabled(false)
						.OptionsSource(&AvailableTargetBranches)
						.OnGenerateWidget_Lambda([](TSharedPtr<FLoreBranchExplorerBranchData> BranchData)
							{
								return SNew(STextBlock).Text(FText::FromString(*BranchData->Name));
							}
						)
						[
							SNew(STextBlock)
							.Text(FText::FromString(LocalBranch->Name))
						]
					]
				]
				+ SVerticalBox::Slot()
				.Padding(8.0f, 8.0f, 8.0f, 8.0f)
				.AutoHeight()
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]()
						{
							return (bArchiveSourceAfterMerge && CanArchiveSelectedSource())
								? ECheckBoxState::Checked
								: ECheckBoxState::Unchecked;
						})
					.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState)
						{
							bArchiveSourceAfterMerge = (NewState == ECheckBoxState::Checked);
						})
					.IsEnabled_Lambda([this]() { return CanArchiveSelectedSource(); })
					.ToolTipText_Lambda([this]()
						{
							FText Reason;
							if (!CanArchiveSelectedSource(&Reason))
							{
								return Reason;
							}
							return FText::Format(
								LOCTEXT("MergeBranch_ArchiveSource_Tooltip", "Archive '{0}' once the merge completes."),
								FText::FromString(SelectedSourceBranch->Name));
						})
					[
						SNew(STextBlock)
						.Text(LOCTEXT("MergeBranch_ArchiveSource", "Archive source branch after merge"))
						.ColorAndOpacity(FStyleColors::Foreground)
					]
				]
			]
		];
	}

public:
	void Show()
	{
		if (Dialog->ShowModal(CancelButtonIndex) == ConfirmButtonIndex)
		{
			OnMergeBranchClicked();
			Dialog.Reset();
		}
	}

private:
	bool IsFormValid() const
	{
		return SelectedSourceBranch.IsValid();
	}

	void OnMergeBranchClicked()
	{
		if (SelectedSourceBranch.IsValid())
		{
			const bool bArchiveSource = bArchiveSourceAfterMerge && CanArchiveSelectedSource();
			Controller->MergeBranch(SelectedSourceBranch.ToSharedRef(), bArchiveSource);
		}
	}

	void OnTargetBranchSelected(TSharedPtr<FLoreBranchExplorerBranchData> SelectedBranch)
	{
		SelectedSourceBranch = SelectedBranch;
	}

	bool CanArchiveSelectedSource(FText* OutReason = nullptr) const
	{
		return SelectedSourceBranch.IsValid()
			&& Controller->CanArchiveBranch(SelectedSourceBranch.ToSharedRef(), OutReason);
	}

	void BuildSourceBranchLists()
	{
		ChildSourceBranches.Empty();
		OtherSourceBranches.Empty();

		const TArray<TSharedPtr<FLoreBranchExplorerBranchData>>& BranchList = Controller->GetBranches();
		for (const TSharedPtr<FLoreBranchExplorerBranchData>& Branch : BranchList)
		{
			// Exclude parent branch too, as it will have its own section in the dropdown
			if (!Branch.IsValid() || Branch->Id == LocalBranch->Id || Branch->Id == LocalBranch->ParentId)
			{
				continue;
			}

			const bool bIsPersonalBranch = Branch->IsPersonal();
			const bool bIsArchivedBranch = Branch->bDeletedRemote;
			if (bIsPersonalBranch || bIsArchivedBranch)
			{
				continue;
			}

			if (Branch->HasParent(LocalBranch->Id))
			{
				ChildSourceBranches.Add(Branch);
			}
			else
			{
				OtherSourceBranches.Add(Branch);
			}
		}
		Algo::SortBy(ChildSourceBranches, [](const TSharedPtr<FLoreBranchExplorerBranchData>& Branch) { return Branch->Name; });
		Algo::SortBy(OtherSourceBranches, [](const TSharedPtr<FLoreBranchExplorerBranchData>& Branch) { return Branch->Name; });
	}

	TSharedPtr<SWidget> GenerateDropdownMenu()
	{
		FMenuBuilder MenuBuilder(true, nullptr);

		MenuBuilder.BeginSection(NAME_None, LOCTEXT("MergeBranch_DropdownParentHeader", "Parent"));
		TSharedPtr<FLoreBranchExplorerBranchData> Parent = Controller->GetBranchData(LocalBranch->ParentId);
		if (Parent.IsValid())
		{
			MenuBuilder.AddMenuEntry(
				FText::FromString(Parent->Name),
				FText(),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Parent]() { OnTargetBranchSelected(Parent); }))
			);
		}
		MenuBuilder.EndSection();

		if (ChildSourceBranches.Num() > 0)
		{
			MenuBuilder.BeginSection(NAME_None, LOCTEXT("MergeBranch_DropdownChildrenHeader", "Children"));
			for (const TSharedPtr<FLoreBranchExplorerBranchData>& Child : ChildSourceBranches)
			{
				MenuBuilder.AddMenuEntry(
					FText::FromString(Child->Name),
					FText(),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateSPLambda(this, [this, Child]() { OnTargetBranchSelected(Child); }))
				);
			}
			MenuBuilder.EndSection();
		}

		if (OtherSourceBranches.Num() > 0)
		{
			MenuBuilder.BeginSection(NAME_None, LOCTEXT("MergeBranch_DropdownOtherHeader", "Other branches"));
			for (const TSharedPtr<FLoreBranchExplorerBranchData>& Other : OtherSourceBranches)
			{
				MenuBuilder.AddMenuEntry(
					FText::FromString(Other->Name),
					FText(),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateSPLambda(this, [this, Other]() { OnTargetBranchSelected(Other); }))
				);
			}
			MenuBuilder.EndSection();
		}

		return MenuBuilder.MakeWidget();
	}

private:
	TSharedPtr<ILoreSourceControlBranchExplorerController> Controller;
	TSharedPtr<FLoreBranchExplorerBranchData> LocalBranch;
	TArray<TSharedPtr<FLoreBranchExplorerBranchData>> ChildSourceBranches;
	TArray<TSharedPtr<FLoreBranchExplorerBranchData>> OtherSourceBranches;
	TArray<TSharedPtr<FLoreBranchExplorerBranchData>> AvailableTargetBranches;

	TSharedPtr<SCustomDialog> Dialog;

	TSharedPtr<FLoreBranchExplorerBranchData> SelectedSourceBranch;

	/** Whether to archive the selected source branch once the merge succeeds */
	bool bArchiveSourceAfterMerge = false;

private:
	const int32 ConfirmButtonIndex = 0;
	const int32 CancelButtonIndex = 1;
};

/** Widget: BranchExplorer */
class SLoreSourceControlBranchExplorerWidget
	: public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SLoreSourceControlBranchExplorerWidget) {}

		SLATE_ARGUMENT(TSharedPtr<ILoreSourceControlBranchExplorerController>, Controller);
		SLATE_ARGUMENT(bool, bIsDrawer);

	SLATE_END_ARGS()

public:
	/**
	 * Constructs the Branch Explorer View.
	 *
	 * @param InArgs - Construction arguments.
	 */
	void Construct(const FArguments& InArgs)
	{
		Controller = InArgs._Controller;
		Controller->OnProviderAvailable().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlAvailable);
		Controller->OnProviderUnavailable().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlUnavailable);
		Controller->OnModuleChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlModuleChanged);
		Controller->OnBranchListChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchListChanged);
		Controller->OnBranchViewed().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchViewed);
		Controller->OnBranchSwitched().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchSwitched);
		Controller->OnBranchSynced().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchSynced);
		Controller->OnBranchCreated().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchCreated);
		Controller->OnBranchDeleted().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchDeleted);
		Controller->OnBranchCommitted().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchCommitted);
		Controller->OnBranchPushed().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlBranchPushed);
		Controller->OnCultureChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlCultureChanged);
		Controller->OnRewoundStateChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSourceControlRewoundStateChanged);
		Controller->OnViewSwitched().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnViewSwitched);
		Controller->OnViewRevisionChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnViewRevisionChanged);
		Controller->OnSelectedInGraph().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnSelectedInGraph);
		Controller->OnRevisionDetailsExpandedChanged().AddSP(this, &SLoreSourceControlBranchExplorerWidget::OnRevisionDetailsExpandedChanged);

		bIsDrawer = InArgs._bIsDrawer;

		SyncedRevisionLinkStyle = FAppStyle::Get().GetWidgetStyle<FHyperlinkStyle>("HoverOnlyHyperlink");
		SyncedRevisionLinkStyle.TextStyle.SetColorAndOpacity(FStyleColors::AccentBlue);
		SyncedRevisionLinkStyle.UnderlineStyle.Hovered.TintColor = FStyleColors::AccentBlue;

		ChildSlot
		[
			// Narrowest width the vertical layout is designed for; only a request, the hosting layout's own rules win
			SNew(SBox)
			.MinDesiredWidth(490.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.Padding(0.f)
				[
					MakeBranchExplorerView()
				]
				+ SVerticalBox::Slot()
				.Padding(0.f)
				[
					MakeNoRevisionControlView()
				]
			]
		];
	}

	/** Destructor */
	virtual ~SLoreSourceControlBranchExplorerWidget()
	{
		if (!IsEngineExitRequested())
		{
			DestroyWebBrowser();

			Controller->OnProviderAvailable().RemoveAll(this);
			Controller->OnProviderUnavailable().RemoveAll(this);
			Controller->OnModuleChanged().RemoveAll(this);
			Controller->OnBranchListChanged().RemoveAll(this);
			Controller->OnBranchViewed().RemoveAll(this);
			Controller->OnBranchSwitched().RemoveAll(this);
			Controller->OnBranchSynced().RemoveAll(this);
			Controller->OnBranchCreated().RemoveAll(this);
			Controller->OnBranchDeleted().RemoveAll(this);
			Controller->OnBranchCommitted().RemoveAll(this);
			Controller->OnBranchPushed().RemoveAll(this);
			Controller->OnCultureChanged().RemoveAll(this);
			Controller->OnRewoundStateChanged().RemoveAll(this);
			Controller->OnViewSwitched().RemoveAll(this);
			Controller->OnViewRevisionChanged().RemoveAll(this);
			Controller->OnSelectedInGraph().RemoveAll(this);
			Controller->OnRevisionDetailsExpandedChanged().RemoveAll(this);
		}
	}

	/** SWidget overrides */
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		const float Width = AllottedGeometry.GetLocalSize().X;
		UpdateLayout(Width);
		// Below this width New Branch, Merge From and Refresh View no longer fit with their labels
		bIsToolbarCompact = Width < 620.f;
	}

	virtual FReply OnKeyUp(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
	{
		FReply Reply = SCompoundWidget::OnKeyUp(MyGeometry, InKeyEvent);

		// F will focus on current revision
		if (IsAvailableLoreSourceControl() && !IsRevisionHistoryShown() && (InKeyEvent.GetKey() == EKeys::F))
		{
			OnFocusRequested();
			Reply = FReply::Handled();
		}

		return Reply;
	}

private:
	void CreateWebBrowser()
	{
		IWebBrowserModule& WebBrowserModule = IWebBrowserModule::Get();
		if (!IWebBrowserModule::IsAvailable() || !WebBrowserModule.IsWebModuleAvailable())
		{
			UE_LOGF(LogLoreBranchExplorerWindow, Error, "WebBrowserModule is unavailable.");
			return;
		}

		if (!LoreSourceControlWeb::RegisterUrcFileSystemCustomScheme())
		{
			UE_LOGF(LogLoreBranchExplorerWindow, Error, "Failed to register file system scheme.");
			return;
		}

		TSharedPtr<IWebBrowserWindow> WebBrowserWindow = WebBrowserModule.GetSingleton()->CreateBrowserWindow(FCreateBrowserWindowSettings());
		if (!WebBrowserWindow.IsValid())
		{
			UE_LOGF(LogLoreBranchExplorerWindow, Error, "Failed to create WebBrowser window.");
			return;
		}

		WebBrowser = SNew(SWebBrowser, WebBrowserWindow)
			.OnConsoleMessage_Raw(this, &SLoreSourceControlBranchExplorerWidget::HandleConsoleMessage)
			.ShowControls(false);

		Hooks = NewObject<ULoreSourceControlBranchExplorerHooks>();
		Hooks->AddToRoot();
		WebBrowser->BindUObject("ucs", Hooks, true);
		Hooks->Controller = Controller;
		Hooks->Layout = TAttribute<ELoreBranchExplorerLayout>::CreateSP(this, &SLoreSourceControlBranchExplorerWidget::GetLayout);
		Hooks->WebBrowser = WebBrowser;
		Hooks->WebBrowser->LoadURL(BranchExplorerUtil::GetInitialURL());

		WebBrowserContainer->SetContent(WebBrowser.ToSharedRef());
	}

	void DestroyWebBrowser()
	{
		if (Hooks != nullptr)
		{
			Hooks->WebBrowser = nullptr;
			Hooks->Controller = nullptr;
			Hooks->Layout = TAttribute<ELoreBranchExplorerLayout>();
		}

		if (WebBrowser.IsValid() && Hooks != nullptr)
		{
			WebBrowser->UnbindUObject("ucs", Hooks, true);
		}

		if (WebBrowser.IsValid())
		{
			WebBrowser.Reset();
		}

		if (Hooks != nullptr)
		{
			Hooks->RemoveFromRoot();
			Hooks = nullptr;
		}

		WebBrowserContainer->SetContent(SNullWidget::NullWidget);
	}

	/** Keeps Revision Details beside the table between their minimum width and what the table leaves them */
	float ClampRevisionDetailsWidth(float InWidth) const
	{
		const float SplitterWidth = Splitter.IsValid() ? Splitter->GetCachedGeometry().GetLocalSize().X : 0.f;
		const float MaxWidth = FMath::Max(SplitterWidth - BranchExplorerUtil::RevisionTableMinWidth, BranchExplorerUtil::RevisionDetailsMinWidth);

		return FMath::Clamp(InWidth, BranchExplorerUtil::RevisionDetailsMinWidth, MaxWidth);
	}

	/** In the vertical layout Revision Details overlay the history's Date and Author columns, or half of the graph */
	FOptionalSize GetOverlaidRevisionDetailsWidth() const
	{
		const float HalfWidth = DetailsArea->GetCachedGeometry().GetLocalSize().X * 0.5f;
		return IsRevisionHistoryShown()
			? RevisionHistory->GetDateColumnToEdgeWidth().Get(HalfWidth)
			: HalfWidth;
	}

	EVisibility GetRevisionDetailsVisibility(ELoreBranchExplorerLayout InLayout) const
	{
		return Controller->IsRevisionDetailsExpanded() && Layout == InLayout ? EVisibility::Visible : EVisibility::Collapsed;
	}

	bool IsRevisionHistoryShown() const
	{
		return Controller->GetCurrentView() == ELoreBranchExplorerView::RevisionHistory;
	}

	ELoreBranchExplorerLayout GetLayout() const
	{
		return Layout;
	}

	/** Each explorer, drawer or docked tab, has its own width and so its own layout */
	void UpdateLayout(float InWidth)
	{
		const ELoreBranchExplorerLayout NewLayout = InWidth < BranchExplorerUtil::VerticalLayoutWidthThreshold
			? ELoreBranchExplorerLayout::Vertical
			: ELoreBranchExplorerLayout::Horizontal;
		if (NewLayout == Layout)
		{
			return;
		}

		Layout = NewLayout;
		UE_LOGF(LogLoreBranchExplorerWindow, Verbose, "Layout switched to %ls at width %.0f", Layout == ELoreBranchExplorerLayout::Vertical ? TEXT("vertical") : TEXT("horizontal"), InWidth);
		RefreshToolbar();

		// One Revision Details, moved between the side of the table and the overlay so it keeps its state
		const bool bIsVertical = Layout == ELoreBranchExplorerLayout::Vertical;
		(bIsVertical ? SideRevisionDetailsBox : OverlaidRevisionDetailsBox)->SetContent(SNullWidget::NullWidget);
		(bIsVertical ? OverlaidRevisionDetailsBox : SideRevisionDetailsBox)->SetContent(RevisionDetails.ToSharedRef());

		if (Hooks != nullptr)
		{
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("layoutChanged"), Layout);
		}
	}

	FReply OnRevisionDetailsSidebarClicked()
	{
		const bool bExpand = !Controller->IsRevisionDetailsExpanded();

		// Along the history its list owns the selection
		if (bExpand && Controller->GetCurrentView() == ELoreBranchExplorerView::BranchGraph && Controller->GetSelectedRevisionId().IsEmpty())
		{
			const FString RepositoryRoot = Controller->GetRepositoryRoot();
			Controller->SelectRevision(Controller->GetLocalBranchId(RepositoryRoot), Controller->GetCurrentLocalRevisionId(RepositoryRoot));
		}
		Controller->SetRevisionDetailsExpanded(bExpand);
		return FReply::Handled();
	}

	/** Widgets */

	TSharedRef<SWidget> MakeTopPanel()
	{
		ModuleSwitcher = MakeModuleSwitcher();
		SAssignNew(BranchTree, SLoreSourceControlBranchTree)
			.Controller(Controller)
			.Panel(SharedThis(this));
		SyncedBranchIndicator = MakeSyncedBranchIndicator();
		ViewSwitcher = MakeViewSwitcher();
		FilterDropDown = MakeFilterDropDown();
		NewBranchButton = MakeNewBranchButton();
		MergeBranchButton = MakeMergeBranchButton();
		RefreshViewButton = MakeRefreshViewButton();
		if (bIsDrawer)
		{
			DockInLayoutButton = MakeDockInLayoutButton();
		}

		TSharedRef<SWidget> TopPanel = SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("Brushes.Panel"))
			.Padding(0.f)
			[
				SAssignNew(ToolbarContainer, SBox)
			];

		RefreshToolbar();
		return TopPanel;
	}

	/** Lays the toolbar widgets out in one row, or in two in the vertical layout; the widgets are kept, only their rows are rebuilt */
	void RefreshToolbar()
	{
		const auto AddSeparator = [](TSharedRef<SHorizontalBox> HorizontalBox)
			{
				HorizontalBox->AddSlot()
				.AutoWidth()
				[
					SNew(SSeparator)
					.SeparatorImage(FAppStyle::Get().GetBrush("Brushes.Background"))
					.Thickness(1.f)
					.Orientation(EOrientation::Orient_Vertical)
				];
			};

		// Buttons pad their content by 6, so a 2 slot padding keeps their content 8 away from the separators
		const auto AddButton = [](TSharedRef<SHorizontalBox> HorizontalBox, const TSharedPtr<SWidget>& InButton)
			{
				HorizontalBox->AddSlot().AutoWidth().Padding(2.f, 0.f).VAlign(VAlign_Center)[InButton.ToSharedRef()];
			};

		const auto AddBranchWidgets = [this, &AddButton, &AddSeparator](TSharedRef<SHorizontalBox> HorizontalBox)
			{
				AddButton(HorizontalBox, ModuleSwitcher);
				AddSeparator(HorizontalBox);
				HorizontalBox->AddSlot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f).VAlign(VAlign_Center)[BranchTree.ToSharedRef()];
				HorizontalBox->AddSlot().FillWidth(1.f).Padding(8.f, 0.f).HAlign(HAlign_Left).VAlign(VAlign_Center)[SyncedBranchIndicator.ToSharedRef()];
			};

		const auto AddActionButtons = [this, &AddButton, &AddSeparator](TSharedRef<SHorizontalBox> HorizontalBox)
			{
				AddButton(HorizontalBox, FilterDropDown);
				AddSeparator(HorizontalBox);
				AddButton(HorizontalBox, NewBranchButton);
				AddSeparator(HorizontalBox);
				AddButton(HorizontalBox, MergeBranchButton);
				AddSeparator(HorizontalBox);
				AddButton(HorizontalBox, RefreshViewButton);
			};

		if (Layout == ELoreBranchExplorerLayout::Vertical)
		{
			TSharedRef<SHorizontalBox> BranchRow = SNew(SHorizontalBox);
			AddBranchWidgets(BranchRow);
			if (DockInLayoutButton.IsValid())
			{
				AddButton(BranchRow, DockInLayoutButton);
			}

			// The view tabs take the free space, which keeps the buttons on the right edge
			TSharedRef<SHorizontalBox> ActionRow = SNew(SHorizontalBox);
			ActionRow->AddSlot().FillWidth(1.f).Padding(8.f, 0.f).HAlign(HAlign_Left).VAlign(VAlign_Center)[ViewSwitcher.ToSharedRef()];
			AddActionButtons(ActionRow);

			ToolbarContainer->SetContent(
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.HeightOverride(36.f)
					[
						BranchRow
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.HeightOverride(36.f)
					[
						ActionRow
					]
				]);
			return;
		}

		TSharedRef<SHorizontalBox> HorizontalBox = SNew(SHorizontalBox);
		AddBranchWidgets(HorizontalBox);
		HorizontalBox->AddSlot().AutoWidth().Padding(8.f, 0.f).VAlign(VAlign_Center)[ViewSwitcher.ToSharedRef()];
		AddActionButtons(HorizontalBox);
		AddSeparator(HorizontalBox);
		if (DockInLayoutButton.IsValid())
		{
			AddButton(HorizontalBox, DockInLayoutButton);
		}

		ToolbarContainer->SetContent(
			SNew(SBox)
			.HeightOverride(40.f)
			[
				HorizontalBox
			]);
	}

	/** Collapsed in a narrow toolbar, where the buttons show only their icons */
	EVisibility GetToolbarButtonLabelVisibility() const
	{
		return bIsToolbarCompact ? EVisibility::Collapsed : EVisibility::Visible;
	}

	/** The button's description, led by its name while the toolbar shows only its icon */
	FText GetToolbarButtonToolTip(const FText& InLabel, const FText& InDescription) const
	{
		return bIsToolbarCompact
			? FText::Format(LOCTEXT("ToolbarButton_CompactTooltip", "{0}\n{1}"), InLabel, InDescription)
			: InDescription;
	}

	TSharedRef<SWidget> MakeModuleSwitcher()
	{
		return SNew(SComboButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(FMargin(4.f, 2.f))
			.HasDownArrow(false)
			.OnGetMenuContent(this, &SLoreSourceControlBranchExplorerWidget::GenerateModuleListDropdownMenu)
			.ButtonContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.HAlign(HAlign_Center)
				[
					SNew(SImage)
					.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.BranchExplorer.Main"))
					.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetModuleSwitcherIconVisibility)
					.ColorAndOpacity(FStyleColors::AccentBlue)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(FMargin(5, 0, 0, 0))
				[
					SNew(STextBlock)
					.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
					.Text(this, &SLoreSourceControlBranchExplorerWidget::GetModuleSwitcherText)
					.ToolTipText(this, &SLoreSourceControlBranchExplorerWidget::GetModuleSwitcherToolTip)
					.ColorAndOpacity(FStyleColors::AccentBlue)
				]
			];
	}

	/** "Synced to: <branch>@<rev>", a link back to that revision while another branch is viewed */
	TSharedRef<SWidget> MakeSyncedBranchIndicator()
	{
		return SNew(SHorizontalBox)
			.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetSyncedBranchIndicatorVisibility)
			.ToolTipText(this, &SLoreSourceControlBranchExplorerWidget::GetSyncedBranchIndicatorToolTip)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("SyncedBranchIndicator_Label", "Synced to:"))
			]
			// Shrinks rather than grows, so a long name ends in an ellipsis and the link stays as wide as its text
			+ SHorizontalBox::Slot()
			.FillContentWidth(0.f, 1.f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(this, &SLoreSourceControlBranchExplorerWidget::GetSyncedRevisionText)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.Visibility_Lambda([this]() { return IsShowingSyncedRevision() ? EVisibility::Visible : EVisibility::Collapsed; })
			]
			+ SHorizontalBox::Slot()
			.FillContentWidth(0.f, 1.f)
			.VAlign(VAlign_Center)
			[
				SNew(SHyperlink)
				.Style(&SyncedRevisionLinkStyle)
				.Text(this, &SLoreSourceControlBranchExplorerWidget::GetSyncedRevisionText)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.OnNavigate(this, &SLoreSourceControlBranchExplorerWidget::GoToSyncedRevision)
				.Visibility_Lambda([this]() { return IsShowingSyncedRevision() ? EVisibility::Collapsed : EVisibility::Visible; })
			];
	}

	TSharedRef<SWidget> MakeViewSwitcher()
	{
		return SNew(SSegmentedControl<ELoreBranchExplorerView>)
			.Value_Lambda(
				[this]()
				{
					return Controller->GetCurrentView();
				})
			.OnValueChanged_Lambda(
				[this](ELoreBranchExplorerView InView)
				{
					// The graph opens with Revision Details on the synced revision, whatever the history had selected
					if (InView == ELoreBranchExplorerView::BranchGraph && Controller->GetCurrentView() != ELoreBranchExplorerView::BranchGraph)
					{
						const FString RepositoryRoot = Controller->GetRepositoryRoot();
						Controller->SelectRevision(Controller->GetLocalBranchId(RepositoryRoot), Controller->GetCurrentLocalRevisionId(RepositoryRoot));
					}
					Controller->SwitchView(InView);
				})
			+ SSegmentedControl<ELoreBranchExplorerView>::Slot(ELoreBranchExplorerView::RevisionHistory)
			.Text(LOCTEXT("RevisionHistoryView", "Revision History"))
			+ SSegmentedControl<ELoreBranchExplorerView>::Slot(ELoreBranchExplorerView::BranchGraph)
			.Text(LOCTEXT("BranchGraphView", "Branch Graph"));
	}

	void OnShowRevisionInOtherView(const FString& InBranchId, const FString& InRevisionId)
	{
		const ELoreBranchExplorerView OtherView = Controller->GetCurrentView() == ELoreBranchExplorerView::BranchGraph
			? ELoreBranchExplorerView::RevisionHistory
			: ELoreBranchExplorerView::BranchGraph;
		Controller->ShowRevisionInView(OtherView, InBranchId, InRevisionId);
	}

	TSharedRef<SWidget> MakeNewBranchButton()
	{
		const FText Label = LOCTEXT("NewBranchButton", "New Branch");
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.IsEnabled_Lambda(
				[this]()
				{
					for (const FString& RepositoryRoot : Controller->GetRepositoryRoots())
					{
						if (Controller->CanCreateBranch(RepositoryRoot))
						{
							return true;
						}
					}
					return false;
				})
			.ToolTipText_Lambda([this, Label]() { return GetToolbarButtonToolTip(Label, LOCTEXT("NewBranchButton_Tooltip", "Create a new branch")); })
			.OnClicked(this, &SLoreSourceControlBranchExplorerWidget::OnCreateBranchClicked)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.HAlign(HAlign_Center)
				[
					SNew(SImage)
					.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.BranchExplorer.NewBranch"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(FMargin(5, 0, 0, 0))
				[
					SNew(STextBlock)
					.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
					.Text(Label)
					.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetToolbarButtonLabelVisibility)
				]
			];
	}

	TSharedRef<SWidget> MakeMergeBranchButton()
	{
		const FText Label = LOCTEXT("MergeBranchButton", "Merge From");
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.OnClicked(this, &SLoreSourceControlBranchExplorerWidget::OnMergeBranchClicked)
			.IsEnabled_Lambda([this]() { return Controller->CanMergeBranch(nullptr); })
			.ToolTipText_Lambda([this, Label]() { return GetToolbarButtonToolTip(Label, LOCTEXT("MergeBranchButton_Tooltip", "Merge changes from another branch into current branch")); })
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.HAlign(HAlign_Center)
				[
					SNew(SImage)
					.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.BranchExplorer.Merge"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(FMargin(5, 0, 0, 0))
				[
					SNew(STextBlock)
					.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
					.Text(Label)
					.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetToolbarButtonLabelVisibility)
				]
			];
	}

	TSharedRef<SWidget> MakeRefreshViewButton()
	{
		const FText Label = LOCTEXT("RefreshViewButton", "Refresh View");
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.OnClicked(this, &SLoreSourceControlBranchExplorerWidget::OnRefreshViewClicked)
			// Disabled rather than hidden, so the toolbar doesn't shift when switching views
			.IsEnabled_Lambda([this]() { return !IsRevisionHistoryShown(); })
			.ToolTipText_Lambda([this, Label]() { return GetToolbarButtonToolTip(Label, LOCTEXT("RefreshViewButton_Tooltip", "Refresh the graph view")); })
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.HAlign(HAlign_Center)
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.Refresh"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(FMargin(5, 0, 0, 0))
				[
					SNew(STextBlock)
					.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
					.Text(Label)
					.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetToolbarButtonLabelVisibility)
				]
			];
	}

	TSharedRef<SWidget> MakeFilterDropDown()
	{
		static const FSlateRoundedBoxBrush FilterActiveDotBrush(FStyleColors::AccentRed, 3.f);

		return SNew(SComboButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			// Only ever an icon, so its tooltip names it
			.ToolTipText(LOCTEXT("FilterButton_Tooltip", "Filter"))
			.ButtonContent()
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.filter"))
				]
				+ SOverlay::Slot()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Top)
				[
					SNew(SImage)
					.Visibility_Lambda([this]() { return IsHistoryDateFiltered() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
					.Image(&FilterActiveDotBrush)
					.DesiredSizeOverride(FVector2D(6.f, 6.f))
				]
			]
			// Built on open, as each view has its own filters
			.OnGetMenuContent(this, &SLoreSourceControlBranchExplorerWidget::GenerateFilterMenuContent);
	}

	/** Only the filters of the view shown count, the date range applies to Revision History alone */
	bool IsHistoryDateFiltered() const
	{
		return Controller->GetCurrentView() == ELoreBranchExplorerView::RevisionHistory
			&& Controller->GetViewFilter()->DateRange != ELoreBranchExplorerDateRange::AllDates;
	}

	TSharedRef<SWidget> MakeDockInLayoutButton()
	{
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ToolTipText(LOCTEXT("DockButton_Tooltip", "Docks this branch explorer in the current layout."))
			.ContentPadding(FMargin(1.f, 0.f))
			.OnClicked(this, &SLoreSourceControlBranchExplorerWidget::OnDockInLayoutButtonClicked)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f)
				[
					SNew(SImage)
					.ColorAndOpacity(FSlateColor::UseForeground())
					.Image(FAppStyle::Get().GetBrush("Icons.Layout"))
				]
				+ SHorizontalBox::Slot()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("DockButton", "Dock in Layout"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
	}

	TSharedRef<SWidget> MakeBranchExplorerView()
	{
		constexpr float SplitterHandleSize = 1.0f;
		constexpr float SplitterGrabSize = 8.0f;

		const FSlateBrush* DividerBrush = FAppStyle::Get().GetBrush("Brushes.Background");

		SAssignNew(RevisionDetails, SLoreSourceControlBranchExplorerRevisionDetails)
			.Controller(Controller)
			.Layout(this, &SLoreSourceControlBranchExplorerWidget::GetLayout)
			.OnShowRevisionInOtherView(this, &SLoreSourceControlBranchExplorerWidget::OnShowRevisionInOtherView)
			.OnFollowRevisionLink(this, &SLoreSourceControlBranchExplorerWidget::FollowRevisionLink)
			.BackToolTip(this, &SLoreSourceControlBranchExplorerWidget::GetBackToolTip)
			.OnGoBack(this, &SLoreSourceControlBranchExplorerWidget::GoBack);

		TSharedRef<SWidget> Result = SNew(SVerticalBox)
			.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetBranchExplorerViewVisibility)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				MakeTopPanel()
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SSeparator)
				.SeparatorImage(DividerBrush)
				.Thickness(1.f)
				.Orientation(EOrientation::Orient_Horizontal)
			]
			+ SVerticalBox::Slot()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SAssignNew(DetailsArea, SOverlay)
					+ SOverlay::Slot()
					[
						SAssignNew(Splitter, SSplitter)
						.Orientation(EOrientation::Orient_Horizontal)
						.PhysicalSplitterHandleSize(SplitterHandleSize)
						.HitDetectionSplitterHandleSize(SplitterGrabSize)
						+ SSplitter::Slot()
						[
							// The graph stays laid out under the history, so the CEF loads and fits at its real size
							SNew(SOverlay)
							+ SOverlay::Slot()
							[
								SAssignNew(WebBrowserContainer, SBox)
								.Visibility_Lambda([this]() { return IsRevisionHistoryShown() ? EVisibility::HitTestInvisible : EVisibility::Visible; })
							]
							+ SOverlay::Slot()
							[
								SAssignNew(RevisionHistory, SLoreSourceControlBranchExplorerRevisionHistory)
								.Controller(Controller)
								.Layout(this, &SLoreSourceControlBranchExplorerWidget::GetLayout)
								.Visibility_Lambda([this]() { return IsRevisionHistoryShown() ? EVisibility::Visible : EVisibility::Collapsed; })
							]
						]
						// Collapsed in the vertical layout, which also removes the resize handle
						+ SSplitter::Slot()
						.SizeRule(SSplitter::ESizeRule::SizeToContent)
						.MinSize(BranchExplorerUtil::RevisionDetailsMinWidth)
						.Resizable(true)
						.OnSlotResized_Lambda([this](float InWidth) { RevisionDetailsWidth = ClampRevisionDetailsWidth(InWidth); })
						[
							SAssignNew(SideRevisionDetailsBox, SBox)
							.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetRevisionDetailsVisibility, ELoreBranchExplorerLayout::Horizontal)
							.WidthOverride_Lambda([this]() { return FOptionalSize(ClampRevisionDetailsWidth(RevisionDetailsWidth)); })
							[
								RevisionDetails.ToSharedRef()
							]
						]
					]
					+ SOverlay::Slot()
					.HAlign(HAlign_Right)
					[
						SNew(SBox)
						.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetRevisionDetailsVisibility, ELoreBranchExplorerLayout::Vertical)
						.WidthOverride(this, &SLoreSourceControlBranchExplorerWidget::GetOverlaidRevisionDetailsWidth)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								SNew(SSeparator)
								.SeparatorImage(DividerBrush)
								.Thickness(1.f)
								.Orientation(EOrientation::Orient_Vertical)
							]
							+ SHorizontalBox::Slot()
							.FillWidth(1.f)
							[
								SAssignNew(OverlaidRevisionDetailsBox, SBox)
							]
						]
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SSeparator)
					.SeparatorImage(DividerBrush)
					.Thickness(1.f)
					.Orientation(EOrientation::Orient_Vertical)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SLoreSourceControlBranchExplorerSidebar)
					.Label(LOCTEXT("RevisionDetailsSidebar", "Revision Details"))
					.IsPanelExpanded_Lambda([this]() { return Controller->IsRevisionDetailsExpanded(); })
					.OnClicked(this, &SLoreSourceControlBranchExplorerWidget::OnRevisionDetailsSidebarClicked)
				]
			];

		if (IsAvailableLoreSourceControl())
		{
			CreateWebBrowser();
		}

		return Result;
	}

	/** Constructs the empty view, visible when there is no revision control */
	TSharedRef<SWidget> MakeNoRevisionControlView()
	{
		return SNew(SVerticalBox)
			.Visibility(this, &SLoreSourceControlBranchExplorerWidget::GetNoRevisionControlViewVisibility)
			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("NoRevisionControl", "Connect to Lore."))
				]
			];
	}

	TSharedRef<SWidget> GenerateFilterMenuContent()
	{
		if (Controller->GetCurrentView() == ELoreBranchExplorerView::RevisionHistory)
		{
			return GenerateHistoryFilterMenuContent();
		}
		return GenerateGraphFilterMenuContent();
	}

	TSharedRef<SWidget> GenerateGraphFilterMenuContent()
	{
		FMenuBuilder MenuBuilder(true, nullptr);
		TSharedRef<FLoreBranchExplorerFilter> ViewFilter = Controller->GetViewFilter();
		const TArray<FLoreBranchExplorerUserData> PersonalBranchOwners = Controller->GetPersonalBranchOwners();

		MenuBuilder.BeginSection(NAME_None, LOCTEXT("FilterBranches_SectionHeader", "Automatic personal branches"));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ResetFilters_Label", "Reset filters"),
			SLoreSourceControlBranchTree::IsBranchListLocalOnly()
				? LOCTEXT("ResetFilters_LocalOnly_Tooltip", "Unavailable")
				: LOCTEXT("ResetFilters_Tooltip", "Reset filters to default values"),
			FSlateIcon(FRevisionControlStyleManager::Get().GetStyleSetName(), "RevisionControl.Filter.ResetToDefault"),
			FUIAction(
				FExecuteAction::CreateSPLambda(this, [this, ViewFilter]()
					{
						ViewFilter->bShowAllPersonalBranches = false;
						ViewFilter->ShownPersonalBranchOwners.Empty();
						OnViewFilterChanged();
					}
				),
				FCanExecuteAction::CreateSPLambda(this, []() { return !SLoreSourceControlBranchTree::IsBranchListLocalOnly(); })
			),
			NAME_None,
			EUserInterfaceActionType::CollapsedButton);

		// Built from the entry's parameters, as only a submenu that returns its own widget can be given a fixed width
		FMenuEntryParams PersonalBranchesEntry;
		PersonalBranchesEntry.LabelOverride = LOCTEXT("PersonalBranchShowAll_Label", "Show Personal Branches");
		PersonalBranchesEntry.ToolTipOverride = SLoreSourceControlBranchTree::IsBranchListLocalOnly()
			? LOCTEXT("PersonalBranchShowAll_LocalOnly_Tooltip", "Unavailable")
			: LOCTEXT("PersonalBranchShowAll_Tooltip", "Show other team member's personal branches");
		PersonalBranchesEntry.MenuBuilder = FOnGetContent::CreateSP(this, &SLoreSourceControlBranchExplorerWidget::MakeUsersFilterSubmenu);
		PersonalBranchesEntry.bIsSubMenu = true;
		PersonalBranchesEntry.UserInterfaceActionType = EUserInterfaceActionType::ToggleButton;
		PersonalBranchesEntry.DirectActions = FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, ViewFilter, PersonalBranchOwners]()
				{
					ViewFilter->bShowAllPersonalBranches = !ViewFilter->bShowAllPersonalBranches;
					ViewFilter->ShownPersonalBranchOwners.Empty();
					OnViewFilterChanged();
				}),
			FCanExecuteAction::CreateSPLambda(this, []() { return !SLoreSourceControlBranchTree::IsBranchListLocalOnly(); }),
			FGetActionCheckState::CreateSPLambda(this, [ViewFilter, PersonalBranchOwners]()
				{
					if (ViewFilter->bShowAllPersonalBranches)
					{
						return ECheckBoxState::Checked;
					}
					else if (ViewFilter->ShownPersonalBranchOwners.Num() > 0)
					{
						return ECheckBoxState::Undetermined;
					}
					return ECheckBoxState::Unchecked;
				}));
		MenuBuilder.AddMenuEntry(PersonalBranchesEntry);

		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}

	TSharedRef<SWidget> GenerateHistoryFilterMenuContent()
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);
		const TSharedRef<FLoreBranchExplorerFilter> ViewFilter = Controller->GetViewFilter();

		MenuBuilder.BeginSection(NAME_None, LOCTEXT("DateRange_SectionHeader", "Date range"));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ResetFilters_Label", "Reset filters"),
			LOCTEXT("ResetDateRange_Tooltip", "Show revisions of all dates"),
			FSlateIcon(FRevisionControlStyleManager::Get().GetStyleSetName(), "RevisionControl.Filter.ResetToDefault"),
			FUIAction(FExecuteAction::CreateSPLambda(this, [ViewFilter]()
				{
					ViewFilter->DateRange = ELoreBranchExplorerDateRange::AllDates;
				})),
			NAME_None,
			EUserInterfaceActionType::CollapsedButton);

		// Bound, as a click on the radio button itself keeps the menu open
		MenuBuilder.AddSubMenu(
			TAttribute<FText>::CreateSPLambda(this, [ViewFilter]()
				{
					return SLoreSourceControlBranchExplorerRevisionHistory::GetDateRangeLabel(ViewFilter->DateRange);
				}),
			LOCTEXT("DateRange_Tooltip", "Show only the revisions made in a date range"),
			FNewMenuDelegate::CreateSP(this, &SLoreSourceControlBranchExplorerWidget::GenerateDateRangeSubmenu),
			/*bInOpenSubMenuOnClick=*/false,
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Calendar"));

		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}

	void GenerateDateRangeSubmenu(FMenuBuilder& MenuBuilder)
	{
		const TSharedRef<FLoreBranchExplorerFilter> ViewFilter = Controller->GetViewFilter();

		MenuBuilder.BeginSection(NAME_None, LOCTEXT("DateRange_SectionHeader", "Date range"));

		// All dates is left out, Reset filters brings it back
		for (const ELoreBranchExplorerDateRange Range : {
			ELoreBranchExplorerDateRange::LastDay,
			ELoreBranchExplorerDateRange::Last2Days,
			ELoreBranchExplorerDateRange::Last3Days,
			ELoreBranchExplorerDateRange::LastWeek,
			ELoreBranchExplorerDateRange::Last2Weeks,
			ELoreBranchExplorerDateRange::LastMonth,
			ELoreBranchExplorerDateRange::Last3Months,
			ELoreBranchExplorerDateRange::Last6Months,
			ELoreBranchExplorerDateRange::LastYear })
		{
			MenuBuilder.AddMenuEntry(
				SLoreSourceControlBranchExplorerRevisionHistory::GetDateRangeLabel(Range),
				FText::GetEmpty(),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateSPLambda(this, [ViewFilter, Range]()
						{
							ViewFilter->DateRange = Range;
						}),
					FCanExecuteAction(),
					FIsActionChecked::CreateSPLambda(this, [ViewFilter, Range]()
						{
							return ViewFilter->DateRange == Range;
						})),
				NAME_None,
				EUserInterfaceActionType::RadioButton);
		}

		MenuBuilder.EndSection();
	}

	/** The Personal branches submenu, opening to the right where there is room and to the left otherwise */
	TSharedRef<SWidget> MakeUsersFilterSubmenu()
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);
		GenerateUsersFilterSubmenu(MenuBuilder);

		return SNew(SBox)
			.WidthOverride(180.f)
			[
				MenuBuilder.MakeWidget()
			];
	}

	void GenerateUsersFilterSubmenu(FMenuBuilder& MenuBuilder)
	{
		TSharedRef<FLoreBranchExplorerFilter> ViewFilter = Controller->GetViewFilter();
		const TArray<FLoreBranchExplorerUserData> PersonalBranchOwners = Controller->GetPersonalBranchOwners();

		MenuBuilder.BeginSection(TEXT("PersonalBranchFilterByUser"), LOCTEXT("PersonalBranchFilterByUser_Section", "Personal branches"));
		MenuBuilder.AddSearchWidget();

		if (PersonalBranchOwners.Num() > 0)
		{
			for (const FLoreBranchExplorerUserData& Owner : PersonalBranchOwners)
			{
				MenuBuilder.AddMenuEntry(
					FText::FromString(Owner.DisplayName),
					FText::FromString(Owner.Id),
					FSlateIcon(),
					FUIAction(
						FExecuteAction::CreateSPLambda(this, [this, PersonalBranchOwners, Owner, ViewFilter]()
							{
								if (ViewFilter->bShowAllPersonalBranches)
								{
									// "Show All" option was enabled and now a single user has been disabled.
									// Set "Show All" to false and build the detailed list.
									ViewFilter->ShownPersonalBranchOwners = PersonalBranchOwners;
									ViewFilter->bShowAllPersonalBranches = false;
								}

								if (ViewFilter->ShownPersonalBranchOwners.Contains(Owner))
								{
									ViewFilter->ShownPersonalBranchOwners.Remove(Owner);
								}
								else
								{
									ViewFilter->ShownPersonalBranchOwners.Add(Owner);

									// In case we just enabled the last missing element to enable all, set "Show All" to true
									if (ViewFilter->ShownPersonalBranchOwners.Num() == PersonalBranchOwners.Num())
									{
										ViewFilter->bShowAllPersonalBranches = true;
										ViewFilter->ShownPersonalBranchOwners.Empty();
									}
								}
								OnViewFilterChanged();
							}),
						FCanExecuteAction::CreateSPLambda(this, []() { return !SLoreSourceControlBranchTree::IsBranchListLocalOnly(); }),
						FIsActionChecked::CreateSPLambda(this, [Owner, ViewFilter]()
							{
								return ViewFilter->bShowAllPersonalBranches || ViewFilter->ShownPersonalBranchOwners.Contains(Owner);
							})
					),
					NAME_None,
					EUserInterfaceActionType::ToggleButton);
			}
		}
		else
		{
			MenuBuilder.AddMenuEntry(
				LOCTEXT("PersonalBranchFilterByUser_Empty", "No user available"),
				FText(),
				FSlateIcon(),
				FUIAction(
					FExecuteAction(),
					FCanExecuteAction::CreateLambda([]() { return false; })
				),
				NAME_None,
				EUserInterfaceActionType::CollapsedButton);
		}

		MenuBuilder.EndSection();
	}

	TSharedRef<SWidget> GenerateModuleListDropdownMenu()
	{
		const TArray<FString> RepositoryRoots = Controller->GetRepositoryRoots();

		FLoreModuleMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);
		for (const FString& RepositoryRoot : RepositoryRoots)
		{
			MenuBuilder.AddModuleEntry(
				RepositoryRoot,
				GetModuleInspectionStatusIcon(RepositoryRoot),
				FUIAction(
					FExecuteAction::CreateSPLambda(this, [this, RepositoryRoot]() { Controller->SwitchRepository(RepositoryRoot); }),
					FCanExecuteAction::CreateSPLambda(this, [this, RepositoryRoot]() { return Controller->CanSwitchRepository(RepositoryRoot); })
				),
				TAttribute<bool>::CreateSPLambda(this, [this, RepositoryRoot]() { return Controller->IsRepositoryModified(RepositoryRoot); }),
				TAttribute<bool>::CreateSPLambda(this, [this, RepositoryRoot]() { return Controller->IsRepositoryRewound(RepositoryRoot); })
			);
		}
		return MenuBuilder.MakeWidget();
	}

private:

	FReply OnCreateBranchClicked()
	{
		TSharedRef<FLoreBranchExplorerCreateBranchDialog> Dialog = MakeShared<FLoreBranchExplorerCreateBranchDialog>();
		Dialog->Initialize(Controller);
		Dialog->Show();
		return FReply::Handled();
	}

	FReply OnMergeBranchClicked()
	{
		if (TSharedPtr<FLoreBranchExplorerBranchData> LocalBranch = Controller->GetBranchData(Controller->GetLocalBranchId(Controller->GetRepositoryRoot())))
		{
			TSharedRef<FLoreBranchExplorerMergeBranchDialog> Dialog = MakeShared<FLoreBranchExplorerMergeBranchDialog>();
			Dialog->Initialize(Controller, LocalBranch);
			Dialog->Show();
		}
		return FReply::Handled();
	}

	FReply OnRefreshViewClicked()
	{
		RefreshGraphView();
		return FReply::Handled();
	}

	void OnFocusRequested()
	{
		const FString RepositoryRoot = Controller->GetRepositoryRoot();
		const FString BranchId = Controller->GetBranchId(RepositoryRoot);
		const FString RevisionId = Controller->GetRevisionId(RepositoryRoot);

		// As a click on the revision in the graph, which opens Revision Details; the graph sends no click back for a focus it was told to do
		if (!RevisionId.IsEmpty())
		{
			Controller->SelectInGraph(BranchId, RevisionId);
		}
		FocusRevisionInGraph(BranchId, RevisionId);
	}

	/** Focuses the graph on the given revision, selected for Revision Details without opening them, or highlights the whole branch when empty */
	void FocusRevisionInGraph(const FString& InBranchId, const FString& InRevisionId)
	{
		if (Hooks != nullptr)
		{
			// Whatever asked for the focus usually selected the revision already
			if (!InRevisionId.IsEmpty() && InRevisionId != Controller->GetSelectedRevisionId())
			{
				Controller->SelectRevision(InBranchId, InRevisionId);
			}

			FBranchExplorerFocusRevisionEventData EventData = {
				InBranchId,
				InRevisionId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("focusRevision"), EventData);
		}
	}

	void OnViewFilterChanged()
	{
		BranchTree->SaveExpandedBranches();
		BranchTree->Refresh();

		if (Hooks != nullptr)
		{
			const TSharedRef<FLoreBranchExplorerFilter> ViewFilter = Controller->GetViewFilter();
			TArray<FString> FilteredUserIds;
			FilteredUserIds.Reserve(ViewFilter->ShownPersonalBranchOwners.Num());

			Algo::Transform(ViewFilter->ShownPersonalBranchOwners, FilteredUserIds, 
				[](const FLoreBranchExplorerUserData& User) { return User.Id; }
			);

			FBranchExplorerFilterEventData EventData = {
				ViewFilter->bShowAllPersonalBranches,
				FilteredUserIds
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("filter"), EventData);
		}

	}

	FReply OnDockInLayoutButtonClicked()
	{
		Controller->DockTabInLayout();
		return FReply::Handled();
	}

private:

	void HandleConsoleMessage(const FString& InMessage, const FString& InSource, int32 InLine, EWebBrowserConsoleLogSeverity InSeverity)
	{
		switch (InSeverity)
		{
			case EWebBrowserConsoleLogSeverity::Error:
			case EWebBrowserConsoleLogSeverity::Fatal:
			{
				UE_LOGF(LogLoreBranchExplorerWindow, Error, "ConsoleMessage: %ls, %ls, %d, %d", *InMessage, *InSource, InLine, EnumToUnderlyingType(InSeverity));
			}
			break;
			case EWebBrowserConsoleLogSeverity::Warning:
			{
				UE_LOGF(LogLoreBranchExplorerWindow, Warning, "ConsoleMessage: %ls, %ls, %d, %d", *InMessage, *InSource, InLine, EnumToUnderlyingType(InSeverity));
			}
			break;
			default:
			{
				UE_LOGF(LogLoreBranchExplorerWindow, Verbose, "ConsoleMessage: %ls, %ls, %d, %d", *InMessage, *InSource, InLine, EnumToUnderlyingType(InSeverity));
			}
			break;
		}
	}

private:
	/** Event handlers */
	void OnSourceControlAvailable()
	{
		CreateWebBrowser();
		BranchTree->RestoreExpandedBranches();
	}

	void OnSourceControlUnavailable()
	{
		DestroyWebBrowser();
		BranchTree->SaveExpandedBranches();
	}

	void OnSourceControlModuleChanged()
	{
		// Back steps name branches and revisions of the previous repository
		BackSteps.Reset();
		BranchTree->Refresh();
		RefreshGraphView();
	}

	void RefreshGraphView()
	{
		if (WebBrowser.IsValid())
		{
			DestroyWebBrowser();
			CreateWebBrowser();
		}
	}

	void OnSourceControlBranchListChanged(const FString& InRepositoryRoot)
	{
		BranchTree->Refresh();
	}

	void OnSourceControlBranchViewed(const FString& InRepositoryRoot, const FString& InBranchId)
	{
		FocusRevisionInGraph(InBranchId, FString());
	}

	void OnSourceControlBranchSwitched(const FString& InRepositoryRoot, const FString& NewBranchId, const FString& InRevisionId)
	{
		// The user starts over on the switched-to branch, a branch they create included as they are switched to it
		BackSteps.Reset();
		BranchTree->Refresh();

		if (Hooks != nullptr)
		{
			FBranchExplorerBranchSwitchedEventData EventData = {
				NewBranchId,
				InRevisionId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchSwitched"), EventData);
		}
	}

	void OnSourceControlBranchSynced(const FString& InRepositoryRoot, const FString& InRevisionId)
	{
		if (Hooks != nullptr)
		{
			FBranchExplorerBranchSyncedEventData EventData = {
				InRevisionId,
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchSynced"), EventData);
		}
	}

	void OnSourceControlBranchCreated(const FString& InRepositoryRoot, const FString& InBranchId)
	{
		BranchTree->Refresh();

		if (Hooks != nullptr)
		{
			FBranchExplorerBranchCreatedEventData EventData = {
				InBranchId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchCreated"), EventData);
		}

		BranchTree->ExpandToBranch(InBranchId);
	}

	void OnSourceControlBranchDeleted(const FString& InRepositoryRoot, const FString& InBranchId)
	{
		BranchTree->Refresh();

		if (Hooks != nullptr)
		{
			FBranchExplorerBranchArchivedEventData EventData = {
				InBranchId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchArchived"), EventData);
		}
	}

	void OnSourceControlBranchCommitted(const FString& InRepositoryRoot, const FString& InBranchId, const FString& InRevisionId)
	{
		if (Hooks != nullptr)
		{
			FBranchExplorerRevisionCommittedEventData EventData = {
				InBranchId,
				InRevisionId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchCommitted"), EventData);
		}
	}

	void OnSourceControlBranchPushed(const FString& InRepositoryRoot, const FString& InBranchId, const FString& InRevisionId, const FString& InUserId)
	{
		BranchTree->Refresh();

		if (Hooks != nullptr)
		{
			FBranchExplorerBranchPushedEventData EventData = {
				InBranchId,
				InRevisionId,
				InUserId
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("branchPushed"), EventData);
		}
	}

	void OnSourceControlCultureChanged(const FString& InLanguage, const FString& InLocale)
	{
		if (Hooks != nullptr)
		{
			FBranchExplorerCultureEventData EventData = {
				InLanguage,
				InLocale
			};
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("culture"), EventData);
		}
	}

	void OnSourceControlRewoundStateChanged(const FString& InRepositoryRoot, bool bNewIsRewound)
	{
		if (Hooks != nullptr)
		{
			FBranchExplorerRewoundStateChangedEventData EventData = { bNewIsRewound };
			Hooks->SendEvent(TEXT(""), TEXT("editor:event"), TEXT("rewoundStateChanged"), EventData);
		}
	}

	void OnViewSwitched(ELoreBranchExplorerView InView)
	{
		// Each view opens the revision details its own way, expanded only along the history
		Controller->SetRevisionDetailsExpanded(InView == ELoreBranchExplorerView::RevisionHistory);
		UE_LOGF(LogLoreBranchExplorerWindow, Verbose, "View switched to %ls.", InView == ELoreBranchExplorerView::BranchGraph ? TEXT("Branch Graph") : TEXT("Revision History"));
		if (InView == ELoreBranchExplorerView::RevisionHistory)
		{
			RevisionHistory->OnShown();
		}
	}

	void OnViewRevisionChanged(ELoreBranchExplorerView InView, const FString& InBranchId, const FString& InRevisionId)
	{
		// Unlike a plain view switch, the revision details stay open
		Controller->SetRevisionDetailsExpanded(true);

		if (InView == ELoreBranchExplorerView::RevisionHistory)
		{
			if (const TSharedPtr<FLoreBranchExplorerBranchData> Branch = Controller->GetBranchData(InBranchId))
			{
				BranchTree->SelectBranchRow(Branch.ToSharedRef());
			}
			RevisionHistory->ShowRevision(InBranchId, InRevisionId);
			return;
		}

		FocusRevisionInGraph(InBranchId, InRevisionId);
	}

	/** The open state is shared, but each branch explorer has its own Revision Details, which fetch nothing while collapsed */
	void OnRevisionDetailsExpandedChanged(bool bIsExpanded)
	{
		if (bIsExpanded)
		{
			RevisionDetails->RefreshDetails();
		}
	}

	/** Leaves the graph where it is; a revision opens Revision Details, a branch leaves them as they are */
	void OnSelectedInGraph(const FString& InBranchId, const FString& InRevisionId)
	{
		// The graph cleared its selection
		if (InBranchId.IsEmpty())
		{
			Controller->SetRevisionDetailsExpanded(false);
			return;
		}

		if (!InRevisionId.IsEmpty())
		{
			Controller->SetRevisionDetailsExpanded(true);
		}

		if (const TSharedPtr<FLoreBranchExplorerBranchData> Branch = Controller->GetBranchData(InBranchId))
		{
			BranchTree->SelectBranch(Branch.ToSharedRef());
		}

		// The history would otherwise show another revision than the details once switched to
		if (!InRevisionId.IsEmpty())
		{
			RevisionHistory->ShowRevision(InBranchId, InRevisionId);
		}
	}

	FSlateIcon GetModuleInspectionStatusIcon(const FString& InRepositoryRoot)
	{
		if (InRepositoryRoot == Controller->GetLocalRepositoryRoot())
		{
			return FSlateIcon(FRevisionControlStyleManager::GetStyleSetName(), "RevisionControl.BranchHistory.Main");
		}

		return FSlateIcon(FAppStyle::GetAppStyleSetName(), "Level.EmptyIcon16x");
	}

	FText GetModuleSwitcherText() const
	{
		return FText::FromString(FPaths::GetCleanFilename(Controller->GetRepositoryRoot()));
	}

	FText GetModuleSwitcherToolTip() const
	{
		return FText::FromString(Controller->GetRepositoryRoot());
	}

	EVisibility GetModuleSwitcherIconVisibility() const
	{
		return (Controller->GetLocalRepositoryRoot() == Controller->GetRepositoryRoot())
			? EVisibility::Visible
			: EVisibility::Collapsed;
	}

	EVisibility GetSyncedBranchIndicatorVisibility() const
	{
		return !Controller->GetLocalBranchId(Controller->GetRepositoryRoot()).IsEmpty()
			? EVisibility::Visible
			: EVisibility::Collapsed;
	}

	/** The synced branch is viewed, and in the graph Revision Details have its synced revision selected */
	bool IsShowingSyncedRevision() const
	{
		const FString RepositoryRoot = Controller->GetRepositoryRoot();
		if (Controller->GetViewedBranchId() != Controller->GetLocalBranchId(RepositoryRoot))
		{
			return false;
		}
		return Controller->GetCurrentView() != ELoreBranchExplorerView::BranchGraph
			|| Controller->GetSelectedRevisionId() == Controller->GetCurrentLocalRevisionId(RepositoryRoot);
	}

	/** The local branch and its synced revision, which on a personal branch is its sync point */
	FText GetSyncedRevisionText() const
	{
		const FString RepositoryRoot = Controller->GetRepositoryRoot();
		return FText::Format(LOCTEXT("SyncedBranchIndicator_Revision", "{0}@{1}"),
			Controller->GetBranchDisplayName(RepositoryRoot, Controller->GetLocalBranchId(RepositoryRoot)),
			FText::AsNumber(Controller->GetRevisionNumber(Controller->GetCurrentLocalRevisionId(RepositoryRoot)), &FNumberFormattingOptions::DefaultNoGrouping()));
	}

	FText GetSyncedBranchIndicatorToolTip() const
	{
		return IsShowingSyncedRevision()
			? FText::Format(LOCTEXT("SyncedBranchIndicator_SyncedTooltip", "Your local files are synced to {0}."), GetSyncedRevisionText())
			: FText::Format(LOCTEXT("SyncedBranchIndicator_LinkTooltip", "Go to synced revision {0}."), GetSyncedRevisionText());
	}

	/** Views the local branch with its synced revision selected, brought into sight by the current view */
	void GoToSyncedRevision()
	{
		// Returning to the synced revision starts the link navigation over
		BackSteps.Reset();

		const FString RepositoryRoot = Controller->GetRepositoryRoot();
		GoToRevision(Controller->GetCurrentView(), Controller->GetLocalBranchId(RepositoryRoot), Controller->GetCurrentLocalRevisionId(RepositoryRoot));
	}

	/** Views the given branch in the given view, with the given revision selected and brought into sight */
	void GoToRevision(ELoreBranchExplorerView InView, const FString& InBranchId, const FString& InRevisionId)
	{
		// As a click on the revision in the graph, which is then focused on it
		if (InView == ELoreBranchExplorerView::BranchGraph)
		{
			// The graph places a revision on the branch that owns it, which may be an older ancestor; the history the link was followed from knows it when the target's isn't fetched
			const TSharedRef<ILoreSourceControlBranchExplorerRevisionDetailsController> DetailsController = Controller->GetRevisionDetailsController();
			TSharedPtr<FLoreBranchExplorerRevisionData> Revision = DetailsController->FindRevision(InBranchId, InRevisionId);
			if (!Revision.IsValid())
			{
				Revision = DetailsController->FindRevision(Controller->GetSelectedRevisionBranchId(), InRevisionId);
			}

			Controller->SwitchView(InView);
			Controller->SelectInGraph(InBranchId, InRevisionId);
			FocusRevisionInGraph(Revision.IsValid() ? Revision->BranchId : InBranchId, InRevisionId);
			return;
		}

		Controller->ShowRevisionInView(InView, InBranchId, InRevisionId);
		// A revision already shown keeps the branch it is shown from, so a branch point shown from its child branch would stay there
		Controller->SelectRevision(InBranchId, InRevisionId);
		if (const TSharedPtr<FLoreBranchExplorerBranchData> Branch = Controller->GetBranchData(InBranchId))
		{
			BranchTree->SelectBranch(Branch.ToSharedRef());
		}
	}

	/** Goes to the given revision in the current view, from where Back returns */
	void FollowRevisionLink(const FString& InBranchId, const FString& InRevisionId)
	{
		FRevisionDetailsBackStep Step;
		Step.View = Controller->GetCurrentView();
		Step.BranchId = Controller->GetSelectedRevisionBranchId();
		Step.RevisionId = Controller->GetSelectedRevisionId();
		if (const TSharedPtr<FLoreBranchExplorerRevisionData> Revision = Controller->GetRevisionDetailsController()->FindRevision(Step.BranchId, Step.RevisionId))
		{
			Step.RevisionNumber = Revision->Number;
		}
		BackSteps.Add(MoveTemp(Step));

		GoToRevision(Controller->GetCurrentView(), InBranchId, InRevisionId);
	}

	/** The step Back returns to, skipping those whose branch the tree no longer shows, as an archived branch with no shown descendants once let go */
	int32 FindBackStepIndex() const
	{
		// Follows the tree rather than the controller's list, which keeps a let-go archived branch until its next refresh
		return BackSteps.FindLastByPredicate([this](const FRevisionDetailsBackStep& InStep)
			{
				return BranchTree->ShouldShowBranch(Controller->GetBranchData(InStep.BranchId));
			});
	}

	/** Returns to the view and revision shown before the last followed link */
	void GoBack()
	{
		const int32 StepIndex = FindBackStepIndex();
		if (StepIndex == INDEX_NONE)
		{
			return;
		}

		const FRevisionDetailsBackStep Step = BackSteps[StepIndex];
		BackSteps.SetNum(StepIndex);
		GoToRevision(Step.View, Step.BranchId, Step.RevisionId);
	}

	/** Names the revision Back returns to, empty while there is nothing to go back to */
	FText GetBackToolTip() const
	{
		const int32 StepIndex = FindBackStepIndex();
		if (StepIndex == INDEX_NONE)
		{
			return FText::GetEmpty();
		}

		const FRevisionDetailsBackStep& Step = BackSteps[StepIndex];
		return FText::Format(
			LOCTEXT("RevisionDetailsBack_ToolTip", "Back to {0}"),
			Controller->FormatRevisionRef(
				Controller->GetBranchDisplayName(Controller->GetRepositoryRoot(), Step.BranchId),
				static_cast<uint64>(Step.RevisionNumber),
				Controller->GetBranchData(Step.BranchId)->bDeletedRemote));
	}

	EVisibility GetBranchExplorerViewVisibility() const
	{
		return IsAvailableLoreSourceControl()
			? EVisibility::Visible
			: EVisibility::Collapsed;
	}

	EVisibility GetNoRevisionControlViewVisibility() const
	{
		return IsAvailableLoreSourceControl()
			? EVisibility::Collapsed
			: EVisibility::Visible;
	}

	/** Availability */

	bool IsAvailableLoreSourceControl() const
	{
#if WITH_EDITOR
		return Controller->IsAvailableLore();
#else
		return true;
#endif
	}

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent) override
	{
		if (KeyEvent.GetKey() == EKeys::F5)
		{
			// Like the Refresh View button, which only refreshes the graph
			if (WebBrowser.IsValid() && !IsRevisionHistoryShown())
			{
				DestroyWebBrowser();
				CreateWebBrowser();
			}
			return FReply::Handled();
		}
		else
		{
			return SCompoundWidget::OnKeyDown(MyGeometry, KeyEvent);
		}
	}

private:

	/** The input/output controller */
	TSharedPtr<ILoreSourceControlBranchExplorerController> Controller;
	/** If true it will draw the Dock In Layout button */
	bool bIsDrawer = false;
	ELoreBranchExplorerLayout Layout = ELoreBranchExplorerLayout::Horizontal;

	/** Set below the width where the toolbar buttons show only their icons */
	bool bIsToolbarCompact = false;

	/** Holds the toolbar rows, rebuilt around the same widgets when the layout changes */
	TSharedPtr<SBox> ToolbarContainer;
	TSharedPtr<SWidget> ModuleSwitcher;
	/** The Branch Selector in the toolbar */
	TSharedPtr<SLoreSourceControlBranchTree> BranchTree;
	TSharedPtr<SWidget> SyncedBranchIndicator;
	TSharedPtr<SWidget> ViewSwitcher;
	TSharedPtr<SWidget> FilterDropDown;
	TSharedPtr<SWidget> NewBranchButton;
	TSharedPtr<SWidget> MergeBranchButton;
	TSharedPtr<SWidget> RefreshViewButton;
	/** Only made in a drawer */
	TSharedPtr<SWidget> DockInLayoutButton;
	FHyperlinkStyle SyncedRevisionLinkStyle;

	/** The area left of the rail, where Revision Details overlay the view in the vertical layout */
	TSharedPtr<SOverlay> DetailsArea;
	/** The main splitter which separates the graph area from Revision Details in the horizontal layout */
	TSharedPtr<SSplitter> Splitter;
	float RevisionDetailsWidth = 360.f;
	TSharedPtr<SLoreSourceControlBranchExplorerRevisionHistory> RevisionHistory;
	TSharedPtr<SLoreSourceControlBranchExplorerRevisionDetails> RevisionDetails;
	/** Hold Revision Details beside the table or overlaid on the view, by layout */
	TSharedPtr<SBox> SideRevisionDetailsBox;
	TSharedPtr<SBox> OverlaidRevisionDetailsBox;
	/** One per followed revision link, the latest last */
	TArray<FRevisionDetailsBackStep> BackSteps;
	/** The web browser which shows the branch graph visualizer frontend */
	TSharedPtr<SWebBrowser> WebBrowser;
	/** Holds the web browser in the graph area, empty while there is none */
	TSharedPtr<SBox> WebBrowserContainer;

	/** The hooks into the CEF */
	ULoreSourceControlBranchExplorerHooks* Hooks = nullptr;
}; // class SLoreSourceControlBranchExplorerWidget

/** Factory method */
TSharedRef<SWidget> MakeLoreSourceControlBranchExplorer(const TSharedPtr<ILoreSourceControlBranchExplorerController>& Controller, bool bIsDrawer)
{
	return SNew(SLoreSourceControlBranchExplorerWidget)
		.Controller(Controller)
		.bIsDrawer(bIsDrawer);
}

#undef LOCTEXT_NAMESPACE
