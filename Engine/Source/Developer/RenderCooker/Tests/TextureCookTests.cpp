// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Texture source data and the derived data keys built from it, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Engine/ITextureBuildHost.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/TexturePlatformData.h"
#include "Engine/TextureSourceBlock.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Interfaces/ITextureFormat.h"
#include "Modules/ModuleManager.h"
#include "RenderCooker/ITextureCookHost.h"
#include "RenderCooker/TextureBuildData.h"
#include "RenderCooker/TextureCookData.h"
#include "RenderCookerTestShaders.h"
#include "RenderCookerTestTexture.h"
#include "Serialization/ArchiveSavePackageData.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Streaming/TextureMipDataProvider.h"
#include "TargetPlatformQueries.h"
#include "TestHarness.h"
#include "TextureCompressorModule.h"
#include "TextureDerivedDataBuildUtils.h"
#include "TextureDerivedDataTask.h"
#include "UObject/ArchiveCookContext.h"
#include "UObject/CoreRedirects.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests
{

static TArray<uint8> MakeTestPixels(int32 NumBytes, uint8 Seed)
{
	TArray<uint8> Pixels;
	Pixels.SetNumUninitialized(NumBytes);
	for (int32 Index = 0; Index < NumBytes; ++Index)
	{
		Pixels[Index] = uint8(Index * 31 + Seed);
	}
	return Pixels;
}

static URenderCookerTestTexture* MakeTestTexture(uint8 Seed = 0)
{
	URenderCookerTestTexture* Texture = NewObject<URenderCookerTestTexture>(GetTransientPackage());
	Texture->GetPartial<FTextureBuildData>().Source.Init(8, 4, 1, 1, TSF_BGRA8, MakeTestPixels(8 * 4 * 4, Seed).GetData());
	return Texture;
}

static FTextureBuildSettings MakeTestBuildSettings()
{
	FTextureBuildSettings Settings;
	Settings.TextureFormatName = "BGRA8";
	return Settings;
}

static FString GetTestKey(const UTexture& Texture, const FTextureBuildSettings& Settings)
{
	FString Key;
	GetTextureDerivedDataKeySuffix(Texture, &Settings, Key);
	return Key;
}

TEST_CASE("RenderCooker::TextureSource::Init keeps the layout and the pixels", "[RenderCooker]")
{
	const TArray<uint8> Pixels = MakeTestPixels(8 * 4 * 4, 1);
	FTextureSource& Source = NewObject<URenderCookerTestTexture>(GetTransientPackage())->GetPartial<FTextureBuildData>().Source;
	CHECK_FALSE(Source.IsValid());
	Source.Init(8, 4, 1, 1, TSF_BGRA8, Pixels.GetData());

	REQUIRE(Source.IsValid());
	CHECK(Source.GetSizeX() == 8);
	CHECK(Source.GetSizeY() == 4);
	CHECK(Source.GetNumSlices() == 1);
	CHECK(Source.GetNumMips() == 1);
	CHECK(Source.GetNumLayers() == 1);
	CHECK(Source.GetNumBlocks() == 1);
	CHECK(Source.GetFormat() == TSF_BGRA8);
	CHECK(Source.CalcMipSize(0) == Pixels.Num());

	TArray64<uint8> Mip;
	REQUIRE(Source.GetMipData(Mip, 0, 0, 0));
	REQUIRE(Mip.Num() == Pixels.Num());
	CHECK(FMemory::Memcmp(Mip.GetData(), Pixels.GetData(), Pixels.Num()) == 0);
}

TEST_CASE("RenderCooker::TextureSource::Layers and blocks keep their own formats and sizes", "[RenderCooker]")
{
	const ETextureSourceFormat Formats[] = { TSF_G8, TSF_BGRA8 };

	FTextureSource& Layered = NewObject<URenderCookerTestTexture>(GetTransientPackage())->GetPartial<FTextureBuildData>().Source;
	Layered.InitLayered(8, 4, 1, 2, 1, Formats);
	REQUIRE(Layered.IsValid());
	CHECK(Layered.GetNumLayers() == 2);
	CHECK(Layered.GetFormat(0) == TSF_G8);
	CHECK(Layered.GetFormat(1) == TSF_BGRA8);
	CHECK(Layered.CalcMipSize(0, 0, 0) == 8 * 4);
	CHECK(Layered.CalcMipSize(0, 1, 0) == 8 * 4 * 4);

	FTextureSourceBlock Blocks[2];
	Blocks[0].SizeX = 8;
	Blocks[0].SizeY = 8;
	Blocks[1].BlockX = 1;
	Blocks[1].SizeX = 4;
	Blocks[1].SizeY = 4;
	Blocks[0].NumSlices = Blocks[1].NumSlices = 1;
	Blocks[0].NumMips = Blocks[1].NumMips = 1;
	const TArray<uint8> Pixels = MakeTestPixels(8 * 8 * 4, 2);
	const uint8* PixelsPerBlock[] = { Pixels.GetData(), Pixels.GetData() };

	FTextureSource& Blocked = NewObject<URenderCookerTestTexture>(GetTransientPackage())->GetPartial<FTextureBuildData>().Source;
	Blocked.InitBlocked(&Formats[1], Blocks, 1, 2, PixelsPerBlock);
	REQUIRE(Blocked.IsValid());
	CHECK(Blocked.GetNumBlocks() == 2);
	CHECK(Blocked.CalcMipSize(0, 0, 0) == 8 * 8 * 4);
	CHECK(Blocked.CalcMipSize(1, 0, 0) == 4 * 4 * 4);
}

TEST_CASE("RenderCooker::TextureSource::The id is a hash of the content", "[RenderCooker]")
{
	const FTextureSource& Source = MakeTestTexture(1)->GetPartial<FTextureBuildData>().Source;
	CHECK(Source.GetId().IsValid());
	CHECK(Source.GetId() == MakeTestTexture(1)->GetPartial<FTextureBuildData>().Source.GetId());
	CHECK(Source.GetId() != MakeTestTexture(2)->GetPartial<FTextureBuildData>().Source.GetId());

	FTextureSource& OtherSize = NewObject<URenderCookerTestTexture>(GetTransientPackage())->GetPartial<FTextureBuildData>().Source;
	OtherSize.Init(4, 8, 1, 1, TSF_BGRA8, MakeTestPixels(8 * 4 * 4, 1).GetData());
	CHECK(Source.GetId() != OtherSize.GetId());
}

TEST_CASE("RenderCooker::TextureDerivedData::The key follows the source and the build settings", "[RenderCooker]")
{
	REQUIRE(GetTargetPlatformManager()->FindTextureFormat("BGRA8"));

	const URenderCookerTestTexture* Texture = MakeTestTexture(1);
	const FTextureBuildSettings Settings = MakeTestBuildSettings();
	const FString Key = GetTestKey(*Texture, Settings);
	CHECK(Key.Contains(Texture->GetPartial<FTextureBuildData>().Source.GetIdString()));

	SECTION("Equal inputs give the same key")
	{
		CHECK(Key == GetTestKey(*Texture, Settings));
		CHECK(Key == GetTestKey(*MakeTestTexture(1), MakeTestBuildSettings()));
	}

	SECTION("Other pixels give another key")
	{
		CHECK(Key != GetTestKey(*MakeTestTexture(2), Settings));
	}

	SECTION("Another build setting gives another key")
	{
		FTextureBuildSettings Other = Settings;
		Other.bSRGB = !Other.bSRGB;
		CHECK(Key != GetTestKey(*Texture, Other));
	}

	SECTION("Another composite texture gives another key")
	{
		URenderCookerTestTexture* WithComposite = MakeTestTexture(1);
		FTextureBuildData& Build = WithComposite->GetPartial<FTextureBuildData>();
		Build.SetCompositeTexture(MakeTestTexture(2));
		Build.CompositeTextureMode = CTM_NormalRoughnessToAlpha;
		const FString CompositeKey = GetTestKey(*WithComposite, Settings);
		CHECK(Key != CompositeKey);

		Build.SetCompositeTexture(MakeTestTexture(3));
		CHECK(CompositeKey != GetTestKey(*WithComposite, Settings));

		Build.CompositeTextureMode = CTM_Disabled;
		CHECK(Key == GetTestKey(*WithComposite, Settings));
	}
}

TEST_CASE("RenderCooker::TextureDerivedData::The build definition follows the texture and the build settings", "[RenderCooker]")
{
	URenderCookerTestTexture* Texture = MakeTestTexture(1);
	const FTextureBuildSettings Settings = MakeTestBuildSettings();
	const FCbObject Definition = SaveTextureBuildSettings(*Texture, Settings, 0, false);
	REQUIRE(Definition);
	CHECK(Definition.GetHash() == SaveTextureBuildSettings(*MakeTestTexture(1), MakeTestBuildSettings(), 0, false).GetHash());

	FTextureBuildSettings Other = Settings;
	Other.bSRGB = !Other.bSRGB;
	CHECK(Definition.GetHash() != SaveTextureBuildSettings(*Texture, Other, 0, false).GetHash());

	Texture->GetPartial<FTextureBuildData>().CompressionCacheId = FGuid(1, 2, 3, 4);
	CHECK(Definition.GetHash() != SaveTextureBuildSettings(*Texture, Settings, 0, false).GetHash());
}

TEST_CASE("RenderCooker::TextureCookHost::A process without a host cooks textures as not streamable", "[RenderCooker]")
{
	ITextureCookHost& Host = GetTextureCookHost();
	CHECK_FALSE(Host.SupportsStreaming(ETextureClass::TwoD));
	CHECK_FALSE(Host.IsStreamable(*MakeTestTexture(), *GetTestTargetPlatform()));
	CHECK(Host.GetThreadPool());
}

TEST_CASE("RenderCooker::Texture::Types saved under Engine redirect to the modules they moved to", "[RenderCooker]")
{
	struct FMovedType
	{
		ECoreRedirectFlags Type;
		const TCHAR* Name;
		const TCHAR* Package;
	};
	const FMovedType MovedTypes[] =
	{
		{ ECoreRedirectFlags::Type_Class, TEXT("Texture"), TEXT("/Script/RenderAssets") },
		{ ECoreRedirectFlags::Type_Class, TEXT("TextureLODSettings"), TEXT("/Script/RenderAssets") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TexturePlatformData"), TEXT("/Script/RenderAssets") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TextureSourceBlock"), TEXT("/Script/RenderAssets") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TextureSourceColorSettings"), TEXT("/Script/RenderAssets") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TextureSource"), TEXT("/Script/RenderCooker") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TextureSourceLayerColorInfo"), TEXT("/Script/RenderCooker") },
		{ ECoreRedirectFlags::Type_Struct, TEXT("TextureFormatSettings"), TEXT("/Script/RenderCooker") },
		{ ECoreRedirectFlags::Type_Class, TEXT("TextureEncodingProjectSettings"), TEXT("/Script/RenderCooker") },
		{ ECoreRedirectFlags::Type_Enum, TEXT("ETextureEncodeEffort"), TEXT("/Script/RenderCooker") },
	};

	for (const FMovedType& Moved : MovedTypes)
	{
		INFO(Moved.Name);
		const FCoreRedirectObjectName NewName = FCoreRedirects::GetRedirectedName(Moved.Type, FCoreRedirectObjectName(FName(Moved.Name), NAME_None, "/Script/Engine"));
		CHECK(NewName.PackageName == FName(Moved.Package));
		CHECK(NewName.ObjectName == FName(Moved.Name));
		CHECK(FindObject<UField>(FindPackage(nullptr, Moved.Package), Moved.Name));
	}
}

