// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EntityMetaDataLog.h"
#include "EntityMetaDataCommandUtils.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Tests/EntityMetaDataGymBuildLog.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestContentFolder.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

/**
 * SceneGraph.EntityMetaData.BuildGym [<long package path>]: the entity metadata gym of the tests (MakeGym), built and saved in a folder for
 * browsing (the metadata viewer) and for the tests that drive the command (the viewer's gym test).
 *
 * Why the tests' generator: one gym, so what a developer browses is what the tests check.
 */
namespace UE::EntityMetaData::Tests::GymCommand
{

/** The folder the command builds the gym in when no folder is given. */
static const TCHAR* const DefaultGymFolder = TEXT("/Game/EntityMetaDataGym");

/** The names of the gym's assets: its prefabs (GymPrefabNames) and its maps (GymMapName, GymInlineMapName). */
static TArray<FString> GetGymAssetNames()
{
	using namespace UE::EntityMetaData::Tests::Content;
	TArray<FString> Names;
	for (const TCHAR* Name : GymPrefabNames)
	{
		Names.Add(Name);
	}
	Names.Add(GymMapName);
	Names.Add(GymInlineMapName);
	return Names;
}

/**
 * The folders on disk a gym in Folder writes, each ending with '/':
 * - the gym's own folder (Folder's), which holds the gym's assets and their entity packages (one file per entity). An entity package is
 *   named after the package that owns the entity, then the entity's path under its top-level entity (UE::EntityPackage::GetEntityPackageName),
 *   so it lands in the folder named after the asset that owns it;
 * - the maps' external folders (ULevel::GetExternalObjectsPaths: the external actors and external objects folders of each map), which only
 *   the map writes into, when its level saves actors or objects in packages of their own.
 * bValid false when Folder is not a folder under a mounted content root.
 *
 * Example: for the folder /Game/EntityMetaDataGym and its map /Game/EntityMetaDataGym/Gym_Map, the gym's own folder is the folder of
 * /Game/EntityMetaDataGym; the map's external folders are those of /Game/__ExternalActors__/EntityMetaDataGym/Gym_Map and
 * /Game/__ExternalObjects__/EntityMetaDataGym/Gym_Map.
 */
struct FGymFoldersOnDisk
{
	FString GymFolder;
	TArray<FString> MapExternalFolders;
	bool bValid = false;
};

static FGymFoldersOnDisk GetGymFoldersOnDisk(const FString& InFolder, TConstArrayView<FString> InMapPackages)
{
	auto ToDirectory = [](const FString& PackageFolder, FString& OutDirectory) -> bool
	{
		if (!FPackageName::TryConvertLongPackageNameToFilename(PackageFolder + TEXT("/"), OutDirectory))
		{
			return false;
		}
		FPaths::NormalizeDirectoryName(OutDirectory);
		OutDirectory += TEXT("/");
		return true;
	};
	FGymFoldersOnDisk Out;
	FString MountPoint;
	FString PackagePath;
	FString ShortName;
	if (!FPackageName::SplitLongPackageName(InFolder, MountPoint, PackagePath, ShortName) || ShortName.IsEmpty() || !ToDirectory(InFolder, Out.GymFolder))
	{
		return Out;
	}
	for (const FString& MapPackage : InMapPackages)
	{
		for (const FString& ExternalFolder : ULevel::GetExternalObjectsPaths(MapPackage))
		{
			FString Directory;
			if (!ToDirectory(ExternalFolder, Directory))
			{
				return Out;
			}
			Out.MapExternalFolders.Add(Directory);
		}
	}
	Out.bValid = true;
	return Out;
}

/**
 * Whether the file InFilename, under the folder on disk InRoot (one of GetGymFoldersOnDisk), is one a gym writes:
 * - in the gym's own folder (bInGymFolder): the package file of a gym asset, its name and extension exactly ("Prefab_Base.uasset",
 *   "Gym_Map.umap"), or an entity package of a gym asset, a ".uasset" file at any depth in the folder named after that asset
 *   ("Gym_Map/Case01_Untouched_<id>.uasset", "Prefab_Base/Cube_<id>.uasset");
 * - in an external folder of the map: a ".uasset" file at any depth.
 * Why exact: the command deletes every file of the previous gym, so a file the gym does not write ("Prefab_Base.txt", "Gym_Map/Notes.txt")
 * must stop the command instead.
 */
static bool IsGymFile(const FString& InRoot, bool bInGymFolder, const FString& InFilename, const TArray<FString>& InAssetNames)
{
	using namespace UE::EntityMetaData::Tests::Content;
	if (!InFilename.StartsWith(InRoot, ESearchCase::IgnoreCase))
	{
		return false;
	}
	const FString Relative = InFilename.RightChop(InRoot.Len());
	const bool bPackageFile = Relative.EndsWith(FPackageName::GetAssetPackageExtension(), ESearchCase::IgnoreCase);
	if (!bInGymFolder)
	{
		return bPackageFile;
	}
	int32 Slash = INDEX_NONE;
	if (!Relative.FindChar(TEXT('/'), Slash))
	{
		return InAssetNames.ContainsByPredicate([&Relative](const FString& Name) { return Relative.Equals(Name + (Name == GymMapName || Name == GymInlineMapName ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension()), ESearchCase::IgnoreCase); });
	}
	const FString Owner = Relative.Left(Slash);
	return bPackageFile && InAssetNames.ContainsByPredicate([&Owner](const FString& Name) { return Name.Equals(Owner, ESearchCase::IgnoreCase); });
}

/** Whether a package of the gym in InFolder is in memory: a gym asset's package, or one of its external packages. Logs the first one found. */
static bool IsGymPackageLoaded(const FString& InFolder, const TArray<FString>& InAssetNames)
{
	TArray<FString> AssetPackages;
	for (const FString& Name : InAssetNames)
	{
		AssetPackages.Add(InFolder / Name);
	}
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (UE::EntityMetaData::Tests::Utils::IsOwnedTestPackage(**It, AssetPackages))
		{
			UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: '%ls', a package of the gym in '%ls', is loaded, so the gym cannot be built there again in this editor session (building over loaded packages crashes). Restart the editor, or give another folder.", *It->GetName(), *InFolder);
			return true;
		}
	}
	return false;
}

