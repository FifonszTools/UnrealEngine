// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A textured material in the cooker process without Engine: its texture coordinate and texture sample expressions load with
// their classes, and the cook compiles the graph with them.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "MaterialCookFixture.h"
#include "Materials/IMaterialCookHost.h"
#include "Materials/Material.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Misc/OutputDevice.h"
#include "Misc/ScopeLock.h"
#include "RenderCookerTestShaders.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests::MaterialTextureCook
{
namespace
{

// Collects the error lines logged while it lives.
class FErrorLines final : public FOutputDevice
{
public:
	FErrorLines()
	{
		// Lines queued before it lives belong to earlier work.
		GLog->FlushThreadedLogs();
		GLog->AddOutputDevice(this);
	}

	virtual ~FErrorLines() override
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		if ((Verbosity & ELogVerbosity::VerbosityMask) == ELogVerbosity::Error)
		{
			FScopeLock Lock(&Mutex);
			Lines.Add(Text);
		}
	}

	virtual bool CanBeUsedOnAnyThread() const override
	{
		return true;
	}

	TArray<FString> Get() const
	{
		GLog->FlushThreadedLogs();
		FScopeLock Lock(&Mutex);
		return Lines;
	}

private:
	mutable FCriticalSection Mutex;
	TArray<FString> Lines;
};

} // namespace

TEST_CASE("RenderCooker::MaterialTextureCook::A textured material loads and cooks without Engine", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("M_Textured"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("M_Textured"));
	REQUIRE(Material);

	// Base color samples a texture of the package at the second UV channel, tiled.
	UTexture2D* Texture = NewObject<UTexture2D>(Package, TEXT("T_Color"), RF_Public);
	Texture->SRGB = true;
	UMaterialExpressionTextureCoordinate* Coordinate = NewObject<UMaterialExpressionTextureCoordinate>(Material, TEXT("Coordinate"));
	Coordinate->CoordinateIndex = 1;
	Coordinate->UTiling = 2.f;
	UMaterialExpressionTextureSample* Sample = NewObject<UMaterialExpressionTextureSample>(Material, TEXT("Sample"));
	Sample->Texture = Texture;
	Sample->SamplerType = SAMPLERTYPE_Color;
	Sample->Coordinates.Connect(0, Coordinate);
	Sample->MipValueMode = TMVM_MipLevel;
	Sample->ConstMipValue = 2;
	UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
	REQUIRE(EditorOnlyData);
	EditorOnlyData->ExpressionCollection.Expressions = { Coordinate, Sample };
	EditorOnlyData->BaseColor.Connect(0, Sample);

	UMaterial* Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_Textured"));
	REQUIRE(Loaded);
	CHECK(Loaded->GetPartial<FMaterialBuildData>().GetExpressions().Num() == 2);
	UMaterialExpressionTextureCoordinate* LoadedCoordinate = FindObject<UMaterialExpressionTextureCoordinate>(Loaded, TEXT("Coordinate"));
	UMaterialExpressionTextureSample* LoadedSample = FindObject<UMaterialExpressionTextureSample>(Loaded, TEXT("Sample"));
	REQUIRE(LoadedCoordinate);
	REQUIRE(LoadedSample);
	CHECK(LoadedSample->Texture == FindObject<UTexture2D>(Loaded->GetPackage(), TEXT("T_Color")));
	CHECK(LoadedSample->Texture != nullptr);
	CHECK(LoadedSample->SamplerType == SAMPLERTYPE_Color);
	CHECK(LoadedCoordinate->CoordinateIndex == 1);
	CHECK(LoadedCoordinate->UTiling == 2.f);
	CHECK(LoadedSample->Coordinates.Expression == LoadedCoordinate);
	CHECK(LoadedSample->MipValueMode == TMVM_MipLevel);
	CHECK(LoadedSample->ConstMipValue == 2);
	CHECK(Loaded->GetEditorOnlyData()->BaseColor.Expression == LoadedSample);

	// The cook starts compiling the graph without an error and caches its resources.
	UE::Materials::IMaterialCookHost& Host = UE::Materials::GetMaterialCookHost();
	const ITargetPlatform* TargetPlatform = GetTestTargetPlatform();
	REQUIRE(TargetPlatform);
	FErrorLines Errors;
	Host.Material_BeginCacheForCookedPlatformData(*Loaded, TargetPlatform);
	INFO(TCHAR_TO_UTF8(*FString::Join(Errors.Get(), TEXT("\n"))));
	CHECK(Errors.Get().IsEmpty());
	TArray<const FMaterialResource*, TInlineAllocator<4>> Resources;
	Host.GetCookedCacheMaterialResources(*Loaded, Resources);
	CHECK_FALSE(Resources.IsEmpty());
	Host.Material_ClearAllCachedCookedPlatformData(*Loaded);
}

} // namespace UE::Cook::Tests::MaterialTextureCook

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
