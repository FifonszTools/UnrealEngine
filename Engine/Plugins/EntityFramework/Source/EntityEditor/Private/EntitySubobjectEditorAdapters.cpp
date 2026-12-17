// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntitySubobjectEditorAdapters.h"

#include "ClassAccess/ClassAccessValidator.h"
#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "Component.h"
#include "Entity.h"
#include "EntityNameHelpers.h"
#include "EntityPrefab.h"
#include "EntityProxyActor.h"
#include "SubobjectData.h"
#include "SubobjectDataSubsystem.h"
#include "Columns/EntityIdentificationColumns.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "DataStorage/ScopedRowHandle.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "AccessSpecifier/VerseAccessPreview.h"
#include "AccessSpecifier/VerseAccessSpecifierWidgets.h"
#include "AccessSpecifier/VerseAccessUtil.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphSubobjectEditorUtil.h"
#include "SceneGraphUtil.h"
#include "Elements/Interfaces/TypedElementObjectInterface.h"
#include "StructUtils/StructView.h"
#include "EntityTypedElementInterfaces.h"
#include "Components/AssetComponentHelpers.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "IVerseAccessSpecifierProvider.h"
#include "LevelEntity.h"

#define LOCTEXT_NAMESPACE "EntitySubobjectEditorAdapters"

namespace EntitySubobjectEditorAdapterLocals
{
	bool IsSceneGraphData(const FSubobjectDataHandle& Context);
	bool IsSceneGraphData(const TInstancedStruct<FSubobjectDataSubsystemContextDataBase>& ContextData);
	
	bool IsSceneGraphData(const FSubobjectDataHandle& Context)
	{
		using namespace UE::Editor::DataStorage;

		if (!Context.IsValid())
		{
			return false;
		}

		return IsSceneGraphData(Context.GetData()->GetContextData());
	}
	
	bool IsSceneGraphData(const TInstancedStruct<FSubobjectDataSubsystemContextDataBase>& ContextData)
	{
		using namespace UE::Editor::DataStorage;

		const auto* AsTedsRow = ContextData.GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
		const auto* AsSingleUObject = ContextData.GetPtr<FSubobjectDataSubsystemContextData_SingleUObjectContextObject>();

		
		if (AsTedsRow != nullptr)
		{
			const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
			if (!DataStorage)
			{
				return false;
			}
			
			return UE::SceneGraphEditorUtil::RepresentsSceneGraphItem(*DataStorage, *AsTedsRow);
		}
		
		if (AsSingleUObject != nullptr)
		{
			if (UObject* Object = AsSingleUObject->Object.Get())
			{
				return Object->IsA<verse::entity>() || Object->IsA<verse::component>();
			}
		}
	
		return false;
	}

	verse::entity* GetEntity(const TTypedElement<ITypedElementObjectInterface>& InObjectElement)
	{
		if (verse::entity* Entity = InObjectElement.GetObjectAs<verse::entity>())
		{
			return Entity;
		}

		if (AEntityProxyActor* ProxyActor = InObjectElement.GetObjectAs<AEntityProxyActor>())
		{
			return ProxyActor->GetEntity();
		}

		return nullptr;
	}

	verse::component* GetEntityComponent(const TTypedElement<ITypedElementObjectInterface>& InObjectElement)
	{
		if (verse::component* Component = InObjectElement.GetObjectAs<verse::component>())
		{
			return Component;
		}

		if (UEntityProxyActorComponent* const ProxyComponent = InObjectElement.GetObjectAs<UEntityProxyActorComponent>())
		{
			return ProxyComponent->GetEntityComponent();
		}

		return nullptr;
	}

	FString GetClassDisplayName(const UClass* Class)
	{
		if (!Class)
		{
			return TEXT("<Error>");
		}

		if (const UVerseClass* VerseClass = Cast<const UVerseClass>(Class))
		{
			FString DisplayName = UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(VerseClass)
				? FText::Format(
					LOCTEXT("PlaceholderDisplayName", "(Missing Class) {0}"),
					FText::FromString(VerseClass->GetName()))
					.ToString()
				: VerseClass->GetDisplayNameText().ToString();

			// The display name should be the unmangled class name.
			return DisplayName;
		}

		FString Name = UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Class)
			? FText::Format(
				LOCTEXT("PlaceholderName", "(Missing Class) {0}"),
				FText::FromString(Class->GetName()))
				.ToString()
			: Class->GetName();
		if (!Class->HasAnyClassFlags(CLASS_Native))
		{
			Name.RemoveFromEnd(TEXT("_C"));
			Name.RemoveFromStart(TEXT("SKEL_"));
		}
		return Name;
	}

}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_GatherSubobjectData(const UE::Editor::FSubobjectEditorContext& Context) const
{
	using namespace EntitySubobjectEditorAdapterLocals;
	using namespace UE::Editor::DataStorage;
	if (AreEditorDataStorageFeaturesEnabled())
	{
		int32 SelectedEntitiesAndComponentsCount = 0;
		int32 TotalCount = 0;

		bool bAnyComponent = false;
		bool bAllComponents = true;
		bool bComponentsHaveSameType = true;

		if (auto SelectionSet = Context.SelectionSet.Get())
		{
			TSubclassOf<verse::component> CommonComponentKeyClass = nullptr;

			SelectionSet->ForEachSelectedElement<ITypedElementObjectInterface>([this, &SelectedEntitiesAndComponentsCount, &TotalCount, &bAnyComponent, &bAllComponents, &CommonComponentKeyClass, &bComponentsHaveSameType](const TTypedElement<ITypedElementObjectInterface>& InObjectElement)->bool
			{
				++TotalCount;

				if (const verse::entity* const Entity = GetEntity(InObjectElement))
				{
					++SelectedEntitiesAndComponentsCount;
					bAllComponents = false;
				}
				else if (const verse::component* const Component = GetEntityComponent(InObjectElement))
				{
					++SelectedEntitiesAndComponentsCount;
					bAnyComponent = true;

					if (!CommonComponentKeyClass)
					{
						CommonComponentKeyClass = verse::component::GetComponentKeyType(Component->GetClass());
					}
					else if (CommonComponentKeyClass != verse::component::GetComponentKeyType(Component->GetClass()))
					{
						bComponentsHaveSameType = false;
					}
				}
				else
				{
					bAllComponents = false;
				}

				return true;
			});
		}
		
		if (TotalCount > 0 && SelectedEntitiesAndComponentsCount == TotalCount)
		{
			if (!bAnyComponent)		// all entities selected
			{
				return true;
			}

			if (bAllComponents && bComponentsHaveSameType)	// all components of the same type selected
			{
				return true;
			}
		}
		
		return false;
	}

	return false;
}

