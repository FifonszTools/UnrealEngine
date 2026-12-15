// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Columns/EntityMetaDataColumns.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementUIColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "ILevelEditor.h"
#include "ISceneOutliner.h"
#include "ISceneOutlinerTreeItem.h"
#include "Layout/Geometry.h"
#include "LevelEditor.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "Queries/EntityMetaDataOutlinerFactory.h"

namespace UE::EntityEditor::MetaDataOutliner::Tests
{
	using UE::Editor::DataStorage::ICoreProvider;
	using UE::Editor::DataStorage::RowHandle;

	/** The outliners of the level editor, and rows of the entity metadata table made for them. The rows are removed with the object. */
	struct FOutlinerRowsHarness
	{
		ICoreProvider* Storage = nullptr;
		UE::Editor::DataStorage::TableHandle Table = UE::Editor::DataStorage::InvalidTableHandle;
		UE::Editor::DataStorage::FHierarchyHandle Hierarchy;
		UWorld* World = nullptr;
		TArray<TSharedPtr<ISceneOutliner>> Outliners;
		TArray<RowHandle> Rows;

		FOutlinerRowsHarness()
		{
			using namespace UE::Editor::DataStorage;
			Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			if (Storage != nullptr)
			{
				Table = Storage->FindTable(UEntityMetaDataOutlinerFactory::TableName);
				Hierarchy = Storage->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
			}
			World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
			if (FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				if (const TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule->GetLevelEditorInstance().Pin())
				{
					for (const TWeakPtr<ISceneOutliner>& Outliner : LevelEditor->GetAllSceneOutliners())
					{
						if (const TSharedPtr<ISceneOutliner> OutlinerPin = Outliner.Pin())
						{
							Outliners.Add(OutlinerPin);
						}
					}
				}
			}
		}

		~FOutlinerRowsHarness()
		{
			if (Storage != nullptr)
			{
				Storage->BatchRemoveRows(Rows);
				Tick();
			}
		}

		bool IsUsable() const
		{
			return Storage != nullptr && Table != UE::Editor::DataStorage::InvalidTableHandle && Storage->IsValidHierarchyHandle(Hierarchy) && World != nullptr;
		}

		/** A row the outliners of the editor world list: it has the columns of an entity metadata row, with a label and the world. */
		RowHandle AddRow(const TCHAR* InLabel, RowHandle InParent = UE::Editor::DataStorage::InvalidRowHandle)
		{
			const RowHandle Row = Storage->AddRow(Table);
			if (FTypedElementLabelColumn* Label = Storage->GetColumn<FTypedElementLabelColumn>(Row))
			{
				Label->Label = InLabel;
			}
			if (FTypedElementWorldColumn* WorldColumn = Storage->GetColumn<FTypedElementWorldColumn>(Row))
			{
				WorldColumn->World = World;
			}
			if (InParent != UE::Editor::DataStorage::InvalidRowHandle)
			{
				Storage->SetParentRow(Hierarchy, Row, InParent);
			}
			Rows.Add(Row);
			return Row;
		}

		void SetHidden(RowHandle InRow, bool bInHide)
		{
			if (bInHide)
			{
				Storage->AddColumns<FHideRowFromUITag>(InRow);
			}
			else
			{
				Storage->RemoveColumns<FHideRowFromUITag>(InRow);
			}
		}

		/** Several ticks, as an outliner applies what it queued over more than one. */
		void Tick(int32 InNumTicks = 5)
		{
			for (int32 Index = 0; Index < InNumTicks; ++Index)
			{
				for (const TSharedPtr<ISceneOutliner>& Outliner : Outliners)
				{
					Outliner->Tick(FGeometry(), 0.0, 0.016f);
				}
			}
		}

		/** The number of outliners whose tree has an item for the row. */
		int32 NumListing(RowHandle InRow) const
		{
			int32 Num = 0;
			for (const TSharedPtr<ISceneOutliner>& Outliner : Outliners)
			{
				Num += Outliner->GetTreeItem(InRow).IsValid() ? 1 : 0;
			}
			return Num;
		}

		/** The number of outliners whose item for the row is under their item for the parent row. */
		int32 NumListingUnder(RowHandle InRow, RowHandle InParent) const
		{
			int32 Num = 0;
			for (const TSharedPtr<ISceneOutliner>& Outliner : Outliners)
			{
				const FSceneOutlinerTreeItemPtr Item = Outliner->GetTreeItem(InRow);
				const FSceneOutlinerTreeItemPtr ParentItem = Outliner->GetTreeItem(InParent);
				Num += Item.IsValid() && ParentItem.IsValid() && Item->GetParent() == ParentItem ? 1 : 0;
			}
			return Num;
		}
	};
}

