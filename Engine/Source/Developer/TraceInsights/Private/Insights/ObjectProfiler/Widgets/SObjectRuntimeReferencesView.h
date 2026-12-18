// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SGridPanel;
struct FSlateBrush;
class SVerticalBox;
class SWidget;

namespace UE::Insights::ObjectProfiler
{

class FObjectReferencesModel;
class SObjectTableTreeView;

/** What SObjectRuntimeReferencesView shows. */
enum class ERuntimeReferencesViewMode : uint8
{
	/** Why the selected object is loaded, or the top retainers when nothing is selected. */
	References,
	/** What removing the table's selection would free, computed as the selection changes. */
	WhatIf,
};

/**
 * A details panel tab built from the snapshot's runtime references (SObjectTableTreeView::GetReferencesModel). Every
 * name goes through the table's masking: masked objects read as the table shows them, FGCObjects as a neutral name, and
 * the members of masked objects aren't named.
 */
class SObjectRuntimeReferencesView : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SObjectRuntimeReferencesView)
		: _Mode(ERuntimeReferencesViewMode::References)
	{}
		SLATE_ARGUMENT(ERuntimeReferencesViewMode, Mode)
		/** Whether the result shown belongs to a selection the table no longer has (What-if). */
		SLATE_ATTRIBUTE(bool, IsForPreviousSelection)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	void SetTableTreeView(TWeakPtr<SObjectTableTreeView> InTableTreeView) { WeakTableTreeView = InTableTreeView; }

	/** The selected object, when exactly one is; NumSelected counts the selected rows. */
	void SetSelection(TOptional<uint32> InSelectedObjectId, int32 InNumSelected);

	/** Whether the view is the visible tab; a hidden view only rebuilds once it is shown. */
	void SetActive(bool bInIsActive);

	void Reset();
	void Refresh();

	/** A table update makes the last reveal's outcome stale. */
	void OnTableUpdateStarted()
	{
		StatusText = FText::GetEmpty();
		bWasRevealSkippedForUpdate = false;
	}

	/** One row of a section. */
	struct FRow
	{
		/** The object or FGCObject the row names; for a class or package row, the class or package object. */
		uint32 NodeId = ~0u;
		FText Name;
		/** The chain's step number, shown before the name; 0 for none. */
		int32 Step = 0;
		FText ToolTip;
		FText Detail;
		FText Size;
		int32 Indent = 0;
		/** The node's icon, by node kind, so it shows nothing masking hides. */
		const FSlateBrush* Icon = nullptr;
		FLinearColor IconColor = FLinearColor::White;
		/** Whether the row has an object in the table to reveal, and to navigate to in the References mode. */
		bool bCanReveal = false;
		/** The object's path for Copy Path; empty when it may not be copied (masked, or an FGCObject). */
		FString CopyablePath;
		/** Package rows drop the middle of long paths, keeping the mount point and the end that tells them apart. */
		bool bEllipsizeInMiddle = false;
	};

private:
	void BuildReferences(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model);
	void BuildObject(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 ObjectId);
	void BuildTopRetainers(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model);
	void BuildWhatIf(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model);

	void AddHint(const FText& Text);
	TSharedRef<SGridPanel> AddFacts();
	void AddFact(SGridPanel& Facts, int32 Row, const FText& Label, const TSharedRef<SWidget>& Value);
	TSharedRef<SWidget> MakeFactText(const FText& Text, const FText& ToolTip = FText::GetEmpty());
	/** The node's name, as a link that acts like double-clicking its row when the node is in the table. */
	TSharedRef<SWidget> MakeFactNode(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId);
	void AddSection(FName SectionId, const FText& Title, int32 Count, const FText& DetailHeading, const FText& SizeHeading, const TArray<FRow>& Rows, const TSharedPtr<SWidget>& Footer = nullptr);

	FRow MakeNodeRow(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId, const FText& Detail, const FText& Size, int32 Indent = 0) const;
	FText GetNodeName(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId) const;
	FText GetNodeToolTip(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId) const;
	/** The label of a reference from NodeId, or empty; masked by ShouldShowReferenceLabel. */
	FText GetLabelText(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId, uint16 LabelId) const;

	void OnRowActivated(const FRow& Row);
	void RevealRow(const FRow& Row);
	TSharedPtr<SWidget> MakeRowContextMenu(const FRow& Row);
	bool CanReveal() const;
	void NavigateTo(uint32 ObjectId);

	ERuntimeReferencesViewMode Mode = ERuntimeReferencesViewMode::References;
	TWeakPtr<SObjectTableTreeView> WeakTableTreeView;
	TSharedPtr<SVerticalBox> ContentBox;

	/** The model the navigation below was made on; object ids mean other objects in another snapshot. */
	TWeakPtr<const FObjectReferencesModel> WeakModel;

	/** Objects visited inside the panel; the last is shown, Back pops it. Starts with the selected object. */
	TArray<uint32> NavigationStack;

	int32 NumSelected = 0;
	bool bShowAllReferencers = false;
	bool bIsActive = false;
	bool bNeedsRefresh = true;

	/** The sections the user collapsed, kept across rebuilds. */
	TSet<FName> CollapsedSections;

	/** Why the last reveal failed, until the next rebuild. */
	FText StatusText;
	/** A reveal was dropped because the table was updating; said while that update runs, cleared when the next one starts. */
	bool bWasRevealSkippedForUpdate = false;
	TAttribute<bool> IsForPreviousSelection;
};

} // namespace UE::Insights::ObjectProfiler
