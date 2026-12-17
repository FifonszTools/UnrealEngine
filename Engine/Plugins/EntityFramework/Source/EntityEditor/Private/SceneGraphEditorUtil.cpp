// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraphEditorUtil.h"

#include "AccessSpecifier/VerseAccessUtil.h"
#include "AssetRegistry/AssetData.h"
#include "Assets/AssetTypes.h" // verse::mesh
#include "ClassAccess/ClassAccessValidator.h"
#include "Columns/EntityIdentificationColumns.h" // FEntityTag
#include "Containers/VersePath.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "DataStorage/Scope/EditorDataScopeColumns.h"
#include "EntityEditorModule.h"
#include "EntityReferenceCleanup.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Editor/UnrealEdEngine.h"
#include "Elements/Actor/ActorElementData.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h" // FTypedElementUObjectColumn
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Elements/Framework/EngineElementsLibrary.h"
#include "Elements/Framework/TypedElementCommonActions.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Entity.h"
#include "EntityProxyActor.h"
#include "EntityPrefab.h"
#include "EntityTypedElementSupport.h"
#include "EntityNameHelpers.h"
#include "GameProjectGenerationModule.h"
#include "LevelEditor.h" // FLevelEditorModule
#include "LevelEditorSubsystem.h"
#include "LevelEntity.h"
#include "SceneGraphUtil.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Prefabs/EntityPrefabEditorMode.h"
#include "PropertyEditorUtils.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UnrealEdGlobals.h" //GUnrealEd
#include "UObject/Linker.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "TransformEntityComponent.h"
#include "TransformElements.h"
#include "UObject/OverriddenObjectsExternalHandler.h"
#include "Serialization/ArchiveSerializedPropertyChain.h"
#include "UObject/OverriddenPropertySet.h"
#include "TedsVersePathRegistry.h"
#include "VerseVM/VVMPersistence.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "ISceneOutliner.h"
#include "UObject/OverrideOperations.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "Selection.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "UObject/UObjectIterator.h"
#include "UObject/PropertyVisitor.h"

#define LOCTEXT_NAMESPACE "SceneGraphEditorUtil"

namespace UE::SceneGraphEditorUtilLocals
{
	// Create New Prefab dialog check: a prefab is an entity class, so its name follows the entity naming rules.
	static bool IsValidPrefabClassName(const FString& ClassName, FText& OutErrorMessage)
	{
		return UE::EntityNameHelpers::IsValidEntityName(ClassName, &OutErrorMessage);
	}

	// The prefab class an entity opens: its own class for instances, or the superclass for a prefab's CDO
	const UClass* GetEntityPrefabClass(TNotNull<const verse::entity*> Entity)
	{
		return Entity->HasAnyFlags(RF_ClassDefaultObject) ? Entity->GetClass()->GetSuperClass() : Entity->GetClass();
	}

	// The asset that opens a prefab class: its Blueprint for source prefabs, or the generated class itself for cooked prefabs.
	// Null for anything GetPrefabType doesn't treat as a Blueprint prefab.
	UObject* GetPrefabClassAssetToOpen(const UClass* PrefabClass)
	{
		if (!IsValid(PrefabClass) || UE::SceneGraphUtil::GetPrefabType(const_cast<UClass*>(PrefabClass)) != UE::SceneGraphUtil::EPrefabType::BluePrint)
		{
			return nullptr;
		}
		if (UBlueprint* PrefabBlueprint = UBlueprint::GetBlueprintFromClass(PrefabClass))
		{
			return PrefabBlueprint;
		}
		return const_cast<UBlueprintGeneratedClass*>(Cast<UBlueprintGeneratedClass>(PrefabClass));
	}
	
	/** Resets all entity proxy actors and proxy components of Entity and its descendants. */
	static void ResetEntityProxyActors(TNotNull<ALevelEntity*> LevelEntityActor, TNotNull<verse::entity*> Entity)
	{
		TArray<UEntityProxyActorComponent*> ProxyComponents;
		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&ProxyComponents, LevelEntityActor](TNotNull<verse::entity*> Entity)
			{
				if (AEntityProxyActor* ProxyActor = LevelEntityActor->GetEntityProxyFromEntity(Entity))
				{
					ProxyActor->GetComponents(ProxyComponents);
					for (UEntityProxyActorComponent* ProxyComponent : ProxyComponents)
					{
						ProxyComponent->ResetProxyComponent();
					}
					
					ProxyActor->ResetProxyActor();
				}
				return true;
			});
	}

	/** Helper function to find the SelectionSet and TEv1 handles that are selected in the given entity tree. */
	UTypedElementSelectionSet* FindSelectionSetForEntityTree(TSet<TNotNull<UObject*>>& OutSelectedObjects, TNotNull<verse::entity*> Entity)
	{
		using namespace UE::Editor::DataStorage::Queries;

		OutSelectedObjects.Reset();
		
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Storage)
		{
			return nullptr;
		}

		// Do a TEDS query and check if the list of all selected entities & components contains one from our entity tree.
		static QueryHandle Query = InvalidQueryHandle;
		if (Query == InvalidQueryHandle)
		{
			Query = Storage->RegisterQuery(
				Select()
				.ReadOnly<FTypedElementUObjectColumn, FTypedElementSelectionColumn>()
				.Where()
				.Any<FEntityComponentTag, FEntityTag>()
				.Compile());
		}

		if (Query == InvalidQueryHandle)
		{
			return nullptr;
		}

		// Gather all entities and components in our entity tree in a set.
		TSet<TNotNull<UObject*>> ObjectsInTree;
		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&ObjectsInTree](TNotNull<verse::entity*> Entity)
			{
				ObjectsInTree.Add(Entity);
				FForEachEntityComponentHelper::ForEachComponent(Entity, [&ObjectsInTree](TNotNull<verse::component*> Component)
					{
						ObjectsInTree.Add(Component);
						return true;
					}, EEntityIterationFlags::IncludePending);
				return true;
			});
		
		TOptional<FName> SelectionSetName;
		const FQueryResult QueryResult = Storage->RunQuery(Query, CreateDirectQueryCallbackBinding(
			[&ObjectsInTree, &SelectionSetName, &OutSelectedObjects](const IDirectQueryContext& Context, const FTypedElementUObjectColumn* Objects,
				const FTypedElementSelectionColumn* SelectionColumns)
			{
				const uint32 RowCount = Context.GetRowCount();
				TConstArrayView<RowHandle> RowHandles = Context.GetRowHandles();
				for (uint32 RowIndex = 0; RowIndex < RowCount; ++RowIndex)
				{
					// Check if this selected UObject is part of our entity tree.
					if (UObject* Object = Objects[RowIndex].Object.Get(); IsValid(Object) && ObjectsInTree.Contains(Object))
					{
						SelectionSetName = SelectionColumns[RowIndex].SelectionSet;
						OutSelectedObjects.Add(Object);
					}
				}
			})
		);

		if (QueryResult.Completed != FQueryResult::ECompletion::Fully || !SelectionSetName.IsSet() || OutSelectedObjects.IsEmpty())
		{
			return nullptr;
		}

		// Find the correct TEv1 selection set for our selected objects.
		for (TObjectIterator<UTypedElementSelectionSet> It; It; ++It)
		{
			if (It->GetNameForTedsIntegration() == *SelectionSetName)
			{
				return *It;
			}
		}	
		return nullptr;
	}

	/** Gets all TEv1 handles of entities and components in Objects. */
	static void GetTypedElementHandles(TArray<FTypedElementHandle>& OutHandles, const TSet<TNotNull<UObject*>>& Objects, bool bAllowCreate)
	{
		OutHandles.Reset(Objects.Num());
		for (TNotNull<UObject*> Object : Objects)
		{
			FTypedElementHandle Handle;
			if (verse::entity* Entity = Cast<verse::entity>(Object))
			{
				Handle = EntityTypedElementSupport::AcquireTypedElementHandle(Entity, bAllowCreate);
			}
			else if (verse::component* Component = Cast<verse::component>(Object))
			{
				Handle = EntityTypedElementSupport::AcquireTypedElementHandle(Component, bAllowCreate);
			}

			if (Handle)
			{
				OutHandles.Add(Handle);
			}
		}
	}

	/** Helper to manually refresh some editor parts. */
	static void RefreshEditor(TNotNull<UObject*> Object)
	{
		// Currently, we have to force a full refresh because of an issue in the outliner that happens when saving changes. See UE-193877.
		const FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		if (TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule.GetLevelEditorInstance().Pin())
		{
			for (const TWeakPtr<ISceneOutliner>& SceneOutlinerPtr : LevelEditor->GetAllSceneOutliners())
			{
				if (TSharedPtr<ISceneOutliner> SceneOutliner = SceneOutlinerPtr.Pin())
				{
					SceneOutliner->FullRefresh();
				}
			}
		}
	}

	/**
	 * The first candidate EditingScopeRow can read, or nullptr when none of them are readable.
	 * Candidates run innermost first and are already limited to what the caller is allowed to select.
	 */
	static verse::entity* FindNearestReachableCandidate(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		TConstArrayView<verse::entity*> Candidates,
		UE::Editor::DataStorage::RowHandle EditingScopeRow)
	{
		using namespace UE::Editor::DataStorage;

		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (Compatibility == nullptr)
		{
			return Candidates[0];
		}

		auto IsReachable = [&Storage, Compatibility, EditingScopeRow](verse::entity* Candidate) -> bool
		{
			const RowHandle CandidateRow = Compatibility->FindRowWithCompatibleObject(Candidate);
			if (CandidateRow == InvalidRowHandle)
			{
				return true;
			}
			return EntityEditor::AccessSpecifier::CanReachValueFieldFromScope(
				Storage, EditingScopeRow, CandidateRow, EntityEditor::AccessSpecifier::EVisibleAs::OwnClass).bAllowed;
		};

		const int32 ResultIndex = Candidates.IndexOfByPredicate(IsReachable);
		if (ResultIndex == INDEX_NONE)
		{
			UE_LOGF(LogSceneGraph, Verbose, "Selection found nothing readable around '%ls' (scope row %llu)", *Candidates[0]->GetName(), EditingScopeRow.AsNumber());
			return nullptr;
		}

		if (ResultIndex != 0)
		{
			UE_LOGF(LogSceneGraph, Verbose, "Selection moved from '%ls' to '%ls' because the editing scope can't read it (scope row %llu)", *Candidates[0]->GetName(), *Candidates[ResultIndex]->GetName(), EditingScopeRow.AsNumber());
		}
		return Candidates[ResultIndex];
	}
}

FText UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(FName ClassFName, const UClass* OptionalClass)
{
	// Verse-compiled classes have "DisplayName" metadata set by the Solaris compiler (see SolarisClassGenerator.cpp) which preserves the original
	// Verse identifier. GetFriendlyVerseClassName() respects that metadata, so it returns the correct name for Verse classes.
	// For native C++ classes (e.g. prefabs) that lack this metadata, GetFriendlyVerseClassName() falls back to UClass::GetDisplayNameText() which
	// prettifies names (underscores become spaces). In that case, use the raw class name instead to preserve Verse-style naming conventions.
	if (OptionalClass && OptionalClass->HasMetaData(TEXT("DisplayName")))
	{
		FString MetaName = OptionalClass->GetMetaData(TEXT("DisplayName"));
		if (!MetaName.IsEmpty())
		{
			return FText::FromString(MoveTemp(MetaName));
		}
	}

	FString Name = ClassFName.ToString();
	Name.RemoveFromEnd(TEXT("_C"));
	return FText::FromString(MoveTemp(Name));
}

FText UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(const UClass* Class)
{
	return Class ? GetVerseClassDisplayNameText(Class->GetFName(), Class) : FText::GetEmpty();
}

