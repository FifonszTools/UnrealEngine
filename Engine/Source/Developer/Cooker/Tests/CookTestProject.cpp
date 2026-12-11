// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "CookTestProject.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "Cooker/CookDirector.h"
#include "Cooker/PackageDigest.h"
#include "CookTestAsset.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/ICookInfo.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace UE::Cook::Tests
{

static const TCHAR* const TestMountPoint = TEXT("/CookerTests/");

FCookTestProject::FCookTestProject()
	: RootDir(FPaths::CreateTempFilename(*FPaths::EngineIntermediateDir(), TEXT("CookerTests"), TEXT("")))
	, ContentDir(RootDir / TEXT("Content/"))
{
	FPackageName::RegisterMountPoint(TestMountPoint, ContentDir);
}

FCookTestProject::~FCookTestProject()
{
	FPackageName::UnRegisterMountPoint(TestMountPoint, ContentDir);
	IFileManager::Get().DeleteDirectory(*RootDir, false, true);
}

static UCookTestAsset* FindOrCreateAsset(const TCHAR* Name)
{
	UPackage* Package = CreatePackage(*(FString(TestMountPoint) + Name));
	UCookTestAsset* Asset = FindObject<UCookTestAsset>(Package, Name);
	return Asset ? Asset : NewObject<UCookTestAsset>(Package, Name, RF_Public | RF_Standalone);
}

void FCookTestProject::SaveAsset(const TCHAR* Name, int32 Value, const TCHAR* Reference)
{
	UCookTestAsset* Asset = FindOrCreateAsset(Name);
	Asset->Value = Value;
	Asset->Reference = Reference ? FindOrCreateAsset(Reference) : nullptr;
	SaveAsset(Asset);
}

void FCookTestProject::SaveAsset(UObject* Asset)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(Asset->GetPackage()->GetName(), FPackageName::GetAssetPackageExtension());
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	verify(UPackage::SavePackage(Asset->GetPackage(), Asset, *Filename, SaveArgs));
	if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
	{
		AssetRegistry->ScanModifiedAssetFiles({ Filename });
	}
}

TArray<FName> FCookTestProject::Cook(std::initializer_list<const TCHAR*> Names)
{
	FCookEnvironment Environment;
	Environment.CreatePackageWriter = [this](const ITargetPlatform*) { return Store.CreateWriter(); };
	FCookDirector Cooker(*Host, MoveTemp(Environment));
	Cooker.Initialize(ECookMode::CookByTheBook, bUnversioned ? ECookInitializationFlags::Unversioned : ECookInitializationFlags::None, RootDir / TEXT("Cooked"));

	FCookDirector::FCookByTheBookStartupOptions Options;
	Options.TargetPlatforms.Add(GetTargetPlatformManagerRef().FindTargetPlatform(TEXT("Windows")));
	for (const TCHAR* Name : Names)
	{
		Options.CookMaps.Add(FString(TestMountPoint) + Name);
	}
	Options.CookOptions = ECookByTheBookOptions::NoGameAlwaysCookPackages | ECookByTheBookOptions::NoAlwaysCookMaps
		| ECookByTheBookOptions::NoStartupPackages;
	if (!bAddGameDefaults)
	{
		Options.CookOptions |= ECookByTheBookOptions::NoDefaultMaps | ECookByTheBookOptions::NoInputPackages;
	}

	Store.TakeCommitted();
	// A process cooks once outside of tests: digests of the packages saved since the last cook and the startup listener are stale.
	UE::EditorDomain::IPackageDigestCache::SetDefault();
	InitializeCookGlobals();
	Cooker.StartCookByTheBook(Options);
	if (OnCookStarted)
	{
		OnCookStarted(Cooker);
	}
	while (Cooker.IsCookByTheBookRunning())
	{
		Cooker.TickCookByTheBook(1.f);
	}
	return Store.TakeCommitted();
}

}

#endif // WITH_LOW_LEVEL_TESTS