void FEntitySubobjectDataSubsystemAdapter::GatherSubobjectData(const UE::Editor::FSubobjectEditorContext& Context, TArray<FSubobjectDataHandle>& OutHandles, TFunctionRef<FSubobjectDataHandle()> CreateSubobjectData) const
{
	using namespace UE::EntityEditor;

	using namespace EntitySubobjectEditorAdapterLocals;
	using namespace UE::Editor::DataStorage;

	ICoreProvider* CoreProvider = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!ensure(CoreProvider))
	{
		return;
	}

	// Collate the entities and respective row handles
	// This function will create a row for the entities that is used for display purposes plus rows for each component
	struct FEntityData
	{
		// The base-most class of all elements in the Entities array
		UClass* BaseClass = nullptr;
		// References to individual Entities
		TArray<verse::entity*> Entities;
		// Row handles for each element in the Entities array
		TArray<RowHandle> RowHandles;
	} EntityData;

	if (auto SelectionSet = Context.SelectionSet.Get())
	{
		SelectionSet->ForEachSelectedElement<ITypedElementObjectInterface>([this, CoreProvider, &EntityData](const TTypedElement<ITypedElementObjectInterface>& InObjectElement)->bool
		{
			verse::entity* Entity = GetEntity(InObjectElement);

			if (!Entity)
			{
				if (verse::component* const Component = GetEntityComponent(InObjectElement))
				{
					Entity = Component->GetEntity();	// Get the parent entity
				}
			}

			if (!Entity)
			{
				return true;
			}

			RowHandle EntityRow = CoreProvider->LookupMappedRow(ICompatibilityProvider::ObjectMappingDomain, FMapKeyView(static_cast<UObject*>(Entity)));
			if (CoreProvider->IsRowAvailable(EntityRow))
			{
				EntityData.Entities.Add(Entity);
				EntityData.RowHandles.Add(EntityRow);
			}
			return true;
		});
	}

	if (EntityData.RowHandles.IsEmpty())
	{
		return;
	}
	

	// For each entity, go through the components.
	// The following buckets the components by their "Key Type"
	// In single selection, each bucket would only contain a single component and the type displayed would be the exact type.
	// In the case of multiselection and where the component types are not exactly the same, the type displayed would be their common Key Type
	struct FComponentBucket
	{
		// The delineation point in the class tree where components that are subclassed from this are
		// considered the same type to maintain the invariant "cardinality(Components) == Components.Num()"
		TSubclassOf<verse::component> ComponentKeyType;
		// This is the common base class for all components in the set
		// It is the type that a subobject entry would be displayed as
		UClass* BaseClass = nullptr;
		// The component instances themselves
		TArray<verse::component*> Components;
	};
	TArray<FComponentBucket> ComponentBuckets;
	for (verse::entity* Entity : EntityData.Entities)
	{
		// Find the common base class for all entities
		UClass* EntityClass = Entity->GetClass();
		if (EntityData.BaseClass == nullptr)
		{
			EntityData.BaseClass = Entity->GetClass();
		}
		else if (EntityClass != EntityData.BaseClass)
		{
			UClass* CommonBase = UClass::FindCommonBase(EntityClass, EntityData.BaseClass);
			if (CommonBase == nullptr)
			{
				UE_LOGF(LogSceneGraph, Error, "Could not find common base of [%ls] and [%ls]. Component tree cannot be created", *EntityClass->GetName(), *EntityData.BaseClass->GetName());
				return;
			}
			if (CommonBase != EntityData.BaseClass)
			{
				EntityData.BaseClass = CommonBase;
			}
		}

		// Fill out the component buckets for this entity
		bool bErrorWithComponent = false;
		FForEachEntityComponentHelper::ForEachComponent(Entity, [&ComponentBuckets, &bErrorWithComponent](TNotNull<verse::component*> Component)
		{
			TSubclassOf<verse::component> ComponentKeyType = verse::component::GetComponentKeyType(Component->GetClass());
			FComponentBucket* ComponentBucket = ComponentBuckets.FindByPredicate([&ComponentKeyType](FComponentBucket& Bucket)
			{
				return Bucket.ComponentKeyType == ComponentKeyType;
			});
			if (!ComponentBucket)
			{
				ComponentBuckets.Emplace(FComponentBucket
					{
						.ComponentKeyType = ComponentKeyType
					});
				ComponentBucket = &ComponentBuckets.Last();
			}
			ComponentBucket->Components.Add(Component);

			// Find the common base class for all components
			UClass* ComponentClass = Component->GetClass();
			if (ComponentBucket->BaseClass == nullptr)
			{
				ComponentBucket->BaseClass = Component->GetClass();
			}
			else if (ComponentClass != ComponentBucket->BaseClass)
			{
				UClass* CommonBase = UClass::FindCommonBase(ComponentClass, ComponentBucket->BaseClass);
				if (CommonBase == nullptr)
				{
					UE_LOGF(
						LogSceneGraph,
						Error,
						"Could not find common base of [%ls] and [%ls]. Component tree cannot be created",
						*ComponentClass->GetName(),
						*ComponentBucket->BaseClass->GetName());
					bErrorWithComponent = true;
					return false;
				}
				if (CommonBase != ComponentBucket->BaseClass)
				{
					ComponentBucket->BaseClass = CommonBase;
				}
			}
			return true;
		});
		if (bErrorWithComponent)
		{
			return;
		}
	}

	// Create a temporary array to store these.  Once we've created them all, pass to OutHandles.
	// If we fail halfway through, then don't return any handles to avoid partial data
	TArray<FSubobjectDataHandle> SubobjectDataHandles;
	SubobjectDataHandles.Reserve(1 + ComponentBuckets.Num()); // Entity + Components

	using namespace UE::EntityEditor::AccessSpecifier;

	const FTedsRowHandle EditingScopeRow = Scope::GetCurrentScope();
	const TValueOrError<FVerseAccessPreviewColumn, UE::UnifiedError::FError> PublishedAccessPreview =
		GetAccessPreview(*CoreProvider, EditingScopeRow);
	const FVerseAccessPreviewColumn AccessPreview = PublishedAccessPreview.HasValue()
		? PublishedAccessPreview.GetValue()
		: FVerseAccessPreviewColumn();

	// Create a Row for all entities
	{
		TableHandle TableHandle = FSubobjectDataSubsystemContextData_TedsRow::GetSubobjectItemTable(*CoreProvider);
		RowHandle EntityEntryRow = CoreProvider->AddRow(TableHandle);

		CoreProvider->AddColumn<FSceneGraphSubobjectEntity>(EntityEntryRow);

		// Only the type rolls up to a readable class; names are the entities' own labels.
		const UClass* CommonReadableClass = FindCommonReadableClass(*CoreProvider, EditingScopeRow, EntityData.RowHandles, AccessPreview);
		CoreProvider->AddColumn(EntityEntryRow,
			FSceneGraphSubobjectRepresentedClass
			{
				.RepresentedClass = EntityData.BaseClass,
				.DisplayedClass = CommonReadableClass != EntityData.BaseClass ? CommonReadableClass : nullptr
			});

		CoreProvider->AddColumn(EntityEntryRow,
			FSceneGraphSubobjectNumRepresentedClassInstances
			{
				.NumInstances = EntityData.Entities.Num()
			});

		// TODO: Add this to the table
		CoreProvider->AddColumn<FSubobjectDataSubsystemRowReferenceCollection>(EntityEntryRow);
		FSubobjectDataSubsystemRowReferenceCollection* EntityCollection = CoreProvider->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(EntityEntryRow);
		
		EntityCollection->Rows.Reserve(EntityData.RowHandles.Num());
		// The first entity the previewed path can't see says why the entry is marked
		TOptional<FVerseAccessDecision> EntityMark;
		for (auto RowHandle : EntityData.RowHandles)
		{
			EntityCollection->Rows.Add(FTedsRowHandle(RowHandle));
			if (!EntityMark.IsSet())
			{
				FVerseAccessDecision Decision = GetAccessPreviewDecision(*CoreProvider, EditingScopeRow, RowHandle, AccessPreview);
				if (!Decision.bAllowed)
				{
					EntityMark = MoveTemp(Decision);
				}
			}
		}
		if (EntityMark.IsSet() && AccessPreview.Visualization == EVerseAccessPreviewVisualization::Mark)
		{
			SetAccessPreviewMark(*CoreProvider, EntityEntryRow, EntityMark.GetValue(), AccessPreview.Mode);
		}

		FSubobjectDataHandle EntitiesSubobjectHandle = CreateSubobjectData();
		FSubobjectDataSubsystemContextData_TedsRow ContextDataAdapter_OnStack(EntityEntryRow);
		TConstStructView<FSubobjectDataSubsystemContextDataBase> StructView(ContextDataAdapter_OnStack);
		TInstancedStruct<FSubobjectDataSubsystemContextDataBase> ContextDataAdapter(StructView);

		FSubobjectDataHandle EmptyRootHandle;
		EntitiesSubobjectHandle.GetData()->Initialize(MoveTemp(ContextDataAdapter), EmptyRootHandle);

		SubobjectDataHandles.Add(EntitiesSubobjectHandle);
		
	}

	// Create child rows for all the components
	{
		enum EComponentSetMode
		{
			Intersection,
			Union
		};
		constexpr EComponentSetMode ComponentSetMode = EComponentSetMode::Intersection;
		for (const FComponentBucket& ComponentBucket : ComponentBuckets)
		{
			if (ComponentSetMode == EComponentSetMode::Intersection)
			{
				// We only will produce an entry if the component is present in every entity
				if (ComponentBucket.Components.Num() != EntityData.Entities.Num())
				{
					continue;
				}
			}

			// Per-field access check. Look up each component's TEDS row and walk VerseFieldValueOf to
			// its owning Field row; if any selected entity's field is not readable from the editing
			// scope, drop the whole bucket (strict policy -- never leak that the field exists).
			TArray<RowHandle, TInlineAllocator<8>> BucketComponentRows;
			BucketComponentRows.Reserve(ComponentBucket.Components.Num());
			bool bAllAccessible = true;
			TOptional<FVerseAccessDecision> ComponentMark;
			for (verse::component* Component : ComponentBucket.Components)
			{
				const RowHandle ComponentRow = CoreProvider->LookupMappedRow(
					ICompatibilityProvider::ObjectMappingDomain,
					UE::Editor::DataStorage::FMapKey(Component));
				BucketComponentRows.Add(ComponentRow);

				// Reach, not just read: the rows above the component have to be visible too. Components are shown as their own class, so only their
				// field has to be readable; Supertype accepts a field whose class isn't.
				if (!CanReachValueFieldFromScope(*CoreProvider, EditingScopeRow, ComponentRow, EVisibleAs::Supertype).bAllowed)
				{
					bAllAccessible = false;
					break;
				}
				// The previewed path also has to reach the component, or it is hidden or marked
				FVerseAccessDecision PreviewDecision = GetAccessPreviewDecision(*CoreProvider, EditingScopeRow, ComponentRow, AccessPreview);
				if (!PreviewDecision.bAllowed)
				{
					if (AccessPreview.Visualization == EVerseAccessPreviewVisualization::Preview)
					{
						bAllAccessible = false;
						break;
					}
					if (!ComponentMark.IsSet())
					{
						ComponentMark = MoveTemp(PreviewDecision);
					}
				}
			}
			if (!bAllAccessible)
			{
				continue;
			}

			RowHandle ComponentEntryRow = CoreProvider->AddRow(FSubobjectDataSubsystemContextData_TedsRow::GetSubobjectItemTable(*CoreProvider));

			CoreProvider->AddColumn<FSceneGraphSubobjectComponent>(ComponentEntryRow);
			if (ComponentMark.IsSet())
			{
				SetAccessPreviewMark(*CoreProvider, ComponentEntryRow, ComponentMark.GetValue(), AccessPreview.Mode);
			}
			CoreProvider->AddColumn(ComponentEntryRow,
				FSceneGraphSubobjectRepresentedClass
				{
					.RepresentedClass = ComponentBucket.BaseClass
				});

			if (FSubobjectDataSubsystemRowReferenceCollection* ComponentCollection = CoreProvider->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(ComponentEntryRow))
			{
				ComponentCollection->Rows.SetNumUninitialized(BucketComponentRows.Num());
				for (int32 Index = 0; Index < BucketComponentRows.Num(); Index++)
				{
					ComponentCollection->Rows[Index] = FTedsRowHandle(BucketComponentRows[Index]);
				}
			}
			
			
			FSubobjectDataHandle ComponentsSubobjectHandle = CreateSubobjectData();
			FSubobjectDataSubsystemContextData_TedsRow ContextDataAdapter_OnStack(ComponentEntryRow);
			TConstStructView<FSubobjectDataSubsystemContextDataBase> StructView(ContextDataAdapter_OnStack);
			TInstancedStruct<FSubobjectDataSubsystemContextDataBase> ContextDataAdapter(StructView);

			FSubobjectDataHandle& EntitiesSubobjectHandle = SubobjectDataHandles[0];
			ComponentsSubobjectHandle.GetData()->Initialize(MoveTemp(ContextDataAdapter), EntitiesSubobjectHandle);
			SubobjectDataHandles.Add(ComponentsSubobjectHandle);
		}
	}

	// Create display rows for removed-components on instanced prefab entities.
	// Only shows a row for a component class removed from ALL selected entities to support multi-selection
	{
		FHierarchyHandle HierarchyHandle = CoreProvider->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
		if (CoreProvider->IsValidHierarchyHandle(HierarchyHandle))
		{
			TSet<RowHandle> UniqueEntityRows;
			UniqueEntityRows.Append(EntityData.RowHandles);

			// Collect entity rows per removed component class across all selected entities
			TMap<UClass*, TSet<RowHandle>> RemovedClassToEntityRows;
			for (RowHandle EntityRow : UniqueEntityRows)
			{
				CoreProvider->IterateChildren(HierarchyHandle, EntityRow,
					[EntityRow, &RemovedClassToEntityRows](const ICoreProvider& Context, RowHandle ComponentRow) -> bool
					{
						const FPrefabRemovedComponentColumn* ClassCol = Context.GetColumn<FPrefabRemovedComponentColumn>(ComponentRow);
						if (ClassCol && ClassCol->RemovedComponentClass.IsValid())
						{
							RemovedClassToEntityRows.FindOrAdd(ClassCol->RemovedComponentClass.Get()).Add(EntityRow);
						}
						return true;
					});
			}

			// Create a display row for each class removed from all selected entities
			const int32 EntityCount = UniqueEntityRows.Num();
			for (TPair<UClass*, TSet<RowHandle>>& Pair : RemovedClassToEntityRows)
			{
				if (Pair.Value.Num() < EntityCount)
				{
					continue;
				}

				// Resolve against one of the owning entity rows so a prefab being edited in place resolves to its own scope, not the level's
				const RowHandle QueryRow = Pair.Value.IsEmpty() ? InvalidRowHandle : *Pair.Value.CreateConstIterator();
				const FClassAccessValidator Validator = FClassAccessValidator::ForEditingScope(Scope::GetCurrentScope(), QueryRow);
				const TValueOrError<FClassAccessDecision, UE::UnifiedError::FError> ReadAccess = Validator.GetClassAccess(Pair.Key, EClassAccessVerb::Read);
				if (ReadAccess.HasError() || !ReadAccess.GetValue().IsAllowed())
				{
					continue;
				}

				RowHandle DisplayRow = CoreProvider->AddRow(FSubobjectDataSubsystemContextData_TedsRow::GetSubobjectItemTable(*CoreProvider));
				CoreProvider->AddColumns<FSceneGraphSubobjectComponent>(DisplayRow);
				CoreProvider->AddColumn(DisplayRow, FPrefabRemovedComponentColumn{.RemovedComponentClass = Pair.Key});
				CoreProvider->AddColumn(DisplayRow, FSceneGraphSubobjectRepresentedClass{.RepresentedClass = Pair.Key});
				CoreProvider->AddColumn(DisplayRow, FSceneGraphSubobjectNumRepresentedClassInstances{.NumInstances = 0});

				// Store the owning entity rows so the restore action can operate on all selected entities
				CoreProvider->AddColumn<FSubobjectDataSubsystemRowReferenceCollection>(DisplayRow);
				FSubobjectDataSubsystemRowReferenceCollection* EntityCollection = CoreProvider->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(DisplayRow);
				for (RowHandle EntityRow : Pair.Value)
				{
					EntityCollection->Rows.Add(FTedsRowHandle(EntityRow));
				}

				FSubobjectDataHandle RemovedComponentSubobjectHandle = CreateSubobjectData();
				FSubobjectDataSubsystemContextData_TedsRow ContextDataAdapter_OnStack(DisplayRow);
				TConstStructView<FSubobjectDataSubsystemContextDataBase> StructView(ContextDataAdapter_OnStack);
				TInstancedStruct<FSubobjectDataSubsystemContextDataBase> ContextDataAdapter(StructView);
				RemovedComponentSubobjectHandle.GetData()->Initialize(MoveTemp(ContextDataAdapter), SubobjectDataHandles[0]);
				SubobjectDataHandles.Add(RemovedComponentSubobjectHandle);
			}
		}
	}

	OutHandles = MoveTemp(SubobjectDataHandles);
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_FindSceneRootForSubobject(const FSubobjectDataHandle& InHandle) const
{
	return EntitySubobjectEditorAdapterLocals::IsSceneGraphData(InHandle);
}