FText UE::SceneGraphEditorUtil::GetLevelEntityDisplayNameText(TNotNull<const verse::level_entity*> LevelEntity)
{
	const ULevel* Level = LevelEntity->GetLevel();
	const UPackage* Package = Level ? Level->GetPackage() : nullptr;
	if (!Package)
	{
		return LOCTEXT("LevelEntityFallbackDisplayName", "Level");
	}

	return FText::FromString(FPackageName::GetShortName(Package));
}

verse::entity* UE::SceneGraphEditorUtil::GetEntityFromTEDSRowHandle(const UE::Editor::DataStorage::ICoreProvider* Storage, UE::Editor::DataStorage::RowHandle RowHandle)
{
	if (!Storage
		// This checks for RowHandle validity as well
		|| !Storage->HasColumns<FEntityTag>(RowHandle))
	{
		return nullptr;
	}

	const FTypedElementUObjectColumn* ObjectColumnValue = Storage->GetColumn<FTypedElementUObjectColumn>(RowHandle);
	if (!ensureMsgf(ObjectColumnValue, TEXT("Row with FEntityTag did not have a FTypedElementUObjectColumn."))
		|| !ensureMsgf(ObjectColumnValue->Object.IsValid(), TEXT("Row existed but had an invalid entity pointer.")))
	{
		return nullptr;
	}

	verse::entity* Entity = Cast<verse::entity>(ObjectColumnValue->Object.Get());
	if (!ensureMsgf(Entity, TEXT("Row with FEntityTag was holding a non-entity UObject")))
	{
		return nullptr;
	}

	return Entity;
}

bool UE::SceneGraphEditorUtil::IsEntitySelectedInTEDS(TNotNull<const verse::entity*> Entity, const FName& SelectionSet)
{
	using namespace UE::Editor::DataStorage;
	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* DataStorageCompatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!ensure(DataStorageCompatibility && DataStorage))
	{
		return false;
	}

	// Find the relevant row and see if it has the selection column.
	RowHandle CorrespondingRow = DataStorageCompatibility->FindRowWithCompatibleObject(Entity);

	if(CorrespondingRow == InvalidRowHandle)
	{
		return false;
	}

	if(FTypedElementSelectionColumn* SelectionColumn = DataStorage->GetColumn<FTypedElementSelectionColumn>(CorrespondingRow))
	{
		return SelectionColumn->SelectionSet == SelectionSet;
	}
	
	return false;
}

verse::entity* UE::SceneGraphEditorUtil::CastToEntity(const UObject* Object)
{
	if ( Object )
	{
		using namespace UE::Editor::DataStorage;
		if ( const ICompatibilityProvider* DataStorageCompatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName) )
		{
			ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			const RowHandle Row = DataStorageCompatibility->FindRowWithCompatibleObject(Object);
			return UE::SceneGraphEditorUtil::GetEntityFromTEDSRowHandle(Storage, Row);			
		}
		
	}
	return nullptr;
}

bool UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS(TFunctionRef<void (TNotNull<verse::entity*> Entity, UE::Editor::DataStorage::RowHandle RowHandle)> Callback, const FName& SelectionSet)
{
	using namespace UE::Editor::DataStorage::Queries;

	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!DataStorage)
	{
		return false;
	}

	static QueryHandle Query = InvalidQueryHandle;
	if (Query == InvalidQueryHandle)
	{
		Query = DataStorage->RegisterQuery(
			Select()
			.ReadOnly<FTypedElementUObjectColumn, FTypedElementSelectionColumn>()
			.Where()
			.All<FEntityTag>()
			.Compile());
	}

	if (Query == InvalidQueryHandle)
	{
		return false;
	}

	FQueryResult QueryResult = DataStorage->RunQuery(Query, CreateDirectQueryCallbackBinding([&Callback, SelectionSet](const IDirectQueryContext& Context, const FTypedElementUObjectColumn* Objects, const FTypedElementSelectionColumn* SelectionColumns)
		{
			uint32 RowCount = Context.GetRowCount();
			TConstArrayView<UE::Editor::DataStorage::RowHandle> RowHandles = Context.GetRowHandles();

			for(uint32 RowIndex = 0; RowIndex < RowCount; ++RowIndex)
			{
				verse::entity* Entity = Cast<verse::entity>(Objects[RowIndex].Object);
				if (ensure(Entity)) // Our query should only get selected core entity objects
				{
					if(SelectionColumns[RowIndex].SelectionSet == SelectionSet)
					{
						Callback(Entity, RowHandles[RowIndex]);
					}
				}
			}
		}));

	return QueryResult.Completed == FQueryResult::ECompletion::Fully;
}

bool UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS(TFunctionRef<void(TNotNull<verse::entity*> Entity)> Callback, const FName& SelectionSet)
{
	return ForEachSelectedEntityInTEDS(
		[&Callback](TNotNull<verse::entity*> Entity, UE::Editor::DataStorage::RowHandle RowHandle) { Callback(Entity); }, 
		SelectionSet);
}

bool UE::SceneGraphEditorUtil::IsSomeEntitySelectedInTEDS(const FName& SelectionSet)
{
	bool bIsEntitySelected = false;

	// This should be optimized to only check if the query would have a result instead of running it (once the functionality is in TEDS)
	ForEachSelectedEntityInTEDS([&bIsEntitySelected](TNotNull<verse::entity*> SelectedEntity)
		{
			bIsEntitySelected = true;
		}, SelectionSet);

	return bIsEntitySelected;
}


bool UE::SceneGraphEditorUtil::IsSomeNonEntitySelectedInTEDS(const FName& SelectionSet)
{
	bool bIsNonEntitySelected = false;
	
	// This should be optimized to only check if the query would have a result instead of running it (once the functionality is in TEDS)
	using namespace UE::Editor::DataStorage::Queries;

	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!DataStorage)
	{
		return false;
	}

	static QueryHandle Query = InvalidQueryHandle;
	if (Query == InvalidQueryHandle)
	{
		Query = DataStorage->RegisterQuery(
			Select()
			.ReadOnly<FTypedElementSelectionColumn>()
			.Where()
			.None<FEntityTag>()
			.Compile());
	}

	if (Query == InvalidQueryHandle)
	{
		return false;
	}

	DataStorage->RunQuery(Query, CreateDirectQueryCallbackBinding([&bIsNonEntitySelected, &SelectionSet](const IDirectQueryContext& Context, const FTypedElementSelectionColumn* SelectionColumns)
		{
			for (const FTypedElementSelectionColumn& SelectionColumn : TConstArrayView<FTypedElementSelectionColumn>(SelectionColumns, Context.GetRowCount()))
			{
				if(SelectionColumn.SelectionSet == SelectionSet)
				{
					bIsNonEntitySelected = true;
					break;
				}
			}
		}));

	return bIsNonEntitySelected;
}

bool UE::SceneGraphEditorUtil::IsSomeNonEntityOrComponentSelectedInTEDS(const FName& SelectionSet)
{
	bool bIsNonEntityNonComponentSelected = false;

	using namespace UE::Editor::DataStorage::Queries;

	ICoreProvider* const DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!DataStorage)
	{
		return false;
	}

	static QueryHandle Query = InvalidQueryHandle;
	if (Query == InvalidQueryHandle)
	{
		Query = DataStorage->RegisterQuery(
			Select()
			.ReadOnly<FTypedElementSelectionColumn>()
			.Where()
			.None<FEntityTag, FEntityComponentTag>()
			.Compile());
	}

	if (Query == InvalidQueryHandle)
	{
		return false;
	}

	DataStorage->RunQuery(Query, CreateDirectQueryCallbackBinding([&bIsNonEntityNonComponentSelected, &SelectionSet](const IDirectQueryContext& Context, const FTypedElementSelectionColumn* SelectionColumns)
	{
		for (const FTypedElementSelectionColumn& SelectionColumn : TConstArrayView<FTypedElementSelectionColumn>(SelectionColumns, Context.GetRowCount()))
		{
			if (SelectionColumn.SelectionSet == SelectionSet)
			{
				bIsNonEntityNonComponentSelected = true;
				break;
			}
		}
	}));

	return bIsNonEntityNonComponentSelected;
}

namespace UE::SceneGraphEditorUtil::Private
{
	// Rejects destination folders where a prefab couldn't derive from ParentClass, by both the asset reference and the Verse access rules.
	static FOnValidateAddToProjectPath MakePrefabFolderValidationDelegate(const UClass* ParentClass)
	{
		using namespace UE::EntityEditor;

		// The result only depends on the folder, and the dialog validates on every keystroke, so check each folder once. Shared by all copies of the delegate (game thread only).
		struct FFolderVerdict
		{
			bool bPassed = false;
			FText FailureReason;
		};

		const TSharedRef<TMap<FString, FFolderVerdict>> VerdictsByFolder = MakeShared<TMap<FString, FFolderVerdict>>();
		const TWeakObjectPtr<const UClass> WeakParentClass(ParentClass);

		return FOnValidateAddToProjectPath::CreateLambda([VerdictsByFolder, WeakParentClass](const FString& DestinationPath, FText& OutFailureReason) -> bool
		{
			const UClass* const ParentClassPtr = WeakParentClass.Get();
			if (ParentClassPtr == nullptr)
			{
				return true;
			}

			FFolderVerdict* Verdict = VerdictsByFolder->Find(DestinationPath);
			if (Verdict == nullptr)
			{
				TValueOrError<FClassAccessValidator, UE::UnifiedError::FError> ModuleValidator = FClassAccessValidator::ForModule(DestinationPath);

				FFolderVerdict NewVerdict;
				if (ModuleValidator.HasError())
				{
					// e.g. the project hasn't built its Verse code yet
					NewVerdict.FailureReason = ModuleValidator.GetError().CreateErrorMessage();
				}
				else
				{
					const FClassAccessValidator Validator = ModuleValidator.StealValue()
						.WithAssetReferenceValidator(FAssetReferenceValidator::ForNewAsset(DestinationPath, UEntityPrefab::StaticClass()->GetClassPathName()));

					const TValueOrError<FClassAccessDecision, UE::UnifiedError::FError> Access = Validator.GetClassAccess(ParentClassPtr, EClassAccessVerb::Inherit);
					NewVerdict.bPassed = Access.HasValue() && Access.GetValue().IsAllowed();
					if (!NewVerdict.bPassed)
					{
						NewVerdict.FailureReason = FText::Format(LOCTEXT("PrefabParentRefused", "A prefab of '{0}' can't be created here: {1}"),
							UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(ParentClassPtr), Validator.DescribeDenial(Access));
					}
				}
				Verdict = &VerdictsByFolder->Add(DestinationPath, MoveTemp(NewVerdict));
			}

			if (!Verdict->bPassed)
			{
				OutFailureReason = Verdict->FailureReason;
			}
			return Verdict->bPassed;
		});
	}

	// The prefab editor's preview world is in the transient package, which is no place to save; start next to the prefab being edited.
	// GetOutermostObject skips the external package of an entity saved as its own file.
	static FString GetDefaultNewPrefabPath(TNotNull<const verse::entity*> Entity)
	{
		const UWorld* const World = Entity->GetWorld();
		if (World == nullptr)
		{
			return FString();
		}

		const UPackage* const WorldPackage = World->GetPackage();
		return WorldPackage == GetTransientPackage() ? FPackageName::GetLongPackagePath(Entity->GetOutermostObject()->GetPackage()->GetName()) : WorldPackage->GetName();
	}
}

void UE::SceneGraphEditorUtil::CreatePrefabFromEntity_UIAction(TNotNull<verse::entity*> Entity, const FString* InitialPath)
{
	if (Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		if (const UBlueprint* const BP = UBlueprint::GetBlueprintFromClass(Entity->GetClass()))
		{
			CreatePrefabSubclass(BP, InitialPath);
			return;
		}
	}

	CreatePrefabFromEntities_UIAction({Entity}, InitialPath);
}

