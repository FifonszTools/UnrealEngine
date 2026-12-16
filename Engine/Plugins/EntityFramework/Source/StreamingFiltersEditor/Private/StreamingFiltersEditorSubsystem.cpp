// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersEditorSubsystem.h"

#include "Algo/AllOf.h"
#include "Algo/RemoveIf.h"
#include "Algo/AnyOf.h"
#include "Component.h"
#include "CoreGlobals.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "Editor.h"
#include "Elements/Columns/TedsTypeInfoColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityDataLayersTypes.h"
#include "EntityTypedElementSupport.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "ISolarisEditorModule.h"
#include "Interfaces/IPluginManager.h"
#include "Internationalization/Regex.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "LevelEditorSubsystem.h"
#include "LevelEntity.h"
#include "Misc/StringBuilder.h"
#include "Misc/TransactionObjectEvent.h"
#include "SceneGraphEditorUtil.h"
#include "ScopedTransaction.h"
#include "Streaming/EntityStreamingFilters.h"
#include "Styling/AppStyle.h"
#include "StreamingComponent.h"
#include "StreamingFilter.h"
#include "Subsystems/ActorEditorContextSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StreamingFiltersEditorSubsystem)

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

namespace UE::StreamingFiltersEditor::Private
{
	using FFilterValue = verse::concrete_subtype<verse::streaming_filter>;

	static bool IsConcreteFilterClass(const UClass* Class)
	{
		if (!Class
			|| !Class->IsChildOf(verse::streaming_filter::StaticClass())
			|| Class->HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists | CLASS_Deprecated))
		{
			return false;
		}

		const FNameBuilder ClassName(Class->GetFName());
		const FStringView ClassNameView = ClassName.ToView();
		if (ClassNameView.StartsWith(TEXT("SKEL_")) || ClassNameView.StartsWith(TEXT("REINST_")) || ClassNameView.StartsWith(TEXT("TRASH_")))
		{
			return false;
		}

		// An entity lists filters as concrete_subtype(streaming_filter): only a <concrete> Verse class can be listed.
		const UVerseClass* VerseClass = Cast<UVerseClass>(Class);
		return !VerseClass || VerseClass->IsConcrete();
	}

	/** The filter classes from the TEDS type rows, which describe every loaded class and its superclass. */
	static bool CollectFilterClassesFromTypeInfo(TArray<UClass*>& OutClasses)
	{
		using namespace UE::Editor::DataStorage;

		const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Storage)
		{
			return false;
		}

		const RowHandle FilterTypeRow = Storage->LookupMappedRow(TypeInfo::TypeMappingDomain, FMapKey(verse::streaming_filter::StaticClass()));
		const RelationTypeHandle InheritsFrom = Storage->FindRelationType(TypeInfo::TypeInheritsFromRelationName);
		if (!Storage->IsRowAvailable(FilterTypeRow) || !Storage->IsValidRelationType(InheritsFrom))
		{
			return false;
		}

		Storage->TraverseDescendants(InheritsFrom, FilterTypeRow, [Storage, &OutClasses](RowHandle TypeRow, RowHandle, int32)
		{
			// Instance rows inherit from their class row too: only type rows describe a class.
			if (!Storage->HasColumns<FTypeInfoTag>(TypeRow))
			{
				return;
			}
			if (const FTypedElementClassTypeInfoColumn* ClassColumn = Storage->GetColumn<FTypedElementClassTypeInfoColumn>(TypeRow))
			{
				UClass* Class = const_cast<UClass*>(ClassColumn->TypeInfo.Get());
				if (IsConcreteFilterClass(Class))
				{
					OutClasses.AddUnique(Class);
				}
			}
		});
		return true;
	}

	/** The Filters property of streaming_component, checked to hold what the editor writes into it. */
	static FArrayProperty* FindFiltersProperty()
	{
		// Looked up on every use: a cached property can dangle after the Verse class is reinstanced.
		FArrayProperty* FiltersProperty = CastField<FArrayProperty>(verse::streaming_component::StaticClass()->FindPropertyByName(::Verse::Names::VersePropToUEFName(TEXT("Filters"))));
		const bool bHasExpectedLayout = FiltersProperty && FiltersProperty->Inner && FiltersProperty->Inner->GetElementSize() == sizeof(FFilterValue);
		return ensureMsgf(bHasExpectedLayout, TEXT("streaming_component.Filters is not an array of concrete_subtype(streaming_filter)")) ? FiltersProperty : nullptr;
	}

	static void ForEachEntityInWorld(UWorld* World, TFunctionRef<void(verse::entity& Entity)> Callback)
	{
		if (!World)
		{
			return;
		}
		for (ULevel* Level : World->GetLevels())
		{
			const ALevelEntity* LevelEntityActor = Level ? ALevelEntity::GetLevelEntityActor(Level) : nullptr;
			if (!LevelEntityActor)
			{
				continue;
			}
			FForEachEntityHelper::ForEachEntityAndDescendants(LevelEntityActor->GetLevelEntity(), [&Callback](TNotNull<verse::entity*> Entity)
			{
				Callback(*Entity);
				return true;
			},
			/*bIncludeStartingEntity*/ false);
		}
	}

	static bool IsDataLayersRuntimeEnabled()
	{
		const IConsoleVariable* EnabledVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.DataLayers.Enabled"));
		return EnabledVariable && EnabledVariable->GetBool();
	}

	static bool IsFilterObject(const UObject* Object)
	{
		return Object && (Object->IsA<verse::streaming_component>() || Object->IsA<verse::entity>());
	}
}

UStreamingFiltersEditorSubsystem* UStreamingFiltersEditorSubsystem::Get()
{
	return GEditor ? GEditor->GetEditorSubsystem<UStreamingFiltersEditorSubsystem>() : nullptr;
}

void UStreamingFiltersEditorSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	ObjectPropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(this, &UStreamingFiltersEditorSubsystem::OnObjectPropertyChanged);
	ObjectTransactedHandle = FCoreUObjectDelegates::OnObjectTransacted.AddUObject(this, &UStreamingFiltersEditorSubsystem::OnObjectTransacted);
	ObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddUObject(this, &UStreamingFiltersEditorSubsystem::OnObjectsReinstanced);
	MapChangeHandle = FEditorDelegates::MapChange.AddUObject(this, &UStreamingFiltersEditorSubsystem::OnMapChange);
	EntityCreatedHandle = ALevelEntity::OnEntityCreated().AddUObject(this, &UStreamingFiltersEditorSubsystem::OnEntityCreated);
	if (UActorEditorContextSubsystem* ActorEditorContext = Collection.InitializeDependency<UActorEditorContextSubsystem>())
	{
		ActorEditorContext->RegisterClient(this);
	}
}

void UStreamingFiltersEditorSubsystem::Deinitialize()
{
	if (UActorEditorContextSubsystem* ActorEditorContext = UActorEditorContextSubsystem::Get())
	{
		ActorEditorContext->UnregisterClient(this);
	}
	ALevelEntity::OnEntityCreated().Remove(EntityCreatedHandle);
	FEditorDelegates::MapChange.Remove(MapChangeHandle);
	FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReinstancedHandle);
	FCoreUObjectDelegates::OnObjectTransacted.Remove(ObjectTransactedHandle);
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectPropertyChangedHandle);
	if (PendingRefreshHandle.IsValid())
	{
		FTSTicker::RemoveTicker(PendingRefreshHandle);
		PendingRefreshHandle.Reset();
	}

	Super::Deinitialize();
}

TConstArrayView<UClass*> UStreamingFiltersEditorSubsystem::GetFilterClasses() const
{
	using namespace UE::StreamingFiltersEditor::Private;

	// Asked several times per frame by the rows and the status bar; the classes only change between frames.
	if (CachedFilterClassesFrame == GFrameCounter)
	{
		return CachedFilterClasses;
	}
	CachedFilterClassesFrame = GFrameCounter;
	CachedFilterClasses.Reset();

	// The class hierarchy is the authority: after a Verse package is regenerated (a new map can do it), the TEDS type rows
	// can still describe the classes it replaced. The type rows add the classes they know that the hierarchy walk missed,
	// and are the only source when nothing else is loaded yet.
	TArray<UClass*> DerivedClasses;
	GetDerivedClasses(verse::streaming_filter::StaticClass(), DerivedClasses, /*bRecursive*/ true);
	for (UClass* Class : DerivedClasses)
	{
		if (IsConcreteFilterClass(Class))
		{
			CachedFilterClasses.Add(Class);
		}
	}
	CollectFilterClassesFromTypeInfo(CachedFilterClasses);

	TMap<const UClass*, FString> DisplayNames;
	for (const UClass* Class : CachedFilterClasses)
	{
		DisplayNames.Add(Class, GetFilterDisplayName(Class));
	}
	CachedFilterClasses.Sort([&DisplayNames](const UClass& A, const UClass& B)
	{
		return DisplayNames.FindChecked(&A) < DisplayNames.FindChecked(&B);
	});
	return CachedFilterClasses;
}

EStreamingFilterKind UStreamingFiltersEditorSubsystem::GetFilterKind(const UClass* FilterClass)
{
	if (!FilterClass || !FilterClass->IsChildOf(verse::data_layer::StaticClass()))
	{
		return EStreamingFilterKind::Other;
	}
	if (FilterClass->IsChildOf(verse::gameplay_data_layer::StaticClass()))
	{
		return EStreamingFilterKind::GameplayDataLayer;
	}
	if (FilterClass->IsChildOf(verse::any_data_layer::StaticClass()))
	{
		return EStreamingFilterKind::AnyDataLayer;
	}
	if (FilterClass->IsChildOf(verse::all_data_layer::StaticClass()))
	{
		return EStreamingFilterKind::AllDataLayer;
	}
	return EStreamingFilterKind::ComputedDataLayer;
}

FString UStreamingFiltersEditorSubsystem::GetFilterDisplayName(const UClass* FilterClass)
{
	if (!FilterClass)
	{
		return FString();
	}
	const FString VersePath = GetFilterPath(FilterClass);
	int32 SlashIndex = INDEX_NONE;
	return VersePath.FindLastChar(TEXT('/'), SlashIndex) ? VersePath.Mid(SlashIndex + 1) : FilterClass->GetName();
}

FString UStreamingFiltersEditorSubsystem::GetFilterPath(const UClass* FilterClass)
{
	if (!FilterClass)
	{
		return FString();
	}
	const UE::Core::FVersePath VersePath = FilterClass->GetVersePath();
	return VersePath ? FString(VersePath.ToString()) : FilterClass->GetPathName();
}

TArray<UClass*> UStreamingFiltersEditorSubsystem::GetMemberLayers(const UClass* FilterClass)
{
	TArray<UClass*> Members;
	if (!FilterClass)
	{
		return Members;
	}

	auto AddMembers = [&Members](const TArray<verse::subtype<verse::data_layer>>& Layers)
	{
		for (const verse::subtype<verse::data_layer>& Layer : Layers)
		{
			if (UClass* LayerClass = Layer.AsUEClassNullableUnsafeDoNotUse())
			{
				Members.AddUnique(LayerClass);
			}
		}
	};

	if (const verse::any_data_layer* AnyLayer = Cast<verse::any_data_layer>(FilterClass->GetDefaultObject()))
	{
		AddMembers(AnyLayer->Layers.Get());
	}
	else if (const verse::all_data_layer* AllLayer = Cast<verse::all_data_layer>(FilterClass->GetDefaultObject()))
	{
		AddMembers(AllLayer->Layers.Get());
	}
	return Members;
}