FSubobjectDataHandle FEntitySubobjectDataSubsystemAdapter::FindSceneRootForSubobject(const FSubobjectDataHandle& InHandle) const
{
	const auto* AsTedsRow = InHandle.GetData()->GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	const auto* AsSingleUObject = InHandle.GetData()->GetContextData().GetPtr<FSubobjectDataSubsystemContextData_SingleUObjectContextObject>();
	
	if (AsTedsRow != nullptr)
	{
		using namespace UE::Editor::DataStorage;
		const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!DataStorage)
		{
			return FSubobjectDataHandle();
		}
		if (UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*DataStorage, *AsTedsRow))
		{
			return InHandle;
		}
		else if (UE::SceneGraphEditorUtil::RepresentsSceneGraphComponent(*DataStorage, *AsTedsRow))
		{
			return InHandle.GetData()->GetParentHandle();
		}
	}
	else if (AsSingleUObject != nullptr)
	{
		if (const UObject* Object = AsSingleUObject->Object.Get())
		{
			if (const verse::entity* Entity = Cast<verse::entity>(Object))
			{
				return InHandle;
			}
			else if (const verse::component* Component = Cast<verse::component>(Object))
			{
				return InHandle.GetData()->GetParentHandle();
			}
		}
	}

	return FSubobjectDataHandle();
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_DeleteSubobjects(
	const FSubobjectDataHandle& ContextHandle,
	const TArray<FSubobjectDataHandle>& SubobjectsToDelete,
	UBlueprint* BPContext,
	bool bForce) const
{
	if (SubobjectsToDelete.IsEmpty())
	{
		return false;
	}
	
	const bool ContextIsSceneGraph = EntitySubobjectEditorAdapterLocals::IsSceneGraphData(ContextHandle);
	if (!ContextIsSceneGraph)
	{
		return false;
	}
	
	for (const FSubobjectDataHandle& Handle : SubobjectsToDelete)
	{
		if (!EntitySubobjectEditorAdapterLocals::IsSceneGraphData(Handle))
		{
			return false;
		}
	}
	return true;
}