static URenderCookerTestTexture* MakeTestTexture(int32 SizeX, int32 SizeY, TConstArrayView<uint8> BGRA)
{
	check(BGRA.Num() == SizeX * SizeY * 4);
	URenderCookerTestTexture* Texture = NewObject<URenderCookerTestTexture>(GetTransientPackage());
	Texture->GetPartial<FTextureBuildData>().Source.Init(SizeX, SizeY, 1, 1, TSF_BGRA8, BGRA.GetData());
	Texture->SRGB = false; // Linear in and out, so the pixel values are exact.
	return Texture;
}

// Without an engine the default LOD settings have no groups; code asking for a texture's group needs them.
struct FScopedTestLODGroups
{
	FScopedTestLODGroups()
	{
		GetMutableDefault<UTextureLODSettings>()->TextureLODGroups.SetNum(TEXTUREGROUP_MAX);
	}
	~FScopedTestLODGroups()
	{
		GetMutableDefault<UTextureLODSettings>()->TextureLODGroups.Reset();
	}
};

static TArray<TArray<uint8>> GetMipBytes(FTexturePlatformData& PlatformData)
{
	TArray<TArray<uint8>> Mips;
	for (FTexture2DMipMap& Mip : PlatformData.Mips)
	{
		const int32 NumBytes = IntCastChecked<int32>(Mip.BulkData.GetBulkDataSize());
		Mips.Emplace(static_cast<const uint8*>(Mip.BulkData.LockReadOnly()), NumBytes);
		Mip.BulkData.Unlock();
	}
	return Mips;
}

