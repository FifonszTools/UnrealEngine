// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The switch, static, replace, custom output and material attributes expressions that moved from Engine to MaterialBuild, which a
// cooker without Engine loads and translates. Constant inputs are distinct values, so the expected value names the branch that
// was taken, and the value of the branch that was not taken is looked for in the generated source to prove it was dropped.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionAbsorptionMediumMaterialOutput.h"
#include "Materials/MaterialExpressionBentNormalCustomOutput.h"
#include "Materials/MaterialExpressionBindlessSwitch.h"
#include "Materials/MaterialExpressionBlend.h"
#include "Materials/MaterialExpressionBlendMaterialAttributes.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionClearCoatNormalCustomOutput.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionDataDrivenShaderPlatformInfoSwitch.h"
#include "Materials/MaterialExpressionError.h"
#include "Materials/MaterialExpressionFeatureLevelSwitch.h"
#include "Materials/MaterialExpressionFirstPersonOutput.h"
#include "Materials/MaterialExpressionGIReplace.h"
#include "Materials/MaterialExpressionLightmassReplace.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialLayerOutput.h"
#include "Materials/MaterialExpressionMaterialProxyReplace.h"
#include "Materials/MaterialExpressionMotionVectorWorldOffsetOutput.h"
#include "Materials/MaterialExpressionNaniteReplace.h"
#include "Materials/MaterialExpressionPathTracingQualitySwitch.h"
#include "Materials/MaterialExpressionPathTracingRayTypeSwitch.h"
#include "Materials/MaterialExpressionPreviousFrameSwitch.h"
#include "Materials/MaterialExpressionQualitySwitch.h"
#include "Materials/MaterialExpressionRayTracingQualitySwitch.h"
#include "Materials/MaterialExpressionReflectionCapturePassSwitch.h"
#include "Materials/MaterialExpressionRequiredSamplersSwitch.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureOutput.h"
#include "Materials/MaterialExpressionRuntimeVirtualTextureReplace.h"
#include "Materials/MaterialExpressionShaderStageSwitch.h"
#include "Materials/MaterialExpressionShadingModel.h"
#include "Materials/MaterialExpressionShadingPathSwitch.h"
#include "Materials/MaterialExpressionShadowReplace.h"
#include "Materials/MaterialExpressionSingleLayerWaterMaterialOutput.h"
#include "Materials/MaterialExpressionStaticBool.h"
#include "Materials/MaterialExpressionStaticBoolParameter.h"
#include "Materials/MaterialExpressionStaticComponentMaskParameter.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionSubsurfaceMediumMaterialOutput.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTangentOutput.h"
#include "Materials/MaterialExpressionTemporalResponsivenessOutput.h"
#include "Materials/MaterialExpressionThinTranslucentMaterialOutput.h"
#include "Materials/MaterialExpressionTranslucentShadowBlurRadius.h"
#include "Materials/MaterialExpressionVirtualTextureFeatureSwitch.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialOutput.h"
#include "RenderUtils.h"
#include "ShaderPlatformConfig.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* B2Scalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionConstant3Vector* B2Vector3(UMaterial& Material)
	{
		UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Constant->Constant = FLinearColor(0.25f, 0.5f, 0.75f);
		return Constant;
	}

	UMaterialExpressionStaticBool* B2StaticBool(UMaterial& Material, bool bValue)
	{
		UMaterialExpressionStaticBool* Condition = AddExpression<UMaterialExpressionStaticBool>(Material);
		Condition->Value = bValue;
		return Condition;
	}

	// Translates a material whose roughness is the output of Expression and returns the generated Material.ush.
	FString B2Source(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.MaterialSource;
	}

	// The roughness of a material whose roughness is the output of Expression, which must have folded to a scalar.
	float B2FoldedRoughness(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		const FString Text = Translation.GetPixelInput(TEXT("Roughness"));
		INFO(Text);
		REQUIRE(!Text.IsEmpty());
		// "0.375f" and "0.375" both read as the folded number, anything else reads as 0 and fails the comparison
		return FCString::Atof(*Text);
	}

	FString B2Caption(const UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT("|"));
	}

	TArray<FString> B2Lines(const FString& Source)
	{
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (FString& Line : Lines)
		{
			Line.TrimStartAndEndInline();
		}
		return Lines;
	}

	// Whether the source holds a whole line equal to ExactLine, so the shared template cannot match by containing the text.
	bool B2HasLine(const FString& Source, const TCHAR* ExactLine)
	{
		return B2Lines(Source).ContainsByPredicate([ExactLine](const FString& Line) { return Line.Equals(ExactLine, ESearchCase::CaseSensitive); });
	}

	// Whether the source holds "select(Condition, TrueText..., FalseText...)", where the condition is the builtin spelled inline or
	// a local assigned from it, and the arms keep that order. TrueText and FalseText are the prefixes of the arm constants.
	bool B2HasSelect(const FString& Source, const TCHAR* Condition, const TCHAR* TrueText, const TCHAR* FalseText)
	{
		const TArray<FString> Lines = B2Lines(Source);
		for (const FString& Line : Lines)
		{
			const int32 SelectStart = Line.Find(TEXT("select("), ESearchCase::CaseSensitive);
			if (SelectStart == INDEX_NONE)
			{
				continue;
			}
			const int32 ArgStart = SelectStart + 7;
			const int32 Comma = Line.Find(TEXT(","), ESearchCase::CaseSensitive, ESearchDir::FromStart, ArgStart);
			if (Comma == INDEX_NONE)
			{
				continue;
			}
			const int32 TruePos = Line.Find(TrueText, ESearchCase::CaseSensitive, ESearchDir::FromStart, Comma);
			const int32 FalsePos = Line.Find(FalseText, ESearchCase::CaseSensitive, ESearchDir::FromStart, Comma);
			if (TruePos == INDEX_NONE || FalsePos == INDEX_NONE || TruePos > FalsePos)
			{
				continue;
			}
			const FString Argument = Line.Mid(ArgStart, Comma - ArgStart).TrimStartAndEnd();
			if (Argument.Equals(Condition, ESearchCase::CaseSensitive))
			{
				return true;
			}
			const FString Declaration = FString::Printf(TEXT("%s = %s;"), *Argument, Condition);
			if (Lines.ContainsByPredicate([&Declaration](const FString& Other) { return Other.EndsWith(Declaration, ESearchCase::CaseSensitive); }))
			{
				return true;
			}
		}
		return false;
	}

	// A material with a Make connected to the roughness through a Break output.
	UMaterialExpressionMakeMaterialAttributes* B2Make(UMaterial& Material)
	{
		return AddExpression<UMaterialExpressionMakeMaterialAttributes>(Material);
	}

	UMaterialExpressionBreakMaterialAttributes* B2Break(UMaterial& Material, UMaterialExpression* Attributes)
	{
		UMaterialExpressionBreakMaterialAttributes* Break = AddExpression<UMaterialExpressionBreakMaterialAttributes>(Material);
		Break->MaterialAttributes.Connect(0, Attributes);
		return Break;
	}

}