UWorld* UStreamingFiltersEditorSubsystem::GetEditorWorld() const
{
	return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
}

void UStreamingFiltersEditorSubsystem::ForEachFilteredEntity(UWorld* World, TFunctionRef<void(verse::entity& Entity, TConstArrayView<UClass*> Filters)> Callback) const
{
	UE::StreamingFiltersEditor::Private::ForEachEntityInWorld(World, [&Callback](verse::entity& Entity)
	{
		const TArray<UClass*> Filters = GetEntityFilters(Entity);
		if (!Filters.IsEmpty())
		{
			Callback(Entity, Filters);
		}
	});
}

TArray<UClass*> UStreamingFiltersEditorSubsystem::GetEntityFilters(const verse::entity& Entity)
{
	const verse::streaming_component* StreamingComponent = Entity.GetComponentByType<verse::streaming_component>();
	return StreamingComponent ? StreamingComponent->GetFilters() : TArray<UClass*>();
}

bool UStreamingFiltersEditorSubsystem::CanEditEntityFilters(const verse::entity& Entity)
{
	if (Entity.HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		return false;
	}
	const UPackage* Package = Entity.GetPackage();
	if (!Package || Package == GetTransientPackage() || Package->HasAnyPackageFlags(PKG_CompiledIn))
	{
		return false;
	}
	const ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(&Entity);
	if (!LevelEntityActor || LevelEntityActor->GetLevelEntity() == &Entity)
	{
		return false;
	}
	// A member of a prefab instance has a prefab subobject for archetype: its components come from the prefab.
	const UObject* Archetype = Entity.GetArchetype();
	return !Archetype || Archetype->HasAnyFlags(RF_ClassDefaultObject);
}

bool UStreamingFiltersEditorSubsystem::EditComponentFilters(verse::streaming_component& Component, TConstArrayView<UClass*> Filters, EFiltersEdit Edit)
{
	using namespace UE::StreamingFiltersEditor::Private;

	FArrayProperty* FiltersProperty = FindFiltersProperty();
	if (!FiltersProperty)
	{
		return false;
	}

	TArray<FFilterValue>& Values = *FiltersProperty->ContainerPtrToValuePtr<TArray<FFilterValue>>(&Component);
	auto ListsFilter = [&Values](const UClass* FilterClass)
	{
		return Algo::AnyOf(Values, [FilterClass](const FFilterValue& Value) { return Value.AsUEClassNullableUnsafeDoNotUse() == FilterClass; });
	};
	const bool bChanges = (Edit == EFiltersEdit::Add)
		? Algo::AnyOf(Filters, [&ListsFilter](const UClass* FilterClass) { return !ListsFilter(FilterClass); })
		: Algo::AnyOf(Filters, ListsFilter);
	if (!bChanges)
	{
		return false;
	}

	Component.Modify();
	FEditPropertyChain Chain;
	Chain.AddTail(FiltersProperty);
	Component.PreEditChange(Chain);

	for (UClass* FilterClass : Filters)
	{
		if (Edit == EFiltersEdit::Remove)
		{
			Values.RemoveAll([FilterClass](const FFilterValue& Value) { return Value.AsUEClassNullableUnsafeDoNotUse() == FilterClass; });
		}
		else if (!ListsFilter(FilterClass))
		{
			Values.Emplace(FilterClass);
		}
	}

	FPropertyChangedEvent ChangedEvent(FiltersProperty, EPropertyChangeType::ValueSet);
	FPropertyChangedChainEvent ChangedChainEvent(Chain, ChangedEvent);
	Component.PostEditChangeChainProperty(ChangedChainEvent);
	return true;
}

bool UStreamingFiltersEditorSubsystem::EditEntityFilters(verse::entity& Entity, TConstArrayView<UClass*> Filters, EFiltersEdit Edit)
{
	using namespace UE::StreamingFiltersEditor::Private;

	if (!CanEditEntityFilters(Entity))
	{
		return false;
	}

	verse::streaming_component* StreamingComponent = Entity.GetComponentByType<verse::streaming_component>();
	if (Edit == EFiltersEdit::Remove)
	{
		return StreamingComponent && EditComponentFilters(*StreamingComponent, Filters, Edit);
	}

	TArray<UClass*> FiltersToAdd;
	for (UClass* FilterClass : Filters)
	{
		if (IsConcreteFilterClass(FilterClass))
		{
			FiltersToAdd.AddUnique(FilterClass);
		}
	}
	if (FiltersToAdd.IsEmpty())
	{
		return false;
	}
	if (!StreamingComponent)
	{
		StreamingComponent = Cast<verse::streaming_component>(UE::SceneGraphAPI::GetOrCreateComponentByType(&Entity, verse::streaming_component::StaticClass()));
	}
	return StreamingComponent && EditComponentFilters(*StreamingComponent, FiltersToAdd, Edit);
}

bool UStreamingFiltersEditorSubsystem::AddFiltersToEntities(TConstArrayView<verse::entity*> Entities, TConstArrayView<UClass*> Filters)
{
	FScopedTransaction Transaction(LOCTEXT("AddEntitiesToStreamingFilters", "Add Entities to Streaming Filters"));
	bool bChanged = false;
	for (verse::entity* Entity : Entities)
	{
		bChanged |= Entity && EditEntityFilters(*Entity, Filters, EFiltersEdit::Add);
	}
	if (!bChanged)
	{
		Transaction.Cancel();
		return false;
	}
	RequestRefresh();
	return true;
}

bool UStreamingFiltersEditorSubsystem::RemoveFiltersFromEntities(TConstArrayView<verse::entity*> Entities, TConstArrayView<UClass*> Filters)
{
	FScopedTransaction Transaction(LOCTEXT("RemoveEntitiesFromStreamingFilters", "Remove Entities from Streaming Filters"));
	bool bChanged = false;
	for (verse::entity* Entity : Entities)
	{
		bChanged |= Entity && EditEntityFilters(*Entity, Filters, EFiltersEdit::Remove);
	}
	if (!bChanged)
	{
		Transaction.Cancel();
		return false;
	}
	RequestRefresh();
	return true;
}

