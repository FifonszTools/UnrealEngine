// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "HAL/PlatformTime.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestContentFolder.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Curves/CurveFloat.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "LevelEntity.h"
#include "SceneGraphUtil.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "PackageTools.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Component.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "EntityWorldMetaData.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "MetaData/Tests/MeshComponentMetaDataLiveMirrors.h"
#include "MeshEntityComponent.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "TransformEntityComponent.h"
#include "UObject/UObjectHash.h"
#include "Engine/Texture.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "Tests/Read/EntityMetaDataToolReaders.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Compose/EntityMetaDataCompose.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/UObjectIterator.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "Algo/Count.h"
#include "AssetRegistry/PackageReader.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "Misc/Paths.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/ObjectResource.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/PackageStructuredMetadataFormat.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"

/**
 * Every reader of the gym's metadata against loading, on one gym: the test builds the gym (PrepareGym) and the truck map (PrepareTruckMap)
 * once in its own folder, runs each check of FEntityMetaDataGymReadersTestBase on them in turn, and deletes the folder at the end. No check
 * changes a gym file, so each one reads the gym as it was built.
 *
 * Each check is named after what it checks (Checks below). Every event a check adds has that name for its context, so a failure names its
 * check, and a check that stops at a failed condition ends that check only: the next one runs. Each check's time is logged as an info.
 *
 * The order: the checks that only load and read first; then PackageTables, which reads every package file of the folder, the map the
 * visualization check saves included; then the stale record checks, which change the class metadata in memory (runtime redirects, packages
 * invalidated); last ReadWithoutLoading, which unloads every package of the folder before it reads the maps without loading them.
 *
 * The checks that ran with the Verse material wrappers left as they are by default (the structure and stale record checks) set them so for
 * their own duration (UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH): only the reading differs, the gym is saved with the test's settings.
 *
 * Automatic tier: about 21 s with the tier run alone in one editor (about 9 s building the gym, 10 s of checks, 2 s removing its folder);
 * its content is its own folder and the submitted test assets.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGymReadersTest, FEntityMetaDataGymReadersTestBase, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Gym.ReadersMatchLoading", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGymReadersTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	namespace Content = UE::EntityMetaData::Tests::Content;

	// The warnings the checks cause on purpose. Any number of entities read as not usable: the comparisons against loading still catch an
	// entity that turns unusable by mistake
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// Some checks read the gym's cube mesh components while their class, BasicShapes_cube, is not in memory
	AddExpectedMessagePlain(TEXT("names class '/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube', which is not in memory"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 34);
	// The map check of the test materials M_Test*: logged in an editor with a renderer, not in a -nullrhi run, so any number
	AddExpectedMessagePlain(TEXT("MapCheck: M_Test"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// PackageTables checks every package of the folder in detail, so the folder's own check at the end is not run
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GymReaders"), /*bInCheckPackageTables*/ false);
	FGym Gym;
	Gym.Root = TestContent.GetPackagePath();
	Gym.GymFolder = Gym.Root / TEXT("Gym");
	if (!Content::PrepareGym(*this, Gym.GymFolder, Gym.MapFilename, &Gym.InlineMapFilename))
	{
		return true;
	}
	Content::FTruckMapContent Truck;
	if (Content::PrepareTruckMap(*this, Gym.Root / TEXT("Truck"), Truck))
	{
		Gym.TruckMapPackage = Truck.MapPackage;
		Gym.TruckPrefabPath = GetPathNameSafe(Truck.Prefab);
	}

	using FCheck = bool (FEntityMetaDataGymReadersTestBase::*)(const FGym&);
	struct FNamedCheck
	{
		const TCHAR* Name;
		FCheck Check;
	};
	const FNamedCheck Checks[] =
	{
		{ TEXT("Parity.GymMatchesLoading"), &FEntityMetaDataGymReadersTestBase::CheckGymMatchesLoading },
		{ TEXT("NodeReaders.MatchLoading"), &FEntityMetaDataGymReadersTestBase::CheckNodeReadersMatchLoading },
		{ TEXT("NodeReaders.PathAndClassMatchLoading"), &FEntityMetaDataGymReadersTestBase::CheckNodeReadersPathAndClassMatchLoading },
		{ TEXT("EntityLevelsReport.Gym"), &FEntityMetaDataGymReadersTestBase::CheckEntityLevelsReport },
		{ TEXT("ResolvedStructureMatchesLiveTree"), &FEntityMetaDataGymReadersTestBase::CheckResolvedStructureMatchesLiveTree },
		{ TEXT("StructureRecord.MatchesLiveTree"), &FEntityMetaDataGymReadersTestBase::CheckStructureRecordMatchesLiveTree },
		{ TEXT("VisualizationRecord.MatchesLive"), &FEntityMetaDataGymReadersTestBase::CheckVisualizationRecordMatchesLive },
		{ TEXT("Visualization.MatchesLoading"), &FEntityMetaDataGymReadersTestBase::CheckVisualizationMatchesLoading },
		{ TEXT("Composed.LevelComponentOperations"), &FEntityMetaDataGymReadersTestBase::CheckLevelComponentOperations },
		{ TEXT("PrefabLevel.RecordIsSparse"), &FEntityMetaDataGymReadersTestBase::CheckPrefabRecordIsSparse },
		{ TEXT("PackageTables"), &FEntityMetaDataGymReadersTestBase::CheckPackageTables },
		{ TEXT("StaleRecord.TypesAndProperties"), &FEntityMetaDataGymReadersTestBase::CheckStaleRecordTypesAndProperties },
		{ TEXT("StaleRecord.PropagatesToInstances"), &FEntityMetaDataGymReadersTestBase::CheckStaleRecordPropagatesToInstances },
		{ TEXT("ReadWithoutLoading"), &FEntityMetaDataGymReadersTestBase::CheckReadWithoutLoading },
	};
	for (const FNamedCheck& Check : Checks)
	{
		const double Start = FPlatformTime::Seconds();
		PushContext(Check.Name);
		const bool bRanToItsEnd = (this->*Check.Check)(Gym);
		PopContext();
		AddInfo(FString::Printf(TEXT("[%s] %s in %.1f s"), Check.Name, bRanToItsEnd ? TEXT("ran to its end") : TEXT("stopped at a failed condition"), FPlatformTime::Seconds() - Start));
	}
	return true;
}

/** The tests of the command SceneGraph.EntityMetaData.BuildGym, which builds the gym (MakeGym) in a folder, deleting the previous gym there. */
namespace UE::EntityMetaData::Tests::GymCommandTest
{

/** Runs SceneGraph.EntityMetaData.BuildGym on InFolder from a new blank map (the command refuses to replace an open map with unsaved changes). */
static bool RunBuildGym(FAutomationTestBase& InTest, const FString& InFolder)
{
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const FString Command = FString::Printf(TEXT("SceneGraph.EntityMetaData.BuildGym %s"), *InFolder);
	return InTest.TestTrue(TEXT("The command SceneGraph.EntityMetaData.BuildGym exists"), IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, GEditor->GetEditorWorldContext().World()));
}

/** The folder on disk of the long package path InFolder, ending with '/'; empty when InFolder is not under a mounted content root. */
static FString GetFolderOnDisk(const FString& InFolder)
{
	FString Directory;
	return FPackageName::TryConvertLongPackageNameToFilename(InFolder + TEXT("/"), Directory) ? Directory : FString();
}

} // namespace UE::EntityMetaData::Tests::GymCommandTest

/**
 * SceneGraph.EntityMetaData.BuildGym deletes the previous gym's package files and tells the asset registry at once, so that the build and
 * the loading of the new gym's map, which run in the same frame, never see a deleted package listed. Without it the registry lists a
 * deleted package until the directory watcher reports the deletion, at the editor's next frame.
 *
 * Example: a previous gym in the test's folder F left the entity package F/Gym_Map/StaleEntity_0 (an entity package of the map: named after
 * the map, then the entity's name, which is unique to the build that made it, so the next build does not save it again). Before the
 * command the registry lists it; right after the command, in the same frame, the file is gone and the registry no longer lists it. The
 * stand-in is a curve asset, not an entity: what is checked is the registry's view of a deleted package file the command owns.
 *
 * Manual tier: the command builds and saves the whole gym (and makes the command's test material with a Verse build when it is missing).
 * Without the VerseEngineAssets plugin, whose shapes the gym uses, there is nothing to check (an info).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGymCommandForgetsDeletedPackagesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".GymCommand.RebuildForgetsDeletedPackages", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGymCommandForgetsDeletedPackagesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::GymCommandTest;
	if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
	{
		AddInfo(TEXT("The VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project: nothing to check."));
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GymCommand"));
	const FString Folder = TestContent.GetPackagePath();
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();

	// The previous gym's entity package, saved, listed by the registry, and unloaded (the command refuses to build over a loaded package)
	const FString StaleName(TEXT("StaleEntity_0"));
	const FString StalePackageName = UE::EntityMetaData::Tests::Content::GymPackage(Folder, UE::EntityMetaData::Tests::Content::GymMapName) / StaleName;
	const FString StaleFilename = FPackageName::LongPackageNameToFilename(StalePackageName, FPackageName::GetAssetPackageExtension());
	{
		UPackage* Package = CreatePackage(*StalePackageName);
		UCurveFloat* Asset = NewObject<UCurveFloat>(Package, *StaleName, RF_Public | RF_Standalone);
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		UTEST_TRUE("The previous gym's entity package is saved", UPackage::SavePackage(Package, Asset, *StaleFilename, Args));
		AssetRegistry.ScanModifiedAssetFiles({ StaleFilename });
		FText UnloadError;
		UTEST_TRUE("The previous gym's entity package is unloaded", UPackageTools::UnloadPackages(TArray<UPackage*>{ Package }, UnloadError, /*bUnloadDirtyPackages*/ true));
	}
	TArray<FAssetData> Listed;
	AssetRegistry.GetAssetsByPackageName(FName(*StalePackageName), Listed, /*bIncludeOnlyOnDiskAssets*/ true);
	UTEST_EQUAL("Before the command: the registry lists the previous gym's entity package", Listed.Num(), 1);

	// The command logs its errors, which fail the test; the warnings building the gym logs are accepted
	UE::EntityMetaData::Tests::Utils::ExpectGymBuildWarnings(*this);
	if (!RunBuildGym(*this, Folder))
	{
		return false;
	}
	UTEST_TRUE("The new gym's map is on disk", FPackageName::DoesPackageExist(UE::EntityMetaData::Tests::Content::GymPackage(Folder, UE::EntityMetaData::Tests::Content::GymMapName)));
	UTEST_FALSE("The previous gym's entity package file is deleted", IFileManager::Get().FileExists(*StaleFilename));
	Listed.Reset();
	AssetRegistry.GetAssetsByPackageName(FName(*StalePackageName), Listed, /*bIncludeOnlyOnDiskAssets*/ true);
	TestEqual(TEXT("Right after the command, in the same frame: the registry no longer lists the previous gym's entity package"), Listed.Num(), 0);
	return true;
}

