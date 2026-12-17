// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class FRigMapperPoseAuthoringViewModel;
class ITableRow;
class STableViewBase;
struct FRigMapperProposalCandidate;
struct FRigMapperProposalRow;

/**
 * Review list of the Propose Mappings button in the Pose step of Pose Pairs.
 *
 * Shows the view model's review (FRigMapperPoseAuthoringViewModel::GetReview): one row per source channel with the
 * proposed target, its alternatives, where the evidence comes from and the confidence. Rejected and unmatched sources
 * are listed in their own collapsible section. Every checkbox starts off; ticked rows become ordinary mapping groups
 * only through "Add ticked as examples". The widget keeps no review state of its own: rows hold indices into the
 * view model's review and are rebuilt whenever its review revision changes.
 */
class SRigMapperMappingReviewList : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SRigMapperMappingReviewList)
	{
	}
		// Fired after an action that may have replaced the current mapping group, so the owner can refresh at once.
		SLATE_EVENT(FSimpleDelegate, OnSessionChanged)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<FRigMapperPoseAuthoringViewModel>& InViewModel);
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

private:
	/** One displayed review row. Choices index GetRowChoices of the view model; the combo box needs stable option pointers. */
	struct FRowItem
	{
		int32 RowIndex = INDEX_NONE;
		TArray<TSharedPtr<int32>> Choices;
	};

	void RebuildRows();
	TSharedRef<SWidget> BuildHeader();
	TSharedRef<ITableRow> GenerateProposedRow(TSharedPtr<FRowItem> InItem, const TSharedRef<STableViewBase>& InOwner);
	TSharedRef<ITableRow> GenerateUnmatchedRow(TSharedPtr<FRowItem> InItem, const TSharedRef<STableViewBase>& InOwner);
	const FRigMapperProposalRow* FindRow(int32 InRowIndex) const;
	const FRigMapperProposalCandidate* FindChoice(int32 InRowIndex, int32 InChoiceIndex) const;
	FText GetChoiceText(int32 InRowIndex, int32 InChoiceIndex) const;
	FText GetCountsText() const;
	FReply AddTickedRows();
	FReply ClearReview();
	FReply StartNextGroup();

	static FText DescribeEvidence(const FRigMapperProposalCandidate& InCandidate);
	static FText DescribeConfidence(const FRigMapperProposalCandidate& InCandidate);

	TSharedPtr<FRigMapperPoseAuthoringViewModel> ViewModel;
	TSharedPtr<SListView<TSharedPtr<FRowItem>>> ProposedList;
	TSharedPtr<SListView<TSharedPtr<FRowItem>>> UnmatchedList;
	TArray<TSharedPtr<FRowItem>> ProposedItems;
	TArray<TSharedPtr<FRowItem>> UnmatchedItems;
	FSimpleDelegate OnSessionChangedDelegate;
	uint64 SeenReviewRevision = MAX_uint64;
	bool bShowUnmatched = false;
};