int32 FEntitySubobjectDataSubsystemAdapter::DeleteSubobjects(
	const FSubobjectDataHandle& ContextHandle,
	const TArray<FSubobjectDataHandle>& SubobjectsToDelete) const
{
	const FSubobjectDataSubsystemContextData_TedsRow* RootTedsRowContextData =
		ContextHandle.GetData()->GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();

	if (!ensureMsgf(RootTedsRowContextData != nullptr, TEXT("CanIntercept_DeleteSubobjects should have detected this")))
	{
		return 0;
	}
	
	using namespace UE::Editor::DataStorage;
	
	const ICoreProvider* CoreProvider = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!ensure(CoreProvider))
	{
		return 0;
	}

	int32 NumEntities = 0;

	if (const FSubobjectDataSubsystemRowReferenceCollection* Collection = CoreProvider->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(RootTedsRowContextData->GetRow()))
	{
		for (UE::Editor::DataStorage::RowHandle Row : Collection->Rows)
		{
			const FTypedElementUObjectColumn* EntityObjectColumn = CoreProvider->GetColumn<FTypedElementUObjectColumn>(Row);
			if (EntityObjectColumn && CoreProvider->HasColumns<FEntityTag>(Row))
			{
				verse::entity* Entity = static_cast<verse::entity*>(EntityObjectColumn->Object.Get());
				Entity->Modify();
				++NumEntities;
			}
		}
	}
	
	
	int32 DeletedComponents = 0;
	for (int32 SubobjectsToDeleteIndex = 0; SubobjectsToDeleteIndex < SubobjectsToDelete.Num(); ++SubobjectsToDeleteIndex)
	{
		if (!SubobjectsToDelete[SubobjectsToDeleteIndex].IsValid())
		{
			continue;
		}

		const FSubobjectDataSubsystemContextData_TedsRow* AsTedsRowComponentContextData = SubobjectsToDelete[SubobjectsToDeleteIndex].GetData()->GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
		if (!ensureMsgf(AsTedsRowComponentContextData, TEXT("CanIntercept_DeleteSubobjects should have detected a subobject data with no TedsRow")))
		{
			continue;
		}

		// Skip rows representing removed prefab components as there is no live component to destroy
		if (CoreProvider->HasColumns<FPrefabRemovedComponentColumn>(AsTedsRowComponentContextData->GetRow()))
		{
			continue;
		}

		for (RowHandle ComponentRow : UE::SceneGraphEditorUtil::GetRepresentedItems(*CoreProvider, *AsTedsRowComponentContextData))
		{
			const FTypedElementUObjectColumn* ComponentObjectColumn = CoreProvider->GetColumn<FTypedElementUObjectColumn>(ComponentRow);
			if (ComponentObjectColumn && CoreProvider->HasColumns<FEntityComponentTag>(ComponentRow))
			{
				verse::component* Component = static_cast<verse::component*>(ComponentObjectColumn->Object.Get());
				UE::SceneGraphAPI::DestroyComponent(Component->GetEntityChecked(), Component);
				++DeletedComponents;
			}
		}
	}

	return DeletedComponents;
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_CanCopySubobjects(const TArray<FSubobjectDataHandle>& Handles) const
{
	if (Handles.IsEmpty())
	{
		return false;
	}
	
	for (const FSubobjectDataHandle& Handle : Handles)
	{
		if (!EntitySubobjectEditorAdapterLocals::IsSceneGraphData(Handle))
		{
			return false;
		}
	}
	return true;
}

