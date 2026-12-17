// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionPanner.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionSmoothStep.h"
#include "Materials/MaterialExpressionStep.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "MaterialShared.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialTranslationLegacyAnimationTests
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

	// Translates the material with the legacy translator, which runs the Compile of each expression through FHLSLMaterialTranslator,
	// and returns the generated Material.ush. Reports the compile errors and returns an empty string when it fails.
	static FString TranslateLegacy(FAutomationTestBase& Test, UMaterial& Material)
	{
		FMaterialResource Resource;
		Resource.SetMaterial(&Material, nullptr, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);
		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);

		TArray<FString> CompileErrors;
		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = GetMaxSupportedFeatureLevel(Resource.GetShaderPlatform());
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		Params.OutCompileErrors = &CompileErrors;
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> Environment;
		const bool bTranslated = MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, Environment) == MaterialTranslation::EMaterialTranslationResult::Succeeded;
		for (const FString& Error : CompileErrors)
		{
			Test.AddError(Error);
		}
		if (!bTranslated || ShaderMapId.bUsingNewHLSLGenerator)
		{
			Test.AddError(TEXT("The legacy translation of the test material failed or ran the new translator."));
			return FString();
		}

		const FString* Source = Environment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}
}

// The legacy translator runs the Compile of each animation and shading vector expression, which moved to translation partials:
// an expression left out of the translation, or compiled to another HLSL function, drops its function from the source. The
// inputs are the game time and the pixel normal, so no function is folded to a constant.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLegacyAnimationTest,
	"System.Engine.Materials.Translation.Legacy.AnimationExpressions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLegacyAnimationTest::RunTest(const FString& Parameters)
{
	using namespace MaterialTranslationLegacyAnimationTests;

	const TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	Material->bMaterialTranslatorProfileOverridden = true;
	Material->MaterialTranslatorProfile = EMaterialTranslatorProfile::Legacy;

	UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
	Time->bOverride_Period = true;
	Time->Period = 2.0f;

	UMaterialExpressionSine* Sine = AddExpression<UMaterialExpressionSine>(*Material);
	Sine->Input.Connect(0, Time);
	UMaterialExpressionCosine* Cosine = AddExpression<UMaterialExpressionCosine>(*Material);
	Cosine->Input.Connect(0, Time);

	UMaterialExpressionPanner* Panner = AddExpression<UMaterialExpressionPanner>(*Material);
	Panner->Time.Connect(0, Time);
	Panner->SpeedX = 3.0f;
	UMaterialExpressionComponentMask* PannerMask = AddExpression<UMaterialExpressionComponentMask>(*Material);
	PannerMask->R = true;
	PannerMask->Input.Connect(0, Panner);

	UMaterialExpressionMax* Max = AddExpression<UMaterialExpressionMax>(*Material);
	Max->A.Connect(0, Sine);
	Max->B.Connect(0, PannerMask);
	UMaterialExpressionMin* Min = AddExpression<UMaterialExpressionMin>(*Material);
	Min->A.Connect(0, Sine);
	Min->B.Connect(0, Cosine);
	UMaterialExpressionStep* Step = AddExpression<UMaterialExpressionStep>(*Material);
	Step->Y.Connect(0, Cosine);
	Step->X.Connect(0, Sine);
	UMaterialExpressionSmoothStep* SmoothStep = AddExpression<UMaterialExpressionSmoothStep>(*Material);
	SmoothStep->Value.Connect(0, Sine);
	SmoothStep->ConstMin = 0.0f;
	SmoothStep->ConstMax = 1.0f;

	UMaterialExpressionFresnel* Fresnel = AddExpression<UMaterialExpressionFresnel>(*Material);
	Fresnel->Exponent = 3.0f;
	UMaterialExpressionMultiply* FresnelStep = AddExpression<UMaterialExpressionMultiply>(*Material);
	FresnelStep->A.Connect(0, Fresnel);
	FresnelStep->B.Connect(0, Step);

	UMaterialExpressionNormalize* NormalizedNormal = AddExpression<UMaterialExpressionNormalize>(*Material);
	NormalizedNormal->VectorInput.Connect(0, AddExpression<UMaterialExpressionPixelNormalWS>(*Material));
	UMaterialExpressionNormalize* NormalizedCamera = AddExpression<UMaterialExpressionNormalize>(*Material);
	NormalizedCamera->VectorInput.Connect(0, AddExpression<UMaterialExpressionCameraVectorWS>(*Material));

	UMaterialEditorOnlyData& Data = *Material->GetEditorOnlyData();
	Data.BaseColor.Connect(0, NormalizedNormal);
	Data.EmissiveColor.Connect(0, NormalizedCamera);
	Data.Metallic.Connect(0, Max);
	Data.Specular.Connect(0, Min);
	Data.Roughness.Connect(0, FresnelStep);
	Data.AmbientOcclusion.Connect(0, SmoothStep);
	Material->UpdateCachedExpressionData();

	const FString Source = TranslateLegacy(*this, *Material);
	UTEST_FALSE(TEXT("The legacy translation produced source"), Source.IsEmpty());

	// The generated source also holds the whole material template, which uses sin, max, normalize and the like, so each check
	// looks for the assignment an expression emits into the material body, with arguments only that expression passes.
	AddInfo(Source);
	UTEST_TRUE(TEXT("Time wraps the game time at its period and Sine scales it to radians"), Source.Contains(TEXT("= (fmod(View.GameTime,2.00000000f) * 6.28318548f);")));
	UTEST_TRUE(TEXT("Sine becomes sin of that time"), Source.Contains(TEXT("= sin(Local")));
	UTEST_TRUE(TEXT("Cosine becomes cos of that time"), Source.Contains(TEXT("= cos(Local")));
	UTEST_TRUE(TEXT("Panner scrolls the texture coordinate by the time and its speed"), Source.Contains(TEXT("= (fmod(View.GameTime,2.00000000f) * 3.00000000f);")) && Source.Contains(TEXT("= (MaterialFloat2(Local")));
	UTEST_TRUE(TEXT("Max becomes max of two locals"), Source.Contains(TEXT("= max(DERIV_BASE_VALUE(Local")));
	UTEST_TRUE(TEXT("Min becomes min of two locals"), Source.Contains(TEXT("= min(DERIV_BASE_VALUE(Local")));
	UTEST_TRUE(TEXT("Step becomes step of two locals"), Source.Contains(TEXT("= step(DERIV_BASE_VALUE(Local")));
	UTEST_TRUE(TEXT("SmoothStep becomes smoothstep with its constant range"), Source.Contains(TEXT("= smoothstep(0.00000000f,1.00000000f,DERIV_BASE_VALUE(Local")));
	UTEST_TRUE(TEXT("Fresnel dots the pixel normal with the camera vector and raises it to its exponent"),
		Source.Contains(TEXT("= dot(Parameters.WorldNormal,Parameters.CameraVector);")) && Source.Contains(TEXT("PositiveClampedPow(Local")) && Source.Contains(TEXT(",3.00000000f);")));
	UTEST_TRUE(TEXT("Normalize of the pixel normal"), Source.Contains(TEXT("= normalize(Parameters.WorldNormal);")));
	UTEST_TRUE(TEXT("Normalize of the camera vector"), Source.Contains(TEXT("= normalize(Parameters.CameraVector);")));
	return true;
}

#endif
