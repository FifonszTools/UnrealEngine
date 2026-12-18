// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "CapsuleMeshEntityComponent.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Read/EntityMetaDataToolReaders.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "LevelEntity.h"
#include "Materials/MaterialInterface.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "VerseVM/VVMVerseClass.h"

/*
 * Mesh components that draw a mesh of their own instead of the asset of their Mesh wrapper (a procedural mesh, such as the capsule:
 * verse::mesh_component::DrawsMeshAsset false) against the metadata's mesh readers, and the canary keeping that declaration true for every
 * C++ mesh class.
 */
namespace UE::EntityMetaData::Tests::ProceduralMesh
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;

/** Whether InClass's C++ type is its own: a native class, or a Verse class bound to native code (a VNI class), which can override GetUEAsset. */
static bool IsCppClass(const UClass& InClass)
{
	if (InClass.HasAnyClassFlags(CLASS_Native))
	{
		return true;
	}
	const UVerseClass* VerseClass = Cast<UVerseClass>(&InClass);
	return VerseClass != nullptr && VerseClass->IsNativeBound();
}

/** Whether a mesh component class can be placed: not abstract, not replaced by a newer version, not a compile artifact. */
static bool IsPlaceableMeshClass(const UClass& InClass)
{
	return InClass.IsChildOf<verse::mesh_component>() && !InClass.HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists | CLASS_Deprecated) && !InClass.GetName().StartsWith(TEXT("SKEL_")) && !InClass.GetName().StartsWith(TEXT("REINST_"));
}

/** The asset the component's InMesh wrapper names, without loading it; empty when the wrapper is not initialized or names none. */
static FSoftObjectPath GetWrapperAssetPath(const verse::mesh_component& InMesh)
{
	if (!InMesh.Mesh.Get().IsInitialized())
	{
		return FSoftObjectPath();
	}
	return UE::EntityMetaData::Record::GetEffectiveAssetPath(InMesh.Mesh.Get().Get());
}

static verse::entity* FindInLevel(UWorld* InWorld, FName InName)
{
	verse::entity* Root = ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : Root->GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** The mesh values as text, every field but the mesh asset (Tests::Utils::MeshValuesText), for comparisons and logs. */
static FString VisualizationText(const FEntityMetaDataMeshComponentValues& InValues)
{
	return UE::EntityMetaData::Tests::Utils::MeshValuesText(InValues);
}

/** What the metadata's readers give for one entity of the map, read without loading it. */
struct FMetaDataReads
{
	UE::EntityMetaData::Read::FReadResult MeshPath;
	FSoftObjectPath MeshPathOutput;
	UE::EntityMetaData::Read::FReadResult Visualization;
	FString VisualizationOutput;
	bool bVisibleOutput = false;
	UE::EntityMetaData::Read::FReadResult Materials;
	int32 NumMaterialsOutput = INDEX_NONE;
	UE::EntityMetaData::Read::FReadResult MeshClass;
	FTopLevelAssetPath MeshClassOutput;
	UE::EntityMetaData::Read::FReadResult LocalTransform;
	bool bDrawsMeshAsset = true;
	FSoftObjectPath RawMeshPath;
	bool bRawVisualization = false;
	FSoftObjectPath RawVisualizationMeshAsset;
	int64 RawTranslucencySortPriority = INDEX_NONE;
	bool bRawMaterialValues = false;
	bool bRawMaterials = false;
};

} // namespace UE::EntityMetaData::Tests::ProceduralMesh