/**
 * SceneGraph.EntityMetaData.BuildGym refuses, deleting nothing, a folder holding a file the gym does not write, even one whose name starts
 * like a gym asset's: the command deletes the previous gym's files, and would delete such a file with them.
 *
 * Example: the test's folder F holds Prefab_Base.txt (the name of the gym prefab Prefab_Base, another extension), then instead
 * Gym_Map/Notes.txt (in the folder of the map's entity packages, not a package file). Each time the command refuses (one error, expected),
 * the file is still there and no gym map was saved.
 *
 * Refused before anything is built, so quick. Without the VerseEngineAssets plugin, which the command checks for before the folder,
 * there is nothing to check (an info).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGymCommandRefusesForeignFileTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".GymCommand.RefusesForeignFile", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGymCommandRefusesForeignFileTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::GymCommandTest;
	if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
	{
		AddInfo(TEXT("The VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project: nothing to check."));
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GymCommandForeignFile"));
	const FString Folder = TestContent.GetPackagePath();
	const FString FolderOnDisk = GetFolderOnDisk(Folder);
	UTEST_FALSE("The test's folder is on disk", FolderOnDisk.IsEmpty());
	AddExpectedError(TEXT("which is not a file of the gym"), EAutomationExpectedErrorFlags::Contains, /*Occurrences*/ 2);

	for (const TCHAR* Foreign : { TEXT("Prefab_Base.txt"), TEXT("Gym_Map/Notes.txt") })
	{
		const FString ForeignFile = FolderOnDisk / Foreign;
		UTEST_TRUE(*FString::Printf(TEXT("'%s' is written"), Foreign), FFileHelper::SaveStringToFile(FString(TEXT("not a file of the gym")), *ForeignFile));
		if (!RunBuildGym(*this, Folder))
		{
			return false;
		}
		TestTrue(*FString::Printf(TEXT("'%s': still there, the command refused"), Foreign), IFileManager::Get().FileExists(*ForeignFile));
		TestFalse(*FString::Printf(TEXT("'%s': no gym map saved"), Foreign), FPackageName::DoesPackageExist(UE::EntityMetaData::Tests::Content::GymPackage(Folder, UE::EntityMetaData::Tests::Content::GymMapName)));
		IFileManager::Get().Delete(*ForeignFile);
	}
	return true;
}

/**
 * SceneGraph.EntityMetaData.BuildGym refuses, replacing nothing, an open map whose only unsaved change is in an external package: an entity
 * of the map saved in a file of its own (its owner saves its owned entities as external files), whose package is dirty while the map's
 * package is not. The build would replace the map with a new one and lose the change.
 *
 * Example: a map M saved in the test's folder F with an entity Moved under its level entity, saved in M's folder (F/M/...); Moved's package
 * is marked dirty. The command refuses (one error, expected): the open world is still M, Moved's package still dirty, no gym map saved.
 *
 * Manual tier, to keep the automatic tier short; refused before anything is built, so quick. Without the VerseEngineAssets plugin, which
 * the command checks for first, there is nothing to check (an info).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGymCommandRefusesDirtyExternalPackageTest, UE_ENTITY_METADATA_MANUAL_TESTS ".GymCommand.RefusesDirtyExternalPackage", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGymCommandRefusesDirtyExternalPackageTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
	{
		AddInfo(TEXT("The VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project: nothing to check."));
		return true;
	}
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GymCommandDirtyExternal"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / TEXT("DirtyExternal_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("The map is saved empty", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	UTEST_NOT_NULL("The map's level entity", LevelRoot);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, true);
	verse::entity* Moved = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(verse::entity::StaticClass())).SetEntityName(TEXT("Moved")));
	UTEST_NOT_NULL("The entity Moved", Moved);
	UTEST_TRUE("The map and its packages are saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bInSaveMapPackages*/ true));
	UPackage* MovedPackage = Moved->GetExternalPackage();
	UTEST_NOT_NULL("Moved is saved in a package", MovedPackage);
	UTEST_TRUE("Moved is saved in a package of its own", MovedPackage != World->GetPackage());
	MovedPackage->MarkPackageDirty();
	UTEST_FALSE("The map's own package is not dirty", World->GetPackage()->IsDirty());
	UTEST_TRUE("Moved's package is dirty", MovedPackage->IsDirty());

	AddExpectedError(TEXT("has unsaved changes"), EAutomationExpectedErrorFlags::Contains, /*Occurrences*/ 1);
	const FString Command = FString::Printf(TEXT("SceneGraph.EntityMetaData.BuildGym %s"), *(Folder / TEXT("Gym")));
	UTEST_TRUE("The command SceneGraph.EntityMetaData.BuildGym exists", IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, World));
	TestTrue(TEXT("The command refused: the open world is still the map"), GEditor->GetEditorWorldContext().World() == World);
	TestTrue(TEXT("The command refused: Moved's package is still dirty"), MovedPackage->IsDirty());
	TestFalse(TEXT("The command refused: no gym map saved"), FPackageName::DoesPackageExist(UE::EntityMetaData::Tests::Content::GymPackage(Folder / TEXT("Gym"), UE::EntityMetaData::Tests::Content::GymMapName)));
	return true;
}

namespace UE::EntityMetaData::Tests::NodeReaders
{

using namespace UE::EntityMetaData::Tests::Utils;
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/** InTexts sorted and joined, for comparing two sets as one line. */
static FString JoinSorted(TArray<FString> InTexts)
{
	InTexts.Sort();
	return FString::Join(InTexts, TEXT(", "));
}

/** The world transform the live entity renders at: its nearest transform component's, or identity when it has none. */
static FTransform GetLiveWorldTransform(verse::entity& InEntity)
{
	verse::entity* Current = &InEntity;
	while (Current != nullptr)
	{
		if (const verse::transform_component* Transform = Current->GetComponentByType<verse::transform_component>())
		{
			return Transform->GetGlobalFTransform();
		}
		const TOptional<TNonNullPtr<verse::entity>> Parent = Current->GetParent();
		Current = Parent.IsSet() ? static_cast<verse::entity*>(Parent.GetValue()) : nullptr;
	}
	return FTransform::Identity;
}

/**
 * The material values of a mesh as one line: each slot with its material, its wrapper class and every parameter, slots and parameters
 * sorted by name, values rounded to 4 decimals (the two sides read the same doubles, through different paths).
 */
static FString DescribeMaterials(const FEntityMetaDataMeshComponentMaterials& InMaterials)
{
	TArray<FString> Slots;
	for (const FEntityMetaDataMeshMaterialSlot& Slot : InMaterials.Slots)
	{
		TArray<FString> Parameters;
		for (const TPair<FName, double>& Parameter : Slot.ScalarParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=%.4f"), *Parameter.Key.ToString(), Parameter.Value));
		}
		for (const TPair<FName, FLinearColor>& Parameter : Slot.ColorParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=(%.4f,%.4f,%.4f,%.4f)"), *Parameter.Key.ToString(), Parameter.Value.R, Parameter.Value.G, Parameter.Value.B, Parameter.Value.A));
		}
		for (const TPair<FName, FSoftObjectPath>& Parameter : Slot.TextureParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=%s"), *Parameter.Key.ToString(), *Parameter.Value.ToString()));
		}
		Parameters.Sort();
		Slots.Add(FString::Printf(TEXT("%s{material %s, class %s, %s}"), *Slot.SlotName.ToString(), *Slot.Material.ToString(), *Slot.MaterialClass.ToString(), *FString::Join(Parameters, TEXT(" "))));
	}
	return JoinSorted(MoveTemp(Slots));
}

/**
 * Checks a reader's status against loading: the reader has output exactly when the loaded entity has what the reader reads, and reads
 * NotPresent otherwise.
 *
 * Results: true when the reader has output and the loaded entity has what it reads, so that the caller goes on to compare the values.
 */
static bool CheckPresence(FAutomationTestBase& InTest, const FString& InWhere, const TCHAR* InReader, const UE::EntityMetaData::Read::FReadResult& InRead, bool bInLoaded)
{
	using UE::EntityMetaData::Read::EReadStatus;
	if (bInLoaded)
	{
		return InTest.TestTrue(FString::Printf(TEXT("%s: %s reads (%s), as loading has it"), *InWhere, InReader, LexToString(InRead.Status)), InRead.HasOutput());
	}
	InTest.TestTrue(FString::Printf(TEXT("%s: %s reads NotPresent (%s), as loading does not have it"), *InWhere, InReader, LexToString(InRead.Status)), InRead.Status == EReadStatus::NotPresent);
	return false;
}

/**
 * Calls every public node reader on the node InNode of InTree and compares each answer with the entity loading made at the node's path.
 *
 * The readers, and what each is compared with:
 *   - ReadComponentValues of FEntityMetaDataTransformComponentValues: the local transform of the loaded entity's transform component;
 *   - BuildWorldTransform: the world transform the loaded entity renders at;
 *   - ReadComponentValues of FEntityMetaDataMeshComponentValues: the values and the visibility of the loaded mesh component;
 *   - ReadComponentValues of FEntityMetaDataMeshComponentMaterials: the material values of the loaded mesh component's slots;
 *   - GetMeshAssetPath: the mesh asset the loaded mesh component draws;
 *   - GetMeshComponentClass: the class of the loaded mesh component;
 *   - GetComponentClasses: the loaded components and their classes (transient components left out: runtime objects the metadata does not
 *     hold);
 *   - GetEntityClass: the class of the loaded entity;
 *   - ReadResolvedChildren: the names of the loaded children.
 *
 * Edge cases:
 *   - a reader of what the loaded entity lacks (a mesh, a transform of its own) must read NotPresent.
 */
static void CompareNodeReaders(FAutomationTestBase& InTest, UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, const TCHAR* InLabel)
{
	using namespace UE::EntityMetaData;
	const FSoftObjectPath Path = InTree.GetPath(InNode);
	const FString Where = FString::Printf(TEXT("%s '%s'"), InLabel, *Path.ToString());
	verse::entity* Live = Cast<verse::entity>(Path.ResolveObject());
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: loading created the entity"), *Where), Live))
	{
		return;
	}

	// The transforms
	const verse::transform_component* LiveTransform = Live->GetComponentByType<verse::transform_component>();
	FEntityMetaDataTransformComponentValues Transform;
	const Read::FReadResult TransformRead = Read::ReadComponentValues(InTree, InNode, Transform);
	if (CheckPresence(InTest, Where, TEXT("ReadComponentValues of the transform values"), TransformRead, LiveTransform != nullptr))
	{
		const FTransform LiveLocal = LiveTransform->GetLocalFTransform();
		InTest.TestTrue(FString::Printf(TEXT("%s: local transform %s as loaded %s"), *Where, *Transform.LocalTransform.ToString(), *LiveLocal.ToString()), Transform.LocalTransform.Equals(LiveLocal, KINDA_SMALL_NUMBER));
	}
	FTransform World;
	const Read::FReadResult WorldRead = Read::BuildWorldTransform(InTree, InNode, World);
	if (CheckPresence(InTest, Where, TEXT("BuildWorldTransform"), WorldRead, LiveTransform != nullptr))
	{
		const FTransform LiveWorld = GetLiveWorldTransform(*Live);
		InTest.TestTrue(FString::Printf(TEXT("%s: world transform %s as loaded %s"), *Where, *World.ToString(), *LiveWorld.ToString()), World.Equals(LiveWorld, KINDA_SMALL_NUMBER));
	}

	// The mesh
	const verse::mesh_component* LiveMesh = FindMeshComponent(*Live);
	FEntityMetaDataMeshComponentValues Values;
	const Read::FReadResult ValuesRead = Read::ReadComponentValues(InTree, InNode, Values);
	if (CheckPresence(InTest, Where, TEXT("ReadComponentValues of the mesh values"), ValuesRead, LiveMesh != nullptr))
	{
		InTest.TestEqual(FString::Printf(TEXT("%s: mesh values as loaded"), *Where), MeshValuesText(Values), MeshValuesText(ReadLiveMeshValues(*LiveMesh)));
		InTest.TestEqual(FString::Printf(TEXT("%s: visibility as loaded"), *Where), Values.IsVisible(), LiveMesh->IsVisible());
	}
	FEntityMetaDataMeshComponentMaterials Materials;
	const Read::FReadResult MaterialsRead = Read::ReadComponentValues(InTree, InNode, Materials);
	if (CheckPresence(InTest, Where, TEXT("ReadComponentValues of the mesh materials"), MaterialsRead, LiveMesh != nullptr))
	{
		FEntityMetaDataMeshComponentMaterials LiveMaterials;
		Read::BuildLiveMeshComponentMaterials(LiveMesh, LiveMaterials);
		InTest.TestEqual(FString::Printf(TEXT("%s: material values as loaded"), *Where), DescribeMaterials(Materials), DescribeMaterials(LiveMaterials));
	}
	FSoftObjectPath MeshPath;
	const Read::FReadResult MeshPathRead = Read::GetMeshAssetPath(InTree, InNode, MeshPath);
	if (CheckPresence(InTest, Where, TEXT("GetMeshAssetPath"), MeshPathRead, LiveMesh != nullptr))
	{
		InTest.TestEqual(FString::Printf(TEXT("%s: mesh asset as loaded"), *Where), MeshPath, FSoftObjectPath(LiveMesh->GetUEAsset()));
	}
	FTopLevelAssetPath MeshClass;
	const Read::FReadResult MeshClassRead = Read::GetMeshComponentClass(InTree, InNode, MeshClass);
	if (CheckPresence(InTest, Where, TEXT("GetMeshComponentClass"), MeshClassRead, LiveMesh != nullptr))
	{
		InTest.TestEqual(FString::Printf(TEXT("%s: mesh component class as loaded"), *Where), MeshClass.ToString(), FTopLevelAssetPath(LiveMesh->GetClass()).ToString());
	}

	// The components and their classes
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	const Read::FReadResult ComponentsRead = Read::GetComponentClasses(InTree, InNode, Components);
	if (InTest.TestTrue(FString::Printf(TEXT("%s: GetComponentClasses reads (%s)"), *Where, LexToString(ComponentsRead.Status)), ComponentsRead.HasOutput()))
	{
		TArray<FString> FromMetaData;
		for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
		{
			const UClass* Class = Component.Value.IsValid() ? FindObject<UClass>(Component.Value) : nullptr;
			if (Class != nullptr && Class->IsChildOf(verse::component::StaticClass()))
			{
				FromMetaData.Add(FString::Printf(TEXT("%s:%s"), *Component.Key.ToString(), *Component.Value.ToString()));
			}
		}
		TArray<FString> FromLoading;
		for (TNonNullPtr<verse::component> Component : Live->GetComponents())
		{
			if (!Component->HasAnyFlags(RF_Transient))
			{
				FromLoading.Add(FString::Printf(TEXT("%s:%s"), *Component->GetName(), *FTopLevelAssetPath(Component->GetClass()).ToString()));
			}
		}
		InTest.TestEqual(FString::Printf(TEXT("%s: components as loaded"), *Where), JoinSorted(MoveTemp(FromMetaData)), JoinSorted(MoveTemp(FromLoading)));
	}

	// The entity's class
	FTopLevelAssetPath EntityClass;
	const Read::FReadResult EntityClassRead = Read::GetEntityClass(InTree, InNode, EntityClass);
	if (InTest.TestTrue(FString::Printf(TEXT("%s: GetEntityClass reads (%s)"), *Where, LexToString(EntityClassRead.Status)), EntityClassRead.HasOutput()))
	{
		InTest.TestEqual(FString::Printf(TEXT("%s: entity class as loaded"), *Where), EntityClass.ToString(), FTopLevelAssetPath(Live->GetClass()).ToString());
	}

	// The children
	TArray<Read::FResolvedEntityId> Children;
	const Read::FReadResult ChildrenRead = Read::ReadResolvedChildren(InTree, InNode, Children);
	if (InTest.TestTrue(FString::Printf(TEXT("%s: ReadResolvedChildren reads (%s)"), *Where, LexToString(ChildrenRead.Status)), ChildrenRead.HasOutput()))
	{
		TArray<FString> FromMetaData;
		for (const Read::FResolvedEntityId Child : Children)
		{
			FromMetaData.Add(InTree.GetName(Child).ToString());
		}
		TArray<FString> FromLoading;
		for (TNonNullPtr<verse::entity> Child : Live->GetEntities())
		{
			FromLoading.Add(Child->GetName());
		}
		InTest.TestEqual(FString::Printf(TEXT("%s: children as loaded"), *Where), JoinSorted(MoveTemp(FromMetaData)), JoinSorted(MoveTemp(FromLoading)));
	}
}

} // namespace UE::EntityMetaData::Tests::NodeReaders

