// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CrossRig/SRigMapperMappingReviewList.h"

#include "CrossRig/RigMapperMappingProposer.h"
#include "CrossRig/RigMapperPoseAuthoringViewModel.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "RigMapperMappingReviewList"

namespace UE::RigMapper::MappingReviewList
{
	static constexpr float TickColumnWidth = 28.0f;
	static constexpr float ConfidenceColumnWidth = 56.0f;
	static constexpr float FlagColumnWidth = 24.0f;
	static constexpr float StatusColumnWidth = 80.0f;
	static constexpr float ProposedListHeight = 160.0f;
	static constexpr float UnmatchedListHeight = 90.0f;

	/** Asset name of a definition path, e.g. "RM_FNM_MHH" for "/RigMapper/Definitions/Raw/RM_FNM_MHH.RM_FNM_MHH". */
	static FString GetDefinitionName(const FString& InPath)
	{
		return FPackageName::ObjectPathToObjectName(InPath);
	}
}

void SRigMapperMappingReviewList::Construct(const FArguments& InArgs, const TSharedRef<FRigMapperPoseAuthoringViewModel>& InViewModel)
{
	using namespace UE::RigMapper::MappingReviewList;

	ViewModel = InViewModel;
	OnSessionChangedDelegate = InArgs._OnSessionChanged;

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(FMargin(8.0f, 4.0f))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock).AutoWrapText(true)
				.Text(LOCTEXT("ReviewExplanation",
					"Proposed mappings. Nothing is applied until you tick rows and add them: each ticked row becomes its own mapping group "
					"with one example, reviewed and committed like a hand-made one."))
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 2.0f)
			[
				BuildHeader()
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).HeightOverride(ProposedListHeight)
				[
					SAssignNew(ProposedList, SListView<TSharedPtr<FRowItem>>)
					.ListItemsSource(&ProposedItems)
					.SelectionMode(ESelectionMode::None)
					.OnGenerateRow(this, &SRigMapperMappingReviewList::GenerateProposedRow)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 4.0f, 0.0f, 2.0f)
			[
				SNew(SCheckBox)
				.ToolTipText(LOCTEXT("ShowUnmatchedTip",
					"Source channels with no proposal. Rejected: plausible targets were found but a rule refused them (for example a "
					"mirrored side). Unmatched: nothing was found. These rows cannot be ticked."))
				.IsChecked_Lambda([this]()
				{
					return bShowUnmatched ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([this](ECheckBoxState InState)
				{
					bShowUnmatched = InState == ECheckBoxState::Checked;
				})
				[
					SNew(STextBlock).Text_Lambda([this]()
					{
						return FText::Format(LOCTEXT("ShowUnmatched", "Show unmatched and rejected sources ({0})"),
							FText::AsNumber(UnmatchedItems.Num()));
					})
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).HeightOverride(UnmatchedListHeight)
				.Visibility_Lambda([this]()
				{
					return bShowUnmatched ? EVisibility::Visible : EVisibility::Collapsed;
				})
				[
					SAssignNew(UnmatchedList, SListView<TSharedPtr<FRowItem>>)
					.ListItemsSource(&UnmatchedItems)
					.SelectionMode(ESelectionMode::None)
					.OnGenerateRow(this, &SRigMapperMappingReviewList::GenerateUnmatchedRow)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 4.0f, 0.0f, 0.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &SRigMapperMappingReviewList::GetCountsText)
					.ToolTipText_Lambda([this]()
					{
						const TArray<FString>& Paths = ViewModel->GetReviewEvidencePaths();
						return Paths.IsEmpty()
							? LOCTEXT("NoEvidenceDefinitions", "No existing definition was used as evidence; proposals come from channel names only.")
							: FText::FromString(TEXT("Evidence definitions:\n") + FString::Join(Paths, TEXT("\n")));
					})
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SButton).Text(LOCTEXT("AddTicked", "Add ticked as examples"))
					.ButtonStyle(FAppStyle::Get(), "PrimaryButton")
					.ToolTipText(LOCTEXT("AddTickedTip",
						"Turn every ticked row into its own mapping group with one example: names 1:1 from neutral, or the response of the "
						"existing definition. Existing examples are not changed. Review and commit each group as usual."))
					.IsEnabled_Lambda([this]()
					{
						return ViewModel->GetTickedRowCount() > 0;
					})
					.OnClicked(this, &SRigMapperMappingReviewList::AddTickedRows)
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SButton).Text(LOCTEXT("ClearReview", "Clear"))
					.ToolTipText(LOCTEXT("ClearReviewTip", "Close this review. Groups already added stay queued; nothing else changes."))
					.IsEnabled_Lambda([this]()
					{
						return ViewModel->HasReview();
					})
					.OnClicked(this, &SRigMapperMappingReviewList::ClearReview)
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text_Lambda([this]()
					{
						return FText::Format(LOCTEXT("NextProposedGroup", "Next Proposed Group ({0})…"),
							FText::AsNumber(ViewModel->GetProposedGroups().Num()));
					})
					.ToolTipText(LOCTEXT("NextProposedGroupTip",
						"Replace the current group with the next proposed group, like New Group does. Commit the current group first "
						"to keep it; mappings already committed to the graph are kept."))
					.Visibility_Lambda([this]()
					{
						return ViewModel->GetProposedGroups().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
					})
					.OnClicked(this, &SRigMapperMappingReviewList::StartNextGroup)
				]
			]
		]
	];
	RebuildRows();
}