static ITextureCompressorModule* GetTestCompressor()
{
	return &FModuleManager::LoadModuleChecked<ITextureCompressorModule>("TextureCompressor");
}

// Fetches or builds through the derived data cache and returns the bytes of every mip.
static TArray<TArray<uint8>> CacheTestMips(UTexture& Texture, const FTextureBuildSettings& Settings, FTexturePlatformData& PlatformData, ETextureCacheFlags Flags = ETextureCacheFlags::InlineMips, bool* bOutLoadedFromDDC = nullptr)
{
	FTextureCacheDerivedDataWorker Worker(GetTestCompressor(), &PlatformData, &Texture, nullptr, &Settings, nullptr, nullptr, Flags);
	Worker.DoWork();
	Worker.Finalize();
	if (bOutLoadedFromDDC)
	{
		*bOutLoadedFromDDC = Worker.WasLoadedFromDDC();
	}
	return GetMipBytes(PlatformData);
}

static TArray<TArray<uint8>> CacheTestMips(UTexture& Texture, const FTextureBuildSettings& Settings)
{
	FTexturePlatformData PlatformData;
	return CacheTestMips(Texture, Settings, PlatformData);
}

TEST_CASE("RenderCooker::TextureCook::An uncompressed texture cooks to a full mip chain", "[RenderCooker]")
{
	const TArray<uint8> Pixels = MakeTestPixels(8 * 4 * 4, 10);
	FTexturePlatformData PlatformData;
	const TArray<TArray<uint8>> Mips = CacheTestMips(*MakeTestTexture(8, 4, Pixels), MakeTestBuildSettings(), PlatformData);

	CHECK(PlatformData.SizeX == 8);
	CHECK(PlatformData.SizeY == 4);
	CHECK(PlatformData.PixelFormat == PF_B8G8R8A8);
	const FIntPoint Sizes[] = { { 8, 4 }, { 4, 2 }, { 2, 1 }, { 1, 1 } };
	REQUIRE(Mips.Num() == UE_ARRAY_COUNT(Sizes));
	for (int32 Index = 0; Index < Mips.Num(); ++Index)
	{
		INFO(Index);
		CHECK(PlatformData.Mips[Index].SizeX == Sizes[Index].X);
		CHECK(PlatformData.Mips[Index].SizeY == Sizes[Index].Y);
		CHECK(Mips[Index].Num() == Sizes[Index].X * Sizes[Index].Y * 4);
	}
	CHECK(Mips[0] == Pixels);
}