/**
 * Every public node reader, on stored nodes and on a template-only node, against loading.
 *
 * Content: the gym (MakeGym, generated in the test's own folder). Its entity Case43_UnsavedPrefabChild is an instance of the prefab
 * Prefab_LateChild, whose root holds a transform and a child Cube (a transform and a cube mesh). After the map was saved, Prefab_LateChild
 * gained a second child AddedAfterMapSave (a transform and a sphere mesh), which no package of the map saves.
 *
 * Steps: the map is loaded, and three nodes of the world's resolved entity tree are read (CompareNodeReaders):
 *   - Case43_UnsavedPrefabChild: a stored node with a transform, no mesh, and both children;
 *   - its child Cube: a stored node with a mesh;
 *   - its child AddedAfterMapSave: a template-only node with a mesh, which reads its values from Prefab_LateChild's template.
 *
 * Outcome, on each node: ReadComponentValues of the transform values, of the mesh values and of the mesh materials, BuildWorldTransform,
 * GetMeshAssetPath, GetMeshComponentClass, GetComponentClasses, GetEntityClass and ReadResolvedChildren give what the loaded entity has. A
 * reader of what the loaded entity lacks (the mesh readers of Case43_UnsavedPrefabChild) reads NotPresent.
 */
bool FEntityMetaDataGymReadersTestBase::CheckNodeReadersMatchLoading(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::NodeReaders;

	const FString& MapFilename = Gym.MapFilename;

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The gym world's resolved entity tree", Tree);

	const FName InstanceBaseNames[] = { FName(TEXT("Case43_UnsavedPrefabChild")) };
	const Read::FResolvedEntityId Instance = GymLookup::FindNode(*Tree, InstanceBaseNames);
	UTEST_TRUE("Case43_UnsavedPrefabChild is a node of the tree", Instance.IsSet());
	UTEST_TRUE("Case43_UnsavedPrefabChild is a stored node", Tree->HasStoreEntity(Instance));
	const Read::FResolvedEntityId Cube = GymLookup::FindResolvedChild(*Tree, Instance, FName(TEXT("Cube")));
	UTEST_TRUE("Its child Cube is a node of the tree", Cube.IsSet());
	UTEST_TRUE("Its child Cube is a stored node", Tree->HasStoreEntity(Cube));
	const Read::FResolvedEntityId Added = GymLookup::FindResolvedChild(*Tree, Instance, FName(TEXT("AddedAfterMapSave")));
	UTEST_TRUE("Its child AddedAfterMapSave is a node of the tree", Added.IsSet());
	UTEST_FALSE("Its child AddedAfterMapSave is a template-only node", Tree->HasStoreEntity(Added));

	CompareNodeReaders(*this, *Tree, Instance, TEXT("Stored node"));
	CompareNodeReaders(*this, *Tree, Cube, TEXT("Stored node with a mesh"));
	CompareNodeReaders(*this, *Tree, Added, TEXT("Template-only node"));
	return true;
}

/**
 * FResolvedEntityTree::FindByPath, FResolvedEntityTree::GetPath and GetEntityClass on every entity loading creates.
 *
 * Content: the gym (MakeGym, generated in the test's own folder): stored entities, prefab instances and the children their prefabs give
 * them, among them template-only nodes (Case43_UnsavedPrefabChild's child AddedAfterMapSave, which no package of the map saves).
 *
 * Steps: the map is loaded; every entity of its persistent level (every verse::entity outered to the level, class defaults, archetypes and
 * transient objects left out) is looked up by its path in the world's resolved entity tree.
 *
 * Outcome, for every loaded entity:
 *   - FindByPath of its path finds a node, and GetPath of that node is the loaded entity's path;
 *   - GetEntityClass of the node reads the loaded entity's class.
 * The tree has one node per loaded entity, and both stored and template-only nodes were checked.
 */
bool FEntityMetaDataGymReadersTestBase::CheckNodeReadersPathAndClassMatchLoading(const FGym& Gym)
{
	using namespace UE::EntityMetaData;

	const FString& MapFilename = Gym.MapFilename;

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);
	UTEST_NOT_NULL("The gym world has a persistent level", World->PersistentLevel.Get());
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The gym world's resolved entity tree", Tree);

	TArray<verse::entity*> Loaded;
	ForEachObjectWithOuter(World->PersistentLevel, [&Loaded](UObject* InObject)
	{
		if (verse::entity* Entity = Cast<verse::entity>(InObject); Entity != nullptr && IsValid(Entity) && !Entity->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_Transient))
		{
			Loaded.Add(Entity);
		}
	}, EGetObjectsFlags::IncludeNestedObjects);
	UTEST_TRUE("The gym map loads entities", !Loaded.IsEmpty());

	int32 NumStored = 0;
	int32 NumTemplateOnly = 0;
	for (verse::entity* Entity : Loaded)
	{
		const FSoftObjectPath Path(Entity);
		const Read::FResolvedEntityId Node = Tree->FindByPath(Path);
		if (!TestTrue(FString::Printf(TEXT("'%s': FindByPath finds a node"), *Path.ToString()), Node.IsSet()))
		{
			continue;
		}
		TestEqual(FString::Printf(TEXT("'%s': GetPath of the node found is the loaded path"), *Path.ToString()), Tree->GetPath(Node).ToString(), Path.ToString());
		FTopLevelAssetPath Class;
		const Read::FReadResult ClassRead = Read::GetEntityClass(*Tree, Node, Class);
		if (TestTrue(FString::Printf(TEXT("'%s': GetEntityClass reads (%s)"), *Path.ToString(), LexToString(ClassRead.Status)), ClassRead.HasOutput()))
		{
			TestEqual(FString::Printf(TEXT("'%s': the class is the loaded entity's"), *Path.ToString()), Class.ToString(), FTopLevelAssetPath(Entity->GetClass()).ToString());
		}
		NumStored += Tree->HasStoreEntity(Node) ? 1 : 0;
		NumTemplateOnly += Tree->HasStoreEntity(Node) ? 0 : 1;
	}
	TestEqual(TEXT("One node per loaded entity"), Tree->Num(), Loaded.Num());
	TestTrue(FString::Printf(TEXT("Stored nodes checked (%d)"), NumStored), NumStored > 0);
	TestTrue(FString::Printf(TEXT("Template-only nodes checked (%d)"), NumTemplateOnly), NumTemplateOnly > 0);
	return true;
}

namespace UE::EntityMetaData::Tests::ReadWithoutLoading
{

/**
 * An extra map to read, named on the command line (-EntityMetaDataReadWithoutLoadingMap=<long package name>), for example a large map made
 * locally that the test does not generate. Empty when the command line names no map.
 */
static FString GetCommandLineMapPackage()
{
	FString Package;
	FParse::Value(FCommandLine::Get(), TEXT("-EntityMetaDataReadWithoutLoadingMap="), Package);
	return Package;
}

/** One material a slot draws, as text: the material's path, or for a dynamic material instance its parent and every parameter it sets. */
static FString DescribeMaterial(const UMaterialInterface* InMaterial)
{
	const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(InMaterial);
	if (MID == nullptr)
	{
		return GetPathNameSafe(InMaterial);
	}

	FString Text = FString::Printf(TEXT("MID(%s"), *GetPathNameSafe(MID->Parent.Get()));
	for (const FScalarParameterValue& Value : MID->ScalarParameterValues)
	{
		Text += FString::Printf(TEXT(" %s=%f"), *Value.ParameterInfo.Name.ToString(), Value.ParameterValue);
	}
	for (const FVectorParameterValue& Value : MID->VectorParameterValues)
	{
		Text += FString::Printf(TEXT(" %s=%s"), *Value.ParameterInfo.Name.ToString(), *Value.ParameterValue.ToString());
	}
	for (const FTextureParameterValue& Value : MID->TextureParameterValues)
	{
		Text += FString::Printf(TEXT(" %s=%s"), *Value.ParameterInfo.Name.ToString(), *GetPathNameSafe(Value.ParameterValue));
	}
	return Text + TEXT(")");
}

/** A reader's answer as text: the reader's status, the entity's issues and the stale entries the reader reports (GetStaleEntryTexts). */
static FString DescribeRead(const Read::FReadResult& InRead)
{
	FString Text = FString::Printf(TEXT("%s(%s"), LexToString(InRead.Status), *LexToString(InRead.Issues));
	for (const FString& Field : InRead.GetStaleEntryTexts())
	{
		Text += TEXT(" ") + Field;
	}
	return Text + TEXT(")");
}

/**
 * What a consumer gets for every entity of the map from the store's readers, as text keyed by entity path: each reader's status and
 * issues next to the reader's value. Plus the entities' issues.
 */
struct FMapReadResult
{
	TMap<FString, FString> Outputs;
	TArray<FString> Issues;
	TSet<FName> PrefabPackages;
	int32 NumEntities = 0;
	int32 NumMeshes = 0;
};

static void ReadMap(const FString& InMapFilename, FName InMapPackage, FMapReadResult& Out)
{
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();

	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	FEntityMetaDataStore Store;
	FScanResult Result;
	ScanPackageMetaData(InMapFilename, InMapPackage, Options, Store, &Result);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);

