// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Sampler types a material build accepts beyond an exact match: virtual sampler types on platforms without virtual
// texturing, and any color sampler type for textures whose sRGB flag is set at runtime.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "MaterialBuildTestRuntimeSRGBTexture.h"
#include "Materials/MaterialExpressionUtils.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/ScopeExit.h"
#include "RHIShaderPlatform.h"
#include "RenderUtils.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::MaterialExpressionUtils::VerifySamplerTypeFallbacks", "[MaterialBuild][SamplerType]")
{
	using MaterialExpressionUtils::VerifySamplerType;

	// Virtual texturing is a per-platform setting read from r.VirtualTextures, and for the running shader platform it is the
	// live value, so the test switches it to check the same platform with and without virtual texturing.
	IConsoleVariable* VirtualTextures = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VirtualTextures"));
	REQUIRE(VirtualTextures);
	const int32 SavedVirtualTextures = VirtualTextures->GetInt();
	const EConsoleVariableFlags SavedSetBy = EConsoleVariableFlags(VirtualTextures->GetFlags() & ECVF_SetByMask);
	// A value set above code priority, e.g. from the command line, only yields to a value set at its own priority.
	const EConsoleVariableFlags TestSetBy = EConsoleVariableFlags(FMath::Max<uint32>(SavedSetBy, ECVF_SetByCode));
	ON_SCOPE_EXIT
	{
		// Dropping the test's code-priority value brings back the one below it in the variable's priority history. A history
		// the test's first Set started holds only the constructor value below it, so the saved value and priority are then put
		// back directly.
		if (SavedSetBy < ECVF_SetByCode)
		{
			VirtualTextures->Unset(ECVF_SetByCode);
		}
		if (VirtualTextures->GetInt() != SavedVirtualTextures || EConsoleVariableFlags(VirtualTextures->GetFlags() & ECVF_SetByMask) != SavedSetBy)
		{
			VirtualTextures->ClearFlags(ECVF_SetByMask);
			VirtualTextures->Set(SavedVirtualTextures, SavedSetBy);
		}
	};
	auto SetVirtualTexturing = [VirtualTextures, TestSetBy](bool bInEnabled)
	{
		VirtualTextures->Set(bInEnabled ? 1 : 0, TestSetBy);
		REQUIRE(UseVirtualTexturing(GMaxRHIShaderPlatform) == bInEnabled);
	};
	const EShaderPlatform Platform = GMaxRHIShaderPlatform;

	FString Error;

	// An sRGB color texture that is not virtual, whose exact sampler type is Color.
	TStrongObjectPtr<UTexture2D> ColorTexture(NewObject<UTexture2D>(GetTransientPackage()));
	ColorTexture->SRGB = true;

	// The same texture streamed as a virtual texture, whose exact sampler type is Virtual Color.
	TStrongObjectPtr<UTexture2D> VirtualColorTexture(NewObject<UTexture2D>(GetTransientPackage()));
	VirtualColorTexture->SRGB = true;
	VirtualColorTexture->VirtualTextureStreaming = true;

	// With virtual texturing, a virtual sampler type must match a virtual texture.
	SetVirtualTexturing(true);
	CHECK(VerifySamplerType(Platform, nullptr, VirtualColorTexture.Get(), SAMPLERTYPE_VirtualColor, Error));
	CHECK(Error.IsEmpty());

	CHECK_FALSE(VerifySamplerType(Platform, nullptr, ColorTexture.Get(), SAMPLERTYPE_VirtualColor, Error));
	CHECK(Error.StartsWith(TEXT("Sampler type is ")));

	Error.Reset();
	CHECK_FALSE(VerifySamplerType(Platform, nullptr, VirtualColorTexture.Get(), SAMPLERTYPE_Color, Error));
	CHECK(Error.StartsWith(TEXT("Sampler type is ")));

	// Without virtual texturing, a virtual sampler type is checked as the texture's non-virtual sampler type, so a material
	// authored for virtual textures still builds with a texture that is not virtual.
	SetVirtualTexturing(false);
	Error.Reset();
	CHECK(VerifySamplerType(Platform, nullptr, ColorTexture.Get(), SAMPLERTYPE_VirtualColor, Error));
	CHECK(Error.IsEmpty());

	TStrongObjectPtr<UTexture2D> LinearColorTexture(NewObject<UTexture2D>(GetTransientPackage()));
	LinearColorTexture->SRGB = false;
	CHECK(VerifySamplerType(Platform, nullptr, LinearColorTexture.Get(), SAMPLERTYPE_VirtualLinearColor, Error));
	CHECK(Error.IsEmpty());

	// A texture with a fixed sRGB flag needs its own color space: a linear sampler type on an sRGB texture is a mismatch.
	CHECK_FALSE(VerifySamplerType(Platform, nullptr, ColorTexture.Get(), SAMPLERTYPE_LinearColor, Error));
	CHECK(Error.StartsWith(TEXT("Sampler type is ")));

	// A texture whose sRGB flag is set at runtime accepts every color sampler type, linear or not, virtual or not, with or
	// without virtual texturing, because its load-time flag may not be what it samples. It still needs a color sampler type.
	TStrongObjectPtr<UTexture2D> RuntimeSRGBTexture(NewObject<UMaterialBuildTestRuntimeSRGBTexture>(GetTransientPackage()));
	RuntimeSRGBTexture->SRGB = true;
	const EMaterialSamplerType ColorSamplerTypes[] = { SAMPLERTYPE_Color, SAMPLERTYPE_LinearColor, SAMPLERTYPE_VirtualColor, SAMPLERTYPE_VirtualLinearColor };
	const bool VirtualTexturingStates[] = { true, false };
	for (bool bVirtualTexturing : VirtualTexturingStates)
	{
		SetVirtualTexturing(bVirtualTexturing);
		for (EMaterialSamplerType SamplerType : ColorSamplerTypes)
		{
			Error.Reset();
			CHECK(VerifySamplerType(Platform, nullptr, RuntimeSRGBTexture.Get(), SamplerType, Error));
			CHECK(Error.IsEmpty());
		}

		CHECK_FALSE(VerifySamplerType(Platform, nullptr, RuntimeSRGBTexture.Get(), SAMPLERTYPE_Normal, Error));
		CHECK(Error.StartsWith(TEXT("Sampler type is ")));
	}
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
