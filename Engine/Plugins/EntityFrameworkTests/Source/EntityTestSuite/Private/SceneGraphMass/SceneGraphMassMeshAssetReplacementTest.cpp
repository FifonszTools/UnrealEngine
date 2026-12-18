// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "HAL/FileManager.h"
#include "Mass/EntityView.h"
#include "MassEngineTypes.h"
#include "MassSignalSubsystem.h"
#include "MeshEntityComponent.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Misc/App.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshSceneProxyDesc.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/PackageReload.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Mass.Editor.MeshAssetReplacement"

namespace SceneGraphMassMeshAssetReplacementTests
{

using namespace SceneGraphTestFixtures;

/**
 * A mesh_component entity presented by Mass, with the passes that follow an asset replacement in the editor.
 * The meshes are assets of their own /Temp packages: consolidation and force delete only take assets.
 */
struct FReplacementScene
{
	explicit FReplacementScene(const bool bEnableMassRendering = true)
		: MassRendering(UE::SceneGraphConfig::MassRenderingEnabledCVarName, bEnableMassRendering)
	{
	}

	~FReplacementScene()
	{
		for (const TWeakObjectPtr<UStaticMesh>& Mesh : Meshes)
		{
			if (UStaticMesh* LiveMesh = Mesh.Get())
			{
				LiveMesh->ClearFlags(RF_Public | RF_Standalone);
			}
		}
		TArray<UPackage*> PackagesToUnload;
		for (const FString& TempPackageName : TempPackageNames)
		{
			if (UPackage* Package = FindPackage(nullptr, *TempPackageName))
			{
				PackagesToUnload.Add(Package);
			}
		}
		if (!PackagesToUnload.IsEmpty())
		{
			FText ErrorMessage;
			UPackageTools::UnloadPackages(PackagesToUnload, ErrorMessage, /*bUnloadDirtyPackages*/ true);
		}
		for (const FString& Filename : TempFilenames)
		{
			IFileManager::Get().Delete(*Filename, false, true, true);
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
	}

	UStaticMesh* MakeMeshAsset(FAutomationTestBase& Test, const bool bSave = false)
	{
		UStaticMesh* EngineCube = LoadObject<UStaticMesh>(nullptr, CubeMeshAssetPath);
		if (!Test.TestNotNull(TEXT("The engine cube loads"), EngineCube))
		{
			return nullptr;
		}
		const FString PackageName = FString::Printf(TEXT("/Temp/SceneGraphMassMeshAssetReplacement/Mesh_%s"), *FGuid::NewGuid().ToString());
		TempPackageNames.Add(PackageName);
		UPackage* Package = CreatePackage(*PackageName);
		Package->MarkAsFullyLoaded();
		UStaticMesh* Mesh = DuplicateObject<UStaticMesh>(EngineCube, Package, TEXT("Mesh"));
		Mesh->SetFlags(RF_Public | RF_Standalone);
		Mesh->Build(/*bInSilent*/true);
		FStaticMeshCompilingManager::Get().FinishAllCompilation();
		Meshes.Emplace(Mesh);
		if (!bSave)
		{
			return Mesh;
		}

		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		TempFilenames.Add(Filename);
		IFileManager::Get().Delete(*Filename, false, true, true);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Standalone;
		SaveArgs.bSlowTask = false;
		SaveArgs.bWarnOfLongFilename = false;
		return Test.TestTrue(TEXT("The temp mesh package saves"), UPackage::Save(Package, Mesh, *Filename, SaveArgs).IsSuccessful()) ? Mesh : nullptr;
	}

	bool Place(FAutomationTestBase& Test, const TNotNull<UStaticMesh*> Mesh)
	{
		if (!Fixture.Initialize(Test, EWorldType::Editor))
		{
			return false;
		}
		MeshComponent = Fixture.CreateDetachedChildWith<verse::mesh_component>(Test, MeshEntity);
		if (MeshComponent == nullptr || !BindStaticMesh(Test, MeshComponent, *Mesh->GetPathName()))
		{
			return false;
		}
		if (!Test.TestTrue(TEXT("Adding the entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ MeshEntity })))
		{
			return false;
		}

		// Driven through the executor rather than world ticks: the test world does not tick.
		// The dirty pass is outered to the test world so its subscription targets that world's signal subsystem.
		// Held strongly: the replacement collects garbage, and nothing else references the processors.
		SetupProcessor.Reset(CreateProcessorByPath(Test, Fixture, TEXT("/Script/MassEngine.MassSetupRenderStateProcessor")));
		DirtyUpdateProcessor.Reset(CreateProcessorByPath(Test, Fixture, TEXT("/Script/MassEngine.MassRenderStateDirtyUpdateProcessor")
			, Fixture.WorldWrapper.GetTestWorld()));
		CreateProcessor.Reset(CreateProcessorByPath(Test, Fixture, TEXT("/Script/MassEngine.MassCreateRenderStateProcessor")));
		if (!SetupProcessor.IsValid() || !DirtyUpdateProcessor.IsValid() || !CreateProcessor.IsValid())
		{
			return false;
		}
		RunRenderStatePasses();
		return Test.TestTrue(TEXT("The entity is presented from the mesh before the replacement"), GetFragmentMesh() == Mesh)
			&& (!MassRendering.Get() || !FApp::CanEverRender()
				|| Test.TestTrue(TEXT("The entity has a render state before the replacement"), HasRenderState()));
	}

	void RunRenderStatePasses()
	{
		RunProcessor(Fixture, SetupProcessor.Get());
		RunProcessor(Fixture, DirtyUpdateProcessor.Get());
		RunProcessor(Fixture, CreateProcessor.Get());
	}

	bool HasLiveMassEntity() const
	{
		return UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity).IsValid();
	}

	bool HasMeshFragment() const
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
		return View.IsValid() && View.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>() != nullptr;
	}

	const UStaticMesh* GetFragmentMesh() const
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
		const FMassStaticMeshFragment* Fragment = View.IsValid() ? View.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>() : nullptr;
		return Fragment ? Fragment->Mesh.Get() : nullptr;
	}

	bool HasRenderState() const
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
		const FMassPrimitiveRenderStateFragment* Fragment = View.IsValid() ? View.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>() : nullptr;
		return Fragment != nullptr && Fragment->HasRenderStateHelper() && Fragment->GetRenderStateHelper().IsRenderStateCreated();
	}

