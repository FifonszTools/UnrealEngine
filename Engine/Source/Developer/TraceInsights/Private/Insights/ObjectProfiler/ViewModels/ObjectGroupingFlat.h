// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

// TraceInsightsCore
#include "InsightsCore/Table/ViewModels/TableTreeNode.h"
#include "InsightsCore/Table/ViewModels/TreeNodeGrouping.h"

// TraceInsights
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"

namespace UE::Insights::ObjectProfiler
{

class IAssetInfoProvider;

/**
 * The used-content group's name, which the bar and the Metrics panel repeat, and what it holds, for its tooltip; its
 * sub-groups' names and descriptions; and which sub-groups were expanded before a regroup.
 */
struct FUsedContentGroupText
{
	FText Name;
	FText Description;
	/** By ObjectOwnership::EUsedContentSubGroup. */
	FText SubGroupNames[ObjectOwnership::NumUsedContentSubGroups];
	FText SubGroupDescriptions[ObjectOwnership::NumUsedContentSubGroups];
	/** The sub-groups left expanded, by name, so a regroup keeps them open. */
	TArray<FString> ExpandedSubGroups;

	/** The asset info provider's (IAssetInfoProvider::GetUsedContentGroupName, GetLivenessDisplayName and the descriptions), with the engine's text for what it leaves empty. */
	static FUsedContentGroupText Get(const IAssetInfoProvider* AssetInfoProvider);
};

/** The used-content group: objects in other packages that the project's actors reference, or that only its content keeps loaded. */
class FUsedContentGroupNode : public FCustomTableTreeNode
{
	INSIGHTS_DECLARE_RTTI(FUsedContentGroupNode, FCustomTableTreeNode)

public:
	FUsedContentGroupNode(TWeakPtr<FTable> InParentTable, const FUsedContentGroupText& InText);
	virtual ~FUsedContentGroupNode() override = default;

	virtual const FText GetTooltipText() const override;

private:
	FText Description;
};

/**
 * A part of the used-content group, by what the snapshot's runtime references say would happen to its objects without the
 * project's content: freed with it, still loaded, or freed with it although no editor actor references them.
 */
class FUsedContentSubGroupNode : public FCustomTableTreeNode
{
	INSIGHTS_DECLARE_RTTI(FUsedContentSubGroupNode, FCustomTableTreeNode)

public:
	FUsedContentSubGroupNode(TWeakPtr<FTable> InParentTable, const FText& InDisplayName, const FText& InDescription);
	virtual ~FUsedContentSubGroupNode() override = default;

	virtual const FText GetTooltipText() const override;

private:
	FText Description;
};

/** The "All" node of a tree that has the used-content group, which it records so the group is found without a search. */
class FObjectAllGroupNode : public FCustomTableTreeNode
{
	INSIGHTS_DECLARE_RTTI(FObjectAllGroupNode, FCustomTableTreeNode)

public:
	FObjectAllGroupNode(TWeakPtr<FTable> InParentTable, const FText& InDisplayName);
	virtual ~FObjectAllGroupNode() override = default;

	FBaseTreeNodePtr GetUsedContentGroup() const { return UsedContentGroup.Pin(); }
	void SetUsedContentGroup(const FBaseTreeNodePtr& InUsedContentGroup) { UsedContentGroup = InUsedContentGroup; }

private:
	TWeakPtr<FBaseTreeNode> UsedContentGroup;
};

/**
 * The object table's Flat ("All") grouping. With the group enabled, the objects ObjectOwnership::IsUsedExternalContent picks go
 * into one FUsedContentGroupNode, added as the last child of "All" (the table's sort then places it like any other group),
 * and "All" is then an FObjectAllGroupNode; the groupings after this one apply inside the group as well. The group is built
 * only when this grouping groups the Root, so the tree is Root, then "All" as Root's only child, then the group:
 * FindUsedContentGroup relies on it.
 */
class FObjectGroupingFlat : public FTreeNodeGroupingFlat
{
	INSIGHTS_DECLARE_RTTI(FObjectGroupingFlat, FTreeNodeGroupingFlat)

public:
	/**
	 * The getters are called on the task thread that groups the nodes.
	 * @param InIsGroupEnabled Whether the group can be created (SObjectTableTreeView::IsUsedContentGroupEnabled).
	 * @param InIsGroupExpanded Whether a new group node starts expanded.
	 * @param InGetGroupText The new group node's name and tooltip.
	 */
	FObjectGroupingFlat(TFunction<bool()> InIsGroupEnabled, TFunction<bool()> InIsGroupExpanded, TFunction<FUsedContentGroupText()> InGetGroupText);
	virtual ~FObjectGroupingFlat() override = default;

	virtual void GroupNodes(const TArray<FTableTreeNodePtr>& Nodes, FTableTreeNode& ParentGroup, TWeakPtr<FTable> InParentTable, IAsyncOperationProgress& InAsyncOperationProgress) const override;

	/** The group node in a tree whose Root is given, or null when this grouping built no group. */
	static FBaseTreeNodePtr FindUsedContentGroup(const FBaseTreeNode& Root);

	/** Whether the snapshot's runtime references say only the project's content keeps the object loaded. */
	static bool IsHeldOnlyByContent(const class FObjectNode& ObjectNode);

private:
	/** Adds the nodes to the group, in sub-groups by liveness when the project's content was told apart. */
	static void AddUsedContentNodes(FTableTreeNode& UsedContentGroup, const TArray<FBaseTreeNodePtr>& UsedContentNodes, TWeakPtr<FTable> InParentTable, const FUsedContentGroupText& Text);

private:
	TFunction<bool()> IsGroupEnabled;
	TFunction<bool()> IsGroupExpanded;
	TFunction<FUsedContentGroupText()> GetGroupText;
};

} // namespace UE::Insights::ObjectProfiler