void SRigMapperMappingReviewList::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	// Polled like the Pose Pairs panel: a script may replace the review while this widget is shown.
	if (ViewModel.IsValid() && ViewModel->GetReviewRevision() != SeenReviewRevision)
	{
		RebuildRows();
	}
}

TSharedRef<SWidget> SRigMapperMappingReviewList::BuildHeader()
{
	using namespace UE::RigMapper::MappingReviewList;

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(TickColumnWidth)
		]
		+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock).Text(LOCTEXT("SourceColumn", "Source channel"))
		]
		+ SHorizontalBox::Slot().FillWidth(1.2f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock).Text(LOCTEXT("TargetColumn", "Proposed target"))
			.ToolTipText(LOCTEXT("TargetColumnTip", "Pick another target from the alternatives found for this source."))
		]
		+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock).Text(LOCTEXT("EvidenceColumn", "Evidence"))
			.ToolTipText(LOCTEXT("EvidenceColumnTip",
				"Direct: one existing definition maps the source to the target. Chain: existing definitions chained through other rigs. "
				"Names: channel names only, which say nothing about strength or sign."))
		]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(ConfidenceColumnWidth)
			[
				SNew(STextBlock).Text(LOCTEXT("ConfidenceColumn", "Conf."))
				.ToolTipText(LOCTEXT("ConfidenceColumnTip", "Confidence of the proposal, from the evidence. Not a fit error."))
			]
		]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(FlagColumnWidth)
		];
}

void SRigMapperMappingReviewList::RebuildRows()
{
	SeenReviewRevision = ViewModel->GetReviewRevision();
	ProposedItems.Reset();
	UnmatchedItems.Reset();
	if (ViewModel->HasReview())
	{
		const TArray<FRigMapperProposalRow>& Rows = ViewModel->GetReview().Rows;
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			TSharedPtr<FRowItem> Item = MakeShared<FRowItem>();
			Item->RowIndex = RowIndex;
			if (Rows[RowIndex].Status == ERigMapperProposalStatus::Proposed)
			{
				const int32 ChoiceCount = ViewModel->GetRowChoices(RowIndex).Num();
				for (int32 ChoiceIndex = 0; ChoiceIndex < ChoiceCount; ++ChoiceIndex)
				{
					Item->Choices.Add(MakeShared<int32>(ChoiceIndex));
				}
				ProposedItems.Add(Item);
			}
			else
			{
				UnmatchedItems.Add(Item);
			}
		}
	}
	if (ProposedList.IsValid())
	{
		ProposedList->RequestListRefresh();
	}
	if (UnmatchedList.IsValid())
	{
		UnmatchedList->RequestListRefresh();
	}
}

