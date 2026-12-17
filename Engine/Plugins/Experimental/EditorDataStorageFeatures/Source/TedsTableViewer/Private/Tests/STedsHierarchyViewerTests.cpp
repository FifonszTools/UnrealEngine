// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "HierarchyViewerIntefaces.h"
#include "Input/HittestGrid.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Styling/WidgetStyle.h"
#include "TedsRowArrayNode.h"
#include "Tests/TedsTableViewerTestTypes.h"
#include "Types/PaintArgs.h"
#include "Widgets/STedsHierarchyViewer.h"
#include "Widgets/STedsTreeView.h"
#include "Widgets/SWindow.h"

PRAGMA_DISABLE_INTERNAL_WARNINGS

namespace UE::Editor::DataStorage::TableViewerTests
{
	// Keeps the parents itself, so the test rows need no registered hierarchy
	class FTestHierarchyData final : public IHierarchyViewerDataInterface
	{
	public:
		virtual RowHandle GetParent(const ICoreProvider& Storage, RowHandle InRow) const override
		{
			const RowHandle* Parent = Parents.Find(InRow);
			return Parent ? *Parent : InvalidRowHandle;
		}

		// Only a shift-click on an expander walks the hierarchy
		virtual void WalkDepthFirst(const ICoreProvider& Storage, RowHandle InRow, ICoreProvider::FHierarchyIterationCallback VisitFn,
			ICoreProvider::ETraversalOrder TraversalOrder) const override
		{
		}

		TMap<RowHandle, RowHandle> Parents;
	};

	// A hierarchy viewer over rows of the table viewer test table, painted by hand in a window that is never shown
	struct FHierarchyViewerTestFixture
	{
		~FHierarchyViewerTestFixture()
		{
			// The viewer goes first: it removes its UI rows
			Window.Reset();
			TreeView.Reset();
			Viewer.Reset();
			for (const RowHandle Row : Rows)
			{
				Storage->RemoveRow(Row);
			}
		}

		bool Init(FAutomationTestBase& Test)
		{
			Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			IUiProvider* StorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
			if (!Test.TestNotNull(TEXT("TEDS"), Storage) || !Test.TestNotNull(TEXT("TEDS UI"), StorageUi))
			{
				return false;
			}
			RegisterTestWidgetConstructors(*StorageUi);
			// Tables can't be unregistered, so this is the table of the table viewer spec
			const FName TableName("TedsTableViewerTests");
			Table = Storage->FindTable(TableName);
			if (Table == InvalidTableHandle)
			{
				Table = Storage->RegisterTable({ FTypedElementLabelColumn::StaticStruct() }, TableName);
			}
			return true;
		}

		// A top-level row when Parent is not a row. Once the viewer exists, it sees the row on the next Refresh
		RowHandle AddRow(RowHandle Parent = InvalidRowHandle)
		{
			const RowHandle Row = Storage->AddRow(Table);
			Storage->ChangeColumns(Row).AddData(FTypedElementLabelColumn{ .Label = TEXT("Row") }).AddZeroed<FTedsTableViewerTestTag>().Commit();
			Rows.Add(Row);
			if (Storage->IsRowAvailable(Parent))
			{
				HierarchyData->Parents.Add(Row, Parent);
			}
			if (RowNode)
			{
				RowNode->GetMutableRows().Add(Row);
				RowNode->MarkDirty();
			}
			return Row;
		}

		void MakeViewer(bool bExpandNewRows)
		{
			RowNode = MakeShared<QueryStack::FRowArrayNode>(FRowHandleArray(FRowHandleArrayView(Rows, FRowHandleArrayView::EFlags::IsUnique)));
			const TArray<TWeakObjectPtr<const UScriptStruct>> Columns = { FTedsTableViewerTestNameColumnTag::StaticStruct() };
			Viewer = SNew(SHierarchyViewer, HierarchyData)
				.AllNodeProvider(RowNode)
				.CellWidgetPurpose(GetTestCellPurpose())
				.Columns(Columns)
				.ExpandNewRows(bExpandNewRows);
			HittestGrid.SetHittestArea(FVector2f::ZeroVector, ViewSize);
			Window = SNew(SWindow).ClientSize(ViewSize);
			Window->SetContent(Viewer.ToSharedRef());
			Refresh();

			// The viewer only holds its tree once it has rows to show
			TArray<TSharedRef<SWidget>> Pending = { Viewer.ToSharedRef() };
			while (!Pending.IsEmpty() && !TreeView)
			{
				const TSharedRef<SWidget> Widget = Pending.Pop();
				if (Widget->GetType() == FName("STedsTreeView"))
				{
					TreeView = StaticCastSharedRef<STedsTreeView>(Widget);
				}
				FChildren* Children = Widget->GetChildren();
				for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				{
					Pending.Add(Children->GetChildAt(Index));
				}
			}
		}

		// Painting by hand is what ticks the tree, so it handles refreshes and scroll requests as it does in the editor
		void PaintFrames(int32 NumFrames)
		{
			const FGeometry RootGeometry = FGeometry::MakeRoot(ViewSize, FSlateLayoutTransform());
			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				Window->SlatePrepass(1.0f);
				FSlateWindowElementList ElementList(Window);
				FPaintArgs PaintArgs(nullptr, HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f);
				Viewer->Paint(PaintArgs, RootGeometry, RootGeometry.GetLayoutBoundingRect(), ElementList, 0, FWidgetStyle(), true);
			}
		}