bool FEntitySubobjectDataSubsystemAdapter::CanCopySubobjects(const TArray<FSubobjectDataHandle>& Handles) const
{
	// Copy not implemented for verse components in the component tree
	return false;
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_CopySubobjects(const TArray<FSubobjectDataHandle>& Handles, UBlueprint* BpContext) const
{
	return CanIntercept_CanCopySubobjects(Handles);
}

void FEntitySubobjectDataSubsystemAdapter::CopySubobjects(const TArray<FSubobjectDataHandle>& Handles, UBlueprint* BpContext) const
{
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_CanPasteSubobjects(
	const FSubobjectDataHandle& RootHandle,
	UBlueprint* BPContext) const
{
	return EntitySubobjectEditorAdapterLocals::IsSceneGraphData(RootHandle);
}

bool FEntitySubobjectDataSubsystemAdapter::CanPasteSubobjects(
	const FSubobjectDataHandle& RootHandle,
	UBlueprint* Blueprint) const
{
	// Paste not implemented for verse components
	// Future - would be best to check clipboard for instantiable components on the root and only allow if the operation is expected to produce
	// and effect.
	return false;
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_PasteSubobjects(const FSubobjectDataHandle& RootHandle,
	const TArray<FSubobjectDataHandle>& NewParentHandles, UBlueprint* BPContext) const
{
	// Paste not implemented for verse components
	// Future - would be best to check clipboard for instantiable components on the root and only allow if the operation is expected to produce
	// and effect.
	return EntitySubobjectEditorAdapterLocals::IsSceneGraphData(RootHandle);
}

void FEntitySubobjectDataSubsystemAdapter::PasteSubobjects(const FSubobjectDataHandle& RootHandle,
	const TArray<FSubobjectDataHandle>& NewParentHandles, UBlueprint* Blueprint, TArray<FSubobjectDataHandle>& OutPastedHandles) const
{
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_CanDuplicateSubobjects(
	const FSubobjectDataHandle& Context,
	const TArray<FSubobjectDataHandle>& SubobjectsToDup) const
{
	// Intercept this only if we are dealing with scene graph contexts
	// Duplication will be disabled by the implementation since entities can only have unique components
	if (!EntitySubobjectEditorAdapterLocals::IsSceneGraphData(Context))
	{
		return false;
	}
	
	for (const FSubobjectDataHandle& Handle : SubobjectsToDup)
	{
		if (!EntitySubobjectEditorAdapterLocals::IsSceneGraphData(Handle))
		{
			return false;
		}
	}
	return true;
}

bool FEntitySubobjectDataSubsystemAdapter::CanDuplicateSubobjects(const FSubobjectDataHandle& Context,
	const TArray<FSubobjectDataHandle>& SubobjectsToDup) const
{
	// Disable duplication
	return false;
}

bool FEntitySubobjectDataSubsystemAdapter::CanIntercept_DuplicateSubobjects(const FSubobjectDataHandle& Context,
	const TArray<FSubobjectDataHandle>& SubobjectsToDup, UBlueprint* BpContext) const
{
	return CanIntercept_CanDuplicateSubobjects(Context, SubobjectsToDup);
}

void FEntitySubobjectDataSubsystemAdapter::DuplicateSubobjects(const FSubobjectDataHandle& Context,
	const TArray<FSubobjectDataHandle>& SubobjectsToDup, UBlueprint* BpContext, TArray<FSubobjectDataHandle>& OutNewSubobjects) const
{
}

FString FEntitySubobjectDataAdapter::GetDisplayString(const FSubobjectData& Data, bool bShowNativeComponentNames) const
{
	const FSubobjectDataSubsystemContextData_TedsRow* RowData = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	if (!RowData)
	{
		return TEXT("<Error>");
	}

	UE::Editor::DataStorage::RowHandle Row = RowData->GetRow();
	if (Row != UE::Editor::DataStorage::InvalidRowHandle)
	{
		using namespace UE::Editor::DataStorage;
		
		const ICoreProvider* CoreProvider = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!ensure(CoreProvider))
		{
			return TEXT("<Error>");
		}

		if (!CoreProvider->IsRowAvailable(Row))
		{
			return TEXT("<Destroyed>");
		}

		if (UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*CoreProvider, *RowData))
		{
			// The class is shown by GetSecondaryDisplayText
			const TArray<RowHandle, TInlineAllocator<1>> EntityRows = UE::SceneGraphEditorUtil::GetRepresentedItems(*CoreProvider, *RowData);
			if (EntityRows.Num() > 1)
			{
				return FText::Format(LOCTEXT("MultipleEntitiesDisplayName", "{0} entities"), EntityRows.Num()).ToString();
			}

			if (EntityRows.Num() == 1 && CoreProvider->IsRowAvailable(EntityRows[0]))
			{
				if (const verse::level_entity* LevelEntity = Cast<verse::level_entity>(UE::SceneGraphEditorUtil::GetEntityFromTEDSRowHandle(CoreProvider, EntityRows[0])))
				{
					return UE::SceneGraphEditorUtil::GetLevelEntityDisplayNameText(LevelEntity).ToString();
				}

				if (const FTypedElementLabelColumn* LabelColumn = CoreProvider->GetColumn<FTypedElementLabelColumn>(EntityRows[0]))
				{
					return UE::EntityNameHelpers::GetEntityNameWithoutGuid(FName(*LabelColumn->Label)).ToString();
				}
			}
			// Entity rows always have a label column, so this only falls through if the entity was destroyed,
			// or isn't labeled yet, before the tree refreshed. The class then briefly shows twice, which isn't worth handling.
		}

		return EntitySubobjectEditorAdapterLocals::GetClassDisplayName(UE::SceneGraphEditorUtil::GetDisplayedClass(*CoreProvider, *RowData));
	}
	return TEXT("<Error>");
}

bool FEntitySubobjectDataAdapter::IsComponent(const FSubobjectData& Data) const
{
	if (const FSubobjectDataSubsystemContextData_TedsRow* TedsRow = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>())
	{
		using namespace UE::Editor::DataStorage;
		ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!DataStorage)
		{
			return false;
		}
		return UE::SceneGraphEditorUtil::RepresentsSceneGraphComponent(*DataStorage, *TedsRow);
	}
	return Super::IsComponent(Data);
}

bool FEntitySubobjectDataAdapter::IsRootActor(const FSubobjectData& Data) const
{
	if (const FSubobjectDataSubsystemContextData_TedsRow* TedsRow = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>())
	{
		using namespace UE::Editor::DataStorage;
		ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!DataStorage)
		{
			return false;
		}
		return UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*DataStorage, *TedsRow);
	}
	return Super::IsRootActor(Data);
}