const FRigMapperProposalRow* SRigMapperMappingReviewList::FindRow(int32 InRowIndex) const
{
	// Rows can regenerate before the next tick drops indices of a review replaced elsewhere.
	const TArray<FRigMapperProposalRow>& Rows = ViewModel->GetReview().Rows;
	return ViewModel->HasReview() && Rows.IsValidIndex(InRowIndex) ? &Rows[InRowIndex] : nullptr;
}

const FRigMapperProposalCandidate* SRigMapperMappingReviewList::FindChoice(int32 InRowIndex, int32 InChoiceIndex) const
{
	const TArray<FRigMapperProposalCandidate>& Choices = ViewModel->GetRowChoices(InRowIndex);
	return Choices.IsValidIndex(InChoiceIndex) ? &Choices[InChoiceIndex] : nullptr;
}

FText SRigMapperMappingReviewList::DescribeEvidence(const FRigMapperProposalCandidate& InCandidate)
{
	using namespace UE::RigMapper::MappingReviewList;

	TArray<FString> Names;
	for (const FString& Path : InCandidate.DefinitionPaths)
	{
		Names.Add(GetDefinitionName(Path));
	}
	switch (InCandidate.Evidence)
	{
	case ERigMapperProposalEvidence::ExistingDefinition:
		return FText::Format(LOCTEXT("EvidenceDirect", "Direct: {0}"), FText::FromString(FString::Join(Names, TEXT(", "))));
	case ERigMapperProposalEvidence::ChainedDefinitions:
		return FText::Format(LOCTEXT("EvidenceChain", "Chain: {0}"), FText::FromString(FString::Join(Names, TEXT(" > "))));
	default:
		return LOCTEXT("EvidenceNames", "Names");
	}
}

FText SRigMapperMappingReviewList::DescribeConfidence(const FRigMapperProposalCandidate& InCandidate)
{
	return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt32(InCandidate.Confidence * 100.0)));
}

FText SRigMapperMappingReviewList::GetChoiceText(int32 InRowIndex, int32 InChoiceIndex) const
{
	const FRigMapperProposalCandidate* Choice = FindChoice(InRowIndex, InChoiceIndex);
	if (!Choice)
	{
		return FText::GetEmpty();
	}
	return FText::Format(LOCTEXT("ChoiceText", "{0}   ({1}, {2})"),
		FText::FromString(Choice->TargetName), DescribeEvidence(*Choice), DescribeConfidence(*Choice));
}