void UE::SceneGraphEditorUtil::CreatePrefabFromEntities_UIAction(TArrayView<const TNotNull<verse::entity*>> Entities, const FString* InitialPath)
{
	if (!UE::SceneGraphUtil::CanGroupEntities(Entities))
	{
		return;
	}

	auto OnPrefabAdded = [Entities](const FString& ClassName, const FString& PackagePath, const FString& ModuleName)
		{
			if (!ClassName.IsEmpty() && !PackagePath.IsEmpty())
			{
				if (UPackage* Package = FindPackage(nullptr, *PackagePath))
				{
					if (UEntityPrefab* PrefabAsset = FindObjectFast<UEntityPrefab>(Package, *ClassName))
					{
						// Deselect sources from every selection set (level editor, prefab editor, ...) before the
						// conversion destroys them, so no stale handles linger
						const FTypedElementSelectionOptions SelectionOptions = FTypedElementSelectionOptions()
							.SetAllowHidden(true)
							.SetChildElementInclusionMethod(ETypedElementChildInclusionMethod::Recursive);

						TArray<FTypedElementHandle> Handles;
						Handles.Reserve(Entities.Num());
						for (TNotNull<verse::entity*> Entity : Entities)
						{
							if (FTypedElementHandle Handle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(Entity, /*bAllowCreate*/false))
							{
								Handles.Add(MoveTemp(Handle));
							}
						}

						for (TObjectIterator<UTypedElementSelectionSet> SelectionSetIt; SelectionSetIt; ++SelectionSetIt)
						{
							SelectionSetIt->DeselectElements(Handles, SelectionOptions);
						}

						// Covers selecting the instance, so that undo doesn't leave it selected once destroyed. The deselection above
						// stays out: a selection change recorded before the instance exists cannot be redone.
						TOptional<FScopedTransaction> Transaction(InPlace, LOCTEXT("CreatePrefabFromEntities", "Create Prefab"));

						if (verse::entity* PrefabInstanceEntity = UE::SceneGraphUtil::CreatePrefabFromEntities(Entities, PrefabAsset))
						{
							UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(PrefabInstanceEntity);

							// Opening the prefab editor is not part of the undo step.
							Transaction.Reset();

							// Open the editor for the new blueprint
							if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
							{
								AssetEditorSubsystem->OpenEditorForAsset(PrefabAsset);
							}
						}
					}
				}
			}
		};

	const FString DefaultClassPrefix(UE::SceneGraphUtil::DefaultClassPrefix);

	// Remove common prefixes that might be present
	FString DefaultClassName(Entities[0]->GetFName().GetPlainNameString());
	DefaultClassName.RemoveFromStart(UE::SceneGraphUtil::DefaultClassPrefix);
	DefaultClassName.RemoveFromStart(UE::SceneGraphUtil::DefaultGroupPrefix);

	// Remove everything after the last underscore if we have a number (potentially a globally unique name in the form entity_efo8jhe355zy_1333050977)
	if (Entities[0]->GetFName().GetNumber())
	{
		int32 LastUnderscoreIndex;
		if (DefaultClassName.FindLastChar(TEXT('_'), LastUnderscoreIndex))
		{
			DefaultClassName.LeftInline(LastUnderscoreIndex);
		}
	}

	// Entity names that predate name validation may not be legal Verse identifiers; propose a legal default.
	if (!DefaultClassName.IsEmpty())
	{
		DefaultClassName = UE::EntityNameHelpers::MakeValidEntityName(FName(DefaultClassName)).ToString();
	}

	FString InitialPathToUse = InitialPath ? *InitialPath : UE::SceneGraphEditorUtil::Private::GetDefaultNewPrefabPath(Entities[0]);
	if (FPackageName::IsTempPackage(InitialPathToUse))
	{
		InitialPathToUse = TEXT("/Game");
	}

	// Multiple entities would be grouped under a plain entity when creating prefab, so prefab ParentClass should be entity
	// For single entity inherit prefab class from entity's Class
	const UClass* const PrefabParentClass = Entities.Num() > 1 ? verse::entity::StaticClass() : Entities[0]->GetClass();

	FAddToProjectConfig DialogSettings;
	DialogSettings
		.ParentClass(PrefabParentClass)
		.InitialPath(InitialPathToUse)
		.Modal()
		.WindowTitle(LOCTEXT("CreateNewPrefab", "Create New Prefab"))
		.ParentWindow(FGlobalTabmanager::Get()->GetRootWindow())
		.OnAddedToProject(FOnAddedToProject::CreateLambda(OnPrefabAdded))
		.OnValidateClassName(FOnValidateNewClassName::CreateStatic(&UE::SceneGraphEditorUtilLocals::IsValidPrefabClassName))
		.OnValidatePath(UE::SceneGraphEditorUtil::Private::MakePrefabFolderValidationDelegate(PrefabParentClass))
		.DefaultClassPrefix(DefaultClassPrefix)
		.DefaultClassName(DefaultClassName)
		.SyncContentBrowserToNewClass(false); // We don't want to open the CB to navigate to the new prefab
	FGameProjectGenerationModule::Get().OpenAddBlueprintToProjectDialog(DialogSettings);
}

void UE::SceneGraphEditorUtil::CreatePrefabSubclass(const UBlueprint* Prefab, const FString* InitialPath)
{
	const verse::entity* const PrefabDefaultEntity = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	if (!ensure(PrefabDefaultEntity))
	{
		return;
	}

	const FString DefaultClassPrefix(UE::SceneGraphUtil::DefaultClassPrefix);

	// Remove common prefixes that might be present
	FString DefaultClassName(PrefabDefaultEntity->GetFName().GetPlainNameString());
	DefaultClassName.RemoveFromStart(UE::SceneGraphUtil::DefaultClassPrefix);
	DefaultClassName.RemoveFromStart(UE::SceneGraphUtil::DefaultGroupPrefix);

	// Remove everything after the last underscore if we have a number (potentially a globally unique name in the form entity_efo8jhe355zy_1333050977)
	if (PrefabDefaultEntity->GetFName().GetNumber())
	{
		int32 LastUnderscoreIndex;
		if (DefaultClassName.FindLastChar(TEXT('_'), LastUnderscoreIndex))
		{
			DefaultClassName.LeftInline(LastUnderscoreIndex);
		}
	}

	// Entity names that predate name validation may not be legal Verse identifiers; propose a legal default.
	if (!DefaultClassName.IsEmpty())
	{
		DefaultClassName = UE::EntityNameHelpers::MakeValidEntityName(FName(DefaultClassName)).ToString();
	}

	FString InitialPathToUse;
	if (InitialPath)
	{
		InitialPathToUse = *InitialPath;
	}
	else
	{
		InitialPathToUse = UE::SceneGraphEditorUtil::Private::GetDefaultNewPrefabPath(PrefabDefaultEntity);
	}

	if (InitialPathToUse.IsEmpty() || FPackageName::IsTempPackage(InitialPathToUse))
	{
		InitialPathToUse = TEXT("/Game");
	}

	auto OnPrefabAdded = [](const FString& ClassName, const FString& PackagePath, const FString& ModuleName)
		{
			if (!ClassName.IsEmpty() && !PackagePath.IsEmpty())
			{
				if (UPackage* Package = FindPackage(nullptr, *PackagePath))
				{
					if (UBlueprint* NewPrefab = FindObjectFast<UBlueprint>(Package, *ClassName))
					{
						FKismetEditorUtilities::CompileBlueprint(NewPrefab, EBlueprintCompileOptions::SkipSave);
					}
				}
			}
		};

	FAddToProjectConfig DialogSettings;
	DialogSettings
		.ParentClass(PrefabDefaultEntity->GetClass())
		.InitialPath(InitialPathToUse)
		.Modal()
		.WindowTitle(LOCTEXT("CreateNewPrefab", "Create New Prefab"))
		.ParentWindow(FGlobalTabmanager::Get()->GetRootWindow())
		.OnAddedToProject(FOnAddedToProject::CreateLambda(OnPrefabAdded))
		.OnValidateClassName(FOnValidateNewClassName::CreateStatic(&UE::SceneGraphEditorUtilLocals::IsValidPrefabClassName))
		.OnValidatePath(UE::SceneGraphEditorUtil::Private::MakePrefabFolderValidationDelegate(PrefabDefaultEntity->GetClass()))
		.DefaultClassPrefix(DefaultClassPrefix)
		.DefaultClassName(DefaultClassName)
		.SyncContentBrowserToNewClass(false); // We don't want to open the CB to navigate to the new prefab

	FGameProjectGenerationModule::Get().OpenAddBlueprintToProjectDialog(DialogSettings);
}

bool UE::SceneGraphEditorUtil::CanOpenPrefabClassEditor(const UClass* PrefabClass)
{
	return UE::SceneGraphEditorUtilLocals::GetPrefabClassAssetToOpen(PrefabClass) != nullptr;
}

bool UE::SceneGraphEditorUtil::OpenPrefabClassEditor(const UClass* PrefabClass)
{
	UObject* AssetToOpen = UE::SceneGraphEditorUtilLocals::GetPrefabClassAssetToOpen(PrefabClass);
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	if (!AssetToOpen || !AssetEditorSubsystem)
	{
		return false;
	}

	// Compiled Blueprint classes (cooked prefabs) only support being opened read only
	const EAssetTypeActivationOpenedMethod OpenMethod = AssetEditorSubsystem->CanOpenEditorForAsset(AssetToOpen, EAssetTypeActivationOpenedMethod::Edit, nullptr)
		? EAssetTypeActivationOpenedMethod::Edit
		: EAssetTypeActivationOpenedMethod::View;

	// Ask before the asset editor subsystem is involved, so a Cancel leaves no trace of an open there. Skipped when the open would be refused.
	// Closing in-place editing may reload the package to discard changes, so the asset is resolved again by path.
	if (OpenMethod == EAssetTypeActivationOpenedMethod::Edit || AssetEditorSubsystem->CanOpenEditorForAsset(AssetToOpen, OpenMethod, nullptr))
	{
		const FSoftObjectPath AssetPath(AssetToOpen);
		if (!UEntityPrefabEditorMode::PromptExitForAssetEditor({ FAssetData(AssetToOpen, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering) }))
		{
			return false;
		}
		AssetToOpen = AssetPath.ResolveObject();
	}
	return AssetToOpen && AssetEditorSubsystem->OpenEditorForAsset(AssetToOpen, EToolkitMode::Standalone, TSharedPtr<IToolkitHost>(), /*bShowProgressWindow=*/ true, OpenMethod);
}

bool UE::SceneGraphEditorUtil::CanOpenPrefabEditor(TNotNull<const verse::entity*> Entity)
{
	return CanOpenPrefabClassEditor(UE::SceneGraphEditorUtilLocals::GetEntityPrefabClass(Entity));
}

void UE::SceneGraphEditorUtil::OpenPrefabEditor(TNotNull<const verse::entity*> Entity)
{
	OpenPrefabClassEditor(UE::SceneGraphEditorUtilLocals::GetEntityPrefabClass(Entity));
}

FText UE::SceneGraphEditorUtil::GetPrefabEditorTargetName(TNotNull<const verse::entity*> Entity)
{
	const UClass* PrefabClass = UE::SceneGraphEditorUtilLocals::GetEntityPrefabClass(Entity);
	return CanOpenPrefabClassEditor(PrefabClass) ? GetVerseClassDisplayNameText(PrefabClass) : FText::GetEmpty();
}

