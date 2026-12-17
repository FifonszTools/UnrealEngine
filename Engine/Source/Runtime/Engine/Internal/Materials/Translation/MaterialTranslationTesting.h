// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Materials/MaterialBuildData.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Materials/MaterialTranslatorProfile.h"
#include "MIR/MIRModule.h"
#include "RHIShaderPlatform.h"
#include "StaticParameterSet.h"
#include "Templates/Function.h"
#include "UObject/StrongObjectPtr.h"

class FMaterialEmitter;
struct FMaterialInsights;

// Helpers for tests, of the engine or of plugins, that build a material expression graph by hand, translate it with the
// MIR translator, and check the module, the HLSL it generates, or what an entry point of the module computes.
namespace UE::MaterialTranslationTests
{
	// Returns a new transient material, translated with the given profile.
	ENGINE_API TStrongObjectPtr<UMaterial> NewTestMaterial(EMaterialTranslatorProfile Profile = EMaterialTranslatorProfile::Compatibility);

	// Adds a new expression of the given type to the graph of a material or a material function.
	template<typename ExpressionType>
	ExpressionType* AddExpression(UMaterial& Material)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&Material);
		Material.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &Material;
		return Expression;
	}

	template<typename ExpressionType>
	ExpressionType* AddExpression(UMaterialFunction& Function)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&Function);
		Function.GetPartial<FMaterialFunctionBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Function = &Function;
		return Expression;
	}

	// Makes the custom output test expression of the material call BuildFunction when built, adding the expression the
	// first time, letting a test emit what no material expression emits. A null BuildFunction emits nothing.
	ENGINE_API void SetTestOutput(UMaterial& Material, TFunction<void(FMaterialEmitter&)> BuildFunction);

	// The MIR translation of a material at high quality, without the translation DDC, and its HLSL lowering on request.
	struct FTranslation
	{
		ENGINE_API explicit FTranslation(EShaderPlatform InShaderPlatform = GMaxRHIShaderPlatform);
		ENGINE_API ~FTranslation();

		UE_NONCOPYABLE(FTranslation);

		// The shader platform translated for.
		const EShaderPlatform ShaderPlatform;

		// Optional settings, read by Translate.
		UMaterialExpression* PreviewExpression = nullptr;

		// Translates the material layer palette of the material whether the shader platform can run it or not.
		bool bForceMaterialLayerDispatch = false;

		// Changes the static parameters the material is translated with, once they are read from the material.
		TFunction<void(FStaticParameterSet&)> ModifyStaticParameters;

		FMaterialInsights* Insights = nullptr;

		// The translated material, kept alive as long as Resource refers to it.
		TStrongObjectPtr<UMaterialInterface> MaterialInterface;

		FMaterialResource Resource;
		FStaticParameterSet StaticParameters;
		MIR::FModule Module;

		// Set when the translation succeeds.
		FMaterialCompilationOutput CompilationOutput;

		// The errors of a failed translation as the material editor shows them, and the expression each is attributed to,
		// null if none.
		TArray<FString> Errors;
		TArray<TObjectPtr<UMaterialExpression>> ErrorExpressions;

		// The HLSL snippets TranslateToHLSL substitutes into the material template, keyed by template parameter name (for
		// instance "calc_pixel_material_inputs_other_inputs").
		TMap<FString, FString> ShaderParameters;

		// Translates the material with TranslateMaterialToMIR. Returns whether the translation succeeded, Errors is never
		// empty otherwise.
		ENGINE_API bool Translate(UMaterialInterface& Material);

		// Translates, reporting a failure as a test error.
		ENGINE_API bool TranslateOrError(FAutomationTestBase& Test, UMaterialInterface& Material);

		// Lowers the translated module to HLSL into ShaderParameters, and returns the snippets concatenated, one per line.
		ENGINE_API FString TranslateToHLSL();

		// Returns whether an error contains Text.
		ENGINE_API bool HasError(const TCHAR* Text) const;
	};

	// Runs the entry point EntryPointIndex of the module of Translation, and returns in OutOutputs the scalars of each of
	// its outputs. Overrides gives values in place of some instructions, e.g. the texture coordinates, which must still be
	// evaluated where they are read. Uniforms read their default values, which Overrides can't replace. Texture reads are zero, or, if bDistinguishTextureReads,
	// values made from their texture, mode, coordinates and mip, so that a test can tell which texture was read, where and
	// how. Returns false, with OutError, when the module can't be run.
	ENGINE_API bool RunEntryPoint(const FTranslation& Translation, int32 EntryPointIndex, const TMap<const MIR::FValue*, TArray<double>>& Overrides,
		bool bDistinguishTextureReads, TArray<TArray<double>>& OutOutputs, FString& OutError);
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
