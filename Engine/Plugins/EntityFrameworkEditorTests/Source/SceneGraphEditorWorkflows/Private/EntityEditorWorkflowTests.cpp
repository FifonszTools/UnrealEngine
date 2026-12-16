// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if WITH_AUTOMATION_WORKER

#include "ActorFactories/ActorFactoryBasicShape.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Bounded.h"
#include "Components/AssetComponentHelpers.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "EditorModeManager.h"
#include "Elements/Framework/TypedElementCommonActions.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementWorldInterface.h"
#include "Entity.h"
#include "EntityPrefab.h"
#include "EntityProxyActor.h"
#include "EntityTypedElementSupport.h"
#include "Engine/World.h"
#include "ExecutionManager.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "ILevelEditor.h"
#include "Interfaces/IMainFrameModule.h"
#include "LevelEditor.h"
#include "LevelEditorViewport.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "ObjectTools.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "Selection.h"
#include "SLevelViewport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/EditorElementSubsystem.h"
#include "Templates/SharedPointer.h"
#include "TransformEntityComponent.h"
#include "Widgets/Docking/SDockTab.h"

#define LOCTEXT_NAMESPACE "EntityEditorWorkflowTests"

#define REQUIRE(expr) if (!(expr)) { \
	AddError(FString::Printf(TEXT("Test aborted - required expression is false: '%s'"), TEXT(#expr))); \
	return; }

namespace FEntityEditorWorkflowTests
{
	// All tests load real editor maps for isolation.  Each Describe's BeforeEach
	// loads the appropriate map; AfterEach reloads TestMapName to leave a clean
	// slate for the next test.
	const TCHAR* FullPackagePath = TEXT("Plugins/EntityFrameworkEditorTests/Content/SceneGraphEditorWorkflows");
	const TCHAR* TestMapName                   = TEXT("EntityEditorWorkflowTestLevel.umap");
	const TCHAR* TestMapWithEntityAndOwnedName = TEXT("EntityEditorWorkflowTest_EntityWithOwned.umap");

	namespace Helpers
	{
		template <typename Functor, typename ResultType = std::invoke_result_t<Functor>>
		TFuture<ResultType> ExecuteOnGameThread(Functor&& Function)
		{
			TPromise<ResultType> Promise;
			TFuture<ResultType> Future = Promise.GetFuture();
			auto FunctionWrapper = [MovedPromise = MoveTemp(Promise), Function]() mutable
			{
				if constexpr (std::is_void_v<ResultType>)
				{
					Function();
					MovedPromise.SetValue();
				}
				else
				{
					MovedPromise.SetValue(Function());
				}
			};
			if (!IsInGameThread())
			{
				::ExecuteOnGameThread(UE_SOURCE_LOCATION, MoveTemp(FunctionWrapper));
			}
			else
			{
				FunctionWrapper();
			}
			return Future;
		}

		template <typename Functor, typename ResultType = std::invoke_result_t<Functor>>
		ResultType ExecuteOnGameThread_Sync(Functor&& Function)
		{
			TFuture<ResultType> Future = ExecuteOnGameThread(MoveTemp(Function));
			return Future.Get();
		}

		void LoadMap(const TCHAR* MapName = TestMapName)
		{
			check(IsInGameThread());
			FString TestMapPath = FPaths::EngineDir() / FullPackagePath / MapName;
			FEditorFileUtils::LoadMap(TestMapPath, false, false);
		}

		UWorld* GetTestWorld()
		{
			return ExecuteOnGameThread_Sync([]() { return GWorld.GetReference(); });
		}

		TArray<TNotNull<verse::entity*>> GetRootEntityInstancesInWorld(const UWorld* World)
		{
			TArray<UObject*> AllObjects;
			constexpr bool bIncludeDerivedClasses = true;
			GetObjectsOfClass(verse::entity::StaticClass(), AllObjects, bIncludeDerivedClasses, RF_DefaultSubObject | RF_ArchetypeObject);

			TArray<TNotNull<verse::entity*>> Result;
			for (UObject* Obj : AllObjects)
			{
				TNotNull<verse::entity*> Entity = CastChecked<verse::entity>(Obj);
				if (World == Obj->GetWorld() && IsValid(Entity) && !Entity->IsRootEntity() && (!Entity->GetParentNative() || Entity->GetParentNative()->IsRootEntity()))
				{
					Result.Add(Entity);
				}
			}
			return Result;
		}

		int32 CountRootEntityInstanceInWorld(const UWorld* World)
		{
			return GetRootEntityInstancesInWorld(World).Num();
		}

		bool SelectEntityInEditor(TNotNull<verse::entity*> Entity, TNotNull<ALevelEntity*> LevelEntityActor)
		{
			GEditor->GetSelectedActors()->DeselectAll();
			UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(Entity);
			return true;
		}

		bool IsEntitySelectedInEditor(TNotNull<const verse::entity*> Entity)
		{
			const UTypedElementSelectionSet* SelectionSet = GEditor->GetSelectedActors()->GetElementSelectionSet();
			return SelectionSet->IsElementSelected(UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity), FTypedElementIsSelectedOptions());
		}

		bool DeleteSelectedElements(UWorld* World)
		{
			TSharedPtr<ILevelEditor> LevelEditor =
				FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetFirstLevelEditor();
			if (!LevelEditor)
			{
				return false;
			}

			UTypedElementCommonActions* CommonActions = LevelEditor->GetCommonActions();
			UTypedElementSelectionSet*  SelectionSet  = LevelEditor->GetMutableElementSelectionSet();
			if (!CommonActions || !SelectionSet)
			{
				return false;
			}

			FTypedElementDeletionOptions Options;
			Options.SetVerifyDeletionCanHappen(true)
				   .SetWarnAboutReferences(false)
				   .SetWarnAboutSoftReferences(false);

			return CommonActions->DeleteSelectedElements(SelectionSet, World, Options);
		}

		// Reads through the selection element, as the editor does when it places the pivot.
		FVector GetEntityPivotOffset(TNotNull<const verse::entity*> Entity)
		{
			FVector PivotOffset = FVector::ZeroVector;
			if (TTypedElement<ITypedElementWorldInterface> WorldElement = UTypedElementRegistry::GetInstance()->GetElement<ITypedElementWorldInterface>(UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity)))
			{
				WorldElement.GetPivotOffset(PivotOffset);
			}
			return PivotOffset;
		}
	}

	BEGIN_DEFINE_SPEC(FEntityEditorWorkflowTestFixture, "SceneGraph.EditorWorkflows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		// Viewport-dependent tests
		TArray<TSharedRef<SWindow>> HiddenWindows;
		TSharedPtr<SWindow>         MainWindow;

		TArray<UObject*> TempAssets;
		bool bPlacementFactoryCVarValue = false;

		verse::entity* CreateEntityInLevel(UWorld* World, verse::entity* Parent = nullptr, const FName& Name = NAME_None)
		{
			UE::SceneGraphUtil::FCreateEntityParams Params(World);
			if (Name != NAME_None) { Params.SetEntityName(Name); }
			if (Parent)             { Params.SetParentEntity(Parent); }
			return UE::SceneGraphUtil::CreateEntity(Params);
		}

		static void MakeUniqueAssetPath(const FString& BasePath, FString& OutPackageName, FString& OutAssetName)
		{
			OutAssetName   = OutAssetName + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			OutPackageName = BasePath / OutAssetName;
		}

	END_DEFINE_SPEC(FEntityEditorWorkflowTestFixture)

	void FEntityEditorWorkflowTestFixture::Define()
	{
		bEnableSkipIfError = true;

		// ----- Global setup / teardown ----------------------------------------

		BeforeEach([this]()
		{
			UE::SceneGraphUtil::SetIsEnforcingOneComponentOfAType(true);
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.CreateActorProxiesInEntityFactories")))
			{
				bPlacementFactoryCVarValue = CVar->GetBool();
				CVar->Set(UE::SceneGraph::AreEntityProxyActorsEnabled());
			}

		});

		AfterEach([this]()
		{
			GEditor->GetSelectedActors()->DeselectAll();

			for (UObject* Asset : TempAssets)
			{
				if (IsValid(Asset))
				{
					TArray<UObject*> ToDelete = {Asset};
					ObjectTools::ForceDeleteObjects(ToDelete, false);
				}
			}
			TempAssets.Empty();
		});

		AfterEach([this]()
		{
			UE::SceneGraphUtil::RestoreIsEnforcingOneComponentOfATypeDefaults();
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.CreateActorProxiesInEntityFactories")))
			{
				CVar->Set(bPlacementFactoryCVarValue);
			}
		});

		// ======================================================================
		// Entity Lifecycle
		//
		// Tests entity creation, undo, and redo against the real editor world.
		// Uses relative entity counts so the test is robust regardless of what
		// entities the base map happens to contain.
		// ======================================================================

		Describe("EntityLifecycle", [this]()
		{
			Describe("Create Entity Undo/Redo", [this]()
			{
				BeforeEach([this]() { Helpers::LoadMap(); });
				AfterEach([this]() { Helpers::LoadMap(); });

				It("Creating an entity adds it to the world as a root entity", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					const int32 CountBefore = Helpers::CountRootEntityInstanceInWorld(World);

					verse::entity* Entity = CreateEntityInLevel(World);
					REQUIRE(TestNotNull("Entity", Entity));

					TestEqual(TEXT("World has one more root entity after creation"), Helpers::CountRootEntityInstanceInWorld(World), CountBefore + 1);
				});

				It("Undoing entity creation removes the entity from the world", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					const int32 CountBefore = Helpers::CountRootEntityInstanceInWorld(World);

					{
						const FScopedTransaction Transaction(LOCTEXT("CreateEntity", "Create Entity"));
						verse::entity* Entity = CreateEntityInLevel(World);
						REQUIRE(TestNotNull("Entity", Entity));
					}

					REQUIRE(TestEqual(TEXT("One more entity before undo"), Helpers::CountRootEntityInstanceInWorld(World), CountBefore + 1));

					GEditor->UndoTransaction();

					TestEqual(TEXT("Back to original count after undo"), Helpers::CountRootEntityInstanceInWorld(World), CountBefore);
				});

				It("Redoing an undone entity creation restores the entity", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					const int32 CountBefore = Helpers::CountRootEntityInstanceInWorld(World);

					{
						const FScopedTransaction Transaction(LOCTEXT("CreateEntity", "Create Entity"));
						verse::entity* Entity = CreateEntityInLevel(World);
						REQUIRE(TestNotNull("Entity", Entity));
					}

					GEditor->UndoTransaction();
					REQUIRE(TestEqual(TEXT("Back to original count after undo"), Helpers::CountRootEntityInstanceInWorld(World), CountBefore));

					GEditor->RedoTransaction();

					TestEqual(TEXT("One more entity after redo"), Helpers::CountRootEntityInstanceInWorld(World), CountBefore + 1);
				});
			});

			// ======================================================================
			// Delete Entity Hierarchy
			//
			// Loads a map that has a root entity with at least one owned sub-entity
			// already set up correctly by the entity framework (not just a
			// level-hierarchy parent — the map establishes the real "owned" relation).
			// ======================================================================

			Describe("Delete Entity Hierarchy", [this]()
			{
				BeforeEach([this]() { Helpers::LoadMap(TestMapWithEntityAndOwnedName); });
				AfterEach([this]() { Helpers::LoadMap(); });

				It("Deleting a selected entity removes it and all its owned children", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));

					REQUIRE(TestTrue("Root entity selected", Helpers::SelectEntityInEditor(RootEntity, LevelEntityActor)));

					{
						const FScopedTransaction Transaction(LOCTEXT("DeleteEntities", "Delete Entities"));
						Helpers::DeleteSelectedElements(World);
					}

					TestEqual(TEXT("No root entities after deletion"), Helpers::CountRootEntityInstanceInWorld(World), 0);
				});

				It("Undoing entity deletion restores the entity and its owned children", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					const int32 OwnedCountBefore = RootEntity->GetEntities().Num();
					REQUIRE(TestTrue("Root entity has owned sub-entities", OwnedCountBefore > 0));

					REQUIRE(TestTrue("Root entity selected", Helpers::SelectEntityInEditor(RootEntity, LevelEntityActor)));

					{
						const FScopedTransaction Transaction(LOCTEXT("DeleteEntities", "Delete Entities"));
						Helpers::DeleteSelectedElements(World);
					}

					GEditor->UndoTransaction();

					TArray<TNotNull<verse::entity*>> Restored = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual(TEXT("One root entity restored after undo"), Restored.Num(), 1));
					TestEqual(TEXT("Owned sub-entities restored after undo"), Restored[0]->GetEntities().Num(), OwnedCountBefore);
				});

				It("Redoing an undone deletion removes the entity hierarchy again", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));

					REQUIRE(TestTrue("Root entity selected", Helpers::SelectEntityInEditor(RootEntity, LevelEntityActor)));

					{
						const FScopedTransaction Transaction(LOCTEXT("DeleteEntities", "Delete Entities"));
						Helpers::DeleteSelectedElements(World);
					}

					GEditor->UndoTransaction();
					GEditor->RedoTransaction();

					TestEqual(TEXT("No root entities after redo"), Helpers::CountRootEntityInstanceInWorld(World), 0);
				});

				It("Deleting a selected child entity selects its parent", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));
					verse::entity* ChildEntity = RootEntity->GetEntities()[0];

					REQUIRE(TestTrue("Child entity selected", Helpers::SelectEntityInEditor(ChildEntity, LevelEntityActor)));

					{
						const FScopedTransaction Transaction(LOCTEXT("DeleteEntities", "Delete Entities"));
						Helpers::DeleteSelectedElements(World);
					}

					TestTrue(TEXT("Parent selected after deleting its child"), Helpers::IsEntitySelectedInEditor(RootEntity));
				});

				It("Deleting a selected root entity does not select the level entity", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];

					REQUIRE(TestTrue("Root entity selected", Helpers::SelectEntityInEditor(RootEntity, LevelEntityActor)));

					{
						const FScopedTransaction Transaction(LOCTEXT("DeleteEntities", "Delete Entities"));
						Helpers::DeleteSelectedElements(World);
					}

					REQUIRE(TestEqual(TEXT("Root entity deleted"), Helpers::CountRootEntityInstanceInWorld(World), 0));
					TestEqual(TEXT("Nothing selected after deleting a root entity"), GEditor->GetSelectedActors()->GetElementSelectionSet()->GetNumSelectedElements(), 0);
				});
			});

			// ======================================================================
			// Reparent Entity
			//
			// Same map as Delete Entity Hierarchy — one root entity with at least one
			// owned sub-entity.  Tests that the reparent API moves the entity to the
			// level root and that undo/redo work correctly.
			// ======================================================================

			Describe("Reparent Entity", [this]()
			{
				BeforeEach([this]() { Helpers::LoadMap(TestMapWithEntityAndOwnedName); });
				AfterEach([this]() { Helpers::LoadMap(); });

				It("Moving an owned entity to the level root makes it a root entity", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));
					verse::entity* OwnedEntity = RootEntity->GetEntities()[0].Get();
					REQUIRE(TestNotNull("OwnedEntity", OwnedEntity));

					verse::entity* LevelRootEntity = LevelEntityActor->GetLevelEntity();
					REQUIRE(TestNotNull("LevelRootEntity", LevelRootEntity));

					{
						const FScopedTransaction Transaction(LOCTEXT("ReparentEntity", "Reparent Entity"));
						LevelEntityActor->Modify();
						OwnedEntity->Modify();
						LevelEntityActor->SetEntityParent(OwnedEntity, LevelRootEntity);
					}

					TestEqual(TEXT("Two root entities after reparenting"), Helpers::CountRootEntityInstanceInWorld(World), 2);
				});

				It("Undoing a reparent reverts the entity back to being owned", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));
					verse::entity* OwnedEntity = RootEntity->GetEntities()[0].Get();
					REQUIRE(TestNotNull("OwnedEntity", OwnedEntity));

					verse::entity* LevelRootEntity = LevelEntityActor->GetLevelEntity();
					REQUIRE(TestNotNull("LevelRootEntity", LevelRootEntity));

					{
						const FScopedTransaction Transaction(LOCTEXT("ReparentEntity", "Reparent Entity"));
						LevelEntityActor->Modify();
						OwnedEntity->Modify();
						LevelEntityActor->SetEntityParent(OwnedEntity, LevelRootEntity);
					}

					REQUIRE(TestEqual("Two root entities after reparent", Helpers::CountRootEntityInstanceInWorld(World), 2));

					GEditor->UndoTransaction();

					TArray<TNotNull<verse::entity*>> AfterUndo = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("One root entity after undo", AfterUndo.Num(), 1));
					TestTrue(TEXT("Owned sub-entity restored after undo"), AfterUndo[0]->GetEntities().Num() > 0);
				});

				It("Redoing a reparent makes the entity a root entity again", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

					TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
					REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
					verse::entity* RootEntity = RootEntities[0];
					REQUIRE(TestTrue("Root entity has owned sub-entities", RootEntity->GetEntities().Num() > 0));
					verse::entity* OwnedEntity = RootEntity->GetEntities()[0].Get();
					REQUIRE(TestNotNull("OwnedEntity", OwnedEntity));

					verse::entity* LevelRootEntity = LevelEntityActor->GetLevelEntity();
					REQUIRE(TestNotNull("LevelRootEntity", LevelRootEntity));

					{
						const FScopedTransaction Transaction(LOCTEXT("ReparentEntity", "Reparent Entity"));
						LevelEntityActor->Modify();
						OwnedEntity->Modify();
						LevelEntityActor->SetEntityParent(OwnedEntity, LevelRootEntity);
					}

					GEditor->UndoTransaction();
					GEditor->RedoTransaction();

					TestEqual(TEXT("Two root entities after redo"), Helpers::CountRootEntityInstanceInWorld(World), 2);
				});
			});

			// ======================================================================
			// Prefab Workflows
			// ======================================================================

			Describe("EntityLifecycle.Prefab Workflows", [this]()
			{
				BeforeEach([this]() { Helpers::LoadMap(); });
				AfterEach([this]() { Helpers::LoadMap(); });

				It("Can create a prefab asset from one or more selected entities", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					verse::entity* Entity = CreateEntityInLevel(World);
					REQUIRE(TestNotNull("Entity", Entity));

					TArray<TNotNull<verse::entity*>> EntitiesToConvert = { Entity };
					TestTrue(TEXT("CanCreatePrefabFromEntities returns true"), UE::SceneGraphUtil::CanCreatePrefabFromEntities(EntitiesToConvert));

					FString AssetName = TEXT("TestSaveAsPrefab");
					FString PackageName;
					MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);

					UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
					REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));
					TempAssets.Add(PrefabAsset);

					verse::entity* PrefabInstance = UE::SceneGraphUtil::CreatePrefabFromEntities(EntitiesToConvert, PrefabAsset);
					REQUIRE(TestNotNull("PrefabInstance", PrefabInstance));

					FAssetRegistryModule& AssetRegistryModule = FModuleManager::GetModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
					const FAssetData AssetData = AssetRegistryModule.Get().GetAssetByObjectPath(FSoftObjectPath(PrefabAsset));
					TestTrue(TEXT("Prefab is visible in the asset registry"), AssetData.IsValid());
				});

				It("Undo of creating a prefab from a child entity restores it under its parent with its transform", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					verse::entity* Parent = CreateEntityInLevel(World);
					REQUIRE(TestNotNull("Parent", Parent));
					verse::entity* Child = CreateEntityInLevel(World, Parent);
					REQUIRE(TestNotNull("Child", Child));

					verse::transform_component* ParentTransform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Parent);
					verse::transform_component* ChildTransform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child);
					REQUIRE(TestNotNull("ParentTransform", ParentTransform));
					REQUIRE(TestNotNull("ChildTransform", ChildTransform));
					ParentTransform->SetGlobalFTransform(FTransform(FRotator(0.0, 90.0, 0.0), FVector(100.0, 0.0, 0.0)));
					ChildTransform->SetLocalFTransform(FTransform(FRotator(0.0, 45.0, 0.0), FVector(0.0, 50.0, 0.0), FVector(2.0)));
					const FTransform ChildLocalTransform = ChildTransform->GetLocalFTransform();

					FString AssetName = TEXT("TestUndoCreatePrefab");
					FString PackageName;
					MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);
					UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
					REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));
					TempAssets.Add(PrefabAsset);

					verse::entity* Instance = UE::SceneGraphUtil::CreatePrefabFromEntity(Child, PrefabAsset);
					REQUIRE(TestNotNull("Instance", Instance));

					auto IsOwnedByParent = [Parent](const verse::entity* Entity)
					{
						return Entity->GetParentNative() == Parent && Parent->GetEntities().ContainsByPredicate([Entity](const TObjectPtr<verse::entity>& Owned) { return Owned == Entity; });
					};

					for (int32 Pass = 0; Pass < 2; ++Pass)
					{
						TestTrue(TEXT("The instance is under the parent"), IsValid(Instance) && IsOwnedByParent(Instance));
						TestTrue(TEXT("The instance is in the world"), Instance->GetWorld() == World);
						TestFalse(TEXT("The source entity is destroyed"), IsValid(Child));
						TestEqual(TEXT("The parent has one child"), Parent->GetEntities().Num(), 1);

						GEditor->UndoTransaction();

						TestFalse(TEXT("Undo removes the instance"), IsValid(Instance));
						REQUIRE(TestTrue(TEXT("Undo restores the source entity"), IsValid(Child)));
						TestTrue(TEXT("The source entity is back under the parent"), IsOwnedByParent(Child));
						TestTrue(TEXT("The source entity is in the world"), Child->GetWorld() == World);
						TestEqual(TEXT("The parent has one child after undo"), Parent->GetEntities().Num(), 1);
						TestTrue(TEXT("The source entity has its local transform back"), ChildTransform->GetLocalFTransform().Equals(ChildLocalTransform));
						TestTrue(TEXT("The source entity owns its transform component"), Child->GetComponentByType<verse::transform_component>() == ChildTransform);
						TestFalse(TEXT("The source entity's transform component is not an archetype"), ChildTransform->HasAnyFlags(RF_ArchetypeObject));

						GEditor->RedoTransaction();
					}

					TestTrue(TEXT("Redo restores the instance"), IsValid(Instance) && IsOwnedByParent(Instance));
					TestTrue(TEXT("The instance is in the world after redo"), Instance->GetWorld() == World);
					TestFalse(TEXT("The source entity is destroyed after redo"), IsValid(Child));
					TestEqual(TEXT("The parent has one child after redo"), Parent->GetEntities().Num(), 1);
				});

				It("Undo of creating a prefab clears the selection and redo selects the instance", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();
					verse::entity* Parent = CreateEntityInLevel(World);
					REQUIRE(TestNotNull("Parent", Parent));
					verse::entity* Child = CreateEntityInLevel(World, Parent);
					REQUIRE(TestNotNull("Child", Child));

					FString AssetName = TEXT("TestUndoCreatePrefabSelection");
					FString PackageName;
					MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);
					UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
					REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));
					TempAssets.Add(PrefabAsset);

					GEditor->GetSelectedActors()->DeselectAll();
					UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(Child);

					// Same order as the Create Prefab action: the source is deselected before the transaction opens.
					UE::SceneGraphEditorUtil::RemoveEntityFromLevelEditorSelection(Child, /*bDeselectChildren*/false);

					verse::entity* Instance = nullptr;
					{
						const FScopedTransaction Transaction(LOCTEXT("CreatePrefabAndSelect", "Create Prefab"));
						Instance = UE::SceneGraphUtil::CreatePrefabFromEntity(Child, PrefabAsset);
						REQUIRE(TestNotNull("Instance", Instance));
						UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(Instance);
					}

					const UTypedElementSelectionSet* SelectionSet = GEditor->GetSelectedActors()->GetElementSelectionSet();
					auto IsInSelectionSet = [SelectionSet](const verse::entity* Entity)
					{
						const FTypedElementHandle Handle = UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity);
						return Handle && SelectionSet->GetSelectedElementHandles().Contains(Handle);
					};
					auto IsMovable = [SelectionSet, World](const verse::entity* Entity)
					{
						const FTypedElementListRef Movable = UEditorElementSubsystem::GetEditorManipulableElements(UEditorElementSubsystem::GetEditorNormalizedSelectionSet(*SelectionSet), UE::Widget::WM_Translate, World);
						return Movable->Contains(UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity));
					};

					for (int32 Pass = 0; Pass < 2; ++Pass)
					{
						TestTrue(TEXT("The instance is in the selection set"), IsInSelectionSet(Instance));
						TestTrue(TEXT("The instance is movable"), IsMovable(Instance));
						TestEqual(TEXT("One element is selected"), SelectionSet->GetNumSelectedElements(), 1);

						GEditor->UndoTransaction();

						TestEqual(TEXT("Nothing is selected after undo"), SelectionSet->GetNumSelectedElements(), 0);

						GEditor->RedoTransaction();
					}

					TestTrue(TEXT("The instance is in the selection set after redo"), IsInSelectionSet(Instance));
					TestTrue(TEXT("The instance is movable after redo"), IsMovable(Instance));
				});

				It("Undo of creating a prefab from an entity saved as external files keeps its setting and flag consistent", [this]()
				{
					UWorld* World = Helpers::GetTestWorld();

					// A second entity makes the conversion group the selection first, which records the entities earlier.
					for (const bool bWithSibling : { false, true })
					{
						verse::entity* Parent = CreateEntityInLevel(World);
						REQUIRE(TestNotNull("Parent", Parent));
						verse::entity* Child = CreateEntityInLevel(World, Parent);
						REQUIRE(TestNotNull("Child", Child));
						UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Child, true);

						TArray<TNotNull<verse::entity*>> EntitiesToConvert = { Child };
						if (bWithSibling)
						{
							verse::entity* Sibling = CreateEntityInLevel(World, Parent);
							REQUIRE(TestNotNull("Sibling", Sibling));
							EntitiesToConvert.Add(Sibling);
						}

						FString AssetName = TEXT("TestUndoCreatePrefabExternalFiles");
						FString PackageName;
						MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);
						UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
						REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));
						TempAssets.Add(PrefabAsset);

						{
							// The Create Prefab action wraps the conversion in its own transaction.
							const FScopedTransaction Transaction(LOCTEXT("CreatePrefabExternalFiles", "Create Prefab"));
							REQUIRE(TestNotNull("Instance", UE::SceneGraphUtil::CreatePrefabFromEntities(EntitiesToConvert, PrefabAsset)));
						}

						GEditor->UndoTransaction();

						REQUIRE(TestTrue(TEXT("Undo restores the source entity"), IsValid(Child) && Child->GetParentNative() == Parent));
						TestEqual(TEXT("The external files setting matches the dynamic imports flag"), Child->GetSaveOwnedEntitiesAsExternalFiles(), Child->HasAnyFlags(RF_HasDynamicImports));
					}
				});

				It("Force-deleting a prefab asset succeeds without crashing", [this]()
				{
					// NOTE: We intentionally do NOT create a prefab instance in the world here.
					// Force-deleting a prefab while a live instance exists in the same world
					// causes a fatal Cast<nullptr> crash in UWorld::CleanupWorld because the
					// instance retains a now-dangling archetype pointer.  That is an engine-side
					// bug tracked separately.  This test validates the common (safe) path: a
					// prefab asset with no live instances can be force-deleted cleanly.
					//
					// Once the engine bug is fixed, replace this test with the commented-out
					// version below.
					FString AssetName = TEXT("TestDeletePrefabAsset");
					FString PackageName;
					MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);

					UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
					REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));

					TArray<UObject*> ToDelete = { PrefabAsset };
					const int32 DeletedCount = ObjectTools::ForceDeleteObjects(ToDelete, false);
					TestEqual(TEXT("Prefab asset was successfully force-deleted"), DeletedCount, 1);
				});

				// TODO: Re-enable once the engine bug is fixed.
				// Force-deleting a prefab while a live instance exists causes a fatal
				// Cast<nullptr> crash in UWorld::CleanupWorld (the instance retains a
				// now-dangling archetype pointer and the cleanup code does not null-check
				// before CastChecked<verse::entity>).
				//
				// It("Force-deleting a prefab while an instance exists in the world succeeds without crashing",
				// 	[this]()
				// {
				// 	UWorld* World = Helpers::GetTestWorld();
				// 	verse::entity* Entity = CreateEntityInLevel(World);
				// 	REQUIRE(TestNotNull("Entity", Entity));
				//
				// 	TArray<TNotNull<verse::entity*>> EntitiesToConvert = {Entity};
				// 	REQUIRE(TestTrue("Can create prefab",
				// 		UE::SceneGraphUtil::CanCreatePrefabFromEntities(EntitiesToConvert)));
				//
				// 	FString AssetName = TEXT("TestDeletePrefabWithInstance");
				// 	FString PackageName;
				// 	MakeUniqueAssetPath(TEXT("/Game"), PackageName, AssetName);
				//
				// 	UEntityPrefab* PrefabAsset = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, PackageName);
				// 	REQUIRE(TestNotNull("PrefabAsset", PrefabAsset));
				//
				// 	verse::entity* PrefabInstance =
				// 		UE::SceneGraphUtil::CreatePrefabFromEntities(EntitiesToConvert, PrefabAsset);
				// 	REQUIRE(TestNotNull("PrefabInstance", PrefabInstance));
				//
				// 	TArray<UObject*> ToDelete = {PrefabAsset};
				// 	const int32 DeletedCount  = ObjectTools::ForceDeleteObjects(ToDelete, false);
				// 	TestEqual(TEXT("Prefab asset was successfully force-deleted"), DeletedCount, 1);
				// });
			});

			// ======================================================================
			// Level Editor Viewport Tests
			//
			// These tests require a real FLevelEditorViewportClient and therefore
			// need a loaded map and proper editor window setup.
			// ======================================================================

			Describe("Level Editor Viewport", [this]()
			{
				BeforeEach([this]()
				{
					Helpers::LoadMap();

					IMainFrameModule& MainFrameModule = FModuleManager::LoadModuleChecked<IMainFrameModule>(TEXT("MainFrame"));

					TArray<TSharedRef<SWindow>> AllWindows;
					FSlateApplication::Get().GetAllVisibleWindowsOrdered(AllWindows);

					GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->CloseAllAssetEditors();

					MainWindow = MainFrameModule.GetParentWindow();
					HiddenWindows.Empty();

					for (TSharedRef<SWindow>& Window : AllWindows)
					{
						if (Window != MainWindow)
						{
							HiddenWindows.Add(Window);
							Window->HideWindow();
						}
					}

					FSlateApplication::Get().SetAllUserFocus(MainWindow);

					FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
					LevelEditorModule.GetLevelEditorTab()->ActivateInParent(ETabActivationCause::SetDirectly);
				});

				AfterEach([this]()
				{
					for (TSharedRef<SWindow>& Window : HiddenWindows)
					{
						Window->ShowWindow();
					}
					HiddenWindows.Empty();
					MainWindow = nullptr;

					Helpers::LoadMap();
				});

				// ==================================================================
				// Mirror Transform
				// ==================================================================

				Describe("Mirror Transform", [this]()
				{
					BeforeEach([this]()
					{
						Helpers::LoadMap(TestMapWithEntityAndOwnedName);
					});

					It("Mirroring an entity along X negates its X scale and adjusts its rotation", [this]()
					{
						UWorld* World = Helpers::GetTestWorld();
						TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
						REQUIRE(TestEqual("One root entity", RootEntities.Num(), 1));

						TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

						REQUIRE(TestTrue(TEXT("Has child entity to mirror"), RootEntities[0]->GetEntities().Num() > 0));
						verse::entity* EntityToMirror = RootEntities[0]->GetEntities()[0].Get();
						TestNotNull(TEXT("EntityToMirror"), EntityToMirror);
						if (!EntityToMirror)
						{
							return;
						}

						verse::transform_component* TransformComp = EntityToMirror->GetComponentByType<verse::transform_component>();
						REQUIRE(TestNotNull("TransformComp", TransformComp));

						const FVector RotInRads = FVector::DegreesToRadians(FVector(0.f, 0.f, 90.f));
						const FQuat InitialRot = FQuat::MakeFromLUFEuler({ RotInRads.Y, RotInRads.Z, RotInRads.X }).GetNormalized();

						FVTransform InitialTransform;
						InitialTransform.Rotation.Quaternion = InitialRot;
						TransformComp->SetGlobalTransform(InitialTransform);
						// SetGlobalTransform signals TransformChangedConnector which queues
						// UpdateTransformFromEntity (entity→proxy sync) in FExecutionManager.
						// Without flushing here the proxy actor still has its old transform when
						// MirrorSelectedElements runs, producing a mirrored result from the wrong
						// starting pose.
						// Do a complete entity proxy flush here to be sure.
						LevelEntityActor->SyncEntityProxies();

						REQUIRE(TestTrue("EntityToMirror selected", Helpers::SelectEntityInEditor(EntityToMirror, LevelEntityActor)));

						FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
						REQUIRE(TestNotNull("LevelEditorModule", LevelEditorModule));

						TSharedPtr<SLevelViewport> LevelViewport = LevelEditorModule->GetFirstActiveLevelViewport();
						REQUIRE(TestNotNull("LevelViewport", LevelViewport.Get()));

						FLevelEditorViewportClient& ViewportClient = LevelViewport->GetLevelViewportClient();

						{
							const FScopedTransaction Transaction(LOCTEXT("MirrorEntity", "Mirror Entity"));
							ViewportClient.MirrorSelectedElements(FVector(-1.f, 1.f, 1.f));
						}
						// MirrorSelectedElements moves the proxy actor (TransformUpdated → entity
						// updated immediately), but any resulting deferred connector work still
						// needs FExecutionManager::Execute() to be visible to GetGlobalTransform.
						FExecutionManager::Get().Execute();
						FSlateApplication::Get().Tick();

						const FVector MirroredRotInRads = FVector::DegreesToRadians(FVector(0.f, 0.f, -90.f));
						const FQuat ExpectedRot = FQuat::MakeFromLUFEuler({ MirroredRotInRads.Y, MirroredRotInRads.Z, MirroredRotInRads.X }).GetNormalized();

						const FQuat ActualRot = TransformComp->GetGlobalTransform().Rotation.Quaternion;
						TestTrue(TEXT("Rotation is mirrored correctly"), ActualRot.Equals(ExpectedRot));

						const FTransform ActualFTransform = UE::SceneGraphAPI::GetGlobalFTransform(EntityToMirror);
						TestNearlyEqual(TEXT("X scale is -1 after mirror"), ActualFTransform.GetScale3D().X, -1.0);
						TestNearlyEqual(TEXT("Y scale is unchanged after mirror"), ActualFTransform.GetScale3D().Y, 1.0);
						TestNearlyEqual(TEXT("Z scale is unchanged after mirror"), ActualFTransform.GetScale3D().Z, 1.0);

						{
							const FScopedTransaction Transaction(LOCTEXT("MirrorEntityAgain", "Mirror Entity (Revert)"));
							ViewportClient.MirrorSelectedElements(FVector(-1.f, 1.f, 1.f));
						}
						FExecutionManager::Get().Execute();
						FSlateApplication::Get().Tick();

						const FQuat RevertedRot = TransformComp->GetGlobalTransform().Rotation.Quaternion;
						TestTrue(TEXT("Second mirror restores the original rotation"), RevertedRot.Equals(InitialRot));
					});
				});
			});
		});		

		// ======================================================================
		// Transform
		//
		// Tests transforming an entity with its Transform Component
		// ======================================================================

		Describe("Transform", [this]()
		{
			BeforeEach([this]() { Helpers::LoadMap(TestMapWithEntityAndOwnedName); });
			AfterEach([this]() { Helpers::LoadMap(); });

			It("Entity Transform Undo/Redo", [this]()
			{
				UWorld* World = Helpers::GetTestWorld();
				TArray<TNotNull<verse::entity*>> RootEntities = Helpers::GetRootEntityInstancesInWorld(World);
				REQUIRE(TestEqual("Map has one root entity", RootEntities.Num(), 1));
				verse::entity* Entity = RootEntities[0];

				// Get the original transform to compare it after moving
				verse::transform_component* TransformComponent = Entity->GetComponentByType<verse::transform_component>();
				REQUIRE(TestNotNull("TransformComponent", TransformComponent));

				const FVVector3 OriginalTranslation = TransformComponent->GetGlobalTransform().Translation;
				const FVVector3 NewTranslation = FVVector3{ OriginalTranslation.Forward + 1.0, OriginalTranslation.Left + 1.0, OriginalTranslation.Up + 1.0 };
				FVTransform NewTransform = FVTransform{ NewTranslation, TransformComponent->GetGlobalTransform().Rotation, TransformComponent->GetGlobalTransform().Scale };

				// Move the entity and verify the initial move
				{
					const FScopedTransaction Transaction(LOCTEXT("MoveEntity", "Move Entity"));
					TransformComponent->Modify();
					TransformComponent->SetGlobalTransform(NewTransform);
				}
				REQUIRE(TestEqual("Initial move successful", TransformComponent->GetGlobalTransform().Translation, NewTranslation));

				// Undo and verify original location
				GEditor->UndoTransaction();
				REQUIRE(TestEqual("Undo move successful", TransformComponent->GetGlobalTransform().Translation, OriginalTranslation));

				// Redo and verify new location
				GEditor->RedoTransaction();
				REQUIRE(TestEqual("Redo move successful", TransformComponent->GetGlobalTransform().Translation, NewTranslation));
			});
		});

		Describe("Pivot Offset", [this]()
		{
			BeforeEach([this]() { Helpers::LoadMap(); });
			AfterEach([this]() { Helpers::LoadMap(); });

			It("Set as Pivot Offset and Reset Pivot Offset on several entities are each undone and redone in one step", [this]()
			{
				UWorld* World = Helpers::GetTestWorld();
				const FVector FirstLocation(100.0, 0.0, 0.0);
				const FVector SecondLocation(0.0, 100.0, 0.0);
				verse::entity* FirstEntity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(World).SetInitialTransform(FTransform(FirstLocation)));
				verse::entity* SecondEntity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(World).SetInitialTransform(FTransform(SecondLocation)));

				GEditor->GetSelectedActors()->DeselectAll();
				UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(FirstEntity);
				UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(SecondEntity);

				const FVector PivotLocation(50.0, 50.0, 50.0);
				GLevelEditorModeTools().SetPivotLocation(PivotLocation, /*bIncGridBase*/ false);
				GEditor->Exec(World, TEXT("ACTOR BAKEPREPIVOT"));
				REQUIRE(TestEqual("First pivot offset set", Helpers::GetEntityPivotOffset(FirstEntity), PivotLocation - FirstLocation));
				REQUIRE(TestEqual("Second pivot offset set", Helpers::GetEntityPivotOffset(SecondEntity), PivotLocation - SecondLocation));

				GEditor->Exec(World, TEXT("ACTOR UNBAKEPREPIVOT"));
				REQUIRE(TestEqual("First pivot offset reset", Helpers::GetEntityPivotOffset(FirstEntity), FVector::ZeroVector));
				REQUIRE(TestEqual("Second pivot offset reset", Helpers::GetEntityPivotOffset(SecondEntity), FVector::ZeroVector));

				for (int32 Pass = 0; Pass < 2; ++Pass)
				{
					GEditor->UndoTransaction();
					TestEqual("First pivot offset restored by undoing the reset", Helpers::GetEntityPivotOffset(FirstEntity), PivotLocation - FirstLocation);
					TestEqual("Second pivot offset restored by undoing the reset", Helpers::GetEntityPivotOffset(SecondEntity), PivotLocation - SecondLocation);

					GEditor->UndoTransaction();
					TestEqual("First pivot offset cleared by undoing the set", Helpers::GetEntityPivotOffset(FirstEntity), FVector::ZeroVector);
					TestEqual("Second pivot offset cleared by undoing the set", Helpers::GetEntityPivotOffset(SecondEntity), FVector::ZeroVector);

					GEditor->RedoTransaction();
					TestEqual("First pivot offset reapplied by redoing the set", Helpers::GetEntityPivotOffset(FirstEntity), PivotLocation - FirstLocation);
					TestEqual("Second pivot offset reapplied by redoing the set", Helpers::GetEntityPivotOffset(SecondEntity), PivotLocation - SecondLocation);

					GEditor->RedoTransaction();
					TestEqual("First pivot offset reset again by redoing the reset", Helpers::GetEntityPivotOffset(FirstEntity), FVector::ZeroVector);
					TestEqual("Second pivot offset reset again by redoing the reset", Helpers::GetEntityPivotOffset(SecondEntity), FVector::ZeroVector);
				}
			});
		});
	}
} // namespace FEntityEditorWorkflowTests

#undef REQUIRE
#undef LOCTEXT_NAMESPACE

#endif // WITH_AUTOMATION_WORKER