TEST_CASE("RenderCooker::TextureCook::A mip pixel is the average of the four pixels above it", "[RenderCooker]")
{
	const uint8 Pixels[] = { 0, 10, 20, 255, 40, 10, 60, 255, 80, 10, 100, 255, 120, 10, 140, 255 };
	const TArray<TArray<uint8>> Mips = CacheTestMips(*MakeTestTexture(2, 2, Pixels), MakeTestBuildSettings());
	REQUIRE(Mips.Num() == 2);
	CHECK(Mips[1] == TArray<uint8>({ 60, 10, 80, 255 }));
}

TEST_CASE("RenderCooker::TextureCook::The texture format decides the pixel format", "[RenderCooker]")
{
	struct FFormat
	{
		const TCHAR* Name;
		EPixelFormat PixelFormat;
		int32 BytesPerPixel;
	};
	const FFormat Formats[] =
	{
		{ TEXT("BGRA8"), PF_B8G8R8A8, 4 },
		{ TEXT("G8"), PF_G8, 1 },
		{ TEXT("RGBA16F"), PF_FloatRGBA, 8 },
		{ TEXT("R32F"), PF_R32_FLOAT, 4 },
	};
	URenderCookerTestTexture* Texture = MakeTestTexture(11);
	for (const FFormat& Format : Formats)
	{
		INFO(Format.Name);
		FTextureBuildSettings Settings;
		Settings.TextureFormatName = Format.Name;
		FTexturePlatformData PlatformData;
		const TArray<TArray<uint8>> Mips = CacheTestMips(*Texture, Settings, PlatformData);
		CHECK(PlatformData.PixelFormat == Format.PixelFormat);
		REQUIRE(Mips.Num() == 4);
		CHECK(Mips[0].Num() == 8 * 4 * Format.BytesPerPixel);
		CHECK(Mips[3].Num() == Format.BytesPerPixel);
	}
}

