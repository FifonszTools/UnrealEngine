// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Queries/EntitySyncQueries.h"

#include "Entity.h"
#include "EntityProxyActor.h"
#include "Columns/EntityIdentificationColumns.h"
#include "Editor.h"
#include "Editor/UnrealEdEngine.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementHiearchyColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Elements/Columns/TypedElementTransformColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Columns/TypedElementViewportColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Engine/Level.h"
#include "LevelEntity.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentBaseImpl.h"
#include "PropertyEditorUtils.h"
#include "SceneGraphEditorUtil.h"
#include "TedsAlerts.h"
#include "Templates/Casts.h"
#include "TransformEntityComponent.h"
#include "UnrealEdGlobals.h" // GUnrealEd
#include "Columns/TedsActorMobilityColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementUIColumns.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "Placeholders/PlaceholderUtils.h"
#include "UObject/PropertyStateTracking.h"
#include "UObject/InstanceDataObjectUtils.h"
#include "UObject/OverridableManager.h"
#include "UObject/PropertyBagRepository.h"
#include "VerseVM/VVMNames.h"
#include "VerseFields/VerseFieldsAPI.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EntitySyncQueries)

#define LOCTEXT_NAMESPACE "EditorDataStorage"

DEFINE_LOG_CATEGORY_STATIC(LogEntitySyncQueries, Log, All);

namespace EntitySyncQueriesLocals
{
	AEntityProxyActor* GetProxyActor(verse::entity* Entity)
	{
		if (!Entity || !Entity->GetWorld())
		{
			return nullptr;
		}

		if (ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActor(Entity))
		{
			return LevelEntity->GetEntityProxyFromEntity(Entity);
		}

		return nullptr;
	}

	// Helper for collecting the uninitialized count from a component
	uint32 GetNumberOfUninitializedProperties(verse::component* Component)
	{
		if (!Component)
		{
			return 0;
		}

		uint32 NumberOfUninitialized = 0;

		// Objects inside the component can reference each other. Keep track of the ones already visited
		TSet<const UObject*> VisitedObjects;

		// Use PropertyVisitor API to walk all properties in component
		Component->GetClass()->Visit(Component, [Component, &VisitedObjects, &NumberOfUninitialized](const FPropertyVisitorContext& Context)->EPropertyVisitorControlFlow
		{
			const FPropertyVisitorPath& Path = Context.Path;
			const FPropertyVisitorData& Data = Context.Data;
			const FProperty* Property = Path.Top().Property;
			if (!Property)
			{
				// Move onto the next property
				return EPropertyVisitorControlFlow::StepOver;
			}

			// Only step into objects inside the component, once each. Anything else (owning entity, assets, classes) can't hold its uninitialized properties
			EPropertyVisitorControlFlow ContinueFlow = EPropertyVisitorControlFlow::StepInto;
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				if (const UObject* Object = ObjectProperty->GetObjectPropertyValue(Data.PropertyData))
				{
					if (!Object->IsIn(Component) || VisitedObjects.Contains(Object))
					{
						ContinueFlow = EPropertyVisitorControlFlow::StepOver;
					}
					else
					{
						VisitedObjects.Add(Object);
					}
				}
			}

			// Only track Editable properties (Edit) that could be in a state of being uninitialized (RequiredParm)
			if (!Property->HasAllPropertyFlags(CPF_Edit | CPF_RequiredParm))
			{
				return ContinueFlow;
			}

			const UStruct* ParentType = Path.Top().ParentStructType;
			if (!ParentType || !ParentType->IsChildOf<UObject>())
			{
				return ContinueFlow;
			}

			// We need the owning instance for FInitializedPropertyValueState
			UObject* ParentInstance = static_cast<UObject*>(Data.ParentStructData);

			bool bIsUninitialized = ParentInstance ? !UE::FInitializedPropertyValueState(ParentInstance).IsSet(Property) : false;

			if (bIsUninitialized)
			{
				NumberOfUninitialized++;
			}

			// Even if we didn't visit a verse type we want to step in to check for sub properties. We could be a container of verse types for example
			return ContinueFlow;
		});