	Out.NumEntities = Store.Num();
	// The readers are read through the store's resolved entity tree, the nodes a consumer holds
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	for (const FEntityMetaDataId StoreEntityId : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(Store))
	{
		const FString EntityPath = Store.GetEntityPath(StoreEntityId).ToString();
		if (Store.GetEntityIssues(StoreEntityId) != EIssue::None)
		{
			Out.Issues.Add(FString::Printf(TEXT("%s: %s"), *EntityPath, *LexToString(Store.GetEntityIssues(StoreEntityId))));
		}

		// Every prefab this entity derives from, so the test can check none of them was loaded by the read.
		for (FTopLevelAssetPath ClassPath = Store.GetClassPath(StoreEntityId); ClassPath.IsValid();)
		{
			const FEntityClassMetaData* Class = ClassMetaData != nullptr ? ClassMetaData->Find(ClassPath) : nullptr;
			if (Class == nullptr)
			{
				break;
			}
			Out.PrefabPackages.Add(Class->PackageName);
			ClassPath = Class->ParentClassPath;
		}

		// The readers a consumer calls, so that each reader's status is compared along with the reader's value (a status only one of the
		// two reads gives is a difference too). A store entity loading does not create has no node: nothing to read
		const Read::FResolvedEntityId Entity = Tree->FindByStoreEntity(StoreEntityId);
		if (!Entity.IsSet())
		{
			Out.Outputs.Add(EntityPath, TEXT("not in the resolved tree"));
			continue;
		}
		FString Text;
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult VisualizationRead = Read::ReadComponentValues(*Tree, Entity, Visualization);
		Text += TEXT("visualization=") + DescribeRead(VisualizationRead);
		if (VisualizationRead.HasOutput())
		{
			++Out.NumMeshes;
			FString VisualizationText;
			FEntityMetaDataMeshComponentValues::StaticStruct()->ExportText(VisualizationText, &Visualization, nullptr, nullptr, PPF_None, nullptr);
			Text += TEXT(" ") + VisualizationText;
		}

		FSoftObjectPath MeshPath;
		const Read::FReadResult MeshRead = Read::GetMeshAssetPath(*Tree, Entity, MeshPath);
		Text += TEXT(" mesh=") + DescribeRead(MeshRead);
		if (MeshRead.HasOutput())
		{
			Text += TEXT(" ") + MeshPath.ToString();
		}

		TArray<TObjectPtr<UMaterialInterface>> Materials;
		const Read::FReadResult MaterialsRead = UE::EntityMetaData::Tests::BuildMeshMaterialsForTools(*Tree, Entity, GetTransientPackage(), Materials);
		Text += TEXT(" materials=") + DescribeRead(MaterialsRead);
		for (const TObjectPtr<UMaterialInterface>& Material : Materials)
		{
			Text += TEXT(" slot=") + DescribeMaterial(Material);
		}

		FTransform World;
		const Read::FReadResult TransformRead = Read::BuildWorldTransform(*Tree, Entity, World);
		Text += TEXT(" transform=") + DescribeRead(TransformRead);
		if (TransformRead.HasOutput())
		{
			Text += TEXT(" ") + World.ToString();
		}
		Out.Outputs.Add(EntityPath, MoveTemp(Text));
	}
}

} // namespace UE::EntityMetaData::Tests::ReadWithoutLoading

/**
 * Reading a map's metadata works without loading the map or any prefab it places, which is what the metadata is for.
 *
 * The maps: the truck map and the gym, generated in the test's own folder where the plugins they use are enabled, then unloaded with their
 * prefabs as a new editor process would start (ResetSessionForNextStep); and a map the command line names (GetCommandLineMapPackage).
 *
 * Per map: reads the metadata while neither the map nor its prefabs are in memory, and checks that no entity is flagged
 * (a type that is only on disk, such as a prefab's generated class, is not stale) and that the read loaded none of those
 * packages. Then loads the map for real, reads the same metadata again, and checks that every entity's render inputs
 * (visualization, visibility, mesh, slot materials, world transform), with the status and issues each reader reports, and the
 * entities' issues are the same both ways.
 *
 * Only meaningful in a process where those packages are not in memory: the generated content is unloaded after it is made; for a map the
 * command line names, run the test on its own in a fresh editor. A map whose packages are already in memory is skipped with a warning
 * rather than passed.
 */
bool FEntityMetaDataGymReadersTestBase::CheckReadWithoutLoading(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::ReadWithoutLoading;

	TArray<FString> MapPackages;
	if (!Gym.TruckMapPackage.IsEmpty())
	{
		MapPackages.Add(Gym.TruckMapPackage);
	}
	MapPackages.Add(UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, UE::EntityMetaData::Tests::Content::GymMapName));
	// The generated maps and prefabs out of memory, as a new editor process would start
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { Gym.Root },
		.RescanPaths = { Gym.Root },
	};
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("ReadWithoutLoading after generating the content"));
	const FString CommandLineMapPackage = GetCommandLineMapPackage();
	if (!CommandLineMapPackage.IsEmpty())
	{
		MapPackages.Add(CommandLineMapPackage);
	}

	int32 NumMapsChecked = 0;
	for (const FString& MapPackageName : MapPackages)
	{
		const TCHAR* MapPackage = *MapPackageName;
		FString MapFilename;
		if (!FPackageName::DoesPackageExist(MapPackage, &MapFilename))
		{
			AddInfo(FString::Printf(TEXT("'%s' is not present in this project."), MapPackage));
			continue;
		}
		if (FindPackage(nullptr, MapPackage) != nullptr)
		{
			AddWarning(FString::Printf(TEXT("'%s' is already loaded in this process, so a read without loading cannot be checked: run this test on its own in a fresh editor."), MapPackage));
			continue;
		}

		// Which packages were in memory before the read, so a prefab package found in memory afterwards can be told apart:
		// loaded by the read (an error), or already there (the read proves nothing for it).
		TSet<FName> LoadedBefore;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			LoadedBefore.Add(It->GetFName());
		}

		FMapReadResult WithoutLoading;
		ReadMap(MapFilename, FName(MapPackage), WithoutLoading);

		TArray<FName> AlreadyLoaded;
		for (const FName Package : WithoutLoading.PrefabPackages)
		{
			if (FindPackage(nullptr, *Package.ToString()) == nullptr)
			{
				continue;
			}
			if (LoadedBefore.Contains(Package))
			{
				AlreadyLoaded.Add(Package);
			}
			else
			{
				AddError(FString::Printf(TEXT("'%s': reading its metadata loaded the prefab package '%s'."), MapPackage, *Package.ToString()));
			}
		}
		if (!AlreadyLoaded.IsEmpty())
		{
			AddWarning(FString::Printf(TEXT("'%s': %d of its %d prefab packages were already in memory before the read (e.g. '%s'), so the read is only proven for the others: run this test on its own in a fresh editor."), MapPackage, AlreadyLoaded.Num(), WithoutLoading.PrefabPackages.Num(), *AlreadyLoaded[0].ToString()));
		}

		TestTrue(FString::Printf(TEXT("'%s' metadata read without loading has entities"), MapPackage), WithoutLoading.NumEntities > 0);
		TestTrue(FString::Printf(TEXT("'%s' read without loading flags no entity (%d flagged%s%s)"), MapPackage, WithoutLoading.Issues.Num(), WithoutLoading.Issues.IsEmpty() ? TEXT("") : TEXT(", first: "), WithoutLoading.Issues.IsEmpty() ? TEXT("") : *WithoutLoading.Issues[0]), WithoutLoading.Issues.IsEmpty());
		TestFalse(FString::Printf(TEXT("'%s' was not loaded by the read"), MapPackage), FindPackage(nullptr, MapPackage) != nullptr);

		// The reference: the same read once the map, and with it every prefab it places, is loaded.
		if (!TestTrue(FString::Printf(TEXT("'%s' loaded for the reference read"), MapPackage), FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false) && FindPackage(nullptr, MapPackage) != nullptr))
		{
			continue;
		}
		FMapReadResult Loaded;
		ReadMap(MapFilename, FName(MapPackage), Loaded);

		TestEqual(FString::Printf(TEXT("'%s' same entities both ways"), MapPackage), WithoutLoading.NumEntities, Loaded.NumEntities);
		TestEqual(FString::Printf(TEXT("'%s' same meshes both ways"), MapPackage), WithoutLoading.NumMeshes, Loaded.NumMeshes);
		int32 NumDifferent = 0;
		for (const TPair<FString, FString>& Pair : Loaded.Outputs)
		{
			const FString* Unloaded = WithoutLoading.Outputs.Find(Pair.Key);
			if (Unloaded == nullptr || *Unloaded != Pair.Value)
			{
				if (++NumDifferent <= 5)
				{
					AddError(FString::Printf(TEXT("'%s' builds differently without loading.\n  without loading: %s\n  loaded:          %s"), *Pair.Key, Unloaded != nullptr ? **Unloaded : TEXT("<missing>"), *Pair.Value));
				}
			}
		}
		// An entity only the read without loading lists: the entity counts compared earlier can still agree when as many other entities are
		// missing from that read
		for (const TPair<FString, FString>& Pair : WithoutLoading.Outputs)
		{
			if (!Loaded.Outputs.Contains(Pair.Key) && ++NumDifferent <= 5)
			{
				AddError(FString::Printf(TEXT("'%s' is listed without loading only.\n  without loading: %s"), *Pair.Key, *Pair.Value));
			}
		}
		// The entities' issues, which decide every reader, are the same both ways
		const TSet<FString> IssuesWithoutLoading(WithoutLoading.Issues);
		const TSet<FString> IssuesLoaded(Loaded.Issues);
		int32 NumIssueDifferences = 0;
		for (const FString& Issue : IssuesLoaded.Difference(IssuesWithoutLoading))
		{
			if (++NumIssueDifferences <= 5)
			{
				AddError(FString::Printf(TEXT("'%s' flagged only once loaded: %s"), MapPackage, *Issue));
			}
		}
		for (const FString& Issue : IssuesWithoutLoading.Difference(IssuesLoaded))
		{
			if (++NumIssueDifferences <= 5)
			{
				AddError(FString::Printf(TEXT("'%s' flagged only without loading: %s"), MapPackage, *Issue));
			}
		}
		AddInfo(FString::Printf(TEXT("'%s': %d entities, %d meshes, %d prefab packages; %d entities differ; %d flagged without loading, %d loaded, %d issue differences."), MapPackage, WithoutLoading.NumEntities, WithoutLoading.NumMeshes, WithoutLoading.PrefabPackages.Num(), NumDifferent, WithoutLoading.Issues.Num(), Loaded.Issues.Num(), NumIssueDifferences));
		++NumMapsChecked;
	}

	if (NumMapsChecked == 0)
	{
		AddInfo(TEXT("No test map was read without loading in this process."));
	}
	return true;
}

