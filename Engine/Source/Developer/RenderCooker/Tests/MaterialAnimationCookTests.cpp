// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// An animated material in the cooker process without Engine: its time and sine expressions load with their classes, and the
// cook compiles the graph with them.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "MaterialCookFixture.h"
#include "Materials/IMaterialCookHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionPanner.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionTime.h"
#include "Misc/OutputDevice.h"
#include "Misc/ScopeLock.h"
#include "RenderCookerTestShaders.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests::MaterialAnimationCook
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

// A class the cooker cannot load is dropped from the graph with only a warning, so the material would cook with its roughness
// unconnected and never animate. The saved expressions must come back, connected, and the cook must accept them.
TEST_CASE("RenderCooker::MaterialAnimationCook::A material animated by time and sine loads and cooks without Engine", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("M_Animated"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("M_Animated"));
	REQUIRE(Material);

	UMaterialExpressionTime* Time = NewObject<UMaterialExpressionTime>(Material, TEXT("Time"));
	Time->bIgnorePause = true;
	UMaterialExpressionSine* Sine = NewObject<UMaterialExpressionSine>(Material, TEXT("Sine"));
	Sine->Period = 4.f;
	Sine->Input.Connect(0, Time);
	UMaterialExpressionPanner* Panner = NewObject<UMaterialExpressionPanner>(Material, TEXT("Panner"));
	Panner->SpeedX = 0.5f;
	Panner->Time.Connect(0, Time);
	UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
	REQUIRE(EditorOnlyData);
	EditorOnlyData->ExpressionCollection.Expressions = { Time, Sine, Panner };
	EditorOnlyData->Roughness.Connect(0, Sine);

	UMaterial* Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_Animated"));
	REQUIRE(Loaded);
	CHECK(Loaded->GetPartial<FMaterialBuildData>().GetExpressions().Num() == 3);
	UMaterialExpressionTime* LoadedTime = FindObject<UMaterialExpressionTime>(Loaded, TEXT("Time"));
	UMaterialExpressionSine* LoadedSine = FindObject<UMaterialExpressionSine>(Loaded, TEXT("Sine"));
	UMaterialExpressionPanner* LoadedPanner = FindObject<UMaterialExpressionPanner>(Loaded, TEXT("Panner"));
	REQUIRE(LoadedTime);
	REQUIRE(LoadedSine);
	REQUIRE(LoadedPanner);
	CHECK(LoadedTime->bIgnorePause);
	CHECK(LoadedSine->Period == 4.f);
	CHECK(LoadedSine->Input.Expression == LoadedTime);
	CHECK(LoadedPanner->SpeedX == 0.5f);
	CHECK(LoadedPanner->Time.Expression == LoadedTime);
	CHECK(Loaded->GetEditorOnlyData()->Roughness.Expression == LoadedSine);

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

} // namespace UE::Cook::Tests::MaterialAnimationCook

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
