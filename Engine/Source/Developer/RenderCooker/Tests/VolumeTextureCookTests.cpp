// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Cooks by the book of a project with a UVolumeTexture package, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "AssetRegistry/IAssetRegistry.h"
#include "Cooker/CookDirector.h"
#include "Cooker/DefaultCookHost.h"
#include "Engine/VolumeTexture.h"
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

constexpr int32 VolumeSize = 4;
constexpr int32 SliceBytes = VolumeSize * VolumeSize * 4;

// The byte a voxel of the test volume holds in one channel. Every voxel differs, so a slice lost or copied over another shows.
uint8 VoxelByte(int32 X, int32 Y, int32 Z, int32 Channel)
{
	return uint8(X * 3 + Y * 17 + Z * 53 + Channel * 5 + 1);
}

// The voxels of the test volume, BGRA8, slice after slice and row after row.
TArray<uint8> MakeVoxels()
{
	TArray<uint8> Voxels;
	for (int32 Z = 0; Z < VolumeSize; ++Z)
	{
		for (int32 Y = 0; Y < VolumeSize; ++Y)
		{
			for (int32 X = 0; X < VolumeSize; ++X)
			{
				for (int32 Channel = 0; Channel < 4; ++Channel)
				{
					Voxels.Add(VoxelByte(X, Y, Z, Channel));
				}
			}
		}
	}
	return Voxels;
}

// A project mounted at /RenderCookerVolumes/ and the directory its cooks write to.
struct FVolumeTestProject
{
	FVolumeTestProject()
	{
		FPackageName::RegisterMountPoint(MountPoint, ContentDir);
	}

	~FVolumeTestProject()
	{
		FPackageName::UnRegisterMountPoint(MountPoint, ContentDir);
		IFileManager::Get().DeleteDirectory(*RootDir, false, true);
	}

	// Saves /RenderCookerVolumes/<Name>: an uncompressed 4x4x4 volume of Voxels.
	void SaveVolume(const TCHAR* Name, TConstArrayView<uint8> Voxels)
	{
		UPackage* Package = CreatePackage(*(FString(MountPoint) + Name));
		UVolumeTexture* Texture = NewObject<UVolumeTexture>(Package, Name, RF_Public | RF_Standalone);
		FTextureBuildData& Build = Texture->GetPartial<FTextureBuildData>();
		Build.Source.Init(VolumeSize, VolumeSize, VolumeSize, 1, TSF_BGRA8, Voxels.GetData());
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

	static constexpr const TCHAR* MountPoint = TEXT("/RenderCookerVolumes/");
	const FString RootDir = MakeTestOutputDirectory();
	const FString ContentDir = RootDir / TEXT("Content/");
	const FString CookedDir = RootDir / TEXT("Cooked");
};

// Where Slice is found in Bytes. Empty if it is not found.
TArray<int32> FindSlices(TConstArrayView<uint8> Bytes, TConstArrayView<uint8> Part)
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

TEST_CASE("RenderCooker::VolumeTextureCook::A cooked volume carries each slice once, in slice order", "[RenderCooker]")
{
	const TArray<uint8> Voxels = MakeVoxels();
	FVolumeTestProject Project;
	Project.SaveVolume(TEXT("Volume"), Voxels);
	Project.Cook(TEXT("Volume"));

	CHECK(!Project.LoadCooked(TEXT("Volume.uasset")).IsEmpty());

	// The mips are inline in the exports or, for a volume that streams, in the bulk data; the source art is not cooked.
	TArray<uint8> Cooked = Project.LoadCooked(TEXT("Volume.uexp"));
	Cooked.Append(Project.LoadCooked(TEXT("Volume.ubulk")));
	REQUIRE(!Cooked.IsEmpty());

	// Slices are cooked in slice order, so a swap of two slices moves them in the file.
	int32 PreviousOffset = -1;
	for (int32 Z = 0; Z < VolumeSize; ++Z)
	{
		INFO("Slice " << Z);
		const TArray<int32> Found = FindSlices(Cooked, TConstArrayView<uint8>(Voxels).Mid(Z * SliceBytes, SliceBytes));
		REQUIRE(Found.Num() == 1);
		CHECK(Found[0] > PreviousOffset);
		PreviousOffset = Found[0];
	}
}

TEST_CASE("RenderCooker::VolumeTextureCook::A volume filled from a function has the size and format asked for", "[RenderCooker]")
{
	UVolumeTexture* Volume = NewObject<UVolumeTexture>(GetTransientPackage());
	REQUIRE(Volume->UpdateSourceFromFunction(
		[](int32 X, int32 Y, int32 Z, void* Out)
		{
			static_cast<uint8*>(Out)[0] = VoxelByte(X, Y, Z, 0);
		},
		VolumeSize, VolumeSize, VolumeSize, TSF_G8));
	const FTextureSource& Source = Volume->GetPartial<FTextureBuildData>().Source;
	CHECK(Source.GetSizeX() == VolumeSize);
	CHECK(Source.GetSizeY() == VolumeSize);
	CHECK(Source.GetNumSlices() == VolumeSize);
	CHECK(Source.GetFormat() == TSF_G8);
	Volume->MarkAsGarbage();
}

TEST_CASE("RenderCooker::VolumeTextureCook::A volume reports its class and size without Engine", "[RenderCooker]")
{
	UVolumeTexture* Volume = NewObject<UVolumeTexture>(GetTransientPackage());
	CHECK(Volume->GetTextureClass() == ETextureClass::Volume);
	CHECK(Volume->GetSurfaceArraySize() == 0);
	CHECK(Volume->GetMaterialType() == MCT_VolumeTexture);
	// A volume with no platform data has no size.
	CHECK(Volume->GetSizeX() == 0);
	CHECK(Volume->GetSizeY() == 0);
	CHECK(Volume->GetSizeZ() == 0);
	CHECK(Volume->GetNumMips() == 0);
	Volume->MarkAsGarbage();
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
