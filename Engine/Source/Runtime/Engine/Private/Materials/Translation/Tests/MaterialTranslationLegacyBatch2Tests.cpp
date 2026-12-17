// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionBentNormalCustomOutput.h"
#include "Materials/MaterialExpressionBlendMaterialAttributes.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionClearCoatNormalCustomOutput.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionDataDrivenShaderPlatformInfoSwitch.h"
#include "Materials/MaterialExpressionFeatureLevelSwitch.h"
#include "Materials/MaterialExpressionGIReplace.h"
#include "Materials/MaterialExpressionLightmassReplace.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialProxyReplace.h"
#include "Materials/MaterialExpressionNaniteReplace.h"
#include "Materials/MaterialExpressionQualitySwitch.h"
#include "Materials/MaterialExpressionReflectionCapturePassSwitch.h"
#include "Materials/MaterialExpressionRequiredSamplersSwitch.h"
#include "Materials/MaterialExpressionShadingPathSwitch.h"
#include "Materials/MaterialExpressionShadowReplace.h"
#include "Materials/MaterialExpressionSingleLayerWaterMaterialOutput.h"
#include "Materials/MaterialExpressionStaticBool.h"
#include "Materials/MaterialExpressionStaticBoolParameter.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionTangentOutput.h"
#include "Materials/MaterialExpressionThinTranslucentMaterialOutput.h"
#include "Materials/MaterialExpressionVirtualTextureFeatureSwitch.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "MaterialShared.h"
#include "RenderUtils.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialTranslationLegacyBatch2Tests
{
	template<typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& Material)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&Material);
		Material.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &Material;
		return Expression;
	}

	static UMaterialExpressionConstant* AddScalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	static UMaterialExpressionConstant3Vector* AddVector3(UMaterial& Material)
	{
		UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Constant->Constant = FLinearColor(0.25f, 0.5f, 0.75f);
		return Constant;
	}

	static TStrongObjectPtr<UMaterial> NewLegacyMaterial()
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = EMaterialTranslatorProfile::Legacy;
		return Material;
	}

	// Translates the material with the legacy translator, which runs the Compile of each expression through FHLSLMaterialTranslator,
	// and returns the generated Material.ush, or an empty string when the translation fails. The compile errors go to OutErrors.
	static FString TranslateLegacy(FAutomationTestBase& Test, UMaterial& Material, TArray<FString>& OutErrors)
	{
		Material.UpdateCachedExpressionData();

		FMaterialResource Resource;
		Resource.SetMaterial(&Material, nullptr, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);
		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);

		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = GetMaxSupportedFeatureLevel(Resource.GetShaderPlatform());
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		Params.OutCompileErrors = &OutErrors;
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> Environment;
		const bool bTranslated = MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, Environment) == MaterialTranslation::EMaterialTranslationResult::Succeeded;
		for (const FString& Error : Resource.GetCompileErrors())
		{
			OutErrors.AddUnique(Error);
		}
		if (ShaderMapId.bUsingNewHLSLGenerator)
		{
			Test.AddError(TEXT("The legacy translation of the test material ran the new translator."));
			return FString();
		}
		if (!bTranslated)
		{
			return FString();
		}
		const FString* Source = Environment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}

	// Translates a material whose roughness is Expression, and fails the test when the translation fails.
	static FString TranslateRoughness(FAutomationTestBase& Test, UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		TArray<FString> Errors;
		const FString Source = TranslateLegacy(Test, Material, Errors);
		for (const FString& Error : Errors)
		{
			Test.AddError(Error);
		}
		return Source;
	}

	static bool HasLine(const FString& Source, const FString& ExactLine)
	{
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (FString& Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.Equals(ExactLine, ESearchCase::CaseSensitive))
			{
				return true;
			}
		}
		return false;
	}

	// Whether a code chunk line of the source assigns exactly the expression, whatever its local is called.
	static bool HasAssignmentOf(const FString& Source, const FString& Expression)
	{
		const FString Tail = FString::Printf(TEXT("= %s;"), *Expression);
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (FString& Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.EndsWith(Tail, ESearchCase::CaseSensitive))
			{
				return true;
			}
		}
		return false;
	}

	// The line a constant roughness is assigned in. A roughness read out of material attributes is swizzled to its first component.
	static FString RoughnessLine(float Value, const TCHAR* Swizzle = TEXT(""))
	{
		return FString::Printf(TEXT("PixelMaterialInputs.Roughness = %.8ff%s;"), Value, Swizzle);
	}

	// The expression the legacy translator emits for a pass switch that takes Special in the pass and Default otherwise.
	static FString PassSwitch(const TCHAR* State, float Special, float Default)
	{
		return FString::Printf(TEXT("(%s ? (%.8ff) : (%.8ff))"), State, Special, Default);
	}
}