namespace UE::EntityMetaData::Tests::GymMatchesLoading
{

using namespace UE::EntityMetaData::Tests::Utils;
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/** InTexts sorted and joined, for comparing two sets as one line. */
static FString JoinSorted(TArray<FString> InTexts)
{
	InTexts.Sort();
	return FString::Join(InTexts, TEXT(", "));
}

/** The world transform the live entity renders at: its nearest transform component's, or identity when it has none. */
static FTransform GetLiveWorldTransform(verse::entity& InEntity)
{
	verse::entity* Current = &InEntity;
	while (Current != nullptr)
	{
		if (const verse::transform_component* Transform = Current->GetComponentByType<verse::transform_component>())
		{
			return Transform->GetGlobalFTransform();
		}
		const TOptional<TNonNullPtr<verse::entity>> Parent = Current->GetParent();
		Current = Parent.IsSet() ? static_cast<verse::entity*>(Parent.GetValue()) : nullptr;
	}
	return FTransform::Identity;
}

/**
 * The material values of a mesh as one line: each slot with its material, its wrapper class and every parameter, slots and parameters
 * sorted by name, values rounded to 4 decimals (the two sides read the same doubles, through different paths).
 */
static FString DescribeMaterials(const FEntityMetaDataMeshComponentMaterials& InMaterials)
{
	TArray<FString> Slots;
	for (const FEntityMetaDataMeshMaterialSlot& Slot : InMaterials.Slots)
	{
		TArray<FString> Parameters;
		for (const TPair<FName, double>& Parameter : Slot.ScalarParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=%.4f"), *Parameter.Key.ToString(), Parameter.Value));
		}
		for (const TPair<FName, FLinearColor>& Parameter : Slot.ColorParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=(%.4f,%.4f,%.4f,%.4f)"), *Parameter.Key.ToString(), Parameter.Value.R, Parameter.Value.G, Parameter.Value.B, Parameter.Value.A));
		}
		for (const TPair<FName, FSoftObjectPath>& Parameter : Slot.TextureParameters)
		{
			Parameters.Add(FString::Printf(TEXT("%s=%s"), *Parameter.Key.ToString(), *Parameter.Value.ToString()));
		}
		Parameters.Sort();
		Slots.Add(FString::Printf(TEXT("%s{material %s, class %s, %s}"), *Slot.SlotName.ToString(), *Slot.Material.ToString(), *Slot.MaterialClass.ToString(), *FString::Join(Parameters, TEXT(" "))));
	}
	return JoinSorted(MoveTemp(Slots));
}

/** What the comparison of one entity counted. */
struct FGymComparison
{
	int32 NumEntities = 0;
	int32 NumTemplateOnly = 0;
	int32 NumTransforms = 0;
	int32 NumMeshes = 0;
	int32 NumSlots = 0;
	TSet<FSoftObjectPath> Reached;
};

/**
 * Compares the metadata of one node of InTree, read through the readers a consumer calls, with the live entity loading made at
 * the same path: the children (ReadResolvedChildren, by base name), the components with their classes (GetComponentClasses; transient live
 * components left out, runtime objects the metadata does not hold), the local and world transforms (ReadComponentValues of the transform
 * values, BuildWorldTransform), and for a mesh its values, visibility, asset and material values (ReadComponentValues of the mesh values and
 * of the mesh materials, GetMeshAssetPath).
 */
static void CompareEntity(FAutomationTestBase& InTest, UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity, FGymComparison& Out)
{
	using namespace UE::EntityMetaData;
	++Out.NumEntities;
	Out.NumTemplateOnly += InTree.HasStoreEntity(InEntity) ? 0 : 1;
	const FSoftObjectPath Path = InTree.GetPath(InEntity);
	Out.Reached.Add(Path);
	const FString Where = Path.ToString();
	verse::entity* Live = Cast<verse::entity>(Path.ResolveObject());
	if (Live == nullptr)
	{
		InTest.AddError(FString::Printf(TEXT("'%s' is in the metadata%s, and loading did not create it."), *Where, InTree.HasStoreEntity(InEntity) ? TEXT("") : TEXT(" (template-only)")));
		return;
	}

	// The children
	TArray<Read::FResolvedEntityId> Children;
	const Read::FReadResult ChildrenRead = UE::EntityMetaData::Read::ReadResolvedChildren(InTree, InEntity, Children);
	if (InTest.TestTrue(FString::Printf(TEXT("'%s' children read from metadata (%s)"), *Where, LexToString(ChildrenRead.Status)), ChildrenRead.HasOutput()))
	{
		TArray<FString> FromMetaData;
		for (const Read::FResolvedEntityId Child : Children)
		{
			FromMetaData.Add(GymLookup::BaseNameOf(InTree.GetName(Child)).ToString());
		}
		TArray<FString> FromLoading;
		for (TNonNullPtr<verse::entity> Child : Live->GetEntities())
		{
			FromLoading.Add(GymLookup::BaseNameOf(Child->GetFName()).ToString());
		}
		InTest.TestEqual(FString::Printf(TEXT("'%s' children from metadata as loaded"), *Where), JoinSorted(MoveTemp(FromMetaData)), JoinSorted(MoveTemp(FromLoading)));
	}

	// The components and their classes. Only component classes, as the structure record test reads them
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	const Read::FReadResult ComponentsRead = UE::EntityMetaData::Read::GetComponentClasses(InTree, InEntity, Components);
	if (InTest.TestTrue(FString::Printf(TEXT("'%s' components read from metadata (%s)"), *Where, LexToString(ComponentsRead.Status)), ComponentsRead.HasOutput()))
	{
		TArray<FString> FromMetaData;
		for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
		{
			const UClass* Class = Component.Value.IsValid() ? FindObject<UClass>(Component.Value) : nullptr;
			if (Class != nullptr && Class->IsChildOf(verse::component::StaticClass()))
			{
				FromMetaData.Add(FString::Printf(TEXT("%s:%s"), *Component.Key.ToString(), *Component.Value.ToString()));
			}
		}
		TArray<FString> FromLoading;
		for (TNonNullPtr<verse::component> Component : Live->GetComponents())
		{
			if (!Component->HasAnyFlags(RF_Transient))
			{
				FromLoading.Add(FString::Printf(TEXT("%s:%s"), *Component->GetName(), *FTopLevelAssetPath(Component->GetClass()).ToString()));
			}
		}
		InTest.TestEqual(FString::Printf(TEXT("'%s' components from metadata as loaded"), *Where), JoinSorted(MoveTemp(FromMetaData)), JoinSorted(MoveTemp(FromLoading)));
	}

	// The transforms
	const verse::transform_component* LiveTransform = Live->GetComponentByType<verse::transform_component>();
	FEntityMetaDataTransformComponentValues Transform;
	const Read::FReadResult TransformRead = UE::EntityMetaData::Read::ReadComponentValues(InTree, InEntity, Transform);
	InTest.TestEqual(FString::Printf(TEXT("'%s' has a transform from metadata (%s) exactly when loaded"), *Where, LexToString(TransformRead.Status)), TransformRead.HasOutput(), LiveTransform != nullptr);
	if (TransformRead.HasOutput() && LiveTransform != nullptr)
	{
		++Out.NumTransforms;
		const FTransform LiveLocal = LiveTransform->GetLocalFTransform();
		InTest.TestTrue(FString::Printf(TEXT("'%s' local transform from metadata %s as loaded %s"), *Where, *Transform.LocalTransform.ToString(), *LiveLocal.ToString()), Transform.LocalTransform.Equals(LiveLocal, KINDA_SMALL_NUMBER));
		FTransform World;
		const Read::FReadResult WorldRead = UE::EntityMetaData::Read::BuildWorldTransform(InTree, InEntity, World);
		const FTransform LiveWorld = GetLiveWorldTransform(*Live);
		InTest.TestTrue(FString::Printf(TEXT("'%s' world transform from metadata %s (%s) as loaded %s"), *Where, *World.ToString(), LexToString(WorldRead.Status), *LiveWorld.ToString()), WorldRead.HasOutput() && World.Equals(LiveWorld, KINDA_SMALL_NUMBER));
	}

	// The mesh
	const verse::mesh_component* LiveMesh = FindMeshComponent(*Live);
	FEntityMetaDataMeshComponentValues Values;
	const Read::FReadResult MeshRead = UE::EntityMetaData::Read::ReadComponentValues(InTree, InEntity, Values);
	if (!InTest.TestEqual(FString::Printf(TEXT("'%s' has mesh values from metadata (%s) exactly when it has a mesh loaded"), *Where, LexToString(MeshRead.Status)), MeshRead.HasOutput(), LiveMesh != nullptr) || LiveMesh == nullptr)
	{
		return;
	}
	++Out.NumMeshes;
	InTest.TestEqual(FString::Printf(TEXT("'%s' mesh values from metadata as loaded"), *Where), MeshValuesText(Values), MeshValuesText(ReadLiveMeshValues(*LiveMesh)));
	InTest.TestEqual(FString::Printf(TEXT("'%s' visibility from metadata as loaded"), *Where), Values.IsVisible(), LiveMesh->IsVisible());
	FSoftObjectPath MeshPath;
	const Read::FReadResult MeshPathRead = UE::EntityMetaData::Read::GetMeshAssetPath(InTree, InEntity, MeshPath);
	InTest.TestTrue(FString::Printf(TEXT("'%s' mesh asset read from metadata (%s)"), *Where, LexToString(MeshPathRead.Status)), MeshPathRead.HasOutput());
	InTest.TestEqual(FString::Printf(TEXT("'%s' mesh asset from metadata (%s) as loaded"), *Where, LexToString(MeshPathRead.Status)), MeshPath, FSoftObjectPath(LiveMesh->GetUEAsset()));
	FEntityMetaDataMeshComponentMaterials Materials;
	const Read::FReadResult MaterialsRead = UE::EntityMetaData::Read::ReadComponentValues(InTree, InEntity, Materials);
	FEntityMetaDataMeshComponentMaterials LiveMaterials;
	UE::EntityMetaData::Read::BuildLiveMeshComponentMaterials(LiveMesh, LiveMaterials);
	Out.NumSlots += LiveMaterials.Slots.Num();
	// An answer the values can be compared on: no slot from an Unavailable read is not a mesh without slots
	InTest.TestTrue(FString::Printf(TEXT("'%s' material values read from metadata (%s)"), *Where, LexToString(MaterialsRead.Status)), MaterialsRead.HasOutput());
	InTest.TestEqual(FString::Printf(TEXT("'%s' material values from metadata (%s) as loaded"), *Where, LexToString(MaterialsRead.Status)), DescribeMaterials(Materials), DescribeMaterials(LiveMaterials));
}

} // namespace UE::EntityMetaData::Tests::GymMatchesLoading

/**
 * Every entity of the gym, its metadata against loading. The gym (MakeGym, generated in the test's own folder) holds one instance per
 * combination the format represents: instances of base, derived, nested and chained prefabs, children and components added, removed and
 * replaced at every level, render flags, the material cases (a slot replaced, scalar, color and texture parameters at a derived prefab, at
 * an instance and through a nested prefab, where their plugins are enabled) and a child no package of the map saves (Case43, template-only).
 *
 * The map is loaded, and every node of the world's resolved entity tree is visited (template-only entities included). For each entity,
 * every reader a consumer calls is compared with the live entity at the same path (CompareEntity): children, components and classes, local
 * and world transform, mesh values, visibility, mesh asset and material values. Then each live entity of the map under an entity the tree
 * holds (transient ones left out: runtime objects) must be held by the tree too.
 *
 * Both maps of the gym are checked: the main map (every case; with one file per entity on, the level root and each instance save their
 * owned entities in packages of their own, and so do the prefabs' templates but for a nested prefab instance, see MakeGym) and the inline
 * map (a few cases with every entity in the map package itself, the level root's included: a placed instance whose child is moved, added or
 * removed, a nested instance, and an entity authored in the map with an inline child).
 *
 * Why one more test over the gym: the others compare one aspect each (ResolvedStructureMatchesLiveTree the child sets and removals,
 * StructureRecord.MatchesLiveTree the components and meshes from the composed record, Visualization.MatchesLoading the meshes only); this one
 * covers every entity, with or without a mesh, through the public readers alone.
 */