/**
 * The command. Refuses, deleting nothing, when: the arguments are not one folder at most; the folder is not a long package path under a
 * mounted content root; save.PackageOffsetTableEnabled or Entity.OneFilePerPrefabEntityEnabled is off (the command sets neither, as both
 * are read when the editor loads and saves any package); the VerseEngineAssets plugin is not enabled; the process has no editor (a
 * commandlet); the open map has unsaved changes, in its own package or in an external package holding one of its objects (an entity or an
 * actor saved in a file of its own; the build replaces the map with a new one); a package of the gym there is loaded; the folder
 * or an external folder of the map holds a file the gym does not write (IsGymFile); or a file of the previous gym is read-only. Then
 * deletes the previous gym's files (the asset registry told at once), builds the gym (MakeGym) with Entity.PackageStructuredMetadataEnabled
 * and Entity.OneFilePerEntityEnabled on and source control off, each restored after, and opens the gym's map.
 *
 * The material cases (Case35 to Case42) use the tests' material M_TestTan (GetTestMaterial), a submitted asset of the VerseContent plugin:
 * the saved gym keeps drawing its materials in later sessions.
 */
static void BuildGym(const TArray<FString>& InArgs)
{
	using namespace UE::EntityMetaData::Tests::Content;
	if (InArgs.Num() > 1)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: one argument at most, the folder (a long package path such as %ls). Nothing was built.", DefaultGymFolder);
		return;
	}
	FString Folder = InArgs.IsEmpty() ? FString(DefaultGymFolder) : InArgs[0];
	Folder.RemoveFromEnd(TEXT("/"));
	const FString MapPackage = GymPackage(Folder, GymMapName);
	FText InvalidReason;
	const bool bValidMapPackage = FPackageName::IsValidLongPackageName(MapPackage, /*bIncludeReadOnlyRoots*/ false, &InvalidReason);
	const FGymFoldersOnDisk FoldersOnDisk = bValidMapPackage ? GetGymFoldersOnDisk(Folder, { MapPackage, GymPackage(Folder, GymInlineMapName) }) : FGymFoldersOnDisk();
	if (!bValidMapPackage || !FoldersOnDisk.bValid)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: '%ls' is not a folder under a mounted content root (a long package path such as %ls)%ls%ls. Nothing was built.", *Folder, DefaultGymFolder, InvalidReason.IsEmpty() ? TEXT("") : TEXT(": "), *InvalidReason.ToString());
		return;
	}

	// The settings the gym is saved with that the command does not set: both are read whenever the editor loads or saves a package
	const bool bOffsetTable = IsSettingOn(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable);
	const bool bOneFilePerPrefabEntity = IsSettingOn(UE::EntityMetaData::Tests::Utils::SettingNames::OneFilePerPrefabEntity);
	if (!bOffsetTable || !bOneFilePerPrefabEntity)
	{
		return;
	}
	if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: the VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project. Nothing was built.");
		return;
	}
	if (GEditor == nullptr)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: this process has no editor (a commandlet?), and the build makes and saves the gym's map in the editor's world. Run the command in the editor. Nothing was built.");
		return;
	}
	// The open map's dirty packages: those of each of its levels (the persistent level and the loaded streaming levels) and their external
	// packages (one file per entity or per actor), which a level's package being clean says nothing about
	const TArray<FString> DirtyPackages = UE::EntityMetaData::Tests::Hooks::GetDirtyEditorMapPackages();
	if (!DirtyPackages.IsEmpty())
	{
		const UWorld* OpenWorld = GEditor->GetEditorWorldContext().World();
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: the open map '%ls' has unsaved changes in %d package(s) (those of its levels or the external packages of their objects; first '%ls'), and the build replaces it with a new map. Save or discard them first. Nothing was built.", *OpenWorld->GetPackage()->GetName(), DirtyPackages.Num(), *DirtyPackages[0]);
		return;
	}

	const TArray<FString> AssetNames = GetGymAssetNames();
	if (IsGymPackageLoaded(Folder, AssetNames))
	{
		return;
	}

	// The previous gym's files, in two passes: every file is checked first, so a refused build leaves the folder as it was
	TArray<FString> PreviousFiles;
	TArray<FString> PreviousFolders;
	TArray<FString> Roots = { FoldersOnDisk.GymFolder };
	Roots.Append(FoldersOnDisk.MapExternalFolders);
	for (const FString& Root : Roots)
	{
		const bool bGymFolder = Root == FoldersOnDisk.GymFolder;
		TArray<FString> Files;
		IFileManager::Get().FindFilesRecursive(Files, *Root, TEXT("*"), /*Files*/ true, /*Directories*/ false);
		for (FString& File : Files)
		{
			FPaths::NormalizeFilename(File);
			if (!IsGymFile(Root, bGymFolder, File, AssetNames))
			{
				UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: '%ls' holds '%ls', which is not a file of the gym: the command deletes the previous gym there, so it builds only in a folder holding nothing else. Give another folder. Nothing was built.", *Folder, *UE::EntityMetaData::Private::MakePlatformFullPath(File));
				return;
			}
			if (IFileManager::Get().IsReadOnly(*File))
			{
				UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: '%ls' of the previous gym is read-only (a file of source control?), so it cannot be deleted. Nothing was built.", *UE::EntityMetaData::Private::MakePlatformFullPath(File));
				return;
			}
			PreviousFiles.Add(File);
		}
		if (bGymFolder)
		{
			for (const FString& Name : AssetNames)
			{
				PreviousFolders.Add(Root + Name);
			}
		}
		else
		{
			PreviousFolders.Add(Root);
		}
	}

	// Entity metadata saved, and one file per entity for the entities of the map, for the build
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar PackageStructuredMetadata(UE::EntityMetaData::Tests::Utils::SettingNames::PackageStructuredMetadata, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar OneFilePerEntity(UE::EntityMetaData::Tests::Utils::SettingNames::OneFilePerEntity, true);
	for (const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar* Setting : { &PackageStructuredMetadata, &OneFilePerEntity })
	{
		if (!Setting->bApplied)
		{
			UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: the console variable '%ls' %ls. Nothing was built.", Setting->Name, Setting->Variable == nullptr ? TEXT("does not exist in this editor") : TEXT("could not be set on: it was set with a higher priority (from the console?)"));
			return;
		}
	}

	for (int32 Index = 0; Index < PreviousFiles.Num(); ++Index)
	{
		if (!IFileManager::Get().Delete(*PreviousFiles[Index], /*RequireExists*/ false, /*EvenReadOnly*/ false, /*Quiet*/ true))
		{
			UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: could not delete '%ls' of the previous gym (a file in use?). The gym is not built.", *UE::EntityMetaData::Private::MakePlatformFullPath(PreviousFiles[Index]));
			// The asset registry forgets the files already deleted, as it does once every file is deleted
			IAssetRegistry::GetChecked().ScanModifiedAssetFiles(TArray<FString>(PreviousFiles.GetData(), Index));
			return;
		}
	}
	for (const FString& PreviousFolder : PreviousFolders)
	{
		IFileManager::Get().DeleteDirectory(*PreviousFolder, /*RequireExists*/ false, /*Tree*/ true);
	}
	if (!PreviousFiles.IsEmpty())
	{
		UE_LOGF(LogEntityMetaData, Display, "SceneGraph.EntityMetaData.BuildGym: deleted the previous gym in '%ls' (%d files).", *Folder, PreviousFiles.Num());
		// The asset registry forgets the deleted packages now, as FEditorFileUtils does after deleting a map's external packages. Why: the
		// directory watcher reports a deletion to the registry at the editor's next frame only, and the build and the map's loading run in
		// this one. Until then the registry lists a deleted package the new gym does not save again (an entity package's name changes from
		// one build to the next), and loading a level lists its entity packages from the registry
		// (FExternalObjectsOverrideHelper::GetExternalObjectOverrides). The test folder helper (FScopedTestContentFolder) does the same for
		// the package files it deletes.
		IAssetRegistry::GetChecked().ScanModifiedAssetFiles(PreviousFiles);
		// The class metadata hears of the deleted packages
		FTSTicker::GetCoreTicker().Tick(0.0f);
	}

	bool bBuilt = false;
	int32 NumErrors = 0;
	{
		const UE::EntityMetaData::Tests::FScopedSourceControlOff SourceControlOff;
		FGymBuildLog BuildLog;
		bBuilt = MakeGym(BuildLog, Folder);
		NumErrors = BuildLog.NumErrors;
	}
	if (!bBuilt || NumErrors > 0)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: the gym in '%ls' could not be built (%d errors, logged before this line).", *Folder, NumErrors);
		return;
	}

	// The class metadata hears of the prefab saved after the map (Case43) before the map is opened
	FTSTicker::GetCoreTicker().Tick(0.0f);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage, FPackageName::GetMapPackageExtension());
	if (UEditorLoadingAndSavingUtils::LoadMap(MapFilename) == nullptr)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: built the gym in '%ls', but its map '%ls' could not be opened.", *Folder, *MapPackage);
		return;
	}
	UE_LOGF(LogEntityMetaData, Display, "SceneGraph.EntityMetaData.BuildGym: built the gym in '%ls' and opened its map '%ls'.", *Folder, *MapPackage);
}

static FAutoConsoleCommand CmdBuildGym(
	TEXT("SceneGraph.EntityMetaData.BuildGym"),
	TEXT("Builds the entity metadata gym of the tests (its prefabs and Gym_Map, one instance per case) in a folder, deleting the previous gym")
	TEXT(" there, and opens its map. Usage: SceneGraph.EntityMetaData.BuildGym [<long package path>, default /Game/EntityMetaDataGym]. Needs")
	TEXT(" save.PackageOffsetTableEnabled and Entity.OneFilePerPrefabEntityEnabled on; refuses a folder holding other files, and a gym whose")
	TEXT(" packages are loaded (restart the editor). Saves without source control."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&BuildGym));

} // namespace UE::EntityMetaData::Tests::GymCommand

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