		// The model takes row changes on the core ticker. No time passes, so other tickers' delays don't run early
		void Refresh()
		{
			FTSTicker::GetCoreTicker().Tick(0.0f);
			PaintFrames(3);
		}

		bool IsOnScreen(RowHandle Row) const
		{
			return TreeView && TreeView->IsItemVisible(FTedsRowHandle{ Row });
		}

		ICoreProvider* Storage = nullptr;
		TableHandle Table = InvalidTableHandle;
		TArray<RowHandle> Rows;
		TSharedRef<FTestHierarchyData> HierarchyData = MakeShared<FTestHierarchyData>();
		TSharedPtr<QueryStack::FRowArrayNode> RowNode;
		TSharedPtr<SHierarchyViewer> Viewer;
		TSharedPtr<STedsTreeView> TreeView;
		TSharedPtr<SWindow> Window;
		FHittestGrid HittestGrid;
		// About fifteen rows fit
		const FVector2f ViewSize = FVector2f(400.0f, 300.0f);
	};
}

/**
 * A row selected from outside the viewer, such as an entity picked in the prefab editor viewport, can sit far down a list whose rows
 * are expanded by default. Those rows have to be expanded before they get a widget, or they open after the scroll and push the row away.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTedsHierarchyViewerScrollIntoViewTest, "Editor.DataStorage.TableViewer.HierarchyViewer.ScrollIntoView", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FTedsHierarchyViewerScrollIntoViewTest::RunTest(const FString& Parameters)
{
	using namespace UE::Editor::DataStorage;

	TableViewerTests::FHierarchyViewerTestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return false;
	}

	// A root, its children, their leaves, and the target under one leaf, so that it has two ancestors to collapse
	constexpr int32 NumChildren = 100;
	constexpr int32 NumLeavesPerChild = 3;
	const RowHandle Root = Fixture.AddRow();
	RowHandle TargetGrandParent = InvalidRowHandle;
	RowHandle TargetParent = InvalidRowHandle;
	for (int32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
	{
		const RowHandle Child = Fixture.AddRow(Root);
		for (int32 LeafIndex = 0; LeafIndex < NumLeavesPerChild; ++LeafIndex)
		{
			const RowHandle Leaf = Fixture.AddRow(Child);
			if (ChildIndex == 80 && LeafIndex == 0)
			{
				TargetGrandParent = Child;
				TargetParent = Leaf;
			}
		}
	}
	const RowHandle Target = Fixture.AddRow(TargetParent);

	Fixture.MakeViewer(/*bExpandNewRows*/ true);
	TestEqual(TEXT("Rows are expanded by default before they have a widget"), Fixture.Viewer->GetNumDisplayedRows(), Fixture.Rows.Num());

	Fixture.Viewer->SetRowExpansion(TargetGrandParent, false);
	Fixture.Viewer->SetRowExpansion(TargetParent, false);
	Fixture.PaintFrames(2);
	if (!TestFalse(TEXT("Before the scroll, the target is not on screen"), Fixture.IsOnScreen(Target)))
	{
		return false;
	}

	Fixture.Viewer->ExpandWithParents(TargetParent);
	Fixture.Viewer->ScrollIntoView(Target);
	Fixture.PaintFrames(2);
	TestTrue(TEXT("The scroll brings the target on screen"), Fixture.IsOnScreen(Target));
	Fixture.PaintFrames(5);
	TestTrue(TEXT("The target stays on screen"), Fixture.IsOnScreen(Target));

	return true;
}

/**
 * A row added after the viewer was built has no UI row to keep its expansion. Expanding it by default must give it one, or the
 * default is applied again each time the tree is refreshed and a collapse does not hold.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTedsHierarchyViewerCollapseNewRowTest, "Editor.DataStorage.TableViewer.HierarchyViewer.CollapseNewRow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FTedsHierarchyViewerCollapseNewRowTest::RunTest(const FString& Parameters)
{
	using namespace UE::Editor::DataStorage;

	TableViewerTests::FHierarchyViewerTestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return false;
	}

	// Enough rows above the new one that it gets no widget
	const RowHandle Root = Fixture.AddRow();
	for (int32 ChildIndex = 0; ChildIndex < 100; ++ChildIndex)
	{
		Fixture.AddRow(Root);
	}
	Fixture.MakeViewer(/*bExpandNewRows*/ true);

	const RowHandle NewParent = Fixture.AddRow();
	Fixture.AddRow(NewParent);
	Fixture.Refresh();
	if (!TestFalse(TEXT("The new row is not on screen"), Fixture.IsOnScreen(NewParent)))
	{
		return false;
	}
	TestTrue(TEXT("The new row is expanded by default"), Fixture.Viewer->IsRowExpanded(NewParent));

	Fixture.Viewer->CollapseAll();
	Fixture.PaintFrames(2);
	TestFalse(TEXT("The new row stays collapsed"), Fixture.Viewer->IsRowExpanded(NewParent));

	return true;
}

PRAGMA_ENABLE_INTERNAL_WARNINGS

#endif // WITH_AUTOMATION_TESTS