TSharedRef<ITableRow> SRigMapperMappingReviewList::GenerateProposedRow(
	TSharedPtr<FRowItem> InItem, const TSharedRef<STableViewBase>& InOwner)
{
	using namespace UE::RigMapper::MappingReviewList;

	const FRigMapperProposalRow* Row = InItem.IsValid() ? FindRow(InItem->RowIndex) : nullptr;
	if (!Row)
	{
		return SNew(STableRow<TSharedPtr<FRowItem>>, InOwner);
	}
	const int32 RowIndex = InItem->RowIndex;
	const int32 Choice = ViewModel->GetRowChoice(RowIndex);
	const TSharedPtr<int32> InitialChoice = InItem->Choices.IsValidIndex(Choice) ? InItem->Choices[Choice] : TSharedPtr<int32>();
	return SNew(STableRow<TSharedPtr<FRowItem>>, InOwner)
		.Padding(FMargin(0.0f, 2.0f))
		[
			SNew(SHorizontalBox)
			.IsEnabled_Lambda([this, RowIndex]()
			{
				return !ViewModel->IsRowAdded(RowIndex);
			})
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(TickColumnWidth)
				[
					SNew(SCheckBox)
					.ToolTipText_Lambda([this, RowIndex]()
					{
						return ViewModel->IsRowAdded(RowIndex)
							? LOCTEXT("RowAddedTip", "Already added as a proposed group.")
							: LOCTEXT("RowTickTip", "Tick to add this mapping as an example in its own group. Nothing is applied until you add it.");
					})
					.IsChecked_Lambda([this, RowIndex]()
					{
						const FRigMapperProposalRow* CurrentRow = FindRow(RowIndex);
						return CurrentRow && CurrentRow->bTicked ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					})
					.OnCheckStateChanged_Lambda([this, RowIndex](ECheckBoxState InState)
					{
						ViewModel->SetRowTicked(RowIndex, InState == ECheckBoxState::Checked);
					})
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Row->GetSourceName()))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
			+ SHorizontalBox::Slot().FillWidth(1.2f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SComboBox<TSharedPtr<int32>>)
				.OptionsSource(&InItem->Choices)
				.InitiallySelectedItem(InitialChoice)
				.ToolTipText(LOCTEXT("TargetComboTip", "Proposed target. Open to pick one of the alternatives found for this source."))
				// Capturing InItem keeps the options array alive as long as this combo box, even after RebuildRows drops the item.
				.OnGenerateWidget_Lambda([this, RowIndex, InItem](TSharedPtr<int32> InChoice)
				{
					return SNew(STextBlock).Text(GetChoiceText(RowIndex, InChoice.IsValid() ? *InChoice : INDEX_NONE));
				})
				.OnSelectionChanged_Lambda([this, RowIndex](TSharedPtr<int32> InChoice, ESelectInfo::Type)
				{
					if (InChoice.IsValid())
					{
						ViewModel->SetRowTarget(RowIndex, *InChoice);
					}
				})
				[
					SNew(STextBlock)
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					.Text_Lambda([this, RowIndex]()
					{
						const FRigMapperProposalRow* CurrentRow = FindRow(RowIndex);
						return CurrentRow ? FText::FromString(CurrentRow->Proposed.TargetName) : FText::GetEmpty();
					})
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.Text_Lambda([this, RowIndex]()
				{
					const FRigMapperProposalRow* CurrentRow = FindRow(RowIndex);
					return CurrentRow ? DescribeEvidence(CurrentRow->Proposed) : FText::GetEmpty();
				})
				.ToolTipText_Lambda([this, RowIndex]()
				{
					const FRigMapperProposalRow* CurrentRow = FindRow(RowIndex);
					return CurrentRow ? FText::FromString(CurrentRow->Proposed.Summary) : FText::GetEmpty();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(ConfidenceColumnWidth)
				[
					SNew(STextBlock)
					.Text_Lambda([this, RowIndex]()
					{
						const FRigMapperProposalRow* CurrentRow = FindRow(RowIndex);
						return CurrentRow ? DescribeConfidence(CurrentRow->Proposed) : FText::GetEmpty();
					})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(FlagColumnWidth)
				[
					SNew(STextBlock)
					.Text(Row->bConflictingEvidence ? FText::FromString(TEXT("!")) : FText::GetEmpty())
					.ColorAndOpacity(FSlateColor(FLinearColor(1.0f, 0.78f, 0.35f)))
					.ToolTipText(Row->bConflictingEvidence
						? LOCTEXT("ConflictTip",
							"Conflicting evidence: existing definitions disagree on the target, or a strong name match contradicts them. "
							"The confidence is already reduced; check the alternatives.")
						: FText::GetEmpty())
				]
			]
		];
}

TSharedRef<ITableRow> SRigMapperMappingReviewList::GenerateUnmatchedRow(
	TSharedPtr<FRowItem> InItem, const TSharedRef<STableViewBase>& InOwner)
{
	using namespace UE::RigMapper::MappingReviewList;

	const FRigMapperProposalRow* Row = InItem.IsValid() ? FindRow(InItem->RowIndex) : nullptr;
	if (!Row)
	{
		return SNew(STableRow<TSharedPtr<FRowItem>>, InOwner);
	}
	const bool bRejected = Row->Status == ERigMapperProposalStatus::Rejected;
	FString Details = Row->Reason;
	for (const FRigMapperProposalCandidate& Candidate : Row->Rejected)
	{
		Details += FString::Printf(TEXT("\nRefused %s: %s"), *Candidate.TargetName, *Candidate.Summary);
	}
	if (!bRejected)
	{
		// An unmatched row keeps the candidates the confidence floor refused, so the artist can see what was found.
		for (const FRigMapperProposalCandidate& Candidate : Row->Alternatives)
		{
			Details += FString::Printf(TEXT("\nBelow the confidence floor: %s (%s)"), *Candidate.TargetName,
				*DescribeConfidence(Candidate).ToString());
		}
	}
	return SNew(STableRow<TSharedPtr<FRowItem>>, InOwner)
		.Padding(FMargin(0.0f, 2.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(TickColumnWidth)
				[
					SNew(SCheckBox)
					.IsEnabled(false)
					.IsChecked(ECheckBoxState::Unchecked)
					.ToolTipText(LOCTEXT("UnmatchedTickTip", "No target is proposed for this source, so it cannot be added."))
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Row->GetSourceName()))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SBox).WidthOverride(StatusColumnWidth)
				[
					SNew(STextBlock)
					.Text(bRejected ? LOCTEXT("StatusRejected", "Rejected") : LOCTEXT("StatusUnmatched", "Unmatched"))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			]
			+ SHorizontalBox::Slot().FillWidth(2.2f).VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Row->Reason))
				.ToolTipText(FText::FromString(Details))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		];
}