/**
 * Canary: every C++ mesh component class (native, or Verse bound to native code: the classes that can override GetUEAsset), found at run
 * time so that a class added later is covered, draws the asset of its Mesh wrapper once initialized exactly when the class declares so
 * (verse::mesh_component::DrawsMeshAsset).
 *
 * For each class, the test creates a live component in a map (which initializes the component):
 * - DrawsMeshAsset true: the component draws its wrapper's asset (GetUEAsset returns that asset);
 * - DrawsMeshAsset false: the component draws something else.
 * The class default object declares the same as the live component, since the metadata's readers ask the class default object. A class
 * that cannot be placed or initialized is reported as an error, not skipped.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataProceduralMeshCanaryTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.ProceduralMesh.DrawsMeshAssetDeclared", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataProceduralMeshCanaryTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ProceduralMesh;

	TArray<UClass*> Classes;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (IsPlaceableMeshClass(**It) && IsCppClass(**It))
		{
			Classes.Add(*It);
		}
	}
	Classes.Sort([](const UClass& A, const UClass& B) { return A.GetPathName() < B.GetPathName(); });
	UTEST_TRUE("C++ mesh component classes were found", !Classes.IsEmpty());

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A map to place the components in", World);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	int32 NumChecked = 0;
	int32 NumNotFromAsset = 0;
	bool bCapsuleChecked = false;
	for (UClass* Class : Classes)
	{
		const FString Where = Class->GetPathName();
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(*FString::Printf(TEXT("ProceduralMeshCanary_%s"), *Class->GetName())));
		verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, Class)) : nullptr;
		if (Mesh == nullptr)
		{
			AddError(FString::Printf(TEXT("'%s' could not be placed on an entity: what it draws is not checked."), *Where));
			continue;
		}
		if (!Mesh->IsInitialized().IsSet())
		{
			AddError(FString::Printf(TEXT("'%s' placed in a map is not initialized: what it draws is not checked."), *Where));
			continue;
		}
		const verse::mesh_component* Defaults = Cast<verse::mesh_component>(Class->GetDefaultObject());
		const bool bDeclared = Mesh->DrawsMeshAsset();
		const FSoftObjectPath Wrapper = GetWrapperAssetPath(*Mesh);
		const UObject* DrawnAsset = Mesh->GetUEAsset();
		const FSoftObjectPath Drawn(DrawnAsset);
		AddInfo(FString::Printf(TEXT("'%s': declares %s its Mesh asset; wrapper '%s', draws '%s'%s."), *Where, bDeclared ? TEXT("it draws") : TEXT("it does not draw"), *Wrapper.ToString(), *Drawn.ToString(), DrawnAsset != nullptr && DrawnAsset->HasAnyFlags(RF_Transient) ? TEXT(" (transient)") : TEXT("")));
		TestTrue(FString::Printf(TEXT("'%s': its class default object declares what its components do"), *Where), Defaults != nullptr && Defaults->DrawsMeshAsset() == bDeclared);
		if (bDeclared)
		{
			TestEqual(FString::Printf(TEXT("'%s' declares it draws its Mesh asset: what it draws is that asset"), *Where), Drawn.ToString(), Wrapper.ToString());
		}
		else
		{
			TestNotNull(FString::Printf(TEXT("'%s' declares it draws a mesh of its own: it draws one"), *Where), DrawnAsset);
			TestNotEqual(FString::Printf(TEXT("'%s' declares it draws a mesh of its own: not its Mesh asset"), *Where), Drawn.ToString(), Wrapper.ToString());
			++NumNotFromAsset;
		}
		bCapsuleChecked = bCapsuleChecked || Class == verse::capsule_mesh_component::StaticClass();
		++NumChecked;
	}
	AddInfo(FString::Printf(TEXT("%d C++ mesh component classes found, %d checked, %d drawing a mesh of their own."), Classes.Num(), NumChecked, NumNotFromAsset));
	TestTrue(TEXT("The capsule is among the classes checked"), bCapsuleChecked);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * The mesh readers against loading, for components that draw their Mesh asset and for capsules, which draw a mesh they generate.
 *
 * Content: a saved map holding a plain mesh_component, a built-in shape (BasicShapes_cube, when VerseEngineAssets is in the project) and
 * two capsules (one at the capsule class defaults, one with its radius and a sort priority set as the details panel sets them). The map's
 * metadata is read without loading the map, then the map is loaded.
 *
 * Outcome:
 * - a component that draws its Mesh asset reads Valid, with the mesh, visualization and visibility loading gives;
 * - a capsule's mesh path, override materials and visualization read Unavailable with MeshNotFromAsset, their outputs untouched. Why: the
 *   record does not describe the generated mesh, and the capsule's Mesh wrapper asset, the cube, is not what the capsule draws. The
 *   capsule's class and local transform still read Valid;
 * - for a capsule, the record builders fill what the record holds: BuildMeshComponentValues gives the values with no mesh asset (the sort
 *   priority loading gives), BuildMeshComponentMaterials gives the slots; GetMeshAssetPathFromRecord gives no path, so no material instance
 *   is built over a mesh.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataProceduralMeshReadersTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ProceduralMesh.Readers", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataProceduralMeshReadersTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ProceduralMesh;
	using namespace UE::EntityMetaData;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	TArray<UClass*> Classes = { verse::mesh_component::StaticClass(), verse::capsule_mesh_component::StaticClass() };
	if (UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the built-in shape (BasicShapes_cube)")))
	{
		UClass* Cube = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
		UTEST_NOT_NULL("BasicShapes_cube (VerseEngineAssets is enabled)", Cube);
		Classes.Add(Cube);
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ProceduralMesh"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / FString::Printf(TEXT("ProceduralMesh_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

	TArray<FName> Subjects;
	// The capsule given a sort priority of 5 before the save
	TSet<FName> EditedSubjects;
	for (UClass* Class : Classes)
	{
		const bool bCapsule = Class == verse::capsule_mesh_component::StaticClass();
		for (int32 Edited = 0; Edited < (bCapsule ? 2 : 1); ++Edited)
		{
			verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(*FString::Printf(TEXT("ProceduralMesh_%s_%d"), *Class->GetName(), Edited)));
			verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, Class)) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("%s placed"), *Class->GetName()), Mesh))
			{
				continue;
			}
			if (Edited == 1)
			{
				SetInt64("TranslucencySortPriority", 5, *Mesh);
				SetDouble("_Radius", 77.0, *Mesh);
				EditedSubjects.Add(Entity->GetFName());
			}
			Subjects.Add(Entity->GetFName());
		}
	}
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	TMap<FString, FName> SubjectsByPath;
	for (const FName Name : Subjects)
	{
		SubjectsByPath.Add(FSoftObjectPath(FindInLevel(World, Name)).ToString(), Name);
	}

	// The metadata, the map not loaded
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TMap<FName, FMetaDataReads> Reads;
	{
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		UTEST_TRUE("The map's metadata is read", ScanPackageMetaData(MapFilename, FName(*MapPath), Options, Store));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
		{
			const FName* Name = SubjectsByPath.Find(Tree->GetPath(Entity).ToString());
			if (Name == nullptr)
			{
				return;
			}
			FMetaDataReads& Out = Reads.Add(*Name);
			Out.MeshPathOutput = FSoftObjectPath(TEXT("/Game/Untouched.Untouched"));
			Out.MeshPath = Read::GetMeshAssetPath(*Tree, Entity, Out.MeshPathOutput);
			FEntityMetaDataMeshComponentValues Fragment;
			Fragment.TranslucencySortPriority = 4321;
			Out.Visualization = Read::ReadComponentValues(*Tree, Entity, Fragment);
			Out.VisualizationOutput = VisualizationText(Fragment);
			Out.bVisibleOutput = Fragment.IsVisible();
			TArray<TObjectPtr<UMaterialInterface>> Materials;
			Out.Materials = UE::EntityMetaData::Tests::BuildMeshMaterialsForTools(*Tree, Entity, nullptr, Materials);
			Out.NumMaterialsOutput = Materials.Num();
			Out.MeshClass = UE::EntityMetaData::Read::GetMeshComponentClass(*Tree, Entity, Out.MeshClassOutput);
			FEntityMetaDataTransformComponentValues Local;
			Out.LocalTransform = Read::ReadComponentValues(*Tree, Entity, Local);
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			if (const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity))
			{
				Out.bDrawsMeshAsset = UE::EntityMetaData::Read::DrawsMeshAsset(*Record);
				Out.RawMeshPath = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*Record);
				FEntityMetaDataMeshComponentValues RawFragment;
				Out.bRawVisualization = UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, RawFragment);
				Out.RawVisualizationMeshAsset = RawFragment.MeshAsset;
				Out.RawTranslucencySortPriority = RawFragment.TranslucencySortPriority;
				FEntityMetaDataMeshComponentMaterials RawMaterialValues;
				Out.bRawMaterialValues = UE::EntityMetaData::Read::BuildMeshComponentMaterials(*Record, RawMaterialValues);
				TArray<TObjectPtr<UMaterialInterface>> RawMaterials;
				Out.bRawMaterials = UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, nullptr, RawMaterials) || !RawMaterials.IsEmpty();
			}
		});
	}

	// Loading
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Map loaded again", World);
	int32 NumAsset = 0;
	int32 NumProcedural = 0;
	for (const FName Name : Subjects)
	{
		const FString Where = Name.ToString();
		const verse::entity* Loaded = FindInLevel(World, Name);
		const verse::mesh_component* Mesh = Loaded != nullptr ? FindComponent<verse::mesh_component>(*Loaded) : nullptr;
		const FMetaDataReads* Read = Reads.Find(Name);
		if (!TestNotNull(*FString::Printf(TEXT("'%s' loaded"), *Where), Mesh) || !TestNotNull(*FString::Printf(TEXT("'%s' read from the metadata"), *Where), Read))
		{
			continue;
		}
		const UObject* DrawnAsset = Mesh->GetUEAsset();
		AddInfo(FString::Printf(TEXT("'%s': loading draws '%s'; metadata mesh path %s '%s' (issues %s), visualization %s, materials %s, class %s, local transform %s."), *Where, *GetPathNameSafe(DrawnAsset), LexToString(Read->MeshPath.Status), *Read->MeshPathOutput.ToString(), *LexToString(Read->MeshPath.Issues), LexToString(Read->Visualization.Status), LexToString(Read->Materials.Status), LexToString(Read->MeshClass.Status), LexToString(Read->LocalTransform.Status)));
		TestTrue(*FString::Printf(TEXT("'%s': the mesh component's class reads Valid"), *Where), Read->MeshClass.Status == Read::EReadStatus::Valid);
		TestEqual(*FString::Printf(TEXT("'%s': the mesh component's class is the loaded one"), *Where), Read->MeshClassOutput.ToString(), FTopLevelAssetPath(Mesh->GetClass()).ToString());
		TestTrue(*FString::Printf(TEXT("'%s': the local transform reads Valid"), *Where), Read->LocalTransform.Status == Read::EReadStatus::Valid);
		TestEqual(*FString::Printf(TEXT("'%s': the record says whether the component draws its Mesh asset, as the loaded component does"), *Where), Read->bDrawsMeshAsset, Mesh->DrawsMeshAsset());
		if (Mesh->DrawsMeshAsset())
		{
			++NumAsset;
			FEntityMetaDataMeshComponentValues LiveFragment;
			UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, LiveFragment);
			TestTrue(*FString::Printf(TEXT("'%s': the mesh path reads Valid"), *Where), Read->MeshPath.Status == Read::EReadStatus::Valid);
			TestEqual(*FString::Printf(TEXT("'%s': the mesh path is the mesh loading draws"), *Where), Read->MeshPathOutput.ToString(), FSoftObjectPath(DrawnAsset).ToString());
			TestTrue(*FString::Printf(TEXT("'%s': the visualization reads Valid"), *Where), Read->Visualization.Status == Read::EReadStatus::Valid);
			TestEqual(*FString::Printf(TEXT("'%s': the visualization is the loaded component's"), *Where), Read->VisualizationOutput, VisualizationText(LiveFragment));
			TestEqual(*FString::Printf(TEXT("'%s': the visibility is the loaded component's"), *Where), Read->bVisibleOutput, Mesh->IsVisible());
			TestTrue(*FString::Printf(TEXT("'%s': the override materials read Valid"), *Where), Read->Materials.Status == Read::EReadStatus::Valid);
			continue;
		}
		++NumProcedural;
		TestTrue(*FString::Printf(TEXT("'%s': loading draws a mesh of the capsule's own, not its Mesh asset"), *Where), DrawnAsset != nullptr && DrawnAsset->HasAnyFlags(RF_Transient));
		for (const TPair<const TCHAR*, const Read::FReadResult*>& Reader : { TPair<const TCHAR*, const Read::FReadResult*>(TEXT("mesh path"), &Read->MeshPath), TPair<const TCHAR*, const Read::FReadResult*>(TEXT("visualization"), &Read->Visualization), TPair<const TCHAR*, const Read::FReadResult*>(TEXT("override materials"), &Read->Materials) })
		{
			TestTrue(*FString::Printf(TEXT("'%s': the %s reads Unavailable"), *Where, Reader.Key), Reader.Value->Status == Read::EReadStatus::Unavailable);
			TestTrue(*FString::Printf(TEXT("'%s': the %s says why (MeshNotFromAsset)"), *Where, Reader.Key), EnumHasAnyFlags(Reader.Value->Issues, EIssue::MeshNotFromAsset));
		}
		TestEqual(*FString::Printf(TEXT("'%s': the mesh path output is untouched"), *Where), Read->MeshPathOutput.ToString(), FString(TEXT("/Game/Untouched.Untouched")));
		FEntityMetaDataMeshComponentValues UntouchedFragment;
		UntouchedFragment.TranslucencySortPriority = 4321;
		TestEqual(*FString::Printf(TEXT("'%s': the visualization output is untouched, every field"), *Where), Read->VisualizationOutput, VisualizationText(UntouchedFragment));
		TestEqual(*FString::Printf(TEXT("'%s': the override materials output is untouched"), *Where), Read->NumMaterialsOutput, 0);
		TestTrue(*FString::Printf(TEXT("'%s': the record gives no mesh path"), *Where), Read->RawMeshPath.IsNull());
		TestTrue(*FString::Printf(TEXT("'%s': the mesh values builder fills what the record holds"), *Where), Read->bRawVisualization);
		TestTrue(*FString::Printf(TEXT("'%s': the mesh values builder gives no mesh asset"), *Where), Read->RawVisualizationMeshAsset.IsNull());
		TestEqual(*FString::Printf(TEXT("'%s': the mesh values builder gives the sort priority loading gives"), *Where), Read->RawTranslucencySortPriority, int64(Mesh->GetTranslucencySortPriority()));
		if (EditedSubjects.Contains(Name))
		{
			// Without it the comparison above could be of two defaults
			TestEqual(*FString::Printf(TEXT("'%s': loading keeps the sort priority set on the edited capsule"), *Where), int64(Mesh->GetTranslucencySortPriority()), int64(5));
		}
		TestTrue(*FString::Printf(TEXT("'%s': the material values builder fills what the record holds"), *Where), Read->bRawMaterialValues);
		TestFalse(*FString::Printf(TEXT("'%s': no material instance is built from the record, which gives no mesh"), *Where), Read->bRawMaterials);
	}
	AddInfo(FString::Printf(TEXT("%d components drawing their Mesh asset and %d capsules compared with loading."), NumAsset, NumProcedural));
	TestEqual(TEXT("Both capsules were compared"), NumProcedural, 2);
	TestTrue(TEXT("Components drawing their Mesh asset were compared"), NumAsset >= 1);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
