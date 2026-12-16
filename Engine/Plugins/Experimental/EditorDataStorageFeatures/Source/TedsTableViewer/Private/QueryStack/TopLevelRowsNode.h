// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "TedsQueryStackInterfaces.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"

#define UE_API TEDSTABLEVIEWER_API

namespace UE::Editor::DataStorage
{
	class IHierarchyViewerDataInterface;
}

namespace UE::Editor::DataStorage::QueryStack
{
	// A custom query stack node to get top level rows of the given rows to display in the hierarchy viewer
	class FTopLevelRowsNode : public IRowNode
	{
	public:
	
		
		//  With bInParentFallsBackToVisibleAncestor, a row whose parent isn't in the rows shows under the nearest ancestor. It shows up as a top level row otherwise
		UE_API FTopLevelRowsNode(const ICoreProvider* InStorage, TSharedPtr<IHierarchyViewerDataInterface> InHierarchyData, TSharedPtr<IRowNode> InParent,
			bool bInParentFallsBackToVisibleAncestor = true);
		virtual ~FTopLevelRowsNode() override = default;
		
		/** Retrieve access to the rows used by this node. */
		virtual FRowHandleArrayView GetRows() const override;
		virtual FRowHandleArray& GetMutableRows() override;
		virtual RevisionId GetRevision() const override;
		virtual void VisitParents(ParentListCallback Callback) override;

		/** The row Row shows under: its parent, or with the fallback, its nearest ancestor among the parent node's rows as of the last update. */
		UE_API RowHandle GetShownParent(RowHandle Row) const;
		
	protected:
		virtual void Update(FTimespan AllottedTime) override;
		void UpdateRows();
	protected:
		RevisionId Revision = 0;
		const ICoreProvider* Storage = nullptr;
		TSharedPtr<IHierarchyViewerDataInterface> HierarchyData;
		TSharedPtr<IRowNode> Parent;
		FRowHandleArray Rows;
		FRowHandleArray SortedParentNodeRows;
		RevisionId CachedParentRevision = TNumericLimits<RevisionId>::Max();
		bool bParentFallsBackToVisibleAncestor = true;
	};
}

#undef UE_API
