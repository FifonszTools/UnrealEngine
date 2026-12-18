// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

// The gym this test builds (UE::EntityMetaData::Tests::Content::PrepareGym) is compiled only with the automation worker
#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Containers/Ticker.h"
#include "Editor.h"
#include "EntityClassMetaData.h"
#include "Read/EntityMetaDataInheritanceLevelsReport.h"
#include "EntityMetaDataPackageScan.h"
#include "EntityMetaDataStore.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaDataViewer/EntityMetaDataGridModel.h"
#include "EntityMetaDataViewerTestUtils.h"
#include "Tests/EntityMetaDataInheritanceLevelsReportChecks.h"
#include "MetaDataViewer/EntityMetaDataTreeModel.h"
#include "MetaDataViewer/SEntityMetaDataGrid.h"
#include "MetaDataViewer/SEntityMetaDataViewer.h"
#include "Misc/AutomationTest.h"
#include "Tests/EntityMetaDataTestContentFolder.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Compose/EntityMetaDataCompose.h"
#include "Subsystems/SubsystemCollection.h"
#include "UObject/Package.h"
#include "UObject/PackageOffsetTableBuilder.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Docking/SDockTab.h"

/**
 * The metadata viewer on the entity metadata gym, the content the entity metadata tests build (Content::PrepareGym, which the EntityMetaData
 * module exposes to this module's tests in Tests/EntityMetaDataTestContentFolder.h, with the test folder it is built in).
 */
namespace UE::EntityMetaData::Tests::ViewerGym
{
	/**
	 * Whether every level of InReport that has a record folds again to exactly the composed record and issues compose stored for the level's
	 * node (Tests::DoesLevelMatchCompose), the instance level read from the editor world's store.
	 */
	static bool DoesEveryLevelMatchCompose(const Read::FEntityInheritanceLevelsReport& InReport)
	{
		UEntityWorldMetaData* WorldMetaData = GEditor != nullptr ? UEntityWorldMetaData::Get(GEditor->GetEditorWorldContext().World()) : nullptr;
		if (WorldMetaData == nullptr)
		{
			return false;
		}
		return !InReport.Levels.ContainsByPredicate([WorldMetaData](const Read::FEntityInheritanceLevelsReport::FLevel& Level) { return !Tests::DoesLevelMatchCompose(WorldMetaData->GetStore(), UEntityClassMetaData::Get(), Level); });
	}

	/**
	 * Sets a bool console variable on for the scope (code priority), restoring it after; a value set with a higher priority is left alone.
	 * bApplied says whether the variable exists and is on.
	 */
	struct FScopedBoolSettingOn
	{
		IConsoleVariable* Variable = nullptr;
		bool bPrevious = false;
		EConsoleVariableFlags PreviousSetBy = ECVF_SetByConstructor;
		bool bApplied = false;

		explicit FScopedBoolSettingOn(const TCHAR* InName)
			: Variable(IConsoleManager::Get().FindConsoleVariable(InName))
		{
			if (Variable != nullptr)
			{
				bPrevious = Variable->GetBool();
				PreviousSetBy = (EConsoleVariableFlags)(Variable->GetFlags() & ECVF_SetByMask);
				if (PreviousSetBy <= ECVF_SetByCode)
				{
					Variable->Set(true, ECVF_SetByCode);
				}
				bApplied = Variable->GetBool();
			}
		}

		~FScopedBoolSettingOn()
		{
			if (Variable == nullptr)
			{
				return;
			}
			if (PreviousSetBy < ECVF_SetByCode)
			{
				// Removing the code priority value gives the variable back the value and priority of the highest one remaining
				Variable->Unset(ECVF_SetByCode);
				// A variable without priority history (a delegated one) ignores Unset: put the value back at code priority instead
				if ((Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCode)
				{
					Variable->Set(bPrevious, ECVF_SetByCode);
				}
			}
			else if (PreviousSetBy == ECVF_SetByCode)
			{
				// Code priority holds a single value, which the Set above replaced: put it back
				Variable->Set(bPrevious, ECVF_SetByCode);
			}
		}

		UE_NONCOPYABLE(FScopedBoolSettingOn);
	};

	/**
	 * The first tree item whose path holds every string of InParts in order, anything between them, or null. Example: the parts
	 * { "Case40_MatNestedParams", "Inner", "NestParams" } find the entity NestParams under Inner under the instance Case40_MatNestedParams.
	 */
	static TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> FindTreeItem(const TArray<TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem>>& InItems, const TArray<FString>& InParts)
	{
		for (const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem>& Item : InItems)
		{
			const FString Path = Item->Path.ToString();
			int32 From = 0;
			bool bMatches = true;
			for (const FString& Part : InParts)
			{
				const int32 Found = Path.Find(Part, ESearchCase::IgnoreCase, ESearchDir::FromStart, From);
				bMatches = bMatches && Found != INDEX_NONE;
				From = Found != INDEX_NONE ? Found + Part.Len() : From;
			}
			if (bMatches)
			{
				return Item;
			}
			if (TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> Found = FindTreeItem(Item->Children, InParts))
			{
				return Found;
			}
		}
		return nullptr;
	}

	/** The row of the field InFieldPath ("Slots[Tan].ScalarParameters.MyScalarParam": slot, then parameter) of a material metadata struct in InModel, or null. */
	static const Editor::Viewer::FGridRow* FindMaterialFieldRow(const Editor::Viewer::FGridModel& InModel, const FString& InFieldPath)
	{
		const Editor::Viewer::FGridRow* Found = nullptr;
		InModel.ForEachRow([&Found, &InFieldPath](const Editor::Viewer::FGridRow& Row, int32 Depth)
		{
			if (Found == nullptr && Row.Kind == Editor::Viewer::EGridRowKind::MetaDataField && Row.FieldPath.Equals(InFieldPath, ESearchCase::IgnoreCase))
			{
				Found = &Row;
			}
		});
		return Found;
	}

