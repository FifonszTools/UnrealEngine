// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The value types a material instance keeps its static permutation in: static parameter sets, layer stacks and the
// overrides of base material properties. How they compare, key, save and load, without Engine.

#if WITH_LOW_LEVEL_TESTS

#include "Hash/xxhash.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceBasePropertyOverrides.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameters.h"
#include "MaterialStaticParameterTestTypes.h"
#include "Misc/StringBuilder.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "StaticParameterSet.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::RenderAssets::Tests::MaterialStaticParameterTypes
{

FStaticSwitchParameter MakeSwitch(const TCHAR* Name, bool bValue, const FGuid& Guid)
{
	return FStaticSwitchParameter(FMaterialParameterInfo(Name), bValue, /*bOverride*/ true, Guid);
}

/** Saves Source with tagged properties and loads the result into Target, as an uncooked package would. */
template<typename SourceType, typename TargetType>
void SaveAndLoad(const SourceType& Source, TargetType& Target)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	FObjectAndNameAsStringProxyArchive SaveArchive(Writer, /*bInLoadIfFindFails*/ false);
	SourceType::StaticStruct()->SerializeItem(SaveArchive, const_cast<SourceType*>(&Source), nullptr);

	FMemoryReader Reader(Bytes);
	FObjectAndNameAsStringProxyArchive LoadArchive(Reader, /*bInLoadIfFindFails*/ false);
	LoadArchive.SetCustomVersions(SaveArchive.GetCustomVersions());
	TargetType::StaticStruct()->SerializeItem(LoadArchive, &Target, nullptr);
}

TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Static parameter sets compare by value", "[RenderAssets][MaterialStaticParameterTypes]")
{
	const FGuid First = FGuid::NewGuid();
	const FGuid Second = FGuid::NewGuid();

	FStaticParameterSet Set;
	CHECK(Set.IsEmpty());
	Set.StaticSwitchParameters.Add(MakeSwitch(TEXT("UseDetail"), true, First));
	Set.StaticSwitchParameters.Add(MakeSwitch(TEXT("UseWind"), false, Second));
#if WITH_EDITORONLY_DATA
	Set.EditorOnly.StaticComponentMaskParameters.Emplace(FMaterialParameterInfo(TEXT("Mask")), true, false, true, false, true, FGuid::NewGuid());
#endif
	CHECK_FALSE(Set.IsEmpty());

	FStaticParameterSet Copy(Set);
	CHECK((Copy == Set));
	CHECK(Copy.Equivalent(Set));

	SECTION("Order matters to equality, not to equivalence")
	{
		Swap(Copy.StaticSwitchParameters[0], Copy.StaticSwitchParameters[1]);
		CHECK((Copy != Set));
		CHECK(Copy.Equivalent(Set));
		CHECK(Set.Equivalent(Copy));
	}

	SECTION("A different value, override or expression differs")
	{
		Copy.StaticSwitchParameters[1].Value = true;
		CHECK((Copy != Set));
		CHECK_FALSE(Copy.Equivalent(Set));

		Copy = Set;
		Copy.StaticSwitchParameters[1].bOverride = false;
		CHECK((Copy != Set));

		Copy = Set;
		Copy.StaticSwitchParameters[1].ExpressionGUID = FGuid::NewGuid();
		CHECK((Copy != Set));
	}

	SECTION("A different number of parameters differs")
	{
		Copy.StaticSwitchParameters.Pop();
		CHECK((Copy != Set));
		CHECK_FALSE(Copy.Equivalent(Set));
	}

#if WITH_EDITORONLY_DATA
	SECTION("Editor-only parameters count")
	{
		Copy.EditorOnly.StaticComponentMaskParameters[0].G = true;
		CHECK((Copy != Set));
		CHECK_FALSE(Copy.Equivalent(Set));

		Copy = Set;
		Copy.EditorOnly.TerrainLayerWeightParameters.Emplace(TEXT("Grass"), 0);
		CHECK((Copy != Set));
		CHECK_FALSE(Copy.Equivalent(Set));
	}
#endif

	SECTION("A layer stack counts only when the set has one")
	{
		TStrongObjectPtr<UMaterialFunction> Layer(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
		REQUIRE(Layer);

		// Without the flag, a different stack still compares equal.
		Copy.MaterialLayers.Layers.Add(Layer.Get());
		CHECK((Copy == Set));

		Copy.bHasMaterialLayers = true;
		CHECK((Copy != Set));
		CHECK_FALSE(Copy.Equivalent(Set));

		Set.bHasMaterialLayers = true;
		CHECK((Copy != Set));
		Set.MaterialLayers.Layers.Add(Layer.Get());
		CHECK((Copy == Set));

#if WITH_EDITORONLY_DATA
		// Assigning copies the editor-only part of the stack only with the flag.
		Set.EditorOnly.MaterialLayers.LayerStates = { true };
		FStaticParameterSet Assigned;
		Assigned = Set;
		CHECK((Assigned.EditorOnly.MaterialLayers.LayerStates == TArray<bool>{ true }));
		Set.bHasMaterialLayers = false;
		FStaticParameterSet AssignedWithoutLayers;
		AssignedWithoutLayers = Set;
		CHECK(AssignedWithoutLayers.EditorOnly.MaterialLayers.LayerStates.IsEmpty());
#endif
	}
}

#if WITH_EDITORONLY_DATA
TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Static parameter values set into a set", "[RenderAssets][MaterialStaticParameterTypes]")
{
	const FMaterialParameterInfo Switch(TEXT("UseDetail"));
	const FMaterialParameterInfo Mask(TEXT("Mask"));
	const FGuid SwitchGuid = FGuid::NewGuid();
	FStaticParameterSet Set;

	SECTION("Setting a value adds the parameter as an override, then updates it")
	{
		FMaterialParameterMetadata Meta(FMaterialParameterValue(true));
		Meta.ExpressionGuid = SwitchGuid;
		Set.SetParameterValue(Switch, Meta);
		REQUIRE(Set.StaticSwitchParameters.Num() == 1);
		CHECK(Set.StaticSwitchParameters[0].Value);
		CHECK(Set.StaticSwitchParameters[0].bOverride);
		CHECK((Set.StaticSwitchParameters[0].ExpressionGUID == SwitchGuid));

		// The second value finds the parameter by its info and keeps the expression it came from.
		FMaterialParameterMetadata Update(FMaterialParameterValue(false));
		Update.ExpressionGuid = FGuid::NewGuid();
		Set.StaticSwitchParameters[0].bOverride = false;
		Set.SetParameterValue(Switch, Update);
		REQUIRE(Set.StaticSwitchParameters.Num() == 1);
		CHECK_FALSE(Set.StaticSwitchParameters[0].Value);
		CHECK(Set.StaticSwitchParameters[0].bOverride);
		CHECK((Set.StaticSwitchParameters[0].ExpressionGUID == SwitchGuid));

		Set.SetParameterValue(Mask, FMaterialParameterMetadata(FMaterialParameterValue(true, false, false, true)));
		Set.SetParameterValue(Mask, FMaterialParameterMetadata(FMaterialParameterValue(false, true, false, true)));
		REQUIRE(Set.EditorOnly.StaticComponentMaskParameters.Num() == 1);
		const FStaticComponentMaskParameter& MaskParameter = Set.EditorOnly.StaticComponentMaskParameters[0];
		CHECK_FALSE(MaskParameter.R);
		CHECK(MaskParameter.G);
		CHECK_FALSE(MaskParameter.B);
		CHECK(MaskParameter.A);
		CHECK(MaskParameter.bOverride);
	}

	SECTION("Adding parameters of a type replaces them, and leaves out dynamic switches")
	{
		Set.StaticSwitchParameters.Add(MakeSwitch(TEXT("Stale"), true, FGuid::NewGuid()));

		FMaterialParameterMetadata Static(FMaterialParameterValue(true));
		Static.bOverride = true;
		Static.ExpressionGuid = SwitchGuid;
		FMaterialParameterMetadata Dynamic(FMaterialParameterValue(true));
		Dynamic.bDynamicSwitchParameter = true;
		TMap<FMaterialParameterInfo, FMaterialParameterMetadata> Switches;
		Switches.Add(Switch, Static);
		Switches.Add(FMaterialParameterInfo(TEXT("Dynamic")), Dynamic);
		Set.AddParametersOfType(EMaterialParameterType::StaticSwitch, Switches);

		REQUIRE(Set.StaticSwitchParameters.Num() == 1);
		CHECK((Set.StaticSwitchParameters[0].ParameterInfo == Switch));
		CHECK(Set.StaticSwitchParameters[0].Value);
		CHECK(Set.StaticSwitchParameters[0].bOverride);
		CHECK((Set.StaticSwitchParameters[0].ExpressionGUID == SwitchGuid));

		TMap<FMaterialParameterInfo, FMaterialParameterMetadata> Masks;
		Masks.Add(Mask, FMaterialParameterMetadata(FMaterialParameterValue(true, true, false, false)));
		Set.AddParametersOfType(EMaterialParameterType::StaticComponentMask, Masks);
		REQUIRE(Set.EditorOnly.StaticComponentMaskParameters.Num() == 1);
		CHECK(Set.EditorOnly.StaticComponentMaskParameters[0].R);
		CHECK(Set.EditorOnly.StaticComponentMaskParameters[0].G);
		CHECK_FALSE(Set.EditorOnly.StaticComponentMaskParameters[0].B);
		CHECK_FALSE(Set.EditorOnly.StaticComponentMaskParameters[0].bOverride);
	}
}
#endif // WITH_EDITORONLY_DATA

TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Static parameters key and hash by value", "[RenderAssets][MaterialStaticParameterTypes]")
{
	const FStaticSwitchParameter Switch = MakeSwitch(TEXT("UseDetail"), true, FGuid::NewGuid());

	const auto KeyOf = [](const auto& Parameter)
	{
		TUtf8StringBuilder<256> Key;
		Parameter.AppendKeyString(Key);
		return FString(Key.ToView());
	};
	const auto HashOf = [](const auto& Parameter)
	{
		FXxHash64Builder Builder;
		Parameter.UpdateHash(Builder);
		return Builder.Finalize().Hash;
	};

	// The same parameter keys and hashes the same; every field of a switch changes both.
	FStaticSwitchParameter Same = Switch;
	CHECK(KeyOf(Same) == KeyOf(Switch));
	CHECK(HashOf(Same) == HashOf(Switch));
	CHECK_FALSE(KeyOf(Switch).IsEmpty());

	FStaticSwitchParameter OtherValue = Switch;
	OtherValue.Value = false;
	CHECK(KeyOf(OtherValue) != KeyOf(Switch));
	CHECK(HashOf(OtherValue) != HashOf(Switch));

	FStaticSwitchParameter OtherOverride = Switch;
	OtherOverride.bOverride = false;
	CHECK(KeyOf(OtherOverride) != KeyOf(Switch));
	CHECK(HashOf(OtherOverride) != HashOf(Switch));

	FStaticSwitchParameter OtherName = Switch;
	OtherName.ParameterInfo.Name = TEXT("UseWind");
	CHECK(KeyOf(OtherName) != KeyOf(Switch));
	CHECK(HashOf(OtherName) != HashOf(Switch));

	FStaticSwitchParameter OtherExpression = Switch;
	OtherExpression.ExpressionGUID = FGuid::NewGuid();
	CHECK(KeyOf(OtherExpression) != KeyOf(Switch));
	CHECK(HashOf(OtherExpression) != HashOf(Switch));

	// Each channel of a component mask is part of its key.
	const FStaticComponentMaskParameter Mask(FMaterialParameterInfo(TEXT("Mask")), true, false, false, false, true, FGuid::NewGuid());
	FStaticComponentMaskParameter OtherMask = Mask;
	OtherMask.A = true;
	CHECK(KeyOf(OtherMask) != KeyOf(Mask));
	CHECK(HashOf(OtherMask) != HashOf(Mask));

	// A terrain layer weight keys by its layer and weightmap only.
	const FStaticTerrainLayerWeightParameter Weight(TEXT("Grass"), 1, /*bWeightBasedBlend*/ true);
	FStaticTerrainLayerWeightParameter OtherBlend(TEXT("Grass"), 1, /*bWeightBasedBlend*/ false);
	CHECK(KeyOf(OtherBlend) == KeyOf(Weight));
	FStaticTerrainLayerWeightParameter OtherWeightmap(TEXT("Grass"), 2, /*bWeightBasedBlend*/ true);
	CHECK(KeyOf(OtherWeightmap) != KeyOf(Weight));
}

TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Static parameters save and load", "[RenderAssets][MaterialStaticParameterTypes]")
{
	TStrongObjectPtr<UMaterialFunction> Layer(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Blend(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Layer);
	REQUIRE(Blend);

	SECTION("A switch parameter, in its binary form")
	{
		FStaticSwitchParameter Switch = MakeSwitch(TEXT("UseDetail"), true, FGuid::NewGuid());
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		Writer << Switch;

		FStaticSwitchParameter Loaded;
		FMemoryReader Reader(Bytes);
		Reader.SetCustomVersions(Writer.GetCustomVersions());
		Reader << Loaded;
		CHECK((Loaded == Switch));
	}

	SECTION("A set, with tagged properties")
	{
		FStaticParameterSet Set;
		Set.StaticSwitchParameters.Add(MakeSwitch(TEXT("UseDetail"), true, FGuid::NewGuid()));
		Set.bHasMaterialLayers = true;
		Set.MaterialLayers.Layers = { Layer.Get(), Layer.Get() };
		Set.MaterialLayers.Blends = { Blend.Get() };
#if WITH_EDITORONLY_DATA
		Set.EditorOnly.StaticComponentMaskParameters.Emplace(FMaterialParameterInfo(TEXT("Mask")), true, false, true, false, true, FGuid::NewGuid());
		Set.EditorOnly.TerrainLayerWeightParameters.Emplace(TEXT("Grass"), 3);
		Set.EditorOnly.MaterialLayers.LayerStates = { true, false };
		Set.EditorOnly.MaterialLayers.LayerGuids = { FMaterialLayersFunctions::BackgroundGuid, FGuid::NewGuid() };
		Set.EditorOnly.MaterialLayers.LayerLinkStates = { EMaterialLayerLinkState::LinkedToParent, EMaterialLayerLinkState::NotFromParent };
#endif

		FStaticParameterSet Loaded;
		SaveAndLoad(Set, Loaded);
		CHECK((Loaded == Set));
#if WITH_EDITORONLY_DATA
		CHECK((Loaded.EditorOnly.MaterialLayers.LayerGuids == Set.EditorOnly.MaterialLayers.LayerGuids));
		REQUIRE(Loaded.EditorOnly.TerrainLayerWeightParameters.Num() == 1);
		CHECK(Loaded.EditorOnly.TerrainLayerWeightParameters[0].WeightmapIndex == 3);
#endif
	}

#if WITH_EDITORONLY_DATA
	SECTION("A set saved with the whole layer stack under its runtime name")
	{
		// The editor-only part of the stack moves to the set's editor-only data as it loads.
		FMaterialStaticParameterLegacyTestSet Legacy;
		Legacy.bHasMaterialLayers = true;
		Legacy.MaterialLayers.Layers = { Layer.Get(), Layer.Get() };
		Legacy.MaterialLayers.Blends = { Blend.Get() };
		Legacy.MaterialLayers.EditorOnly.LayerStates = { true, false };
		Legacy.MaterialLayers.EditorOnly.LayerGuids = { FMaterialLayersFunctions::BackgroundGuid, FGuid::NewGuid() };
		Legacy.MaterialLayers.EditorOnly.LayerLinkStates = { EMaterialLayerLinkState::NotFromParent, EMaterialLayerLinkState::NotFromParent };

		FStaticParameterSet Loaded;
		SaveAndLoad(Legacy, Loaded);
		CHECK(Loaded.bHasMaterialLayers);
		CHECK((Loaded.MaterialLayers == Legacy.MaterialLayers.GetRuntime()));
		CHECK((Loaded.EditorOnly.MaterialLayers == Legacy.MaterialLayers.EditorOnly));
		CHECK((Loaded.EditorOnly.MaterialLayers.LayerGuids == Legacy.MaterialLayers.EditorOnly.LayerGuids));
	}
#endif
}

TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Layer stacks", "[RenderAssets][MaterialStaticParameterTypes]")
{
	TStrongObjectPtr<UMaterialFunction> Layer(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> OtherLayer(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Layer);
	REQUIRE(OtherLayer);

	FMaterialLayersFunctions Stack;
	CHECK(Stack.IsEmpty());
	Stack.Layers = { Layer.Get(), Layer.Get(), Layer.Get() };
	Stack.Blends = { OtherLayer.Get(), OtherLayer.Get() };
	CHECK_FALSE(Stack.IsEmpty());

	SECTION("Equality")
	{
		FMaterialLayersFunctions Copy = Stack;
		CHECK((Copy == Stack));

		Copy.Blends[1] = Layer.Get();
		CHECK((Copy != Stack));
		CHECK(Copy.GetRuntime() != Stack.GetRuntime());

#if WITH_EDITORONLY_DATA
		// Visibility, links and deleted parent layers count; names, guids and relative restrictions don't.
		Copy = Stack;
		Copy.EditorOnly.LayerNames = { FText::FromString(TEXT("Base")) };
		Copy.EditorOnly.LayerGuids = { FGuid::NewGuid() };
		Copy.EditorOnly.RestrictToLayerRelatives = { true };
		Copy.EditorOnly.RestrictToBlendRelatives = { true };
		CHECK((Copy == Stack));

		Copy.EditorOnly.LayerStates = { false };
		CHECK((Copy != Stack));
		CHECK(Copy.GetRuntime() == Stack.GetRuntime());

		Copy = Stack;
		Copy.EditorOnly.LayerLinkStates = { EMaterialLayerLinkState::UnlinkedFromParent };
		CHECK((Copy != Stack));

		Copy = Stack;
		Copy.EditorOnly.DeletedParentLayerGuids = { FGuid::NewGuid() };
		CHECK((Copy != Stack));
#endif

		Copy = Stack;
		Copy.Empty();
		CHECK(Copy.IsEmpty());
		CHECK(Copy.Blends.IsEmpty());
	}

	SECTION("Save and load")
	{
#if WITH_EDITORONLY_DATA
		Stack.EditorOnly.LayerStates = { true, false, true };
		Stack.EditorOnly.LayerNames = { FText::FromString(TEXT("Base")), FText::FromString(TEXT("Moss")), FText::FromString(TEXT("Snow")) };
		Stack.EditorOnly.LayerGuids = { FMaterialLayersFunctions::BackgroundGuid, FGuid::NewGuid(), FGuid::NewGuid() };
		Stack.EditorOnly.LayerLinkStates = { EMaterialLayerLinkState::LinkedToParent, EMaterialLayerLinkState::UnlinkedFromParent, EMaterialLayerLinkState::NotFromParent };
#endif

		FMaterialLayersFunctions Loaded;
		SaveAndLoad(Stack, Loaded);
		CHECK((Loaded == Stack));
#if WITH_EDITORONLY_DATA
		CHECK((Loaded.EditorOnly.LayerGuids == Stack.EditorOnly.LayerGuids));
		REQUIRE(Loaded.EditorOnly.LayerNames.Num() == 3);
		CHECK(Loaded.EditorOnly.LayerNames[1].ToString() == TEXT("Moss"));
#endif
	}

#if WITH_EDITORONLY_DATA
	SECTION("A stack saved without layer guids gets deterministic ones")
	{
		// Loading the same old data twice gives the same guids, so child materials saved against them keep matching.
		FMaterialLayersFunctions Loaded;
		SaveAndLoad(Stack, Loaded);
		REQUIRE(Loaded.EditorOnly.LayerGuids.Num() == 3);
		CHECK((Loaded.EditorOnly.LayerGuids[0] == FMaterialLayersFunctions::BackgroundGuid));
		CHECK((Loaded.EditorOnly.LayerGuids[1] == FGuid(3u, 0u, 0u, 1u)));
		CHECK((Loaded.EditorOnly.LayerGuids[2] == FGuid(3u, 0u, 0u, 2u)));
		CHECK((Loaded.EditorOnly.LayerLinkStates == TArray<EMaterialLayerLinkState>{ EMaterialLayerLinkState::Uninitialized, EMaterialLayerLinkState::Uninitialized, EMaterialLayerLinkState::Uninitialized }));

		FMaterialLayersFunctions LoadedAgain;
		SaveAndLoad(Stack, LoadedAgain);
		CHECK((LoadedAgain.EditorOnly.LayerGuids == Loaded.EditorOnly.LayerGuids));

		// Guids that don't match the layers are replaced the same way.
		Stack.EditorOnly.LayerGuids = { FGuid::NewGuid() };
		Stack.EditorOnly.LayerLinkStates = { EMaterialLayerLinkState::NotFromParent };
		FMaterialLayersFunctions Mismatched;
		SaveAndLoad(Stack, Mismatched);
		CHECK((Mismatched.EditorOnly.LayerGuids == Loaded.EditorOnly.LayerGuids));
	}
#endif
}

TEST_CASE("RenderAssets::MaterialStaticParameterTypes::Base property overrides", "[RenderAssets][MaterialStaticParameterTypes]")
{
	const FMaterialInstanceBasePropertyOverrides Defaults;
	CHECK_FALSE(Defaults.HasPermutingOverrides());
	CHECK((Defaults.BlendMode == BLEND_Opaque));
	CHECK((Defaults.ShadingModel == MSM_DefaultLit));
	CHECK((Defaults.TranslucencyLightingMode == TLM_VolumetricNonDirectional));
	CHECK(Defaults.OpacityMaskClipValue == 0.333333f);
	CHECK(Defaults.MaxWorldPositionOffsetDisplacement == 0.0f);
	CHECK(Defaults.bOverride_UsageFlags == 0);

	SECTION("Equality covers flags and values")
	{
		FMaterialInstanceBasePropertyOverrides Overrides;
		CHECK((Overrides == Defaults));
		Overrides.OpacityMaskClipValue = 0.5f;
		CHECK((Overrides != Defaults));

		Overrides = Defaults;
		Overrides.bOverride_TwoSided = true;
		CHECK((Overrides != Defaults));

		Overrides = Defaults;
		Overrides.UsageFlags = 1;
		CHECK((Overrides != Defaults));

		Overrides = Defaults;
		Overrides.bCompatibleWithLumenCardSharing = true;
		CHECK((Overrides != Defaults));
	}

	SECTION("Each override flag is classified, and clearing follows the classification")
	{
		int32 NumPermuting = 0;
		int32 NumUniform = 0;
		for (TFieldIterator<FBoolProperty> It(FMaterialInstanceBasePropertyOverrides::StaticStruct()); It; ++It)
		{
			const FName Name = It->GetFName();
			if (!Name.ToString().StartsWith(TEXT("bOverride_")))
			{
				continue;
			}
			INFO(TCHAR_TO_UTF8(*Name.ToString()));

			const bool bPermuting = FMaterialInstanceBasePropertyOverrides::IsPermutingOverride(Name);
			bPermuting ? ++NumPermuting : ++NumUniform;

			FMaterialInstanceBasePropertyOverrides Overrides;
			It->SetPropertyValue_InContainer(&Overrides, true);
			CHECK((Overrides != Defaults));
			CHECK(Overrides.HasPermutingOverrides() == bPermuting);
			Overrides.ClearPermutingOverrides();
			CHECK(It->GetPropertyValue_InContainer(&Overrides) == !bPermuting);
		}
		CHECK(NumPermuting == 11);
		CHECK(NumUniform == 5);

		// The usage flags are a permuting override too.
		FMaterialInstanceBasePropertyOverrides Usage;
		Usage.bOverride_UsageFlags = 1;
		CHECK(Usage.HasPermutingOverrides());
		Usage.ClearPermutingOverrides();
		CHECK(Usage.bOverride_UsageFlags == 0);
	}

	SECTION("Copying permuting overrides leaves the uniform ones")
	{
		FMaterialInstanceBasePropertyOverrides Source;
		Source.bOverride_BlendMode = true;
		Source.BlendMode = BLEND_Masked;
		Source.bOverride_OpacityMaskClipValue = true;
		Source.OpacityMaskClipValue = 0.5f;
		Source.bOverride_UsageFlags = 2;
		Source.UsageFlags = 6;
		Source.bOverride_MaxWorldPositionOffsetDisplacement = true;
		Source.MaxWorldPositionOffsetDisplacement = 10.0f;

		FMaterialInstanceBasePropertyOverrides Target;
		Target.bOverride_DisplacementFadeRange = true;
		Target.CopyPermutingOverrides(Source);

		CHECK(Target.bOverride_BlendMode);
		CHECK((Target.BlendMode == BLEND_Masked));
		CHECK(Target.bOverride_OpacityMaskClipValue);
		CHECK(Target.OpacityMaskClipValue == 0.5f);
		CHECK(Target.bOverride_UsageFlags == 2);
		CHECK(Target.UsageFlags == 6);
		CHECK_FALSE(Target.bOverride_MaxWorldPositionOffsetDisplacement);
		CHECK(Target.MaxWorldPositionOffsetDisplacement == 0.0f);
		CHECK(Target.bOverride_DisplacementFadeRange);
		CHECK(Target.HasPermutingOverrides());
	}
}

} // namespace UE::RenderAssets::Tests::MaterialStaticParameterTypes

#endif // WITH_LOW_LEVEL_TESTS