bool FEntitySubobjectDataAdapter::CanEdit(const FSubobjectData& Data) const
{
	return true;
}

bool FEntitySubobjectDataAdapter::CanDelete(const FSubobjectData& Data) const
{
	if (UE::SceneGraphEditorUtil::IsRemovedComponentRow(Data))
	{
		return false;
	}
	return true;
}

bool FEntitySubobjectDataAdapter::CanDuplicate(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::CanCopy(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::CanReparent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::CanRename(const FSubobjectData& Data) const
{
	return false;
}

const UObject* FEntitySubobjectDataAdapter::GetObject(const FSubobjectData& Data, bool bEventIfPendingKill) const
{
	return nullptr;
}

const UObject* FEntitySubobjectDataAdapter::GetObjectForBlueprint(const FSubobjectData& Data, UBlueprint* Blueprint) const
{
	return nullptr;
}

const UActorComponent* FEntitySubobjectDataAdapter::GetComponentTemplate(const FSubobjectData& Data, bool bEvenIfPendingKill) const
{
	return nullptr;
}

const UActorComponent* FEntitySubobjectDataAdapter::FindComponentInstanceInActor(const FSubobjectData& Data, const AActor* InActor) const
{
	return nullptr;
}

UActorComponent* FEntitySubobjectDataAdapter::FindMutableComponentInstanceInActor(const FSubobjectData& Data, const AActor* InActor) const
{
	return nullptr;
}

UBlueprint* FEntitySubobjectDataAdapter::GetBlueprint(const FSubobjectData& Data) const
{
	return nullptr;
}

UBlueprint* FEntitySubobjectDataAdapter::GetBlueprintBeingEdited(const FSubobjectData& Data) const
{
	return nullptr;
}

bool FEntitySubobjectDataAdapter::IsInstancedComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsInstancedActor(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsNativeComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsBlueprintInheritedComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsInheritedComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsSceneComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsRootComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsDefaultSceneRoot(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::SceneRootHasDefaultName(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsChildActor(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsChildActorSubtreeObject(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsActor(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsInstancedInheritedComponent(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::IsAttachedTo(const FSubobjectData& Data, const FSubobjectDataHandle& InHandle) const
{
	return false;
}

FText FEntitySubobjectDataAdapter::GetDragDropDisplayText(const FSubobjectData& Data) const
{
	return Super::GetDragDropDisplayText(Data);
}

FText FEntitySubobjectDataAdapter::GetDisplayNameContextModifiers(const FSubobjectData& Data, bool bShowNativeComponentNames) const
{
	return Super::GetDisplayNameContextModifiers(Data, bShowNativeComponentNames);
}

FText FEntitySubobjectDataAdapter::GetSecondaryDisplayText(const FSubobjectData& Data) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::EntityEditor::AccessSpecifier;
	const FSubobjectDataSubsystemContextData_TedsRow* RowData = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	const ICoreProvider* CoreProvider = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);

	FText SecondaryText;
	if (RowData && CoreProvider && CoreProvider->IsRowAvailable(RowData->GetRow())
		&& UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*CoreProvider, *RowData))
	{
		const UClass* Class = UE::SceneGraphEditorUtil::GetDisplayedClass(*CoreProvider, *RowData);

		// level_entity is not a creator-facing type
		if (Class == verse::level_entity::StaticClass())
		{
			Class = verse::entity::StaticClass();
		}

		SecondaryText = Class ? FText::FromString(EntitySubobjectEditorAdapterLocals::GetClassDisplayName(Class)) : FText::GetEmpty();
	}
	else
	{
		SecondaryText = Super::GetSecondaryDisplayText(Data);
	}

	// The mark label follows the name, ahead of anything else shown there
	const FText MarkLabel = GetAccessPreviewMarkLabel(Data);
	if (!MarkLabel.IsEmpty())
	{
		return SecondaryText.IsEmpty()
			? MarkLabel
			: FText::Format(LOCTEXT("MarkedSecondaryText", "{0} {1}"), MarkLabel, SecondaryText);
	}
	return SecondaryText;
}

FText FEntitySubobjectDataAdapter::GetDisplayName(const FSubobjectData& Data) const
{
	return Super::GetDisplayName(Data);
}

FName FEntitySubobjectDataAdapter::GetVariableName(const FSubobjectData& Data) const
{
	// The subobject editor restores selection by this name after a recompile, so read it from the item's row, which the recompile leaves intact.
	using namespace UE::Editor::DataStorage;

	const FSubobjectDataSubsystemContextData_TedsRow* TedsRow = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (TedsRow == nullptr || DataStorage == nullptr)
	{
		return Super::GetVariableName(Data);
	}

	// The tree shows a single entity item, at its root.
	static const FName EntityRootVariableName("SceneGraphEntityRoot");
	if (UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*DataStorage, *TedsRow))
	{
		return EntityRootVariableName;
	}

	UClass* RepresentedClass = UE::SceneGraphEditorUtil::GetRepresentedClass(*DataStorage, *TedsRow);
	if (RepresentedClass == nullptr || !RepresentedClass->IsChildOf(verse::component::StaticClass()))
	{
		return Super::GetVariableName(Data);
	}

	// An entity holds one component per key type, so the key type names the item.
	const UClass* KeyType = verse::component::GetComponentKeyType(RepresentedClass).Get();
	if (KeyType == nullptr)
	{
		return Super::GetVariableName(Data);
	}

	const FString KeyTypePath = KeyType->GetPathName();
	return UE::SceneGraphEditorUtil::IsRemovedComponentRow(Data)
		? FName(*FString::Printf(TEXT("Removed:%s"), *KeyTypePath))
		: FName(*KeyTypePath);
}

FText FEntitySubobjectDataAdapter::GetSocketName(const FSubobjectData& Data) const
{
	return Super::GetSocketName(Data);
}

FName FEntitySubobjectDataAdapter::GetSocketFName(const FSubobjectData& Data) const
{
	return Super::GetSocketFName(Data);
}

bool FEntitySubobjectDataAdapter::HasValidSocket(const FSubobjectData& Data) const
{
	return false;
}

void FEntitySubobjectDataAdapter::SetSocketName(FSubobjectData& Data, FName InNewName) const
{
	Super::SetSocketName(Data, InNewName);
}

void FEntitySubobjectDataAdapter::SetupAttachment(FSubobjectData& Data, FName SocketName, const FSubobjectDataHandle& AttachParentHandle) const
{
}

FSubobjectDataHandle FEntitySubobjectDataAdapter::FindChildByObject(const FSubobjectData& Data, UObject* ContextObject) const
{
	return Super::FindChildByObject(Data, ContextObject);
}

FText FEntitySubobjectDataAdapter::GetAssetName(const FSubobjectData& Data) const
{
	return Super::GetAssetName(Data);
}

FText FEntitySubobjectDataAdapter::GetAssetPath(const FSubobjectData& Data) const
{
	return Super::GetAssetPath(Data);
}

bool FEntitySubobjectDataAdapter::IsAssetVisible(const FSubobjectData& Data) const
{
	return Super::IsAssetVisible(Data);
}

FText FEntitySubobjectDataAdapter::GetToolTipText(const FSubobjectData& Data) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::EntityEditor::AccessSpecifier;

	// Rows the preview marks say why, like the outliner's marked cells
	const FText MarkToolTip = GetAccessPreviewMarkToolTip(Data);
	if (!MarkToolTip.IsEmpty())
	{
		return MarkToolTip;
	}

	const FSubobjectDataSubsystemContextData_TedsRow* RowData = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	UE::Editor::DataStorage::RowHandle Row = RowData ? RowData->GetRow() : UE::Editor::DataStorage::InvalidRowHandle;
	if (RowData && Row != UE::Editor::DataStorage::InvalidRowHandle)
	{
		using namespace UE::Editor::DataStorage;

		const ICoreProvider* CoreProvider = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (ensure(CoreProvider))
		{
			if (CoreProvider->IsRowAvailable(Row))
			{
				// Show the full Verse path for Verse classes to disambiguate.
				if (const UVerseClass* VerseClass = Cast<UVerseClass>(UE::SceneGraphEditorUtil::GetDisplayedClass(*CoreProvider, *RowData)))
				{
					return VerseClass->GetVersePath().AsText();
				}
			}
		}
	}

	return FText::FromString(GetDisplayString(Data, /*bShowNativeComponentNames=*/true));
}

FText FEntitySubobjectDataAdapter::GetMobilityToolTipText(const FSubobjectData& Data) const
{
	return Super::GetMobilityToolTipText(Data);
}

FText FEntitySubobjectDataAdapter::GetComponentEditorOnlyTooltipText(const FSubobjectData& Data) const
{
	return Super::GetComponentEditorOnlyTooltipText(Data);
}

FText FEntitySubobjectDataAdapter::GetIntroducedInToolTipText(const FSubobjectData& Data) const
{
	return Super::GetIntroducedInToolTipText(Data);
}

FText FEntitySubobjectDataAdapter::GetComponentAddSourceToolTipText(const FSubobjectData& Data) const
{
	using namespace UE::Editor::DataStorage;

	const FText ThisInstanceSource = LOCTEXT("EntityComponentSource_ThisInstance", "This instance");

	const FSubobjectDataSubsystemContextData_TedsRow* TedsRow = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>();
	const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	// Row isn't SG related. Defer to the default actor/blueprint logic.
	if (!TedsRow || !DataStorage || !UE::SceneGraphEditorUtil::RepresentsSceneGraphComponent(*DataStorage, *TedsRow))
	{
		return Super::GetComponentAddSourceToolTipText(Data);
	}

	const FSubobjectDataSubsystemRowReferenceCollection* Collection = DataStorage->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(TedsRow->GetRow());
	// Fallback when no backing component rows are resolved.
	if (!Collection || Collection->Rows.IsEmpty())
	{
		return ThisInstanceSource;
	}

	auto ResolveSourceForComponentRow = [DataStorage, &ThisInstanceSource](RowHandle ComponentObjectRow) -> FText
	{
		const FTypedElementUObjectColumn* ObjectColumn = DataStorage->GetColumn<FTypedElementUObjectColumn>(ComponentObjectRow);
		verse::component* Component = ObjectColumn ? Cast<verse::component>(ObjectColumn->Object.Get()) : nullptr;
		// Row is missing its UObject column or it isn't the expected type.
		if (!Component)
		{
			return ThisInstanceSource;
		}

		// Components added on the prefab instance are flagged by the user facing override system.
		if (UE::SceneGraphEditorUtil::GetUserFacingOverriddenState(Component) == EOverriddenState::Added)
		{
			return ThisInstanceSource;
		}

		verse::entity* OwningEntity = Component->GetEntity();
		if (!OwningEntity)
		{
			return ThisInstanceSource;
		}

		// Component is owned by a parent class. The deepest superclass whose CDO still owns a component of this type is the authoring class
		const TSubclassOf<verse::component> ComponentType = Component->GetClass();
		UEntityPrefab* AuthoringPrefab = nullptr;
		for (const UClass* CurrentClass = OwningEntity->GetClass(); CurrentClass != nullptr; CurrentClass = CurrentClass->GetSuperClass())
		{
			const verse::entity* ClassDefault = Cast<verse::entity>(CurrentClass->GetDefaultObject(/*bCreateIfNeeded=*/ false));
			if (!ClassDefault || !ClassDefault->HasComponentOfType(ComponentType))
			{
				break;
			}
			if (UEntityPrefab* Prefab = Cast<UEntityPrefab>(CurrentClass->ClassGeneratedBy))
			{
				AuthoringPrefab = Prefab;
			}
		}

		if (AuthoringPrefab)
		{
			return FText::FromString(AuthoringPrefab->GetName());
		}

		return ThisInstanceSource;
	};

	TOptional<FText> CommonSource;
	for (const FTedsRowHandle& RowRef : Collection->Rows)
	{
		if (RowRef == FTedsRowHandle{})
		{
			continue;
		}

		FText ResolvedSource = ResolveSourceForComponentRow(RowRef);
		if (!CommonSource.IsSet())
		{
			CommonSource = ResolvedSource;
		}
		else if (!CommonSource.GetValue().EqualTo(ResolvedSource))
		{
			// Selection spans rows with different sources.
			return LOCTEXT("EntityComponentSource_Multiple", "Multiple sources");
		}
	}

	// Reached when all rows resolved to the same source, or when no row resolved at all. Returns ThisInstanceSource when CommonSource is unset
	return CommonSource.Get(ThisInstanceSource);
}

bool FEntitySubobjectDataAdapter::ShouldShowMobilityInTooltip(const FSubobjectData& Data) const
{
	return false;
}

bool FEntitySubobjectDataAdapter::ShouldShowEditorOnlyInTooltip(const FSubobjectData& Data) const
{
	return false;
}

FText FEntitySubobjectDataAdapter::GetActorDisplayText(const FSubobjectData& Data) const
{
	if (const FSubobjectDataSubsystemContextData_TedsRow* TedsRow = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>())
	{
		using namespace UE::Editor::DataStorage;
		const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!DataStorage)
		{
			return FText();
		}
		
		if (!UE::SceneGraphEditorUtil::RepresentsSceneGraphEntity(*DataStorage, *TedsRow))
		{
			return FText();
		}
		
		if (const FSubobjectDataSubsystemRowReferenceCollection* Collection = DataStorage->GetColumn<FSubobjectDataSubsystemRowReferenceCollection>(TedsRow->GetRow()))
		{
			if (Collection->Rows.IsEmpty())
			{
				return FText();
			}
			else if (Collection->Rows.Num() > 1)
			{
				return LOCTEXT("MultipleEntitiesSelected", "<Multiple>");
			}
			else /* (Collection->Rows.Num() == 1) */
			{
				check(Collection->Rows.Num() == 1);
				if (const FTypedElementUObjectColumn* EntityObjectColumn = DataStorage->GetColumn<FTypedElementUObjectColumn>(Collection->Rows[0]))
				{
					const UObject* Object = EntityObjectColumn->Object.Get();
					if (const verse::level_entity* LevelEntity = Cast<verse::level_entity>(Object))
					{
						return UE::SceneGraphEditorUtil::GetLevelEntityDisplayNameText(LevelEntity);
					}

					return FText::FromName(Object ? Object->GetFName() : FName());
				}
			}
		}
	}
	return FText();
	
}

#undef LOCTEXT_NAMESPACE