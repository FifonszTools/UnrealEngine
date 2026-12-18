// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

// TraceInsights
#include "Insights/ObjectProfiler/ViewModels/AssetInfoNode.h"

#if WITH_EDITOR
class FAssetThumbnail;
class FAssetThumbnailPool;
#endif

namespace UE::Insights
{
	class FBaseTreeNode;
}

namespace UE::Insights::ObjectProfiler
{

class IAssetInfoProvider;
class SObjectRuntimeReferencesView;
class SObjectTableTreeView;
class FObjectNode;

////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * A widget that displays a list of matched asset names for the current object selection.
 */
class SObjectDetailsView : public SCompoundWidget
{
public:
	/** Default constructor. */
	SObjectDetailsView();

	/** Virtual destructor. */
	virtual ~SObjectDetailsView();

	SLATE_BEGIN_ARGS(SObjectDetailsView) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	void Reset();

	void OnClose();

	void SetAssetInfoProvider(TSharedPtr<IAssetInfoProvider> InAssetInfoProvider)
	{
		WeakAssetInfoProvider = InAssetInfoProvider.ToWeakPtr();
	}

	void SetTableTreeView(TSharedPtr<SObjectTableTreeView> InTableTreeView);

	/** Switches to the What-if tab and asks for the selection's what-if. */
	void ShowWhatIf();

	/** The table view rebuilt its snapshot, and with it the runtime references model and the what-if. */
	void OnReferencesModelChanged();

	/** The table view's what-if result was applied or cleared. */
	void OnWhatIfChanged();

	/** The table view starts an update, which drops its selection before it filters and doesn't restore it. */
	void OnTableUpdateStarted();

	void SetSelectedNodes(const TArray<TSharedPtr<FTableTreeNode>>& InSelectedNodes);

private:
	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FAssetInfoNode> InItem, const TSharedRef<STableViewBase>& OwnerTable);

	FText GetSelectedObjectDetailedToolTip() const;

	/** The object ids of the selected rows, the objects in selected groups included. */
	TArray<uint32> GetSelectedObjectIds() const;

	FSlateColor GetTitleColor() const;
	FText GetTitleText() const;
	FText GetTitleToolTipText() const;

	FText GetSubTitleText() const;
	FText GetSubTitleToolTipText() const;

	EVisibility GetThumbnailVisibility() const;
	FText GetThumbnailToolTipText() const;
	const FSlateBrush* GetThumbnail() const;

	EVisibility GetBrowseToAssetVisibility() const;
	bool IsBrowseToAssetEnabled() const;
	FText GetBrowseToAssetToolTipText() const;
	const FSlateBrush* GetBrowseToAssetIcon() const;
	FReply OnBrowseToAssetClicked();

	EVisibility GetActorsVisibility() const;

	void GatherObjectNodesRec(const TSharedPtr<FBaseTreeNode>& Node);

	/** The lower area's tabs: the editor's actor references, the snapshot's runtime references, and the selection's what-if. */
	enum class EDetailsTab : uint8
	{
		EditorReferences,
		RuntimeReferences,
		WhatIf,
	};
	void SetActiveTab(EDetailsTab InTab);
	void RequestWhatIfForSelection();

private:
	TWeakPtr<IAssetInfoProvider> WeakAssetInfoProvider;

	TWeakPtr<SObjectTableTreeView> WeakObjectTableTreeView;

	TArray<TSharedPtr<FTableTreeNode>> SelectedNodes;
	TArray<TSharedPtr<FObjectNode>> SelectedObjectNodes;

	TSharedPtr<FObjectNode> SelectedObjectNode;
	FAssetData SelectedAssetData;
	FName SelectedAssetClassName;
	FAssetData AssetToBrowseTo;
	bool bCanBrowseToSelectedAsset = false;
	FText BrowseToAssetUnavailableReason;

	TSet<const FActorSet*> UniqueActorSets;

	/** List of matched asset info nodes shown in the list view. */
	TArray<TSharedPtr<FAssetInfoNode>> AssetEntries;

	TSharedPtr<SListView<TSharedPtr<FAssetInfoNode>>> ListView;
	TSharedPtr<SScrollBar> ExternalScrollbar;

	EDetailsTab ActiveTab = EDetailsTab::EditorReferences;
	TSharedPtr<SObjectRuntimeReferencesView> RuntimeReferencesView;
	TSharedPtr<SObjectRuntimeReferencesView> WhatIfView;
	/** The selection changed while the What-if tab was hidden, so showing it asks for a new what-if. */
	bool bIsWhatIfStale = true;
	/** A table update dropped the selection while the What-if tab showed or computed a result for it. */
	bool bIsWhatIfForPreviousSelection = false;

#if WITH_EDITOR
	TSharedPtr<FAssetThumbnail> AssetThumbnail;
	TSharedPtr<FAssetThumbnailPool> AssetThumbnailPool;
#endif
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler
