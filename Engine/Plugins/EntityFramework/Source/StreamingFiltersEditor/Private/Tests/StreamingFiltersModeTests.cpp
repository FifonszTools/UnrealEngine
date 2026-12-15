// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Set.h"
#include "SStreamingFiltersBrowser.h"
#include "SStreamingFiltersOutliner.h"
#include "SceneOutlinerMenuContext.h"
#include "StreamingFilterDetails.h"
#include "StreamingFiltersColumns.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersMode.h"
#include "StreamingFiltersTreeItems.h"
#include "Tests/AutomationCommon.h"
#include "Tests/AutomationEditorCommon.h"
#include "ToolMenus.h"
#include "UObject/Package.h"

namespace UE::StreamingFiltersEditor::Tests::Private
{
	/** The names of every entry of the generated context menu, dynamic sections included. */
	static TSet<FName> GetContextMenuEntryNames(const TSharedRef<SStreamingFiltersOutliner>& Outliner)
	{
		USceneOutlinerMenuContext* ContextObject = NewObject<USceneOutlinerMenuContext>(GetTransientPackage());
		ContextObject->SceneOutliner = StaticCastSharedRef<SSceneOutliner>(Outliner);
		const FToolMenuContext Context(ContextObject);

		TSet<FName> EntryNames;
		if (const UToolMenu* Menu = UToolMenus::Get()->GenerateMenu(FStreamingFiltersMode::ContextMenuName, Context))
		{
			for (const FToolMenuSection& Section : Menu->Sections)
			{
				for (const FToolMenuEntry& Entry : Section.Blocks)
				{
					EntryNames.Add(Entry.Name);
				}
			}
		}
		return EntryNames;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersMenusTest, "Editor.SceneGraph.StreamingFilters.Menus",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStreamingFiltersMenusTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersEditor::Tests::Private;

	const TSharedRef<SStreamingFiltersBrowser> Browser = SNew(SStreamingFiltersBrowser);
	const TSharedPtr<SStreamingFiltersOutliner> Outliner = Browser->GetOutliner();
	if (!TestTrue(TEXT("The browser has an outliner"), Outliner.IsValid()))
	{
		return false;
	}
	FStreamingFiltersMode* Mode = const_cast<FStreamingFiltersMode*>(static_cast<const FStreamingFiltersMode*>(Outliner->GetMode()));
	if (!TestNotNull(TEXT("The outliner runs the Streaming Filters mode"), Mode))
	{
		return false;
	}

	// Creating a context menu registers it, as right-clicking the outliner does.
	Mode->CreateContextMenu();
	TestTrue(TEXT("Context menu registered"), UToolMenus::Get()->IsMenuRegistered(FStreamingFiltersMode::ContextMenuName));

	const TSet<FName> EntryNames = GetContextMenuEntryNames(Outliner.ToSharedRef());
	const TCHAR* KeptEntries[] =
	{
		TEXT("AddSelectedEntitiesToSelectedFilters"),
		TEXT("RemoveSelectedEntitiesFromSelectedFilters"),
		TEXT("SelectEntitiesInFilters"),
		TEXT("AddEntitiesToSelection"),
		TEXT("DeselectEntities"),
		TEXT("CollapseAllFilters"),
		TEXT("ExpandAllFilters"),
		TEXT("MakeAllFiltersVisible"),
		TEXT("OpenVerseClass"),
		TEXT("MakeCurrentStreamingFilters"),
		TEXT("RemoveCurrentStreamingFilters"),
		TEXT("ClearCurrentStreamingFilters"),
	};
	for (const TCHAR* Entry : KeptEntries)
	{
		TestTrue(FString::Printf(TEXT("Context menu has %s"), Entry), EntryNames.Contains(FName(Entry)));
	}

	// The actor Data Layers Outliner actions that do not map onto streaming filters are not offered.
	const TCHAR* DroppedEntries[] =
	{
		TEXT("CreateNewDataLayerWithAsset"),
		TEXT("CreateNewDataLayer"),
		TEXT("CreateNewPrivateDataLayer"),
		TEXT("RenameSelectedDataLayer"),
		TEXT("DeleteSelectedDataLayers"),
		TEXT("MoveSelectedDataLayersTo"),
		TEXT("ForceLoadActorsInDataLayers"),
		TEXT("ReleaseForceLoadActorsInDataLayers"),
		TEXT("BrowseToPluginAsset"),
		TEXT("SetDataLayerState"),
	};
	for (const TCHAR* Entry : DroppedEntries)
	{
		TestFalse(FString::Printf(TEXT("Context menu has no %s"), Entry), EntryNames.Contains(FName(Entry)));
	}

	// The gear menu's toggles: the two filters of the mode (Highlight Selected is a view menu entry of its own).
	const TMap<FName, FSceneOutlinerFilterInfo>& FilterInfos = Mode->GetFilterInfos();
	TestTrue(TEXT("Gear menu has Only Selected"), FilterInfos.Contains(TEXT("ShowOnlySelected")));
	TestTrue(TEXT("Gear menu has Hide Entities"), FilterInfos.Contains(TEXT("HideEntities")));
	TestEqual(TEXT("Gear menu has no other filter toggle"), FilterInfos.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersRowsTest, "Editor.SceneGraph.StreamingFilters.Rows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStreamingFiltersRowsTest::RunTest(const FString& Parameters)
{
	// A new map can regenerate Verse packages a few frames later, replacing the filter classes: the outliner built after
	// that must still have a row for every filter class.
	FAutomationEditorCommonUtils::CreateNewMap();
	ADD_LATENT_AUTOMATION_COMMAND(FWaitLatentCommand(2.0f));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this]()
	{
		const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
		if (!TestNotNull(TEXT("UStreamingFiltersEditorSubsystem"), Subsystem))
		{
			return true;
		}
		const TArray<UClass*> FilterClasses(Subsystem->GetFilterClasses());
		TestFalse(TEXT("Filter classes are listed (run with -EnablePlugins=StreamingFiltersTests)"), FilterClasses.IsEmpty());

		const TSharedRef<SStreamingFiltersBrowser> Browser = SNew(SStreamingFiltersBrowser);
		const TSharedPtr<SStreamingFiltersOutliner> Outliner = Browser->GetOutliner();
		if (!TestTrue(TEXT("The browser has an outliner"), Outliner.IsValid()))
		{
			return true;
		}
		TestTrue(TEXT("The Entities column is shown by default"), Outliner->GetColumns().Contains(FStreamingFiltersEntityCountColumn::GetID()));

		// The outliner fills its tree on tick.
		Outliner->Tick(FGeometry(), 0.0, 0.0f);
		for (const UClass* FilterClass : FilterClasses)
		{
			TestTrue(FString::Printf(TEXT("Row for %s"), *UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass)),
				Outliner->GetTreeItem(FStreamingFilterTreeItem::ComputeTreeItemID(FilterClass)).IsValid());
		}
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersDetailsTest, "Editor.SceneGraph.StreamingFilters.Details",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStreamingFiltersDetailsTest::RunTest(const FString& Parameters)
{
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (!TestNotNull(TEXT("UStreamingFiltersEditorSubsystem"), Subsystem))
	{
		return false;
	}

	// The StreamingFiltersTests plugin's layers (run with -EnablePlugins=StreamingFiltersTests).
	auto FindFilter = [Subsystem](const TCHAR* Name) -> UClass*
	{
		for (UClass* FilterClass : Subsystem->GetFilterClasses())
		{
			if (UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass) == Name)
			{
				return FilterClass;
			}
		}
		return nullptr;
	};
	UClass* GameplayLayer = FindFilter(TEXT("streaming_filters_test_gameplay_layer"));
	UClass* ActivatedLayer = FindFilter(TEXT("streaming_filters_test_other_gameplay_layer"));
	UClass* AnyLayer = FindFilter(TEXT("streaming_filters_test_any_layer"));
	UClass* PlainFilter = FindFilter(TEXT("streaming_filters_test_filter"));
	if (!TestTrue(TEXT("Test filters are listed (run with -EnablePlugins=StreamingFiltersTests)"), GameplayLayer && ActivatedLayer && AnyLayer && PlainFilter))
	{
		return false;
	}

	const TSharedRef<SStreamingFiltersBrowser> Browser = SNew(SStreamingFiltersBrowser);
	const TSharedPtr<SStreamingFiltersOutliner> Outliner = Browser->GetOutliner();
	if (!TestTrue(TEXT("The browser has an outliner"), Outliner.IsValid()))
	{
		return false;
	}
	Outliner->Tick(FGeometry(), 0.0, 0.0f);

	// Selecting rows in the outliner fills the details panel, one object per selected filter.
	for (UClass* FilterClass : { GameplayLayer, ActivatedLayer, AnyLayer, PlainFilter })
	{
		const FSceneOutlinerTreeItemPtr Item = Outliner->GetTreeItem(FStreamingFilterTreeItem::ComputeTreeItemID(FilterClass));
		if (TestTrue(FString::Printf(TEXT("Row for %s"), *FilterClass->GetName()), Item.IsValid()))
		{
			// As a Ctrl+click does: the outliner ignores Direct selection changes, and SetItemSelection clears the others.
			Outliner->AddToSelection(Item, ESelectInfo::OnMouseClick);
		}
	}
	const TArray<UStreamingFilterDetails*> Details = Browser->GetDisplayedDetails();
	TestEqual(TEXT("One details object per selected filter"), Details.Num(), 4);

	auto FindDetails = [&Details](const UClass* FilterClass) -> const UStreamingFilterDetails*
	{
		const UStreamingFilterDetails* const* Found = Details.FindByPredicate([FilterClass](const UStreamingFilterDetails* Entry) { return Entry && Entry->GetFilterClass() == FilterClass; });
		return Found ? *Found : nullptr;
	};
	const UStreamingFilterDetails* GameplayDetails = FindDetails(GameplayLayer);
	const UStreamingFilterDetails* ActivatedDetails = FindDetails(ActivatedLayer);
	const UStreamingFilterDetails* AnyDetails = FindDetails(AnyLayer);
	const UStreamingFilterDetails* PlainDetails = FindDetails(PlainFilter);
	if (!GameplayDetails || !ActivatedDetails || !AnyDetails || !PlainDetails)
	{
		AddError(TEXT("Details for every selected filter"));
		return false;
	}

	TestEqual(TEXT("Type of a gameplay layer"), GameplayDetails->Type.ToString(), FString(TEXT("Gameplay Data Layer")));
	TestEqual(TEXT("Type of a plain filter"), PlainDetails->Type.ToString(), FString(TEXT("Streaming Filter")));
	TestEqual(TEXT("Default initial state of a gameplay layer"), GameplayDetails->InitialState.ToString(), FString(TEXT("Unloaded")));
	TestEqual(TEXT("Declared initial state of a gameplay layer"), ActivatedDetails->InitialState.ToString(), FString(TEXT("Activated")));
	TestTrue(TEXT("An any layer starts Unloaded, then computes"), AnyDetails->InitialState.ToString().StartsWith(TEXT("Unloaded")));
	TestEqual(TEXT("Member layers of the any layer"), AnyDetails->MemberLayers.Num(), 2);
	TestTrue(TEXT("A plain streaming filter has no data layer initial state"), PlainDetails->InitialState.IsEmpty());

	// Open Verse Class: the test classes are in an engine plugin, outside the current Verse project, so their file is found
	// by searching the plugin's Verse files. The lines are those of StreamingFiltersTestLayers.verse.
	const TPair<UClass*, int32> ExpectedLines[] = { { GameplayLayer, 10 }, { ActivatedLayer, 13 }, { AnyLayer, 17 }, { PlainFilter, 21 } };
	for (const TPair<UClass*, int32>& Expected : ExpectedLines)
	{
		FString FilePath;
		int32 Line = 0;
		const FString What = UStreamingFiltersEditorSubsystem::GetFilterDisplayName(Expected.Key);
		TestTrue(FString::Printf(TEXT("%s: Verse source found"), *What), Subsystem->FindFilterVerseSource(Expected.Key, FilePath, Line));
		TestTrue(FString::Printf(TEXT("%s: declared in StreamingFiltersTestLayers.verse"), *What), FilePath.EndsWith(TEXT("StreamingFiltersTestLayers.verse")));
		TestEqual(FString::Printf(TEXT("%s: declaration line"), *What), Line, Expected.Value);
		TestTrue(FString::Printf(TEXT("%s: Open Verse Class is enabled"), *What), Subsystem->CanOpenFilterVerseClass(Expected.Key));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