		return NumberOfUninitialized;
	}

	// Counts objects the component owns, reached through editable properties, that have a required field that isn't set and isn't
	// @editable (e.g. an array element "+" created). The editor can't complete these; they have to be replaced or removed.
	// Unlike GetNumberOfUninitializedProperties this walks every element, so it only steps into objects the component owns.
	uint32 GetNumberOfIncompleteValues(verse::component* Component)
	{
		if (!Component)
		{
			return 0;
		}

		uint32 NumberOfIncomplete = 0;
		TSet<const UObject*> VisitedObjects;
		VisitedObjects.Add(Component);
		TArray<const FStructProperty*> EncounteredStructProps;

		Component->GetClass()->Visit(Component, [Component, &VisitedObjects, &NumberOfIncomplete, &EncounteredStructProps](const FPropertyVisitorContext& Context)->EPropertyVisitorControlFlow
		{
			const FProperty* Property = Context.Path.Top().Property;
			if (!Property)
			{
				return EPropertyVisitorControlFlow::StepOver;
			}

			// Only follow what the details panel shows: members must be editable. Container inner properties are owned by their container, not a struct.
			if (Property->GetOwner<UStruct>() && !Property->HasAnyPropertyFlags(CPF_Edit))
			{
				return EPropertyVisitorControlFlow::StepOver;
			}

			// Nothing below a property without object references can be an owned object
			EncounteredStructProps.Reset();
			if (!Property->ContainsObjectReference(EncounteredStructProps))
			{
				return EPropertyVisitorControlFlow::StepOver;
			}

			const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
			if (!ObjectProperty)
			{
				return EPropertyVisitorControlFlow::StepInto;
			}

			// Referenced objects (other entities and components, assets) are reported where they're owned
			const UObject* Value = Context.Data.PropertyData ? ObjectProperty->GetObjectPropertyValue(Context.Data.PropertyData) : nullptr;
			if (!Value || !Value->IsIn(Component) || VisitedObjects.Contains(Value))
			{
				return EPropertyVisitorControlFlow::StepOver;
			}
			VisitedObjects.Add(Value);

			if (PropertyEditorUtils::FindUnsetUneditableRequiredProperty(Value))
			{
				NumberOfIncomplete++;
			}
			return EPropertyVisitorControlFlow::StepInto;
		});

		return NumberOfIncomplete;
	}

	// Similar to FEntitySubobjectDataAdapter::GetDisplayString
	FString GetComponentDisplayString(const verse::component* Component)
	{
		const UClass* const Class = Component->GetClass();

		if (UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Class))
		{
			return FText::Format(
				LOCTEXT("PlaceholderComponentDisplayName", "(Missing Class) {0}"),
				FText::FromString(Class->GetName()))
				.ToString();
		}

		const UVerseClass* const VerseClass = Cast<const UVerseClass>(Class);
		if (ensure(VerseClass))
		{
			return VerseClass->GetDisplayNameText().ToString();
		}

		FString Name = Class->GetName();
		if (!Class->HasAnyClassFlags(CLASS_Native))
		{
			Name.RemoveFromEnd(TEXT("_C"));
			Name.RemoveFromStart(TEXT("SKEL_"));
		}
		return Name;
	}

	FText MakeUninitializedAlertText(const FText& Subject, uint32 UninitializedCount, uint32 IncompleteCount)
	{
		const FText Uninitialized = UninitializedCount == 1
			? LOCTEXT("OnePropertyRequiresInitialization", "a property that requires initialization")
			: FText::Format(LOCTEXT("PropertiesRequireInitialization", "{0} properties that require initialization"), FText::AsNumber(UninitializedCount));
		const FText Incomplete = IncompleteCount == 1
			? LOCTEXT("OneIncompleteValue", "a value that can't be completed in the editor")
			: FText::Format(LOCTEXT("IncompleteValues", "{0} values that can't be completed in the editor"), FText::AsNumber(IncompleteCount));

		if (IncompleteCount == 0)
		{
			return FText::Format(LOCTEXT("UninitializedAlertWithCount", "This {0} contains {1}"), Subject, Uninitialized);
		}
		if (UninitializedCount == 0)
		{
			return FText::Format(LOCTEXT("IncompleteValueAlertWithCount", "This {0} contains {1}. {2}"), Subject, Incomplete,
				IncompleteCount == 1 ? LOCTEXT("ReplaceOrRemoveIt", "Replace or remove it.") : LOCTEXT("ReplaceOrRemoveThem", "Replace or remove them."));
		}
		return FText::Format(LOCTEXT("UninitializedAndIncompleteAlertWithCount", "This {0} contains {1}, and {2}"), Subject, Uninitialized, Incomplete);
	}
	
	// Helper to get the first viable parent for an actor in the editor
	const UObject* GetEditorParentForEntity(const verse::entity* InEntity)
	{
		// For the editor hierarchy, the order to check is Owning Entity -> Owning Level -> Owning World
		if (const verse::entity* ParentEntity = InEntity->GetParentNative())
		{
			return ParentEntity;
		}
		else if (const ULevel* ParentLevel = InEntity->GetLevel())
		{
			return ParentLevel;
		}
		else if (const UWorld* ParentWorld = InEntity->GetWorld())
		{
			return ParentWorld;
		}
		
		return nullptr;
	}

	bool ShouldHideBecauseEntityIsRoot(TNotNull<const verse::entity*> Entity)
	{
		return UE::SceneGraphUtil::IsTopRootEntityInWorld(Entity);
	}

	/* Returns true if the component should be hidden from editor UIs (Outliner, details panel hierarchy, etc.). Mirrors the class flag checks
	 * used in EntityDetails/EntityDetailsFilter and hides components whose owning entity is a simulation/level root. */
	bool ShouldHideComponentFromUI(TNotNull<const verse::component*> Component)
	{
		const UClass* Class = Component->GetClass();
		if (Class->HasAnyClassFlags(CLASS_Hidden) && !UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Class))
		{
			return true;
		}

		return ShouldHideBecauseEntityIsRoot(Component->Entity);
	}

	static void UpdateIDOStatus(
		UE::Editor::DataStorage::Queries::IQueryContext& Context,
		UE::Editor::DataStorage::RowHandle EntityRow,
		TNotNull<verse::entity*> Entity)
	{
		using namespace UE::Editor::DataStorage;
		using namespace UE::Editor::DataStorage::Columns;

		static const FName LoosePropertiesAlertName("EntityLoosePropertiesAlert");
		static const FName HasPlaceholderAlertName("EntityHasPlaceholderAlert");

		UE::FPropertyBagRepository& PropertyBagRepository = UE::FPropertyBagRepository::Get();
		const bool bPlaceholderSupportEnabled = UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectSupportEnabled();
		bool bRequiresFixup = PropertyBagRepository.RequiresFixup(Entity);
		bool bHasPlaceholder = false;

		FForEachEntityComponentHelper::ForEachComponent(Entity,
			[&PropertyBagRepository, bPlaceholderSupportEnabled, &bRequiresFixup, &bHasPlaceholder](TNotNull<verse::component*> Component)
			{
				bRequiresFixup |= PropertyBagRepository.RequiresFixup(Component);
				bHasPlaceholder |= bPlaceholderSupportEnabled
					&& (UE::FPropertyBagRepository::IsPropertyBagPlaceholderObject(Component) || PlaceholderUtils::HasPlaceholderReferences(Component));
				return !bRequiresFixup || !bHasPlaceholder;
			});

		if (bRequiresFixup)
		{
			Context.AddColumns<FTypedElementLoosePropertyTag>(EntityRow);
			Alerts::AddAlert(Context, EntityRow, LoosePropertiesAlertName,
				LOCTEXT("EntityLoosePropertiesAlert",
					"This entity or its components have saved data that doesn't match its current properties.\n"
					"You may re-add those properties to your verse code to recover the lost data."),
				FAlertColumnType::Warning);
		}
		else
		{
			Context.RemoveColumns<FTypedElementLoosePropertyTag>(EntityRow);
			Alerts::RemoveAlert(Context, EntityRow, LoosePropertiesAlertName);
		}

		if (bHasPlaceholder)
		{
			constexpr uint8 DefaultAlertPriority = 127;
			Alerts::AddAlert(Context, EntityRow, HasPlaceholderAlertName,
				LOCTEXT("EntityHasPlaceholderAlert",
					"One or more of this entity's components or their subobjects is a placeholder.\n"
					"This is likely due to a Verse compilation error, or a renamed Verse class.\n"
					"You may delete the placeholders or fix your verse code to recover the unknown class."),
				FAlertColumnType::Error, DefaultAlertPriority, {}, UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
		}
		else
		{
			Alerts::RemoveAlert(Context, EntityRow, HasPlaceholderAlertName);
		}
	}

	// Dirty the IDO status of the entity that owns the placeholder, if any.
	static void MarkOwningEntityIDOStatusDirty(
		UE::Editor::DataStorage::Queries::IQueryContext& Context,
		TNotNull<const UObject*> Placeholder)
	{
		using namespace UE::Editor::DataStorage;

		if (!UE::IsInstanceDataObjectSupportEnabled())
		{
			return;
		}

		const verse::entity* Entity = PlaceholderUtils::GetOwningEntityForPlaceholder(Placeholder);
		if (!IsValid(Entity))
		{
			return;
		}

		const RowHandle EntityRow = Context.LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, FMapKeyView(Entity));
		if (Context.IsRowAvailable(EntityRow))
		{
			Context.AddColumns<FEntityIDOStatusDirtyTag>(EntityRow);
		}
	}

	// An absent column reads as NoOverrides.
	EOverriddenState GetStoredState(const FUserFacingOverrideColumn* Column)
	{
		return Column ? Column->UserFacingOverriddenState : EOverriddenState::NoOverrides;
	}

	// SubObjectsHasOverrides is only composed onto NoOverrides, so it decomposes back to the object's own state.
	EOverriddenState GetSelfState(EOverriddenState StoredState)
	{
		return StoredState == EOverriddenState::SubObjectsHasOverrides ? EOverriddenState::NoOverrides : StoredState;
	}

	bool WriteUserFacingOverride(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Row, EOverriddenState State, bool bHasRemovedChild = false)
	{
		const FUserFacingOverrideColumn* Column = Storage.GetColumn<FUserFacingOverrideColumn>(Row);
		if (GetStoredState(Column) == State && (Column ? Column->bHasRemovedChild : false) == bHasRemovedChild)
		{
			return false;
		}
		Storage.AddColumn(Row, FUserFacingOverrideColumn{ .UserFacingOverriddenState = State, .bHasRemovedChild = bHasRemovedChild });
		return true;
	}

	bool HasChildRowOverride(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::ICompatibilityProvider& Compatibility,
		TNotNull<verse::entity*> Entity)
	{
		using namespace UE::Editor::DataStorage;

		bool bFound = false;
		FForEachEntityHelper::ForEachEntity(Entity, [&Storage, &Compatibility, &bFound](TNotNull<verse::entity*> Child)
			{
				const RowHandle ChildRow = Compatibility.FindRowWithCompatibleObject(static_cast<const UObject*>(Child));
				bFound = GetStoredState(Storage.GetColumn<FUserFacingOverrideColumn>(ChildRow)) != EOverriddenState::NoOverrides;
				return !bFound;
			});
		return bFound;
	}

	// A removed child has no row, so its removal comes from the entity's own override nodes.
	EOverriddenState ComposeEntityOverriddenState(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::ICompatibilityProvider& Compatibility,
		TNotNull<verse::entity*> Entity,
		EOverriddenState SelfState)
	{
		if (SelfState != EOverriddenState::NoOverrides)
		{
			return SelfState;
		}
		const bool bHasOverridesInside = UE::SceneGraphEditorUtil::HasUserFacingChildStructuralChange(Entity) || HasChildRowOverride(Storage, Compatibility, Entity);
		return bHasOverridesInside ? EOverriddenState::SubObjectsHasOverrides : EOverriddenState::NoOverrides;
	}

	// Returns the parent row to revisit, or InvalidRowHandle when the column did not change.
	UE::Editor::DataStorage::RowHandle RefreshEntityUserFacingOverride(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::ICompatibilityProvider& Compatibility,
		UE::Editor::DataStorage::RowHandle Row,
		bool bRecomputeSelf)
	{
		using namespace UE::Editor::DataStorage;

		const FTypedElementUObjectColumn* ObjectColumn = Storage.GetColumn<FTypedElementUObjectColumn>(Row);
		verse::entity* Entity = ObjectColumn ? Cast<verse::entity>(ObjectColumn->Object.Get()) : nullptr;
		if (!Entity)
		{
			return InvalidRowHandle;
		}

		const EOverriddenState SelfState = bRecomputeSelf
			? UE::SceneGraphEditorUtil::GetUserFacingOverriddenState(Entity)
			: GetSelfState(GetStoredState(Storage.GetColumn<FUserFacingOverrideColumn>(Row)));
		EOverriddenState State;
		bool bHasRemovedChild = false;
		if (UE::SceneGraphEditorUtil::ShouldShowUserFacingOverrides(Entity))
		{
			State = ComposeEntityOverriddenState(Storage, Compatibility, Entity, SelfState);
			bHasRemovedChild = State == EOverriddenState::SubObjectsHasOverrides && UE::SceneGraphEditorUtil::HasUserFacingRemovedChild(Entity);
		}
		else
		{
			// Rows without override UI still roll up the instances below them, from the children's columns only: their own
			// OwnedEntities records are composition against the entity default, not overrides. The level root stays bare.
			State = !UE::SceneGraphUtil::IsTopRootEntityInWorld(Entity) && HasChildRowOverride(Storage, Compatibility, Entity)
				? EOverriddenState::SubObjectsHasOverrides
				: EOverriddenState::NoOverrides;
		}
		if (!WriteUserFacingOverride(Storage, Row, State, bHasRemovedChild))
		{
			return InvalidRowHandle;
		}
		verse::entity* Parent = Entity->GetParentNative();
		return Parent ? Compatibility.FindRowWithCompatibleObject(static_cast<const UObject*>(Parent)) : InvalidRowHandle;
	}
}