bool UStreamingFiltersEditorSubsystem::RemoveEntityFilterPairs(TConstArrayView<FEntityFilterPair> Pairs)
{
	FScopedTransaction Transaction(LOCTEXT("RemoveEntitiesFromStreamingFilter", "Remove Entities from Streaming Filter"));
	bool bChanged = false;
	for (const FEntityFilterPair& Pair : Pairs)
	{
		bChanged |= Pair.Key && Pair.Value && EditEntityFilters(*Pair.Key, { Pair.Value }, EFiltersEdit::Remove);
	}
	if (!bChanged)
	{
		Transaction.Cancel();
		return false;
	}
	RequestRefresh();
	return true;
}

bool UStreamingFiltersEditorSubsystem::MoveEntityFilterPairs(TConstArrayView<FEntityFilterPair> Pairs, UClass* ToFilter)
{
	if (!UE::StreamingFiltersEditor::Private::IsConcreteFilterClass(ToFilter))
	{
		return false;
	}

	FScopedTransaction Transaction(LOCTEXT("MoveEntitiesToStreamingFilter", "Move Entities to Streaming Filter"));
	bool bChanged = false;
	for (const FEntityFilterPair& Pair : Pairs)
	{
		if (!Pair.Key || !Pair.Value || Pair.Value == ToFilter || !GetEntityFilters(*Pair.Key).Contains(Pair.Value))
		{
			continue;
		}
		bChanged |= EditEntityFilters(*Pair.Key, { Pair.Value }, EFiltersEdit::Remove);
		bChanged |= EditEntityFilters(*Pair.Key, { ToFilter }, EFiltersEdit::Add);
	}
	if (!bChanged)
	{
		Transaction.Cancel();
		return false;
	}
	RequestRefresh();
	return true;
}

TConstArrayView<verse::entity*> UStreamingFiltersEditorSubsystem::GetSelectedEntities() const
{
	// Asked by the toolbar buttons and the rows every frame; the selection set notifies changes between frames.
	if (CachedSelectedEntitiesFrame != GFrameCounter)
	{
		CachedSelectedEntitiesFrame = GFrameCounter;
		CachedSelectedEntities.Reset();
		UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS([this](TNotNull<verse::entity*> Entity)
		{
			CachedSelectedEntities.Add(Entity);
		});
	}
	return CachedSelectedEntities;
}

bool UStreamingFiltersEditorSubsystem::CanEditSelectedEntities() const
{
	const TConstArrayView<verse::entity*> SelectedEntities = GetSelectedEntities();
	return !SelectedEntities.IsEmpty() && Algo::AllOf(SelectedEntities, [](const verse::entity* Entity) { return CanEditEntityFilters(*Entity); });
}

void UStreamingFiltersEditorSubsystem::SelectEntitiesInFilters(TConstArrayView<UClass*> Filters, bool bSelect, bool bClearSelectionFirst)
{
	TArray<verse::entity*> MatchingEntities;
	ForEachFilteredEntity(GetEditorWorld(), [&Filters, &MatchingEntities](verse::entity& Entity, TConstArrayView<UClass*> EntityFilters)
	{
		if (Algo::AnyOf(EntityFilters, [&Filters](const UClass* FilterClass) { return Filters.Contains(FilterClass); }))
		{
			MatchingEntities.Add(&Entity);
		}
	});

	if (bSelect && bClearSelectionFirst)
	{
		SetSelectedEntities(MatchingEntities);
		return;
	}
	for (verse::entity* Entity : MatchingEntities)
	{
		if (bSelect)
		{
			UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(Entity);
		}
		else
		{
			UE::SceneGraphEditorUtil::RemoveEntityFromLevelEditorSelection(Entity, /*bDeselectChildren*/ false);
		}
	}
	CachedSelectedEntitiesFrame = MAX_uint64;
}

void UStreamingFiltersEditorSubsystem::SetSelectedEntities(TConstArrayView<verse::entity*> Entities)
{
	ULevelEditorSubsystem* LevelEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
	UTypedElementSelectionSet* SelectionSet = LevelEditorSubsystem ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
	if (!SelectionSet)
	{
		return;
	}

	TArray<FTypedElementHandle> Handles;
	Handles.Reserve(Entities.Num());
	for (verse::entity* Entity : Entities)
	{
		if (Entity)
		{
			FTypedElementHandle Handle = UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity);
			if (Handle)
			{
				Handles.Add(MoveTemp(Handle));
			}
		}
	}
	SelectionSet->SetSelection(Handles, FTypedElementSelectionOptions());
	SelectionSet->NotifyPendingChanges();
	CachedSelectedEntitiesFrame = MAX_uint64;
}

bool UStreamingFiltersEditorSubsystem::DoesFilterContainSelectedEntities(const UClass* FilterClass) const
{
	return Algo::AnyOf(GetSelectedEntities(), [FilterClass](const verse::entity* Entity) { return GetEntityFilters(*Entity).Contains(FilterClass); });
}

bool UStreamingFiltersEditorSubsystem::IsFilterVisible(const UClass* FilterClass) const
{
	return !FilterClass || !HiddenFilterPaths.Contains(GetFilterPath(FilterClass));
}