TEST_CASE("RenderCooker::TextureCook::Build settings shape the cooked mips", "[RenderCooker]")
{
	URenderCookerTestTexture* Texture = MakeTestTexture(12);
	FTextureBuildSettings Settings = MakeTestBuildSettings();
	const TArray<TArray<uint8>> Mips = CacheTestMips(*Texture, Settings);
	REQUIRE(Mips.Num() == 4);

	SECTION("No mipmaps keeps only the top mip")
	{
		Settings.MipGenSettings = TMGS_NoMipmaps;
		const TArray<TArray<uint8>> NoMips = CacheTestMips(*Texture, Settings);
		REQUIRE(NoMips.Num() == 1);
		CHECK(NoMips[0] == Mips[0]);
	}

	SECTION("A maximum resolution drops the mips above it")
	{
		Settings.MaxTextureResolution = 4;
		FTexturePlatformData PlatformData;
		const TArray<TArray<uint8>> Limited = CacheTestMips(*Texture, Settings, PlatformData);
		CHECK(PlatformData.SizeX == 4);
		CHECK(PlatformData.SizeY == 2);
		REQUIRE(Limited.Num() == 3);
		CHECK(Limited[0] == Mips[1]);
	}

	SECTION("An sRGB source stays as is in an sRGB build and turns linear otherwise")
	{
		Settings.bSRGB = true;
		const TArray<TArray<uint8>> SRGB = CacheTestMips(*Texture, Settings);
		REQUIRE(SRGB.Num() == 4);
		CHECK(SRGB[0] == MakeTestPixels(8 * 4 * 4, 12));
		CHECK(SRGB[0] != Mips[0]);
	}
}

TEST_CASE("RenderCooker::TextureCook::A second cook of the same texture comes from the derived data cache", "[RenderCooker]")
{
	const auto Cook = [](uint8 Seed, ETextureCacheFlags Flags, TArray<TArray<uint8>>& OutMips)
	{
		FTexturePlatformData PlatformData;
		bool bLoadedFromDDC = false;
		OutMips = CacheTestMips(*MakeTestTexture(Seed), MakeTestBuildSettings(), PlatformData, Flags, &bLoadedFromDDC);
		return bLoadedFromDDC;
	};

	TArray<TArray<uint8>> Built, Fetched, Rebuilt, Other;
	CHECK_FALSE(Cook(13, ETextureCacheFlags::InlineMips, Built));
	CHECK(Cook(13, ETextureCacheFlags::InlineMips, Fetched));
	CHECK_FALSE(Cook(13, ETextureCacheFlags::InlineMips | ETextureCacheFlags::ForceRebuild, Rebuilt));
	CHECK_FALSE(Cook(14, ETextureCacheFlags::InlineMips, Other));

	REQUIRE(Built.Num() == 4);
	CHECK(Fetched == Built);
	CHECK(Rebuilt == Built);
	CHECK(Other != Built);
}

TEST_CASE("RenderCooker::TextureCook::A cook on the cook host's thread pool gives the same mips", "[RenderCooker]")
{
	const FTextureBuildSettings Settings = MakeTestBuildSettings();
	FTexturePlatformData PlatformData;
	FAsyncTask<FTextureCacheDerivedDataWorker> Task(GetTestCompressor(), &PlatformData, MakeTestTexture(15), nullptr, &Settings, nullptr, nullptr, ETextureCacheFlags::InlineMips);
	Task.StartBackgroundTask(GetTextureCookHost().GetThreadPool());
	Task.EnsureCompletion();
	Task.GetTask().Finalize();
	CHECK_FALSE(Task.GetTask().WasLoadedFromDDC());

	const TArray<TArray<uint8>> Mips = GetMipBytes(PlatformData);
	REQUIRE(Mips.Num() == 4);
	CHECK(Mips == CacheTestMips(*MakeTestTexture(15), Settings));
}

