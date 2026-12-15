// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityDataLayersTypes.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "LevelEditor.h"
#include "LevelEntity.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "SceneGraphUtil.h"
#include "StreamingComponent.h"
#include "StreamingFilter.h"
#include "StreamingFiltersEditorModule.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "Subsystems/ActorEditorContextSubsystem.h"
#include "TransformEntityComponent.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "Tests/AutomationCommon.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Docking/SDockTab.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::StreamingFiltersTests::Private
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** The concrete filter classes defined by the StreamingFiltersTests plugin's Verse content. */
	struct FTestFilters
	{
		UClass* GameplayLayer = nullptr;
		UClass* OtherGameplayLayer = nullptr;
		UClass* AnyLayer = nullptr;
		UClass* Filter = nullptr;
	};

	const TCHAR* const GameplayLayerPath = TEXT("/UnrealEngine.com/StreamingFiltersTests/streaming_filters_test_gameplay_layer");
	const TCHAR* const OtherGameplayLayerPath = TEXT("/UnrealEngine.com/StreamingFiltersTests/streaming_filters_test_other_gameplay_layer");
	const TCHAR* const AnyLayerPath = TEXT("/UnrealEngine.com/StreamingFiltersTests/streaming_filters_test_any_layer");
	const TCHAR* const FilterPath = TEXT("/UnrealEngine.com/StreamingFiltersTests/streaming_filters_test_filter");

	UStreamingFiltersEditorSubsystem* GetSubsystem(FAutomationTestBase& Test)
	{
		UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
		Test.TestNotNull(TEXT("UStreamingFiltersEditorSubsystem"), Subsystem);
		return Subsystem;
	}

	UClass* FindFilterClass(FAutomationTestBase& Test, TConstArrayView<UClass*> FilterClasses, const TCHAR* Path)
	{
		for (UClass* FilterClass : FilterClasses)
		{
			if (UStreamingFiltersEditorSubsystem::GetFilterPath(FilterClass) == Path)
			{
				return FilterClass;
			}
		}
		Test.AddError(FString::Printf(TEXT("Streaming filter class %s is not listed: run the tests with -EnablePlugins=StreamingFiltersTests."), Path));
		return nullptr;
	}

	bool FindTestFilters(FAutomationTestBase& Test, const UStreamingFiltersEditorSubsystem& Subsystem, FTestFilters& OutFilters)
	{
		const TArray<UClass*> FilterClasses(Subsystem.GetFilterClasses());
		OutFilters.GameplayLayer = FindFilterClass(Test, FilterClasses, GameplayLayerPath);
		OutFilters.OtherGameplayLayer = FindFilterClass(Test, FilterClasses, OtherGameplayLayerPath);
		OutFilters.AnyLayer = FindFilterClass(Test, FilterClasses, AnyLayerPath);
		OutFilters.Filter = FindFilterClass(Test, FilterClasses, FilterPath);
		return OutFilters.GameplayLayer && OutFilters.OtherGameplayLayer && OutFilters.AnyLayer && OutFilters.Filter;
	}

	/** A new blank editor map: entities placed in it can be edited, and nothing the user loaded is modified. */
	UWorld* CreateTestMap(FAutomationTestBase& Test, const UStreamingFiltersEditorSubsystem& Subsystem)
	{
		UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
		if (!Test.TestNotNull(TEXT("New editor map"), World))
		{
			return nullptr;
		}
		Test.TestEqual(TEXT("The subsystem's editor world is the new map"), Subsystem.GetEditorWorld(), World);
		return World;
	}

	/**
	 * An entity placed under the level root entity of World, or under Parent when given, with a transform component:
	 * filters hide an entity through its components' visibility, so the visibility tests need one.
	 */
	verse::entity* CreatePlacedEntity(UWorld* World, verse::entity* Parent = nullptr)
	{
		verse::entity* Entity = Parent
			? UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(TNotNull<verse::entity*>(Parent)))
			: UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(World->PersistentLevel.Get()));
		if (Entity)
		{
			UE::SceneGraphAPI::GetOrCreateComponentByType(Entity, verse::transform_component::StaticClass());
		}
		return Entity;
	}

	bool TestEntityFilters(FAutomationTestBase& Test, const FString& What, const verse::entity* Entity, TConstArrayView<UClass*> Expected)
	{
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s: entity"), *What), Entity))
		{
			return false;
		}
		const TArray<UClass*> Filters = UStreamingFiltersEditorSubsystem::GetEntityFilters(*Entity);
		bool bMatches = Filters.Num() == Expected.Num();
		for (const UClass* FilterClass : Expected)
		{
			bMatches &= Filters.Contains(FilterClass);
		}
		if (!bMatches)
		{
			auto JoinNames = [](TConstArrayView<UClass*> Classes)
			{
				TArray<FString> Names;
				for (const UClass* FilterClass : Classes)
				{
					Names.Add(UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass));
				}
				return FString::Join(Names, TEXT(", "));
			};
			Test.AddError(FString::Printf(TEXT("%s: the entity lists [%s], expected [%s]"), *What, *JoinNames(Filters), *JoinNames(Expected)));
		}
		return bMatches;
	}

	bool HasStreamingComponent(const verse::entity* Entity)
	{
		return Entity && Entity->GetComponentByType<verse::streaming_component>() != nullptr;
	}

	UE::Editor::DataStorage::RowHandle FindEntityRow(verse::entity* Entity)
	{
		using namespace UE::Editor::DataStorage;
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		return (Compatibility && Entity) ? Compatibility->FindRowWithCompatibleObject(Entity) : InvalidRowHandle;
	}

	/** The FVisibleInEditorColumn of an object's TEDS row, visible when the row has none. */
	bool IsRowVisibleInEditor(FAutomationTestBase& Test, const UObject* Object)
	{
		using namespace UE::Editor::DataStorage;
		const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		const RowHandle Row = (Compatibility && Object) ? Compatibility->FindRowWithCompatibleObject(Object) : InvalidRowHandle;
		if (!Storage || Row == InvalidRowHandle)
		{
			Test.AddError(FString::Printf(TEXT("%s has no TEDS row"), *GetNameSafe(Object)));
			return true;
		}
		const FVisibleInEditorColumn* VisibilityColumn = Storage->GetColumn<FVisibleInEditorColumn>(Row);
		return VisibilityColumn ? VisibilityColumn->bIsVisibleInEditor : true;
	}

	/**
	 * Whether an entity shows in the viewports: its own row, which the user's eye sets, and the rows of its components,
	 * which the filter overlay sets. Test entities always have a component (CreatePlacedEntity adds a transform).
	 */
	bool IsEntityVisibleInEditor(FAutomationTestBase& Test, verse::entity* Entity)
	{
		if (!Entity || !IsRowVisibleInEditor(Test, Entity))
		{
			return false;
		}
		const TArray<TNonNullPtr<verse::component>> Components = Entity->GetComponents();
		Test.TestFalse(FString::Printf(TEXT("%s has components"), *Entity->GetName()), Components.IsEmpty());
		for (const TNonNullPtr<verse::component>& Component : Components)
		{
			if (!IsRowVisibleInEditor(Test, Component.Get()))
			{
				return false;
			}
		}
		return true;
	}

	/** Sets an entity's editor visibility the way the user would, outside the subsystem. */
	void SetEntityVisibleInEditor(verse::entity* Entity, bool bVisible)
	{
		using namespace UE::Editor::DataStorage;
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const RowHandle Row = FindEntityRow(Entity);
		if (Storage && Row != InvalidRowHandle)
		{
			Storage->AddColumn(Row, FVisibleInEditorColumn{ .bIsVisibleInEditor = bVisible });
			Storage->AddColumn<FVisibilityChangedTag>(Row);
		}
	}

	void TestSelection(FAutomationTestBase& Test, const FString& What, const UStreamingFiltersEditorSubsystem& Subsystem, TConstArrayView<verse::entity*> Expected)
	{
		const TArray<verse::entity*> Selected(Subsystem.GetSelectedEntities());
		bool bMatches = Selected.Num() == Expected.Num();
		for (verse::entity* Entity : Expected)
		{
			bMatches &= Selected.Contains(Entity);
		}
		if (!bMatches)
		{
			Test.AddError(FString::Printf(TEXT("%s: %d entities selected, expected %d (or not the expected ones)"), *What, Selected.Num(), Expected.Num()));
		}
	}

	TSharedPtr<FTabManager> GetLevelEditorTabManager()
	{
		FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
		return LevelEditorModule ? LevelEditorModule->GetLevelEditorTabManager() : nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersFilterClassesTest, "Editor.SceneGraph.StreamingFilters.FilterClasses", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersFilterClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	TestEqual(TEXT("Kind of the gameplay layer"), UStreamingFiltersEditorSubsystem::GetFilterKind(Filters.GameplayLayer), EStreamingFilterKind::GameplayDataLayer);
	TestEqual(TEXT("Kind of the other gameplay layer"), UStreamingFiltersEditorSubsystem::GetFilterKind(Filters.OtherGameplayLayer), EStreamingFilterKind::GameplayDataLayer);
	TestEqual(TEXT("Kind of the any layer"), UStreamingFiltersEditorSubsystem::GetFilterKind(Filters.AnyLayer), EStreamingFilterKind::AnyDataLayer);
	TestEqual(TEXT("Kind of the plain filter"), UStreamingFiltersEditorSubsystem::GetFilterKind(Filters.Filter), EStreamingFilterKind::Other);

	TestTrue(TEXT("The gameplay layer is a gameplay data layer"), UStreamingFiltersEditorSubsystem::IsGameplayDataLayer(Filters.GameplayLayer));
	TestFalse(TEXT("The any layer is not a gameplay data layer"), UStreamingFiltersEditorSubsystem::IsGameplayDataLayer(Filters.AnyLayer));
	TestFalse(TEXT("The plain filter is not a gameplay data layer"), UStreamingFiltersEditorSubsystem::IsGameplayDataLayer(Filters.Filter));

	TestEqual(TEXT("Display name of the gameplay layer"), UStreamingFiltersEditorSubsystem::GetFilterDisplayName(Filters.GameplayLayer), FString(TEXT("streaming_filters_test_gameplay_layer")));
	TestEqual(TEXT("Display name of the other gameplay layer"), UStreamingFiltersEditorSubsystem::GetFilterDisplayName(Filters.OtherGameplayLayer), FString(TEXT("streaming_filters_test_other_gameplay_layer")));
	TestEqual(TEXT("Display name of the any layer"), UStreamingFiltersEditorSubsystem::GetFilterDisplayName(Filters.AnyLayer), FString(TEXT("streaming_filters_test_any_layer")));
	TestEqual(TEXT("Display name of the plain filter"), UStreamingFiltersEditorSubsystem::GetFilterDisplayName(Filters.Filter), FString(TEXT("streaming_filters_test_filter")));

	const TArray<UClass*> AnyMembers = UStreamingFiltersEditorSubsystem::GetMemberLayers(Filters.AnyLayer);
	TestEqual(TEXT("Number of members of the any layer"), AnyMembers.Num(), 2);
	TestTrue(TEXT("The any layer lists the gameplay layer"), AnyMembers.Contains(Filters.GameplayLayer));
	TestTrue(TEXT("The any layer lists the other gameplay layer"), AnyMembers.Contains(Filters.OtherGameplayLayer));
	TestTrue(TEXT("A gameplay layer has no members"), UStreamingFiltersEditorSubsystem::GetMemberLayers(Filters.GameplayLayer).IsEmpty());
	TestTrue(TEXT("A plain filter has no members"), UStreamingFiltersEditorSubsystem::GetMemberLayers(Filters.Filter).IsEmpty());

	const TArray<UClass*> FilterClasses(Subsystem->GetFilterClasses());
	TestFalse(TEXT("streaming_filter is abstract and not listed"), FilterClasses.Contains(verse::streaming_filter::StaticClass()));
	TestFalse(TEXT("data_layer is abstract and not listed"), FilterClasses.Contains(verse::data_layer::StaticClass()));
	TestFalse(TEXT("gameplay_data_layer is abstract and not listed"), FilterClasses.Contains(verse::gameplay_data_layer::StaticClass()));
	TestFalse(TEXT("any_data_layer is abstract and not listed"), FilterClasses.Contains(verse::any_data_layer::StaticClass()));
	TestFalse(TEXT("all_data_layer is abstract and not listed"), FilterClasses.Contains(verse::all_data_layer::StaticClass()));

	for (int32 Index = 1; Index < FilterClasses.Num(); ++Index)
	{
		if (UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClasses[Index]) < UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClasses[Index - 1]))
		{
			AddError(FString::Printf(TEXT("The filter classes are not sorted by display name at index %d"), Index));
			break;
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersAddRemoveTest, "Editor.SceneGraph.StreamingFilters.AddRemove", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World)
	{
		return false;
	}
	// A new map can regenerate the test plugin's Verse types, which replaces the classes found before it.
	if (!FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	verse::entity* First = CreatePlacedEntity(World);
	verse::entity* Second = CreatePlacedEntity(World);
	TestTrue(TEXT("The first entity can be edited"), UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*First));
	TestTrue(TEXT("The second entity can be edited"), UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*Second));
	TestFalse(TEXT("A new entity has no streaming_component"), HasStreamingComponent(First) || HasStreamingComponent(Second));

	TestTrue(TEXT("Adding a filter changes the entities"), Subsystem->AddFiltersToEntities({ First, Second }, { Filters.GameplayLayer }));
	TestTrue(TEXT("Adding a filter creates the streaming_component"), HasStreamingComponent(First) && HasStreamingComponent(Second));
	TestEntityFilters(*this, TEXT("First entity after adding the gameplay layer"), First, { Filters.GameplayLayer });
	TestEntityFilters(*this, TEXT("Second entity after adding the gameplay layer"), Second, { Filters.GameplayLayer });

	TestFalse(TEXT("Adding a filter the entities list changes nothing"), Subsystem->AddFiltersToEntities({ First, Second }, { Filters.GameplayLayer }));
	TestEntityFilters(*this, TEXT("First entity after adding the gameplay layer twice"), First, { Filters.GameplayLayer });

	TestTrue(TEXT("Adding two filters at once"), Subsystem->AddFiltersToEntities({ First }, { Filters.Filter, Filters.OtherGameplayLayer }));
	TestEntityFilters(*this, TEXT("First entity after adding two filters"), First, { Filters.GameplayLayer, Filters.Filter, Filters.OtherGameplayLayer });
	TestEntityFilters(*this, TEXT("Second entity is not changed by an edit of the first"), Second, { Filters.GameplayLayer });
	// The Entities column of the outliner.
	TestEqual(TEXT("Entities in the gameplay layer"), Subsystem->GetFilterEntityCount(Filters.GameplayLayer), 2);
	TestEqual(TEXT("Entities in the other gameplay layer"), Subsystem->GetFilterEntityCount(Filters.OtherGameplayLayer), 1);
	TestEqual(TEXT("Entities in a filter no entity lists"), Subsystem->GetFilterEntityCount(Filters.AnyLayer), 0);

	TestTrue(TEXT("Removing a filter"), Subsystem->RemoveFiltersFromEntities({ First }, { Filters.Filter }));
	TestEntityFilters(*this, TEXT("First entity after removing the plain filter"), First, { Filters.GameplayLayer, Filters.OtherGameplayLayer });
	TestFalse(TEXT("Removing a filter the entity does not list changes nothing"), Subsystem->RemoveFiltersFromEntities({ First }, { Filters.Filter }));

	TestTrue(TEXT("Removing the last filter"), Subsystem->RemoveFiltersFromEntities({ Second }, { Filters.GameplayLayer }));
	TestEntityFilters(*this, TEXT("Second entity after removing its only filter"), Second, {});
	TestTrue(TEXT("Removing the last filter keeps the streaming_component"), HasStreamingComponent(Second));

	TestTrue(TEXT("Moving the entity to another filter"), Subsystem->MoveEntityFilterPairs({ { First, Filters.GameplayLayer } }, Filters.Filter));
	TestEntityFilters(*this, TEXT("First entity after moving from the gameplay layer to the plain filter"), First, { Filters.OtherGameplayLayer, Filters.Filter });
	TestFalse(TEXT("Moving from a filter the entity does not list changes nothing"), Subsystem->MoveEntityFilterPairs({ { First, Filters.GameplayLayer } }, Filters.AnyLayer));
	TestEntityFilters(*this, TEXT("First entity after a move that changes nothing"), First, { Filters.OtherGameplayLayer, Filters.Filter });
	TestEqual(TEXT("Entities in the gameplay layer after the removes and the move"), Subsystem->GetFilterEntityCount(Filters.GameplayLayer), 0);
	TestEqual(TEXT("Entities in the plain filter after the move"), Subsystem->GetFilterEntityCount(Filters.Filter), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersEditorContextTest, "Editor.SceneGraph.StreamingFilters.EditorContext", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersEditorContextTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	UActorEditorContextSubsystem* ActorEditorContext = UActorEditorContextSubsystem::Get();
	FTestFilters Filters;
	if (!Subsystem || !TestNotNull(TEXT("UActorEditorContextSubsystem"), ActorEditorContext) || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		Subsystem->ClearCurrentFilters();
	};

	TestFalse(TEXT("A new world has no current filter"), Subsystem->HasCurrentFilters());
	TestFalse(TEXT("The viewport's Actor Editor Context hides the client without current filters"), ActorEditorContext->GetDisplayableClients().Contains(Subsystem));

	Subsystem->AddCurrentFilters({ Filters.GameplayLayer, Filters.Filter });
	TestTrue(TEXT("The gameplay layer is current"), Subsystem->IsFilterCurrent(Filters.GameplayLayer));
	TestTrue(TEXT("The plain filter is current"), Subsystem->IsFilterCurrent(Filters.Filter));
	TestFalse(TEXT("The other gameplay layer is not current"), Subsystem->IsFilterCurrent(Filters.OtherGameplayLayer));
	TestTrue(TEXT("The viewport's Actor Editor Context shows the current filters"), ActorEditorContext->GetDisplayableClients().Contains(Subsystem));

	// New entities get the current filters, except those an ancestor already lists.
	verse::entity* Placed = CreatePlacedEntity(World);
	TestEntityFilters(*this, TEXT("A new entity lists the current filters"), Placed, { Filters.GameplayLayer, Filters.Filter });
	verse::entity* Child = CreatePlacedEntity(World, Placed);
	TestEntityFilters(*this, TEXT("A new child does not repeat its parent's filters"), Child, {});

	Subsystem->RemoveCurrentFilters({ Filters.Filter });
	TestEqual(TEXT("Removing a current filter"), Subsystem->GetCurrentFilters(), TArray<UClass*>({ Filters.GameplayLayer }));

	// Push and pop, as sub-level editing does.
	ActorEditorContext->PushContext();
	TestFalse(TEXT("A pushed context starts with no current filter"), Subsystem->HasCurrentFilters());
	verse::entity* PlacedInPushedContext = CreatePlacedEntity(World);
	TestTrue(TEXT("A new entity of the pushed context gets no filter"), UStreamingFiltersEditorSubsystem::GetEntityFilters(*PlacedInPushedContext).IsEmpty());
	ActorEditorContext->PopContext();
	TestTrue(TEXT("Popping restores the current filters"), Subsystem->IsFilterCurrent(Filters.GameplayLayer));

	// Saved contexts.
	UActorEditorContextStateCollection* SavedContext = NewObject<UActorEditorContextStateCollection>(GetTransientPackage());
	ActorEditorContext->CaptureContext(SavedContext);
	ActorEditorContext->ResetContext(Subsystem);
	TestFalse(TEXT("Resetting the context clears the current filters"), Subsystem->HasCurrentFilters());
	ActorEditorContext->RestoreContext(SavedContext);
	TestTrue(TEXT("Restoring a saved context brings the current filters back"), Subsystem->IsFilterCurrent(Filters.GameplayLayer));

	Subsystem->ClearCurrentFilters();
	TestFalse(TEXT("Clear Current Streaming Filters"), Subsystem->HasCurrentFilters());
	verse::entity* PlacedAfterClear = CreatePlacedEntity(World);
	TestTrue(TEXT("Without current filters a new entity lists none"), UStreamingFiltersEditorSubsystem::GetEntityFilters(*PlacedAfterClear).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersUndoTest, "Editor.SceneGraph.StreamingFilters.Undo", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters) || !TestNotNull(TEXT("Transactor"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World)
	{
		return false;
	}
	// A new map can regenerate the test plugin's Verse types, which replaces the classes found before it.
	if (!FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	verse::entity* WithoutComponent = CreatePlacedEntity(World);
	verse::entity* WithFilter = CreatePlacedEntity(World);
	TestTrue(TEXT("Initial filter of the second entity"), Subsystem->AddFiltersToEntities({ WithFilter }, { Filters.Filter }));

	const int32 QueueLengthBefore = GEditor->Trans->GetQueueLength();
	TestTrue(TEXT("Adding the gameplay layer"), Subsystem->AddFiltersToEntities({ WithoutComponent, WithFilter }, { Filters.GameplayLayer }));
	TestEqual(TEXT("Adding filters records one transaction"), GEditor->Trans->GetQueueLength(), QueueLengthBefore + 1);
	TestEntityFilters(*this, TEXT("Entity without component after the add"), WithoutComponent, { Filters.GameplayLayer });
	TestEntityFilters(*this, TEXT("Entity with a filter after the add"), WithFilter, { Filters.Filter, Filters.GameplayLayer });

	// The undo reverts the whole add transaction, which covers both entities and the component it created.
	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
	TestEntityFilters(*this, TEXT("Entity without component after undo"), WithoutComponent, {});
	TestFalse(TEXT("Undo removes the streaming_component the add created"), HasStreamingComponent(WithoutComponent));
	TestEntityFilters(*this, TEXT("Entity with a filter after undo"), WithFilter, { Filters.Filter });

	TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redo restores the streaming_component"), HasStreamingComponent(WithoutComponent));
	TestEntityFilters(*this, TEXT("Entity without component after redo"), WithoutComponent, { Filters.GameplayLayer });
	TestEntityFilters(*this, TEXT("Entity with a filter after redo"), WithFilter, { Filters.Filter, Filters.GameplayLayer });
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersNotEditableTest, "Editor.SceneGraph.StreamingFilters.NotEditable", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersNotEditableTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World)
	{
		return false;
	}
	// A new map can regenerate the test plugin's Verse types, which replaces the classes found before it.
	if (!FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	// Placing an entity creates the level root entity when the new map has none yet.
	verse::entity* Placed = CreatePlacedEntity(World);
	const ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(World->PersistentLevel.Get());
	if (!TestNotNull(TEXT("Level entity actor"), LevelEntityActor))
	{
		return false;
	}
	verse::entity* LevelRoot = LevelEntityActor->GetLevelEntity();
	verse::entity* DefaultObject = GetMutableDefault<verse::entity>();

	TestTrue(TEXT("A placed entity can be edited"), UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*Placed));
	TestFalse(TEXT("The level root entity cannot be edited"), UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*LevelRoot));
	TestFalse(TEXT("A class default object cannot be edited"), UStreamingFiltersEditorSubsystem::CanEditEntityFilters(*DefaultObject));

	const TArray<UClass*> RootFiltersBefore = UStreamingFiltersEditorSubsystem::GetEntityFilters(*LevelRoot);
	const bool bRootHadComponent = HasStreamingComponent(LevelRoot);
	const bool bDefaultHadComponent = HasStreamingComponent(DefaultObject);

	TestFalse(TEXT("Adding filters to entities that cannot be edited changes nothing"), Subsystem->AddFiltersToEntities({ LevelRoot, DefaultObject }, { Filters.GameplayLayer }));
	TestEntityFilters(*this, TEXT("Level root entity"), LevelRoot, RootFiltersBefore);
	TestEntityFilters(*this, TEXT("Class default object"), DefaultObject, {});
	TestEqual(TEXT("The level root entity gets no streaming_component"), HasStreamingComponent(LevelRoot), bRootHadComponent);
	TestEqual(TEXT("The class default object gets no streaming_component"), HasStreamingComponent(DefaultObject), bDefaultHadComponent);
	TestFalse(TEXT("Removing filters from entities that cannot be edited changes nothing"), Subsystem->RemoveFiltersFromEntities({ LevelRoot, DefaultObject }, { Filters.GameplayLayer }));
	TestEntityFilters(*this, TEXT("Placed entity is untouched"), Placed, {});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersVisibilityTest, "Editor.SceneGraph.StreamingFilters.Visibility", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	Subsystem->MakeAllFiltersVisible();
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World)
	{
		return false;
	}
	// A new map can regenerate the test plugin's Verse types, which replaces the classes found before it.
	if (!FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	struct FState
	{
		TWeakObjectPtr<verse::entity> HiddenOnly;
		TWeakObjectPtr<verse::entity> HiddenOnlyChild;
		TWeakObjectPtr<verse::entity> HiddenAndVisible;
		TWeakObjectPtr<verse::entity> HiddenByUser;
		TWeakObjectPtr<verse::entity> HiddenLaterByUser;
		TWeakObjectPtr<verse::entity> VisibleOnly;
	};
	TSharedRef<FState> State = MakeShared<FState>();

	verse::entity* HiddenOnly = CreatePlacedEntity(World);
	verse::entity* HiddenOnlyChild = CreatePlacedEntity(World, HiddenOnly);
	verse::entity* HiddenAndVisible = CreatePlacedEntity(World);
	verse::entity* HiddenByUser = CreatePlacedEntity(World);
	verse::entity* HiddenLaterByUser = CreatePlacedEntity(World);
	verse::entity* VisibleOnly = CreatePlacedEntity(World);
	State->HiddenOnly = HiddenOnly;
	State->HiddenOnlyChild = HiddenOnlyChild;
	State->HiddenAndVisible = HiddenAndVisible;
	State->HiddenByUser = HiddenByUser;
	State->HiddenLaterByUser = HiddenLaterByUser;
	State->VisibleOnly = VisibleOnly;

	Subsystem->AddFiltersToEntities({ HiddenOnly, HiddenAndVisible, HiddenByUser, HiddenLaterByUser }, { Filters.GameplayLayer });
	Subsystem->AddFiltersToEntities({ HiddenAndVisible, VisibleOnly }, { Filters.Filter });
	SetEntityVisibleInEditor(HiddenByUser, false);

	TestTrue(TEXT("All filters are visible at the start"), Subsystem->AreAllFiltersVisible());
	Subsystem->SetFiltersVisible({ Filters.GameplayLayer }, false);
	TestFalse(TEXT("AreAllFiltersVisible after hiding a filter"), Subsystem->AreAllFiltersVisible());
	TestFalse(TEXT("The hidden filter is not visible"), Subsystem->IsFilterVisible(Filters.GameplayLayer));
	TestTrue(TEXT("Another filter stays visible"), Subsystem->IsFilterVisible(Filters.Filter));

	auto TestHidden = [this, State](const TCHAR* When)
	{
		if (!State->HiddenOnly.IsValid() || !State->HiddenOnlyChild.IsValid() || !State->HiddenAndVisible.IsValid() || !State->HiddenByUser.IsValid() || !State->HiddenLaterByUser.IsValid() || !State->VisibleOnly.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: a test entity was destroyed"), When));
			return;
		}
		TestFalse(*FString::Printf(TEXT("%s: an entity the filter hid before the user hid it is hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenLaterByUser.Get()));
		TestFalse(*FString::Printf(TEXT("%s: an entity listing only the hidden filter is hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenOnly.Get()));
		TestFalse(*FString::Printf(TEXT("%s: the child of a hidden entity is hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenOnlyChild.Get()));
		TestTrue(*FString::Printf(TEXT("%s: an entity listing a visible filter too stays visible"), When), IsEntityVisibleInEditor(*this, State->HiddenAndVisible.Get()));
		TestFalse(*FString::Printf(TEXT("%s: the entity the user hid stays hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenByUser.Get()));
		TestTrue(*FString::Printf(TEXT("%s: an entity listing only a visible filter stays visible"), When), IsEntityVisibleInEditor(*this, State->VisibleOnly.Get()));
	};

	auto TestShown = [this, State](const TCHAR* When)
	{
		if (!State->HiddenOnly.IsValid() || !State->HiddenOnlyChild.IsValid() || !State->HiddenAndVisible.IsValid() || !State->HiddenByUser.IsValid() || !State->HiddenLaterByUser.IsValid() || !State->VisibleOnly.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: a test entity was destroyed"), When));
			return;
		}
		TestFalse(*FString::Printf(TEXT("%s: the entity the user hid after its filter stays hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenLaterByUser.Get()));
		TestTrue(*FString::Printf(TEXT("%s: the entity hidden by its filter is shown again"), When), IsEntityVisibleInEditor(*this, State->HiddenOnly.Get()));
		TestTrue(*FString::Printf(TEXT("%s: its child is shown again"), When), IsEntityVisibleInEditor(*this, State->HiddenOnlyChild.Get()));
		TestTrue(*FString::Printf(TEXT("%s: the entity listing a visible filter is visible"), When), IsEntityVisibleInEditor(*this, State->HiddenAndVisible.Get()));
		TestFalse(*FString::Printf(TEXT("%s: the entity the user hid stays hidden"), When), IsEntityVisibleInEditor(*this, State->HiddenByUser.Get()));
		TestTrue(*FString::Printf(TEXT("%s: the entity listing only a visible filter is visible"), When), IsEntityVisibleInEditor(*this, State->VisibleOnly.Get()));
	};

	TestHidden(TEXT("Right after hiding"));

	// The TEDS processors sync the rows with the world over the next frames: the rows must keep the subsystem's values.
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(3));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, TestHidden, State]()
	{
		TestHidden(TEXT("Frames after hiding"));
		// The user hides an entity that its filter already hid: showing the filter must not reveal it.
		if (verse::entity* Entity = State->HiddenLaterByUser.Get())
		{
			SetEntityVisibleInEditor(Entity, false);
		}
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(3));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this]()
	{
		if (UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get())
		{
			LatentSubsystem->MakeAllFiltersVisible();
			TestTrue(TEXT("AreAllFiltersVisible after MakeAllFiltersVisible"), LatentSubsystem->AreAllFiltersVisible());
		}
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([TestShown]()
	{
		TestShown(TEXT("Right after MakeAllFiltersVisible"));
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(3));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([TestShown, State]()
	{
		TestShown(TEXT("Frames after MakeAllFiltersVisible"));
		if (UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get())
		{
			LatentSubsystem->MakeAllFiltersVisible();
		}
		for (verse::entity* Entity : { State->HiddenByUser.Get(), State->HiddenLaterByUser.Get() })
		{
			if (Entity)
			{
				SetEntityVisibleInEditor(Entity, true);
			}
		}
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersSelectionTest, "Editor.SceneGraph.StreamingFilters.Selection", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersSelectionTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	UWorld* World = CreateTestMap(*this, *Subsystem);
	if (!World)
	{
		return false;
	}
	// A new map can regenerate the test plugin's Verse types, which replaces the classes found before it.
	if (!FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}

	struct FState
	{
		TWeakObjectPtr<verse::entity> FirstInLayer;
		TWeakObjectPtr<verse::entity> SecondInLayer;
		TWeakObjectPtr<verse::entity> InFilter;
		TWeakObjectPtr<verse::entity> Unfiltered;
		UClass* Layer = nullptr;
		UClass* Filter = nullptr;
		UClass* Unused = nullptr;
	};
	TSharedRef<FState> State = MakeShared<FState>();

	verse::entity* FirstInLayer = CreatePlacedEntity(World);
	verse::entity* SecondInLayer = CreatePlacedEntity(World);
	verse::entity* InFilter = CreatePlacedEntity(World);
	verse::entity* Unfiltered = CreatePlacedEntity(World);
	Subsystem->AddFiltersToEntities({ FirstInLayer, SecondInLayer }, { Filters.GameplayLayer });
	Subsystem->AddFiltersToEntities({ InFilter }, { Filters.Filter });
	State->FirstInLayer = FirstInLayer;
	State->SecondInLayer = SecondInLayer;
	State->InFilter = InFilter;
	State->Unfiltered = Unfiltered;
	State->Layer = Filters.GameplayLayer;
	State->Filter = Filters.Filter;
	State->Unused = Filters.AnyLayer;

	Subsystem->SetSelectedEntities({ FirstInLayer, Unfiltered });

	// The TEDS selection columns GetSelectedEntities reads may be synced from the selection set on the next frames.
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(2));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get();
		if (!LatentSubsystem || !State->FirstInLayer.IsValid() || !State->SecondInLayer.IsValid() || !State->InFilter.IsValid() || !State->Unfiltered.IsValid())
		{
			AddError(TEXT("The subsystem or a test entity is gone"));
			return true;
		}
		TestSelection(*this, TEXT("After SetSelectedEntities"), *LatentSubsystem, { State->FirstInLayer.Get(), State->Unfiltered.Get() });
		TestTrue(TEXT("The gameplay layer contains a selected entity"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Layer));
		TestFalse(TEXT("The plain filter contains no selected entity"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Filter));

		LatentSubsystem->SelectEntitiesInFilters({ State->Layer }, /*bSelect*/ true, /*bClearSelectionFirst*/ true);
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(2));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get();
		if (!LatentSubsystem || !State->FirstInLayer.IsValid() || !State->SecondInLayer.IsValid() || !State->InFilter.IsValid())
		{
			AddError(TEXT("The subsystem or a test entity is gone"));
			return true;
		}
		TestSelection(*this, TEXT("After selecting the gameplay layer"), *LatentSubsystem, { State->FirstInLayer.Get(), State->SecondInLayer.Get() });
		TestTrue(TEXT("The gameplay layer contains the selected entities"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Layer));
		TestFalse(TEXT("The plain filter contains no selected entity"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Filter));
		TestFalse(TEXT("A filter no entity lists contains no selected entity"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Unused));

		LatentSubsystem->SelectEntitiesInFilters({ State->Filter }, /*bSelect*/ true, /*bClearSelectionFirst*/ false);
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(2));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get();
		if (!LatentSubsystem || !State->FirstInLayer.IsValid() || !State->SecondInLayer.IsValid() || !State->InFilter.IsValid())
		{
			AddError(TEXT("The subsystem or a test entity is gone"));
			return true;
		}
		TestSelection(*this, TEXT("After adding the plain filter to the selection"), *LatentSubsystem, { State->FirstInLayer.Get(), State->SecondInLayer.Get(), State->InFilter.Get() });

		LatentSubsystem->SelectEntitiesInFilters({ State->Layer }, /*bSelect*/ false, /*bClearSelectionFirst*/ false);
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForEngineFramesCommand(2));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		UStreamingFiltersEditorSubsystem* LatentSubsystem = UStreamingFiltersEditorSubsystem::Get();
		if (!LatentSubsystem)
		{
			AddError(TEXT("The subsystem is gone"));
			return true;
		}
		if (State->InFilter.IsValid())
		{
			TestSelection(*this, TEXT("After deselecting the gameplay layer"), *LatentSubsystem, { State->InFilter.Get() });
			TestFalse(TEXT("The deselected gameplay layer contains no selected entity"), LatentSubsystem->DoesFilterContainSelectedEntities(State->Layer));
		}
		LatentSubsystem->SetSelectedEntities({});
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersTabTest, "Editor.SceneGraph.StreamingFilters.Tab", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersTabTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	TSharedPtr<FTabManager> TabManager = GetLevelEditorTabManager();
	if (!TestTrue(TEXT("Level editor tab manager"), TabManager.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The Streaming Filters tab spawner is registered"), TabManager->HasTabSpawner(FStreamingFiltersEditorModule::TabId));

	const bool bWasOpen = TabManager->FindExistingLiveTab(FTabId(FStreamingFiltersEditorModule::TabId)).IsValid();
	TSharedPtr<SDockTab> Tab = TabManager->TryInvokeTab(FTabId(FStreamingFiltersEditorModule::TabId));
	if (TestTrue(TEXT("The Streaming Filters tab opens"), Tab.IsValid()))
	{
		TestEqual(TEXT("Tab label"), Tab->GetTabLabel().ToString(), FString(TEXT("Streaming Filters")));
		if (!bWasOpen)
		{
			Tab->RequestCloseTab();
		}
	}

	// Window > World, a group next to World Partition, holds the tab.
	auto HasStreamingFilters = [](const TSharedRef<FWorkspaceItem>& Group)
	{
		return Group->GetChildItems().ContainsByPredicate([](const TSharedRef<FWorkspaceItem>& Item)
		{
			return Item->GetDisplayName().ToString() == TEXT("Streaming Filters");
		});
	};
	const TSharedRef<FWorkspaceItem> WorldCategory = FStreamingFiltersEditorModule::GetOrAddWorldCategory();
	TestEqual(TEXT("The World group is named World"), WorldCategory->GetDisplayName().ToString(), FString(TEXT("World")));
	TestTrue(TEXT("The World group is a level editor group, as World Partition is"), WorkspaceMenu::GetMenuStructure().GetLevelEditorCategory()->GetChildItems().Contains(WorldCategory));
	TestTrue(TEXT("Streaming Filters is in the World group"), HasStreamingFilters(WorldCategory));
	TestFalse(TEXT("Streaming Filters is no longer in the World Partition group"), HasStreamingFilters(WorkspaceMenu::GetMenuStructure().GetLevelEditorWorldPartitionCategory()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingFiltersRuntimeStateTextTest, "Editor.SceneGraph.StreamingFilters.RuntimeStateText", UE::StreamingFiltersTests::Private::TestFlags)

bool FStreamingFiltersRuntimeStateTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::StreamingFiltersTests::Private;

	UStreamingFiltersEditorSubsystem* Subsystem = GetSubsystem(*this);
	FTestFilters Filters;
	if (!Subsystem || !FindTestFilters(*this, *Subsystem, Filters))
	{
		return false;
	}
	if (!TestNull(TEXT("No play session runs"), GEditor ? GEditor->PlayWorld.Get() : nullptr))
	{
		return false;
	}

	UWorld* EditorWorld = Subsystem->GetEditorWorld();
	for (UClass* FilterClass : { Filters.GameplayLayer, Filters.AnyLayer, Filters.Filter })
	{
		const FString Name = UStreamingFiltersEditorSubsystem::GetFilterDisplayName(FilterClass);
		TestTrue(*FString::Printf(TEXT("%s: no runtime state without a play world"), *Name), Subsystem->GetRuntimeState(FilterClass, nullptr) == EStreamingFilterRuntimeState::None);
		TestTrue(*FString::Printf(TEXT("%s: no runtime state in the editor world"), *Name), Subsystem->GetRuntimeState(FilterClass, EditorWorld) == EStreamingFilterRuntimeState::None);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