void UStreamingFiltersEditorSubsystem::SetFiltersVisible(TConstArrayView<UClass*> FilterClasses, bool bVisible)
{
	bool bChanged = false;
	for (const UClass* FilterClass : FilterClasses)
	{
		if (!FilterClass)
		{
			continue;
		}
		const FString FilterPath = GetFilterPath(FilterClass);
		if (bVisible)
		{
			bChanged |= HiddenFilterPaths.Remove(FilterPath) > 0;
		}
		else if (!HiddenFilterPaths.Contains(FilterPath))
		{
			HiddenFilterPaths.Add(FilterPath);
			bChanged = true;
		}
	}
	if (bChanged)
	{
		// Applied now rather than at the next tick: the eye the user just clicked should match the viewport.
		ApplyVisibility();
		RequestRefresh();
	}
}

void UStreamingFiltersEditorSubsystem::MakeAllFiltersVisible()
{
	if (!HiddenFilterPaths.IsEmpty())
	{
		HiddenFilterPaths.Reset();
		ApplyVisibility();
		RequestRefresh();
	}
}

bool UStreamingFiltersEditorSubsystem::AreAllFiltersVisible() const
{
	return HiddenFilterPaths.IsEmpty();
}

EStreamingFilterRuntimeState UStreamingFiltersEditorSubsystem::GetRuntimeState(const UClass* FilterClass, const UWorld* PlayWorld) const
{
	if (!FilterClass || !PlayWorld || !PlayWorld->IsGameWorld())
	{
		return EStreamingFilterRuntimeState::None;
	}

	if (FilterClass->IsChildOf(verse::data_layer::StaticClass()))
	{
		if (!UE::StreamingFiltersEditor::Private::IsDataLayersRuntimeEnabled() || PlayWorld->GetNetMode() == NM_Client)
		{
			return EStreamingFilterRuntimeState::Inactive;
		}
		switch (verse::EntityDataLayers::GetDataLayerState(verse::subtype<verse::data_layer>(const_cast<UClass*>(FilterClass))))
		{
		case Edata_layer_state::Activated:
			return EStreamingFilterRuntimeState::Activated;
		case Edata_layer_state::Loaded:
			return EStreamingFilterRuntimeState::Loaded;
		default:
			return EStreamingFilterRuntimeState::Unloaded;
		}
	}

	switch (UE::EntityStreaming::GetFilterState(PlayWorld, FilterClass))
	{
	case EEntityStreamingFilterState::Included:
		return EStreamingFilterRuntimeState::Included;
	case EEntityStreamingFilterState::LoadOnly:
		return EStreamingFilterRuntimeState::LoadOnly;
	default:
		return EStreamingFilterRuntimeState::Excluded;
	}
}

FText UStreamingFiltersEditorSubsystem::GetRuntimeStateText(EStreamingFilterRuntimeState State)
{
	switch (State)
	{
	case EStreamingFilterRuntimeState::Inactive:
		return LOCTEXT("DataLayerRuntimeInactive", "Inactive");
	case EStreamingFilterRuntimeState::Unloaded:
		return LOCTEXT("DataLayerUnloaded", "Unloaded");
	case EStreamingFilterRuntimeState::Loaded:
		return LOCTEXT("DataLayerLoaded", "Loaded");
	case EStreamingFilterRuntimeState::Activated:
		return LOCTEXT("DataLayerActivated", "Activated");
	case EStreamingFilterRuntimeState::Excluded:
		return LOCTEXT("FilterExcluded", "Excluded");
	case EStreamingFilterRuntimeState::LoadOnly:
		return LOCTEXT("FilterLoadOnly", "LoadOnly");
	case EStreamingFilterRuntimeState::Included:
		return LOCTEXT("FilterIncluded", "Included");
	default:
		return FText::GetEmpty();
	}
}

int32 UStreamingFiltersEditorSubsystem::GetFilterEntityCount(const UClass* FilterClass) const
{
	if (!bEntityCountsCached)
	{
		CachedEntityCounts.Reset();
		ForEachFilteredEntity(GetEditorWorld(), [this](verse::entity&, TConstArrayView<UClass*> EntityFilters)
		{
			// An entity can list a filter twice: it is one entity of that filter.
			TArray<UClass*, TInlineAllocator<4>> CountedFilters;
			for (UClass* EntityFilter : EntityFilters)
			{
				if (EntityFilter && !CountedFilters.Contains(EntityFilter))
				{
					CountedFilters.Add(EntityFilter);
					++CachedEntityCounts.FindOrAdd(EntityFilter);
				}
			}
		});
		bEntityCountsCached = true;
	}
	const int32* Count = CachedEntityCounts.Find(FilterClass);
	return Count ? *Count : 0;
}

bool UStreamingFiltersEditorSubsystem::FindFilterVerseSource(const UClass* FilterClass, FString& OutFilePath, int32& OutLine) const
{
	if (!FilterClass)
	{
		return false;
	}

	const FString FilterPath = GetFilterPath(FilterClass);
	if (const TPair<FString, int32>* Cached = CachedVerseSources.Find(FilterPath))
	{
		OutFilePath = Cached->Key;
		OutLine = Cached->Value;
		return !OutFilePath.IsEmpty();
	}
	CachedVerseSources.Add(FilterPath, TPair<FString, int32>(FString(), 0));

	// The plugin whose Verse path is the longest prefix of the class's Verse path declares it.
	TSharedPtr<IPlugin> OwningPlugin;
	int32 OwningPathLength = 0;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
	{
		const FString& PluginVersePath = Plugin->GetDescriptor().VersePath;
		if (!PluginVersePath.IsEmpty() && PluginVersePath.Len() > OwningPathLength && FilterPath.StartsWith(PluginVersePath + TEXT("/")))
		{
			OwningPlugin = Plugin;
			OwningPathLength = PluginVersePath.Len();
		}
	}
	if (!OwningPlugin)
	{
		return false;
	}

	// A Verse identifier needs no escaping in a pattern. Declarations look like: name<public> := class<concrete>(base):
	const FString ClassName = GetFilterDisplayName(FilterClass);
	const FRegexPattern DeclarationPattern(FString::Printf(TEXT("^\\s*%s(<[^>]*>)*\\s*:=\\s*class\\b"), *ClassName));

	const FString SourceFolders[] = { OwningPlugin->GetContentDir(), FPaths::Combine(OwningPlugin->GetBaseDir(), TEXT("Source")) };
	for (const FString& SourceFolder : SourceFolders)
	{
		TArray<FString> VerseFiles;
		IFileManager::Get().FindFilesRecursive(VerseFiles, *SourceFolder, TEXT("*.verse"), /*Files*/ true, /*Directories*/ false);
		VerseFiles.Sort();
		for (const FString& VerseFile : VerseFiles)
		{
			TArray<FString> Lines;
			if (!FFileHelper::LoadFileToStringArray(Lines, *VerseFile))
			{
				continue;
			}
			for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
			{
				// Most lines do not mention the class: skip them before running the pattern.
				if (!Lines[LineIndex].Contains(ClassName, ESearchCase::CaseSensitive))
				{
					continue;
				}
				FRegexMatcher Matcher(DeclarationPattern, Lines[LineIndex]);
				if (Matcher.FindNext())
				{
					OutFilePath = FPaths::ConvertRelativePathToFull(VerseFile);
					OutLine = LineIndex + 1;
					CachedVerseSources.Add(FilterPath, TPair<FString, int32>(OutFilePath, OutLine));
					return true;
				}
			}
		}
	}
	return false;
}