// Saved materials and config name the classes, enums and structs by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch2Expressions::The classes keep their Engine paths", "[MaterialBuild][Batch2Expressions]")
{
	CHECK(UMaterialExpressionSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSwitch"));
	CHECK(UMaterialExpressionQualitySwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionQualitySwitch"));
	CHECK(UMaterialExpressionShadingPathSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionShadingPathSwitch"));
	CHECK(UMaterialExpressionFeatureLevelSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFeatureLevelSwitch"));
	CHECK(UMaterialExpressionPathTracingQualitySwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPathTracingQualitySwitch"));
	CHECK(UMaterialExpressionPathTracingRayTypeSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPathTracingRayTypeSwitch"));
	CHECK(UMaterialExpressionRayTracingQualitySwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRayTracingQualitySwitch"));
	CHECK(UMaterialExpressionRequiredSamplersSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRequiredSamplersSwitch"));
	CHECK(UMaterialExpressionShaderStageSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionShaderStageSwitch"));
	CHECK(UMaterialExpressionPreviousFrameSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPreviousFrameSwitch"));
	CHECK(UMaterialExpressionBindlessSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBindlessSwitch"));
	CHECK(UMaterialExpressionDataDrivenShaderPlatformInfoSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDataDrivenShaderPlatformInfoSwitch"));
	CHECK(UMaterialExpressionVirtualTextureFeatureSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionVirtualTextureFeatureSwitch"));
	CHECK(UMaterialExpressionReflectionCapturePassSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionReflectionCapturePassSwitch"));
	CHECK(UMaterialExpressionStaticBool::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStaticBool"));
	CHECK(UMaterialExpressionStaticBoolParameter::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStaticBoolParameter"));
	CHECK(UMaterialExpressionStaticComponentMaskParameter::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStaticComponentMaskParameter"));
	CHECK(UMaterialExpressionStaticSwitch::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStaticSwitch"));
	CHECK(UMaterialExpressionStaticSwitchParameter::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStaticSwitchParameter"));
	CHECK(UMaterialExpressionGIReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionGIReplace"));
	CHECK(UMaterialExpressionLightmassReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLightmassReplace"));
	CHECK(UMaterialExpressionMaterialProxyReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMaterialProxyReplace"));
	CHECK(UMaterialExpressionNaniteReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionNaniteReplace"));
	CHECK(UMaterialExpressionShadowReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionShadowReplace"));
	CHECK(UMaterialExpressionRuntimeVirtualTextureReplace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRuntimeVirtualTextureReplace"));
	CHECK(UMaterialExpressionAbsorptionMediumMaterialOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAbsorptionMediumMaterialOutput"));
	CHECK(UMaterialExpressionBentNormalCustomOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBentNormalCustomOutput"));
	CHECK(UMaterialExpressionClearCoatNormalCustomOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionClearCoatNormalCustomOutput"));
	CHECK(UMaterialExpressionFirstPersonOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFirstPersonOutput"));
	CHECK(UMaterialExpressionMaterialLayerOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMaterialLayerOutput"));
	CHECK(UMaterialExpressionMotionVectorWorldOffsetOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMotionVectorWorldOffsetOutput"));
	CHECK(UMaterialExpressionRuntimeVirtualTextureOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRuntimeVirtualTextureOutput"));
	CHECK(UMaterialExpressionSingleLayerWaterMaterialOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSingleLayerWaterMaterialOutput"));
	CHECK(UMaterialExpressionSubsurfaceMediumMaterialOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSubsurfaceMediumMaterialOutput"));
	CHECK(UMaterialExpressionThinTranslucentMaterialOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionThinTranslucentMaterialOutput"));
	CHECK(UMaterialExpressionTangentOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTangentOutput"));
	CHECK(UMaterialExpressionTemporalResponsivenessOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTemporalResponsivenessOutput"));
	CHECK(UMaterialExpressionTranslucentShadowBlurRadius::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTranslucentShadowBlurRadius"));
	CHECK(UMaterialExpressionVolumetricAdvancedMaterialOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionVolumetricAdvancedMaterialOutput"));
	CHECK(UMaterialExpressionShadingModel::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionShadingModel"));
	CHECK(UMaterialExpressionError::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionError"));
	CHECK(UMaterialExpressionMakeMaterialAttributes::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMakeMaterialAttributes"));
	CHECK(UMaterialExpressionBreakMaterialAttributes::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBreakMaterialAttributes"));
	CHECK(UMaterialExpressionBlendMaterialAttributes::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBlendMaterialAttributes"));
	CHECK(UMaterialExpressionLegacyBlendMaterialAttributes::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLegacyBlendMaterialAttributes"));
	CHECK(UMaterialExpressionBlend::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBlend"));
	// Saved expressions store these enums and structs by their /Script/Engine paths.
	CHECK(StaticEnum<ESwitchMaterialOutputType>()->GetPathName() == TEXT("/Script/Engine.ESwitchMaterialOutputType"));
	CHECK(StaticEnum<EDataDrivenShaderPlatformInfoCondition>()->GetPathName() == TEXT("/Script/Engine.EDataDrivenShaderPlatformInfoCondition"));
	CHECK(StaticEnum<EMaterialExpressionBlendMode>()->GetPathName() == TEXT("/Script/Engine.EMaterialExpressionBlendMode"));
	CHECK(StaticEnum<EMaterialAttributeBlend::Type>()->GetPathName() == TEXT("/Script/Engine.EMaterialAttributeBlend"));
	CHECK(StaticEnum<EMaterialAttributeBlendFunction::Type>()->GetPathName() == TEXT("/Script/Engine.EMaterialAttributeBlendFunction"));
	CHECK(StaticEnum<EMaterialExpressionErrorType>()->GetPathName() == TEXT("/Script/Engine.EMaterialExpressionErrorType"));
	CHECK(FSwitchCustomInput::StaticStruct()->GetPathName() == TEXT("/Script/Engine.SwitchCustomInput"));
	CHECK(FDataDrivenShaderPlatformInfoInput::StaticStruct()->GetPathName() == TEXT("/Script/Engine.DataDrivenShaderPlatformInfoInput"));
}

TEST_CASE("MaterialBuild::Batch2Expressions::The editor captions", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B2Caption(AddExpression<UMaterialExpressionSwitch>(*Material)) == TEXT("Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionQualitySwitch>(*Material)) == TEXT("Quality Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionShadingPathSwitch>(*Material)) == TEXT("Shading Path Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionFeatureLevelSwitch>(*Material)) == TEXT("Feature Level Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionPathTracingQualitySwitch>(*Material)) == TEXT("PathTracingQualitySwitchReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionPathTracingRayTypeSwitch>(*Material)) == TEXT("PathTracingRayTypeSwitch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionRayTracingQualitySwitch>(*Material)) == TEXT("RayTracingQualitySwitchReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionRequiredSamplersSwitch>(*Material)) == TEXT("Required Samplers Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionShaderStageSwitch>(*Material)) == TEXT("Shader Stage Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionPreviousFrameSwitch>(*Material)) == TEXT("PreviousFrameSwitch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionBindlessSwitch>(*Material)) == TEXT("Bindless Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionDataDrivenShaderPlatformInfoSwitch>(*Material)) == TEXT("ShaderPlatformInfo Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionVirtualTextureFeatureSwitch>(*Material)) == TEXT("VirtualTextureFeatureSwitch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionReflectionCapturePassSwitch>(*Material)) == TEXT("Reflection Capture Pass Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionGIReplace>(*Material)) == TEXT("GIReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionLightmassReplace>(*Material)) == TEXT("LightmassReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionMaterialProxyReplace>(*Material)) == TEXT("MaterialProxyReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionNaniteReplace>(*Material)) == TEXT("Nanite Pass Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionShadowReplace>(*Material)) == TEXT("Shadow Pass Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionRuntimeVirtualTextureReplace>(*Material)) == TEXT("RuntimeVirtualTextureReplace"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionStaticSwitch>(*Material)) == TEXT("Switch"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material)) == TEXT("MakeMaterialAttributes"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionBreakMaterialAttributes>(*Material)) == TEXT("BreakMaterialAttributes"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionBlendMaterialAttributes>(*Material)) == TEXT("BlendMaterialAttributes"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionBlend>(*Material)) == TEXT("Blend"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionError>(*Material)) == TEXT("Error"));

	// The static bool captions show the value they hold, which the editor reads at a glance.
	UMaterialExpressionStaticBool* StaticBool = AddExpression<UMaterialExpressionStaticBool>(*Material);
	StaticBool->Value = true;
	CHECK(B2Caption(StaticBool) == TEXT("Static Bool (True)"));
	StaticBool->Value = false;
	CHECK(B2Caption(StaticBool) == TEXT("Static Bool (False)"));

	UMaterialExpressionStaticBoolParameter* BoolParameter = AddExpression<UMaterialExpressionStaticBoolParameter>(*Material);
	BoolParameter->ParameterName = TEXT("BoolParam");
	BoolParameter->DefaultValue = true;
	CHECK(B2Caption(BoolParameter) == TEXT("Static Bool Param (True)|'BoolParam'"));
	UMaterialExpressionStaticSwitchParameter* SwitchParameter = AddExpression<UMaterialExpressionStaticSwitchParameter>(*Material);
	SwitchParameter->ParameterName = TEXT("SwitchParam");
	SwitchParameter->DefaultValue = false;
	CHECK(B2Caption(SwitchParameter) == TEXT("Switch Param (False)|'SwitchParam'"));
	// The shading model caption lists the shading model name first and "Shading Model" last, which the editor shows in bold.
	CHECK(B2Caption(AddExpression<UMaterialExpressionShadingModel>(*Material)).EndsWith(TEXT("|Shading Model")));

	CHECK(B2Caption(AddExpression<UMaterialExpressionAbsorptionMediumMaterialOutput>(*Material)) == TEXT("Absorption Medium (Path Tracer Only)"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionBentNormalCustomOutput>(*Material)) == TEXT("BentNormal"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionClearCoatNormalCustomOutput>(*Material)) == TEXT("ClearCoatBottomNormal"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionFirstPersonOutput>(*Material)) == TEXT("First Person Output"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionMotionVectorWorldOffsetOutput>(*Material)) == TEXT("Motion Vector World Offset (Per-Pixel)"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionRuntimeVirtualTextureOutput>(*Material)) == TEXT("Runtime Virtual Texture Output"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionSingleLayerWaterMaterialOutput>(*Material)) == TEXT("Single Layer Water Material"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionSubsurfaceMediumMaterialOutput>(*Material)) == TEXT("Subsurface Medium (Path Tracer Only)"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionThinTranslucentMaterialOutput>(*Material)) == TEXT("Thin Translucent Material"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionTangentOutput>(*Material)) == TEXT("Tangent output"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionTemporalResponsivenessOutput>(*Material)) == TEXT("Temporal Responsiveness"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionTranslucentShadowBlurRadius>(*Material)) == TEXT("Translucent Shadow Blur Radius"));
	CHECK(B2Caption(AddExpression<UMaterialExpressionVolumetricAdvancedMaterialOutput>(*Material)) == TEXT("Volumetric Advanced Output"));
}

// The shader reads a custom output through the function name, and the output count decides how many getters exist, so a changed
// pin count or function name leaves the shader without a getter it calls.
TEST_CASE("MaterialBuild::Batch2Expressions::The custom outputs keep their function names and pin counts", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	const auto CheckOutput = [&Material](UMaterialExpressionCustomOutput* Output, const TCHAR* FunctionName, int32 NumOutputs)
	{
		INFO(FunctionName);
		CHECK(Output->GetFunctionName() == FunctionName);
		CHECK(Output->GetNumOutputs() == NumOutputs);
	};
	CheckOutput(AddExpression<UMaterialExpressionAbsorptionMediumMaterialOutput>(*Material), TEXT("GetAbsorptionMediumMaterialOutput"), 1);
	CheckOutput(AddExpression<UMaterialExpressionFirstPersonOutput>(*Material), TEXT("GetFirstPersonOutput"), 1);
	CheckOutput(AddExpression<UMaterialExpressionMotionVectorWorldOffsetOutput>(*Material), TEXT("GetMotionVectorWorldOffsetOutput"), 1);
	CheckOutput(AddExpression<UMaterialExpressionRuntimeVirtualTextureOutput>(*Material), TEXT("GetVirtualTextureOutput"), 9);
	CheckOutput(AddExpression<UMaterialExpressionSingleLayerWaterMaterialOutput>(*Material), TEXT("GetSingleLayerWaterMaterialOutput"), 4);
	CheckOutput(AddExpression<UMaterialExpressionSubsurfaceMediumMaterialOutput>(*Material), TEXT("GetSubsurfaceMediumMaterialOutput"), 2);
	CheckOutput(AddExpression<UMaterialExpressionTemporalResponsivenessOutput>(*Material), TEXT("GetTemporalResponsivenessOutput"), 1);
	CheckOutput(AddExpression<UMaterialExpressionThinTranslucentMaterialOutput>(*Material), TEXT("GetThinTranslucentMaterialOutput"), 2);
	CheckOutput(AddExpression<UMaterialExpressionTranslucentShadowBlurRadius>(*Material), TEXT("GetTranslucentShadowBlurRadius"), 1);
	CheckOutput(AddExpression<UMaterialExpressionVolumetricAdvancedMaterialOutput>(*Material), TEXT("GetVolumetricAdvancedMaterialOutput"), 7);
	// A material layer output names its pin like the material attributes output it stands for.
	CHECK(AddExpression<UMaterialExpressionMaterialLayerOutput>(*Material)->OutputName == TEXT("Material Attributes"));
}

// The custom output Build code is not run here: the Engine-free host gathers no custom output expressions.
// The legacy Batch2Expressions automation test covers the emitted getter counts in Engine.

TEST_CASE("MaterialBuild::Batch2Expressions::A static switch takes the branch its condition names", "[MaterialBuild][Batch2Expressions]")
{
	// A is the True pin and B the False pin. The constants are not used elsewhere in the template, so the unused one must not appear.
	for (const bool bCondition : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStaticSwitch* Switch = AddExpression<UMaterialExpressionStaticSwitch>(*Material);
		Switch->A.Connect(0, B2Scalar(*Material, 0.3125f));
		Switch->B.Connect(0, B2Scalar(*Material, 0.8125f));
		Switch->Value.Connect(0, B2StaticBool(*Material, bCondition));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Switch);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		CHECK(FMath::IsNearlyEqual(FCString::Atof(*Translation.GetPixelInput(TEXT("Roughness"))), bCondition ? 0.3125f : 0.8125f));
		CHECK(!Translation.MaterialSource.Contains(bCondition ? TEXT("0.8125") : TEXT("0.3125")));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::A static switch with no condition connected uses its default value", "[MaterialBuild][Batch2Expressions]")
{
	for (const bool bDefault : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStaticSwitch* Switch = AddExpression<UMaterialExpressionStaticSwitch>(*Material);
		Switch->A.Connect(0, B2Scalar(*Material, 0.3125f));
		Switch->B.Connect(0, B2Scalar(*Material, 0.8125f));
		Switch->DefaultValue = bDefault;
		CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), bDefault ? 0.3125f : 0.8125f));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::A static switch parameter takes the branch of its default value", "[MaterialBuild][Batch2Expressions]")
{
	for (const bool bDefault : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStaticSwitchParameter* Switch = AddExpression<UMaterialExpressionStaticSwitchParameter>(*Material);
		Switch->ParameterName = TEXT("Batch2Switch");
		Switch->DefaultValue = bDefault;
		Switch->A.Connect(0, B2Scalar(*Material, 0.3125f));
		Switch->B.Connect(0, B2Scalar(*Material, 0.8125f));
		CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), bDefault ? 0.3125f : 0.8125f));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::A static bool parameter feeds its default value to a static switch", "[MaterialBuild][Batch2Expressions]")
{
	for (const bool bDefault : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStaticBoolParameter* Parameter = AddExpression<UMaterialExpressionStaticBoolParameter>(*Material);
		Parameter->ParameterName = TEXT("Batch2Bool");
		Parameter->DefaultValue = bDefault;
		UMaterialExpressionStaticSwitch* Switch = AddExpression<UMaterialExpressionStaticSwitch>(*Material);
		Switch->A.Connect(0, B2Scalar(*Material, 0.3125f));
		Switch->B.Connect(0, B2Scalar(*Material, 0.8125f));
		Switch->Value.Connect(0, Parameter);
		CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), bDefault ? 0.3125f : 0.8125f));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::A switch takes the input its constant selector floors to", "[MaterialBuild][Batch2Expressions]")
{
	const auto Run = [](float SwitchValue)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSwitch* Switch = AddExpression<UMaterialExpressionSwitch>(*Material);
		Switch->ConstSwitchValue = SwitchValue;
		Switch->ConstDefault = 0.9375f;
		Switch->Inputs.SetNum(3);
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Switch->Inputs[Index].Input.Connect(0, B2Scalar(*Material, 0.125f * (Index + 1)));
		}
		return B2FoldedRoughness(*Material, Switch);
	};
	// 1.5 floors to input 1 (0.25), not input 2 (rounding) and not input 0
	CHECK(FMath::IsNearlyEqual(Run(1.5f), 0.25f));
	CHECK(FMath::IsNearlyEqual(Run(0.0f), 0.125f));
	// A selector without an input takes the default
	CHECK(FMath::IsNearlyEqual(Run(7.0f), 0.9375f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A quality switch takes the input of the translated quality level", "[MaterialBuild][Batch2Expressions]")
{
	// The test translation is at High quality. Every level has its own value, so any other index gives another value.
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionQualitySwitch* Switch = AddExpression<UMaterialExpressionQualitySwitch>(*Material);
	Switch->Default.Connect(0, B2Scalar(*Material, 0.9375f));
	for (int32 Level = 0; Level < EMaterialQualityLevel::Num; ++Level)
	{
		Switch->Inputs[Level].Connect(0, B2Scalar(*Material, 0.0625f * (Level + 1)));
	}
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), 0.0625f * (EMaterialQualityLevel::High + 1)));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A quality switch falls back to its default when the quality level has no input", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionQualitySwitch* Switch = AddExpression<UMaterialExpressionQualitySwitch>(*Material);
	Switch->Default.Connect(0, B2Scalar(*Material, 0.9375f));
	Switch->Inputs[EMaterialQualityLevel::Low].Connect(0, B2Scalar(*Material, 0.0625f));
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), 0.9375f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A feature level switch takes the input of the translated feature level", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionFeatureLevelSwitch* Switch = AddExpression<UMaterialExpressionFeatureLevelSwitch>(*Material);
	Switch->Default.Connect(0, B2Scalar(*Material, 0.9375f));
	for (int32 Level = 0; Level < ERHIFeatureLevel::Num; ++Level)
	{
		Switch->Inputs[Level].Connect(0, B2Scalar(*Material, 0.03125f * (Level + 1)));
	}
	// The translation is SM6, which the switch maps to the feature level it has an input for
	const int32 Expected = Switch->GetFeatureLevelToCompile(SP_PCD3D_SM6, ERHIFeatureLevel::SM6);
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), 0.03125f * (Expected + 1)));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A shading path switch takes the input of the translated shading path", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionShadingPathSwitch* Switch = AddExpression<UMaterialExpressionShadingPathSwitch>(*Material);
	Switch->Default.Connect(0, B2Scalar(*Material, 0.9375f));
	for (int32 Path = 0; Path < ERHIShadingPath::Num; ++Path)
	{
		Switch->Inputs[Path].Connect(0, B2Scalar(*Material, 0.125f * (Path + 1)));
	}
	const int32 Expected = Switch->GetShadingPathToCompile(SP_PCD3D_SM6, ERHIFeatureLevel::SM6, EMaterialQualityLevel::High);
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), 0.125f * (Expected + 1)));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A required samplers switch compares the count with the platform limit", "[MaterialBuild][Batch2Expressions]")
{
	// One sampler fits every platform and a million fits none, so the two inputs are told apart without knowing the SM6 limit.
	const auto Run = [](int32 RequiredSamplers)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionRequiredSamplersSwitch* Switch = AddExpression<UMaterialExpressionRequiredSamplersSwitch>(*Material);
		Switch->RequiredSamplers = RequiredSamplers;
		Switch->InputTrue.Connect(0, B2Scalar(*Material, 0.3125f));
		Switch->InputFalse.Connect(0, B2Scalar(*Material, 0.8125f));
		return B2FoldedRoughness(*Material, Switch);
	};
	CHECK(FMath::IsNearlyEqual(Run(1), 0.3125f));
	CHECK(FMath::IsNearlyEqual(Run(1000000), 0.8125f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A virtual texture feature switch follows the platform support", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionVirtualTextureFeatureSwitch* Switch = AddExpression<UMaterialExpressionVirtualTextureFeatureSwitch>(*Material);
	Switch->Yes.Connect(0, B2Scalar(*Material, 0.3125f));
	Switch->No.Connect(0, B2Scalar(*Material, 0.8125f));
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), UseVirtualTexturing(SP_PCD3D_SM6) ? 0.3125f : 0.8125f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A bindless switch follows the bindless configuration of the platform", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionBindlessSwitch* Switch = AddExpression<UMaterialExpressionBindlessSwitch>(*Material);
	Switch->Default.Connect(0, B2Scalar(*Material, 0.3125f));
	Switch->Bindless.Connect(0, B2Scalar(*Material, 0.8125f));
	const ERHIBindlessConfiguration Configuration = FShaderPlatformConfig::GetBindlessConfiguration(SP_PCD3D_SM6);
	const bool bBindless = Configuration == ERHIBindlessConfiguration::All || Configuration == ERHIBindlessConfiguration::Minimal;
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, Switch), bBindless ? 0.8125f : 0.3125f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A shader platform info switch with no condition reports it", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionDataDrivenShaderPlatformInfoSwitch* Switch = AddExpression<UMaterialExpressionDataDrivenShaderPlatformInfoSwitch>(*Material);
	Switch->InputTrue.Connect(0, B2Scalar(*Material, 0.3125f));
	Switch->InputFalse.Connect(0, B2Scalar(*Material, 0.8125f));
	Material->GetEditorOnlyData()->Roughness.Connect(0, Switch);
	const FTranslation Translation = Translate(*Material);
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.HasError(TEXT("is using a DataDrivenShaderPlatformInfoSwitch whose condition is invalid")));
}

// A pass replace chooses at run time, so the source selects on the pass state with the special input first.
TEST_CASE("MaterialBuild::Batch2Expressions::The replace expressions select the special input on their pass state", "[MaterialBuild][Batch2Expressions]")
{
	// Default is 0.375 and the special input 0.875, and the select is "select(state, special, default)".
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionShadowReplace* Replace = AddExpression<UMaterialExpressionShadowReplace>(*Material);
		Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
		Replace->Shadow.Connect(0, B2Scalar(*Material, 0.875f));
		CHECK(B2HasSelect(B2Source(*Material, Replace), TEXT("GetShadowReplaceState()"), TEXT("0.875"), TEXT("0.375")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLightmassReplace* Replace = AddExpression<UMaterialExpressionLightmassReplace>(*Material);
		Replace->Realtime.Connect(0, B2Scalar(*Material, 0.375f));
		Replace->Lightmass.Connect(0, B2Scalar(*Material, 0.875f));
		CHECK(B2HasSelect(B2Source(*Material, Replace), TEXT("GetLightmassReplaceState()"), TEXT("0.875"), TEXT("0.375")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionReflectionCapturePassSwitch* Replace = AddExpression<UMaterialExpressionReflectionCapturePassSwitch>(*Material);
		Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
		Replace->Reflection.Connect(0, B2Scalar(*Material, 0.875f));
		CHECK(B2HasSelect(B2Source(*Material, Replace), TEXT("GetReflectionCapturePassSwitchState()"), TEXT("0.875"), TEXT("0.375")));
	}
	{
		// The dynamic indirect input is used when the GI state is set, the direct default otherwise, and the static input is never read at run time.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionGIReplace* Replace = AddExpression<UMaterialExpressionGIReplace>(*Material);
		Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
		Replace->StaticIndirect.Connect(0, B2Scalar(*Material, 0.5625f));
		Replace->DynamicIndirect.Connect(0, B2Scalar(*Material, 0.875f));
		const FString Source = B2Source(*Material, Replace);
		CHECK(B2HasSelect(Source, TEXT("GetGIReplaceState()"), TEXT("0.875"), TEXT("0.375")));
		CHECK(!Source.Contains(TEXT("0.5625")));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::The nanite replace follows the platform nanite support", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionNaniteReplace* Replace = AddExpression<UMaterialExpressionNaniteReplace>(*Material);
	Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
	Replace->Nanite.Connect(0, B2Scalar(*Material, 0.875f));
	const FString Source = B2Source(*Material, Replace);
	if (FDataDrivenShaderPlatformInfo::GetSupportsNanite(SP_PCD3D_SM6))
	{
		CHECK(B2HasSelect(Source, TEXT("GetNaniteReplaceState()"), TEXT("0.875"), TEXT("0.375")));
	}
	else
	{
		// Without nanite the nanite input is dropped and the default flows through
		CHECK(!Source.Contains(TEXT("0.875")));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::The runtime virtual texture replace follows the platform virtual texture support", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionRuntimeVirtualTextureReplace* Replace = AddExpression<UMaterialExpressionRuntimeVirtualTextureReplace>(*Material);
	Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
	Replace->VirtualTextureOutput.Connect(0, B2Scalar(*Material, 0.875f));
	const FString Source = B2Source(*Material, Replace);
	if (UseVirtualTexturing(SP_PCD3D_SM6))
	{
		CHECK(B2HasSelect(Source, TEXT("GetIsRuntimeVirtualTextureOutputPass()"), TEXT("0.875"), TEXT("0.375")));
	}
	else
	{
		// The branch is compiled out and only the default is emitted
		CHECK(!Source.Contains(TEXT("0.875")));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::The material proxy replace takes the realtime input outside material bakes", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionMaterialProxyReplace* Replace = AddExpression<UMaterialExpressionMaterialProxyReplace>(*Material);
	Replace->Realtime.Connect(0, B2Scalar(*Material, 0.3125f));
	Replace->MaterialProxy.Connect(0, B2Scalar(*Material, 0.8125f));
	Material->GetEditorOnlyData()->Roughness.Connect(0, Replace);
	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(FMath::IsNearlyEqual(FCString::Atof(*Translation.GetPixelInput(TEXT("Roughness"))), 0.3125f));
	CHECK(!Translation.MaterialSource.Contains(TEXT("0.8125")));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A missing replace input fails the translation", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionShadowReplace* Replace = AddExpression<UMaterialExpressionShadowReplace>(*Material);
	Replace->Default.Connect(0, B2Scalar(*Material, 0.375f));
	Material->GetEditorOnlyData()->Roughness.Connect(0, Replace);
	CHECK(!Translate(*Material).bSucceeded);
}

TEST_CASE("MaterialBuild::Batch2Expressions::An error expression reports its message", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionError* Error = AddExpression<UMaterialExpressionError>(*Material);
	Error->Message = TEXT("Batch2 error message");
	Error->Type = EMaterialExpressionErrorType::Float1;
	Material->GetEditorOnlyData()->Roughness.Connect(0, Error);
	const FTranslation Translation = Translate(*Material);
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.HasError(TEXT("Batch2 error message")));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A material attributes round trip returns each pin its own value", "[MaterialBuild][Batch2Expressions]")
{
	// Every pin gets its own value, so a pin read from the wrong output index reads another pin's value.
	struct FPin
	{
		int32 BreakOutput;
		float Value;
		float UnsetValue;
	};
	// Break output indices: 1 Metallic, 2 Specular, 3 Roughness, 6 Opacity, 14 AmbientOcclusion. Unset Metallic is 0.
	const FPin Pins[] = { { 1, 0.125f, 0.0f }, { 2, 0.25f, 0.5f }, { 3, 0.375f, 0.5f }, { 6, 0.625f, 1.0f }, { 14, 0.875f, 1.0f } };
	for (const FPin& Pin : Pins)
	{
		INFO(Pin.BreakOutput);
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMakeMaterialAttributes* Make = B2Make(*Material);
		Make->Metallic.Connect(0, B2Scalar(*Material, 0.125f));
		Make->Specular.Connect(0, B2Scalar(*Material, 0.25f));
		Make->Roughness.Connect(0, B2Scalar(*Material, 0.375f));
		Make->Opacity.Connect(0, B2Scalar(*Material, 0.625f));
		Make->AmbientOcclusion.Connect(0, B2Scalar(*Material, 0.875f));
		CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, B2Break(*Material, Make), Pin.BreakOutput), Pin.Value));
	}
}

TEST_CASE("MaterialBuild::Batch2Expressions::A break of an attribute that was never set reads its default", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionMakeMaterialAttributes* Make = B2Make(*Material);
	Make->Roughness.Connect(0, B2Scalar(*Material, 0.375f));
	// Output 1 is Metallic, whose default is 0
	CHECK(FMath::IsNearlyEqual(B2FoldedRoughness(*Material, B2Break(*Material, Make), 1), 0.0f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::The break and make material attributes keep their pin layout", "[MaterialBuild][Batch2Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	const UMaterialExpressionBreakMaterialAttributes* Break = B2Break(*Material, B2Make(*Material));
	// The break has one output per material attribute, in the order saved graphs wire them: the 16 attributes, 8 customized UVs,
	// then pixel depth offset, shading model and displacement.
	REQUIRE(Break->Outputs.Num() == 27);
	CHECK(Break->Outputs[0].OutputName == TEXT("BaseColor"));
	CHECK(Break->Outputs[1].OutputName == TEXT("Metallic"));
	CHECK(Break->Outputs[3].OutputName == TEXT("Roughness"));
	CHECK(Break->Outputs[15].OutputName == TEXT("Refraction"));
	CHECK(Break->Outputs[16].OutputName == TEXT("CustomizedUV0"));
	CHECK(Break->Outputs[23].OutputName == TEXT("CustomizedUV7"));
	CHECK(Break->Outputs[24].OutputName == TEXT("PixelDepthOffset"));
	CHECK(Break->Outputs[25].OutputName == TEXT("ShadingModel"));
	CHECK(Break->Outputs[26].OutputName == TEXT("Displacement"));

	// The connected input mask has one bit per connected pin, at the bit of its material property.
	UMaterialExpressionMakeMaterialAttributes* Make = B2Make(*Material);
	CHECK(Make->GetConnectedInputs() == 0);
	Make->BaseColor.Connect(0, B2Vector3(*Material));
	Make->Roughness.Connect(0, B2Scalar(*Material, 0.5f));
	CHECK(Make->GetConnectedInputs() == ((1ull << uint64(MP_BaseColor)) | (1ull << uint64(MP_Roughness))));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A material attributes blend lerps by its alpha", "[MaterialBuild][Batch2Expressions]")
{
	// Roughness of A is 0.25 and of B 0.75, so alpha 0.25 gives 0.375, and swapped operands would give 0.625.
	const auto Run = [](float Alpha, EMaterialAttributeBlend::Type PixelBlend)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMakeMaterialAttributes* MakeA = B2Make(*Material);
		MakeA->Roughness.Connect(0, B2Scalar(*Material, 0.25f));
		UMaterialExpressionMakeMaterialAttributes* MakeB = B2Make(*Material);
		MakeB->Roughness.Connect(0, B2Scalar(*Material, 0.75f));
		UMaterialExpressionBlendMaterialAttributes* Blend = AddExpression<UMaterialExpressionBlendMaterialAttributes>(*Material);
		Blend->A.Connect(0, MakeA);
		Blend->B.Connect(0, MakeB);
		Blend->Alpha.Connect(0, B2Scalar(*Material, Alpha));
		Blend->PixelAttributeBlendType = PixelBlend;
		return B2FoldedRoughness(*Material, B2Break(*Material, Blend), 3);
	};
	CHECK(FMath::IsNearlyEqual(Run(0.25f, EMaterialAttributeBlend::Blend), 0.375f));
	CHECK(FMath::IsNearlyEqual(Run(0.25f, EMaterialAttributeBlend::UseA), 0.25f));
	CHECK(FMath::IsNearlyEqual(Run(0.25f, EMaterialAttributeBlend::UseB), 0.75f));
}

TEST_CASE("MaterialBuild::Batch2Expressions::A blend lerps its inputs by its alpha", "[MaterialBuild][Batch2Expressions]")
{
	const auto Run = [](EMaterialExpressionBlendMode Mode)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionBlend* Blend = AddExpression<UMaterialExpressionBlend>(*Material);
		Blend->A.Connect(0, B2Scalar(*Material, 0.25f));
		Blend->B.Connect(0, B2Scalar(*Material, 0.75f));
		Blend->Alpha.Connect(0, B2Scalar(*Material, 0.25f));
		Blend->PixelAttributesBlendMode = Mode;
		return B2FoldedRoughness(*Material, Blend);
	};
	CHECK(FMath::IsNearlyEqual(Run(EMaterialExpressionBlendMode::Blend), 0.375f));
	// The blend modes only choose between the sides of material attributes, scalars always lerp.
	CHECK(FMath::IsNearlyEqual(Run(EMaterialExpressionBlendMode::UseA), 0.375f));
	CHECK(FMath::IsNearlyEqual(Run(EMaterialExpressionBlendMode::UseB), 0.375f));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
