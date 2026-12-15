// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/TestAssetSandbox.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::TestAssetSandbox::Private
{
	// A single-segment root: a sandbox mounting its own root matches no asset referencing domain, and
	// a nested root such as /Automation/Name/ makes the asset registry drop the assets it discovers.
	constexpr const TCHAR* AutomationRoot = TEXT("/Automation/");

	// Returns FolderPath and the folders that hold external actor and object packages for levels in
	// it, external folders first so that no level is deleted before its actors.
	TArray<FString> GetOwnedPaths(const FString& FolderPath)
	{
		const FString RelativeFolder = FolderPath.RightChop(FCString::Strlen(AutomationRoot));
		return {
			FString::Printf(TEXT("%s%s/%s"), AutomationRoot, FPackagePath::GetExternalActorsFolderName(), *RelativeFolder),
			FString::Printf(TEXT("%s%s/%s"), AutomationRoot, FPackagePath::GetExternalObjectsFolderName(), *RelativeFolder),
			FolderPath,
		};
	}

	// Deletes every package the asset registry lists under FolderPath, and then the folder on disk.
	// Packages that are not in memory are deleted without being loaded.
	void DeletePackages(const FString& FolderPath)
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		const FString FolderPackagePath = FolderPath.LeftChop(1);
		AssetRegistry.ScanPathsSynchronous({FolderPackagePath});
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssetsByPath(FName(FolderPackagePath), Assets, /*bRecursive=*/true);

		TArray<UObject*> LoadedObjects;
		TArray<FString> UnloadedFilenames;
		for (const FAssetData& Asset : Assets)
		{
			const FString PackageName = Asset.PackageName.ToString();
			// Loading a level initializes its world, which is too slow to do only to delete it.
			UObject* Object = FindPackage(nullptr, *PackageName) ? Asset.GetAsset() : nullptr;
			FString Filename;
			if (Object)
			{
				LoadedObjects.Add(Object);
			}
			else if (FPackageName::DoesPackageExist(PackageName, &Filename))
			{
				UnloadedFilenames.AddUnique(FPaths::ConvertRelativePathToFull(Filename));
			}
		}
		if (!LoadedObjects.IsEmpty())
		{
			ObjectTools::ForceDeleteObjects(LoadedObjects, /*ShowConfirmation=*/false);
		}
		if (!UnloadedFilenames.IsEmpty())
		{
			for (const FString& Filename : UnloadedFilenames)
			{
				IFileManager::Get().Delete(
					*Filename, /*RequireExists=*/false, /*EvenReadOnly=*/true);
			}
			// Drops the registry's entries for files that no longer exist.
			AssetRegistry.ScanModifiedAssetFiles(UnloadedFilenames);
		}

		FString FolderDir;
		if (FPackageName::TryConvertLongPackageNameToFilename(FolderPath, FolderDir))
		{
			IFileManager::Get().DeleteDirectory(*FolderDir, /*RequireExists=*/false, /*Tree=*/true);
		}
	}
}

FTestAssetSandbox::FTestAssetSandbox(const TCHAR* FolderName)
	: SandboxFolderPath(FString::Printf(TEXT("%s%s/"), UE::TestAssetSandbox::Private::AutomationRoot, FolderName))
{
	using namespace UE::TestAssetSandbox::Private;

	// Never unmounted: unmounting with packages still live under the root makes later name
	// resolution fail for the rest of the run, and other tests mount and use it too.
	if (!FPackageName::MountPointExists(AutomationRoot))
	{
		FPackageName::RegisterMountPoint(AutomationRoot, FPaths::AutomationTransientDir());
	}

	FString FolderDir;
	if (FPackageName::TryConvertLongPackageNameToFilename(SandboxFolderPath, FolderDir))
	{
		IFileManager::Get().MakeDirectory(*FolderDir, /*Tree=*/true);
	}
}

FTestAssetSandbox::~FTestAssetSandbox()
{
	using namespace UE::TestAssetSandbox::Private;

	if (GEditor)
	{
		// Keeps ForceDeleteObjects from prompting.
		UE::FUnattendedScriptScope UnattendedScriptGuard;
		for (const FString& Path : GetOwnedPaths(SandboxFolderPath))
		{
			DeletePackages(Path);
		}
		// Removing an external package folder from the asset registry fails with a warning.
		IAssetRegistry::GetChecked().RemovePath(Folder());
	}
	// Collect the deleted packages now rather than leaving them loaded for whichever test runs next.
	GEngine->ForceGarbageCollection(true);
}

FString FTestAssetSandbox::Folder() const
{
	return SandboxFolderPath.LeftChop(1);
}

bool FTestAssetSandbox::SaveDirtyPackages() const
{
	const TArray<FString> OwnedPaths = UE::TestAssetSandbox::Private::GetOwnedPaths(SandboxFolderPath);
	TArray<UPackage*> Dirty;
	FEditorFileUtils::GetDirtyWorldPackages(Dirty);
	FEditorFileUtils::GetDirtyContentPackages(Dirty);
	Dirty.RemoveAll([&OwnedPaths](const UPackage* Package)
	{
		const FString PackageName = Package->GetName();
		return !OwnedPaths.ContainsByPredicate([&PackageName](const FString& Path) { return PackageName.StartsWith(Path); });
	});
	return UEditorLoadingAndSavingUtils::SavePackages(Dirty, /*bOnlyDirty=*/true);
}

FString FTestAssetSandbox::UniqueName(const TCHAR* Prefix)
{
	return FString::Printf(TEXT("%s_%s"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
}