	/** The index of the column (and of the cell in each row) named InLabel in InModel, or INDEX_NONE. */
	static int32 FindColumn(const Editor::Viewer::FGridModel& InModel, const FString& InLabel)
	{
		return InModel.GetColumns().IndexOfByPredicate([&InLabel](const Editor::Viewer::FGridColumn& Column) { return Column.Label.ToString() == InLabel; });
	}

	/**
	 * Whether a material field's value InValue is the expected InExpected: a number is compared as a number with the whole value (3.0 does not
	 * match 13.000000); a whole struct text "(...)" must be the value exactly (a color's "(R=0.250000,G=0.500000,B=0.750000,A=1.000000)"); a
	 * struct field's "Name=" is looked for in the value (a color's "R="); any other text, an asset name or path, must appear as a whole name, not
	 * inside a longer one (Black does not match BlackX).
	 */
	static bool IsExpectedMaterialValue(const FString& InValue, const FString& InExpected)
	{
		double Expected = 0.0;
		if (LexTryParseString(Expected, *InExpected))
		{
			double Value = 0.0;
			return InValue.IsNumeric() && LexTryParseString(Value, *InValue) && Value == Expected;
		}
		if (InExpected.StartsWith(TEXT("(")))
		{
			return InValue == InExpected;
		}
		if (InExpected.EndsWith(TEXT("=")))
		{
			return InValue.Contains(InExpected);
		}
		auto IsNameChar = [](TCHAR Char) { return FChar::IsAlnum(Char) || Char == TEXT('_'); };
		for (int32 Start = InValue.Find(InExpected); Start != INDEX_NONE; Start = InValue.Find(InExpected, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start + 1))
		{
			const int32 End = Start + InExpected.Len();
			if ((Start == 0 || !IsNameChar(InValue[Start - 1])) && (End == InValue.Len() || !IsNameChar(InValue[End])))
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * Checks one material field of the entity Viewer has selected: the field InFieldPath's composed value is InComposedText
	 * (IsExpectedMaterialValue) and comes from the level of the column at InSetterColumn (Composed bar in that level's color), and that level's
	 * cell is marked written there. InCase names the gym case in the test's messages.
	 */
	static void TestMaterialField(FAutomationTestBase& InTest, const Editor::Viewer::FGridModel& InModel, const TCHAR* InCase, const FString& InFieldPath, int32 InSetterColumn, const FString& InComposedText)
	{
		const Editor::Viewer::FGridRow* Row = FindMaterialFieldRow(InModel, InFieldPath);
		if (!InTest.TestNotNull(FString::Printf(TEXT("%s: a row for %s"), InCase, *InFieldPath), Row) || !InTest.TestTrue(FString::Printf(TEXT("%s: the column of the level that sets %s"), InCase, *InFieldPath), InModel.GetColumns().IsValidIndex(InSetterColumn) && Row->Cells.IsValidIndex(InSetterColumn)))
		{
			return;
		}
		const Editor::Viewer::FGridCell& Composed = Row->Cells[0];
		const Editor::Viewer::FGridCell& Setter = Row->Cells[InSetterColumn];
		const FString SetterName = InModel.GetColumns()[InSetterColumn].Label.ToString();
		InTest.TestTrue(FString::Printf(TEXT("%s: %s resolves to '%s' (is '%s')"), InCase, *InFieldPath, *InComposedText, *Composed.Value), IsExpectedMaterialValue(Composed.Value, InComposedText));
		InTest.TestTrue(FString::Printf(TEXT("%s: %s comes from %s, its bar"), InCase, *InFieldPath, *SetterName), Composed.SourceLevel == InModel.GetColumns()[InSetterColumn].LevelIndex && Composed.Bar == Editor::Viewer::EGridCellBar::Level);
		InTest.TestTrue(FString::Printf(TEXT("%s: %s written at %s (%s)"), InCase, *InFieldPath, *SetterName, LexToString(Setter.State)), Setter.State == Editor::Viewer::EGridCellState::Written && Setter.Value == Composed.Value);
	}

	/**
	 * While alive: SceneGraph.EntityMetaData.Enabled on (code priority) and the class and world metadata subsystems created, unless entity
	 * metadata already runs; as FEntityMetaDataViewerSpec::EnableSubsystems does for the spec's Its. At the end, the variable gets back its
	 * value and priority (FScopedBoolSettingOn): a false set with code priority over a true set with a lower priority is false again.
	 */
	struct FScopedViewerSubsystems
	{
		/** The console variable that enables entity metadata (registered by the EntityMetaData module). */
		static constexpr const TCHAR* MetaDataEnabledName = TEXT("SceneGraph.EntityMetaData.Enabled");

		/**
		 * Set when entity metadata did not run: turning the variable on creates the class and world metadata, which starts its resolved
		 * entity tree, and restoring it removes them in the reverse order (ApplyEntityMetaDataEnabledChange).
		 */
		TOptional<FScopedBoolSettingOn> EnabledSetting;

		FScopedViewerSubsystems()
		{
			if (!IsEnabled())
			{
				EnabledSetting.Emplace(MetaDataEnabledName);
			}
		}

		UE_NONCOPYABLE(FScopedViewerSubsystems);
	};

	/**
	 * The viewer's tab on a gym built in the test's own folder (Content::PrepareGym in a FScopedTestContentFolder, deleted after):
	 * the tree lists the gym's entities, and selecting one entity fills the grid with that entity's levels, the values each level wrote and
	 * what is composed; each level read again matches what compose stored. Both views of the grid are checked: the Result view's metadata
	 * structs, and the Saved records view's saved values.
	 *
	 * The entity selected: MidFlags, a child entity of Case30_L2MidFlags, an instance of the gym prefab Prefab_MatrixL2 (derived from the
	 * prefab Prefab_MatrixL1, whose template has the child MidFlags) placed in the gym map. Three levels: the instance, Prefab_MatrixL2,
	 * Prefab_MatrixL1. TranslucencySortPriority: 17 composed (the instance wrote 17), 13 at Prefab_MatrixL2 (written there), and marked at
	 * Prefab_MatrixL1 too, which added the mesh component (with its class default): the grid marks a metadata field at every level that
	 * changed its component, not per field. MidFlags is inherited from Prefab_MatrixL2; Case30_L2MidFlags itself was created in the map.
	 *
	 * Then BaseValue, a child entity of Case20_L1Untouched, an instance of Prefab_MatrixL1 that changes nothing: Prefab_MatrixL1, the base
	 * prefab, sets BaseValue's mesh CastShadow off and its TranslucencySortPriority to 11, so FEntityMetaDataMeshComponentValues shows both as
	 * written at the Prefab_MatrixL1 column, which supplies the composed values. And the tree lists the child Case05_RemoveEntity's instance
	 * removed (a removed entity, "removed at" the instance).
	 *
	 * Then the material cases (Case35 to Case42, children of instances of the prefabs Prefab_MatBase, Prefab_MatDerived derived from it, and
	 * Prefab_MatNested holding an instance of it; built only where the VerseContent plugin holds the tests' content): every truck's
	 * Tan slot holds a wrapper of the test material M_TestTan (parameters MyScalarParam, MyColorParam, MyTextureParam). For each case, the
	 * Tan slot's field of FEntityMetaDataMeshComponentMaterials that a level sets (the slot's material, M_TestSecond, or the scalar, color
	 * and texture parameters) resolves to that level's value, from that level's column, written there. Case41: a parameter set at two levels
	 * resolves to the nearer level's value. Case42: a parameter set on a slot a nearer level replaces does not resolve to that parameter's value.
	 *
	 * Then Case43_UnsavedPrefabChild, an instance of Prefab_LateChild, which gained the child AddedAfterMapSave after the map was saved: the
	 * tree lists the child with "Show prefab children the map does not save" on, and not with it off. And in a store of the test's own, an
	 * instance of Prefab_LateChild that moves from the map package to a package of its own, the new package applied first: the tree reports
	 * the instance dirty without its subtree, and the row of AddedAfterMapSave under it still takes the instance's new package, as a model
	 * built from the tree gives it.
	 *
	 * Last, the gym's inline map (entities saved inside the map package): Inline01_MoveChild's Cube, a child the instance moved inline, has
	 * the instance's level (in the map package) and Prefab_Base's; Inline05_AuthoredEntity's InlineChild, a child of an entity authored in
	 * the map, has its own level only.
	 *
	 * Manual tier (StressFilter, ManualOnly.EntityMetaData): the test builds and saves the whole gym and loads its map, far slower than the viewer
	 * checks of SceneGraph.EntityMetaData.Viewer, which run in automated passes. Needs the package offset table that locates the records,
	 * compiled in unless the target sets WITH_OFFSET_TABLE to 0: without it the test says it is skipped and succeeds, as every test that saves metadata content
	 * does. Without the VerseEngineAssets plugin, whose shapes the gym uses, there is nothing to check (an info).
	 */
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataViewerGymTest, "ManualOnly.EntityMetaData.Viewer.FillsTheGridOnAGeneratedGym", EAutomationTestFlags::EditorContext | EAutomationTestFlags::StressFilter)
	bool FEntityMetaDataViewerGymTest::RunTest(const FString& Parameters)
	{
		if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
		{
			return false;
		}
#if !WITH_OFFSET_TABLE
		AddInfo(TEXT("The package offset table that locates the structured metadata is not compiled into this target (WITH_OFFSET_TABLE is 0): skipped"));
		return true;
#else
		if (!FSlateApplication::IsInitialized())
		{
			AddError(TEXT("No Slate application"));
			return false;
		}
		const FScopedViewerSubsystems Subsystems;
		if (!TestTrue(TEXT("Entity metadata is enabled"), IsEnabled()))
		{
			return false;
		}
		if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
		{
			AddInfo(TEXT("The VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project: nothing to check."));
			return true;
		}
		const bool bMaterialCases = UE::EntityMetaData::Tests::Content::HasGymMaterialCasePlugins();

		// The gym, built in the test's own folder, which saves without source control; the folder is deleted at the end
		const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ViewerGym"));
		const FString PackagePath = TestContent.GetPackagePath();
		// The settings the gym is saved with, as SceneGraph.EntityMetaData.BuildGym saves it: the package offset table that locates the
		// records, the package structured metadata, one file per entity and one file per prefab entity
		const FScopedBoolSettingOn OffsetTable(TEXT("save.PackageOffsetTableEnabled"));
		const FScopedBoolSettingOn PackageStructuredMetadata(TEXT("Entity.PackageStructuredMetadataEnabled"));
		const FScopedBoolSettingOn OneFilePerEntity(TEXT("Entity.OneFilePerEntityEnabled"));
		const FScopedBoolSettingOn OneFilePerPrefabEntity(TEXT("Entity.OneFilePerPrefabEntityEnabled"));
		if (!TestTrue(TEXT("The saving settings are in effect"), OffsetTable.bApplied && PackageStructuredMetadata.bApplied && OneFilePerEntity.bApplied && OneFilePerPrefabEntity.bApplied))
		{
			return false;
		}
		FString MapFilename;
		FString InlineMapFilename;
		if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, PackagePath, MapFilename, &InlineMapFilename))
		{
			return false;
		}
		// The class metadata hears of the prefabs saved after the map (queued for the next tick): their metadata is read again
		FTSTicker::GetCoreTicker().Tick(0.0f);
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

		// A viewer the user opened keeps its filter and options, and closing it would close the user's tab: the test needs a viewer of its own
		if (Editor::Viewer::FEntityMetaDataViewerTab::FindViewer().IsValid())
		{
			AddWarning(TEXT("The entity metadata viewer is already open: close it and run the test again."));
			return true;
		}
		const TSharedPtr<SDockTab> Tab = FGlobalTabmanager::Get()->TryInvokeTab(Editor::Viewer::FEntityMetaDataViewerTab::TabId);
		const TSharedPtr<Editor::Viewer::SEntityMetaDataViewer> Viewer = Editor::Viewer::FEntityMetaDataViewerTab::FindViewer();
		if (!TestNotNull(TEXT("The tab spawned"), Tab.Get()) || !TestNotNull(TEXT("Its viewer"), Viewer.Get()))
		{
			return false;
		}
		const Editor::Viewer::EGridView ViewBefore = Viewer->GetGridView();
		ON_SCOPE_EXIT
		{
			Viewer->SetGridView(ViewBefore);
			Tab->RequestCloseTab();
		};
		Viewer->SetShowInheritedFields(false);
		Viewer->SetGridView(Editor::Viewer::EGridView::Result);
		Viewer->Rebuild();
		TestTrue(TEXT("The tree lists the gym's entities"), Viewer->GetModel().Num() > 100);

		// MidFlags, the child of the instance Case30_L2MidFlags: three levels, the mesh sort priority written by the instance (17) and
		// Prefab_MatrixL2 (13)
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> MidFlags = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Case30_L2MidFlags"), TEXT("MidFlags") });
		if (!TestNotNull(TEXT("Case30's MidFlags is in the tree"), MidFlags.Get()))
		{
			return false;
		}
		Viewer->SelectEntity(MidFlags->Path);
		const TSharedPtr<Editor::Viewer::SEntityMetaDataGrid> Grid = Viewer->GetGrid();
		if (!TestNotNull(TEXT("The side panel has a grid"), Grid.Get()))
		{
			return false;
		}
		const TArray<FName> ExpectedColumns = { Editor::Viewer::SEntityMetaDataGrid::PropertyColumnId, FName(TEXT("Composed")), FName(TEXT("Level0")), FName(TEXT("Level1")), FName(TEXT("Level2")), FName(TEXT("ClassDefaults")) };
		TestTrue(TEXT("The grid's columns: Property, Composed, the instance, Prefab_MatrixL2, Prefab_MatrixL1, Class defaults"), UE::EntityMetaData::Editor::Viewer::FEntityMetaDataGridTestAccess::GetColumnIds(*Grid) == ExpectedColumns);
		TestTrue(TEXT("The grid shows rows"), UE::EntityMetaData::Editor::Viewer::FEntityMetaDataGridTestAccess::NumRootRows(*Grid) > 1);
		const Editor::Viewer::FGridModel& Model = Viewer->GetGridModel();
		if (TestEqual(TEXT("Five model columns"), Model.GetColumns().Num(), 5))
		{
			TestEqual(TEXT("The nearest prefab level"), Model.GetColumns()[2].Label.ToString(), FString(TEXT("Prefab_MatrixL2")));
			TestEqual(TEXT("The farthest prefab level"), Model.GetColumns()[3].Label.ToString(), FString(TEXT("Prefab_MatrixL1")));
		}
		// The first row of that label: the FEntityMetaDataMeshComponentValues field (the Result view has no saved value rows)
		const Editor::Viewer::FGridRow* Priority = UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Model, TEXT("TranslucencySortPriority"));
		if (TestNotNull(TEXT("A row for the mesh sort priority"), Priority) && TestEqual(TEXT("A cell per column"), Priority->Cells.Num(), 5))
		{
			TestTrue(TEXT("It is the metadata struct's field"), Priority->Kind == Editor::Viewer::EGridRowKind::MetaDataField);
			TestTrue(TEXT("Composed: 17, from the instance, without an icon"), Priority->Cells[0].Value == TEXT("17") && Priority->Cells[0].State == Editor::Viewer::EGridCellState::NotTouched && Priority->Cells[0].SourceLevel == 0 && Priority->Cells[0].Bar == Editor::Viewer::EGridCellBar::Level);
			TestTrue(TEXT("The instance: 17, written"), Priority->Cells[1].Value == TEXT("17") && Priority->Cells[1].State == Editor::Viewer::EGridCellState::Written);
			TestTrue(TEXT("Prefab_MatrixL2: 13, written"), Priority->Cells[2].Value == TEXT("13") && Priority->Cells[2].State == Editor::Viewer::EGridCellState::Written);
			TestTrue(TEXT("Prefab_MatrixL1: added the mesh component with the class default sort priority, so not marked (per field)"), Priority->Cells[3].State == Editor::Viewer::EGridCellState::NotTouched && Priority->Cells[3].bGreyed);
		}
		TestNotNull(TEXT("The mesh component's metadata struct is shown"), UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Model, *FEntityMetaDataMeshComponentValues::StaticStruct()->GetStructCPPName()));
		// The Saved records view: the level columns only, and the values the levels' records saved
		Viewer->SetGridView(Editor::Viewer::EGridView::SavedRecords);
		TestEqual(TEXT("Saved records: one column per level"), Viewer->GetGridModel().GetColumns().Num(), 3);
		// The columns go from the instance to Prefab_MatrixL1: the instance saved 17, Prefab_MatrixL2 saved 13, Prefab_MatrixL1 added the mesh
		// component with the class default and saved no value
		const Editor::Viewer::FGridRow* SavedPriority = UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Viewer->GetGridModel(), TEXT("TranslucencySortPriority"));
		if (TestNotNull(TEXT("Saved records: a row for the mesh sort priority"), SavedPriority) && TestEqual(TEXT("Saved records: a cell per level"), SavedPriority->Cells.Num(), 3))
		{
			TestEqual(TEXT("Saved records: the instance saved 17"), SavedPriority->Cells[0].Value, FString(TEXT("17")));
			TestEqual(TEXT("Saved records: Prefab_MatrixL2 saved 13"), SavedPriority->Cells[1].Value, FString(TEXT("13")));
			TestTrue(TEXT("Saved records: Prefab_MatrixL1 saved no sort priority"), SavedPriority->Cells[2].Value.IsEmpty());
		}
		TestTrue(TEXT("Switching the view keeps the selected entity"), Viewer->GetEntityLevelsReport().Levels.Num() == 3);
		Viewer->SetGridView(Editor::Viewer::EGridView::Result);
		TestTrue(TEXT("Every level read again as compose stored it"), DoesEveryLevelMatchCompose(Viewer->GetEntityLevelsReport()));
		TestFalse(TEXT("MidFlags: inherited, not created at its level"), MidFlags->bCreatedAtThisLevel);
		TestNotNull(TEXT("The entity row: inherited from Prefab_MatrixL2"), UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Model, TEXT("inherited from Prefab_MatrixL2")));
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> Case30 = MidFlags->Parent.Pin();
		TestTrue(TEXT("Case30_L2MidFlags: created at its level, in the map"), Case30.IsValid() && Case30->bCreatedAtThisLevel);

		// The base prefab writes BaseValue's mesh values: shown written at its column, which supplies the composed values
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> BaseValue = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Case20_L1Untouched"), TEXT("BaseValue") });
		if (TestNotNull(TEXT("Case20's BaseValue is in the tree"), BaseValue.Get()))
		{
			Viewer->SelectEntity(BaseValue->Path);
			const Editor::Viewer::FGridModel& BaseModel = Viewer->GetGridModel();
			const int32 BaseLevel = Viewer->GetEntityLevelsReport().Levels.Num() - 1;
			const Editor::Viewer::FGridRow* CastShadow = UE::EntityMetaData::Tests::Viewer::FindRowByLabel(BaseModel, TEXT("CastShadow"));
			const Editor::Viewer::FGridRow* BasePriority = UE::EntityMetaData::Tests::Viewer::FindRowByLabel(BaseModel, TEXT("TranslucencySortPriority"));
			if (TestTrue(TEXT("BaseValue: two levels, its CastShadow and sort priority fields"), BaseLevel == 1 && CastShadow != nullptr && BasePriority != nullptr && CastShadow->Kind == Editor::Viewer::EGridRowKind::MetaDataField && BasePriority->Kind == Editor::Viewer::EGridRowKind::MetaDataField))
			{
				TestEqual(TEXT("The farthest level is Prefab_MatrixL1"), BaseModel.GetColumns()[BaseLevel + 1].Label.ToString(), FString(TEXT("Prefab_MatrixL1")));
				TestTrue(TEXT("Prefab_MatrixL1: CastShadow off, written there"), CastShadow->Cells[BaseLevel + 1].State == Editor::Viewer::EGridCellState::Written && CastShadow->Cells[BaseLevel + 1].Value == TEXT("False"));
				TestTrue(TEXT("Prefab_MatrixL1: sort priority 11, written there"), BasePriority->Cells[BaseLevel + 1].State == Editor::Viewer::EGridCellState::Written && BasePriority->Cells[BaseLevel + 1].Value == TEXT("11"));
				TestTrue(TEXT("Composed: from Prefab_MatrixL1, its bar"), BasePriority->Cells[0].SourceLevel == BaseLevel && BasePriority->Cells[0].Bar == Editor::Viewer::EGridCellBar::Level && BasePriority->Cells[BaseLevel + 1].Bar == Editor::Viewer::EGridCellBar::Level);
				TestTrue(TEXT("The instance changes nothing: its value at that level, greyed, without an icon"), BasePriority->Cells[1].Value == TEXT("11") && BasePriority->Cells[1].bGreyed && BasePriority->Cells[1].State == Editor::Viewer::EGridCellState::NotTouched);
			}
		}

		// The tree lists the removed child of Case05_RemoveEntity, greyed
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> Case05 = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Case05_RemoveEntity") });
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem>* Removed = Case05.IsValid() ? Case05->Children.FindByPredicate([](const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem>& Child) { return Child->bRemoved; }) : nullptr;
		if (TestTrue(TEXT("Case05_RemoveEntity's removed child is listed"), Removed != nullptr))
		{
			TestTrue(TEXT("Removed at the instance"), (*Removed)->RemovedAt.ToString().StartsWith(TEXT("Case05_RemoveEntity")));
			Viewer->SelectEntity((*Removed)->Path);
			TestTrue(TEXT("Selected: no levels to read"), Viewer->GetEntityLevelsReport().Levels.IsEmpty());
		}
		TestTrue(TEXT("Removed entities counted"), Viewer->GetModel().NumRemoved() > 0);
		Viewer->SetShowRemoved(false);
		TestEqual(TEXT("Show removed off: none listed"), Viewer->GetModel().NumRemoved(), 0);
		Viewer->SetShowRemoved(true);

		// The material cases: each selects the case's truck child and checks the Tan slot's fields of FEntityMetaDataMeshComponentMaterials. The
		// columns: Composed, the instance (column 1), then the prefab levels nearest first, found by name. Not in a gym built without their
		// plugins
		if (!bMaterialCases)
		{
			AddInfo(TEXT("The VerseContent plugin is not enabled in this project or holds no entity metadata test content: the gym has no material cases (Case35 to Case42) to check."));
		}
		auto SelectCaseChild = [this, &Viewer, bMaterialCases](const TArray<FString>& Parts) -> bool
		{
			if (!bMaterialCases)
			{
				return false;
			}
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> Item = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), Parts);
			if (!TestNotNull(FString::Printf(TEXT("%s is in the tree"), *FString::Join(Parts, TEXT("."))), Item.Get()))
			{
				return false;
			}
			Viewer->SelectEntity(Item->Path);
			return true;
		};
		const Editor::Viewer::FGridModel& MatModel = Viewer->GetGridModel();
		const FString SecondMaterial(TEXT("M_TestSecond"));
		const int32 InstanceColumn = 1;

		// Case35: Prefab_MatDerived replaced MidSlot's Tan material with the second material
		if (SelectCaseChild({ TEXT("Case35_MatDerivedSlot"), TEXT("MidSlot") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case35"), TEXT("Slots[Tan].Material"), FindColumn(MatModel, TEXT("Prefab_MatDerived")), SecondMaterial);
		}
		// Case36: Prefab_MatDerived set the three parameters of MidParams' Tan material
		if (SelectCaseChild({ TEXT("Case36_MatDerivedParams"), TEXT("MidParams") }))
		{
			const int32 Derived = FindColumn(MatModel, TEXT("Prefab_MatDerived"));
			TestMaterialField(*this, MatModel, TEXT("Case36"), TEXT("Slots[Tan].ScalarParameters.MyScalarParam"), Derived, TEXT("1.25"));
			TestMaterialField(*this, MatModel, TEXT("Case36"), TEXT("Slots[Tan].ColorParameters.MyColorParam"), Derived, TEXT("(R=0.250000,G=0.500000,B=0.750000,A=1.000000)"));
			TestMaterialField(*this, MatModel, TEXT("Case36"), TEXT("Slots[Tan].TextureParameters.MyTextureParam"), Derived, TEXT("WhiteSquareTexture"));
		}
		// Case37: the instance replaced LeafSlot's Tan material with the second material
		if (SelectCaseChild({ TEXT("Case37_MatInstanceSlot"), TEXT("LeafSlot") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case37"), TEXT("Slots[Tan].Material"), InstanceColumn, SecondMaterial);
		}
		// Case38: the instance set the three parameters of LeafParams' Tan material
		if (SelectCaseChild({ TEXT("Case38_MatInstanceParams"), TEXT("LeafParams") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case38"), TEXT("Slots[Tan].ScalarParameters.MyScalarParam"), InstanceColumn, TEXT("2.25"));
			TestMaterialField(*this, MatModel, TEXT("Case38"), TEXT("Slots[Tan].ColorParameters.MyColorParam"), InstanceColumn, TEXT("(R=0.750000,G=0.500000,B=0.250000,A=1.000000)"));
			TestMaterialField(*this, MatModel, TEXT("Case38"), TEXT("Slots[Tan].TextureParameters.MyTextureParam"), InstanceColumn, TEXT("/Engine/EngineResources/Black"));
		}
		// Case39: Prefab_MatNested replaced the Tan material of NestSlot, a child of the instance of Prefab_MatBase it holds (Inner)
		if (SelectCaseChild({ TEXT("Case39_MatNestedSlot"), TEXT("Inner"), TEXT("NestSlot") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case39"), TEXT("Slots[Tan].Material"), FindColumn(MatModel, TEXT("Prefab_MatNested")), SecondMaterial);
		}
		// Case40: Prefab_MatNested set the three parameters of Inner's NestParams' Tan material
		if (SelectCaseChild({ TEXT("Case40_MatNestedParams"), TEXT("Inner"), TEXT("NestParams") }))
		{
			const int32 Nested = FindColumn(MatModel, TEXT("Prefab_MatNested"));
			TestMaterialField(*this, MatModel, TEXT("Case40"), TEXT("Slots[Tan].ScalarParameters.MyScalarParam"), Nested, TEXT("3.25"));
			TestMaterialField(*this, MatModel, TEXT("Case40"), TEXT("Slots[Tan].ColorParameters.MyColorParam"), Nested, TEXT("R="));
			TestMaterialField(*this, MatModel, TEXT("Case40"), TEXT("Slots[Tan].TextureParameters.MyTextureParam"), Nested, TEXT("GradientTexture0"));
		}
		// Case41: Prefab_MatDerived set TwoLevels' scalar to 1.5, the instance to 3: the nearer level wins, 1.5 stays in its column
		if (SelectCaseChild({ TEXT("Case41_MatParamTwoLevels"), TEXT("TwoLevels") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case41"), TEXT("Slots[Tan].ScalarParameters.MyScalarParam"), InstanceColumn, TEXT("3.0"));
			const Editor::Viewer::FGridRow* Scalar = FindMaterialFieldRow(MatModel, TEXT("Slots[Tan].ScalarParameters.MyScalarParam"));
			const int32 Derived = FindColumn(MatModel, TEXT("Prefab_MatDerived"));
			if (TestTrue(TEXT("Case41: the scalar row, with Prefab_MatDerived's column"), Scalar != nullptr && Scalar->Cells.IsValidIndex(Derived)))
			{
				TestTrue(TEXT("Case41: Prefab_MatDerived's 1.5, written there"), IsExpectedMaterialValue(Scalar->Cells[Derived].Value, TEXT("1.5")) && Scalar->Cells[Derived].State == Editor::Viewer::EGridCellState::Written);
			}
		}
		// Case42: Prefab_MatDerived set ParamThenSlot's scalar to 2.5, the instance replaced the slot: the second material, and no 2.5
		if (SelectCaseChild({ TEXT("Case42_MatParamUnderReplacedSlot"), TEXT("ParamThenSlot") }))
		{
			TestMaterialField(*this, MatModel, TEXT("Case42"), TEXT("Slots[Tan].Material"), InstanceColumn, SecondMaterial);
			const Editor::Viewer::FGridRow* Scalar = FindMaterialFieldRow(MatModel, TEXT("Slots[Tan].ScalarParameters.MyScalarParam"));
			const int32 Derived = FindColumn(MatModel, TEXT("Prefab_MatDerived"));
			if (TestTrue(TEXT("Case42: the scalar row, with Prefab_MatDerived's column"), Scalar != nullptr && Scalar->Cells.IsValidIndex(Derived)))
			{
				TestTrue(TEXT("Case42: Prefab_MatDerived's 2.5, written there"), IsExpectedMaterialValue(Scalar->Cells[Derived].Value, TEXT("2.5")) && Scalar->Cells[Derived].State == Editor::Viewer::EGridCellState::Written);
				TestTrue(TEXT("Case42: not composed to 2.5 (set on the wrapper the instance replaced)"), !IsExpectedMaterialValue(Scalar->Cells[0].Value, TEXT("2.5")));
			}
		}

		// Case43: Prefab_LateChild gained the child AddedAfterMapSave after the map was saved, so no package of the map saves it: listed with
		// "Show prefab children the map does not save" on, not with it off
		const TArray<FString> LateChildParts = { TEXT("Case43_UnsavedPrefabChild"), TEXT("AddedAfterMapSave") };
		TestTrue(TEXT("Show prefab children the map does not save: on by default"), Viewer->GetShowUnsavedPrefabChildren());
		TestTrue(TEXT("The gym has a prefab child the map does not save"), Viewer->GetModel().NumUnsavedPrefabChildren() > 0);
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> LateChild = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), LateChildParts);
		if (TestNotNull(TEXT("On: Case43's AddedAfterMapSave is listed"), LateChild.Get()))
		{
			TestTrue(TEXT("Case43's AddedAfterMapSave: a prefab child the map does not save, inherited"), LateChild->bUnsavedPrefabChild && !LateChild->bCreatedAtThisLevel);
			Viewer->SelectEntity(LateChild->Path);
			TestNotNull(TEXT("Case43's AddedAfterMapSave: inherited from Prefab_LateChild"), UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Viewer->GetGridModel(), TEXT("inherited from Prefab_LateChild")));
		}
		const int32 NumUnsaved = Viewer->GetModel().NumUnsavedPrefabChildren();
		Viewer->SetShowUnsavedPrefabChildren(false);
		TestNull(TEXT("Off: Case43's AddedAfterMapSave is not listed"), FindTreeItem(Viewer->GetModel().GetFilteredRoots(), LateChildParts).Get());
		TestEqual(TEXT("Off: still counted"), Viewer->GetModel().NumUnsavedPrefabChildren(), NumUnsaved);
		// The selected AddedAfterMapSave, hidden by the option: both panels say so (not "no longer in the store"), and the selection is kept
		const FText NotInTree = FText::FromString(TEXT("Not in the tree: hidden by the current options, or no longer in the store."));
		if (LateChild.IsValid())
		{
			TestEqual(TEXT("Off: the selection is kept"), Viewer->GetSelectedPath(), LateChild->Path);
			TestEqual(TEXT("Off: the grid's header says the entity is hidden or gone"), Viewer->GetGridHeaderText().ToString(), NotInTree.ToString());
			TestTrue(TEXT("Off: the details say the entity is hidden or gone"), Viewer->GetDetailsMessages().Num() == 1 && Viewer->GetDetailsMessages()[0].ToString() == NotInTree.ToString());
		}
		Viewer->SetShowUnsavedPrefabChildren(true);
		if (LateChild.IsValid())
		{
			TestEqual(TEXT("On again: AddedAfterMapSave is still selected"), Viewer->GetSelectedPath(), LateChild->Path);
			TestNotNull(TEXT("On again: its grid is back (inherited from Prefab_LateChild)"), UE::EntityMetaData::Tests::Viewer::FindRowByLabel(Viewer->GetGridModel(), TEXT("inherited from Prefab_LateChild")));
			TestTrue(TEXT("On again: the details no longer say it is hidden"), !Viewer->GetDetailsMessages().ContainsByPredicate([&NotInTree](const FText& Line) { return Line.ToString() == NotInTree.ToString(); }));
		}

		// A saved ancestor moving to another package: an instance of Prefab_LateChild in a store of the test's own, moved from the map package to
		// a package of its own with the new package applied first. The record keeps its node and the tree reports it dirty without its subtree,
		// so the model refreshes the instance's row only: the row of AddedAfterMapSave, which takes its parent's package, must follow it
		// Found again: the option toggles above built the model again
		const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> LateInstance = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Case43_UnsavedPrefabChild") });
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		if (TestTrue(TEXT("Package move: Case43's instance, with its class, and the class metadata"), LateInstance.IsValid() && !LateInstance->ClassPath.IsNull() && ClassMetaData != nullptr))
		{
			const FName MoveMapPackage(TEXT("/Temp/ViewerGymPackageMove"));
			const FName MoveOwnPackage(TEXT("/Temp/ViewerGymPackageMove/Case43Moved"));
			const FString LevelEntityPath(TEXT("/Temp/ViewerGymPackageMove.ViewerGymPackageMove:PersistentLevel.LevelEntity"));
			const FString InstancePath = LevelEntityPath + TEXT(".Case43Moved");
			const FTopLevelAssetPath LateClassPath = LateInstance->ClassPath;
			auto MakeMapPackage = [&MoveMapPackage, &LevelEntityPath, &InstancePath, &LateClassPath](bool bInWithInstance)
			{
				FPackageContents Contents;
				Contents.PackageName = MoveMapPackage;
				Contents.Entities.AddDefaulted_GetRef().Path = FSoftObjectPath(LevelEntityPath);
				if (bInWithInstance)
				{
					FPackageEntity& Instance = Contents.Entities.AddDefaulted_GetRef();
					Instance.Path = FSoftObjectPath(InstancePath);
					Instance.ClassPath = LateClassPath;
				}
				return Contents;
			};
			FPackageContents Moved;
			Moved.PackageName = MoveOwnPackage;
			FPackageEntity& MovedInstance = Moved.Entities.AddDefaulted_GetRef();
			MovedInstance.Path = FSoftObjectPath(InstancePath);
			MovedInstance.ClassPath = LateClassPath;
			MovedInstance.bExternalPackage = true;

			// The level entity of the test's map package is listed without a record: composing reports it not usable (RecordMissing), once
			AddExpectedMessagePlain(TEXT("is not usable: RecordMissing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			FEntityMetaDataStore Store;
			Store.ApplyPackage(MakeMapPackage(/*bInWithInstance*/ true));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			Read::FResolvedEntityTree Tree(Store, ClassMetaData);
			Store.OnChanging().AddLambda([&Tree](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& InPending)
			{
				Read::FResolvedEntityTreeOwnerAccess::OnStoreChanging(Tree, InStore, InPending);
			});
			Read::FResolvedEntityTreeOwnerAccess::Build(Tree);
			Editor::Viewer::FEntityMetaDataTreeModel Applied;
			Applied.Build(Tree);
			TArray<Read::FResolvedEntityTreeChanges> Changed;
			Tree.OnChanged().AddLambda([&Applied, &Changed](const Read::FResolvedEntityTree& InTree, const Read::FResolvedEntityTreeChanges& InChanges)
			{
				Changed.Add(InChanges);
				Applied.ApplyTreeChanges(InTree, InChanges);
			});
			const TArray<FString> MovedChildParts = { TEXT("Case43Moved"), TEXT("AddedAfterMapSave") };
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> ChildBefore = FindTreeItem(Applied.GetFilteredRoots(), MovedChildParts);
			TestTrue(TEXT("Package move: before, AddedAfterMapSave is a prefab child the map does not save, in the map package"), ChildBefore.IsValid() && ChildBefore->bUnsavedPrefabChild && ChildBefore->PackageName == MoveMapPackage);
			FEntityMetaDataChanges Changes;
			Store.ApplyPackage(Moved, &Changes);
			Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Tree, Store, Changes);
			Changes = FEntityMetaDataChanges();
			Store.ApplyPackage(MakeMapPackage(/*bInWithInstance*/ false), &Changes);
			Read::FResolvedEntityTreeOwnerAccess::OnStoreChanged(Tree, Store, Changes);
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			Tree.FlushPendingChanges();
			const Read::FResolvedEntityId InstanceNode = Tree.FindByStoreEntity(Store.FindEntity(FSoftObjectPath(InstancePath)));
			const Read::FResolvedEntityUpdated* Updated = Changed.Num() == 1 ? Changed[0].Updated.FindByPredicate([InstanceNode](const Read::FResolvedEntityUpdated& Entry) { return Entry.Id == InstanceNode; }) : nullptr;
			TestTrue(TEXT("Package move: the tree reports the instance updated without its subtree"), InstanceNode.IsSet() && Updated != nullptr && !Updated->bSubtree);
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> ChildAfter = FindTreeItem(Applied.GetFilteredRoots(), MovedChildParts);
			Editor::Viewer::FEntityMetaDataTreeModel Built;
			Built.Build(Tree);
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> ChildBuilt = FindTreeItem(Built.GetFilteredRoots(), MovedChildParts);
			TestTrue(TEXT("Package move: AddedAfterMapSave takes the instance's new package"), ChildAfter.IsValid() && ChildAfter->PackageName == MoveOwnPackage);
			TestTrue(TEXT("Package move: as a model built from the tree gives it"), ChildAfter.IsValid() && ChildBuilt.IsValid() && ChildAfter->PackageName == ChildBuilt->PackageName);
		}

		// The inline map (GymInlineMapName in the EntityMetaData module's tests): entities saved inside the map package. A child an instance
		// moved inline (Inline01_MoveChild's Cube: the instance's level and Prefab_Base's), and the child of an entity authored in the map
		// (Inline05_AuthoredEntity's InlineChild: its own level only)
		if (TestTrue(TEXT("The inline map is on disk"), IFileManager::Get().FileExists(*InlineMapFilename)))
		{
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			FEditorFileUtils::LoadMap(InlineMapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			Viewer->Rebuild();
			TestTrue(TEXT("Inline map: the tree lists its entities"), Viewer->GetModel().Num() > 10);
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> MovedCube = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Inline01_MoveChild"), TEXT("Cube") });
			if (TestNotNull(TEXT("Inline map: Inline01_MoveChild's Cube is in the tree"), MovedCube.Get()))
			{
				Viewer->SelectEntity(MovedCube->Path);
				const Read::FEntityInheritanceLevelsReport& Report = Viewer->GetEntityLevelsReport();
				TestTrue(TEXT("Inline map: Cube's levels, the instance's and Prefab_Base's"), Report.Levels.Num() == 2 && Report.Levels[0].Kind == Read::EInheritanceLevelKind::Instance);
				TestTrue(TEXT("Inline map: Cube saved in the map package"), Report.Levels.Num() > 0 && Report.Levels[0].PackageName.ToString().EndsWith(TEXT("Gym_Map_Inline")));
				TestTrue(TEXT("Inline map: every level read again as compose stored it"), DoesEveryLevelMatchCompose(Report));
				TestEqual(TEXT("Inline map: the grid's columns (Composed, two levels, Class defaults)"), Viewer->GetGridModel().GetColumns().Num(), 4);
			}
			const TSharedPtr<Editor::Viewer::FEntityMetaDataTreeItem> InlineChild = FindTreeItem(Viewer->GetModel().GetFilteredRoots(), { TEXT("Inline05_AuthoredEntity"), TEXT("InlineChild") });
			if (TestNotNull(TEXT("Inline map: Inline05_AuthoredEntity's InlineChild is in the tree"), InlineChild.Get()))
			{
				Viewer->SelectEntity(InlineChild->Path);
				TestTrue(TEXT("Inline map: InlineChild, created at its own level"), InlineChild->bCreatedAtThisLevel && Viewer->GetEntityLevelsReport().Levels.Num() == 1);
			}
		}
		return true;
#endif
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
