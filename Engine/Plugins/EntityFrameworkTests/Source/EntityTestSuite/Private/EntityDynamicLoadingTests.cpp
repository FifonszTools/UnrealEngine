// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if WITH_EDITOR && WITH_AUTOMATION_WORKER

#include "Editor.h"
#include "Entity.h"
#include "EntityNameHelpers.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "LevelEntity.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PackageTools.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

/**
 * Dynamic loading of external entities: a world opened with DontLoadExternalEntitiesTag (added by SceneGraph.EntityMetaData.Enabled with
 * SceneGraph.EntityMetaData.DontLoadExternalEntities) leaves the external children of its entities on disk. The scene is a prefab with children Alpha, Beta and Gamma, placed once in the
 * level as Instance, whose children are saved as external files and whose Beta is deleted. Everything goes through a real save and
 * a cold reload; objects are resolved by name after each reload.
 */
BEGIN_DEFINE_SPEC(FEntityDynamicLoadingSpec, "SceneGraph.EntityDynamicLoading", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	static constexpr const TCHAR* MountPoint = TEXT("/DynamicLoadingTests/");

	// Every test writes under its own root so packages of a previous test never collide with it
	FString RunRoot;
	int32 RunIndex = 0;
	FString AlphaPackageName;
	FString BetaRemovedPackageName;
	FString GammaPackageName;

	FString WorldPackageName() const { return RunRoot / TEXT("World"); }
	FString PrefabPackageName() const { return RunRoot / TEXT("Prefab"); }
	FString RunFolder() const { return FPackageName::LongPackageNameToFilename(RunRoot + TEXT("/")); }
	bool IsRunPackage(const UPackage* Package) const { return Package->GetName().StartsWith(RunRoot + TEXT("/")); }

	UWorld* GetWorld() const { return GEditor->GetEditorWorldContext().World(); }
	verse::entity* GetLevelRoot() const { return ALevelEntity::GetOrCreateLevelEntityActor(GetWorld()->PersistentLevel)->GetLevelEntity(); }
	verse::entity* GetInstance() const { return FindChild(GetLevelRoot(), TEXT("Instance")); }
	static verse::entity* FindChild(verse::entity* Parent, const TCHAR* Name);

	verse::entity* CreateEntity(const TCHAR* Name, verse::entity* Parent = nullptr, UClass* EntityClass = nullptr);
	void CreateScene();
	void SaveRun();
	void Reload(bool bSkipExternalEntities);
	void UnloadRunPackages();
	void SetCVar(const TCHAR* Name, bool bValue);
	void UnsetCVar(const TCHAR* Name);

END_DEFINE_SPEC(FEntityDynamicLoadingSpec)

verse::entity* FEntityDynamicLoadingSpec::FindChild(verse::entity* Parent, const TCHAR* Name)
{
	if (!Parent)
	{
		return nullptr;
	}
	for (TNonNullPtr<verse::entity> Child : Parent->GetEntities())
	{
		if (UE::EntityNameHelpers::GetEntityNameWithoutGuid(Child->GetFName()).ToString() == Name)
		{
			return Child;
		}
	}
	return nullptr;
}

verse::entity* FEntityDynamicLoadingSpec::CreateEntity(const TCHAR* Name, verse::entity* Parent, UClass* EntityClass)
{
	UE::SceneGraphUtil::FCreateEntityParams Params(GetWorld(), EntityClass ? EntityClass : verse::entity::StaticClass());
	Params.EntityName = Name;
	Params.ParentEntity = Parent;
	return UE::SceneGraphUtil::CreateEntity(Params);
}

void FEntityDynamicLoadingSpec::CreateScene()
{
	FAutomationEditorCommonUtils::CreateNewMap();
	// Saved right away so the world package has its final name before any external package derives its own from it
	TestTrue(TEXT("The empty test world saves"), UEditorLoadingAndSavingUtils::SaveMap(GetWorld(), WorldPackageName()));

	verse::entity* Root = CreateEntity(TEXT("PrefabRoot"));
	CreateEntity(TEXT("Alpha"), Root);
	CreateEntity(TEXT("Beta"), Root);
	CreateEntity(TEXT("Gamma"), Root);
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("Prefab"), PrefabPackageName());
	verse::entity* LeftoverInstance = UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab);
	ALevelEntity::GetLevelEntityActorChecked(LeftoverInstance)->DestroyEntity(LeftoverInstance);

	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(CreateEntity(TEXT("Instance"), nullptr, Prefab->GeneratedClass), true);
	SaveRun();

	// Saving the prefab recompiles it, which replaces its instances: resolve again by name
	verse::entity* Alpha = FindChild(GetInstance(), TEXT("Alpha"));
	verse::entity* Beta = FindChild(GetInstance(), TEXT("Beta"));
	verse::entity* Gamma = FindChild(GetInstance(), TEXT("Gamma"));
	if (!TestNotNull(TEXT("Alpha is in the instance"), Alpha) || !TestNotNull(TEXT("Beta is in the instance"), Beta) || !TestNotNull(TEXT("Gamma is in the instance"), Gamma))
	{
		return;
	}
	AlphaPackageName = Alpha->GetPackage()->GetName();
	GammaPackageName = Gamma->GetPackage()->GetName();
	// A deleted inherited child is recorded by a placeholder package next to its siblings
	BetaRemovedPackageName = FPaths::GetPath(Beta->GetPackage()->GetName()) / (Beta->GetArchetype()->GetName() + TEXT("_removed"));

	ALevelEntity::GetLevelEntityActorChecked(Beta)->DestroyEntity(Beta);
	SaveRun();

	TestTrue(TEXT("Alpha is saved in a file of its own"), FPackageName::DoesPackageExist(AlphaPackageName));
	TestTrue(TEXT("Beta's deletion is saved"), FPackageName::DoesPackageExist(BetaRemovedPackageName));
}

