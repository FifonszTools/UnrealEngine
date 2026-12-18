// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ObjectGroupingFlat.h"

#include "Internationalization/Internationalization.h"

// TraceInsightsCore
#include "InsightsCore/Common/AsyncOperationProgress.h"

// TraceInsights
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"
#include "Insights/ObjectProfiler/IAssetInfoProvider.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectNode.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectReferencesModel.h"

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler::FObjectGroupingFlat"

namespace UE::Insights::ObjectProfiler
{

INSIGHTS_IMPLEMENT_RTTI(FUsedContentGroupNode)
INSIGHTS_IMPLEMENT_RTTI(FUsedContentSubGroupNode)
INSIGHTS_IMPLEMENT_RTTI(FObjectAllGroupNode)
INSIGHTS_IMPLEMENT_RTTI(FObjectGroupingFlat)

////////////////////////////////////////////////////////////////////////////////////////////////////

FUsedContentGroupText FUsedContentGroupText::Get(const IAssetInfoProvider* AssetInfoProvider)
{
	FUsedContentGroupText Text;
	if (AssetInfoProvider)
	{
		Text.Name = AssetInfoProvider->GetUsedContentGroupName();
		Text.Description = AssetInfoProvider->GetUsedContentGroupDescription();
	}
	if (Text.Name.IsEmpty())
	{
		Text.Name = LOCTEXT("UsedContentGroupName", "Content used by your project");
	}
	if (Text.Description.IsEmpty())
	{
		Text.Description = FText::FormatNamed(LOCTEXT("UsedContentGroupDesc", "{GroupName}: assets in other packages that your project's actors reference, or, in a snapshot with references, that only your project's content keeps loaded. With Hide External on, they show in their own group."),
			TEXT("GroupName"), Text.Name);
	}

	using ObjectOwnership::EUsedContentSubGroup;
	const int32 Freed = int32(EUsedContentSubGroup::Freed);
	const int32 StillLoaded = int32(EUsedContentSubGroup::StillLoaded);
	const int32 FreedNotInEditor = int32(EUsedContentSubGroup::FreedNotInEditor);
	const FText FreedName = GetLivenessDisplayName(AssetInfoProvider, TraceServices::EObjectLiveness::HeldOnlyByContent);
	Text.SubGroupNames[Freed] = FreedName;
	Text.SubGroupNames[StillLoaded] = GetLivenessDisplayName(AssetInfoProvider, TraceServices::EObjectLiveness::HeldAnyway);
	Text.SubGroupNames[FreedNotInEditor] = FText::Format(LOCTEXT("FreedNotInEditorSubGroup", "{0}, not referenced in the editor"), FreedName);
	Text.SubGroupDescriptions[Freed] = GetLivenessDescription(AssetInfoProvider, TraceServices::EObjectLiveness::HeldOnlyByContent);
	Text.SubGroupDescriptions[StillLoaded] = GetLivenessDescription(AssetInfoProvider, TraceServices::EObjectLiveness::HeldAnyway);
	Text.SubGroupDescriptions[FreedNotInEditor] = LOCTEXT("FreedNotInEditorSubGroupDesc", "Objects in other packages that only the project's content keeps loaded at runtime, although no actor references them in the editor: what its devices and code load or spawn.");
	return Text;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FUsedContentGroupNode::FUsedContentGroupNode(TWeakPtr<FTable> InParentTable, const FUsedContentGroupText& InText)
	: FCustomTableTreeNode(InParentTable, InText.Name)
	, Description(InText.Description)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FText FUsedContentGroupNode::GetTooltipText() const
{
	return Description;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FUsedContentSubGroupNode::FUsedContentSubGroupNode(TWeakPtr<FTable> InParentTable, const FText& InDisplayName, const FText& InDescription)
	: FCustomTableTreeNode(InParentTable, InDisplayName)
	, Description(InDescription)
{
}

const FText FUsedContentSubGroupNode::GetTooltipText() const
{
	return Description;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectAllGroupNode::FObjectAllGroupNode(TWeakPtr<FTable> InParentTable, const FText& InDisplayName)
	: FCustomTableTreeNode(InParentTable, InDisplayName)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectGroupingFlat::FObjectGroupingFlat(TFunction<bool()> InIsGroupEnabled, TFunction<bool()> InIsGroupExpanded, TFunction<FUsedContentGroupText()> InGetGroupText)
	: IsGroupEnabled(MoveTemp(InIsGroupEnabled))
	, IsGroupExpanded(MoveTemp(InIsGroupExpanded))
	, GetGroupText(MoveTemp(InGetGroupText))
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FObjectGroupingFlat::GroupNodes(const TArray<FTableTreeNodePtr>& Nodes, FTableTreeNode& ParentGroup, TWeakPtr<FTable> InParentTable, IAsyncOperationProgress& InAsyncOperationProgress) const
{
	FTreeNodeGroupingFlat::GroupNodes(Nodes, ParentGroup, InParentTable, InAsyncOperationProgress);

	if (InAsyncOperationProgress.ShouldCancelAsyncOp() || ParentGroup.GetParent().IsValid() || ParentGroup.GetChildrenCount() != 1 || !IsGroupEnabled || !IsGroupEnabled())
	{
		return;
	}

	// Taken out without touching their parent pointers, so they can go back unchanged when nothing qualifies.
	const FBaseTreeNodePtr BaseAllGroup = ParentGroup.GetChildren()[0];
	TArray<FBaseTreeNodePtr> AllChildren;
	BaseAllGroup->SwapChildrenFast(AllChildren);

	TArray<FBaseTreeNodePtr> UsedContentNodes;
	TArray<FBaseTreeNodePtr> OtherNodes;
	OtherNodes.Reserve(AllChildren.Num());
	for (const FBaseTreeNodePtr& ChildNode : AllChildren)
	{
		if (InAsyncOperationProgress.ShouldCancelAsyncOp())
		{
			return;
		}

		bool bIsUsedContent = false;
		if (ChildNode->Is<FObjectNode>())
		{
			const FObjectNode& ObjectNode = ChildNode->As<FObjectNode>();
			bIsUsedContent = ObjectOwnership::IsUsedExternalContent(ObjectNode.IsInOtherPackage(), ObjectNode.GetNumReferences(), IsHeldOnlyByContent(ObjectNode));
		}
		if (bIsUsedContent)
		{
			UsedContentNodes.Add(ChildNode);
		}
		else
		{
			OtherNodes.Add(ChildNode);
		}
	}

	if (UsedContentNodes.IsEmpty())
	{
		BaseAllGroup->SwapChildrenFast(AllChildren);
		return;
	}

	const FUsedContentGroupText GroupText = GetGroupText ? GetGroupText() : FUsedContentGroupText::Get(nullptr);
	const TSharedRef<FUsedContentGroupNode> UsedContentGroup = MakeShared<FUsedContentGroupNode>(InParentTable, GroupText);
	UsedContentGroup->SetExpansion(IsGroupExpanded && IsGroupExpanded());
	AddUsedContentNodes(*UsedContentGroup, UsedContentNodes, InParentTable, GroupText);

	// Looks like the base "All" node, and records the group. Both use the default icon, which isn't read here: GetIcon() would
	// need the Insights style while grouping.
	const TSharedRef<FObjectAllGroupNode> AllGroup = MakeShared<FObjectAllGroupNode>(InParentTable, BaseAllGroup->GetDisplayName());
	AllGroup->SetIconColor(BaseAllGroup->GetIconColor());
	AllGroup->SetColor(BaseAllGroup->GetColor());
	AllGroup->SetExpansion(BaseAllGroup->IsExpanded());
	AllGroup->ClearChildren(OtherNodes.Num() + 1);
	for (const FBaseTreeNodePtr& Node : OtherNodes)
	{
		AllGroup->AddChildAndSetParent(Node);
	}
	AllGroup->AddChildAndSetParent(UsedContentGroup);
	AllGroup->SetUsedContentGroup(UsedContentGroup);

	ParentGroup.ClearChildren(1);
	ParentGroup.AddChildAndSetParent(AllGroup);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FObjectGroupingFlat::IsHeldOnlyByContent(const FObjectNode& ObjectNode)
{
	return ObjectNode.HasReferenceData() && ObjectNode.GetLiveness() == TraceServices::EObjectLiveness::HeldOnlyByContent;
}

void FObjectGroupingFlat::AddUsedContentNodes(FTableTreeNode& UsedContentGroup, const TArray<FBaseTreeNodePtr>& UsedContentNodes, TWeakPtr<FTable> InParentTable, const FUsedContentGroupText& Text)
{
	using ObjectOwnership::EUsedContentSubGroup;
	using ObjectOwnership::NumUsedContentSubGroups;
	TArray<FBaseTreeNodePtr> SubGroupNodes[NumUsedContentSubGroups];
	TArray<FBaseTreeNodePtr> UngroupedNodes;
	for (const FBaseTreeNodePtr& Node : UsedContentNodes)
	{
		EUsedContentSubGroup SubGroup = EUsedContentSubGroup::None;
		if (Node->Is<FObjectNode>())
		{
			const FObjectNode& ObjectNode = Node->As<FObjectNode>();
			SubGroup = ObjectOwnership::GetUsedContentSubGroup(ObjectNode.GetLiveness(), ObjectNode.GetNumReferences());
		}
		(SubGroup == EUsedContentSubGroup::None ? UngroupedNodes : SubGroupNodes[int32(SubGroup)]).Add(Node);
	}

	UsedContentGroup.ClearChildren(UngroupedNodes.Num() + NumUsedContentSubGroups);
	for (int32 Index = 0; Index < NumUsedContentSubGroups; ++Index)
	{
		if (SubGroupNodes[Index].IsEmpty())
		{
			continue;
		}
		const TSharedRef<FUsedContentSubGroupNode> SubGroup = MakeShared<FUsedContentSubGroupNode>(InParentTable, Text.SubGroupNames[Index], Text.SubGroupDescriptions[Index]);
		SubGroup->SetExpansion(Text.ExpandedSubGroups.Contains(Text.SubGroupNames[Index].ToString()));
		SubGroup->ClearChildren(SubGroupNodes[Index].Num());
		for (const FBaseTreeNodePtr& Node : SubGroupNodes[Index])
		{
			SubGroup->AddChildAndSetParent(Node);
		}
		UsedContentGroup.AddChildAndSetParent(SubGroup);
	}
	for (const FBaseTreeNodePtr& Node : UngroupedNodes)
	{
		UsedContentGroup.AddChildAndSetParent(Node);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FBaseTreeNodePtr FObjectGroupingFlat::FindUsedContentGroup(const FBaseTreeNode& Root)
{
	if (Root.GetChildrenCount() == 1 && Root.GetChildren()[0]->Is<FObjectAllGroupNode>())
	{
		return Root.GetChildren()[0]->As<FObjectAllGroupNode>().GetUsedContentGroup();
	}
	return FBaseTreeNodePtr();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