bool UStreamingFiltersEditorSubsystem::CanOpenFilterVerseClass(const UClass* FilterClass) const
{
	if (!FilterClass)
	{
		return false;
	}
	FString FilePath;
	int32 Line = 0;
	return FindFilterVerseSource(FilterClass, FilePath, Line) || ISolarisEditorModule::Get().CanOpenVerseClassInCurrentProject(FilterClass);
}

void UStreamingFiltersEditorSubsystem::OpenFilterVerseClass(const UClass* FilterClass) const
{
	if (!FilterClass)
	{
		return;
	}
	// The current Verse project knows its own classes best (exact location, digests): ask it first.
	const ISolarisEditorModule& SolarisEditorModule = ISolarisEditorModule::Get();
	if (SolarisEditorModule.CanOpenVerseClassInCurrentProject(FilterClass))
	{
		SolarisEditorModule.OpenVerseClassInCurrentProject(FilterClass);
		return;
	}
	FString FilePath;
	int32 Line = 0;
	if (FindFilterVerseSource(FilterClass, FilePath, Line))
	{
		SolarisEditorModule.EditVerseFile(FilePath, Line);
	}
}

bool UStreamingFiltersEditorSubsystem::IsFilterCurrent(const UClass* FilterClass) const
{
	return FilterClass && !CurrentFilterPaths.IsEmpty() && CurrentFilterPaths.Contains(GetFilterPath(FilterClass));
}

TArray<UClass*> UStreamingFiltersEditorSubsystem::GetCurrentFilters() const
{
	TArray<UClass*> CurrentFilters;
	if (CurrentFilterPaths.IsEmpty())
	{
		return CurrentFilters;
	}
	TMap<FString, UClass*> ClassesByPath;
	for (UClass* FilterClass : GetFilterClasses())
	{
		ClassesByPath.Add(GetFilterPath(FilterClass), FilterClass);
	}
	// A current filter whose class is gone (removed from the Verse code) stays current, in case it comes back.
	for (const FString& FilterPath : CurrentFilterPaths)
	{
		if (UClass* const* FilterClass = ClassesByPath.Find(FilterPath))
		{
			CurrentFilters.Add(*FilterClass);
		}
	}
	return CurrentFilters;
}

bool UStreamingFiltersEditorSubsystem::HasCurrentFilters() const
{
	return !CurrentFilterPaths.IsEmpty();
}

void UStreamingFiltersEditorSubsystem::AddCurrentFilters(TConstArrayView<UClass*> FilterClasses)
{
	TArray<FString> FilterPaths = CurrentFilterPaths;
	for (const UClass* FilterClass : FilterClasses)
	{
		if (FilterClass)
		{
			FilterPaths.AddUnique(GetFilterPath(FilterClass));
		}
	}
	SetCurrentFilterPaths(MoveTemp(FilterPaths));
}

void UStreamingFiltersEditorSubsystem::RemoveCurrentFilters(TConstArrayView<UClass*> FilterClasses)
{
	TArray<FString> FilterPaths = CurrentFilterPaths;
	for (const UClass* FilterClass : FilterClasses)
	{
		if (FilterClass)
		{
			FilterPaths.Remove(GetFilterPath(FilterClass));
		}
	}
	SetCurrentFilterPaths(MoveTemp(FilterPaths));
}

void UStreamingFiltersEditorSubsystem::ClearCurrentFilters()
{
	SetCurrentFilterPaths(TArray<FString>());
}

void UStreamingFiltersEditorSubsystem::SetCurrentFilterPaths(TArray<FString>&& FilterPaths)
{
	CurrentFiltersWorld = GetEditorWorld();
	if (FilterPaths != CurrentFilterPaths)
	{
		CurrentFilterPaths = MoveTemp(FilterPaths);
		ActorEditorContextClientChanged.Broadcast(this);
	}
}

void UStreamingFiltersEditorSubsystem::OnEntityCreated(verse::entity* Entity)
{
	if (CurrentFilterPaths.IsEmpty() || !Entity || GIsTransacting || Entity->GetWorld() != GetEditorWorld() || !CanEditEntityFilters(*Entity))
	{
		return;
	}

	// Entity streaming never loads a child without its parent: a filter an ancestor lists already applies to the child.
	TArray<UClass*> FiltersToAdd = GetCurrentFilters();
	for (const verse::entity* Ancestor = Entity->GetParentNative(); IsValid(Ancestor) && !Ancestor->IsRootEntity(); Ancestor = Ancestor->GetParentNative())
	{
		const TArray<UClass*> AncestorFilters = GetEntityFilters(*Ancestor);
		FiltersToAdd.SetNum(Algo::RemoveIf(FiltersToAdd, [&AncestorFilters](const UClass* FilterClass) { return AncestorFilters.Contains(FilterClass); }));
	}
	if (!FiltersToAdd.IsEmpty())
	{
		AddFiltersToEntities({ Entity }, FiltersToAdd);
	}
}