// Saves every package of the run, the world first and on its own: saving a map can collect garbage, which would leave the list of
// the second call pointing at packages that no longer exist. The world is always saved, as a user save would, even when not dirty.
void FEntityDynamicLoadingSpec::SaveRun()
{
	TestTrue(TEXT("The world saves"), UEditorLoadingAndSavingUtils::SavePackages({ GetWorld()->GetPackage() }, /*bOnlyDirty*/ false));

	TArray<UPackage*> Packages;
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		UPackage* Package = *It;
		if (IsValid(Package) && !Package->HasAnyFlags(RF_Transient) && IsRunPackage(Package) && !UWorld::FindWorldInPackage(Package)
			&& (Package->IsDirty() || Package->HasAnyPackageFlags(PKG_NewlyCreated) || (UPackage::IsEmptyPackage(Package) && FPackageName::DoesPackageExist(Package->GetName()))))
		{
			Packages.Add(Package);
		}
	}
	if (!Packages.IsEmpty())
	{
		TestTrue(TEXT("The changed packages of the run save"), UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false));
	}
}

// Drops everything the run has in memory and opens the saved world again. With bSkipExternalEntities, the entity metadata tags the load
// to leave the external entities on disk, as the editor does with SceneGraph.EntityMetaData.DontLoadExternalEntities
void FEntityDynamicLoadingSpec::Reload(bool bSkipExternalEntities)
{
	FAutomationEditorCommonUtils::CreateNewMap();
	UnloadRunPackages();

	SetCVar(TEXT("SceneGraph.EntityMetaData.DontLoadExternalEntities"), bSkipExternalEntities);
	FAutomationEditorCommonUtils::LoadMap(WorldPackageName());

	TestEqual(TEXT("The test world is loaded back"), GetWorld()->GetPackage()->GetName(), WorldPackageName());
}

// Set by code: SceneGraph.EntityMetaData.Enabled is read only from the console. Switching it creates or removes the metadata subsystems at once.
void FEntityDynamicLoadingSpec::SetCVar(const TCHAR* Name, bool bValue)
{
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
	if (TestNotNull(FString::Printf(TEXT("%s is registered"), Name), CVar))
	{
		CVar->Set(bValue, ECVF_SetByCode);
	}
}

void FEntityDynamicLoadingSpec::UnsetCVar(const TCHAR* Name)
{
	if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
	{
		CVar->Unset(ECVF_SetByCode);
	}
}

void FEntityDynamicLoadingSpec::UnloadRunPackages()
{
	TArray<UPackage*> Packages;
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (IsValid(*It) && IsRunPackage(*It))
		{
			Packages.Add(*It);
		}
	}

	UPackageTools::FUnloadPackageParams Params(Packages);
	Params.bUnloadDirtyPackages = true;
	UPackageTools::UnloadPackages(Params);
}