// The legacy translator runs the Compile of the switch, static, replace, custom output and material attributes expressions, which
// moved to translation partials. The expected lines are whole assignment lines the expression emits, which the shared material
// template does not contain, with values that are distinct per input so a changed branch or default changes the line.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLegacyBatch2Test,
	"System.Engine.Materials.Translation.Legacy.Batch2Expressions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLegacyBatch2Test::RunTest(const FString& Parameters)
{
	using namespace MaterialTranslationLegacyBatch2Tests;

	const EShaderPlatform ShaderPlatform = GMaxRHIShaderPlatform;
	const ERHIFeatureLevel::Type FeatureLevel = GetMaxSupportedFeatureLevel(ShaderPlatform);

	// Static switch and static bool: the True pin (A) for a true condition, the False pin (B) for a false one, and the unused one is dropped.
	for (const bool bCondition : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionStaticBool* Condition = AddExpression<UMaterialExpressionStaticBool>(*Material);
		Condition->Value = bCondition;
		UMaterialExpressionStaticSwitch* Switch = AddExpression<UMaterialExpressionStaticSwitch>(*Material);
		Switch->A.Connect(0, AddScalar(*Material, 0.3125f));
		Switch->B.Connect(0, AddScalar(*Material, 0.8125f));
		Switch->Value.Connect(0, Condition);
		const FString Source = TranslateRoughness(*this, *Material, Switch);
		TestTrue(TEXT("The static switch assigns the branch of its condition"), HasLine(Source, RoughnessLine(bCondition ? 0.3125f : 0.8125f)));
		TestFalse(TEXT("The static switch drops the other branch"), Source.Contains(bCondition ? TEXT("0.81250000f") : TEXT("0.31250000f")));
	}

	// Static switch parameter and static bool parameter: the default value picks the branch.
	for (const bool bDefault : { true, false })
	{
		{
			const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
			UMaterialExpressionStaticSwitchParameter* Switch = AddExpression<UMaterialExpressionStaticSwitchParameter>(*Material);
			Switch->ParameterName = TEXT("Batch2Switch");
			Switch->DefaultValue = bDefault;
			Switch->A.Connect(0, AddScalar(*Material, 0.3125f));
			Switch->B.Connect(0, AddScalar(*Material, 0.8125f));
			TestTrue(TEXT("The static switch parameter assigns the branch of its default"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(bDefault ? 0.3125f : 0.8125f)));
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
			UMaterialExpressionStaticBoolParameter* Parameter = AddExpression<UMaterialExpressionStaticBoolParameter>(*Material);
			Parameter->ParameterName = TEXT("Batch2Bool");
			Parameter->DefaultValue = bDefault;
			UMaterialExpressionStaticSwitch* Switch = AddExpression<UMaterialExpressionStaticSwitch>(*Material);
			Switch->A.Connect(0, AddScalar(*Material, 0.3125f));
			Switch->B.Connect(0, AddScalar(*Material, 0.8125f));
			Switch->Value.Connect(0, Parameter);
			TestTrue(TEXT("The static bool parameter feeds its default to the switch"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(bDefault ? 0.3125f : 0.8125f)));
		}
	}

	// Quality switch: the input of the High quality level the translation runs at, and the default when that level has none.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionQualitySwitch* Switch = AddExpression<UMaterialExpressionQualitySwitch>(*Material);
		Switch->Default.Connect(0, AddScalar(*Material, 0.9375f));
		for (int32 Level = 0; Level < EMaterialQualityLevel::Num; ++Level)
		{
			Switch->Inputs[Level].Connect(0, AddScalar(*Material, 0.0625f * (Level + 1)));
		}
		TestTrue(TEXT("The quality switch assigns the input of the High quality level"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(0.0625f * (EMaterialQualityLevel::High + 1))));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionQualitySwitch* Switch = AddExpression<UMaterialExpressionQualitySwitch>(*Material);
		Switch->Default.Connect(0, AddScalar(*Material, 0.9375f));
		Switch->Inputs[EMaterialQualityLevel::Low].Connect(0, AddScalar(*Material, 0.0625f));
		TestTrue(TEXT("The quality switch assigns its default when the quality level has no input"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(0.9375f)));
	}

	// Feature level and shading path switches: the input of the feature level or shading path the translation runs at.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionFeatureLevelSwitch* Switch = AddExpression<UMaterialExpressionFeatureLevelSwitch>(*Material);
		Switch->Default.Connect(0, AddScalar(*Material, 0.9375f));
		for (int32 Level = 0; Level < ERHIFeatureLevel::Num; ++Level)
		{
			Switch->Inputs[Level].Connect(0, AddScalar(*Material, 0.03125f * (Level + 1)));
		}
		const int32 Expected = Switch->GetFeatureLevelToCompile(ShaderPlatform, FeatureLevel);
		TestTrue(TEXT("The feature level switch assigns the input of the translated feature level"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(0.03125f * (Expected + 1))));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionShadingPathSwitch* Switch = AddExpression<UMaterialExpressionShadingPathSwitch>(*Material);
		Switch->Default.Connect(0, AddScalar(*Material, 0.9375f));
		for (int32 Path = 0; Path < ERHIShadingPath::Num; ++Path)
		{
			Switch->Inputs[Path].Connect(0, AddScalar(*Material, 0.125f * (Path + 1)));
		}
		const int32 Expected = Switch->GetShadingPathToCompile(ShaderPlatform, FeatureLevel, EMaterialQualityLevel::High);
		TestTrue(TEXT("The shading path switch assigns the input of the translated shading path"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(0.125f * (Expected + 1))));
	}

	// Required samplers switch: one sampler fits every platform, a million fits none.
	for (const int32 RequiredSamplers : { 1, 1000000 })
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionRequiredSamplersSwitch* Switch = AddExpression<UMaterialExpressionRequiredSamplersSwitch>(*Material);
		Switch->RequiredSamplers = RequiredSamplers;
		Switch->InputTrue.Connect(0, AddScalar(*Material, 0.3125f));
		Switch->InputFalse.Connect(0, AddScalar(*Material, 0.8125f));
		TestTrue(TEXT("The required samplers switch compares the count with the platform limit"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(RequiredSamplers == 1 ? 0.3125f : 0.8125f)));
	}

	// Virtual texture feature switch: the Yes input where the platform supports virtual texturing.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionVirtualTextureFeatureSwitch* Switch = AddExpression<UMaterialExpressionVirtualTextureFeatureSwitch>(*Material);
		Switch->Yes.Connect(0, AddScalar(*Material, 0.3125f));
		Switch->No.Connect(0, AddScalar(*Material, 0.8125f));
		TestTrue(TEXT("The virtual texture feature switch follows the platform support"), HasLine(TranslateRoughness(*this, *Material, Switch), RoughnessLine(UseVirtualTexturing(ShaderPlatform) ? 0.3125f : 0.8125f)));
	}

	// Replace expressions: the special input in the pass whose state the select names, the default otherwise.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionShadowReplace* Replace = AddExpression<UMaterialExpressionShadowReplace>(*Material);
		Replace->Default.Connect(0, AddScalar(*Material, 0.375f));
		Replace->Shadow.Connect(0, AddScalar(*Material, 0.875f));
		TestTrue(TEXT("The shadow replace selects the shadow input on the shadow state"), HasAssignmentOf(TranslateRoughness(*this, *Material, Replace), PassSwitch(TEXT("GetShadowReplaceState()"), 0.875f, 0.375f)));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionLightmassReplace* Replace = AddExpression<UMaterialExpressionLightmassReplace>(*Material);
		Replace->Realtime.Connect(0, AddScalar(*Material, 0.375f));
		Replace->Lightmass.Connect(0, AddScalar(*Material, 0.875f));
		TestTrue(TEXT("The lightmass replace selects the lightmass input on the lightmass state"), HasAssignmentOf(TranslateRoughness(*this, *Material, Replace), PassSwitch(TEXT("GetLightmassReplaceState()"), 0.875f, 0.375f)));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionReflectionCapturePassSwitch* Replace = AddExpression<UMaterialExpressionReflectionCapturePassSwitch>(*Material);
		Replace->Default.Connect(0, AddScalar(*Material, 0.375f));
		Replace->Reflection.Connect(0, AddScalar(*Material, 0.875f));
		TestTrue(TEXT("The reflection capture pass switch selects the reflection input on its state"), HasAssignmentOf(TranslateRoughness(*this, *Material, Replace), PassSwitch(TEXT("GetReflectionCapturePassSwitchState()"), 0.875f, 0.375f)));
	}
	{
		// The dynamic indirect input is used when the GI state is set and the direct default otherwise. The static input is only used in Lightmass.
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionGIReplace* Replace = AddExpression<UMaterialExpressionGIReplace>(*Material);
		Replace->Default.Connect(0, AddScalar(*Material, 0.375f));
		Replace->StaticIndirect.Connect(0, AddScalar(*Material, 0.5625f));
		Replace->DynamicIndirect.Connect(0, AddScalar(*Material, 0.875f));
		const FString Source = TranslateRoughness(*this, *Material, Replace);
		TestTrue(TEXT("The GI replace selects the dynamic indirect input on the GI state"), HasAssignmentOf(Source, PassSwitch(TEXT("GetGIReplaceState()"), 0.875f, 0.375f)));
		TestFalse(TEXT("The GI replace drops the static indirect input"), Source.Contains(TEXT("0.56250000f")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionNaniteReplace* Replace = AddExpression<UMaterialExpressionNaniteReplace>(*Material);
		Replace->Default.Connect(0, AddScalar(*Material, 0.375f));
		Replace->Nanite.Connect(0, AddScalar(*Material, 0.875f));
		const FString Source = TranslateRoughness(*this, *Material, Replace);
		if (FDataDrivenShaderPlatformInfo::GetSupportsNanite(ShaderPlatform))
		{
			TestTrue(TEXT("The nanite replace selects the nanite input on the nanite state"), HasAssignmentOf(Source, PassSwitch(TEXT("GetNaniteReplaceState()"), 0.875f, 0.375f)));
		}
		else
		{
			TestTrue(TEXT("The nanite replace assigns its default where nanite is not supported"), HasLine(Source, RoughnessLine(0.375f)));
		}
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionMaterialProxyReplace* Replace = AddExpression<UMaterialExpressionMaterialProxyReplace>(*Material);
		Replace->Realtime.Connect(0, AddScalar(*Material, 0.3125f));
		Replace->MaterialProxy.Connect(0, AddScalar(*Material, 0.8125f));
		const FString Source = TranslateRoughness(*this, *Material, Replace);
		TestTrue(TEXT("The material proxy replace assigns the realtime input"), HasLine(Source, RoughnessLine(0.3125f)));
		TestFalse(TEXT("The material proxy replace drops the proxy input"), Source.Contains(TEXT("0.81250000f")));
	}

	// Missing inputs are reported with the legacy messages instead of compiling a partial expression.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionShadowReplace* Replace = AddExpression<UMaterialExpressionShadowReplace>(*Material);
		Replace->Default.Connect(0, AddScalar(*Material, 0.375f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Replace);
		TArray<FString> Errors;
		TranslateLegacy(*this, *Material, Errors);
		TestTrue(TEXT("The shadow replace reports its missing shadow input"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Missing input Shadow")); }));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionLightmassReplace* Replace = AddExpression<UMaterialExpressionLightmassReplace>(*Material);
		Replace->Realtime.Connect(0, AddScalar(*Material, 0.375f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Replace);
		TArray<FString> Errors;
		TranslateLegacy(*this, *Material, Errors);
		TestTrue(TEXT("The lightmass replace reports its missing lightmass input"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Missing LightmassReplace input Lightmass")); }));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionQualitySwitch* Switch = AddExpression<UMaterialExpressionQualitySwitch>(*Material);
		Switch->Inputs[EMaterialQualityLevel::High].Connect(0, AddScalar(*Material, 0.0625f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Switch);
		TArray<FString> Errors;
		TranslateLegacy(*this, *Material, Errors);
		TestTrue(TEXT("The quality switch requires its default input"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Quality switch missing default input")); }));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionFeatureLevelSwitch* Switch = AddExpression<UMaterialExpressionFeatureLevelSwitch>(*Material);
		Switch->Inputs[FeatureLevel].Connect(0, AddScalar(*Material, 0.0625f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Switch);
		TArray<FString> Errors;
		TranslateLegacy(*this, *Material, Errors);
		TestTrue(TEXT("The feature level switch requires its default input"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Feature Level switch missing default input")); }));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		UMaterialExpressionDataDrivenShaderPlatformInfoSwitch* Switch = AddExpression<UMaterialExpressionDataDrivenShaderPlatformInfoSwitch>(*Material);
		Switch->InputTrue.Connect(0, AddScalar(*Material, 0.3125f));
		Switch->InputFalse.Connect(0, AddScalar(*Material, 0.8125f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Switch);
		TArray<FString> Errors;
		TranslateLegacy(*this, *Material, Errors);
		TestTrue(TEXT("A shader platform info switch with no condition reports it"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("whose condition is invalid")); }));
	}

	// Material attributes: a make into a break into a make reads the pin of the output index, and a blend that uses B assigns B.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		Material->bUseMaterialAttributes = true;
		UMaterialExpressionMakeMaterialAttributes* MakeA = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		MakeA->Roughness.Connect(0, AddScalar(*Material, 0.375f));
		MakeA->Metallic.Connect(0, AddScalar(*Material, 0.625f));
		UMaterialExpressionBreakMaterialAttributes* Break = AddExpression<UMaterialExpressionBreakMaterialAttributes>(*Material);
		Break->MaterialAttributes.Connect(0, MakeA);
		// Output 1 is Metallic, which is routed to the roughness of the result
		UMaterialExpressionMakeMaterialAttributes* MakeB = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		MakeB->Roughness.Connect(1, Break);
		Material->GetEditorOnlyData()->MaterialAttributes.Connect(0, MakeB);
		TArray<FString> Errors;
		const FString Source = TranslateLegacy(*this, *Material, Errors);
		for (const FString& Error : Errors)
		{
			AddError(Error);
		}
		TestTrue(TEXT("The break returns the metallic of the make on its metallic output"), HasLine(Source, RoughnessLine(0.625f, TEXT(".r"))));
		TestFalse(TEXT("The break does not return the roughness of the make on its metallic output"), HasLine(Source, RoughnessLine(0.375f, TEXT(".r"))));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		Material->bUseMaterialAttributes = true;
		UMaterialExpressionMakeMaterialAttributes* MakeA = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		MakeA->Roughness.Connect(0, AddScalar(*Material, 0.25f));
		UMaterialExpressionMakeMaterialAttributes* MakeB = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		MakeB->Roughness.Connect(0, AddScalar(*Material, 0.75f));
		UMaterialExpressionBlendMaterialAttributes* Blend = AddExpression<UMaterialExpressionBlendMaterialAttributes>(*Material);
		Blend->A.Connect(0, MakeA);
		Blend->B.Connect(0, MakeB);
		Blend->Alpha.Connect(0, AddScalar(*Material, 0.5f));
		Blend->PixelAttributeBlendType = EMaterialAttributeBlend::UseB;
		Material->GetEditorOnlyData()->MaterialAttributes.Connect(0, Blend);
		TArray<FString> Errors;
		const FString Source = TranslateLegacy(*this, *Material, Errors);
		for (const FString& Error : Errors)
		{
			AddError(Error);
		}
		TestTrue(TEXT("The blend that uses B assigns the roughness of B"), HasLine(Source, RoughnessLine(0.75f)));
	}

	// Custom outputs: the shader calls the getters through the count macro the translator defines per output.
	{
		const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
		Material->GetEditorOnlyData()->Roughness.Connect(0, AddScalar(*Material, 0.5f));
		AddExpression<UMaterialExpressionTangentOutput>(*Material)->Input.Connect(0, AddVector3(*Material));
		AddExpression<UMaterialExpressionClearCoatNormalCustomOutput>(*Material)->Input.Connect(0, AddVector3(*Material));
		AddExpression<UMaterialExpressionBentNormalCustomOutput>(*Material)->Input.Connect(0, AddVector3(*Material));
		AddExpression<UMaterialExpressionSingleLayerWaterMaterialOutput>(*Material)->ScatteringCoefficients.Connect(0, AddVector3(*Material));
		AddExpression<UMaterialExpressionThinTranslucentMaterialOutput>(*Material)->TransmittanceColor.Connect(0, AddVector3(*Material));
		TArray<FString> Errors;
		const FString Source = TranslateLegacy(*this, *Material, Errors);
		TestFalse(TEXT("The material with custom outputs produced source"), Source.IsEmpty());
		TestTrue(TEXT("The tangent output defines one getter"), HasLine(Source, TEXT("#define NUM_MATERIAL_OUTPUTS_GETTANGENTOUTPUT 1")));
		TestTrue(TEXT("The clear coat bottom normal defines one getter"), HasLine(Source, TEXT("#define NUM_MATERIAL_OUTPUTS_GETCLEARCOATBOTTOMNORMAL 1")));
		TestTrue(TEXT("The bent normal defines one getter"), HasLine(Source, TEXT("#define NUM_MATERIAL_OUTPUTS_GETBENTNORMAL 1")));
		TestTrue(TEXT("The single layer water output defines four getters"), HasLine(Source, TEXT("#define NUM_MATERIAL_OUTPUTS_GETSINGLELAYERWATERMATERIALOUTPUT 4")));
		TestTrue(TEXT("The thin translucent output defines two getters"), HasLine(Source, TEXT("#define NUM_MATERIAL_OUTPUTS_GETTHINTRANSLUCENTMATERIALOUTPUT 2")));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