void UStreamingFiltersEditorSubsystem::OnExecuteActorEditorContextAction(UWorld* InWorld, const EActorEditorContextAction& InType, AActor* InActor)
{
	if (InWorld != GetEditorWorld())
	{
		return;
	}
	switch (InType)
	{
	case EActorEditorContextAction::ApplyContext:
		// Actors have no streaming filters: entities get the current filters when they are created (OnEntityCreated).
		break;
	case EActorEditorContextAction::ResetContext:
		ClearCurrentFilters();
		break;
	case EActorEditorContextAction::PushContext:
	case EActorEditorContextAction::PushDuplicateContext:
		CurrentFilterPathStack.Push(CurrentFilterPaths);
		if (InType == EActorEditorContextAction::PushContext)
		{
			ClearCurrentFilters();
		}
		break;
	case EActorEditorContextAction::PopContext:
		if (!CurrentFilterPathStack.IsEmpty())
		{
			SetCurrentFilterPaths(CurrentFilterPathStack.Pop());
		}
		break;
	case EActorEditorContextAction::InitializeContextFromActor:
		// The context is initialized from an actor's data layers and folder: an actor lists no streaming filter.
		break;
	}
}

void UStreamingFiltersEditorSubsystem::CaptureActorEditorContextState(UWorld* InWorld, UActorEditorContextStateCollection* InStateCollection) const
{
	if (InWorld == GetEditorWorld() && InStateCollection && !CurrentFilterPaths.IsEmpty())
	{
		UActorEditorContextStreamingFiltersState* State = NewObject<UActorEditorContextStreamingFiltersState>(InStateCollection);
		State->FilterPaths = CurrentFilterPaths;
		InStateCollection->AddState(State);
	}
}

void UStreamingFiltersEditorSubsystem::RestoreActorEditorContextState(UWorld* InWorld, const UActorEditorContextStateCollection* InStateCollection)
{
	if (InWorld != GetEditorWorld() || !InStateCollection)
	{
		return;
	}
	const UActorEditorContextStreamingFiltersState* State = InStateCollection->GetState<UActorEditorContextStreamingFiltersState>();
	SetCurrentFilterPaths(State ? TArray<FString>(State->FilterPaths) : TArray<FString>());
}

bool UStreamingFiltersEditorSubsystem::GetActorEditorContextDisplayInfo(UWorld* InWorld, FActorEditorContextClientDisplayInfo& OutDiplayInfo) const
{
	if (InWorld != GetEditorWorld() || CurrentFilterPaths.IsEmpty())
	{
		return false;
	}
	OutDiplayInfo.Title = TEXT("Streaming Filters");
	OutDiplayInfo.Brush = FAppStyle::GetBrush(TEXT("DataLayer.Runtime"));
	return true;
}

bool UStreamingFiltersEditorSubsystem::CanResetContext(UWorld* InWorld) const
{
	return InWorld == GetEditorWorld() && !CurrentFilterPaths.IsEmpty();
}

TSharedRef<SWidget> UStreamingFiltersEditorSubsystem::GetActorEditorContextWidget(UWorld* InWorld) const
{
	TSharedRef<SVerticalBox> Widget = SNew(SVerticalBox);
	if (InWorld != GetEditorWorld())
	{
		return Widget;
	}
	for (const UClass* FilterClass : GetCurrentFilters())
	{
		Widget->AddSlot()
		.AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 1.0f, 1.0f, 1.0f)
			[
				SNew(SImage)
				.ColorAndOpacity(FSlateColor::UseForeground())
				.Image(FAppStyle::GetBrush(TEXT("DataLayer.Runtime")))
				.DesiredSizeOverride(FVector2D(12.0f, 12.0f))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(4.0f, 1.0f, 1.0f, 1.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(GetFilterDisplayName(FilterClass)))
			]
		];
	}
	return Widget;
}

bool UStreamingFiltersEditorSubsystem::IsGameplayDataLayer(const UClass* FilterClass)
{
	return FilterClass && FilterClass->IsChildOf(verse::gameplay_data_layer::StaticClass());
}

void UStreamingFiltersEditorSubsystem::SetGameplayDataLayerState(UClass* FilterClass, EGameplayDataLayerState State)
{
	if (IsGameplayDataLayer(FilterClass))
	{
		static_assert(static_cast<uint8>(EGameplayDataLayerState::Activated) == static_cast<uint8>(Edata_layer_state::Activated), "EGameplayDataLayerState mirrors data_layer_state");
		verse::EntityDataLayers::SetDataLayerState(verse::concrete_subtype<verse::gameplay_data_layer>(FilterClass), static_cast<Edata_layer_state>(State));
		RequestRefresh();
	}
}

void UStreamingFiltersEditorSubsystem::RequestRefresh()
{
	CachedFilterClassesFrame = MAX_uint64;
	CachedSelectedEntitiesFrame = MAX_uint64;
	CachedVerseSources.Reset();
	bEntityCountsCached = false;
	if (PendingRefreshHandle.IsValid())
	{
		return;
	}
	PendingRefreshHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float)
	{
		PendingRefreshHandle.Reset();
		ApplyVisibility();
		FiltersChangedEvent.Broadcast();
		return false;
	}));
}

void UStreamingFiltersEditorSubsystem::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
{
	// Filters edited in the details panel, components added or removed, entities added under a parent. Interactive
	// changes (a slider being dragged) end with a final ValueSet, which is enough.
	if (Event.ChangeType != EPropertyChangeType::Interactive && UE::StreamingFiltersEditor::Private::IsFilterObject(Object))
	{
		RequestRefresh();
	}
}

