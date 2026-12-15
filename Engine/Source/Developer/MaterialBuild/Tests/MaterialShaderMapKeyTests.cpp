// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "MaterialKeyGeneratorContext.h"
#include "MaterialShared.h"
#include "Materials/MaterialShaderMapKey.h"
#include "RHIStrings.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "ShaderFormatRegistry.h"
#include "StaticParameterSet.h"
#include "TestHarness.h"

#include <string>

namespace UE::MaterialBuild::Tests
{

// A failure in the pinned cases below means the shader map key changed, and every shader map cached under the old key
// is compiled again. If the change is intended, such as a version bump, update the expected value in the same change.
// If it is not, the change invalidates everyone's shader DDC and must be fixed instead.

TEST_CASE("MaterialBuild::MaterialShaderMapKey::IRTranslationVersionIsStable", "[MaterialBuild][MaterialShaderMapKey]")
{
	// Part of the key of every shader map MIR translates: a change here invalidates them.
	CHECK(GMaterialIRTranslationDDCVersion == FGuid(0xE7B7A2C6, 0xC8084006, 0x91FF8C3F, 0x909D60D9));
}

#if PLATFORM_WINDOWS
#if 0
// Disabled: it pins hashes of shader sources and the shader format version, so it breaks on unrelated shader edits.
static std::string AsStdString(const FUtf8String& Key)
{
	return std::string(reinterpret_cast<const char*>(*Key), Key.Len());
}

TEST_CASE("MaterialBuild::MaterialShaderMapKey::KeyStringIsStable", "[MaterialBuild][MaterialShaderMapKey]")
{
	// The whole key for fixed inputs, so a change to any part of it or to its format fails, not only a version bump.
	// It also holds what the test process loads: the engine config and console variables, the D3D shader format version
	// and the hash of the material template and its includes. A failure after editing those shaders is expected; a failure
	// with no change at all points at a local config or console variable override. The strings are Win64 captures.
	// Looking up the version of a shader format the process does not have is fatal. MaterialBuildTests links
	// ShaderFormatD3D, but a test target built as a program, such as UnrealEditorTests, links no shader format modules.
	if (!UE::ShaderFormats::Find(LegacyShaderPlatformToShaderFormat(SP_PCD3D_SM6)))
	{
		SKIP("The D3D shader format is not linked into this test target; MaterialBuildTests runs this test");
	}

	FMaterialShaderMapId ShaderMapId;
	ShaderMapId.LayoutParams.InitializeForCurrent();
	const FConservativeShaderParameters ShaderParameters;

	ShaderMapId.bUsingNewHLSLGenerator = false;
	const FUtf8String LegacyKey = GetMaterialShaderMapKeyString(ShaderMapId, ShaderParameters, SP_PCD3D_SM6, false);
	CHECK(AsStdString(LegacyKey) ==
		"MATSM_C99A781E39594CC7B1BF53994336A0A8_PCD3D_SM6_2976037860__r.Material.Translator.DefaultProfile_2_"
		"SMRC2_BC5N_NoCCBN_NoAVBOIT_NoIris_DEV_CSP_SL_LWC2_VOP_0_PreExp_NoDBuf_CEPNone_DXC1_LTRRT_SHBLURTRANS_STRDSTRIP_"
		"sdct_VT-0-1-1-0_MIN_SHRC_DF_MS_T0_MS_T1_BNDLSRT_SSBL-RT_Aniso-1_ComprOodle_Compr2_Lev4_"
		"ExclNonPipSh-1_LWC-2097152_19545175_Caps10_SKPassThrough0_"
		"Nanite-Spline0Skinned0Assemblies0Voxels0Curves0Translucency000000000000000000000000000000000_High_"
		"SM5_FL_0000000d_MFA_00000008_V_B6A0A753ED62499D8F30931E61FCAB050_0__"
		"D1B3DAAC8C47E7F833C879D66E39CBEB60F866C4__0000003_EMH_"
		"af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262_"
		"832BCA007A2C4164BA2FB30C8CD0F64684ACE108_001_101_5;\n_MatTransl_"
		"f593fa32ebc97e737d63e4a2584266ce9832b9b993406648ff3c1d43c0f119d8_520C262CA95546FF9490857C255B2F40_");

	// The MIR key adds the MIR translation version and the settings MIR translation depends on.
	ShaderMapId.bUsingNewHLSLGenerator = true;
	const FUtf8String MIRKey = GetMaterialShaderMapKeyString(ShaderMapId, ShaderParameters, SP_PCD3D_SM6, false);
	CHECK(AsStdString(MIRKey) ==
		"MATSM_C99A781E39594CC7B1BF53994336A0A8_PCD3D_SM6_2976037860__r.Material.Translator.DefaultProfile_2_"
		"SMRC2_BC5N_NoCCBN_NoAVBOIT_NoIris_DEV_CSP_SL_LWC2_VOP_0_PreExp_NoDBuf_CEPNone_DXC1_LTRRT_SHBLURTRANS_STRDSTRIP_"
		"sdct_VT-0-1-1-0_MIN_SHRC_DF_MS_T0_MS_T1_BNDLSRT_SSBL-RT_Aniso-1_ComprOodle_Compr2_Lev4_"
		"ExclNonPipSh-1_LWC-2097152_19545175_Caps10_SKPassThrough0_"
		"Nanite-Spline0Skinned0Assemblies0Voxels0Curves0Translucency000000000000000000000000000000000_High_"
		"SM5_FL_0000000d_MFA_00000008_V_B6A0A753ED62499D8F30931E61FCAB050_0__"
		"D1B3DAAC8C47E7F833C879D66E39CBEB60F866C4__0000103_EMH_"
		"af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262_"
		"832BCA007A2C4164BA2FB30C8CD0F64684ACE108_001_101_5;\n_MatTransl_"
		"f593fa32ebc97e737d63e4a2584266ce9832b9b993406648ff3c1d43c0f119d8_520C262CA95546FF9490857C255B2F40__MIRVer_"
		"E7B7A2C6C808400691FF8C3F909D60D9__MaxLoopIterations_256__ClampNearZeroDivisors_1_");
}
#endif
#endif // PLATFORM_WINDOWS

TEST_CASE("MaterialBuild::MaterialShaderMapKey::RecordedKeyRoundTrips", "[MaterialBuild][MaterialShaderMapKey]")
{
	// What incremental cooks save of a shader map key and read back, without Engine.
	FMaterialShaderMapId ShaderMapId;
	ShaderMapId.LayoutParams.InitializeForCurrent();
	ShaderMapId.BaseMaterialPathHash = 0x1234;
	ShaderMapId.bUsingNewHLSLGenerator = true;
	FConservativeShaderParameters ShaderParameters;
	ShaderParameters.BlendMode = BLEND_Masked;
	ShaderParameters.bIsTwoSided = true;

	FCbWriter Writer;
	Writer.BeginObject();
	{
		FMaterialKeyGeneratorContext Context(Writer, SP_NumPlatforms);
		Context.RemoveFlags(EMaterialKeyInclude::Globals | EMaterialKeyInclude::UObjectData);
		RecordOrEmitMaterialShaderMapKey(Context, ShaderMapId, ShaderParameters);
	}
	Writer.EndObject();
	const FCbObject Saved = Writer.Save().AsObject();

	FMaterialShaderMapId LoadedId;
	FConservativeShaderParameters LoadedParameters;
	FMaterialKeyGeneratorContext Context(Saved, SP_NumPlatforms);
	Context.RemoveFlags(EMaterialKeyInclude::Globals | EMaterialKeyInclude::UObjectData);
	RecordOrEmitMaterialShaderMapKey(Context, LoadedId, LoadedParameters);

	REQUIRE(!Context.HasLoadError());
	CHECK(LoadedId.LayoutParams == ShaderMapId.LayoutParams);
	CHECK(LoadedId.BaseMaterialPathHash == 0x1234);
	CHECK(LoadedId.bUsingNewHLSLGenerator);
	CHECK(LoadedParameters.BlendMode == BLEND_Masked);
	CHECK(LoadedParameters.bIsTwoSided);
}

TEST_CASE("MaterialBuild::MaterialShaderMapKey::RestoreForcedDynamicStaticSwitches", "[MaterialBuild][MaterialShaderMapKey]")
{
	FStaticParameterSet Unfiltered;
	Unfiltered.StaticSwitchParameters.Emplace(FMaterialParameterInfo(TEXT("Switch")), true, true, FGuid(1, 2, 3, 4));

	SECTION("An id that lost a forced-dynamic switch gets it back")
	{
		FMaterialShaderMapId ShaderMapId;
		REQUIRE(ShaderMapId.GetStaticSwitchParameters().IsEmpty());
		RestoreForcedDynamicStaticSwitches(ShaderMapId, Unfiltered);
		REQUIRE(ShaderMapId.GetStaticSwitchParameters().Num() == 1);
		CHECK(ShaderMapId.GetStaticSwitchParameters()[0].ParameterInfo.Name == TEXT("Switch"));
		CHECK(ShaderMapId.GetStaticSwitchParameters()[0].Value);
	}

	SECTION("An id with every switch is left as it is")
	{
		// The id's switch differs in value from the unfiltered one, so an update would show.
		FStaticParameterSet IdParameters;
		IdParameters.StaticSwitchParameters.Emplace(FMaterialParameterInfo(TEXT("Switch")), false, true, FGuid(1, 2, 3, 4));
		FMaterialShaderMapId ShaderMapId;
		ShaderMapId.UpdateFromParameterSet(IdParameters);
		RestoreForcedDynamicStaticSwitches(ShaderMapId, Unfiltered);
		REQUIRE(ShaderMapId.GetStaticSwitchParameters().Num() == 1);
		CHECK_FALSE(ShaderMapId.GetStaticSwitchParameters()[0].Value);
	}
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