bool UE::SceneGraphEditorUtil::CanDuplicateEntity(TNotNull<const verse::entity*> Entity, FText* OutError)
{
	if (!UE::SceneGraphUtil::CanDuplicateEntity(Entity, OutError))
	{
		return false;
	}

	// Prefab contents only, even while open in the prefab editor. The copy goes into the parent.
	const verse::entity* ParentEntity = Entity->GetParentNative();
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	if (Entity->IsTemplate() && ParentEntity && AssetEditorSubsystem && !AssetEditorSubsystem->IsAssetEditable(ParentEntity))
	{
		if (OutError)
		{
			*OutError = LOCTEXT("CanDuplicate_ReadOnly", "Entity belongs to a read-only package.");
		}
		return false;
	}
	return true;
}

bool UE::SceneGraphEditorUtil::HasPrefabOverride(TNotNull<const verse::entity*> Entity)
{
	return FOverridableManager::Get().IsEnabled(Entity);
}

void UE::SceneGraphEditorUtil::PushPrefabOverrides(TNotNull<const verse::entity*> Entity)
{
	// NYI
}

void UE::SceneGraphEditorUtil::BrowseToPrefabAssets(TArray<TNotNull<verse::entity*>> InEntities)
{
	TArray<UObject*> AssetList;
	for(TNotNull<verse::entity*> SelectedEntity: InEntities)
	{
		// Search nested so a selected nested prefab browses to its own asset, not the outer prefab.
		if (UEntityPrefab* Prefab = UE::SceneGraphUtil::GetPrefab(SelectedEntity, /*bSearchNested=*/ true))
		{
			AssetList.Add(Prefab);
		}
	}

	GEditor->SyncBrowserToObjects(AssetList);
}

bool UE::SceneGraphEditorUtil::DeleteEntities_UIAction(TArrayView<TNotNull<verse::entity*>> EntitiesIn, const FDeleteEntitiesActionOptions& Options)
{
	// The actor deletion function in the editor expects a selection set.
	UTypedElementSelectionSet* SelectionSet = Options.SelectionSetToRemoveFrom;
	if (!SelectionSet)
	{
		SelectionSet = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>()->GetSelectionSet();
	}

	if (!EntitiesIn.Num())
	{
		UE_LOGF(LogSceneGraph, Warning, "Deletion expects at least one entity");
		return false;
	}

	TArray<TNotNull<verse::entity*>> EntitiesToDelete;
	if (Options.bNormalizeSelection)
	{
		UE::SceneGraphUtil::SplitByHasOwnerInList(EntitiesIn, EntitiesIn, /*OutHasOwnerInSet*/ nullptr, &EntitiesToDelete, /*bIncludeSelfAsOwner*/ false);
	
		if (!ensure(!EntitiesToDelete.IsEmpty()))
		{
			return false;
		}
	}
	else
	{
		EntitiesToDelete.Append(EntitiesIn);
	}

	if (UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		// In the legacy path, we perform the deletion through the proxy actors
		TArray<AActor*> ProxyActors;
		ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActorChecked(EntitiesToDelete[0]);
		for (TNotNull<verse::entity*> Entity : EntitiesToDelete)
		{
			if (!ensureMsgf(ALevelEntity::GetLevelEntityActor(Entity) == LevelEntity, TEXT("Proxy-based deletion action currently expects all entities to have the same level entity.")))
			{
				return false;
			}

			AEntityProxyActor* ProxyActor = LevelEntity->GetEntityProxyFromEntity(Entity);
			if (ensureMsgf(ProxyActor, TEXT("Deletion is currently implemented through deletion of the proxy actors, and proxy actor could not be found.")))
			{
				ProxyActors.Add(ProxyActor);
			}
		}

		UWorld* World = LevelEntity->GetWorld();
		bool bSuccess = ProxyActors.Num() > 0
			&& GUnrealEd->DeleteActors(ProxyActors, World, SelectionSet,
				// Same settings as what seems to be used in the editor for actors
				false, // bVerifyDeletionCanHappen
				Options.bWarnAboutReferences, // bWarnAboutReferences
				Options.bWarnAboutReferences); // bWarnAboutSoftReferences

		if (bSuccess)
		{
			// It's important to update our entity selection, as the above actor paths won't know to do that.
			// TODO: Ideally we would do this deselection before freeing the entity element handle, which happens
			// as a side effect of the DeleteActors call above. But we can't do this earlier since we only need
			// to do this if that call actually goes through with deletion, and it seems to be safe to request 
			// handle destruction early as long as it's before the same tick.

			if (SelectionSet)
			{
				// We use the same settings as actors do in UUnrealEdEngine::DeleteActors
				const FTypedElementSelectionOptions SelectionOptions = FTypedElementSelectionOptions()
					.SetAllowHidden(true)
					.SetAllowGroups(false)
					.SetWarnIfLocked(false)
					.SetChildElementInclusionMethod(ETypedElementChildInclusionMethod::Recursive);

				UE::SceneGraphEditorUtil::DeselectIncludingChildren(*SelectionSet, EntitiesToDelete, SelectionOptions);
			}
		}
		return bSuccess;
	}

	// If we got here, we're not using proxy actors
	// TODO: Once we support entities holding pointers to each other, we'll likely need to support
	//  bWarnAboutReferences here. See UUnrealEdEngine::DeleteActors.
	
	if (SelectionSet)
	{
		// We use the same settings as actors do in UUnrealEdEngine::DeleteActors
		const FTypedElementSelectionOptions SelectionOptions = FTypedElementSelectionOptions()
			.SetAllowHidden(true)
			.SetAllowGroups(false)
			.SetWarnIfLocked(false)
			// At the time of writing this is insufficient because entities do not support ITypedElementHierarchyInterface
			//  and may only include components (not child entities) even when they do. Hence we use the helper below.
			.SetChildElementInclusionMethod(ETypedElementChildInclusionMethod::Recursive);

		UE::SceneGraphEditorUtil::DeselectIncludingChildren(*SelectionSet, EntitiesToDelete, SelectionOptions);
	}

	// Batch the reference cleanup for the whole deletion into a single pass: each DestroyEntity
	// accumulates its garbage objects into ReferenceCleanup, which clears all references at once when
	// it goes out of scope, instead of running the O(all live objects) reference sweep once per entity.
	UE::SceneGraphAPI::FScopedEntityReferenceCleanup ReferenceCleanup;
	for (TNotNull<verse::entity*> Entity : EntitiesToDelete)
	{
		ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActor(Entity);
		if (ensureMsgf(LevelEntity, TEXT("Couldn't locate level entity for deletion action")))
		{
			LevelEntity->DestroyEntity(Entity, nullptr, /*bKeepProxy*/false, &ReferenceCleanup);
		}
	}

	return true;
}

void UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(TNotNull<const verse::entity*> Entity)
{
	if (!Entity->GetWorld())
	{
		return;
	}

	ULevelEditorSubsystem* LevelEditorSubsystem = ensure(GEditor) ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
	UTypedElementSelectionSet* SelectionSet = ensure(LevelEditorSubsystem) ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
	if (!SelectionSet)
	{
		return;
	}

	if (FTypedElementHandle Handle = UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity))
	{
		SelectionSet->SelectElement(Handle, FTypedElementSelectionOptions());
	}
}

void UE::SceneGraphEditorUtil::RemoveEntityFromLevelEditorSelection(TNotNull<const verse::entity*> Entity, bool bDeselectChildren)
{
	if (!Entity->GetWorld())
	{
		return;
	}

	ULevelEditorSubsystem* LevelEditorSubsystem = ensure(GEditor) ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
	UTypedElementSelectionSet* SelectionSet = ensure(LevelEditorSubsystem) ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
	if (!SelectionSet)
	{
		return;
	}

	if (FTypedElementHandle Handle = UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity))
	{
		const FTypedElementSelectionOptions SelectionOptions = FTypedElementSelectionOptions()
			.SetAllowHidden(true)
			.SetAllowGroups(false)
			.SetWarnIfLocked(false)
			.SetChildElementInclusionMethod(bDeselectChildren ? 
				ETypedElementChildInclusionMethod::Recursive : ETypedElementChildInclusionMethod::None);

		SelectionSet->DeselectElement(Handle, SelectionOptions);
	}
}

namespace UE::SceneGraphEditorUtilLocals
{
// Templatized so it works with either TNotNull<verse::entity*> and TNotNull<const verse::entity*>
template <typename EntityPtrType>
void DeselectIncludingChildren(
	UTypedElementSelectionSet& SelectionSet,
	TArrayView<const TNotNull<EntityPtrType>> EntitiesIn,
	const FTypedElementSelectionOptions& SelectionOptions)
{
	if (EntitiesIn.IsEmpty())
	{
		return;
	}

	TArray<TNotNull<EntityPtrType>> SelectedEntities;
	SelectionSet.ForEachSelectedObject<verse::entity>([&SelectedEntities](verse::entity* Entity)
	{
		SelectedEntities.Add(Entity);
		return true;
	});

	// These will be the entities in SelectedEntities that are either in EntitiesIn themselves,
	//  or have an ancestor there.
	TArray<TNotNull<EntityPtrType>> EntitiesToDeselect;

	UE::SceneGraphUtil::SplitByHasOwnerInList(SelectedEntities, EntitiesIn, &EntitiesToDeselect, /*OutNoOwnerInSet*/ nullptr, /*bIncludeSelfAsOwner*/ true);

	TArray<FTypedElementHandle> HandlesToDeselect;
	HandlesToDeselect.Reserve(EntitiesToDeselect.Num());
	for (TNotNull<EntityPtrType> Entity : EntitiesToDeselect)
	{
		if (FTypedElementHandle Handle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(Entity, /*bAllowCreate*/ false))
		{
			HandlesToDeselect.Add(Handle);
		}
	}

	SelectionSet.DeselectElements(HandlesToDeselect, SelectionOptions);
}
}//end UE::SceneGraphEditorUtilLocals

void UE::SceneGraphEditorUtil::DeselectIncludingChildren(
	UTypedElementSelectionSet& SelectionSet,
	TConstArrayView<TNotNull<const verse::entity*>> EntitiesIn,
	const FTypedElementSelectionOptions& SelectionOptions)
{
	UE::SceneGraphEditorUtilLocals::DeselectIncludingChildren(SelectionSet, EntitiesIn, SelectionOptions);
}

namespace UE::SceneGraphEditorUtilLocals
{
	/**
	 * Returns the innermost entry of the editing scope stack (FEditingVerseScopeStack) published on EditingScopeRow that contains QueryRow,
	 * or nullptr when no stack is published there.
	 *
	 * QueryRow is matched by walking up the editor-object hierarchy until it reaches an entry's RootRow, so a row inside an outer scope
	 * resolves to that scope even while a nested one is open. Pass InvalidRowHandle to get the innermost open scope instead - that is the
	 * scope newly created content lands in, and the right answer for callers with no particular row in hand (menus, class pickers).
	 * A QueryRow sitting outside every entry resolves to the outermost entry, i.e. whatever the session was opened on.
	 *
	 * Containment is also skipped when the editor-object hierarchy is unregistered, in which case even a valid QueryRow gets the innermost
	 * open scope rather than the entry that contains it.
	 */
	const FEditingVerseScopeEntry* FindEditingScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle EditingScopeRow,
		UE::Editor::DataStorage::RowHandle QueryRow)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SceneGraphEditorUtil::FindEditingScope);

		using namespace UE::Editor::DataStorage;

		const FEditingVerseScopeStack* ScopeStack = Storage.GetScopeData<FEditingVerseScopeStack>(EditingScopeRow);
		if (ScopeStack == nullptr || ScopeStack->Stack.IsEmpty())
		{
			return nullptr;
		}

		const FHierarchyHandle ObjectHierarchy = Storage.FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
		if (QueryRow == InvalidRowHandle || !Storage.IsValidHierarchyHandle(ObjectHierarchy))
		{
			// No row to test, or no hierarchy to test it against, so answer with the scope the user is editing in.
			return &ScopeStack->Stack.Last();
		}

		// The first RootRow met walking up is the innermost entry containing QueryRow. Entries are searched innermost first so that if two
		// share a RootRow, the innermost one wins.
		RowHandle Ancestor = QueryRow;
		while (Ancestor != InvalidRowHandle)
		{
			for (int32 EntryIndex = ScopeStack->Stack.Num() - 1; EntryIndex >= 0; --EntryIndex)
			{
				if (ScopeStack->Stack[EntryIndex].RootRow == Ancestor)
				{
					return &ScopeStack->Stack[EntryIndex];
				}
			}
			Ancestor = Storage.GetParentRow(ObjectHierarchy, Ancestor);
		}

		// QueryRow lives outside every open scope, so it is governed by whatever the session was opened on.
		return &ScopeStack->Stack[0];
	}
}

