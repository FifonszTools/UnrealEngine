// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Cooks by the book of a project with a UTextureCube package, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "AssetRegistry/IAssetRegistry.h"
#include "Cooker/CookDirector.h"
#include "Cooker/DefaultCookHost.h"
#include "Engine/TextureCube.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "RenderCooker/TextureBuildData.h"
#include "RenderCookerTestShaders.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace UE::Cook::Tests
{
namespace
{

// A project mounted at /RenderCookerCubes/ and the directory its cooks write to.
struct FCubeTestProject
{
	FCubeTestProject()
	{
		FPackageName::RegisterMountPoint(MountPoint, ContentDir);
	}

	~FCubeTestProject()
	{
		FPackageName::UnRegisterMountPoint(MountPoint, ContentDir);
		IFileManager::Get().DeleteDirectory(*RootDir, false, true);
	}

	// Saves /RenderCookerCubes/<Name>: an uncompressed 4x4 cube of the six faces in Pixels.
	void SaveCube(const TCHAR* Name, TConstArrayView<uint8> Pixels)
	{
		UPackage* Package = CreatePackage(*(FString(MountPoint) + Name));
		UTextureCube* Texture = NewObject<UTextureCube>(Package, Name, RF_Public | RF_Standalone);
		FTextureBuildData& Build = Texture->GetPartial<FTextureBuildData>();
		Build.Source.Init(FaceSize, FaceSize, 6, 1, TSF_BGRA8, Pixels.GetData());
		Build.CompressionNone = true;
		Texture->SRGB = false;

		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		REQUIRE(UPackage::SavePackage(Package, Texture, *Filename, SaveArgs));
		IAssetRegistry::GetChecked().ScanModifiedAssetFiles({ Filename });
	}

	void Cook(const TCHAR* Name)
	{
		FDefaultCookHost Host;
		FCookDirector Cooker(Host);
		Cooker.Initialize(ECookMode::CookByTheBook, ECookInitializationFlags::None, CookedDir);
		FCookDirector::FCookByTheBookStartupOptions Options;
		Options.TargetPlatforms.Add(GetTestTargetPlatform());
		Options.CookMaps.Add(FString(MountPoint) + Name);
		Options.CookOptions = ECookByTheBookOptions::NoGameAlwaysCookPackages | ECookByTheBookOptions::NoAlwaysCookMaps
			| ECookByTheBookOptions::NoDefaultMaps | ECookByTheBookOptions::NoStartupPackages | ECookByTheBookOptions::NoInputPackages;
		InitializeCookGlobals();
		Cooker.StartCookByTheBook(Options);
		while (Cooker.IsCookByTheBookRunning())
		{
			Cooker.TickCookByTheBook(1.f);
		}
	}

	// The bytes of the one cooked file of the name. Empty if there is none or more than one.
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

	static constexpr int32 FaceSize = 4;
	static constexpr const TCHAR* MountPoint = TEXT("/RenderCookerCubes/");
	const FString RootDir = MakeTestOutputDirectory();
	const FString ContentDir = RootDir / TEXT("Content/");
	const FString CookedDir = RootDir / TEXT("Cooked");
};

// Where Face is found in Bytes, in the order of the search. Empty if it is not found.
TArray<int32> FindFaces(TConstArrayView<uint8> Bytes, TConstArrayView<uint8> Part)
{
	TArray<int32> Found;
	for (int32 Index = 0; Index + Part.Num() <= Bytes.Num(); ++Index)
	{
		if (FMemory::Memcmp(&Bytes[Index], Part.GetData(), Part.Num()) == 0)
		{
			Found.Add(Index);
		}
	}
	return Found;
}

} // namespace

TEST_CASE("RenderCooker::TextureCubeCook::A cube package cooks with the pixels of all its faces", "[RenderCooker]")
{
	constexpr int32 FaceBytes = FCubeTestProject::FaceSize * FCubeTestProject::FaceSize * 4;
	// Every face holds its own bytes, so a face lost or copied over another shows in the count below.
	TArray<uint8> Pixels;
	for (int32 Face = 0; Face < 6; ++Face)
	{
		for (int32 Index = 0; Index < FaceBytes; ++Index)
		{
			Pixels.Add(uint8(Face * 41 + Index * 7 + 3));
		}
	}

	FCubeTestProject Project;
	Project.SaveCube(TEXT("Cube"), Pixels);
	Project.Cook(TEXT("Cube"));

	CHECK(!Project.LoadCooked(TEXT("Cube.uasset")).IsEmpty());
	// The mips are inline in the exports, and the top mip is the only copy of each face: the source art is not cooked.
	const TArray<uint8> Exports = Project.LoadCooked(TEXT("Cube.uexp"));
	REQUIRE(!Exports.IsEmpty());
	// The faces are cooked in face order, so a swap of two faces moves them in the file.
	int32 PreviousOffset = -1;
	for (int32 Face = 0; Face < 6; ++Face)
	{
		INFO("Face " << Face);
		const TArray<int32> Found = FindFaces(Exports, TConstArrayView<uint8>(Pixels).Mid(Face * FaceBytes, FaceBytes));
		REQUIRE(Found.Num() == 1);
		CHECK(Found[0] > PreviousOffset);
		PreviousOffset = Found[0];
	}
	CHECK(Project.LoadCooked(TEXT("Cube.ubulk")).IsEmpty());
}

TEST_CASE("RenderCooker::TextureCubeCook::A cube reports its class and size without Engine", "[RenderCooker]")
{
	UTextureCube* Cube = NewObject<UTextureCube>(GetTransientPackage());
	CHECK(Cube->GetTextureClass() == ETextureClass::Cube);
	CHECK(Cube->GetSurfaceArraySize() == 6);
	CHECK(Cube->GetSurfaceDepth() == 0);
	CHECK(Cube->GetMaterialType() == MCT_TextureCube);
	// A cube with no platform data has no size.
	CHECK(Cube->GetSizeX() == 0);
	CHECK(Cube->GetSizeY() == 0);
	CHECK(Cube->GetNumMips() == 0);
	Cube->MarkAsGarbage();
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
