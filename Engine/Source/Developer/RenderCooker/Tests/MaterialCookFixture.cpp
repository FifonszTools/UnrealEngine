// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialCookFixture.h"

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

namespace UE::Cook::Tests
{

static const TCHAR* const MaterialCookMountPoint = TEXT("/MaterialCookTests/");

// Lets the garbage collector take the objects of Package, which saved and loaded assets keep alive.
static void ReleasePackage(UPackage& Package)
{
	ForEachObjectWithPackage(&Package, [](UObject* Object)
		{
			Object->ClearFlags(RF_Public | RF_Standalone);
			return true;
		});
	Package.MarkAsGarbage();
}

FMaterialCookFixture::FMaterialCookFixture()
	: RootDir(FPaths::ProjectIntermediateDir() / TEXT("MaterialCookTests") / FGuid::NewGuid().ToString())
	, ContentDir(RootDir / TEXT("Content/"))
{
	FPackageName::RegisterMountPoint(MaterialCookMountPoint, ContentDir);
}

FMaterialCookFixture::~FMaterialCookFixture()
{
	for (const TWeakObjectPtr<UPackage>& Package : Packages)
	{
		if (UPackage* Live = Package.Get())
		{
			ReleasePackage(*Live);
		}
	}
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	FPackageName::UnRegisterMountPoint(MaterialCookMountPoint, ContentDir);
	IFileManager::Get().DeleteDirectory(*RootDir, false, true);
}

UPackage* FMaterialCookFixture::NewPackage(const TCHAR* Name)
{
	UPackage* Package = CreatePackage(*(FString(MaterialCookMountPoint) + Name));
	Packages.Add(Package);
	return Package;
}

UObject* FMaterialCookFixture::NewAsset(UClass* Class, UPackage& Package, const TCHAR* Name)
{
	return NewObject<UObject>(&Package, Class, Name, RF_Public | RF_Standalone);
}

UObject* FMaterialCookFixture::SaveAndReload(UPackage& Package, const TCHAR* ObjectName, TFunctionRef<void(const FString&)>* EditSavedFile)
{
	const FString PackageName = Package.GetName();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Standalone;
	if (!UPackage::SavePackage(&Package, nullptr, *Filename, SaveArgs))
	{
		return nullptr;
	}

	// The load has to come from the file, not from the objects still in memory.
	const TWeakObjectPtr<UPackage> Saved = &Package;
	ReleasePackage(Package);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	if (Saved.IsValid(/*bEvenIfGarbage*/ true))
	{
		return nullptr;
	}

	if (EditSavedFile)
	{
		(*EditSavedFile)(Filename);
	}

	UObject* Loaded = StaticLoadObject(UObject::StaticClass(), nullptr, *(PackageName + TEXT(".") + ObjectName));

	// The package can load even when the object is missing from it, and the fixture still has to release it.
	if (UPackage* LoadedPackage = FindObject<UPackage>(nullptr, *PackageName))
	{
		Packages.Add(LoadedPackage);
	}
	return Loaded;
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
