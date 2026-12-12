// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Cooks by the book of a project with a UTexture2D package, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "AssetRegistry/IAssetRegistry.h"
#include "Cooker/CookDirector.h"
#include "Cooker/DefaultCookHost.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "RenderCooker/TextureBuildData.h"
#include "RenderCookerTestShaders.h"
#include "TargetPlatformQueries.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace UE::Cook::Tests
{

// A project mounted at /RenderCookerTextures/ and the directory its cooks write to.
struct FTextureTestProject
{
	FTextureTestProject()
	{
		FPackageName::RegisterMountPoint(MountPoint, ContentDir);
	}

	~FTextureTestProject()
	{
		FPackageName::UnRegisterMountPoint(MountPoint, ContentDir);
		IFileManager::Get().DeleteDirectory(*RootDir, false, true);
	}

	// Saves /RenderCookerTextures/<Name>: an uncompressed 8x4 texture of Pixels.
	void SaveTexture(const TCHAR* Name, TConstArrayView<uint8> Pixels)
	{
		UPackage* Package = CreatePackage(*(FString(MountPoint) + Name));
		UTexture2D* Texture = NewObject<UTexture2D>(Package, Name, RF_Public | RF_Standalone);
		FTextureBuildData& Build = Texture->GetPartial<FTextureBuildData>();
		Build.Source.Init(8, 4, 1, 1, TSF_BGRA8, Pixels.GetData());
		Build.CompressionNone = true;
		Texture->SRGB = false;

		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		REQUIRE(UPackage::SavePackage(Package, Texture, *Filename, SaveArgs));
		IAssetRegistry::GetChecked().ScanModifiedAssetFiles({ Filename });
	}

	void Cook(std::initializer_list<const TCHAR*> Names)
	{
		FDefaultCookHost Host;
		FCookDirector Cooker(Host);
		Cooker.Initialize(ECookMode::CookByTheBook, ECookInitializationFlags::None, CookedDir);
		FCookDirector::FCookByTheBookStartupOptions Options;
		Options.TargetPlatforms.Add(GetTestTargetPlatform());
		for (const TCHAR* Name : Names)
		{
			Options.CookMaps.Add(FString(MountPoint) + Name);
		}
		Options.CookOptions = ECookByTheBookOptions::NoGameAlwaysCookPackages | ECookByTheBookOptions::NoAlwaysCookMaps
			| ECookByTheBookOptions::NoDefaultMaps | ECookByTheBookOptions::NoStartupPackages | ECookByTheBookOptions::NoInputPackages;
		InitializeCookGlobals();
		Cooker.StartCookByTheBook(Options);
		while (Cooker.IsCookByTheBookRunning())
		{
			Cooker.TickCookByTheBook(1.f);
		}
	}

	// The bytes of the one cooked file of the name. Empty if there is none.
	TArray<uint8> LoadCooked(const TCHAR* Filename) const
	{
		TArray<FString> Files;
		IFileManager::Get().FindFilesRecursive(Files, *CookedDir, Filename, true, false);
		TArray<uint8> Bytes;
		if (Files.Num() == 1)
		{
			FFileHelper::LoadFileToArray(Bytes, *Files[0]);
		}
		return Bytes;
	}

	static constexpr const TCHAR* MountPoint = TEXT("/RenderCookerTextures/");
	const FString RootDir = MakeTestOutputDirectory();
	const FString ContentDir = RootDir / TEXT("Content/");
	const FString CookedDir = RootDir / TEXT("Cooked");
};

static int32 Count(TConstArrayView<uint8> Bytes, TConstArrayView<uint8> Part)
{
	int32 Num = 0;
	for (int32 Index = 0; Index + Part.Num() <= Bytes.Num(); ++Index)
	{
		Num += FMemory::Memcmp(&Bytes[Index], Part.GetData(), Part.Num()) == 0;
	}
	return Num;
}

TEST_CASE("RenderCooker::Texture2DCook::A texture package cooks with its mips", "[RenderCooker]")
{
	TArray<uint8> Pixels;
	for (int32 Index = 0; Index < 8 * 4 * 4; ++Index)
	{
		Pixels.Add(uint8(Index * 37 + 11));
	}

	FTextureTestProject Project;
	Project.SaveTexture(TEXT("Checker"), Pixels);
	Project.Cook({ TEXT("Checker") });

	CHECK(!Project.LoadCooked(TEXT("Checker.uasset")).IsEmpty());
	// The mips are inline in the exports, and the top mip is the only copy of the pixels: the source art is not cooked.
	CHECK(Count(Project.LoadCooked(TEXT("Checker.uexp")), Pixels) == 1);
	CHECK(Project.LoadCooked(TEXT("Checker.ubulk")).IsEmpty());
}

TEST_CASE("RenderCooker::Texture2DCook::A target platform and its settings object have the same texture groups", "[RenderCooker]")
{
	const ITargetPlatform* Platform = GetTestTargetPlatform();
	int32 Num = 0;
	for (const ITargetPlatformControls* Controls : GetTargetPlatformManagerRef().GetTargetPlatformControls())
	{
		if (Controls->PlatformName() == Platform->PlatformName())
		{
			CHECK(&TargetPlatformQueries::GetLODSettings(*Controls->GetTargetPlatformSettings()) == &TargetPlatformQueries::GetLODSettings(*Platform));
			++Num;
		}
	}
	CHECK(Num == 1);
}

TEST_CASE("RenderCooker::Texture2DCook::A texture reads the texture groups of the platform it cooks for", "[RenderCooker]")
{
	const ITargetPlatformSettings& Settings = *GetTestTargetPlatform()->GetTargetPlatformSettings();
	UTextureLODSettings& LODSettings = const_cast<UTextureLODSettings&>(TargetPlatformQueries::GetLODSettings(Settings));
	FTextureLODGroup& Group = LODSettings.TextureLODGroups[TEXTUREGROUP_World];
	const bool bWasDisabled = Group.CookPlatformTilingDisabled;

	UTexture2D* Texture = NewObject<UTexture2D>();
	Texture->LODGroup = TEXTUREGROUP_World;
	Texture->CookPlatformTilingSettings = TCPTS_FromTextureGroup;

	// The platform's groups, not the defaults, decide: each value of the group's setting comes back.
	Group.CookPlatformTilingDisabled = true;
	CHECK(Texture->IsPlatformTilingDisabled(&LODSettings));
	Group.CookPlatformTilingDisabled = false;
	CHECK(!Texture->IsPlatformTilingDisabled(&LODSettings));
	// Without texture groups, only the texture's own setting decides.
	CHECK(!Texture->IsPlatformTilingDisabled(nullptr));
	Texture->CookPlatformTilingSettings = TCPTS_DoNotTile;
	CHECK(Texture->IsPlatformTilingDisabled(nullptr));

	Group.CookPlatformTilingDisabled = bWasDisabled;
	Texture->MarkAsGarbage();
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