TEST_CASE("RenderCooker::TextureCook::The texture answers build questions through the build host", "[RenderCooker]")
{
	FScopedTestLODGroups LODGroups;
	URenderCookerTestTexture* Texture = MakeTestTexture(17);
	FTextureBuildData& Build = Texture->GetPartial<FTextureBuildData>();
	const ITargetPlatform* Platform = GetTestTargetPlatform();

	SECTION("The built size follows the source and the maximum texture size")
	{
		int32 SizeX = 0, SizeY = 0;
		Texture->GetBuiltTextureSize(Platform, SizeX, SizeY);
		CHECK(SizeX == 8);
		CHECK(SizeY == 4);

		Build.MaxTextureSize = 4;
		CHECK(Texture->GetMaxTextureSize() == 4);
		Texture->GetBuiltTextureSize(Platform, SizeX, SizeY);
		CHECK(SizeX == 4);
		CHECK(SizeY == 2);
	}

	SECTION("Layer format settings default to the texture and keep what is set")
	{
		Texture->SRGB = true;
		FTextureFormatSettings Settings;
		Texture->GetLayerFormatSettings(0, Settings);
		CHECK(Settings.SRGB);
		CHECK_FALSE(Settings.CompressionNone);

		Settings.CompressionNone = true;
		Settings.SRGB = false;
		Texture->SetLayerFormatSettings(0, Settings);
		CHECK(Build.CompressionNone);
		CHECK_FALSE(Texture->SRGB);

		Settings.CompressionSettings = TC_Grayscale;
		Texture->SetLayerFormatSettings(1, Settings);
		FTextureFormatSettings Layer;
		Texture->GetLayerFormatSettings(1, Layer);
		CHECK(Layer.CompressionSettings == TC_Grayscale);
		Texture->GetLayerFormatSettings(0, Layer);
		CHECK(Layer.CompressionSettings == TC_Default);
	}

	SECTION("An uncompressed texture gets an uncompressed default format")
	{
		Build.CompressionNone = true;
		CHECK(Build.GetDefaultTextureFormatName(Platform->GetTargetPlatformSettings(), Platform->GetTargetPlatformControls(), 0, false, false) == FName("BGRA8"));
		Texture->CompressionSettings = TC_Grayscale;
		Texture->SRGB = false;
		CHECK(Build.GetDefaultTextureFormatName(Platform->GetTargetPlatformSettings(), Platform->GetTargetPlatformControls(), 0, false, false) == FName("G8"));
		Texture->CompressionSettings = TC_HDR;
		CHECK(Build.GetDefaultTextureFormatName(Platform->GetTargetPlatformSettings(), Platform->GetTargetPlatformControls(), 0, false, false) == FName("RGBA16F"));
	}

	SECTION("The channel range comes from the source pixels")
	{
		const uint8 Pixels[] = { 0, 51, 102, 255, 255, 51, 204, 255 };
		FLinearColor Min(ForceInit);
		FLinearColor Max(ForceInit);
		REQUIRE(MakeTestTexture(2, 1, Pixels)->GetPartial<FTextureBuildData>().ComputeTextureSourceChannelMinMax(Min, Max));
		CHECK(Min.B == 0.f);
		CHECK(Max.B == 1.f);
		CHECK(Min.G == Max.G);
		CHECK(FMath::IsNearlyEqual(Min.G, FLinearColor(FColor(0, 51, 0)).G, 1.e-3f));
		CHECK(FMath::IsNearlyEqual(Min.R, FLinearColor(FColor(102, 0, 0)).R, 1.e-3f));
		CHECK(FMath::IsNearlyEqual(Max.R, FLinearColor(FColor(204, 0, 0)).R, 1.e-3f));
	}
}