bool UE::SceneGraphEditorUtil::IsVerseClassConstructible(const UClass* Class)
{
	return PropertyEditorUtils::CanConstructObjectOfClass(Class);
}

UE::Editor::DataStorage::RowHandle UE::SceneGraphEditorUtil::ResolveEditingScopeVerseRow(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle EditingScopeRow,
	UE::Editor::DataStorage::RowHandle QueryRow)
{
	using namespace UE::Editor::DataStorage;

	const FString ScopeVersePath = ResolveEditingScopeVersePath(Storage, EditingScopeRow, QueryRow);
	if (ScopeVersePath.IsEmpty())
	{
		return InvalidRowHandle;
	}
	// TODO: Remove the fallback once every content folder has a module. Until then, a path with no row uses the nearest one above it.
	const FTedsRowHandle NearestRow = ResolveNearestVersePathRow(Storage, ScopeVersePath).GetValueOr(FTedsRowHandle{});
	if (NearestRow != FTedsRowHandle{})
	{
		return NearestRow;
	}
	return GetVersePathRootRow(Storage).GetValueOr(FTedsRowHandle{});
}

FString UE::SceneGraphEditorUtil::ResolveEditingScopeVersePath(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle EditingScopeRow,
	UE::Editor::DataStorage::RowHandle QueryRow)
{
	const FEditingVerseScopeEntry* Entry = UE::SceneGraphEditorUtilLocals::FindEditingScope(Storage, EditingScopeRow, QueryRow);
	return Entry != nullptr ? Entry->VersePath : FString();
}

UE::Editor::DataStorage::RowHandle UE::SceneGraphEditorUtil::ResolveEditingScopeRootRow(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle EditingScopeRow,
	UE::Editor::DataStorage::RowHandle QueryRow)
{
	using namespace UE::Editor::DataStorage;

	const FEditingVerseScopeEntry* Entry = UE::SceneGraphEditorUtilLocals::FindEditingScope(Storage, EditingScopeRow, QueryRow);
	return Entry != nullptr ? Entry->RootRow : InvalidRowHandle;
}

bool UE::SceneGraphEditorUtil::ValidateEntityDrop(const verse::entity* DropTargetEntity, const TConstArrayView<TWeakObjectPtr<verse::entity>>& DraggedEntities, FText* OutOptionalErrorMessage)
{
	if(!DropTargetEntity)
	{
		if(OutOptionalErrorMessage)
		{
			*OutOptionalErrorMessage = LOCTEXT("InvalidDropTarget", "This entity is invalid.");
		}
		return false;
	}

	return true;
}

verse::entity* UE::SceneGraphEditorUtil::GetHierarchyEntityToSelect(TNotNull<verse::entity*> EntityIn, const FGetHierarchyEntityToSelectOptions& Options)
{
	// If we were dealing with only linear hierarchies, we would go up the hierarchy to the first unselected prefab, and select that.
	// This would mean that the user would select more fine-grained details as they click the same element multiple times. However,
	// this approach breaks down when selecting sibling entities, as we usually don't want to go back to an "outer" level of prefab
	// selection if we've already clicked multiple times to select our sibling beforehand.
	// Instead, we consider the prefabs owners of the current entity to be implicitly selected, since presumably the user must
	// have clicked them beforehand to select the sibling. From there, we do the same idea of going up the hierarchy to the first
	// un(implicitly)selected prefab (or the current element, if the immediate owner prefab is already implicitly selected).
	// TODO: Things are more complicated when we start thinking about shift+clicking- see UE-193380

	using namespace UE::Editor::DataStorage;
	if (!AreEditorDataStorageFeaturesEnabled())
	{
		// If TEDS isn't enabled, we're not going to bother trying to do the hierarchy thing, because we don't want to go
		// through the old system of selection (via proxy actors) to figure out which owning prefab is selected. So just
		// go ahead and select the original item.
		return EntityIn;
	}

	TSet<TObjectPtr<verse::entity>> ImplicitlySelectedPrefabs;
	ForEachSelectedEntityInTEDS([&ImplicitlySelectedPrefabs](TNotNull<verse::entity*> SelectedEntity)
			{
				ImplicitlySelectedPrefabs.Append(UE::SceneGraphUtil::GetOwningPrefabsUpHierarchy(SelectedEntity));
			},
		Options.SelectionSetName);

	verse::entity* EntityToSelect = EntityIn;
	TArray<TObjectPtr<verse::entity>> PrefabsInHierarchy = UE::SceneGraphUtil::GetOwningPrefabsUpHierarchy(EntityIn);
	verse::entity* const PrefabRoot = PrefabsInHierarchy.IsEmpty() ? nullptr : ToRawPtr(PrefabsInHierarchy.Last());
	if (Options.bAvoidRoot && !PrefabsInHierarchy.IsEmpty())
	{
		PrefabsInHierarchy.Pop();
	}
	for (TObjectPtr<verse::entity> Prefab : PrefabsInHierarchy)
	{
		if (ImplicitlySelectedPrefabs.Contains(Prefab))
		{
			// The next prefab up our hierarchy is already implicitly selected, so don't go that far
			break;
		}

		if (Options.CanImplicitlySelect && !Options.CanImplicitlySelect(ToRawPtr(Prefab)))
		{
			// The caller vetoed climbing to this prefab, so stop here and keep the previous candidate
			break;
		}

		EntityToSelect = Prefab;
	}

	// Selection only moves further when access specifiers are enforced from a known scope
	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (Options.EditingScopeRow == InvalidRowHandle || Storage == nullptr
		|| !EntityEditor::AccessSpecifier::AreAccessSpecifiersEnforced(*Storage, Options.EditingScopeRow))
	{
		return EntityToSelect;
	}

	// Walk up the parents to the nearest readable one. The prefab root is always readable since it can't 
	// be placed without read and construct access.
	TArray<verse::entity*> Candidates = { EntityToSelect };
	for (verse::entity* Parent = EntityToSelect->GetParentNative();
		Candidates.Last() != PrefabRoot && Parent != nullptr && !Parent->IsRootEntity();
		Parent = Parent->GetParentNative())
	{
		if (Options.CanImplicitlySelect && !Options.CanImplicitlySelect(Parent))
		{
			break;
		}

		Candidates.Add(Parent);
	}

	verse::entity* const Result = SceneGraphEditorUtilLocals::FindNearestReachableCandidate(*Storage, Candidates, Options.EditingScopeRow);

	ensureMsgf(Result || Candidates.Last() != PrefabRoot,
		TEXT("GetHierarchyEntityToSelect reached the prefab root without finding anything readable"));

	return Result;
}


void UE::SceneGraphEditorUtil::SyncProxyActorTransform(verse::component* Component)
{
	if (!Component)
	{
		return;
	}
	verse::entity* Entity = Component->GetEntity();
	if (!Entity)
	{
		return;
	}
	ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActor(Entity);
	AEntityProxyActor* ProxyActor = LevelEntity ? LevelEntity->GetEntityProxyFromEntity(Entity) : nullptr;
	if (!ProxyActor)
	{
		return;
	}
	ProxyActor->UpdateTransformFromEntity(0.f);
}


bool UE::SceneGraphEditorUtil::ForEachSelectedComponentInTEDS(TFunctionRef<void(TNotNull<verse::component*> Component)> Callback, const FName& SelectionSet)
{
	return ForEachSelectedComponentInTEDS(
		[&Callback](TNotNull<verse::component*> Component, UE::Editor::DataStorage::RowHandle RowHandle) { Callback(Component); },
		SelectionSet);

}

bool UE::SceneGraphEditorUtil::ForEachSelectedComponentInTEDS(TFunctionRef<void(TNotNull<verse::component*> Component, UE::Editor::DataStorage::RowHandle RowHandle)> Callback, const FName& SelectionSet)
{
	using namespace UE::Editor::DataStorage::Queries;

	ICoreProvider* const DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!DataStorage)
	{
		return false;
	}

	static QueryHandle Query = InvalidQueryHandle;
	if (Query == InvalidQueryHandle)
	{
		Query = DataStorage->RegisterQuery(
			Select()
			.ReadOnly<FTypedElementUObjectColumn, FTypedElementSelectionColumn>()
			.Where()
			.All<FEntityComponentTag>()
			.Compile());
	}

	if (Query == InvalidQueryHandle)
	{
		return false;
	}

	const FQueryResult QueryResult = DataStorage->RunQuery(Query, CreateDirectQueryCallbackBinding([&Callback, SelectionSet](const IDirectQueryContext& Context, const FTypedElementUObjectColumn* Objects, const FTypedElementSelectionColumn* SelectionColumns)
	{
		const uint32 RowCount = Context.GetRowCount();
		const TConstArrayView<const UE::Editor::DataStorage::RowHandle> RowHandles = Context.GetRowHandles();

		for (uint32 RowIndex = 0; RowIndex < RowCount; ++RowIndex)
		{
			verse::component* const Component = Cast<verse::component>(Objects[RowIndex].Object);
			if (ensure(Component)) // Our query should only get selected core entity component objects
			{
				if (SelectionColumns[RowIndex].SelectionSet == SelectionSet)
				{
					Callback(Component, RowHandles[RowIndex]);
				}
			}
		}
	}));

	return QueryResult.Completed == FQueryResult::ECompletion::Fully;
}