void FEntityDynamicLoadingSpec::Define()
{
	if (!FPackageName::MountPointExists(MountPoint))
	{
		// Beside the automation transient folder rather than in it: the automation framework wipes that one when a test session starts
		FPackageName::RegisterMountPoint(MountPoint, FPaths::AutomationDir() / FString::Printf(TEXT("DynamicLoadingTests_%u/"), FPlatformProcess::GetCurrentProcessId()));
	}

	Describe(TEXT("A world opened with DontLoadExternalEntitiesTag"), [this]()
	{
		BeforeEach([this]()
		{
			RunRoot = FString::Printf(TEXT("%sRun_%d"), MountPoint, ++RunIndex);
			IFileManager::Get().DeleteDirectory(*RunFolder(), false, true);
			// The metadata store lists the files of the skipped external entities
			SetCVar(TEXT("SceneGraph.EntityMetaData.Enabled"), true);
			CreateScene();
		});

		AfterEach([this]()
		{
			FAutomationEditorCommonUtils::CreateNewMap();
			UnloadRunPackages();
			IFileManager::Get().DeleteDirectory(*RunFolder(), false, true);
			UnsetCVar(TEXT("SceneGraph.EntityMetaData.DontLoadExternalEntities"));
			UnsetCVar(TEXT("SceneGraph.EntityMetaData.Enabled"));
		});

		It(TEXT("has no prefab copy of the skipped child, and keeps the deleted child deleted"), [this]()
		{
			Reload(/*bSkipExternalEntities*/ true);

			verse::entity* Instance = GetInstance();
			if (!TestNotNull(TEXT("The instance loads"), Instance))
			{
				return;
			}
			TestNull(TEXT("Alpha, whose file was skipped, has no prefab copy in its place"), FindChild(Instance, TEXT("Alpha")));
			TestNull(TEXT("Beta, deleted in the instance, does not come back"), FindChild(Instance, TEXT("Beta")));
			TestNull(TEXT("Alpha's package is not loaded"), FindPackage(nullptr, *AlphaPackageName));
		});

		It(TEXT("keeps the skipped child and the deletion through a save"), [this]()
		{
			Reload(/*bSkipExternalEntities*/ true);
			SaveRun();

			TestTrue(TEXT("Alpha's file is still on disk"), FPackageName::DoesPackageExist(AlphaPackageName));
			TestTrue(TEXT("Beta's deletion is still on disk"), FPackageName::DoesPackageExist(BetaRemovedPackageName));

			Reload(/*bSkipExternalEntities*/ false);

			verse::entity* Instance = GetInstance();
			if (!TestNotNull(TEXT("The instance loads"), Instance))
			{
				return;
			}
			verse::entity* Alpha = FindChild(Instance, TEXT("Alpha"));
			if (TestNotNull(TEXT("Alpha loads from its file"), Alpha))
			{
				TestEqual(TEXT("Alpha is in its own package"), Alpha->GetPackage()->GetName(), AlphaPackageName);
			}
			TestNull(TEXT("Beta is still deleted"), FindChild(Instance, TEXT("Beta")));
		});

		It(TEXT("keeps skipping the external entities after a save"), [this]()
		{
			Reload(/*bSkipExternalEntities*/ true);
			SaveRun();

			// Saving the world drops its linker, and the tag with it: loading Alpha imports the world, which gets a new linker without the tag
			TestNotNull(TEXT("Alpha's package loads"), LoadPackage(nullptr, *AlphaPackageName, LOAD_None));
			TestNull(TEXT("Gamma's package is not loaded"), FindPackage(nullptr, *GammaPackageName));
		});

		It(TEXT("loads the skipped child of a deleted entity, so its file is deleted with it"), [this]()
		{
			Reload(/*bSkipExternalEntities*/ true);

			verse::entity* Instance = GetInstance();
			if (!TestNotNull(TEXT("The instance loads"), Instance))
			{
				return;
			}
			ALevelEntity::GetLevelEntityActorChecked(Instance)->DestroyEntity(Instance);
			TestNotNull(TEXT("Deleting the instance loads Alpha's package"), FindPackage(nullptr, *AlphaPackageName));

			SaveRun();
			TestFalse(TEXT("Alpha's file is deleted with the instance"), FPackageName::DoesPackageExist(AlphaPackageName));
			TestFalse(TEXT("Beta's deletion is deleted with the instance"), FPackageName::DoesPackageExist(BetaRemovedPackageName));
		});

		It(TEXT("keeps the loaded child when the deletion is undone"), [this]()
		{
			Reload(/*bSkipExternalEntities*/ true);

			verse::entity* Instance = GetInstance();
			if (!TestNotNull(TEXT("The instance loads"), Instance))
			{
				return;
			}
			{
				FScopedTransaction Transaction(INVTEXT("Delete the instance"));
				ALevelEntity::GetLevelEntityActorChecked(Instance)->DestroyEntity(Instance);
			}
			GEditor->UndoTransaction();

			Instance = GetInstance();
			if (TestNotNull(TEXT("Undo restores the instance"), Instance))
			{
				TestNotNull(TEXT("Undo restores Alpha, loaded by the deletion"), FindChild(Instance, TEXT("Alpha")));
				TestNull(TEXT("Beta is still deleted"), FindChild(Instance, TEXT("Beta")));
			}
		});
	});
}

#endif // WITH_EDITOR && WITH_AUTOMATION_WORKER