TEST_CASE("RenderCooker::TextureStreaming::The build host streams uncooked textures from the derived data cache", "[RenderCooker]")
{
	URenderCookerTestTexture* Texture = MakeTestTexture(5);
	ITextureBuildHost* BuildHost = UTexture::GetBuildHost();
	REQUIRE(BuildHost != nullptr);

	TUniquePtr<FTextureMipDataProvider> MipDataProvider(BuildHost->CreateDerivedDataCacheMipDataProvider(*Texture));
	REQUIRE(MipDataProvider.IsValid());
	// Nothing was requested yet, so there is nothing to cancel
	CHECK(MipDataProvider->GetCancelThread() == FTextureMipDataProvider::ETickThread::None);
}

TEST_CASE("RenderCooker::TextureCook::Cooked platform data loads back with the mips the LOD bias keeps", "[RenderCooker]")
{
	const ITargetPlatform* Platform = GetTestTargetPlatform();
	URenderCookerTestTexture* Texture = MakeTestTexture(18);
	FTexturePlatformData Built;
	const TArray<TArray<uint8>> Mips = CacheTestMips(*Texture, MakeTestBuildSettings(), Built);
	REQUIRE(Mips.Num() == 4);

	FScopedTestLODGroups LODGroups;

	const auto SaveAndLoad = [&](FTexturePlatformData& Loaded)
	{
		FObjectSaveContextData SaveData;
		FObjectSavePackageSerializeContext SaveContext(SaveData);
		FArchiveCookContext CookContext(nullptr, ECookType::ByTheBook, ECookingDLC::No, Platform, nullptr);
		FArchiveSavePackageData PackageData(SaveContext, Platform, &CookContext);
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, true);
		Writer.SetSavePackageData(&PackageData);
		Built.SerializeCooked(Writer, Texture, false, true);

		FMemoryReader Reader(Bytes, true);
		Loaded.SerializeCooked(Reader, Texture, false, true);
		CHECK(Reader.Tell() == Bytes.Num());
		CHECK(Loaded.PixelFormat == PF_B8G8R8A8);
	};

	SECTION("Without a bias all mips are cooked")
	{
		FTexturePlatformData Loaded;
		SaveAndLoad(Loaded);
		CHECK(Loaded.SizeX == 8);
		CHECK(Loaded.SizeY == 4);
		CHECK(GetMipBytes(Loaded) == Mips);
	}

	SECTION("A bias of one drops the top mip")
	{
		Texture->LODBias = 1;
		FTexturePlatformData Loaded;
		SaveAndLoad(Loaded);
		CHECK(Loaded.SizeX == 4);
		CHECK(Loaded.SizeY == 2);
		CHECK(GetMipBytes(Loaded) == TArray<TArray<uint8>>(MakeArrayView(Mips).RightChop(1)));
	}
}

