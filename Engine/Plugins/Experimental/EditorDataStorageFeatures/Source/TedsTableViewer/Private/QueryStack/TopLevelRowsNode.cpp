// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryStack/TopLevelRowsNode.h"

#include "HierarchyViewerIntefaces.h"

namespace UE::Editor::DataStorage::QueryStack
{
	namespace Private
	{
		static constexpr int32 MaxHierarchyWalkIterations = 10000;
	}

	FTopLevelRowsNode::FTopLevelRowsNode(const ICoreProvider* InStorage, TSharedPtr<IHierarchyViewerDataInterface> InHierarchyData, TSharedPtr<IRowNode> InParent,
		bool bInParentFallsBackToVisibleAncestor)
			: Storage(InStorage)
			, HierarchyData(MoveTemp(InHierarchyData))
			, Parent(MoveTemp(InParent))
			, bParentFallsBackToVisibleAncestor(bInParentFallsBackToVisibleAncestor)
	{
		checkf(HierarchyData, TEXT("This node requires a valid hierarchy to view"))
		UpdateRows();
	}

	FRowHandleArrayView FTopLevelRowsNode::GetRows() const
	{
		return Rows.GetRows();
	}

	FRowHandleArray& FTopLevelRowsNode::GetMutableRows()
	{
		return Rows;
	}

	INode::RevisionId FTopLevelRowsNode::GetRevision() const
	{
		return Revision;
	}

	void FTopLevelRowsNode::Update(FTimespan AllottedTime)
	{
		if (Parent->GetRevision() != CachedParentRevision)
		{
			UpdateRows();
			CachedParentRevision = Parent->GetRevision();
			Revision++;
		}
	}

	void FTopLevelRowsNode::VisitParents(ParentListCallback Callback)
	{
		Callback(Parent);
	}

	RowHandle FTopLevelRowsNode::GetShownParent(RowHandle Row) const
	{
		RowHandle ParentRow = HierarchyData->GetParent(*Storage, Row);
		if (!bParentFallsBackToVisibleAncestor)
		{
			return ParentRow;
		}

		// Sanity check in case there are loops in the hierarchy
		int32 MaxIterations = Private::MaxHierarchyWalkIterations;
		while (Storage->IsRowAvailable(ParentRow) && !SortedParentNodeRows.Contains(ParentRow))
		{
			if (!ensureMsgf(--MaxIterations > 0, TEXT("Reached max iterations when looking for the shown parent of row %llu"), Row.AsNumber()))
			{
				return InvalidRowHandle;
			}
			ParentRow = HierarchyData->GetParent(*Storage, ParentRow);
		}
		return ParentRow;
	}

	void FTopLevelRowsNode::UpdateRows()
	{
		Rows.Empty();
		SortedParentNodeRows = FRowHandleArray(Parent->GetRows());
		SortedParentNodeRows.Sort();
		
		for (RowHandle Row : Parent->GetRows())
		{
			RowHandle ParentRow = GetShownParent(Row);
			
			// If the row doesn't have a parent, it is a top level node and can be added
			if (Storage->IsRowAvailable(ParentRow))
			{
				// If the filtered list contains the parent of the row, it has a visible parent and thus is not a top-level node
				if(!SortedParentNodeRows.Contains(ParentRow))
				{
					Rows.Add(Row);
				}
			}
			else
			{
				Rows.Add(Row);
			}
		}
	}
}
