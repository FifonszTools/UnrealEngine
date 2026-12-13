// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material helpers RenderAssets shares with the modules above it: the HLSL that reads a uniform from the preshader
// buffer, the translator profile a material resolves to, the failure log level switches, and HDR textures.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "MaterialShared.h"
#include "Materials/MaterialSharedInternal.h"
#include "Materials/MaterialTranslatorProfile.h"
#include "Misc/StringBuilder.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace UE::RenderAssets::Tests::MaterialSharedHelpers
{

FString UniformAccess(uint32 NumComponents, uint32 UniformOffset)
{
	TStringBuilder<128> Result;
	WriteMaterialUniformAccess(UE::Shader::EValueComponentType::Float, NumComponents, UniformOffset, TEXT("Material"), Result);
	return FString(Result.ToView());
}

TEST_CASE("RenderAssets::MaterialSharedHelpers::Uniform access in the preshader buffer", "[RenderAssets][MaterialSharedHelpers]")
{
	// Inside one register, the components are picked with a swizzle; a whole register needs none.
	CHECK(UniformAccess(1, 0) == TEXT("Material.PreshaderBuffer[0].x"));
	CHECK(UniformAccess(2, 5) == TEXT("Material.PreshaderBuffer[1].yz"));
	CHECK(UniformAccess(1, 7) == TEXT("Material.PreshaderBuffer[1].w"));
	CHECK(UniformAccess(4, 0) == TEXT("Material.PreshaderBuffer[0]"));
	CHECK(UniformAccess(4, 4) == TEXT("Material.PreshaderBuffer[1]"));

	// A value split across two registers is put back together with a constructor.
	CHECK(UniformAccess(3, 2) == TEXT("float3(Material.PreshaderBuffer[0].zw, Material.PreshaderBuffer[1].x)"));
	CHECK(UniformAccess(4, 6) == TEXT("float4(Material.PreshaderBuffer[1].zw, Material.PreshaderBuffer[2].xy)"));
	CHECK(UniformAccess(2, 3) == TEXT("float2(Material.PreshaderBuffer[0].w, Material.PreshaderBuffer[1].x)"));

	// The access is appended, with the prefix given.
	TStringBuilder<128> Result;
	Result << TEXT("Value = ");
	WriteMaterialUniformAccess(UE::Shader::EValueComponentType::Float, 1, 9, TEXT("MaterialVS"), Result);
	CHECK(FString(Result.ToView()) == TEXT("Value = MaterialVS.PreshaderBuffer[2].y"));
}

TEST_CASE("RenderAssets::MaterialSharedHelpers::The translator profile of a material", "[RenderAssets][MaterialSharedHelpers]")
{
	using UE::MaterialInterface::Private::ResolveTranslatorProfile;

	// An overridden profile wins; otherwise the project default applies.
	CHECK((ResolveTranslatorProfile(true, EMaterialTranslatorProfile::Standard) == EMaterialTranslatorProfile::Standard));
	CHECK((ResolveTranslatorProfile(true, EMaterialTranslatorProfile::Compatibility) == EMaterialTranslatorProfile::Compatibility));
	CHECK((ResolveTranslatorProfile(true, EMaterialTranslatorProfile::Legacy) == EMaterialTranslatorProfile::Legacy));
	CHECK((ResolveTranslatorProfile(false, EMaterialTranslatorProfile::Standard) == GetDefaultMaterialTranslatorProfile()));
	CHECK((ResolveTranslatorProfile(false, EMaterialTranslatorProfile::Legacy) == GetDefaultMaterialTranslatorProfile()));
}

TEST_CASE("RenderAssets::MaterialSharedHelpers::Failure log levels follow their console variables", "[RenderAssets][MaterialSharedHelpers]")
{
	const auto CheckFollows = [](const TCHAR* Name, bool (*Getter)())
	{
		IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		REQUIRE(Variable);
		const bool bInitial = Variable->GetBool();
		CHECK(Getter() == bInitial);

		// Setting at the priority that set the current value always applies, and restoring at it keeps that priority.
		const EConsoleVariableFlags SetBy = EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask);
		Variable->Set(!bInitial, SetBy);
		CHECK(Getter() == !bInitial);
		Variable->Set(bInitial, SetBy);
		CHECK(Getter() == bInitial);
	};

	CheckFollows(TEXT("r.MaterialLogErrorOnFailure"), &ShouldMaterialLogErrorOnFailure);
	CheckFollows(TEXT("r.MaterialInstanceLogErrorOnFailure"), &ShouldMaterialInstanceLogErrorOnFailure);
}

TEST_CASE("RenderAssets::MaterialSharedHelpers::HDR textures", "[RenderAssets][MaterialSharedHelpers]")
{
	CHECK_FALSE(IsHDRTexture(nullptr));

	TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Texture);
	CHECK_FALSE(IsHDRTexture(Texture.Get()));

	// The compression settings of an imported texture decide.
	Texture->CompressionSettings = TC_HDR;
	CHECK(IsHDRTexture(Texture.Get()));
	Texture->CompressionSettings = TC_HDR_Compressed;
	CHECK(IsHDRTexture(Texture.Get()));
	Texture->CompressionSettings = TC_Normalmap;
	CHECK_FALSE(IsHDRTexture(Texture.Get()));
}

} // namespace UE::RenderAssets::Tests::MaterialSharedHelpers

#endif // WITH_LOW_LEVEL_TESTS