FText SRigMapperMappingReviewList::GetCountsText() const
{
	if (!ViewModel->HasReview())
	{
		return FText::Format(LOCTEXT("CountsNoReview", "{0} proposed group(s) waiting."), FText::AsNumber(ViewModel->GetProposedGroups().Num()));
	}
	const FRigMapperMappingReview& Review = ViewModel->GetReview();
	return FText::Format(LOCTEXT("Counts", "{0} proposed · {1} ticked · {2} rejected · {3} unmatched · {4} definitions as evidence"),
		FText::AsNumber(ProposedItems.Num()), FText::AsNumber(ViewModel->GetTickedRowCount()), FText::AsNumber(Review.RejectedSources.Num()),
		FText::AsNumber(Review.UnmatchedSources.Num()), FText::AsNumber(ViewModel->GetReviewEvidencePaths().Num()));
}

FReply SRigMapperMappingReviewList::AddTickedRows()
{
	if (ViewModel->AddTickedRowsAsExamples() > 0)
	{
		OnSessionChangedDelegate.ExecuteIfBound();
	}
	return FReply::Handled();
}

FReply SRigMapperMappingReviewList::ClearReview()
{
	ViewModel->ClearReview();
	return FReply::Handled();
}

FReply SRigMapperMappingReviewList::StartNextGroup()
{
	// The same question New Group asks: the current group's uncommitted examples are replaced.
	if (!ViewModel->GetSession().Examples.IsEmpty() && FMessageDialog::Open(EAppMsgType::YesNo, LOCTEXT("ConfirmNextGroup",
		"Replace the current group with the next proposed group? Its uncommitted examples are cleared; commit it or Save Session first "
		"to retain them.")) != EAppReturnType::Yes)
	{
		return FReply::Handled();
	}
	ViewModel->StartNextProposedGroup();
	OnSessionChangedDelegate.ExecuteIfBound();
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
