// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A toon profile without Engine: its types keep their /Script/Engine paths, its settings default to working ramps, it reaches the
// atlas only through the toon profile host, and a material's cached data reads its parameter back typed.

#if WITH_LOW_LEVEL_TESTS

#include "Algo/Count.h"
#include "Engine/IToonProfileHost.h"
#include "Engine/ToonProfile.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameters.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "UObject/GarbageCollection.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::RenderAssets::Tests
{

namespace
{
	/** Records what a toon profile asks of its host, which is all a toon profile reaches above RenderAssets. */
	class FRecordingToonProfileHost final : public IToonProfileHost
	{
	public:
		TArray<const UToonProfile*> Changed;
		TArray<const UToonProfile*> Destroyed;

#if WITH_EDITOR
		virtual void OnProfileChanged(const UToonProfile& Profile) override { Changed.Add(&Profile); }
#endif
		virtual void OnProfileDestroyed(const UToonProfile& Profile) override { Destroyed.Add(&Profile); }
	};
}

TEST_CASE("RenderAssets::ToonProfile::Lifecycle", "[RenderAssets][ToonProfile]")
{
	// Create the global referencer before garbage collection locks the object tables.
	FGCObject::StaticInit();

	SECTION("The types keep their /Script/Engine paths, so saved assets and string references still resolve")
	{
		CHECK(UToonProfile::StaticClass()->GetPathName() == TEXT("/Script/Engine.ToonProfile"));
		CHECK(FToonProfileStruct::StaticStruct()->GetPathName() == TEXT("/Script/Engine.ToonProfileStruct"));
		CHECK(StaticEnum<EToonProfileSpecularIndirectReflectionCubemapTextureMode>()->GetPathName() == TEXT("/Script/Engine.EToonProfileSpecularIndirectReflectionCubemapTextureMode"));
	}

	SECTION("A new profile has stepped diffuse and specular ramps and a regular, supported shadow")
	{
		const FToonProfileStruct Settings;
		CHECK(Settings.DiffuseRamp.ColorCurves[0].GetNumKeys() == 9);
		CHECK(Settings.DiffuseRamp.ColorCurves[0].Eval(0.5f) == 0.25f);
		CHECK(Settings.SpecularRamp.ColorCurves[0].Eval(0.5f) == 0.0f);
		CHECK(Settings.SpecularRamp.ColorCurves[0].Eval(1.0f) == 1.0f);
		CHECK(Settings.ShadowHatchingPatternDistributionRamp.GetRichCurveConst()->GetNumKeys() == 2);
		CHECK(Settings.ShadowExtinctionCoefficient == 10.0f);
		CHECK(Settings.ShadowColor == FLinearColor::Black);

		// Unified diffuse evaluation (r.Substrate.Experimental.ToonUnifiedDiffuse) never renders the shadow color; otherwise
		// the diffuse ramp decides.
		const IConsoleVariable* UnifiedDiffuse = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Substrate.Experimental.ToonUnifiedDiffuse"));
		const bool bUnifiedDiffuse = UnifiedDiffuse && UnifiedDiffuse->GetInt() > 0;
		CHECK(Settings.IsShadowColorSupported() == !bUnifiedDiffuse);
		FToonProfileStruct ShadowInRamp;
		ShadowInRamp.bDiffuseRampIncludeShadow = 1;
		CHECK_FALSE(ShadowInRamp.IsShadowColorSupported());
	}

	SECTION("A duplicated profile gets its own Guid, so the atlas tells the two apart")
	{
		TStrongObjectPtr<UToonProfile> Profile(NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient));
		Profile->Guid = FGuid::NewGuid();
		TStrongObjectPtr<UToonProfile> Copy(DuplicateObject(Profile.Get(), GetTransientPackage()));
		REQUIRE(Copy);
		CHECK(Copy->Guid.IsValid());
		CHECK(Copy->Guid != Profile->Guid);
	}

	SECTION("Without Engine the default host takes changes and destruction, and there is no atlas to update")
	{
		UToonProfile* Profile = NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient);
#if WITH_EDITOR
		FPropertyChangedEvent ChangedEvent(nullptr);
		Profile->PostEditChangeProperty(ChangedEvent);
#endif
		Profile->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
	}

	SECTION("A host is told of edits and of destruction")
	{
		FRecordingToonProfileHost Host;
		SetToonProfileHost(&Host);
		ON_SCOPE_EXIT { SetToonProfileHost(nullptr); };

		UToonProfile* Profile = NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient);
#if WITH_EDITOR
		FPropertyChangedEvent ChangedEvent(nullptr);
		Profile->PostEditChangeProperty(ChangedEvent);
		REQUIRE(Host.Changed.Num() == 1);
		CHECK(Host.Changed[0] == Profile);
#endif

		// The collector may also destroy unrelated profiles while the host is installed.
		NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient)->MarkAsGarbage();
		const UToonProfile* const ProfileAddress = Profile;
		Profile->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge*/ true);
		CHECK(Algo::Count(Host.Destroyed, ProfileAddress) == 1);
	}

	SECTION("A material's cached data reads a toon profile parameter back as the profile")
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		TStrongObjectPtr<UToonProfile> Profile(NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient));

		const FMaterialParameterInfo Toon(FName(TEXT("Toon")));
		FMaterialCachedExpressionData Data;
		Data.RuntimeEntries[(int32)EMaterialParameterType::ToonProfile].ParameterInfoSet.Add(Toon);
		Data.ToonProfileValues.Add(Profile.Get());

		FMaterialParameterMetadata Result;
		REQUIRE(Data.GetParameterValue(EMaterialParameterType::ToonProfile, FMemoryImageMaterialParameterInfo(Toon), Result, *Material));
		CHECK(Result.Value.Type == EMaterialParameterType::ToonProfile);
		CHECK(Result.Value.ToonProfile == Profile.Get());
	}
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
