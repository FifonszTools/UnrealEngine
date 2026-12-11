// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/Level.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "HAL/FileManager.h"
#include "LevelEntity.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "OverriddenObjectsExternalPackageHelpers.h"
#include "SceneGraphUtil.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"

BEGIN_DEFINE_SPEC(FExternalEntityPackageRoundTripTest,
	"SceneGraph.ExternalEntityPackages.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	FEntityTestHelpers::FEntityTestContext* TestContext = nullptr;
	UWorld* World = nullptr;
	verse::entity* LevelRoot = nullptr;
	verse::entity* Child = nullptr;
	TArray<FString> PretendSavedFiles;

	// Puts the package in the state a save leaves it in: the newly-created flag cleared and a file of its name on disk. The
	// file is empty, since a child of the transient test world cannot be saved for real, and the on-disk check behind the
	// newly-created decision only asks whether the file exists.
	void PretendSaved(UPackage* Package)
	{
		Package->ClearPackageFlags(PKG_NewlyCreated);
		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		ENTITY_TEST_TRUE("a file stands in for the saved package", FFileHelper::SaveStringToFile(FString(), *Filename));
		PretendSavedFiles.Add(Filename);
	}

	// The transient object left in an emptied package so that its file gets deleted on the next save
	static int32 CountDeletePlaceholders(const UPackage* Package)
	{
		int32 Count = 0;
		ForEachObjectWithPackage(Package, [Package, &Count](UObject* Object)
		{
			if (FExternalObjectsOverrideHelper::IsDeletePlaceholder(Object, Package))
			{
				++Count;
			}
			return true;
		});
		return Count;
	}

	verse::entity* CreateSibling()
	{
		UE::SceneGraphUtil::FCreateEntityParams Params(World, verse::entity::StaticClass());
		Params.EntityName = TEXT("Sibling");
		Params.ParentEntity = LevelRoot;
		return UE::SceneGraphUtil::CreateEntity(Params);
	}

	void SetParentInTransaction(verse::entity* Entity, verse::entity* NewParent)
	{
		GEditor->BeginTransaction(FText::FromString(TEXT("ExternalEntityPackageTests")));
		ALevelEntity::GetLevelEntityActorChecked(LevelRoot)->SetEntityParent(Entity, NewParent);
		GEditor->EndTransaction();
	}

	// Parent must have a package of its own, which adding then removing a transient entity under it must leave clean.
	void TestTransientEntityLeavesPackageClean(UWorld* InWorld, verse::entity* Parent)
	{
		ENTITY_TEST_NOT_NULL("the parent is created", Parent);
		ENTITY_TEST_TRUE("the parent has a package of its own", Parent->IsPackageExternal());
		UPackage* ParentPackage = Parent->GetPackage();
		ParentPackage->SetDirtyFlag(false);

		UE::SceneGraphUtil::FCreateEntityParams Params(InWorld, verse::entity::StaticClass());
		Params.EntityName = TEXT("TransientChild");
		Params.ParentEntity = Parent;
		Params.EntityFlags = RF_Transient;
		verse::entity* TransientChild = UE::SceneGraphUtil::CreateEntity(Params);
		ENTITY_TEST_NOT_NULL("the transient entity is created", TransientChild);
		ENTITY_TEST_FALSE("adding a transient entity leaves the package clean", ParentPackage->IsDirty());

		ENTITY_TEST_TRUE("the transient entity is removed", UE::SceneGraphAPI::RemoveOwnedEntity(Parent, TransientChild));
		ENTITY_TEST_FALSE("removing a transient entity leaves the package clean", ParentPackage->IsDirty());

		// A saved entity stored in the same file must dirty it, or the two checks above prove nothing.
		Params.EntityName = TEXT("SavedChild");
		Params.EntityFlags = RF_NoFlags;
		UE::SceneGraphUtil::CreateEntity(Params);
		ENTITY_TEST_TRUE("adding a saved entity dirties the package", ParentPackage->IsDirty());
	}
END_DEFINE_SPEC(FExternalEntityPackageRoundTripTest)

void FExternalEntityPackageRoundTripTest::Define()
{
	// Turning a root's external files off and back on before saving is what a level entity swap does around its
	// re-parenting, and what a user gets from toggling the storage mode twice in one session.
	Describe("Switching owned entities to internal files and back before a save", [this]()
	{
		BeforeEach([this]()
		{
			TestContext = new FEntityTestHelpers::FEntityTestContext();
			World = TestContext->TestWorld;
			LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, true);

			UE::SceneGraphUtil::FCreateEntityParams Params(World, verse::entity::StaticClass());
			Params.EntityName = TEXT("Child");
			Params.ParentEntity = LevelRoot;
			Child = UE::SceneGraphUtil::CreateEntity(Params);
		});

		AfterEach([this]()
		{
			// Undo entries reference objects in the test world and must go before it does
			GEditor->ResetTransaction(FText::FromString(TEXT("ExternalEntityPackageTests teardown")));
			delete TestContext;
			TestContext = nullptr;
			World = nullptr;
			LevelRoot = nullptr;
			Child = nullptr;
			for (const FString& Filename : PretendSavedFiles)
			{
				IFileManager::Get().Delete(*Filename);
			}
			PretendSavedFiles.Empty();
		});

		It("keeps a never-saved child in a package of the same name", [this]()
		{
			ENTITY_TEST_TRUE("the child starts out externally packaged", Child->IsPackageExternal());
			const FString PackageName = Child->GetPackage()->GetName();

			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, false);
			ENTITY_TEST_FALSE("the child moved into the world package", Child->IsPackageExternal());

			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, true);
			ENTITY_TEST_TRUE("the child is externally packaged again", Child->IsPackageExternal());
			ENTITY_TEST_EQUAL("the package name is unchanged", Child->GetPackage()->GetName(), PackageName);
			ENTITY_TEST_FALSE("the reused package is not garbage", Child->GetPackage()->HasAnyFlags(RF_MirroredGarbage));
			ENTITY_TEST_TRUE("a package that never reached disk still counts as newly created", Child->GetPackage()->HasAnyPackageFlags(PKG_NewlyCreated));
			ENTITY_TEST_EQUAL("no delete placeholder is left in the package", CountDeletePlaceholders(Child->GetPackage()), 0);
		});

		It("revives the package of a child that is on disk instead of flagging it newly created", [this]()
		{
			UPackage* ChildPackage = Child->GetPackage();
			PretendSaved(ChildPackage);

			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, false);
			ENTITY_TEST_FALSE("the child moved into the world package", Child->IsPackageExternal());
			ENTITY_TEST_EQUAL("the package holds a delete placeholder so the file goes away on save", CountDeletePlaceholders(ChildPackage), 1);

			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, true);
			ENTITY_TEST_EQUAL("the child is back in the same package", Child->GetExternalPackage(), ChildPackage);
			ENTITY_TEST_EQUAL("the delete placeholder is gone", CountDeletePlaceholders(ChildPackage), 0);
			ENTITY_TEST_FALSE("a package on disk is not flagged newly created", ChildPackage->HasAnyPackageFlags(PKG_NewlyCreated));
			ENTITY_TEST_TRUE("the package is dirty so the child gets written back", ChildPackage->IsDirty());
		});

		It("gives a child moved away and back under the same parent its package back", [this]()
		{
			UPackage* ChildPackage = Child->GetPackage();
			PretendSaved(ChildPackage);

			UE::SceneGraphUtil::FCreateEntityParams Params(World, verse::entity::StaticClass());
			Params.EntityName = TEXT("Sibling");
			Params.ParentEntity = LevelRoot;
			verse::entity* Sibling = UE::SceneGraphUtil::CreateEntity(Params);
			ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActorChecked(LevelRoot);

			LevelEntityActor->SetEntityParent(Child, Sibling);
			ENTITY_TEST_TRUE("under the sibling the child lives in the sibling's file", Child->GetPackage() == Sibling->GetPackage());
			ENTITY_TEST_EQUAL("the old package holds a delete placeholder", CountDeletePlaceholders(ChildPackage), 1);

			LevelEntityActor->SetEntityParent(Child, LevelRoot);
			ENTITY_TEST_EQUAL("the child is back in its old package", Child->GetExternalPackage(), ChildPackage);
			ENTITY_TEST_EQUAL("the delete placeholder is gone", CountDeletePlaceholders(ChildPackage), 0);
			ENTITY_TEST_FALSE("a package on disk is not flagged newly created", ChildPackage->HasAnyPackageFlags(PKG_NewlyCreated));
		});

		It("leaves no delete placeholder behind when moving a child out of its saved package is undone", [this]()
		{
			UPackage* ChildPackage = Child->GetPackage();
			PretendSaved(ChildPackage);
			verse::entity* Sibling = CreateSibling();

			SetParentInTransaction(Child, Sibling);
			ENTITY_TEST_EQUAL("the old package holds a delete placeholder", CountDeletePlaceholders(ChildPackage), 1);

			ENTITY_TEST_TRUE("the move is undone", GEditor->UndoTransaction());
			ENTITY_TEST_EQUAL("the child is back in its own package", Child->GetExternalPackage(), ChildPackage);
			ENTITY_TEST_EQUAL("the delete placeholder went away with the undo", CountDeletePlaceholders(ChildPackage), 0);
		});

		It("keeps the old package's file marked for deletion when moving the child back is undone", [this]()
		{
			UPackage* ChildPackage = Child->GetPackage();
			PretendSaved(ChildPackage);
			verse::entity* Sibling = CreateSibling();

			SetParentInTransaction(Child, Sibling);
			SetParentInTransaction(Child, LevelRoot);
			ENTITY_TEST_EQUAL("the child took its old package back", Child->GetExternalPackage(), ChildPackage);
			ENTITY_TEST_EQUAL("the delete placeholder is gone", CountDeletePlaceholders(ChildPackage), 0);

			ENTITY_TEST_TRUE("the move back is undone", GEditor->UndoTransaction());
			ENTITY_TEST_TRUE("the child lives in the sibling's file again", Child->GetPackage() == Sibling->GetPackage());
			ENTITY_TEST_EQUAL("the old package holds its delete placeholder again", CountDeletePlaceholders(ChildPackage), 1);
			ENTITY_TEST_TRUE("the level still reaches the old package, so the save deletes its file",
				World->PersistentLevel->GetPackage()->GetExternalPackages().Contains(ChildPackage));

			ENTITY_TEST_TRUE("the move back is redone", GEditor->RedoTransaction());
			ENTITY_TEST_EQUAL("the child is in its old package after redo", Child->GetExternalPackage(), ChildPackage);
			ENTITY_TEST_EQUAL("no delete placeholder after redo", CountDeletePlaceholders(ChildPackage), 0);
		});

		It("leaves the package of an entity with its own file clean when a transient entity is added to it and removed in a game world", [this]()
		{
			TestTransientEntityLeavesPackageClean(World, Child);
		});

		It("leaves the package of an entity with its own file clean when a transient entity is added to it and removed in an editor world", [this]()
		{
			FEntityTestHelpers::FEntityTestContext EditorContext(EWorldType::Editor);
			UWorld* EditorWorld = EditorContext.TestWorld;
			verse::entity* EditorRoot = ALevelEntity::GetOrCreateLevelEntityActor(EditorWorld->PersistentLevel)->GetLevelEntity();
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(EditorRoot, true);

			UE::SceneGraphUtil::FCreateEntityParams Params(EditorWorld, verse::entity::StaticClass());
			Params.EntityName = TEXT("Parent");
			Params.ParentEntity = EditorRoot;
			TestTransientEntityLeavesPackageClean(EditorWorld, UE::SceneGraphUtil::CreateEntity(Params));
		});
	});
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