void UEntitySyncQueries::PreRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	DataStorage.OnUpdateCompleted().AddUObject(this, &UEntitySyncQueries::PostEditorDataStorageUpdate);
}

void UEntitySyncQueries::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	DataStorage.OnUpdateCompleted().RemoveAll(this);
}

void UEntitySyncQueries::PostEditorDataStorageUpdate()
{
	using namespace UE::Editor::DataStorage;

	static FName AlertName = FName("UninitializedAlert_Entity");

	RefreshUserFacingOverrides();

	// Iterate children in the Entity->Component hierarchy (i.e all child components) and gather their uninit component count to add an alert
	// to the entity; sub-entities report through their own alert
	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		FHierarchyHandle HierarchyHandle = Storage->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);

		if (Storage->IsValidHierarchyHandle(HierarchyHandle))
		{
			EntitiesToUpdateAlerts.MakeUnique();

			for (RowHandle Row : EntitiesToUpdateAlerts.GetRows())
			{
				uint32 UninitPropertyCount = 0;
				uint32 IncompleteValueCount = 0;

				Storage->IterateChildren(HierarchyHandle, Row,
					[&UninitPropertyCount, &IncompleteValueCount](const ICoreProvider& Context, RowHandle Child)
					{
						if (const FUninitializedPropertiesColumn* Column = Context.GetColumn<FUninitializedPropertiesColumn>(Child))
						{
							UninitPropertyCount += Column->UninitializedPropertyCount;
							IncompleteValueCount += Column->IncompleteValueCount;
						}
						return true;
					});

				if (UninitPropertyCount == 0 && IncompleteValueCount == 0)
				{
					Alerts::RemoveAlert(*Storage, Row, AlertName);
				}
				else
				{
					constexpr int32 DefaultAlertPriority = 127;
					Alerts::AddAlert(*Storage, Row, AlertName,
							EntitySyncQueriesLocals::MakeUninitializedAlertText(LOCTEXT("EntityAlertSubject", "Entity"), UninitPropertyCount, IncompleteValueCount),
							Columns::FAlertColumnType::Error, DefaultAlertPriority, {}, UTedsEditorHierarchyFactory::EditorObjectHierarchyName); // This alert should bubble up the entity parent chain
				}
			}

			EntitiesToUpdateAlerts.Empty();
		}
		
	}
}

void UEntitySyncQueries::RefreshUserFacingOverrides()
{
	using namespace UE::Editor::DataStorage;
	using namespace EntitySyncQueriesLocals;

	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	ICompatibilityProvider* Compatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!Storage || !Compatibility)
	{
		return;
	}

	// Components first: their overrides are part of the owning entity's own state.
	FOverridableManager& OverridableManager = FOverridableManager::Get();
	FRowHandleArray EntityRows;
	RowsToRefreshOverrides.MakeUnique();
	for (RowHandle Row : RowsToRefreshOverrides.GetRows())
	{
		const FTypedElementUObjectColumn* ObjectColumn = Storage->GetColumn<FTypedElementUObjectColumn>(Row);
		UObject* Object = ObjectColumn ? ObjectColumn->Object.Get() : nullptr;
		if (verse::component* Component = Cast<verse::component>(Object))
		{
			WriteUserFacingOverride(*Storage, Row, OverridableManager.IsEnabled(Component)
				? UE::SceneGraphEditorUtil::GetUserFacingOverriddenState(Component)
				: EOverriddenState::NoOverrides);
			if (verse::entity* OwningEntity = Component->GetEntity())
			{
				EntityRows.Add(Compatibility->FindRowWithCompatibleObject(static_cast<const UObject*>(OwningEntity)));
			}
		}
		else if (Cast<verse::entity>(Object))
		{
			EntityRows.Add(Row);
		}
		else if (ObjectColumn)
		{
			Storage->RemoveColumns<FUserFacingOverrideColumn>(Row);
		}
	}
	RowsToRefreshOverrides.Empty();

	// One wave per hierarchy level, so a parent is refreshed once however many of its children changed.
	FRowHandleArray Parents;
	bool bRecomputeSelf = true;
	while (!EntityRows.IsEmpty())
	{
		EntityRows.MakeUnique();
		for (RowHandle Row : EntityRows.GetRows())
		{
			const RowHandle Parent = RefreshEntityUserFacingOverride(*Storage, *Compatibility, Row, bRecomputeSelf);
			if (Parent != InvalidRowHandle)
			{
				Parents.Add(Parent);
			}
		}
		EntityRows = MoveTemp(Parents);
		Parents.Reset();
		bRecomputeSelf = false;
	}
}