	bool HasSceneProxyCreatedTag() const
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
		return View.IsValid() && View.HasTag<FMassSceneProxyCreatedTag>();
	}

	const UStaticMesh* GetRenderedMesh() const
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
		const FMassRenderStaticMeshFragment* Fragment = View.IsValid() ? View.GetFragmentDataPtr<FMassRenderStaticMeshFragment>() : nullptr;
		return Fragment && Fragment->StaticMeshSceneProxyDesc ? Fragment->StaticMeshSceneProxyDesc->GetStaticMesh() : nullptr;
	}

	FScopedBoolCVar ClearAssetOnForceDelete{TEXT("Verse.Assets.ClearAssetOnObjectForceDelete"), true};
	FScopedBoolCVar MassRendering;
	FScopedBoolCVar AutoISM{UE::SceneGraphConfig::MassAutoISMRenderingEnabledCVarName, false};
	FSceneGraphGameWorldFixture Fixture;
	verse::entity* MeshEntity = nullptr;
	verse::mesh_component* MeshComponent = nullptr;
	TStrongObjectPtr<UMassProcessor> SetupProcessor;
	TStrongObjectPtr<UMassProcessor> DirtyUpdateProcessor;
	TStrongObjectPtr<UMassProcessor> CreateProcessor;
	TArray<TWeakObjectPtr<UStaticMesh>> Meshes;
	TArray<FString> TempPackageNames;
	TArray<FString> TempFilenames;
};

} // namespace SceneGraphMassMeshAssetReplacementTests

