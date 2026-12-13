// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The parameters of a material translation and the entry points of the MIR translator. The dispatcher in
// MaterialTranslator.h chooses between the MIR and the legacy translator; this header holds only what the MIR
// translator itself needs.

#pragma once

#if WITH_EDITOR

#include "Containers/ContainersFwd.h"
#include "MaterialQualityLevel.h"
#include "RHIFeatureLevel.h"
#include "Templates/RefCounting.h"
#include "UObject/ObjectPtr.h"

#define UE_API MATERIALBUILD_API

class FMaterial;
class FMaterialCompilationOutput;
class FMaterialShaderMapId;
class ITargetPlatform;
class UMaterialExpression;
namespace MIR { class FModule; }
struct FMaterialInsights;
struct FSharedShaderCompilerEnvironment;
struct FStaticParameterSet;

// Parameters for translating a material graph to MIR and/or HLSL.
struct FTranslateMaterialParams
{
	// The material being translated. Drives platform, blend mode, preview state, and profile.
	FMaterial* Material = nullptr;

	const ITargetPlatform* TargetPlatform = nullptr;
	ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::Num;
	EMaterialQualityLevel::Type QualityLevel = EMaterialQualityLevel::Num;
	const FStaticParameterSet* StaticParameters = nullptr;

	// Preview expression when translating a material graph node preview; null otherwise.
	UMaterialExpression* PreviewExpression = nullptr;

	// Output pin index on PreviewExpression to source the preview value from. Unused when PreviewExpression is null.
	int32 PreviewOutputIndex = 0;

	// Writes the preview value raw, without gamma encoding and clamp (FMaterial::IsMaterialGraphPreviewLinear).
	bool bPreviewLinear = false;

	// Required by TranslateMaterialToHLSL for path dispatch and the legacy translator.
	const FMaterialShaderMapId* ShaderMapId = nullptr;

	// Mirrors FMaterial::AllowPixelDepthOffset.
	bool bAllowPixelDepthOffset = true;

	// Receives MIR and HLSL translation diagnostics; null means insights are not collected.
	FMaterialInsights* TargetInsights = nullptr;

	// Optional; if non-null, populated with error strings and offending expressions on failure.
	// Honoured by the MIR path only. The legacy translator writes errors to FMaterial directly.
	TArray<FString>* OutCompileErrors = nullptr;
	TArray<TObjectPtr<UMaterialExpression>>* OutErrorExpressions = nullptr;

	// Broadens translation to type check branches that the target configuration would not select.
	bool bValidationMode = false;

	// Forces the translation DDC off for this call.
	bool bForceDisableTranslationDDC = false;

	// Runs the legacy compatibility pass even when the material has no unsaved edits. Set by data validation.
	bool bForceLegacyCompatibilityValidation = false;
};

namespace MaterialTranslation
{

// Builds the MIR module for the given material. Returns true on success.
// On failure, any non-null Out* arrays in Params are populated with error details.
UE_API bool TranslateMaterialToMIR(const FTranslateMaterialParams& Params, MIR::FModule& OutModule, FMaterialCompilationOutput& OutCompilationOutput);

} // namespace MaterialTranslation

// Translates the material to MIR and lowers the module to HLSL, through the translation DDC unless
// Params.bForceDisableTranslationDDC is set. bOutWasCacheHit tells whether the DDC served the result.
bool TranslateMaterialToHLSL_MIR(const FTranslateMaterialParams& Params, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment, bool& bOutWasCacheHit);

#undef UE_API

#endif // WITH_EDITOR