void UStreamingFiltersEditorSubsystem::OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event)
{
	if (Event.GetEventType() == ETransactionObjectEventType::UndoRedo && UE::StreamingFiltersEditor::Private::IsFilterObject(Object))
	{
		RequestRefresh();
	}
}

void UStreamingFiltersEditorSubsystem::OnObjectsReinstanced(const TMap<UObject*, UObject*>& OldToNewObjects)
{
	// A Verse compile replaces filter classes, and can add or remove some.
	for (const TPair<UObject*, UObject*>& Pair : OldToNewObjects)
	{
		const UClass* NewClass = Cast<UClass>(Pair.Value);
		if (NewClass && NewClass->IsChildOf(verse::streaming_filter::StaticClass()))
		{
			RequestRefresh();
			return;
		}
	}
}

void UStreamingFiltersEditorSubsystem::OnMapChange(uint32 MapChangeFlags)
{
	// As the data layers of the actor context, the current filters belong to the world they were made current in.
	if (CurrentFiltersWorld.Get() != GetEditorWorld())
	{
		CurrentFilterPathStack.Reset();
		SetCurrentFilterPaths(TArray<FString>());
	}

	// MapChange also fires for a geometry rebuild of the same world: only a new world loses the components hidden before.
	if (VisibilityWorld.Get() != GetEditorWorld())
	{
		ComponentsHiddenByFilters.Reset();
	}
	RequestRefresh();
}

void UStreamingFiltersEditorSubsystem::ApplyVisibility()
{
	using namespace UE::Editor::DataStorage;

	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!Storage || !Compatibility)
	{
		return;
	}

	UWorld* World = GetEditorWorld();
	if (VisibilityWorld.Get() != World)
	{
		ComponentsHiddenByFilters.Reset();
		VisibilityWorld = World;
	}

	auto FindVisibility = [Storage, Compatibility](const verse::component* Component, RowHandle& OutRow)
	{
		OutRow = Compatibility->FindRowWithCompatibleObject(Component);
		if (OutRow == InvalidRowHandle)
		{
			return false;
		}
		const FVisibleInEditorColumn* VisibilityColumn = Storage->GetColumn<FVisibleInEditorColumn>(OutRow);
		return VisibilityColumn ? VisibilityColumn->bIsVisibleInEditor : true;
	};
	// An entity the user hid (its own row) is theirs, with its components: never hidden or shown by this subsystem.
	auto IsEntityRowVisible = [Storage, Compatibility](const verse::entity* Entity)
	{
		const RowHandle Row = Entity ? Compatibility->FindRowWithCompatibleObject(Entity) : InvalidRowHandle;
		const FVisibleInEditorColumn* VisibilityColumn = (Row != InvalidRowHandle) ? Storage->GetColumn<FVisibleInEditorColumn>(Row) : nullptr;
		return !VisibilityColumn || VisibilityColumn->bIsVisibleInEditor;
	};
	auto SetVisibility = [Storage](RowHandle Row, bool bVisible)
	{
		// The sync queries push the component row's column to the component (SetHiddenInEditor) once the tag is present.
		Storage->AddColumn(Row, FVisibleInEditorColumn{ .bIsVisibleInEditor = bVisible });
		Storage->AddColumn<FVisibilityChangedTag>(Row);
	};

	// A tracked component found visible was shown by the user: it is theirs again.
	for (TSet<TWeakObjectPtr<verse::component>>::TIterator It = ComponentsHiddenByFilters.CreateIterator(); It; ++It)
	{
		RowHandle Row = InvalidRowHandle;
		const verse::component* Component = It->Get();
		if (!Component || FindVisibility(Component, Row) || !IsEntityRowVisible(Component->GetEntity()))
		{
			It.RemoveCurrent();
		}
	}

	TSet<verse::component*> ComponentsToHide;
	if (!HiddenFilterPaths.IsEmpty())
	{
		ForEachFilteredEntity(World, [this, &ComponentsToHide, &IsEntityRowVisible](verse::entity& Entity, TConstArrayView<UClass*> EntityFilters)
		{
			// The list is an "any of": the entity stays visible while one of its filters is.
			if (Algo::AnyOf(EntityFilters, [this](const UClass* FilterClass) { return IsFilterVisible(FilterClass); }))
			{
				return;
			}
			FForEachEntityHelper::ForEachEntityAndDescendants(&Entity, [&ComponentsToHide, &IsEntityRowVisible](TNotNull<verse::entity*> Descendant)
			{
				if (!IsEntityRowVisible(Descendant))
				{
					return true;
				}
				for (const TNonNullPtr<verse::component>& Component : Descendant->GetComponents())
				{
					ComponentsToHide.Add(Component.Get());
				}
				return true;
			});
		});
	}

	for (TSet<TWeakObjectPtr<verse::component>>::TIterator It = ComponentsHiddenByFilters.CreateIterator(); It; ++It)
	{
		verse::component* Component = It->Get();
		if (!ComponentsToHide.Contains(Component))
		{
			RowHandle Row = InvalidRowHandle;
			FindVisibility(Component, Row);
			if (Row != InvalidRowHandle)
			{
				SetVisibility(Row, true);
			}
			It.RemoveCurrent();
		}
	}

	for (verse::component* Component : ComponentsToHide)
	{
		RowHandle Row = InvalidRowHandle;
		// Only components that are visible now: one the user hid stays theirs, and is never shown by this subsystem.
		if (!ComponentsHiddenByFilters.Contains(Component) && FindVisibility(Component, Row))
		{
			SetVisibility(Row, false);
			ComponentsHiddenByFilters.Add(Component);
		}
	}
}

#undef LOCTEXT_NAMESPACE