bool FEntityMetaDataGymReadersTestBase::CheckGymMatchesLoading(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GymMatchesLoading;

	const FString& MapFilename = Gym.MapFilename;
	const FString& InlineMapFilename = Gym.InlineMapFilename;

	// Loads one map of the gym and compares every entity its metadata lists with loading, both ways; MapLabel names the map in the messages
	const auto CompareMap = [this](const FString& Filename, const TCHAR* MapLabel, FGymComparison& Comparison) -> bool
	{
		if (!TestTrue(FString::Printf(TEXT("%s: the map loaded"), MapLabel), FEditorFileUtils::LoadMap(Filename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false)))
		{
			return false;
		}
		UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		if (!TestNotNull(FString::Printf(TEXT("%s: the gym world has entity metadata"), MapLabel), WorldMetaData) || !TestNotNull(FString::Printf(TEXT("%s: class metadata is available"), MapLabel), ClassMetaData))
		{
			return false;
		}
		WorldMetaData->Refresh();
		Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		if (!TestNotNull(FString::Printf(TEXT("%s: the gym world's resolved entity tree"), MapLabel), Tree))
		{
			return false;
		}
		Tree->ForEachDepthFirst([this, Tree, &Comparison](Read::FResolvedEntityId Entity, int32 Depth)
		{
			CompareEntity(*this, *Tree, Entity, Comparison);
		});

		// The other direction: no live entity under an entity the tree holds that the tree does not hold itself (the roots are the store's)
		int32 NumLive = 0;
		for (TObjectIterator<verse::entity> It; It; ++It)
		{
			const TOptional<TNonNullPtr<verse::entity>> Parent = It->GetParent();
			if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate() || It->HasAnyFlags(RF_Transient) || !Parent.IsSet() || !Comparison.Reached.Contains(FSoftObjectPath(static_cast<verse::entity*>(Parent.GetValue()))))
			{
				continue;
			}
			++NumLive;
			if (!Comparison.Reached.Contains(FSoftObjectPath(*It)))
			{
				AddError(FString::Printf(TEXT("%s: '%s' is loaded under an entity the metadata lists, and the metadata does not list it."), MapLabel, *It->GetPathName()));
			}
		}
		AddInfo(FString::Printf(TEXT("%s: compared %d entities (%d template-only; %d loaded under a compared one): %d transforms, %d meshes, %d material slots."), MapLabel, Comparison.NumEntities, Comparison.NumTemplateOnly, NumLive, Comparison.NumTransforms, Comparison.NumMeshes, Comparison.NumSlots));
		return true;
	};

	FGymComparison Comparison;
	if (CompareMap(MapFilename, TEXT("Main map"), Comparison))
	{
		TestTrue(TEXT("The gym's entities were compared"), Comparison.NumEntities > 100 && Comparison.NumMeshes > 0 && Comparison.NumTransforms > 0);
		TestTrue(TEXT("The gym's template-only child (Case43_UnsavedPrefabChild's AddedAfterMapSave) was compared"), Comparison.NumTemplateOnly > 0);
		if (UE::EntityMetaData::Tests::Content::HasGymMaterialCasePlugins())
		{
			TestTrue(TEXT("The material cases' slots were compared"), Comparison.NumSlots > 0);
		}
	}
	FGymComparison InlineComparison;
	if (CompareMap(InlineMapFilename, TEXT("Inline map"), InlineComparison))
	{
		TestTrue(TEXT("The inline map's entities were compared"), InlineComparison.NumEntities > 10 && InlineComparison.NumMeshes > 0);
	}
	return true;
}

namespace UE::EntityMetaData::Tests::PackageTables
{

/** The package's own tables, as its header holds them. */
struct FTables
{
	TSet<FString> ImportPaths;
	TSet<FString> ExportPaths;
	TSet<FString> SoftPaths;
	TSet<FNameEntryId> ObjectNames;

	/**
	 * The names the package's export data references (the first NamesReferencedFromExportDataCount names of its name map): names the package
	 * holds for its own reasons. The structured metadata's names are harvested as header names, so a name only a record uses is not here.
	 */
	TSet<FNameEntryId> ExportDataNames;

	/** Every name of the package's name map, by display entry. */
	TSet<FNameEntryId> MapDisplayNames;

	/** Each export by its outer (INDEX_NONE for the package) and its object name. */
	TMap<TPair<int32, FName>, int32> ExportsByOuterAndName;

	bool HasObjectPath(const FString& InPath) const
	{
		return ImportPaths.Contains(InPath) || ExportPaths.Contains(InPath);
	}

	bool HasObjectName(FName InName) const
	{
		return ObjectNames.Contains(InName.GetComparisonIndex());
	}

	/** In the name map for a reason of the package's own: an object name, or a name its export data references. */
	bool HasName(FName InName) const
	{
		const FNameEntryId Id = InName.GetComparisonIndex();
		return ObjectNames.Contains(Id) || ExportDataNames.Contains(Id);
	}

	/** A name of the package's name map, case-exact, whatever its number. */
	bool HasMapName(FName InName) const
	{
		return MapDisplayNames.Contains(InName.GetDisplayIndex());
	}

	/** The export named InName whose outer is the export InOuterExport; INDEX_NONE when none. */
	int32 FindExport(int32 InOuterExport, FName InName) const
	{
		const int32* Found = ExportsByOuterAndName.Find(TPair<int32, FName>(InOuterExport, InName));
		return Found != nullptr ? *Found : INDEX_NONE;
	}
};

/** One stored reference the package's tables do not hold. */
struct FAbsent
{
	FString Package;
	FString Entity;
	FString Kind;
	FString Value;
	FString Detail;
};

/** The FString serialized at InIndex of InBytes (an int32 length, negative for UTF-16, the characters, a terminator), when printable. */
static bool TryReadString(TConstArrayView<uint8> InBytes, int32 InIndex, FString& OutString, int32& OutSize)
{
	const int32 Num = InBytes.Num();
	if (InIndex + 4 > Num)
	{
		return false;
	}
	int32 Length = 0;
	FMemory::Memcpy(&Length, InBytes.GetData() + InIndex, 4);
	if (Length > 1 && Length <= 1024 && InIndex + 4 + Length <= Num && InBytes[InIndex + 4 + Length - 1] == 0)
	{
		for (int32 Char = 0; Char < Length - 1; ++Char)
		{
			const uint8 Value = InBytes[InIndex + 4 + Char];
			if (Value < 0x20 || Value > 0x7e)
			{
				return false;
			}
		}
		OutString = FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(InBytes.GetData() + InIndex + 4), Length - 1);
		OutSize = 4 + Length;
		return true;
	}
	if (Length < -1 && Length >= -1024 && InIndex + 4 + (-Length) * 2 <= Num)
	{
		const int32 Chars = -Length;
		const uint8* Data = InBytes.GetData() + InIndex + 4;
		if (Data[(Chars - 1) * 2] != 0 || Data[(Chars - 1) * 2 + 1] != 0)
		{
			return false;
		}
		FString Text;
		for (int32 Char = 0; Char < Chars - 1; ++Char)
		{
			const uint16 Value = uint16(Data[Char * 2]) | (uint16(Data[Char * 2 + 1]) << 8);
			if (Value < 0x20 || Value == 0x7f || Value > 0xfffd)
			{
				return false;
			}
			Text.AppendChar(TCHAR(Value));
		}
		OutString = MoveTemp(Text);
		OutSize = 4 + Chars * 2;
		return true;
	}
	return false;
}

/**
 * The strings a block of record bytes holds: string values, since every name is written as an index into the record's names (FRecordTables),
 * found by shape. A one-character string followed by another string where its characters would be is an element count followed by the first element
 * (a count of 2 reads as a length of 2), and is skipped as the count.
 */
static void ScanStrings(TConstArrayView<uint8> InBytes, TArray<FString>& Out)
{
	int32 Index = 0;
	while (Index + 4 <= InBytes.Num())
	{
		FString String;
		int32 Size = 0;
		if (!TryReadString(InBytes, Index, String, Size))
		{
			++Index;
			continue;
		}
		FString Next;
		int32 NextSize = 0;
		if (String.Len() == 1 && TryReadString(InBytes, Index + 4, Next, NextSize))
		{
			Index += 4;
			continue;
		}
		Out.Add(MoveTemp(String));
		Index += Size;
	}
}

/**
 * The names a block of record bytes holds as strings, found by shape: the index -1 followed by the name as an FString. The writer never writes
 * one, and the reader refuses one (-1 is an index the record's names do not hold, FRecordTables).
 */
static void ScanNameStrings(TConstArrayView<uint8> InBytes, TArray<FString>& Out)
{
	int32 Index = 0;
	while (Index + 8 <= InBytes.Num())
	{
		int32 Marker = 0;
		FMemory::Memcpy(&Marker, InBytes.GetData() + Index, 4);
		FString String;
		int32 Size = 0;
		if (Marker == -1 && TryReadString(InBytes, Index + 4, String, Size))
		{
			Out.Add(MoveTemp(String));
			Index += 4 + Size;
			continue;
		}
		++Index;
	}
}

/**
 * Whether a string of a block of bytes is an object path: a path inside the bytes is one the asset header patcher could not rewrite, and a
 * record holds every asset path in its asset paths (the package's soft object path table) and no other path.
 */
static bool LooksLikeObjectPath(const FString& InValue)
{
	int32 Dot = INDEX_NONE;
	return InValue.StartsWith(TEXT("/")) && InValue.FindChar(TEXT('.'), Dot);
}

static const TCHAR* OperationName(EOverriddenPropertyOperation InOperation)
{
	switch (InOperation)
	{
	case EOverriddenPropertyOperation::None: return TEXT("None");
	case EOverriddenPropertyOperation::Modified: return TEXT("Modified");
	case EOverriddenPropertyOperation::Replace: return TEXT("Replace");
	case EOverriddenPropertyOperation::Add: return TEXT("Add");
	case EOverriddenPropertyOperation::Remove: return TEXT("Remove");
	default: return TEXT("Other");
	}
}

/**
 * The metadata of the root packages the checked records belong to, read once per run: the template store of a prefab (its class
 * metadata) or the store a map package's scan gives (its externally saved entities included). What the records are decoded over comes
 * from there: the components of each record's inherited level (Tests::Utils::GetInheritedComponentNames).
 */
struct FRootStores
{
	TMap<FName, TUniquePtr<UE::EntityMetaData::FEntityMetaDataStore>> MapStores;

	/**
	 * The names of the components the record of the entity at InEntityPath is read over, in OutNames. False, with an error in OutError, when its
	 * root package's metadata cannot be read or does not hold the entity.
	 */
	bool GetInheritedNames(const FString& InEntityPath, TArray<FName>& OutNames, FString& OutError)
	{
		using namespace UE::EntityMetaData;
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		if (ClassMetaData == nullptr)
		{
			OutError = TEXT("the class metadata is not available (entity metadata off)");
			return false;
		}
		const FSoftObjectPath Path(InEntityPath);
		const FString AssetName = Path.GetAssetName();
		const FEntityMetaDataStore* Store = nullptr;
		if (AssetName.StartsWith(DEFAULT_OBJECT_PREFIX))
		{
			// A prefab's template entity: its class's template store
			const FTopLevelAssetPath ClassPath(Path.GetLongPackageFName(), FName(*AssetName.RightChop(FCString::Strlen(DEFAULT_OBJECT_PREFIX))));
			const FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(ClassPath);
			Store = Class != nullptr ? &Class->Templates : nullptr;
		}
		else
		{
			const FName RootPackage = Path.GetLongPackageFName();
			TUniquePtr<FEntityMetaDataStore>& Found = MapStores.FindOrAdd(RootPackage);
			if (!Found.IsValid())
			{
				Found = MakeUnique<FEntityMetaDataStore>();
				FString Filename;
				FScanOptions Options;
				Options.ClassProvider = ClassMetaData;
				if (!FPackageName::DoesPackageExist(RootPackage.ToString(), &Filename) || !ScanPackageMetaData(Filename, RootPackage, Options, *Found))
				{
					Found->Reset();
				}
			}
			Store = Found.Get();
		}
		const FEntityMetaDataId Id = Store != nullptr ? Store->FindEntity(Path) : FEntityMetaDataId();
		if (Store == nullptr || !Id.IsSet())
		{
			OutError = FString::Printf(TEXT("its root package's metadata (%s) does not hold the entity"), *Path.GetLongPackageName());
			return false;
		}
		OutNames = UE::EntityMetaData::Tests::Utils::GetInheritedComponentNames(*Store, Id, ClassMetaData);
		return true;
	}
};