void UE::SceneGraphEditorUtil::GetOverrideDescriptorsForProperty(TNonNullPtr<UObject> InInstance, TArrayView<const FPropertyVisitorInfo> InPropertyPath, EOverrideDescsOptions InOptions, TArray<FOverrideDesc>& OutOverridesDescs)
{
	check(InPropertyPath.Num() > 0);

	// The leaf property is the last element in the path (e.g. the field inside a struct).
	const FProperty* InProperty = InPropertyPath.Last().Property;

	// Determine if this is a container holding instanced objects, so we can emit
	// Add/Remove descriptors for individual elements. 
	FArrayProperty* ArrayProperty = CastField<FArrayProperty>(const_cast<FProperty*>(InProperty));
	FMapProperty* MapProperty = ArrayProperty ? nullptr : CastField<FMapProperty>(const_cast<FProperty*>(InProperty));
	FObjectProperty* InnerObjectProperty = nullptr;
	if (ArrayProperty)
	{
		InnerObjectProperty = CastField<FObjectProperty>(ArrayProperty->Inner);
	}
	else if (MapProperty)
	{
		InnerObjectProperty = CastField<FObjectProperty>(MapProperty->ValueProp);
	}

	// Convert the full property path to an FArchiveSerializedPropertyChain so that properties
	// nested inside struct members are looked up correctly in the overridden property hierarchy.
	const FArchiveSerializedPropertyChain Chain = FPropertyVisitorPath(InPropertyPath).ToSerializedPropertyChain();

	// Returns the data pointer of the struct/object that directly owns the leaf property on Obj.
	// For top-level properties (path length 1) this is the UObject itself. For struct-nested
	// properties we resolve the parent path (all but the last element) to reach the struct instance.
	// Called per-object in the archetype chain so each archetype gets its own resolved pointer.
	auto GetContainerData = [&InPropertyPath](UObject* Obj) -> void*
	{
		if (InPropertyPath.Num() == 1)
		{
			return Obj;
		}
		return FPropertyVisitorPath(InPropertyPath.LeftChop(1)).GetPropertyDataPtr(Obj);
	};

	UObject* CurrentObject = InInstance;
	while (CurrentObject)
	{
		if (const FOverriddenPropertySet* OverridenPropertySet = FOverridableManager::Get().GetOverriddenProperties(CurrentObject))
		{
			if (const FOverriddenPropertyNode* Node = OverridenPropertySet->GetOverriddenPropertyNode(&Chain))
			{
				OutOverridesDescs.Emplace(FOverrideDesc{CurrentObject, InProperty, Node->GetOperation(), nullptr});

				if (InnerObjectProperty)
				{
					auto FindObject = [ArrayProperty, MapProperty, InnerObjectProperty, &GetContainerData](UObject* InOwner, FOverriddenPropertyNodeID FindNodeID) -> UObject*
					{
						void* ContainerData = GetContainerData(InOwner);
						if (ArrayProperty)
						{
							FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(ContainerData));
							for (int32 i = 0; i < ArrayHelper.Num(); ++i)
							{
								if (UObject* Item = InnerObjectProperty->GetObjectPropertyValue(ArrayHelper.GetElementPtr(i)))
								{
									if (FindNodeID == FOverriddenPropertyNodeID(Item))
									{
										return Item;
									}
								}
							}
						}
						else if (MapProperty)
						{
							FScriptMapHelper MapHelper(MapProperty, MapProperty->ContainerPtrToValuePtr<void>(ContainerData));
							const int32 InternalIndex = FindNodeID.ToMapInternalIndex(MapHelper);
							if (MapHelper.IsValidIndex(InternalIndex))
							{
								return InnerObjectProperty->GetObjectPropertyValue(MapHelper.GetValuePtr(InternalIndex));
							}
						}
						return nullptr;
					};

					for (const FOverriddenPropertyNode& SubNode : Node->GetSubPropertyNodes())
					{
						if (SubNode.GetOperation() == EOverriddenPropertyOperation::Add)
						{
							UObject* SubObject = FindObject(CurrentObject, SubNode.GetNodeID());
							OutOverridesDescs.Emplace(FOverrideDesc{CurrentObject, InProperty, EOverriddenPropertyOperation::Add, SubObject});
						}
						else if (SubNode.GetOperation() == EOverriddenPropertyOperation::Remove)
						{
							UObject* SubObject = FindObject(CurrentObject->GetArchetype(), SubNode.GetNodeID());
							OutOverridesDescs.Emplace(FOverrideDesc{CurrentObject, InProperty, EOverriddenPropertyOperation::Remove, SubObject});
						}
					}
				}
			}
		}

		if (EnumHasAnyFlags(InOptions, EOverrideDescsOptions::MostDerivedOnly))
		{
			break;
		}

		CurrentObject = CurrentObject->GetArchetype();
	}
}

void UE::SceneGraphEditorUtil::GetOverrideDescriptorsForObject(TNonNullPtr<UObject> InInstance, EOverrideDescsOptions InOptions, TArray<FOverrideDesc>& OutOverridesDescs)
{
	UObject* CurrentObjectOwner = InInstance;
	TArray<TPair<int32, UObject*>> OwnerStack;

	auto VisitFunc = [&OutOverridesDescs, InOptions, &OwnerStack, &CurrentObjectOwner](const FPropertyVisitorContext& Context) -> EPropertyVisitorControlFlow
	{
		// Unwind the owner stack as the path contracts
		while (OwnerStack.Num() && Context.Path.Num() <= OwnerStack.Top().Key)
		{
			CurrentObjectOwner = OwnerStack.Pop().Value;
		}

		const FProperty* Property = Context.Path.Top().Property;

		if (EnumHasAnyFlags(InOptions, EOverrideDescsOptions::EditablesOnly) && !Property->HasAnyPropertyFlags(CPF_Edit | CPF_InstancedReference | CPF_ContainsInstancedReference))
		{
			return EPropertyVisitorControlFlow::StepOver;
		}

		// Pass the path relative to CurrentObjectOwner: chop the prefix that leads to this sub-object
		// so that the chain matches the node IDs in CurrentObjectOwner's FOverriddenPropertySet.
		// OwnerStack.Top().Key records the path depth when we entered the current sub-object,
		// which is 0 for the root object (empty stack).
		const int32 OwnerPathOffset = OwnerStack.IsEmpty() ? 0 : OwnerStack.Top().Key;
		const TArrayView<const FPropertyVisitorInfo> OwnerRelativePath = TArrayView<const FPropertyVisitorInfo>(Context.Path.GetPath()).RightChop(OwnerPathOffset);
		GetOverrideDescriptorsForProperty(CurrentObjectOwner, OwnerRelativePath, InOptions, OutOverridesDescs);

		if (const FObjectProperty* ObjProp = CastField<FObjectProperty>(Property))
		{
			if (ObjProp->HasAnyPropertyFlags(CPF_InstancedReference) && EnumHasAnyFlags(InOptions, EOverrideDescsOptions::IncludeOwnedSubObjects))
			{
				if (UObject* SubObject = ObjProp->GetObjectPropertyValue(Context.Data.PropertyData))
				{
					OwnerStack.Push({ Context.Path.Num(), CurrentObjectOwner });
					CurrentObjectOwner = SubObject;
					return EPropertyVisitorControlFlow::StepInto;
				}
			}
			return EPropertyVisitorControlFlow::StepOver;
		}

		return EPropertyVisitorControlFlow::StepInto;
	};

	InInstance->GetClass()->Visit(InInstance, VisitFunc);
}

void UE::SceneGraphEditorUtil::LogOverrides(TNonNullPtr<UObject> InObject, EOverrideDescsOptions InOptions)
{
	TArray<FOverrideDesc> Descs;
	GetOverrideDescriptorsForObject(InObject, InOptions, Descs);

	LOG_SCOPE_VERBOSITY_OVERRIDE(LogSceneGraph, ELogVerbosity::Log);
	
	UE_LOGF(LogSceneGraph, Log, "=== Overrides for %ls ===", *InObject->GetFullName());

	for (FOverrideDesc& Desc : Descs)
	{
		if (Desc.Operation == EOverriddenPropertyOperation::Modified || 
			Desc.Operation == EOverriddenPropertyOperation::Replace)
		{
			UE_LOGF(LogSceneGraph, Log, "Property %ls (%ls) overridden (%ls) in object %ls", *GetUserFacingPropertyDisplayName(Desc.Property), *Desc.Property->GetCPPType(nullptr, 0), *GetOverriddenOperationString(Desc.Operation), *Desc.Object->GetFullName());
		}

		if (Desc.Operation == EOverriddenPropertyOperation::Add)
		{
			UE_LOGF(LogSceneGraph, Log, "    => Added subobject %ls in object %ls",   *GetFullNameSafe(Desc.SubObject.Get()), *Desc.Object->GetFullName());
		}
		else if (Desc.Operation == EOverriddenPropertyOperation::Remove)
		{
			UE_LOGF(LogSceneGraph, Log, "    => Removed subobject %ls in object %ls", *GetFullNameSafe(Desc.SubObject.Get()), *Desc.Object->GetFullName());
		}		
	}
	
}

namespace UE::SceneGraphEditorUtilLocals
{
	FName GetLocalTransformPropertyName()
	{
		static const FName Name = ::Verse::Names::VersePropToUEFName(TEXT("LocalTransformInternal"));
		return Name;
	}

	// Root placement is not an override, and the gizmo overrides the whole transform, so scale is checked by value.
	bool HasUserFacingRootTransformOverride(TNotNull<verse::transform_component*> Transform)
	{
		// Placement lives in LocalTransformInternal; any other editable field (Origin) is still an override.
		const FName LocalTransformName = GetLocalTransformPropertyName();
		auto PropertyPredicate = [LocalTransformName](TNotNull<const FProperty*> Property)
			{
				return Property->HasAllPropertyFlags(CPF_Edit) && Property->GetFName() != LocalTransformName;
			};
		if (FOverridableManager::Get().GetOverriddenState(Transform, PropertyPredicate, {}, nullptr, /*bSkipAddedState*/ true) != EOverriddenState::NoOverrides)
		{
			return true;
		}
		// Direct: skips the origin heal; FVVector3::operator== is not linkable from this module.
		const verse::transform_component* Archetype = Cast<verse::transform_component>(Transform->GetArchetype());
		return Archetype && Transform->GetLocalFTransformDirect().GetScale3D() != Archetype->GetLocalFTransformDirect().GetScale3D();
	}

	verse::transform_component* GetPrefabInstanceRootTransform(TNotNull<verse::entity*> Entity)
	{
		return UE::SceneGraphUtil::IsPrefabInstanceRoot(Entity) ? Entity->GetComponentByType<verse::transform_component>() : nullptr;
	}

	// Unlike UE::SceneGraphUtil::IsPrefabInstance, requires an authored template class default in the archetype chain: a prefab
	// asset or a Verse-authored class. Native types are UVerseClass too (entity, level root); like EntityReplicationUtil, exclude both flags.
	bool IsPrefabInstanceMember(TNotNull<const verse::entity*> Entity)
	{
		for (const UObject* Archetype = Entity->GetArchetype(); Archetype; Archetype = Archetype->GetOuter())
		{
			if (Archetype->HasAnyFlags(RF_ClassDefaultObject))
			{
				UClass* ArchetypeClass = Archetype->GetClass();
				const UVerseClass* VerseClass = Cast<UVerseClass>(ArchetypeClass);
				return UE::SceneGraphUtil::GetPrefabType(ArchetypeClass) != UE::SceneGraphUtil::EPrefabType::NotPrefab || (VerseClass && !VerseClass->IsUHTNative() && !VerseClass->IsNativeBound());
			}
		}
		return false;
	}

	// An authored (not inherited) operation on the entity's OwnedEntities: the whole-property one, else any sub-node's that passes.
	bool HasAuthoredChildOperation(TNotNull<verse::entity*> Entity, TFunctionRef<bool(EOverriddenPropertyOperation)> SubOperationFilter)
	{
		FProperty* OwnedEntitiesProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName());
		if (!ensure(OwnedEntitiesProperty))
		{
			return false;
		}

		FPropertyVisitorPath Path;
		Path.Push(FPropertyVisitorInfo(OwnedEntitiesProperty));
		bool bInherited = false;
		const FOverriddenPropertyNode* Node = nullptr;
		const EOverriddenPropertyOperation Operation = FOverridableManager::Get().GetOverriddenPropertyOperation(Entity, Path, &bInherited, &Node);
		if (Operation == EOverriddenPropertyOperation::None || bInherited)
		{
			return false;
		}
		if (Operation != EOverriddenPropertyOperation::Modified)
		{
			return true;
		}
		return Node && Node->GetSubPropertyNodes().ContainsByPredicate([&SubOperationFilter](const FOverriddenPropertyNode& SubNode)
			{
				return SubOperationFilter(SubNode.GetOperation());
			});
	}
} // namespace UE::SceneGraphEditorUtilLocals