/**
 * A row hidden or shown (FHideRowFromUITag added or removed) while no row gains or loses another column of the outliner's query leaves the
 * outliner's tree and comes back to it, with no full refresh asked.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataOutlinerHiddenAndShownRowsTest, "SceneGraph.EntityMetaData.OutlinerRepro.HiddenAndShownRows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityMetaDataOutlinerHiddenAndShownRowsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEditor::MetaDataOutliner::Tests;

	FOutlinerRowsHarness Harness;
	if (!TestTrue(TEXT("TEDS, the metadata table, the editor hierarchy and the editor world are available"), Harness.IsUsable()))
	{
		return false;
	}

	const RowHandle RowA = Harness.AddRow(TEXT("ReproA"));
	const RowHandle RowB = Harness.AddRow(TEXT("ReproB"));
	const RowHandle RowParent = Harness.AddRow(TEXT("ReproParent"));
	const RowHandle RowChild = Harness.AddRow(TEXT("ReproChild"), RowParent);
	Harness.Tick();
	const int32 NumShowing = Harness.NumListing(RowA);
	if (NumShowing == 0)
	{
		AddWarning(TEXT("Skipped: no outliner of the level editor lists the rows of the entity metadata table."));
		return true;
	}
	TestEqual(TEXT("B is listed once created"), Harness.NumListing(RowB), NumShowing);
	TestEqual(TEXT("The child is listed under its parent once created"), Harness.NumListingUnder(RowChild, RowParent), NumShowing);

	// Hidden alone: nothing else changes between two ticks of the outliners
	Harness.SetHidden(RowA, true);
	Harness.Tick();
	TestEqual(TEXT("A hidden alone is not listed"), Harness.NumListing(RowA), 0);
	TestEqual(TEXT("B stays listed when A is hidden"), Harness.NumListing(RowB), NumShowing);

	// Shown alone
	Harness.SetHidden(RowA, false);
	Harness.Tick();
	TestEqual(TEXT("A shown alone is listed again"), Harness.NumListing(RowA), NumShowing);

	// Hidden in the tick where a row is created, then shown alone
	Harness.SetHidden(RowB, true);
	const RowHandle RowC = Harness.AddRow(TEXT("ReproC"));
	Harness.Tick();
	TestEqual(TEXT("B hidden while C is created is not listed"), Harness.NumListing(RowB), 0);
	TestEqual(TEXT("C is listed once created"), Harness.NumListing(RowC), NumShowing);
	Harness.SetHidden(RowB, false);
	Harness.Tick();
	TestEqual(TEXT("B shown alone is listed again"), Harness.NumListing(RowB), NumShowing);

	// Hidden and shown in the same tick: no change for the outliner
	Harness.SetHidden(RowA, true);
	Harness.SetHidden(RowA, false);
	Harness.Tick();
	TestEqual(TEXT("A hidden and shown between two ticks stays listed"), Harness.NumListing(RowA), NumShowing);

	// A parent and its child hidden together, then shown together: the child comes back under its parent
	Harness.SetHidden(RowParent, true);
	Harness.SetHidden(RowChild, true);
	Harness.Tick();
	TestEqual(TEXT("The hidden parent is not listed"), Harness.NumListing(RowParent), 0);
	TestEqual(TEXT("The hidden child is not listed"), Harness.NumListing(RowChild), 0);
	Harness.SetHidden(RowParent, false);
	Harness.SetHidden(RowChild, false);
	Harness.Tick();
	TestEqual(TEXT("The child shown with its parent is listed under it"), Harness.NumListingUnder(RowChild, RowParent), NumShowing);

	// A parent hidden alone: its child stays listed
	Harness.SetHidden(RowParent, true);
	Harness.Tick();
	TestEqual(TEXT("The parent hidden alone is not listed"), Harness.NumListing(RowParent), 0);
	TestEqual(TEXT("The child of a hidden parent stays listed"), Harness.NumListing(RowChild), NumShowing);
	Harness.SetHidden(RowParent, false);
	Harness.Tick();
	TestEqual(TEXT("The parent shown alone is listed again"), Harness.NumListing(RowParent), NumShowing);
	TestEqual(TEXT("The child stays listed when its parent is shown again"), Harness.NumListing(RowChild), NumShowing);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