/** Counts and absences of one run. */
struct FResults
{
	int32 NumPackages = 0;
	int32 NumRecords = 0;
	TMap<FString, int32> Checked;
	TArray<FAbsent> Absent;
	TArray<FString> Errors;
};

/**
 * Checks every reference of the records of one package file against the package's tables: the names and asset paths the bytes refer to
 * (FEntityMetaDataSavedRecord::NameTable, AssetPathTable), the objects whose classes the record takes from the export table (each component an Add or
 * Modified entry lists, each header entry's object at its path below the component, FEntityMetaDataSavedComponentSubObjectEntry::SubObjectNameChain),
 * the natively serialized names, and the strings left inside the bytes (none may be a path).
 */
static void CheckPackage(const FString& InFilename, FRootStores& InOutRootStores, FResults& InOutResults)
{
	using namespace UE::EntityMetaData::Generated;

	FPackageReader Reader;
	if (!Reader.OpenPackageFile(InFilename))
	{
		return;
	}
	UE::PackageStructuredMetadata::FIndex Index;
	if (!UE::PackageStructuredMetadata::ReadIndex(Reader, Reader.GetPackageFileSummary(), Reader.GetOffsetTable(), Index))
	{
		InOutResults.Errors.Add(FString::Printf(TEXT("%s: the package's structured metadata index is unreadable."), *InFilename));
		return;
	}
	if (Index.Entries.IsEmpty())
	{
		return;
	}
	if (!(Reader.GetNamesView(Index.Names) && Reader.GetImportsView(Index.ImportMap) && Reader.GetExportsView(Index.ExportMap) && Reader.GetSoftObjectPathsView(Index.SoftObjectPaths)))
	{
		InOutResults.Errors.Add(FString::Printf(TEXT("%s: the package's tables are unreadable."), *InFilename));
		return;
	}
	FString PackageName;
	if (!FPackageName::TryConvertFilenameToLongPackageName(InFilename, PackageName))
	{
		InOutResults.Errors.Add(FString::Printf(TEXT("%s: no package name."), *InFilename));
		return;
	}
	Index.PackageName = FName(*PackageName);

	FTables Tables;
	for (int32 Import = 0; Import < Index.ImportMap.Num(); ++Import)
	{
		Tables.ImportPaths.Add(Index.GetObjectPathName(FPackageIndex::FromImport(Import)));
		Tables.ObjectNames.Add(Index.ImportMap[Import].ObjectName.GetComparisonIndex());
	}
	TMap<FString, uint32> ExportFlagsByPath;
	for (int32 Export = 0; Export < Index.ExportMap.Num(); ++Export)
	{
		const FObjectExport& ExportEntry = Index.ExportMap[Export];
		const FString Path = Index.GetObjectPathName(FPackageIndex::FromExport(Export));
		Tables.ExportPaths.Add(Path);
		Tables.ObjectNames.Add(ExportEntry.ObjectName.GetComparisonIndex());
		ExportFlagsByPath.Add(Path, uint32(ExportEntry.ObjectFlags));
		const int32 Outer = ExportEntry.OuterIndex.IsExport() ? ExportEntry.OuterIndex.ToExport() : INDEX_NONE;
		if (Tables.ExportsByOuterAndName.Contains(TPair<int32, FName>(Outer, ExportEntry.ObjectName)))
		{
			++InOutResults.Checked.FindOrAdd(TEXT("DuplicateExportName"));
			InOutResults.Absent.Add({ PackageName, Path, TEXT("DuplicateExportName"), ExportEntry.ObjectName.ToString(), TEXT("two exports of one name under one outer") });
		}
		Tables.ExportsByOuterAndName.Add(TPair<int32, FName>(Outer, ExportEntry.ObjectName), Export);
	}
	for (const FSoftObjectPath& SoftPath : Index.SoftObjectPaths)
	{
		Tables.SoftPaths.Add(SoftPath.ToString());
	}
	const int32 NumExportDataNames = FMath::Min(Reader.GetPackageFileSummary().NamesReferencedFromExportDataCount, Index.Names.Num());
	for (int32 Name = 0; Name < NumExportDataNames; ++Name)
	{
		Tables.ExportDataNames.Add(Index.Names[Name].GetComparisonIndex());
	}
	for (const FName& Name : Index.Names)
	{
		Tables.MapDisplayNames.Add(Name.GetDisplayIndex());
	}

	struct FRead
	{
		FString Entity;
		int32 EntityExport = INDEX_NONE;
		FEntityMetaDataSavedRecord Record;
	};
	TArray<FRead> Records;
	for (const UE::PackageStructuredMetadata::FEntry& Entry : Index.Entries)
	{
		UScriptStruct* Struct = UE::PackageStructuredMetadata::ResolveStruct(Index.GetStructPath(Entry));
		if (Struct != FEntityMetaDataSavedRecord::StaticStruct())
		{
			continue;
		}
		FRead& Read = Records.AddDefaulted_GetRef();
		Read.Entity = Index.GetObjectPathName(Entry.ObjectIndex);
		Read.EntityExport = Entry.ObjectIndex.IsExport() ? Entry.ObjectIndex.ToExport() : INDEX_NONE;
		if (!UE::PackageStructuredMetadata::ReadPayload(Reader, Index, Entry, Struct, &Read.Record))
		{
			InOutResults.Errors.Add(FString::Printf(TEXT("%s: a record is unreadable."), *PackageName));
			Records.Pop();
		}
	}
	if (Records.IsEmpty())
	{
		return;
	}
	++InOutResults.NumPackages;

	const FMapProperty* SubObjectsProperty = CastField<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
	for (FRead& Read : Records)
	{
		++InOutResults.NumRecords;
		const FString& Entity = Read.Entity;
		FEntityMetaDataSavedRecord& Record = Read.Record;
		auto Check = [&InOutResults, &PackageName, &Entity](const TCHAR* Kind, bool bPresent, const FString& Value, const FString& Detail)
		{
			++InOutResults.Checked.FindOrAdd(Kind);
			if (!bPresent)
			{
				InOutResults.Absent.Add({ PackageName, Entity, Kind, Value, Detail });
			}
		};
		auto CountInfo = [&InOutResults](const TCHAR* Kind)
		{
			++InOutResults.Checked.FindOrAdd(Kind);
		};
		// Strings left inside a block: never a path; and no name as a string (every name the bytes use is written as an index into the
		// record's names; the reader refuses a name as a string, so a record holding one would not read)
		auto CheckStrings = [&Check, &CountInfo](TConstArrayView<uint8> Bytes, const FString& Detail)
		{
			TArray<FString> Strings;
			ScanStrings(Bytes, Strings);
			for (const FString& String : Strings)
			{
				if (LooksLikeObjectPath(String))
				{
					Check(TEXT("PathInBytes"), false, String, Detail);
				}
				else
				{
					CountInfo(TEXT("StringInBytes"));
				}
			}
			TArray<FString> NameStrings;
			ScanNameStrings(Bytes, NameStrings);
			for (const FString& String : NameStrings)
			{
				Check(TEXT("NameAsString"), false, String, Detail);
			}
		};

		// Natively serialized: the entity's class and the tables the bytes refer to
		Check(TEXT("EntityClass"), !Record.ClassPath.IsValid() || Tables.HasObjectPath(Record.ClassPath.ToString()), Record.ClassPath.ToString(), FString());
		// The names of removed children and of components replacing inherited ones, saved inside the record's bytes (NameLists): read back
		// as PrepareLoadedRecord reads them; each one is still an object name of the package, and the bytes hold no name as a string
		{
			const Record::FRecordTables ListTables(Record.NameTable, Record.AssetPathTable);
			Check(TEXT("NameListsReadable"), Record::DecodeRecordNameLists(Record.NameLists.Bytes, ListTables, Record.Decoded.RemovedEntities, Record.Decoded.ComponentsReplacingInherited), FString(), FString());
			CheckStrings(Record.NameLists.Bytes, TEXT("name lists"));
		}
		const uint32* OwnerFlags = ExportFlagsByPath.Find(Entity);
		const FString OwnerDetail = FString::Printf(TEXT("owner saves its children in their own packages: %s"), OwnerFlags == nullptr ? TEXT("unknown") : (*OwnerFlags & RF_HasDynamicImports) != 0 ? TEXT("yes") : TEXT("no"));
		for (const FName Name : Record.Decoded.RemovedEntities)
		{
			Check(TEXT("RemovedEntity"), Tables.HasObjectName(Name), Name.ToString(), OwnerDetail);
		}
		for (const FName Name : Record.Decoded.ComponentsReplacingInherited)
		{
			Check(TEXT("ComponentReplacingInherited"), Tables.HasObjectName(Name), Name.ToString(), FString());
		}
		// The record's names: each one in the package's name map (the save harvests them as package header names: a package path among them
		// is renamed in place with the tables), never an object path
		for (const FName Name : Record.NameTable)
		{
			Check(TEXT("RecordName"), Tables.HasMapName(Name), Name.ToString(), FString());
			Check(TEXT("RecordNameIsNoObjectPath"), !LooksLikeObjectPath(Name.ToString()), Name.ToString(), FString());
		}
		for (const FSoftObjectPath& Path : Record.AssetPathTable)
		{
			Check(TEXT("RecordAssetPath"), !Path.IsNull() && Tables.SoftPaths.Contains(Path.ToString()), Path.ToString(), FString());
		}
		if (Record.ComponentsDelta.IsEmpty())
		{
			continue;
		}
		CheckStrings(Record.ComponentsDelta.Bytes, TEXT("components"));

		// The classes of what the record lists, from the export table: every export below the entity by its path relative to it, as the
		// scan gives them (FEntityMetaDataRecordDecoded::ExportClasses)
		Record.Decoded.ExportClasses.Emplace();
		for (int32 Export = 0; Export < Index.ExportMap.Num(); ++Export)
		{
			TArray<FName, TInlineAllocator<8>> Names;
			bool bUnderEntity = false;
			for (FPackageIndex Outer = FPackageIndex::FromExport(Export); Outer.IsExport() && Names.Num() <= Index.ExportMap.Num(); Outer = Index.ExportMap[Outer.ToExport()].OuterIndex)
			{
				if (Outer.ToExport() == Read.EntityExport)
				{
					bUnderEntity = true;
					break;
				}
				Names.Add(Index.ExportMap[Outer.ToExport()].ObjectName);
			}
			if (bUnderEntity && !Names.IsEmpty())
			{
				FString Path;
				for (int32 Name = Names.Num() - 1; Name >= 0; --Name)
				{
					Path += (Path.IsEmpty() ? TEXT("") : TEXT(".")) + Names[Name].ToString();
				}
				Record.Decoded.ExportClasses->ClassesByExportKey.Add(Path, FSoftClassPath(Index.GetObjectPathName(Index.ExportMap[Export].ClassIndex)));
			}
		}

		// The component map's delta, decoded over the components of the record's inherited level, as compose reads it: every operation it
		// holds is kept (a modification or a removal of a name no parent level has is dropped, as loading drops it)
		TArray<FName> InheritedNames;
		FString InheritedError;
		if (!InOutRootStores.GetInheritedNames(Entity, InheritedNames, InheritedError))
		{
			InOutResults.Errors.Add(FString::Printf(TEXT("%s %s: the components its record is read over are not known: %s."), *PackageName, *Entity, *InheritedError));
			continue;
		}
		FEntityMetaDataSavedComponentLevelMap Map;
		TMap<FName, EOverriddenPropertyOperation> Operations;
		if (!Record::DecodeComponentsDelta(Record, InheritedNames, Map, Operations))
		{
			InOutResults.Errors.Add(FString::Printf(TEXT("%s %s: the component map is unreadable."), *PackageName, *Entity));
			continue;
		}
		const Record::FRecordTables RecordTables(Record.NameTable, Record.AssetPathTable);
		for (const TPair<FName, EOverriddenPropertyOperation>& Operation : Operations)
		{
			const FString Key = Operation.Key.ToString();
			if (Operation.Value == EOverriddenPropertyOperation::Remove)
			{
				// A removed component has no export: its name is in the record's names, like every name the delta uses (CheckStrings: no name
				// as a string)
				CountInfo(TEXT("RemovedComponent"));
				continue;
			}
			Check(TEXT("ComponentName"), Tables.HasObjectName(Operation.Key), Key, FString::Printf(TEXT("op=%s"), OperationName(Operation.Value)));
			const FEntityMetaDataSavedComponentLevel* Component = Map.Components.Find(Operation.Key);
			if (Component == nullptr)
			{
				continue;
			}
			// The component's export, whose class import the record takes as the component's class
			const int32 ComponentExport = Tables.FindExport(Read.EntityExport, Operation.Key);
			const FSoftClassPath* ComponentClass = Record.Decoded.ExportClasses.IsSet() ? Record.Decoded.ExportClasses->FindComponentClass(Operation.Key) : nullptr;
			Check(TEXT("ComponentExport"), ComponentExport != INDEX_NONE && ComponentClass != nullptr && !ComponentClass->GetAssetPath().IsNull(), Key, FString::Printf(TEXT("op=%s"), OperationName(Operation.Value)));
			CheckStrings(Component->Header.Bytes, TEXT("header of ") + Key);
			CheckStrings(Component->Payload.Bytes, TEXT("payload of ") + Key);

			// The header, read over an empty one: every entry it writes
			if (Component->Header.IsEmpty())
			{
				continue;
			}
			FInstancedStruct Header(GetHeaderStruct());
			const FInstancedStruct Empty(GetHeaderStruct());
			FOverriddenPropertySet Overrides;
			if (!Record::DecodeStructDelta(*GetHeaderStruct(), Empty.GetMemory(), Component->Header.Bytes, RecordTables, Header.GetMutableMemory(), Overrides))
			{
				InOutResults.Errors.Add(FString::Printf(TEXT("%s %s: the header of '%s' is unreadable."), *PackageName, *Entity, *Key));
				continue;
			}
			const FEntityMetaDataSavedComponentHeader* Entries = Header.GetPtr<FEntityMetaDataSavedComponentHeader>();
			const FOverriddenPropertyNode* MapNode = SubObjectsProperty != nullptr ? Overrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(SubObjectsProperty)) : nullptr;
			for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& SubObject : Entries->SubObjects)
			{
				FEntityMetaDataRecordPath PathKey = SubObject.Key;
				const FOverriddenPropertyNode* KeyNode = MapNode != nullptr && SubObjectsProperty != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(SubObjectsProperty->KeyProp, &PathKey)) : nullptr;
				if (KeyNode != nullptr && KeyNode->GetOperation() == EOverriddenPropertyOperation::Remove)
				{
					continue;
				}
				const FString ObjectPath = FString::JoinBy(SubObject.Value.SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); });
				const FString Detail = FString::Printf(TEXT("component=%s path=%s object=%s valuesonly=%d"), *Key, *PathKey.ToString(), *ObjectPath, SubObject.Value.bValuesOnly ? 1 : 0);
				// The object's export at its path below the component, by its real outer chain: a lookup miss leaves the component unresolved
				int32 ObjectExport = ComponentExport;
				for (const FName Name : SubObject.Value.SubObjectNameChain)
				{
					ObjectExport = ObjectExport != INDEX_NONE ? Tables.FindExport(ObjectExport, Name) : INDEX_NONE;
				}
				Check(TEXT("SubObjectExport"), !SubObject.Value.SubObjectNameChain.IsEmpty() && ObjectExport != INDEX_NONE, ObjectPath, Detail);
				for (const FName Name : SubObject.Value.SubObjectNameChain)
				{
					Check(TEXT("SubObjectName"), Tables.HasObjectName(Name), Name.ToString(), Detail);
				}
				// The path: property names, and the object names of array elements
				for (const FEntityMetaDataRecordPathSegment& Segment : FEntityMetaDataRecordPath(PathKey))
				{
					Check(TEXT("SubObjectPathField"), Tables.HasName(Segment.Field), Segment.Field.ToString(), Detail);
					if (Segment.IsElement())
					{
						Check(TEXT("SubObjectPathElement"), Tables.HasObjectName(Segment.Element), Segment.Element.ToString(), Detail);
					}
				}
			}
		}
	}
}

} // namespace UE::EntityMetaData::Tests::PackageTables