bool UE::SceneGraphEditorUtil::ShouldShowUserFacingOverrides(TNotNull<const UObject*> Object)
{
	using namespace UE::SceneGraphEditorUtilLocals;

	for (const UObject* Current = Object; Current; Current = Current->GetOuter())
	{
		if (const verse::component* Component = Cast<const verse::component>(Current))
		{
			// An added plain entity's components show nothing; an added prefab instance is an instance in its own right.
			const verse::entity* Entity = Component->GetEntity();
			return Entity && !Entity->HasAnyFlags(RF_Transient) && IsPrefabInstanceMember(Entity);
		}
		if (const verse::entity* Entity = Cast<const verse::entity>(Current))
		{
			// Transient entities are editor scaffolding, e.g. the edit-in-place temp parent.
			if (Entity->HasAnyFlags(RF_Transient))
			{
				return false;
			}
			// An added entity is not instanced from the prefab; its add is an override of its parent.
			const verse::entity* Parent = Entity->GetParentNative();
			return IsPrefabInstanceMember(Entity) || (Parent && IsPrefabInstanceMember(Parent));
		}
	}
	// Not scene graph data: leave whatever the engine shows for it alone.
	return true;
}

EOverriddenState UE::SceneGraphEditorUtil::GetDisplayedOverriddenState(TNotNull<const UObject*> EntityOrComponent)
{
	using namespace UE::Editor::DataStorage;

	const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* DataStorageCompatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!DataStorage || !DataStorageCompatibility)
	{
		return EOverriddenState::NoOverrides;
	}
	const RowHandle Row = DataStorageCompatibility->FindRowWithCompatibleObject(static_cast<const UObject*>(EntityOrComponent));
	const FUserFacingOverrideColumn* Column = DataStorage->GetColumn<FUserFacingOverrideColumn>(Row);
	return Column ? Column->UserFacingOverriddenState : EOverriddenState::NoOverrides;
}

EOverriddenState UE::SceneGraphEditorUtil::GetUserFacingOverriddenState(TNotNull<verse::component*> Component)
{
	using namespace UE::SceneGraphEditorUtilLocals;

	if (!ShouldShowUserFacingOverrides(Component))
	{
		return EOverriddenState::NoOverrides;
	}

	// An instance root's transform never reports Added: its add is prefab composition, not placement.
	verse::transform_component* Transform = Cast<verse::transform_component>(static_cast<verse::component*>(Component));
	if (Transform && UE::SceneGraphUtil::IsPrefabInstanceRoot(Component->GetEntityChecked()))
	{
		return HasUserFacingRootTransformOverride(Transform) ? EOverriddenState::HasOverrides : EOverriddenState::NoOverrides;
	}

	return FOverridableManager::Get().GetOverriddenState(Component, [](TNotNull<const FProperty*> Property)
		{
			return Property->HasAllPropertyFlags(CPF_Edit);
		});
}

bool UE::SceneGraphEditorUtil::HasUserFacingChildStructuralChange(TNotNull<verse::entity*> Entity)
{
	return UE::SceneGraphEditorUtilLocals::HasAuthoredChildOperation(Entity, [](EOverriddenPropertyOperation Operation)
		{
			return Operation == EOverriddenPropertyOperation::Add ||
				Operation == EOverriddenPropertyOperation::Remove ||
				Operation == EOverriddenPropertyOperation::Replace;
		});
}

bool UE::SceneGraphEditorUtil::HasUserFacingRemovedChild(TNotNull<verse::entity*> Entity)
{
	return UE::SceneGraphEditorUtilLocals::HasAuthoredChildOperation(Entity, [](EOverriddenPropertyOperation Operation)
		{
			return Operation == EOverriddenPropertyOperation::Remove;
		});
}

EOverriddenState UE::SceneGraphEditorUtil::GetUserFacingOverriddenState(TNotNull<verse::entity*> Entity)
{
	if (!ShouldShowUserFacingOverrides(Entity))
	{
		return EOverriddenState::NoOverrides;
	}
	// OwnedEntities is not CPF_Edit and not named here, so child entities do not count; see FUserFacingOverrideColumn.
	auto PropertyPredicate = [](TNotNull<const FProperty*> Property)
		{
			return Property->HasAllPropertyFlags(CPF_Edit) ||
				Property->GetFName() == verse::entity::GetComponentsPropertyFName();
		};
	// Root placement is not an override: the root's own transform is excluded here, HasUserFacingRootTransformOverride decides.
	verse::transform_component* RootTransform = UE::SceneGraphEditorUtilLocals::GetPrefabInstanceRootTransform(Entity);
	auto SubObjectPredicate = [RootTransform](TNotNull<const UObject*> SubObject)
		{
			return SubObject != static_cast<const UObject*>(RootTransform) && !SubObject->IsA<verse::entity>();
		};
	// An add is recorded on the parent, so it is an override only when the parent is itself an instance member.
	const verse::entity* Parent = Entity->GetParentNative();
	const bool bSkipAddedState = !Parent || !UE::SceneGraphEditorUtilLocals::IsPrefabInstanceMember(Parent);
	const EOverriddenState State = FOverridableManager::Get().GetOverriddenState(Entity, PropertyPredicate, {}, nullptr, bSkipAddedState, SubObjectPredicate);
	if (State == EOverriddenState::NoOverrides && RootTransform && UE::SceneGraphEditorUtilLocals::HasUserFacingRootTransformOverride(RootTransform))
	{
		return EOverriddenState::HasOverrides;
	}
	return State;
}

void UE::SceneGraphEditorUtil::GetUserFacingOverrideDescriptors(TNotNull<verse::entity*> Entity, TArray<FOverrideDesc>& OutDescs, int32 MaxCount)
{
	if (!ShouldShowUserFacingOverrides(Entity))
	{
		return;
	}

	TArray<FOverrideDesc> RawDescs;
	GetOverrideDescriptorsForObject(Entity, EOverrideDescsOptions::IncludeOwnedSubObjects | EOverrideDescsOptions::MostDerivedOnly, RawDescs);

	verse::transform_component* RootTransform = UE::SceneGraphEditorUtilLocals::GetPrefabInstanceRootTransform(Entity);
	const verse::transform_component* TransformToSkip = RootTransform && !UE::SceneGraphEditorUtilLocals::HasUserFacingRootTransformOverride(RootTransform) ? RootTransform : nullptr;

	// A transform_component re-stamps cached world-space fields (Translation/Rotation/Quaternion/Scale/...) whenever
	// it OR a parent moves; only the relative LocalTransformInternal changing is a user-meaningful override of THIS
	// entity. Restricting transform overrides to it both collapses to a single line and stops a moved parent from
	// falsely flagging its children's transforms mirroring the icon, which doesn't light children of a moved parent.
	const FName LocalTransformName = UE::SceneGraphEditorUtilLocals::GetLocalTransformPropertyName();

	for (FOverrideDesc& Desc : RawDescs)
	{
		const UObject* Owner = Desc.Object.Get();
		// Keep only overrides recorded inside the inspected entity's OWN object tree. The descriptor walk also climbs
		// the archetype chain and surfaces the prefab's own composition owned by a foreign CDO (Default__Prefab_entity_C);
		// drop those. This works whether the inspected entity is a world instance or a prefab-editor CDO, unlike a blanket
		// IsTemplate() check (in the prefab editor everything is a template, which would drop the whole list).
		if (!Desc.Property || !Owner || Owner == TransformToSkip || !(Owner == Entity || Owner->IsIn(Entity)))
		{
			continue;
		}

		const FName PropName = Desc.Property->GetFName();
		bool bKeep;
		if (Cast<verse::transform_component>(Owner))
		{
			bKeep = PropName == LocalTransformName;
		}
		else if (PropName == verse::entity::GetComponentsPropertyFName() || PropName == verse::entity::GetOwnedEntitiesPropertyFName())
		{
			// A child/component add or remove. Confirm it was authored on this object, not prefab composition inherited
			// from an archetype (the walk stamps that onto nested instances), else every nested entity lists its components.
			FPropertyVisitorPath Path;
			Path.Push(FPropertyVisitorInfo(Desc.Property));
			bool bInherited = false;
			bKeep = FOverridableManager::Get().GetOverriddenPropertyOperation(Owner, Path, &bInherited) != EOverriddenPropertyOperation::None
				&& !bInherited;
		}
		else
		{
			bKeep = Desc.Property->HasAllPropertyFlags(CPF_Edit) && !Desc.Property->HasAnyPropertyFlags(CPF_EditConst); // EditConst = cached/derived
		}
		if (!bKeep)
		{
			continue;
		}
	
		OutDescs.Add(MoveTemp(Desc));
		if (OutDescs.Num() >= MaxCount)
		{
			return;
		}
	}
}

FString UE::SceneGraphEditorUtil::GetUserFacingPropertyDisplayName(TNotNull<const FProperty*> Property)
{
	// The transform override is recorded on the internal field; label it like the details panel does.
	if (Property->GetFName() == UE::SceneGraphEditorUtilLocals::GetLocalTransformPropertyName())
	{
		return TEXT("LocalTransform");
	}
	// Prefer the authored display name (Verse compiler / VNI binding metadata) — matches the details panel.
	if (const FString* DisplayName = Property->FindMetaData(TEXT("DisplayName")))
	{
		return *DisplayName;
	}
	const FString Raw = Property->GetName();
	return ::Verse::NameToShortName(Raw).Get(Raw);
}

bool UE::SceneGraphEditorUtil::ResetEntity(TNotNull<verse::entity*> Entity, bool bExcludeDescendants)
{
	FProperty* OwnedEntitiesProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName());
	FProperty* ComponentsProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName());
	FProperty* TransformProperty = verse::transform_component::StaticClass()->FindPropertyByName(UE::SceneGraphEditorUtilLocals::GetLocalTransformPropertyName());
	check(OwnedEntitiesProperty && ComponentsProperty && TransformProperty);
	
	TFunction<bool(TNotNull<const UObject*>)> ObjectPredicate;
	if (bExcludeDescendants)
	{
		ObjectPredicate = [Entity](TNotNull<const UObject*> Object)
			{
				// Only include the root entity and its non-entity subobjects (components).
				return Object == Entity || !Object->IsA<verse::entity>();
			};
	}
	
	const verse::transform_component* RootTransformComponent = Entity->GetComponentByType<verse::transform_component>();	
	auto PropertyPredicate = [OwnedEntitiesProperty, ComponentsProperty, RootTransformComponent, TransformProperty](TNotNull<const UObject*> Object, TNotNull<const FProperty*> Property)
		{
			if (Object == RootTransformComponent && Property == TransformProperty)
			{
				return false; // Don't reset the transform of the root.
			}
			
			if (Object->IsA<verse::entity>())
			{
				return Property == OwnedEntitiesProperty || Property == ComponentsProperty;
			}
			
			return Property->HasAnyPropertyFlags(CPF_Edit);
		};
	
	// Snapshot existing descendants before the reset so that we can properly identify and destroy
	// any removed entities within the undo transaction.
	TArray<TWeakObjectPtr<verse::entity>> DescendantsBeforeReset;
	FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&DescendantsBeforeReset](TNotNull<verse::entity*> Descendant)
	{
		DescendantsBeforeReset.Add(Descendant);
		return true;
	});

	bool bResult = OverrideOperations::ResetObjectTree(Entity, ObjectPredicate, PropertyPredicate);

	if (bResult)
	{
		if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Entity))
		{
			TSet<verse::entity*> OwnedAfterReset;
			FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&OwnedAfterReset](TNotNull<verse::entity*> Descendant)
			{
				OwnedAfterReset.Add(Descendant);
				return true;
			});
			// Destroy entities that the reset disconnected
			for (const TWeakObjectPtr<verse::entity>& PotentiallyRemovedWeak : DescendantsBeforeReset)
			{
				// Need to check for validity because a parent may have already destroyed it
				verse::entity* PotentiallyRemoved = PotentiallyRemovedWeak.Get();
				if (PotentiallyRemoved && !OwnedAfterReset.Contains(PotentiallyRemoved))
				{
					LevelEntityActor->DestroyEntity(PotentiallyRemoved);
				}
			}

			// Reconcile proxy actors for the surviving/restored entities.
			LevelEntityActor->SyncEntityProxies(); 
		}

		// Currently, we have to force a full refresh because of an issue in the outliner that happens when saving changes. See UE-193877.
		FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		if (TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule.GetLevelEditorInstance().Pin())
		{
			for (const TWeakPtr<ISceneOutliner>& SceneOutlinerPtr : LevelEditor->GetAllSceneOutliners())
			{
				if (TSharedPtr<ISceneOutliner> SceneOutliner = SceneOutlinerPtr.Pin())
				{
					SceneOutliner->FullRefresh();
				}
			}

			// Rebuilds the details panel, otherwise its reset-to-default arrows keep showing the pre-reset overrides.
			LevelEditorModule.BroadcastElementSelectionChanged(LevelEditor->GetElementSelectionSet(), /*bForceRefresh*/ true);
		}
	}
	return bResult;
}