/**
 * Consolidating a mesh into another rewrites the references to it, then deletes it.
 * The entity must then be presented from the mesh it was consolidated into.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetConsolidateTest, UE_TEST_NAME_ROOT ".Consolidate"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetConsolidateTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	UStaticMesh* TargetMesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || TargetMesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;

	TArray<UObject*> ObjectsToConsolidate = { Mesh };
	Mesh = nullptr;
	ObjectTools::ConsolidateObjects(TargetMesh, ObjectsToConsolidate, /*bShowDeleteConfirmation*/false);
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The consolidated mesh is gone"), MeshBefore.IsValid());
	TestTrue(TEXT("The mesh fragment of the entity names the mesh it was consolidated into"), Scene.GetFragmentMesh() == TargetMesh);
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("The entity has a render state after the consolidation"), Scene.HasRenderState());
		TestTrue(TEXT("The render state draws the mesh it was consolidated into"), Scene.GetRenderedMesh() == TargetMesh);
	}

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * A force delete nulls the references to the mesh, then deletes it.
 * The entity must then carry no mesh fragment naming a dead mesh, and no render state.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetForceDeleteTest, UE_TEST_NAME_ROOT ".ForceDelete"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetForceDeleteTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;

	const int32 NumDeleted = ObjectTools::ForceDeleteObjects({ Mesh }, /*ShowConfirmation*/false);
	Mesh = nullptr;
	if (!TestEqual(TEXT("The mesh is force deleted"), NumDeleted, 1))
	{
		return false;
	}
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The deleted mesh is gone"), MeshBefore.IsValid());
	TestTrue(TEXT("The Mass entity remains alive after its mesh was deleted"), Scene.HasLiveMassEntity());
	TestFalse(TEXT("The entity carries no mesh fragment after its mesh was deleted"), Scene.HasMeshFragment());
	TestFalse(TEXT("The entity has no render state after its mesh was deleted"), Scene.HasRenderState());

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * Reloading a mesh package redirects references with a null property event, then collects the old mesh.
 * The entity must then be presented from the reloaded mesh.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetPackageReloadTest, UE_TEST_NAME_ROOT ".PackageReload"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetPackageReloadTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this, /*bSave*/ true);
	if (Mesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;
	// An unloaded wrapper (null cached Object, valid AssetForEditor path) must not be mistaken for a force delete on reload.
	TStrongObjectPtr<verse::mesh> UnloadedWrapper(NewObject<verse::mesh>(Scene.MeshComponent, NAME_None, RF_Transient));
	UnloadedWrapper->SetAssetPath(Mesh->GetPathName());
	// An unloaded wrapper pointing at a package not in memory must also keep its path on a null-property Redirected event.
	TStrongObjectPtr<verse::mesh> UnloadedOnDiskWrapper(NewObject<verse::mesh>(Scene.MeshComponent, NAME_None, RF_Transient));
	const FSoftObjectPath UnloadedOnDiskPath(TEXT("/Game/SceneGraphMassMeshAssetReplacement/NonLoadedMesh.NonLoadedMesh"));
	UnloadedOnDiskWrapper->SetAssetPath(UnloadedOnDiskPath);
	FPropertyChangedEvent NullRedirectEvent(nullptr, EPropertyChangeType::Redirected);
	UnloadedOnDiskWrapper->PostEditChangeProperty(NullRedirectEvent);
	TestEqual(TEXT("An unloaded-on-disk asset wrapper keeps its path on null-property Redirected"), UnloadedOnDiskWrapper->GetSoftObjectPath(), UnloadedOnDiskPath);
	UnloadedOnDiskWrapper.Reset();

	// ReloadPackage directly exercises the null-property Redirected callback on a live in-scene entity,
	// without UPackageTools::ReloadPackages opening a global reregister context that removes and re-adds transient entities.
	UPackage* ReloadedPackage = ReloadPackage(Mesh->GetPackage(), LOAD_None);
	Mesh = nullptr;
	if (!TestNotNull(TEXT("The mesh package reloads"), ReloadedPackage))
	{
		return false;
	}
	UStaticMesh* ReloadedMesh = FindObject<UStaticMesh>(ReloadedPackage, TEXT("Mesh"));
	if (!TestNotNull(TEXT("The reloaded mesh exists"), ReloadedMesh))
	{
		return false;
	}
	FStaticMeshCompilingManager::Get().FinishAllCompilation();
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The old mesh is gone"), MeshBefore.IsValid());
	TestFalse(TEXT("An unloaded asset wrapper keeps its path across package reload"), UnloadedWrapper->GetSoftObjectPath().IsNull());
	TestTrue(TEXT("An unloaded asset wrapper resolves the reloaded mesh"), UnloadedWrapper->Get() == ReloadedMesh);
	UnloadedWrapper.Reset();
	TestTrue(TEXT("The mesh fragment of the entity names the reloaded mesh"), Scene.GetFragmentMesh() == ReloadedMesh);
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("The entity has a render state after the package reload"), Scene.HasRenderState());
		TestTrue(TEXT("The render state draws the reloaded mesh"), Scene.GetRenderedMesh() == ReloadedMesh);
	}

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * Reloading a package whose on-disk replacement no longer contains the mesh nulls references to it.
 * The wrapper must clear its asset path, and the entity must carry no mesh fragment or render state.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetPackageReloadDroppedAssetTest, UE_TEST_NAME_ROOT ".PackageReloadDroppedAsset"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetPackageReloadDroppedAssetTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this, /*bSave*/ true);
	if (Mesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;
	UPackage* OriginalPackage = Mesh->GetPackage();
	const FString PackageName = OriginalPackage->GetName();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());

	// Overwrite the saved package on disk with a package that contains a differently named object, dropping "Mesh".
	const FString ReplacementPackageName = FString::Printf(TEXT("/Temp/SceneGraphMassMeshAssetReplacement/Empty_%s"), *FGuid::NewGuid().ToString());
	Scene.TempPackageNames.Add(ReplacementPackageName);
	UPackage* ReplacementPackage = CreatePackage(*ReplacementPackageName);
	ReplacementPackage->MarkAsFullyLoaded();
	UStaticMesh* OtherMesh = DuplicateObject<UStaticMesh>(Mesh, ReplacementPackage, TEXT("OtherMesh"));
	OtherMesh->SetFlags(RF_Public | RF_Standalone);
	OtherMesh->Build(/*bInSilent*/ true);
	FStaticMeshCompilingManager::Get().FinishAllCompilation();
	Scene.Meshes.Emplace(OtherMesh);
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Standalone;
	SaveArgs.bSlowTask = false;
	SaveArgs.bWarnOfLongFilename = false;
	if (!TestTrue(TEXT("The replacement package saves over the original file"), UPackage::Save(ReplacementPackage, OtherMesh, *Filename, SaveArgs).IsSuccessful()))
	{
		return false;
	}

	Mesh = nullptr;
	UPackage* ReloadedPackage = ReloadPackage(OriginalPackage, LOAD_None);
	if (!TestNotNull(TEXT("The mesh package reloads"), ReloadedPackage))
	{
		return false;
	}
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The dropped mesh is gone"), MeshBefore.IsValid());
	TestTrue(TEXT("The wrapper clears its asset path after the asset is dropped on reload"), Scene.MeshComponent->Mesh.Get()->GetSoftObjectPath().IsNull());
	TestTrue(TEXT("The Mass entity remains alive after its mesh was dropped on reload"), Scene.HasLiveMassEntity());
	TestFalse(TEXT("The entity carries no mesh fragment after its mesh was dropped on reload"), Scene.HasMeshFragment());
	TestFalse(TEXT("The entity has no render state after its mesh was dropped on reload"), Scene.HasRenderState());

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * When a weak mesh expires without stripping FMassStaticMeshFragment, the create pass gates the entity out instead of retrying every frame.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetExpiredMeshDoesNotRetryCreateTest, UE_TEST_NAME_ROOT ".ExpiredMeshDoesNotRetryCreate"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetExpiredMeshDoesNotRetryCreateTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	// Suppress the force-delete clear so FMassStaticMeshFragment retains an expired weak mesh pointer.
	SceneGraphTestFixtures::FScopedBoolCVar KeepAssetOnForceDelete{TEXT("Verse.Assets.ClearAssetOnObjectForceDelete"), false};
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;

	const int32 NumDeleted = ObjectTools::ForceDeleteObjects({ Mesh }, /*ShowConfirmation*/ false);
	Mesh = nullptr;
	if (!TestEqual(TEXT("The mesh is force deleted"), NumDeleted, 1))
	{
		return false;
	}
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Scene.MeshEntity);
	if (UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Scene.Fixture.WorldWrapper.GetTestWorld());
		SignalSubsystem != nullptr && View.IsValid())
	{
		SignalSubsystem->SignalEntity(UE::Mass::Signals::RenderStateDirty, View.GetEntity());
	}
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The deleted mesh is gone"), MeshBefore.IsValid());
	TestTrue(TEXT("The Mass entity remains alive"), Scene.HasLiveMassEntity());
	if (FApp::CanEverRender())
	{
		TestFalse(TEXT("The entity has no live render state after its mesh expired"), Scene.HasRenderState());
		TestTrue(TEXT("The entity leaves the create query once gated out"), Scene.HasSceneProxyCreatedTag());
	}

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * Force-deleting the mesh of a disabled component refreshes its cached local bounds even while its implementation is out of the world.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetOutOfWorldForceDeleteClearsCachedBoundsTest, UE_TEST_NAME_ROOT ".OutOfWorldForceDeleteClearsCachedBounds"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetOutOfWorldForceDeleteClearsCachedBoundsTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	FBoundedBox LocalBoxBefore;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxBefore);
	if (!TestFalse(TEXT("The component starts with non-zero local bounds"), FBoundedBox::ToFBox(LocalBoxBefore).GetExtent().IsNearlyZero()))
	{
		return false;
	}

	Scene.MeshComponent->Disable();
	const int32 NumDeleted = ObjectTools::ForceDeleteObjects({ Mesh }, /*ShowConfirmation*/ false);
	Mesh = nullptr;
	if (!TestEqual(TEXT("The mesh is force deleted"), NumDeleted, 1))
	{
		return false;
	}

	FBoundedBox LocalBoxAfter;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxAfter);
	TestTrue(TEXT("Cached local bounds clear after out-of-world force delete")
		, FBoundedBox::ToFBox(LocalBoxAfter).Equals(FBox(FVector::ZeroVector, FVector::ZeroVector)));

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * Consolidating the mesh of a disabled component refreshes its cached local bounds to the target mesh while out of the world.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetOutOfWorldConsolidateRefreshesCachedBoundsTest, UE_TEST_NAME_ROOT ".OutOfWorldConsolidateRefreshesCachedBounds"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetOutOfWorldConsolidateRefreshesCachedBoundsTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	UStaticMesh* TargetMesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || TargetMesh == nullptr)
	{
		return false;
	}
	TargetMesh->SetPositiveBoundsExtension(FVector(50.0, 25.0, 10.0));
	TargetMesh->CalculateExtendedBounds();
	if (!Scene.Place(*this, Mesh))
	{
		return false;
	}
	const FBox TargetBox = TargetMesh->GetBounds().GetBox();
	FBoundedBox LocalBoxBefore;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxBefore);
	if (!TestFalse(TEXT("The target mesh has distinct local bounds"), FBoundedBox::ToFBox(LocalBoxBefore).Equals(TargetBox)))
	{
		return false;
	}

	Scene.MeshComponent->Disable();
	TArray<UObject*> ObjectsToConsolidate = { Mesh };
	Mesh = nullptr;
	ObjectTools::ConsolidateObjects(TargetMesh, ObjectsToConsolidate, /*bShowDeleteConfirmation*/ false);

	FBoundedBox LocalBoxAfter;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxAfter);
	TestTrue(TEXT("Cached local bounds match the target mesh after out-of-world consolidation")
		, FBoundedBox::ToFBox(LocalBoxAfter).Equals(TargetBox));

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * Reloading a package whose on-disk replacement is a UObjectRedirector to a renamed mesh must preserve the wrapper path,
 * rebind Object to the redirector's destination, and update the Mass mesh fragment and render state.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetPackageReloadRedirectorTest, UE_TEST_NAME_ROOT ".PackageReloadRedirector"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetPackageReloadRedirectorTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene;
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this, /*bSave*/ true);
	UStaticMesh* RenamedMesh = Scene.MakeMeshAsset(*this, /*bSave*/ true);
	if (Mesh == nullptr || RenamedMesh == nullptr || !Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;
	UPackage* OriginalPackage = Mesh->GetPackage();
	const FString Filename = FPackageName::LongPackageNameToFilename(OriginalPackage->GetName(), FPackageName::GetAssetPackageExtension());

	// Overwrite the original package file with a UObjectRedirector named "Mesh" pointing at RenamedMesh.
	const FString RedirectorPackageName = FString::Printf(TEXT("/Temp/SceneGraphMassMeshAssetReplacement/Redirector_%s"), *FGuid::NewGuid().ToString());
	Scene.TempPackageNames.Add(RedirectorPackageName);
	UPackage* RedirectorPackage = CreatePackage(*RedirectorPackageName);
	RedirectorPackage->MarkAsFullyLoaded();
	UObjectRedirector* Redirector = NewObject<UObjectRedirector>(RedirectorPackage, TEXT("Mesh"), RF_Public | RF_Standalone);
	Redirector->DestinationObject = RenamedMesh;
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Standalone;
	SaveArgs.bSlowTask = false;
	SaveArgs.bWarnOfLongFilename = false;
	const bool bSaved = UPackage::Save(RedirectorPackage, Redirector, *Filename, SaveArgs).IsSuccessful();
	Redirector->ClearFlags(RF_Public | RF_Standalone);
	if (!TestTrue(TEXT("The redirector package saves over the original file"), bSaved))
	{
		return false;
	}

	Mesh = nullptr;
	UPackage* ReloadedPackage = ReloadPackage(OriginalPackage, LOAD_None);
	if (!TestNotNull(TEXT("The mesh package reloads with a redirector"), ReloadedPackage))
	{
		return false;
	}
	FStaticMeshCompilingManager::Get().FinishAllCompilation();
	Scene.RunRenderStatePasses();

	TestFalse(TEXT("The old mesh is gone"), MeshBefore.IsValid());
	TestFalse(TEXT("The wrapper keeps its asset path when reload leaves a redirector"), Scene.MeshComponent->Mesh.Get()->GetSoftObjectPath().IsNull());
	TestTrue(TEXT("The wrapper rebinds to the redirector destination"), Scene.MeshComponent->GetUEAsset() == RenamedMesh);
	TestTrue(TEXT("The mesh fragment of the entity names the redirected mesh"), Scene.GetFragmentMesh() == RenamedMesh);
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("The entity has a render state after the redirector reload"), Scene.HasRenderState());
		TestTrue(TEXT("The render state draws the redirected mesh"), Scene.GetRenderedMesh() == RenamedMesh);
	}

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