void UEntitySyncQueries::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;
	
	{
		TableHandle Table = DataStorage.RegisterTable(
			TTypedElementColumnTypeList<
				FEntityTag,
				FTypedElementLabelColumn,
				FLevelColumn,
				FTypedElementLabelHashColumn,
				FVisibleInEditorColumn,
				FTedsActorMobilityColumn,
				FEntityArchetypeColumn
			>{},
			ALevelEntity::GetEntityDataStorageTableName(),
			FTableRegistrationOptions{ .SourceTable = DataStorage.FindTable("Editor_StandardUObjectTable") });

		DataStorageCompatibility.RegisterTypeTableAssociation(verse::entity::StaticClass(), Table);
	}

	{
		TableHandle Table = DataStorage.RegisterTable<FEntityComponentTag, FLevelColumn, FTypedElementLabelColumn, FTypedElementLabelHashColumn, FVisibleInEditorColumn>(
			"EntityComponentTable", FTableRegistrationOptions{ .SourceTable = DataStorage.FindTable("Editor_StandardUObjectTable") });

		DataStorageCompatibility.RegisterTypeTableAssociation(verse::component::StaticClass(), Table);
	}
}

void UEntitySyncQueries::RegisterQueries(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	SetupQueries_AddPrefabInfoIfApplicable(DataStorage);
	SetupQueries_AddEntityTagsIfApplicable(DataStorage);
	SetupQueries_SyncNameLabel(DataStorage);
	SetupQueries_SyncTypeInfoName(DataStorage);
	SetupQueries_SyncPrefabOverride(DataStorage);
	SetupQueries_SyncParentEntity(DataStorage);
	SetupQueries_SyncArchetype(DataStorage);
	SetupQueries_SyncParentComponent(DataStorage);
	SetupQueries_SyncUninitializedStatus(DataStorage);
	SetupQueries_SyncIDOStatus(DataStorage);
	SetupQueries_SyncEditorVisibility(DataStorage);
	SetupQueries_SyncOverlayColor(DataStorage);
	SetupQueries_SyncLevel(DataStorage);
	SetupQueries_SyncWorldColumn(DataStorage);
	SetupQueries_SyncComponentHierarchy(DataStorage);
}

void UEntitySyncQueries::RegisterRegistrationFilters(UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility) const
{
	using namespace UE::Editor::DataStorage;
	DataStorageCompatibility.RegisterRegistrationFilter(
		[](const ICompatibilityProvider& Interface, const UObject* Object)
		{
			return !(
				Object->IsA<AEntityProxyActor>() ||
				Object->IsA<UEntityProxyActorComponent>() ||
				Object->IsA<UEntitySceneComponent>() ||
				Object->IsA<ALevelEntity>());
		});
}

void UEntitySyncQueries::RegisterDealiaser(UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility) const
{
	using namespace UE::Editor::DataStorage;
	DataStorageCompatibility.RegisterDealiaserCallback(
		[](const ICompatibilityProvider& Interface, const UObject* Object)
		{
			if (const AEntityProxyActor* ActorProxy = Cast<AEntityProxyActor>(Object))
			{
				return Interface.FindRowWithCompatibleObject(ActorProxy->GetEntity());
			}

			if (const UEntityProxyActorComponent* ComponentProxy = Cast<UEntityProxyActorComponent>(Object))
			{
				return Interface.FindRowWithCompatibleObject(ComponentProxy->GetEntityComponent());
			}

			return UE::Editor::DataStorage::InvalidRowHandle;
		});
}