verse::entity* UE::SceneGraphEditorUtil::BreakPrefab(TNotNull<verse::entity*> OldInstance)
{
	using namespace UE::SceneGraphEditorUtilLocals;	
	TNotNull<UClass*> OldClass = OldInstance->GetClass();
	TNotNull<UClass*> NewClass = verse::entity::StaticClass();
	if (OldClass == NewClass)
	{
		return OldInstance;
	}

	if (!OldClass->IsInBlueprint())
	{
		UE_LOGF(LogSceneGraph, Error, "Failed to break prefab '%ls': Root entity is not a prefab!", *OldInstance->GetName());
		return nullptr;
	}

	// A level entity is swapped through its actor and cannot be undone (see ReplaceLevelEntity); the generic path below would
	// demote it to a plain entity, recreate every entity in the level and only fix references inside the level package.
	if (OldClass->IsChildOf<verse::level_entity>())
	{
		UE_LOGF(LogSceneGraph, Error, "Failed to break prefab '%ls': A level entity can only be reset through Reset to Default Level Entity.", *OldInstance->GetName());
		return nullptr;
	}
	
	OverrideOperations::FReplaceObjectWithNewClassParams Params;
	if (!OverrideOperations::CanReplaceObjectWithNewClass(OldInstance, NewClass, Params))
	{
		UE_LOGF(LogSceneGraph, Error, "Failed to break prefab '%ls'.", *OldInstance->GetName());
		return nullptr;
	}

	// First, deselect all objects in our entity tree. Use TEv1 handles, so that undo/redo is supported.
	TSet<TNotNull<UObject*>> SelectedObjects;
	UTypedElementSelectionSet* SelectionSet = FindSelectionSetForEntityTree(SelectedObjects, OldInstance);
	if (SelectionSet && !SelectedObjects.IsEmpty())
	{
		constexpr bool bAllowCreate = false;
		TArray<FTypedElementHandle> SelectedHandles;
		GetTypedElementHandles(SelectedHandles, SelectedObjects, bAllowCreate);
		SelectionSet->DeselectElements(SelectedHandles, FTypedElementSelectionOptions());
	}
	
	// Move proxies out of the way so that they don't interfere.
	ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(OldInstance);
	if (SceneGraph::AreEntityProxyActorsEnabled() && LevelEntityActor)
	{
		ResetEntityProxyActors(LevelEntityActor, OldInstance);
	}
	
	// We want to receive the replaced objects to restore the selection.
	TMap<TNotNull<UObject*>, TNotNull<UObject*>> ReplacedObjects;
	Params.OutReplacedObjects = &ReplacedObjects;

	// Use the outermost package (level or CDO asset) for reference replacement.
	TNotNull<UObject*> Package = OldInstance->GetOutermost()->GetPackage();
	Params.SearchForRefReplacement = MakeArrayView(&Package, 1);
	
	// Remove and de-initialize the old entity if needed.
	verse::entity* Parent = OldInstance->GetParentNative();
	if (Parent)
	{
		// Theoretically, ReplaceObjectWithNewClass should be able to handle this already.
		// Practically, entity proxy actors get in the way.
		SceneGraphAPI::RemoveOwnedEntity(Parent, OldInstance);
	}

	// Replace the entity.
	verse::entity* NewInstance = Cast<verse::entity>(OverrideOperations::ReplaceObjectWithNewClass(OldInstance, NewClass, Params));
	if (!NewInstance)
	{
		if (Parent)
		{
			SceneGraphAPI::AddEntity(Parent, OldInstance);
		}
		return nullptr;
	}

	// Theoretically, SceneGraphAPI should already be doing this. Practically, this is needed for some updates e.g. in the Prefab Editor.
	if (LevelEntityActor)
	{
		LevelEntityActor->DestroyEntity(OldInstance);
	}
	
	// Add and initialize the new entity if needed.
	if (Parent)
	{
		SceneGraphAPI::AddEntity(Parent, NewInstance);
	}
	
	// Reselect objects that were selected.
	if (SelectionSet && !SelectedObjects.IsEmpty())
	{
		for (const auto& [OldObject, NewObject] : ReplacedObjects)
		{
			if (SelectedObjects.Remove(OldObject) > 0)
			{
				SelectedObjects.Add(NewObject);
			}
		}

		constexpr bool bAllowCreate = true;
		TArray<FTypedElementHandle> SelectedHandles;
		GetTypedElementHandles(SelectedHandles, SelectedObjects, bAllowCreate);
		SelectionSet->SelectElements(SelectedHandles, FTypedElementSelectionOptions());
	}
	
	RefreshEditor(NewInstance);
	return NewInstance;
}

TValueOrError<TNotNull<verse::entity*>, FText> UE::SceneGraphEditorUtil::ReplaceEntity(TNotNull<verse::entity*> Entity, TNotNull<TSubclassOf<verse::entity>> NewClass)
{
	using namespace UE::SceneGraphEditorUtilLocals;

	verse::entity* Parent = Entity->GetParentNative();
	ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Entity);
	FText Error;
	if (!Parent)
	{
		Error = FText::FromString(TEXT("Entity has no parent entity to be replaced under."));
	}
	else if (Entity->HasAnyFlags(RF_ClassDefaultObject))
	{
		// The Prefab Editor places the prefab's class default object in its preview world as the root entity.
		Error = FText::FromString(TEXT("Entity is a prefab's root entity."));
	}
	else if (!LevelEntityActor)
	{
		Error = FText::FromString(TEXT("Entity is not in a level with a LevelEntity actor."));
	}
	else
	{
		SceneGraphUtil::CanParentInstance(Parent, NewClass, &Error);
	}
	if (!Error.IsEmpty())
	{
		UE_LOGF(LogSceneGraph, Error, "Failed to replace entity '%ls' with an instance of '%ls': %ls", *Entity->GetName(), *NewClass->GetName(), *Error.ToString());
		return MakeError(MoveTemp(Error));
	}

	const FTransform OldGlobalTransform = SceneGraphAPI::GetGlobalFTransform(Entity);

	// Deselect the entity tree before it is destroyed, as its element handles die with it. Use TEv1 handles, so that undo/redo is supported.
	TSet<TNotNull<UObject*>> SelectedObjects;
	UTypedElementSelectionSet* SelectionSet = FindSelectionSetForEntityTree(SelectedObjects, Entity);
	if (SelectionSet && !SelectedObjects.IsEmpty())
	{
		constexpr bool bAllowCreate = false;
		TArray<FTypedElementHandle> SelectedHandles;
		GetTypedElementHandles(SelectedHandles, SelectedObjects, bAllowCreate);
		SelectionSet->DeselectElements(SelectedHandles, FTypedElementSelectionOptions());
	}

	LevelEntityActor->DestroyEntity(Entity, LevelEntityActor->GetEntityProxyFromEntity(Entity));

	TNotNull<verse::entity*> NewEntity = CreateChildEntityOfClass(Parent, NewClass);

	// Only override the elements of the transform that differ from the class defaults.
	const ETransformElements ChangedElements = GetChangedTransformElements(SceneGraphAPI::GetGlobalFTransform(NewEntity), OldGlobalTransform);
	if (ChangedElements != ETransformElements::None)
	{
		SceneGraphAPI::SetGlobalFTransform(NewEntity, OldGlobalTransform, ChangedElements);
	}

	// Selected descendants of the old tree have no counterpart in the fresh instance, so the new root stands in for all of them.
	if (SelectionSet && !SelectedObjects.IsEmpty())
	{
		TSet<TNotNull<UObject*>> NewObjects;
		NewObjects.Add(NotNullGet(NewEntity));

		constexpr bool bAllowCreate = true;
		TArray<FTypedElementHandle> NewHandles;
		GetTypedElementHandles(NewHandles, NewObjects, bAllowCreate);
		SelectionSet->SelectElements(NewHandles, FTypedElementSelectionOptions());
	}

	RefreshEditor(NewEntity);
	return MakeValue(NewEntity);
}

bool UE::SceneGraphEditorUtil::CanReplaceLevelEntity(TNotNull<const ULevel*> Level, FText* OutReason)
{
	const ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Level);
	return !LevelEntityActor || LevelEntityActor->CanReplaceLevelEntity(OutReason);
}

TNotNull<verse::level_entity*> UE::SceneGraphEditorUtil::ReplaceLevelEntity(TNotNull<ULevel*> Level, TNotNull<TSubclassOf<verse::level_entity>> NewClass)
{
	using namespace UE::SceneGraphEditorUtilLocals;

	TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(Level);
	TNotNull<verse::entity*> OldLevelEntity = LevelEntityActor->GetLevelEntity();
	if (OldLevelEntity->GetClass() == NotNullGet(NewClass).Get())
	{
		return CastChecked<verse::level_entity>(OldLevelEntity);
	}

	// Deselect the whole tree: the level entity's handle dies with it and the children leave the scene during the swap.
	TSet<TNotNull<UObject*>> SelectedObjects;
	UTypedElementSelectionSet* SelectionSet = FindSelectionSetForEntityTree(SelectedObjects, OldLevelEntity);
	if (SelectionSet && !SelectedObjects.IsEmpty())
	{
		constexpr bool bAllowCreate = false;
		TArray<FTypedElementHandle> SelectedHandles;
		GetTypedElementHandles(SelectedHandles, SelectedObjects, bAllowCreate);
		SelectionSet->DeselectElements(SelectedHandles, FTypedElementSelectionOptions());
	}

	TNotNull<verse::level_entity*> NewLevelEntity = LevelEntityActor->ReplaceLevelEntity(NewClass);

	// The old level entity was renamed aside and the new one took its name, so an undo would restore the old name onto a
	// clash and leave an entity that is no longer in the scene. The history is cleared instead, as a prefab compile does.
	if (GEditor && !GEditor->IsTransactionActive())
	{
		GEditor->ResetTransaction(LOCTEXT("ReplaceLevelEntityResetTransaction", "Replace Level Entity"));
	}

	// The level editor's Verse editing scope is rooted on the level entity's row, which went away with the old one.
	if (GEditor && Level->OwningWorld == GEditor->GetEditorWorldContext().World())
	{
		FModuleManager::GetModuleChecked<FEntityEditorModule>(TEXT("EntityEditor")).RefreshLevelEditorScopeRoot(Level->OwningWorld);
	}

	RefreshEditor(NewLevelEntity);
	return NewLevelEntity;
}

TNotNull<verse::entity*> UE::SceneGraphEditorUtil::CreateChildEntityOfClass(TNotNull<verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> EntityClass)
{
	FString EntityClassName = EntityClass->GetName();
	EntityClassName.RemoveFromEnd(TEXT("_C"));
	const FName EntityName = UE::EntityNameHelpers::MakeIncrementedEntityName(Parent, EntityClassName);
	TNotNull<verse::entity*> NewEntity = SceneGraphAPI::CreateEntity(Parent, EntityClass, EntityName);
	SceneGraphUtil::AddChildEntityComponents(NewEntity);
	return NewEntity;
}

#undef LOCTEXT_NAMESPACE // SceneGraphEditorUtil