int32 UE::EntityMetaData::Tests::Utils::CheckPackageTablesUnder(FAutomationTestBase& InTest, const FString& InFolderOnDisk)
{
	using namespace UE::EntityMetaData::Tests::PackageTables;
	// The records are decoded over what the class metadata reads (FRootStores), whatever the calling test left enabled
	const FScopedMetaDataEnabled MetaDataEnabled;
	if (!MetaDataEnabled.CheckApplied(InTest))
	{
		return 0;
	}
	TArray<FString> Files;
	IFileManager::Get().FindFilesRecursive(Files, *InFolderOnDisk, TEXT("*.uasset"), /*Files*/ true, /*Directories*/ false);
	IFileManager::Get().FindFilesRecursive(Files, *InFolderOnDisk, TEXT("*.umap"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
	Files.Sort();
	FResults Results;
	FRootStores RootStores;
	for (const FString& File : Files)
	{
		CheckPackage(File, RootStores, Results);
	}
	for (const FString& Error : Results.Errors)
	{
		InTest.AddError(Error);
	}
	constexpr int32 MaxListed = 40;
	for (int32 Listed = 0; Listed < Results.Absent.Num() && Listed < MaxListed; ++Listed)
	{
		const FAbsent& Absent = Results.Absent[Listed];
		InTest.AddError(FString::Printf(TEXT("%s %s: %s '%s' is not in the package's tables (%s)."), *Absent.Package, *Absent.Entity, *Absent.Kind, *Absent.Value, *Absent.Detail));
	}
	if (Results.Absent.Num() > MaxListed)
	{
		InTest.AddError(FString::Printf(TEXT("%d more references are not in their package's tables."), Results.Absent.Num() - MaxListed));
	}
	return Results.NumRecords;
}

/**
 * Every reference an entity metadata record holds is in its package's own tables, for every package of the test content saved with records
 * (the truck map and the gym, generated in the test's own folder, with their prefabs and external packages):
 *   - the entity's class path is in the package's import or export table;
 *   - every name the record's bytes use is in the record's names (FEntityMetaDataSavedRecord::NameTable): the bytes hold no name as a
 *     string;
 *   - the package's name map holds every name of the record's names (case-exact);
 *   - the record's name lists (FEntityMetaDataSavedRecord::NameLists) decode as PrepareLoadedRecord decodes them, and each removed child and each
 *     component replacing an inherited one is an object name of the package;
 *   - the record's asset paths (FEntityMetaDataSavedRecord::AssetPathTable) are in the soft object path table;
 *   - the objects whose classes the record takes from the export table exist there: each component an Add or Modified entry lists, and each
 *     header entry's object at its path under the component (a lookup miss is an error);
 *   - no string left inside the bytes is a path.
 *
 * Why: package structured metadata may only reference what the package saves; the asset header patcher, which renames and moves assets by
 * rewriting those tables, then updates the records too.
 *
 * The record's own paths are harvested into the soft object path table at save, so this check cannot tell whether the package would hold
 * them without the record. Every test that writes content in its own folder
 * (FScopedTestContentFolder) runs the same check on that content (CheckPackageTablesUnder); this test reports the counts per kind and
 * writes every absence to Saved/EntityMetaDataPackageTables.tsv when there is one (and deletes that file otherwise).
 */
bool FEntityMetaDataGymReadersTestBase::CheckPackageTables(const FGym& Gym)
{
	using namespace UE::EntityMetaData::Tests::PackageTables;

	// The test content: the gym, the truck map where the plugins it uses are enabled, and what the checks run before this one saved in the
	// test's folder. Checked here in detail, so the folder's own check at the end is not run (FScopedTestContentFolder).
	const bool bTruck = !Gym.TruckMapPackage.IsEmpty();
	const bool bGym = !Gym.MapFilename.IsEmpty();

	// The package files of the test's folder, and of its external objects and actors folders
	const FString Relative = Gym.Root.RightChop(FString(TEXT("/Game/")).Len());
	const FString ContentDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir());
	FResults Results;
	TArray<FString> Files;
	for (const FString& Folder : { ContentDir / Relative, ContentDir / FPackagePath::GetExternalObjectsFolderName() / Relative, ContentDir / FPackagePath::GetExternalActorsFolderName() / Relative })
	{
		IFileManager::Get().FindFilesRecursive(Files, *Folder, TEXT("*.uasset"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
		IFileManager::Get().FindFilesRecursive(Files, *Folder, TEXT("*.umap"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
	}
	Files.Sort();
	FRootStores RootStores;
	for (const FString& File : Files)
	{
		CheckPackage(File, RootStores, Results);
	}

	AddInfo(FString::Printf(TEXT("%d test content packages (truck map %s, gym %s), %d with entity records, %d records."), Files.Num(), bTruck ? TEXT("generated") : TEXT("not generated"), bGym ? TEXT("generated") : TEXT("not generated"), Results.NumPackages, Results.NumRecords));
	Results.Checked.KeySort(TLess<FString>());
	for (const TPair<FString, int32>& Pair : Results.Checked)
	{
		const int32 NumAbsent = Algo::CountIf(Results.Absent, [&Pair](const FAbsent& Absent) { return Absent.Kind == Pair.Key; });
		AddInfo(FString::Printf(TEXT("[PackageTables] %s: %d checked, %d absent."), *Pair.Key, Pair.Value, NumAbsent));
	}

	// Every absence, for a closer look: written only when there is one (a failing run), deleted otherwise, so that a passing run leaves none
	const FString ReportFile = FPaths::ProjectSavedDir() / TEXT("EntityMetaDataPackageTables.tsv");
	if (Results.Absent.IsEmpty())
	{
		IFileManager::Get().Delete(*ReportFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	}
	else
	{
		TArray<FString> Lines;
		Lines.Add(TEXT("package\tentity\tkind\tvalue\tdetail"));
		for (const FAbsent& Absent : Results.Absent)
		{
			Lines.Add(FString::Printf(TEXT("%s\t%s\t%s\t%s\t%s"), *Absent.Package, *Absent.Entity, *Absent.Kind, *Absent.Value, *Absent.Detail));
		}
		FFileHelper::SaveStringArrayToFile(Lines, *ReportFile);
	}

	for (const FString& Error : Results.Errors)
	{
		AddError(Error);
	}
	constexpr int32 MaxListed = 40;
	for (int32 Listed = 0; Listed < Results.Absent.Num() && Listed < MaxListed; ++Listed)
	{
		const FAbsent& Absent = Results.Absent[Listed];
		AddError(FString::Printf(TEXT("%s %s: %s '%s' is not in the package's tables (%s)."), *Absent.Package, *Absent.Entity, *Absent.Kind, *Absent.Value, *Absent.Detail));
	}
	if (Results.Absent.Num() > MaxListed)
	{
		AddError(FString::Printf(TEXT("%d more references are not in their package's tables; all of them in %s."), Results.Absent.Num() - MaxListed, *ReportFile));
	}
	UTEST_TRUE("The test content holds entity records", Results.NumRecords > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