/**
 * With Mass rendering disabled, FMeshEntityComponentImpl_Static mirrors FMassStaticMeshFragment swaps and removals on
 * consolidation and force delete while refreshing its bounds.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassMeshAssetStaticImplRedirectTest, UE_TEST_NAME_ROOT ".StaticImplConsolidateAndForceDelete"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassMeshAssetStaticImplRedirectTest::RunTest(const FString& Parameters)
{
	SceneGraphMassMeshAssetReplacementTests::FReplacementScene Scene(/*bEnableMassRendering*/ false);
	UStaticMesh* Mesh = Scene.MakeMeshAsset(*this);
	UStaticMesh* TargetMesh = Scene.MakeMeshAsset(*this);
	if (Mesh == nullptr || TargetMesh == nullptr)
	{
		return false;
	}
	TargetMesh->SetPositiveBoundsExtension(FVector(50.0, 25.0, 10.0));
	TargetMesh->CalculateExtendedBounds();
	if (!Scene.Place(*this, Mesh))
	{
		return false;
	}
	const TWeakObjectPtr<UStaticMesh> MeshBefore = Mesh;
	const FBox TargetBox = TargetMesh->GetBounds().GetBox();

	TArray<UObject*> ObjectsToConsolidate = { Mesh };
	Mesh = nullptr;
	ObjectTools::ConsolidateObjects(TargetMesh, ObjectsToConsolidate, /*bShowDeleteConfirmation*/ false);

	TestFalse(TEXT("The consolidated mesh is gone"), MeshBefore.IsValid());
	TestTrue(TEXT("The Mass mesh fragment names the consolidated target under Static impl"), Scene.GetFragmentMesh() == TargetMesh);
	FBoundedBox LocalBoxAfterConsolidate;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxAfterConsolidate);
	TestTrue(TEXT("Local bounds match the consolidated target under Static impl"), FBoundedBox::ToFBox(LocalBoxAfterConsolidate).Equals(TargetBox));

	const TWeakObjectPtr<UStaticMesh> TargetBefore = TargetMesh;
	const int32 NumDeleted = ObjectTools::ForceDeleteObjects({ TargetMesh }, /*ShowConfirmation*/ false);
	TargetMesh = nullptr;
	if (!TestEqual(TEXT("The target mesh is force deleted"), NumDeleted, 1))
	{
		return false;
	}

	TestFalse(TEXT("The deleted target mesh is gone"), TargetBefore.IsValid());
	TestTrue(TEXT("The Mass entity remains alive after Static impl force delete"), Scene.HasLiveMassEntity());
	TestFalse(TEXT("The Mass mesh fragment is removed after Static impl force delete"), Scene.HasMeshFragment());
	FBoundedBox LocalBoxAfterDelete;
	Scene.MeshComponent->GetBoundedLocalBox(LocalBoxAfterDelete);
	TestTrue(TEXT("Local bounds clear after Static impl force delete")
		, FBoundedBox::ToFBox(LocalBoxAfterDelete).Equals(FBox(FVector::ZeroVector, FVector::ZeroVector)));

	TestTrue(TEXT("Destroying the world succeeds"), Scene.Fixture.WorldWrapper.DestroyTestWorld(false));
	return !HasAnyErrors();
}

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
