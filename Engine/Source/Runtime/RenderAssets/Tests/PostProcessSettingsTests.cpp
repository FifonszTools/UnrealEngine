// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The post-process settings without Engine: their types resolve at /Script/Engine, and the settings'
// constructors start from the auto exposure project defaults registered beside them.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/PostProcessSettings.h"
#include "Engine/PostProcessSettingsConsoleVariables.h"
#include "Engine/PostProcessSettingsTypes.h"
#include "TestHarness.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::PostProcessSettings::TypesKeepEnginePath", "[RenderAssets][PostProcessSettings]")
{
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.PostProcessSettings")) == FPostProcessSettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.CameraExposureSettings")) == FCameraExposureSettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.WeightedBlendables")) == FWeightedBlendables::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.WeightedBlendable")) == FWeightedBlendable::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/RenderAssets.PostProcessSettings")) == nullptr);

	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EAutoExposureMethod")) == StaticEnum<EAutoExposureMethod>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EDynamicGlobalIlluminationMethod")) == StaticEnum<EDynamicGlobalIlluminationMethod::Type>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EReflectionMethod")) == StaticEnum<EReflectionMethod::Type>());

	// Properties are bound to the /Script/Engine types
	const FStructProperty* BlendablesProperty = CastField<FStructProperty>(FPostProcessSettings::StaticStruct()->FindPropertyByName(TEXT("WeightedBlendables")));
	REQUIRE(BlendablesProperty);
	CHECK(BlendablesProperty->Struct == FWeightedBlendables::StaticStruct());
}

// Sets a console variable by code for the test's scope and puts its value back afterwards
template<typename T>
struct FScopedConsoleVariableValue
{
	FScopedConsoleVariableValue(TAutoConsoleVariable<T>& InVariable, T Value)
		: Variable(InVariable)
		, OldValue(InVariable.GetValueOnAnyThread())
	{
		Variable->Set(Value, ECVF_SetByCode);
	}

	~FScopedConsoleVariableValue()
	{
		Variable->Set(OldValue, ECVF_SetByCode);
	}

	TAutoConsoleVariable<T>& Variable;
	T OldValue;
};

TEST_CASE("RenderAssets::PostProcessSettings::ConstructorReadsAutoExposureDefaults", "[RenderAssets][PostProcessSettings]")
{
	{
		FScopedConsoleVariableValue<float> Bias(CVarDefaultAutoExposureBias, 2.5f);
		FScopedConsoleVariableValue<int32> Extended(CVarDefaultAutoExposureExtendDefaultLuminanceRange, 1);

		const FPostProcessSettings Settings;
		CHECK(Settings.AutoExposureBias == 2.5f);
		CHECK(Settings.AutoExposureMinBrightness == -10.0f);
		CHECK(Settings.AutoExposureMaxBrightness == 20.0f);
		CHECK(Settings.HistogramLogMin == -10.0f);
		CHECK(Settings.HistogramLogMax == 20.0f);

		const FCameraExposureSettings Exposure;
		CHECK(Exposure.Bias == 2.5f);
		CHECK(Exposure.MinBrightness == -10.0f);
		CHECK(Exposure.MaxBrightness == 20.0f);
	}

	{
		FScopedConsoleVariableValue<float> Bias(CVarDefaultAutoExposureBias, -1.0f);
		FScopedConsoleVariableValue<int32> Extended(CVarDefaultAutoExposureExtendDefaultLuminanceRange, 0);

		const FPostProcessSettings Settings;
		CHECK(Settings.AutoExposureBias == -1.0f);
		CHECK(Settings.AutoExposureMinBrightness == 0.03f);
		CHECK(Settings.AutoExposureMaxBrightness == 8.0f);
		CHECK(Settings.HistogramLogMin == -8.0f);
		CHECK(Settings.HistogramLogMax == 4.0f);

		const FCameraExposureSettings Exposure;
		CHECK(Exposure.Bias == -1.0f);
		CHECK(Exposure.MinBrightness == 0.03f);
		CHECK(Exposure.MaxBrightness == 8.0f);
	}
}

TEST_CASE("RenderAssets::PostProcessSettings::ConsoleVariableNames", "[RenderAssets][PostProcessSettings]")
{
	IConsoleVariable* Bias = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DefaultFeature.AutoExposure.Bias"));
	CHECK(Bias == CVarDefaultAutoExposureBias.AsVariable());
	IConsoleVariable* Extended = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange"));
	CHECK(Extended == CVarDefaultAutoExposureExtendDefaultLuminanceRange.AsVariable());
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