TEST_CASE("RenderCooker::TextureCook::The build host answers the cook questions of the runtime texture classes", "[RenderCooker]")
{
	const ITargetPlatform* Platform = GetTestTargetPlatform();
	ITextureBuildHost* BuildHost = UTexture::GetBuildHost();
	REQUIRE(BuildHost != nullptr);
	FScopedTestLODGroups LODGroups;

	// An 8x4 2D texture asset with its four built mips, in a package so that the cook can tag it.
	UPackage* Package = CreatePackage(TEXT("/RenderCookerTextures/CookQuestions"));
	UTexture2D* Texture = NewObject<UTexture2D>(Package, MakeUniqueObjectName(Package, UTexture2D::StaticClass(), TEXT("CookQuestions")), RF_Public | RF_Standalone);
	Texture->GetPartial<FTextureBuildData>().Source.Init(8, 4, 1, 1, TSF_BGRA8, MakeTestPixels(8 * 4 * 4, 19).GetData());
	Texture->SRGB = false;
	FTexturePlatformData Built;
	REQUIRE(CacheTestMips(*Texture, MakeTestBuildSettings(), Built).Num() == 4);
	REQUIRE(Built.PixelFormat == PF_B8G8R8A8);

	SECTION("A save without a cooking target lays out the mips itself")
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, true);
		FTextureCookedMipLayout Layout;
		CHECK_FALSE(BuildHost->LayOutCookedMips(*Texture, Built, Writer, false, Layout));
	}

	SECTION("A cook drops the mips of the LOD bias, keeps the rest inline and tags the texture")
	{
		Texture->LODBias = 1;
		FObjectSaveContextData SaveData;
		FObjectSavePackageSerializeContext SaveContext(SaveData);
		FArchiveCookContext CookContext(Package, ECookType::ByTheBook, ECookingDLC::No, Platform, nullptr);
		FArchiveSavePackageData PackageData(SaveContext, Platform, &CookContext);
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, true);
		Writer.SetSavePackageData(&PackageData);

		FTextureCookedMipLayout Layout;
		REQUIRE(BuildHost->LayOutCookedMips(*Texture, Built, Writer, false, Layout));
		CHECK(Layout.FirstMipToSerialize == 1);
		CHECK(Layout.NumMips == 3);
		CHECK(Layout.FirstInlineMip == 0);
		CHECK(Layout.OptionalMips == 0);
		CHECK_FALSE(Layout.bDuplicateNonOptionalMips);

		REQUIRE(CookContext.GetCookTagList());
		const TArray<FCookTagList::FTagNameValuePair>* Tags = CookContext.GetCookTagList()->ObjectToTags.Find(Texture);
		REQUIRE(Tags);
		const auto FindTag = [Tags](FName Name) -> const FString*
		{
			const FCookTagList::FTagNameValuePair* Tag = Tags->FindByPredicate([Name](const FCookTagList::FTagNameValuePair& Pair) { return Pair.Key == Name; });
			return Tag ? &Tag->Value : nullptr;
		};
		REQUIRE(FindTag("Size"));
		CHECK(*FindTag("Size") == TEXT("4x2"));
		REQUIRE(FindTag("Format"));
		CHECK(*FindTag("Format") == GPixelFormats[PF_B8G8R8A8].Name);
		REQUIRE(FindTag("Diff_10_Tex2D_Source"));
		CHECK(*FindTag("Diff_10_Tex2D_Source") == Texture->GetPartial<FTextureBuildData>().Source.GetIdString());
		CHECK((FindTag("Diff_20_Tex2D_CacheKey") || FindTag("Diff_20_Tex2D_DDK")));
	}

	SECTION("Only textures with running platform data keep cooked platform data")
	{
		CHECK(UE::TextureCook::GetCookedPlatformData(*Texture) != nullptr);
		CHECK(UE::TextureCook::GetCookedPlatformData(*MakeTestTexture()) == nullptr);
	}

	SECTION("A cube that is an encoded reflection capture loads only for platforms that take the encoded format")
	{
		UTextureCube* Cube = NewObject<UTextureCube>(GetTransientPackage());
		CHECK(Cube->NeedsLoadForTargetPlatform(Platform));

		TArray<FName> ReflectionCaptureFormats;
		Platform->GetReflectionCaptureFormats(ReflectionCaptureFormats);
		Cube->CompressionSettings = TC_EncodedReflectionCapture;
		CHECK(Cube->NeedsLoadForTargetPlatform(Platform) == ReflectionCaptureFormats.Contains(FName("EncodedHDR")));
		Cube->MarkAsGarbage();
	}

	SECTION("A mip's quality level is the lowest one whose group size takes the mip")
	{
		int32 MaxSizes[4];
		UE::TargetPlatformQueries::GetLODSettings(*Platform).GetTextureLODGroup(TEXTUREGROUP_World).ComputeMaxSizesForQualityLevels(MaxSizes);
		for (const int32 MipSize : { 1, 64, 8192, 1 << 15 })
		{
			INFO(MipSize);
			const int32 QualityLevel = BuildHost->GetMipQualityLevel(*Platform, TEXTUREGROUP_World, MipSize, 1);
			const int32 NumLowerLevels = QualityLevel == INDEX_NONE ? UE_ARRAY_COUNT(MaxSizes) : QualityLevel;
			for (int32 LowerLevel = 0; LowerLevel < NumLowerLevels; ++LowerLevel)
			{
				CHECK(MaxSizes[LowerLevel] < MipSize);
			}
			if (QualityLevel != INDEX_NONE)
			{
				CHECK(MaxSizes[QualityLevel] >= MipSize);
			}
		}
	}

	Texture->MarkAsGarbage();
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