void UEntitySyncQueries::SetupQueries_AddPrefabInfoIfApplicable(UE::Editor::DataStorage::ICoreProvider & DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace UE::SceneGraphUtil;

	DataStorage.RegisterQuery(
		Select(
			TEXT("Add prefab column to entity"),
			FObserver::OnAdd<FTypedElementClassTypeInfoColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementClassTypeInfoColumn& ObjectType)
			{
				if (const UClass* Prefab = ObjectType.TypeInfo.Get())
				{
					// TSubclassOf can't convert from const Class*.
					EPrefabType PrefabType = GetPrefabType(const_cast<UClass*>(Prefab));
					switch (PrefabType)
					{
					case EPrefabType::NotPrefab:
						break;
					case EPrefabType::BluePrint:
						Context.AddColumn(Row, FPrefabColumn{ .Prefab = Prefab, .Type = ECorePrefabType::Blueprint });
						break;
					case EPrefabType::Verse:
						Context.AddColumn(Row, FPrefabColumn{ .Prefab = Prefab, .Type = ECorePrefabType::Verse });
						break;
					default:
						checkf(false, TEXT("Unknown prefab type: %i"), static_cast<int32>(PrefabType));
						break;
					}
				}
			})
		.Where()
			.All<FEntityTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_AddEntityTagsIfApplicable(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;

	DataStorage.RegisterQuery(
		Select(
			TEXT("Add hide row from UI tag to entity component if the parent entity is a simulation/level entity"),
			FObserver::OnAdd<FTypedElementUObjectColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn)
			{
				if (const verse::component* Component = CastChecked<verse::component>(ObjectColumn.Object.Get(), ECastCheckedType::NullAllowed))
				{
					if (Component->Entity.Get().IsInitialized())
					{
						// Hide if the component's class is marked hidden or the parent is a simulation/level root entity
						if (EntitySyncQueriesLocals::ShouldHideComponentFromUI(Component))
						{
							Context.AddColumns<FHideRowFromUITag>(Row);
						}
					}
				}
			})
		.Where()
			.All<FEntityComponentTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncNameLabel(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;

	struct FRenameEntityCommand
	{
		void operator()()
		{
			// Before renaming, update the value memento on the Field row that owns this
			// entity (the VerseFieldValueOf Object).  Downstream, we want field adoption to work against
			// the new entity.  This is a side-effect of actually allowing users to rename entity objects which
			// is not technically allowed by verse - only fields can be named.
			FName SavedMemento;
			RowHandle FieldRow = InvalidRowHandle;
			if (DataStorage && UE::EntityEditor::VerseFields::IsEnabled())
			{
				// Walk from this entity's TEDS row to find its unique Field row.
				FieldRow = UE::EntityEditor::VerseFields::FindFieldRowForValue(*DataStorage, Row);

				if (!ensureMsgf(FieldRow != InvalidRowHandle,
					TEXT("FRenameEntityCommand: entity %s has no VerseFieldValueOf Field row; memento not updated"),
					*Entity->GetPathName()))
				{
					// Concerning case: entity has no owning Field row (feature on but row absent).
					// Fall through to RenameEntity without rewriting memento.
				}
				else
				{
					// NewLabel already mangled if needed
					const TValueOrError<FName, UE::UnifiedError::FError> PreviousName =
						UE::EntityEditor::VerseFields::SetFieldValueName(*DataStorage, FieldRow, FName(*NewLabel));
					if (PreviousName.HasValue())
					{
						SavedMemento = PreviousName.GetValue();
					}
					else
					{
						UE_LOGF(LogEntitySyncQueries, Warning, "FRenameEntityCommand: could not update the field's value name: %ls",
							*PreviousName.GetError().GetErrorMessage().ToString());
					}
				}
			}

			if (!UE::SceneGraphUtil::RenameEntity(Entity, NewLabel))
			{
				if (DataStorage)
				{
					if (FieldRow != InvalidRowHandle && !SavedMemento.IsNone())
					{
						const TValueOrError<FName, UE::UnifiedError::FError> RevertedName =
							UE::EntityEditor::VerseFields::SetFieldValueName(*DataStorage, FieldRow, SavedMemento);
						if (RevertedName.HasError())
						{
							UE_LOGF(LogEntitySyncQueries, Warning, "FRenameEntityCommand: could not restore the field's value name: %ls",
								*RevertedName.GetError().GetErrorMessage().ToString());
						}
					}

					if (FTypedElementLabelHashColumn* LabelHashColumn = DataStorage->GetColumn<FTypedElementLabelHashColumn>(Row))
					{
						LabelHashColumn->LabelHash = CityHash64(reinterpret_cast<const char*>(*OriginalName), OriginalName.Len() * sizeof(**OriginalName));
					}
					if (FTypedElementLabelColumn* LabelColumn = DataStorage->GetColumn<FTypedElementLabelColumn>(Row))
					{
						LabelColumn->Label = MoveTemp(OriginalName);
					}
				}
			}
		}
		TNotNull<verse::entity*> Entity;
		FString NewLabel;
		
		// Data in case rename fails, revert to the previous name
		ICoreProvider* DataStorage = nullptr;
		RowHandle Row;
		FString OriginalName;
	};
	

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync entity name to label"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row,
				const FTypedElementUObjectColumn& Object, FTypedElementLabelColumn& Label, FTypedElementLabelHashColumn& LabelHash)
			{
				bool bWasVerseName = false;

				UObject* ObjectPtr = Object.Object.Get();

				FString NewLabelString;
				
				if (verse::component* Component = Cast<verse::component>(ObjectPtr))
				{
					NewLabelString = EntitySyncQueriesLocals::GetComponentDisplayString(Component);
				}
				else if (UE::FPropertyBagRepository::IsPropertyBagPlaceholderObject(ObjectPtr))
				{
					NewLabelString = FText::Format(
						LOCTEXT("PlaceholderDisplayName", "(Missing Class) {0}"),
						FText::FromString(GetNameSafe(ObjectPtr)))
						.ToString();
				}
				else
				{
					NewLabelString = ::Verse::Names::UEPropToVerseName(GetNameSafe(ObjectPtr), &bWasVerseName);
				}
				LabelHash.LabelHash = CityHash64(reinterpret_cast<const char*>(*NewLabelString), NewLabelString.Len() * sizeof(**NewLabelString));
				Label.Label = MoveTemp(NewLabelString);

				if (bWasVerseName)
				{
					Context.AddColumns<FIsMangledNameLabelTag>(Row);
				}
				else
				{
					Context.RemoveColumns<FIsMangledNameLabelTag>(Row);
				}
			})
		.Where()
			.All<FTypedElementSyncFromWorldTag>()
			.Any<FEntityTag, FEntityComponentTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync label to entity"),
			FProcessor(EQueryTickPhase::FrameEnd, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncDataStorageToExternal))
				.SetExecutionMode(EExecutionMode::GameThread),
			[&DataStorage](IQueryContext& Context, RowHandle Row, FTypedElementUObjectColumn& EntityTypeElement, FTypedElementLabelColumn& Label, FTypedElementLabelHashColumn& LabelHash)
			{
				if (verse::entity* Entity = Cast<verse::entity>(EntityTypeElement.Object.Get()))
				{
					// RenameEntity() ends up broadcasting an event which can potentially do some expensive proxy syncing, so we avoid it
					// if the name didn't actually change
					if (Label.Label != Entity->GetName())
					{
						Context.PushCommand(FRenameEntityCommand
							{
								.Entity = Entity,
								.NewLabel = Label.Label,
								.DataStorage = &DataStorage,
								.Row = Row,
								.OriginalName = EntityTypeElement.Object->GetFName().ToString()
							});
					}
				}
			})
		.Where()
			.All<FEntityTag, FTypedElementSyncBackToWorldTag>()
			// Placeholders should not be renamable and we don't want to sync placeholder labels back to the entity
			.None<FIsMangledNameLabelTag, FTypedElementPropertyBagPlaceholderTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync mangled label to entity"),
			FProcessor(EQueryTickPhase::FrameEnd, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncDataStorageToExternal))
				.SetExecutionMode(EExecutionMode::GameThread),
			[&DataStorage](IQueryContext& Context, RowHandle Row, FTypedElementUObjectColumn& EntityTypeElement, FTypedElementLabelColumn& Label, FTypedElementLabelHashColumn& LabelHash)
			{
				FString UEVerseNewName = Verse::Names::VersePropToUEName(*Label.Label);

				if (verse::entity* Entity = Cast<verse::entity>(EntityTypeElement.Object.Get()))
				{
					// RenameEntity() ends up broadcasting an event which can potentially do some expensive proxy syncing, so we avoid it
					// if the name didn't actually change
					if (UEVerseNewName != Entity->GetName())
					{
						Context.PushCommand(FRenameEntityCommand
							{
								.Entity = Entity,
								.NewLabel = UEVerseNewName,
								.DataStorage = &DataStorage,
								.Row = Row,
                                .OriginalName = Verse::Names::UEPropToVerseName(EntityTypeElement.Object->GetFName())
							});
					}
				}
			})
		.Where()
			.All<FEntityTag, FTypedElementSyncBackToWorldTag, FIsMangledNameLabelTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncTypeInfoName(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	
	DataStorage.RegisterQuery(
		Select(
			TEXT("Add type display override column to a prefab"),
			FObserver::OnAdd<FPrefabColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FPrefabColumn& PrefabColumn)
			{
				if (const UClass* PrefabClass = PrefabColumn.Prefab.Get())
				{
					Context.AddColumn(Row, FTypedElementTypeInfoDisplayOverrideColumn{
						.TypeDisplayName = UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(PrefabClass) });
				}
			})
		.Where()
			.All<FEntityTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Add type display override column to an entity or entity component"),
			FObserver::OnAdd<FTypedElementClassTypeInfoColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementClassTypeInfoColumn& TypeInfoColumn)
			{
				if (const UClass* TypeInfoClass = TypeInfoColumn.TypeInfo.Get())
				{
					Context.AddColumn(Row, FTypedElementTypeInfoDisplayOverrideColumn{
						.TypeDisplayName = UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(TypeInfoClass) });
				}
			})
		.Where()
			.Any<FEntityTag, FEntityComponentTag>()
			.None<FPrefabColumn>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncPrefabOverride(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;

	// Columns are rebuilt after the update (RefreshUserFacingOverrides), when the children's columns are current.
	DataStorage.RegisterQuery(
		Select(
			TEXT("Queue User-Facing Override Refresh"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[this](IQueryContext& Context, const RowHandle* Rows)
			{
				RowsToRefreshOverrides.Append(TConstArrayView<RowHandle>(Rows, Context.GetRowCount()));
			})
		.Where()
			.All<FTypedElementSyncFromWorldTag>()
			.Any<FEntityTag, FEntityComponentTag>()
			.None<FLevelEntityTag, FSimulationEntityTag>() // Hidden from the UI; the walk-up still reaches them as parents.
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncParentEntity(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;

	const bool bVerseFieldEmulationEnabled = UE::EntityEditor::VerseFields::IsEnabled();
	// Some editor tools still use FTableRowParentColumn rather than the new hierarchy interface.
	// Set both until all tools migrate.
	DataStorage.RegisterQuery(
		Select(
			TEXT("Update entity's parent"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[bVerseFieldEmulationEnabled](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Column)
			{
			if (const entity* Entity = Cast<entity>(Column.Object))
			{
				if (const UObject* Parent = EntitySyncQueriesLocals::GetEditorParentForEntity(Entity))
					{
						FMapKeyView IdKey = FMapKeyView(Parent);
						RowHandle ParentRow = Context.LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, IdKey);
						if (Context.IsRowAvailable(ParentRow))
						{
							Context.AddColumn(Row, FTableRowParentColumn{ .Parent = ParentRow });
							Context.SetParentRow(Row, ParentRow);
							if (bVerseFieldEmulationEnabled)
							{
								UE::EntityEditor::VerseFields::FindOrCreateEntityFieldRow(
									Context, ParentRow, Row, Entity->GetClass(), Entity->GetFName());
							}
						}
						else
						{
							Context.AddColumn(Row, FUnresolvedTableRowParentColumn{ .ParentIdKey = FMapKey(Parent) });
							Context.SetUnresolvedParent(Row, FMapKey(Parent), ICompatibilityProvider::ObjectMappingDomain);
						}
					}
					else
					{
						Context.RemoveColumns<FTableRowParentColumn, FUnresolvedTableRowParentColumn>(Row);
						Context.SetParentRow(Row, InvalidRowHandle);
					}
				}
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityTag, FTypedElementSyncFromWorldTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncArchetype(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;

	// Cache each entity's archetype. GetArchetype() derives the archetype from the object's outer and name, both of which are
	// invalidated when the object is trashed. This cached archetype remains available during Undo/Redo transactions that may
	// otherwise operate on trashed objects
	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync entity archetype"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Column, FEntityArchetypeColumn& ArchetypeColumn)
			{
				const entity* Entity = Cast<entity>(Column.Object);
				if (entity* Archetype = Entity ? Cast<entity>(Entity->GetArchetype()) : nullptr)
				{
					// Only write a resolved archetype
					ArchetypeColumn.Archetype = Archetype;
				}
			})
		.Where()
			.All<FEntityTag, FTypedElementSyncFromWorldTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncParentComponent(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;
	
	const bool bVerseFieldEmulationEnabled = UE::EntityEditor::VerseFields::IsEnabled();
	if (!bVerseFieldEmulationEnabled)
	{
		return;
	}

	// Component Field rows are not rebuilt by NotifyEditorCreated after reinstancing,
	// so this query mirrors SetupQueries_SyncParentEntity for component rows.
	DataStorage.RegisterQuery(
		Select(
			TEXT("Update component's entity field row"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Column)
			{
				const component* Component = Cast<component>(Column.Object);
				if (!Component)
				{
					return;
				}

				// Filter preview-world components (from the prefab editor's AdvancedPreviewScene).
				// if (UE::EntityEditor::VerseFields::IsEnabled()
				// 	&& UE::EntityEditor::VerseFields::IsPrefabEditorPreviewObject(Component))
				// {
				// 	return;
				// }

				const verse::entity* Parent = Component->GetEntity();
				if (!Parent)
				{
					return;
				}

				FMapKeyView IdKey = FMapKeyView(Parent);
				RowHandle ParentRow = Context.LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, IdKey);
				if (!Context.IsRowAvailable(ParentRow))
				{
					return;
				}

				UE::EntityEditor::VerseFields::FindOrCreateComponentFieldRow(
					Context, ParentRow, Row, Component->GetComponentKeyType(), Component->GetFName());
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncUninitializedStatus(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Columns;
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;
	using namespace EntitySyncQueriesLocals;

	/*
	 * Alerts can currently only walk up a single hierarchy while entity -> entity and entity -> component hierarchies are separate hierarchies.
	 * To work around this, everytime a component alert is updated due to an uninit property being added or removed we also mark the parent entity
	 * as needing an update and manually add an alert to the entity row. This can probably be replaced once alerts are reworked to support multiple
	 * hierarchies.
	 */

	static FName AlertName = FName("UninitializedAlert_Component");

	// Query to add an FUninitializedPropertiesColumn to the component row and add an alert (if necessary)
	// This also marks the parent entity alert as needing an update if necessary
	DataStorage.RegisterQuery(
    	Select(
    		TEXT("Add Entity Component non-concrete property state"),
    		FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
    			.SetExecutionMode(EExecutionMode::GameThread),
    		[this](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn, const FTypedElementLabelColumn& /*LabelColumn*/)
    		{
    			if (!UE::IsUninitializedAlertUIEnabled())
    			{
    				return;
    			}

    			if (component* Component = Cast<component>(ObjectColumn.Object.Get()))
    			{
    				const uint32 UninitializedCount = GetNumberOfUninitializedProperties(Component);
    				const uint32 IncompleteCount = GetNumberOfIncompleteValues(Component);
    				if (UninitializedCount != 0 || IncompleteCount != 0)
    				{
    					Alerts::AddAlert(Context, Row, AlertName,
    						MakeUninitializedAlertText(FText::FromString(GetComponentDisplayString(Component)), UninitializedCount, IncompleteCount),
    						FAlertColumnType::Error);

    					Context.AddColumn(Row, FUninitializedPropertiesColumn{.UninitializedPropertyCount = UninitializedCount, .IncompleteValueCount = IncompleteCount});
    					EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
    				}
    				else
    				{
    					Alerts::RemoveAlert(Context, Row, AlertName);
    					Context.RemoveColumns<FUninitializedPropertiesColumn>(Row);
    					EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
    				}
    			}
    		})
    	.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
    	.Where()
    		.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
    		.None<FUninitializedPropertiesColumn>()
    	.Compile());

	// Query to update the uninit property status column on component rows, and update the alert if necessary
	// This also marks the parent entity alert as needing an update if necessary
	DataStorage.RegisterQuery(
		Select(
			TEXT("Update Entity Component non-concrete property state"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[this](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn, const FTypedElementLabelColumn& /*LabelColumn*/, FUninitializedPropertiesColumn& UninitializedPropertiesColumn)
			{
				if (!UE::IsUninitializedAlertUIEnabled())
				{
					return;
				}

				if (component* Component = Cast<component>(ObjectColumn.Object.Get()))
				{
					const uint32 UninitializedCount = GetNumberOfUninitializedProperties(Component);
					const uint32 IncompleteCount = GetNumberOfIncompleteValues(Component);

					if (UninitializedCount == 0 && IncompleteCount == 0)
					{
						Alerts::RemoveAlert(Context, Row, AlertName);
						Context.RemoveColumns<FUninitializedPropertiesColumn>(Row);
						EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
					}
					else if (UninitializedCount != UninitializedPropertiesColumn.UninitializedPropertyCount || IncompleteCount != UninitializedPropertiesColumn.IncompleteValueCount)
					{
						UninitializedPropertiesColumn.UninitializedPropertyCount = UninitializedCount;
						UninitializedPropertiesColumn.IncompleteValueCount = IncompleteCount;
						Alerts::UpdateAlertText(Context, Row, AlertName,
							MakeUninitializedAlertText(FText::FromString(GetComponentDisplayString(Component)), UninitializedCount, IncompleteCount));
						EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
					}
				}
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
		.Compile());

	// Since alerts are manually propagated to the parent entity row, we also need to update it when the column is removed through other means
	// aside from the sync query above (.eg component is deleted or added via undo/redo)
	DataStorage.RegisterQuery(
		Select(
			TEXT("Update Entity Alert Count on component uninit property remove"),
			FObserver::OnRemove<FUninitializedPropertiesColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[this](IQueryContext& Context, RowHandle Row)
			{
				if (!UE::IsUninitializedAlertUIEnabled())
				{
					return;
				}

				EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityComponentTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Update Entity Alert Count on component uninit property add"),
			FObserver::OnAdd<FUninitializedPropertiesColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[this](IQueryContext& Context, RowHandle Row)
			{
				if (!UE::IsUninitializedAlertUIEnabled())
				{
					return;
				}

				EntitiesToUpdateAlerts.Add(Context.GetParentRow(Row));
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityComponentTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncIDOStatus(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Columns;
	using namespace UE::Editor::DataStorage::Queries;

	DataStorage.RegisterQuery(
		Select(
			TEXT("Mark entity IDO status dirty on entity added"),
			FObserver::OnAdd<FTypedElementUObjectColumn>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row)
			{
				if (!UE::IsInstanceDataObjectSupportEnabled())
				{
					return;
				}

				Context.AddColumns<FEntityIDOStatusDirtyTag>(Row);
			})
		.Where()
			.All<FEntityTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Mark owning entity IDO status dirty when placeholder is added"),
			FObserver::OnAdd<FTypedElementPropertyBagPlaceholderTag>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn)
			{
				if (const UObject* Placeholder = ObjectColumn.Object.Get())
				{
					EntitySyncQueriesLocals::MarkOwningEntityIDOStatusDirty(Context, Placeholder);
				}
			})
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Mark owning entity IDO status dirty when placeholder is removed"),
			FObserver::OnRemove<FTypedElementPropertyBagPlaceholderTag>().SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn)
			{
				if (const UObject* Placeholder = ObjectColumn.Object.GetEvenIfUnreachable())
				{
					EntitySyncQueriesLocals::MarkOwningEntityIDOStatusDirty(Context, Placeholder);
				}
			})
		.Compile());

	// Placeholder references on a component can appear or disappear through details panel edits and their undo/redo.
	DataStorage.RegisterQuery(
		Select(
			TEXT("Mark entity IDO status dirty on component sync"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row)
			{
				if (!UE::IsInstanceDataObjectSupportEnabled())
				{
					return;
				}

				const RowHandle EntityRow = Context.GetParentRow(Row);
				if (Context.IsRowAvailable(EntityRow))
				{
					Context.AddColumns<FEntityIDOStatusDirtyTag>(EntityRow);
				}
			})
		.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
		.Where()
			.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Update entity IDO status on dirty entity"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& ObjectColumn)
			{
				Context.RemoveColumns<FEntityIDOStatusDirtyTag>(Row);

				if (!UE::IsInstanceDataObjectSupportEnabled())
				{
					return;
				}

				if (verse::entity* Entity = Cast<verse::entity>(ObjectColumn.Object))
				{
					EntitySyncQueriesLocals::UpdateIDOStatus(Context, Row, Entity);
				}
			})
		.Where()
			.All<FEntityTag, FEntityIDOStatusDirtyTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncEditorVisibility(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;
	using namespace EntitySyncQueriesLocals;

	//////////////////////////////////////////////////////////////////////////
	// Column -> Entity
	
	struct FSetComponentVisibilityCommand
	{
		void operator()()
		{
			if (Storage.IsRowAvailable(EntityRow))
			{
				FHierarchyHandle HierarchyHandle = Storage.FindHierarchyByName(HierarchyName);
					
				if (Storage.IsValidHierarchyHandle(HierarchyHandle))
				{
					// Grab all component children and sync the visibility column to their rows
					FRowHandleArray ComponentRows;
					Storage.IterateChildren(HierarchyHandle, EntityRow, 
					[this, &ComponentRows](const ICoreProvider& Context, const RowHandle Child)
						{
							if (Context.HasColumns<FEntityComponentTag>(Child))
							{
								ComponentRows.Add(Child);
							}
							return true; // continue iterating
						});
						
					// There is no way to batch add and initialize in one shot so we have to do this part one by one
					for (RowHandle Row : ComponentRows.GetRows())
					{
						Storage.AddColumn(Row, FVisibleInEditorColumn{.bIsVisibleInEditor = bIsVisible});
					}
					// Add the sync tag so the component processors can update
					Storage.BatchAddRemoveColumns(ComponentRows.GetRows(), {FVisibilityChangedTag::StaticStruct()}, {});
				}
			}
		}
		
		bool bIsVisible;
		RowHandle EntityRow;
		FName HierarchyName;
		ICoreProvider& Storage;
	};
 
 
	// When the visibility is set on the entity row, propagate that to all child components to stomp their states so setting the visibility on an entity
	// acts as a shortcut for setting it on all owned components. This mirrors how actor -> actor and entity -> entity hierarchies behave with visibility
	DataStorage.RegisterQuery(
		Select(
			TEXT("Entity Visibility Column to Components"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncDataStorageToExternal)).SetExecutionMode(EExecutionMode::GameThread),
			[&DataStorage](IQueryContext& Context, RowHandle Row, FTypedElementUObjectColumn& Object, const FVisibleInEditorColumn& VisibilityColumn)
			{
					// There is currently no way to iterate children from within a process so we defer using a command
					Context.PushCommand(FSetComponentVisibilityCommand{
						.bIsVisible = VisibilityColumn.bIsVisibleInEditor, 
						.EntityRow = Row, 
						.HierarchyName = UTedsEditorHierarchyFactory::EditorObjectHierarchyName, 
						.Storage = DataStorage});
			})
		.Where()
			.All<FEntityTag, FVisibilityChangedTag>()
		.Compile());
	
 
	// When the visibility of a component row is changed regardless of directly or via parent stomp, push the new state to the object
	DataStorage.RegisterQuery(
		Select(
			TEXT("Component Visibility Column to Object"),
			FProcessor(EQueryTickPhase::PostPhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncDataStorageToExternal)).SetExecutionMode(EExecutionMode::GameThread),
			[&DataStorage](IQueryContext& Context, RowHandle Row, FTypedElementUObjectColumn& Object, const FVisibleInEditorColumn& VisibilityColumn)
			{
				if (component* Component = Cast<component>(Object.Object))
				{
					TWeakObjectPtr<component> WeakComponent = Component;
					Context.PushCommand([WeakComponent, bHidden = !VisibilityColumn.bIsVisibleInEditor]()
					{
						TStrongObjectPtr<component> ComponentPinned = WeakComponent.Pin();
						if (ComponentPinned)
						{
							ComponentPinned->SetHiddenInEditor(bHidden);
						}
					});
				}
			})
		.Where()
			.All<FEntityComponentTag, FVisibilityChangedTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncOverlayColor(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;

	// Mirrors the actor overlay processors in TedsActorViewportProcessors.cpp.
	auto ApplyOverlayColor = [](const FTypedElementUObjectColumn& Object, FColor OverlayColor)
	{
		if (entity* Entity = Cast<entity>(Object.Object))
		{
			// Owned entities saved in the entity's package share its color; the others have rows of their own.
			const UPackage* Package = Entity->GetPackage();
			FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [Package, OverlayColor](TNotNull<entity*> SubEntity)
			{
				if (SubEntity->GetPackage() == Package)
				{
					FForEachEntityComponentHelper::ForEachComponent(SubEntity, [OverlayColor](component* Component)
					{
						mesh_component* MeshComponent = Cast<mesh_component>(Component);
						if (FMeshEntityComponentBaseImpl* Impl = MeshComponent ? MeshComponent->GetImplementationAs<FMeshEntityComponentBaseImpl>() : nullptr)
						{
							Impl->SetOverlayColor(OverlayColor);
						}
						return true;
					});
				}
				return true;
			});
			GEditor->RedrawLevelEditingViewports();
		}
	};

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync viewport overlay color column to entity"),
			FObserver::OnAdd<FTypedElementViewportOverlayColorColumn>()
				.SetExecutionMode(EExecutionMode::GameThread),
			[ApplyOverlayColor](const FTypedElementUObjectColumn& Object, const FTypedElementViewportOverlayColorColumn& ViewportColor)
			{
				ApplyOverlayColor(Object, ViewportColor.OverlayColor);
			})
		.Where()
			.All<FEntityTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Refresh viewport overlay color column to entity"),
			FProcessor(EQueryTickPhase::PostPhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::Update))
				.SetExecutionMode(EExecutionMode::GameThread),
			[ApplyOverlayColor](const FTypedElementUObjectColumn& Object, const FTypedElementViewportOverlayColorColumn& ViewportColor)
			{
				ApplyOverlayColor(Object, ViewportColor.OverlayColor);
			})
		.Where()
			.All<FEntityTag, FTypedElementViewportOverlayColorDirtyFlag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Remove viewport overlay dirty flag from entity"),
			FProcessor(EQueryTickPhase::FrameEnd, DataStorage.GetQueryTickGroupName(EQueryTickGroups::Update))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row)
			{
				Context.RemoveColumns<FTypedElementViewportOverlayColorDirtyFlag>(Row);
			})
		.Where()
			.All<FEntityTag, FTypedElementViewportOverlayColorDirtyFlag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Remove viewport overlay color column from entity"),
			FObserver::OnRemove<FTypedElementViewportOverlayColorColumn>()
				.SetExecutionMode(EExecutionMode::GameThread),
			[ApplyOverlayColor](const FTypedElementUObjectColumn& Object)
			{
				ApplyOverlayColor(Object, FColor(ForceInitToZero));
			})
		.Where()
			.All<FEntityTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncLevel(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;
	using namespace verse;
	using namespace EntitySyncQueriesLocals;

	DataStorage.RegisterQuery(
		Select(
			TEXT("Entity Level to New Column"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
			.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object)
			{
				if (const entity* Entity = Cast<entity>(Object.Object))
				{
					if (ULevel* EntityLevel = Entity->GetLevel())
					{
						Context.AddColumn(Row, FTypedElementLevelColumn{ .Level = EntityLevel });
					}
				}
			})
		.Where()
			.All<FEntityTag, FTypedElementSyncFromWorldTag>()
			.None<FTypedElementLevelColumn>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync Entity's Level to Column"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
			.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object, FTypedElementLevelColumn& LevelColumn)
			{
				if (const entity* Entity = Cast<entity>(Object.Object))
				{
					if (ULevel* EntityLevel = Entity->GetLevel())
					{
						LevelColumn.Level = EntityLevel;
						return;
					}
				}
				Context.RemoveColumns<FTypedElementLevelColumn>(Row);
			})
		.Where()
			.All<FEntityTag, FTypedElementSyncFromWorldTag>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Entity Component Level to New Column"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
			.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object)
			{
				if (const component* Component = Cast<component>(Object.Object))
				{
					if (const entity* Entity = Component->GetEntity())
					{
						if (ULevel* EntityLevel = Entity->GetLevel())
						{
							Context.AddColumn(Row, FTypedElementLevelColumn{ .Level = EntityLevel });
						}
					}
				}
			})
		.Where()
			.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
			.None<FTypedElementLevelColumn>()
		.Compile());

	DataStorage.RegisterQuery(
		Select(
			TEXT("Sync Entity Component's Level to Column"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
			.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object, FTypedElementLevelColumn& LevelColumn)
			{
				if (const component* Component = Cast<component>(Object.Object))
				{
					if (const entity* Entity = Component->GetEntity())
					{
						if (ULevel* EntityLevel = Entity->GetLevel())
						{
							LevelColumn.Level = EntityLevel;
							return;
						}
					}
				}
				Context.RemoveColumns<FTypedElementLevelColumn>(Row);
			})
		.Where()
			.All<FEntityComponentTag, FTypedElementSyncFromWorldTag>()
		.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncWorldColumn(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage::Queries;

	// Usually CDOs are not supposed to be part of any world. However, Entity CDOs are currently added and removed from worlds to be directly edited
	// by EntityPrefab editors. Thus, we specifically sync the World Column for these entities.
	
	DataStorage.RegisterQuery(
		Select(
			TEXT("Add world column to CDO Entity"),
			FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
				.SetExecutionMode(EExecutionMode::GameThread),
			[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object)
			{
				// Not all objects, in particular actors, are always correctly cleaned up, resulting in dangling
				// pointers in TEDS.
				if (UObject* ObjectInstance = Object.Object.Get())
				{
					if (UWorld* World = ObjectInstance->GetWorld())
					{
						Context.AddColumn(Row, FTypedElementWorldColumn{ .World = World });
					}
				}
			})
		.Where()
			.All<FTypedElementSyncFromWorldTag, FEntityTag, FTypedElementClassDefaultObjectTag>()
			.None<FTypedElementWorldColumn>()
		.Compile());

	DataStorage.RegisterQuery(
	Select(
		TEXT("Sync CDO Entity's world to column"),
		FProcessor(EQueryTickPhase::PostPhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
			.SetExecutionMode(EExecutionMode::GameThread),
		[](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object, FTypedElementWorldColumn& World)
		{
			// Not all objects, in particular actors, are always correctly cleaned up, resulting in dangling
			// pointers in TEDS.
			if (UObject* ObjectInstance = Object.Object.Get())
			{
				if (UWorld* UObjectWorld = ObjectInstance->GetWorld())
				{
					World.World = UObjectWorld;
					return;
				}
			}
			Context.RemoveColumns<FTypedElementWorldColumn>(Row);
		})
	.Where()
		.All<FTypedElementSyncFromWorldTag, FEntityTag, FTypedElementClassDefaultObjectTag>()
	.Compile());
}

void UEntitySyncQueries::SetupQueries_SyncComponentHierarchy(UE::Editor::DataStorage::ICoreProvider& DataStorage) const
{
	using namespace UE::Editor::DataStorage::Queries;

	// Needed to stitch back the hierarchy after a restore from the undo transaction buffer, which does
	// not allow components to go through the same lifetime cycle as when they are created or deserialized from disk
	DataStorage.RegisterQuery(
	Select(
		TEXT("Sync verse::component parent hierarchy"),
		FProcessor(EQueryTickPhase::PrePhysics, DataStorage.GetQueryTickGroupName(EQueryTickGroups::SyncExternalToDataStorage))
		// Forced to game thread for now since we capture this to duplicate the alert to the entity row, can be removed once alerts support hierarchies properly
		.SetExecutionMode(EExecutionMode::GameThread),
		[this](IQueryContext& Context, RowHandle Row, const FTypedElementUObjectColumn& Object)
		{
			// Not all objects, in particular actors, are always correctly cleaned up, resulting in dangling
			// pointers in TEDS.
			if (const UObject* ObjectInstance = Object.Object.Get())
			{
				const verse::component* Component = static_cast<const verse::component*>(ObjectInstance);
				if (Component->Entity.Get().IsInitialized())
				{
					const UObject* Owner = Component->Entity;
					RowHandle OwnerRow = Context.LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, FMapKeyView(Owner));
					bool bParentChanged = OwnerRow != Context.GetParentRow(Row);
					Context.SetParentRow(Row, OwnerRow);

					if (bParentChanged)
					{
						// Component alerts are currently manually propagated to entities, so for now we need to update them when the hierarchy changes
						EntitiesToUpdateAlerts.Add(OwnerRow);

						// Hide if the component's class is marked hidden or the parent is a simulation/level root entity
						if (EntitySyncQueriesLocals::ShouldHideComponentFromUI(Component))
						{
							Context.AddColumns<FHideRowFromUITag>(Row);
						}
						else
						{
							Context.RemoveColumns<FHideRowFromUITag>(Row);
						}
					}
				}
			}
		})
	.AccessesHierarchy(UTedsEditorHierarchyFactory::EditorObjectHierarchyName)
	.Where()
		.All<FTypedElementSyncFromWorldTag, FEntityComponentTag>()
	.Compile());
}

#undef LOCTEXT_NAMESPACE
