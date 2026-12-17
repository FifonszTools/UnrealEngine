// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "ColorManagement/ColorSpace.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionArccosine.h"
#include "Materials/MaterialExpressionArccosineFast.h"
#include "Materials/MaterialExpressionArcsine.h"
#include "Materials/MaterialExpressionArcsineFast.h"
#include "Materials/MaterialExpressionArctangent.h"
#include "Materials/MaterialExpressionArctangent2.h"
#include "Materials/MaterialExpressionArctangent2Fast.h"
#include "Materials/MaterialExpressionArctangentFast.h"
#include "Materials/MaterialExpressionBlackBody.h"
#include "Materials/MaterialExpressionBumpOffset.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionCeil.h"
#include "Materials/MaterialExpressionClip.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionConstantBiasScale.h"
#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionCrossProduct.h"
#include "Materials/MaterialExpressionDDX.h"
#include "Materials/MaterialExpressionDDY.h"
#include "Materials/MaterialExpressionDeriveNormalZ.h"
#include "Materials/MaterialExpressionDesaturation.h"
#include "Materials/MaterialExpressionDistance.h"
#include "Materials/MaterialExpressionExponential.h"
#include "Materials/MaterialExpressionExponential2.h"
#include "Materials/MaterialExpressionFloatToUInt.h"
#include "Materials/MaterialExpressionFmod.h"
#include "Materials/MaterialExpressionGenericConstant.h"
#include "Materials/MaterialExpressionHsvToRgb.h"
#include "Materials/MaterialExpressionIf.h"
#include "Materials/MaterialExpressionIfThenElse.h"
#include "Materials/MaterialExpressionInverseLinearInterpolate.h"
#include "Materials/MaterialExpressionLength.h"
#include "Materials/MaterialExpressionLogarithm.h"
#include "Materials/MaterialExpressionLogarithm10.h"
#include "Materials/MaterialExpressionLogarithm2.h"
#include "Materials/MaterialExpressionLoop.h"
#include "Materials/MaterialExpressionModulo.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionRgbToHsv.h"
#include "Materials/MaterialExpressionRotateAboutAxis.h"
#include "Materials/MaterialExpressionRotator.h"
#include "Materials/MaterialExpressionRound.h"
#include "Materials/MaterialExpressionScalarBlueNoise.h"
#include "Materials/MaterialExpressionSign.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionSphereMask.h"
#include "Materials/MaterialExpressionSquareRoot.h"
#include "Materials/MaterialExpressionSRGBColorToWorkingColorSpace.h"
#include "Materials/MaterialExpressionStaticBool.h"
#include "Materials/MaterialExpressionTangent.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionTruncate.h"
#include "Materials/MaterialExpressionTruncateLWC.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "MaterialShared.h"
#include "Misc/ScopeExit.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialTranslationLegacyBatch1Tests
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

	// The component of a vector expression, as a scalar.
	static UMaterialExpressionComponentMask* AddComponent(UMaterial& Material, UMaterialExpression* Input, int32 Component)
	{
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(Material);
		Mask->R = Component == 0;
		Mask->G = Component == 1;
		Mask->B = Component == 2;
		Mask->A = Component == 3;
		Mask->Input.Connect(0, Input);
		return Mask;
	}

	static UMaterialExpression* AddSum(UMaterial& Material, const TArray<UMaterialExpression*>& Terms)
	{
		UMaterialExpression* Sum = Terms[0];
		for (int32 Index = 1; Index < Terms.Num(); ++Index)
		{
			UMaterialExpressionAdd* Add = AddExpression<UMaterialExpressionAdd>(Material);
			Add->A.Connect(0, Sum);
			Add->B.Connect(0, Terms[Index]);
			Sum = Add;
		}
		return Sum;
	}

	static TStrongObjectPtr<UMaterial> NewLegacyMaterial()
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = EMaterialTranslatorProfile::Legacy;
		return Material;
	}

	// Translates the material with the legacy translator, which runs the Compile of each expression through FHLSLMaterialTranslator,
	// and returns the generated Material.ush, or an empty string when the translation fails. The compile errors go to OutErrors, or
	// to the test when OutErrors is null.
	static FString TranslateLegacy(FAutomationTestBase& Test, UMaterial& Material, TArray<FString>* OutErrors = nullptr)
	{
		Material.UpdateCachedExpressionData();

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
		for (const FString& Error : Resource.GetCompileErrors())
		{
			CompileErrors.AddUnique(Error);
		}
		if (OutErrors)
		{
			*OutErrors = CompileErrors;
		}
		else
		{
			for (const FString& Error : CompileErrors)
			{
				Test.AddError(Error);
			}
		}
		if (ShaderMapId.bUsingNewHLSLGenerator)
		{
			Test.AddError(TEXT("The legacy translation of the test material ran the new translator."));
			return FString();
		}
		if (!bTranslated)
		{
			if (!OutErrors)
			{
				Test.AddError(TEXT("The legacy translation of the test material failed."));
			}
			return FString();
		}

		const FString* Source = Environment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}
}

// The legacy translator runs the Compile of the trigonometric, rounding, logarithmic, selection, constant, color, UV and transform
// expressions, which moved to translation partials. An expression left out of the translation, or compiled to another HLSL
// function, drops its function from the source. The inputs are the game time and the pixel normal and camera vector, so no
// function is folded to a constant.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLegacyBatch1Test,
	"System.Engine.Materials.Translation.Legacy.Batch1Expressions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLegacyBatch1Test::RunTest(const FString& Parameters)
{
	using namespace MaterialTranslationLegacyBatch1Tests;

	// The expectations that name DERIV_BASE_VALUE hold only when the legacy translator tracks analytic derivatives.
	IConsoleVariable* AnalyticDerivatives = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialEditor.AnalyticDeriv"));
	UTEST_NOT_NULL(TEXT("The analytic derivatives variable exists"), AnalyticDerivatives);
	const int32 PreviousAnalyticDerivatives = AnalyticDerivatives->GetInt();
	AnalyticDerivatives->Set(1, ECVF_SetByCode);
	ON_SCOPE_EXIT { AnalyticDerivatives->Set(PreviousAnalyticDerivatives, ECVF_SetByCode); };
	UTEST_EQUAL(TEXT("Analytic derivatives are on"), AnalyticDerivatives->GetInt(), 1);

	// The luminance factors and the working color space conversion come from the working color space, which the test assumes is sRGB.
	const bool bWorkingColorSpaceIsSRGB = UE::Color::FColorSpace::GetWorking().Equals(UE::Color::FColorSpace::GetSRGB());

	const TStrongObjectPtr<UMaterial> Material = NewLegacyMaterial();
	// Clip only runs in a masked or translucent material.
	Material->BlendMode = BLEND_Masked;

	UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
	UMaterialExpressionSine* Sine = AddExpression<UMaterialExpressionSine>(*Material);
	Sine->Input.Connect(0, Time);
	UMaterialExpressionCosine* Cosine = AddExpression<UMaterialExpressionCosine>(*Material);
	Cosine->Input.Connect(0, Time);
	UMaterialExpressionPixelNormalWS* Normal = AddExpression<UMaterialExpressionPixelNormalWS>(*Material);
	UMaterialExpressionCameraVectorWS* Camera = AddExpression<UMaterialExpressionCameraVectorWS>(*Material);

	TArray<UMaterialExpression*> Terms;

	// Unary scalar expressions of the time.
	{
		UMaterialExpressionArccosine* Arccosine = AddExpression<UMaterialExpressionArccosine>(*Material);
		Arccosine->Input.Connect(0, Time);
		Terms.Add(Arccosine);
		UMaterialExpressionArccosineFast* ArccosineFast = AddExpression<UMaterialExpressionArccosineFast>(*Material);
		ArccosineFast->Input.Connect(0, Time);
		Terms.Add(ArccosineFast);
		UMaterialExpressionArcsine* Arcsine = AddExpression<UMaterialExpressionArcsine>(*Material);
		Arcsine->Input.Connect(0, Time);
		Terms.Add(Arcsine);
		UMaterialExpressionArcsineFast* ArcsineFast = AddExpression<UMaterialExpressionArcsineFast>(*Material);
		ArcsineFast->Input.Connect(0, Time);
		Terms.Add(ArcsineFast);
		UMaterialExpressionArctangent* Arctangent = AddExpression<UMaterialExpressionArctangent>(*Material);
		Arctangent->Input.Connect(0, Time);
		Terms.Add(Arctangent);
		UMaterialExpressionArctangentFast* ArctangentFast = AddExpression<UMaterialExpressionArctangentFast>(*Material);
		ArctangentFast->Input.Connect(0, Time);
		Terms.Add(ArctangentFast);
		UMaterialExpressionTangent* Tangent = AddExpression<UMaterialExpressionTangent>(*Material);
		Tangent->Period = 3.0f;
		Tangent->Input.Connect(0, Time);
		Terms.Add(Tangent);
		UMaterialExpressionCeil* Ceil = AddExpression<UMaterialExpressionCeil>(*Material);
		Ceil->Input.Connect(0, Time);
		Terms.Add(Ceil);
		UMaterialExpressionRound* Round = AddExpression<UMaterialExpressionRound>(*Material);
		Round->Input.Connect(0, Time);
		Terms.Add(Round);
		UMaterialExpressionSign* Sign = AddExpression<UMaterialExpressionSign>(*Material);
		Sign->Input.Connect(0, Sine);
		Terms.Add(Sign);
		UMaterialExpressionTruncate* Truncate = AddExpression<UMaterialExpressionTruncate>(*Material);
		Truncate->Input.Connect(0, Time);
		Terms.Add(Truncate);
		UMaterialExpressionTruncateLWC* TruncateLWC = AddExpression<UMaterialExpressionTruncateLWC>(*Material);
		TruncateLWC->Input.Connect(0, Cosine);
		Terms.Add(TruncateLWC);
		UMaterialExpressionExponential* Exponential = AddExpression<UMaterialExpressionExponential>(*Material);
		Exponential->Input.Connect(0, Time);
		Terms.Add(Exponential);
		UMaterialExpressionExponential2* Exponential2 = AddExpression<UMaterialExpressionExponential2>(*Material);
		Exponential2->Input.Connect(0, Time);
		Terms.Add(Exponential2);
		UMaterialExpressionLogarithm* Logarithm = AddExpression<UMaterialExpressionLogarithm>(*Material);
		Logarithm->Input.Connect(0, Time);
		Terms.Add(Logarithm);
		UMaterialExpressionLogarithm2* Logarithm2 = AddExpression<UMaterialExpressionLogarithm2>(*Material);
		Logarithm2->X.Connect(0, Time);
		Terms.Add(Logarithm2);
		UMaterialExpressionLogarithm10* Logarithm10 = AddExpression<UMaterialExpressionLogarithm10>(*Material);
		Logarithm10->X.Connect(0, Time);
		Terms.Add(Logarithm10);
		UMaterialExpressionSquareRoot* SquareRoot = AddExpression<UMaterialExpressionSquareRoot>(*Material);
		SquareRoot->Input.Connect(0, Time);
		Terms.Add(SquareRoot);
		UMaterialExpressionDDX* DDX = AddExpression<UMaterialExpressionDDX>(*Material);
		DDX->Value.Connect(0, Time);
		Terms.Add(DDX);
		UMaterialExpressionDDY* DDY = AddExpression<UMaterialExpressionDDY>(*Material);
		DDY->Value.Connect(0, Time);
		Terms.Add(DDY);
		UMaterialExpressionConstantBiasScale* BiasScale = AddExpression<UMaterialExpressionConstantBiasScale>(*Material);
		BiasScale->Bias = 1.25f;
		BiasScale->Scale = 3.5f;
		BiasScale->Input.Connect(0, Time);
		Terms.Add(BiasScale);
		UMaterialExpressionClip* Clip = AddExpression<UMaterialExpressionClip>(*Material);
		Clip->ConstThreshold = 0.375f;
		Clip->Value.Connect(0, Sine);
		Terms.Add(Clip);
	}

	// Binary scalar expressions of the time and its sine.
	{
		UMaterialExpressionArctangent2* Arctangent2 = AddExpression<UMaterialExpressionArctangent2>(*Material);
		Arctangent2->Y.Connect(0, Time);
		Arctangent2->X.Connect(0, Sine);
		Terms.Add(Arctangent2);
		UMaterialExpressionArctangent2Fast* Arctangent2Fast = AddExpression<UMaterialExpressionArctangent2Fast>(*Material);
		Arctangent2Fast->Y.Connect(0, Cosine);
		Arctangent2Fast->X.Connect(0, Time);
		Terms.Add(Arctangent2Fast);
		UMaterialExpressionFmod* Fmod = AddExpression<UMaterialExpressionFmod>(*Material);
		Fmod->A.Connect(0, Time);
		Fmod->B.Connect(0, Sine);
		Terms.Add(Fmod);
		UMaterialExpressionInverseLinearInterpolate* InvLerp = AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Material);
		InvLerp->A.Connect(0, Sine);
		InvLerp->B.Connect(0, Cosine);
		InvLerp->Value.Connect(0, Time);
		Terms.Add(InvLerp);
		UMaterialExpressionIf* If = AddExpression<UMaterialExpressionIf>(*Material);
		If->A.Connect(0, Time);
		If->B.Connect(0, Sine);
		If->AGreaterThanB.Connect(0, Cosine);
		If->ALessThanB.Connect(0, AddScalar(*Material, 0.625f));
		Terms.Add(If);
	}

	// Unsigned integers: the time truncated, modulo another truncation, converted back.
	{
		UMaterialExpressionFloatToUInt* ToUIntA = AddExpression<UMaterialExpressionFloatToUInt>(*Material);
		ToUIntA->Input.Connect(0, Time);
		UMaterialExpressionFloatToUInt* ToUIntB = AddExpression<UMaterialExpressionFloatToUInt>(*Material);
		ToUIntB->Input.Connect(0, AddScalar(*Material, 7.0f));
		UMaterialExpressionModulo* Modulo = AddExpression<UMaterialExpressionModulo>(*Material);
		Modulo->A.Connect(0, ToUIntA);
		Modulo->B.Connect(0, ToUIntB);
		UMaterialExpressionUIntToFloat* ToFloat = AddExpression<UMaterialExpressionUIntToFloat>(*Material);
		ToFloat->Input.Connect(0, Modulo);
		Terms.Add(ToFloat);
	}

	// Vector expressions of the pixel normal and the camera vector.
	{
		UMaterialExpressionCrossProduct* Cross = AddExpression<UMaterialExpressionCrossProduct>(*Material);
		Cross->A.Connect(0, Normal);
		Cross->B.Connect(0, Camera);
		Terms.Add(AddComponent(*Material, Cross, 1));
		UMaterialExpressionDistance* Distance = AddExpression<UMaterialExpressionDistance>(*Material);
		Distance->A.Connect(0, Normal);
		Distance->B.Connect(0, Camera);
		Terms.Add(Distance);
		UMaterialExpressionLength* Length = AddExpression<UMaterialExpressionLength>(*Material);
		Length->Input.Connect(0, Normal);
		Terms.Add(Length);
		UMaterialExpressionDesaturation* Desaturation = AddExpression<UMaterialExpressionDesaturation>(*Material);
		Desaturation->Input.Connect(0, Normal);
		Terms.Add(AddComponent(*Material, Desaturation, 1));
		UMaterialExpressionHsvToRgb* HsvToRgb = AddExpression<UMaterialExpressionHsvToRgb>(*Material);
		HsvToRgb->Input.Connect(0, Normal);
		Terms.Add(AddComponent(*Material, HsvToRgb, 2));
		UMaterialExpressionRgbToHsv* RgbToHsv = AddExpression<UMaterialExpressionRgbToHsv>(*Material);
		RgbToHsv->Input.Connect(0, Camera);
		Terms.Add(AddComponent(*Material, RgbToHsv, 1));
		UMaterialExpressionSRGBColorToWorkingColorSpace* SRGB = AddExpression<UMaterialExpressionSRGBColorToWorkingColorSpace>(*Material);
		SRGB->Input.Connect(0, Camera);
		Terms.Add(AddComponent(*Material, SRGB, 2));
		UMaterialExpressionBlackBody* BlackBody = AddExpression<UMaterialExpressionBlackBody>(*Material);
		BlackBody->Temp.Connect(0, Time);
		Terms.Add(AddComponent(*Material, BlackBody, 0));
		UMaterialExpressionDeriveNormalZ* DeriveZ = AddExpression<UMaterialExpressionDeriveNormalZ>(*Material);
		UMaterialExpressionComponentMask* NormalXY = AddExpression<UMaterialExpressionComponentMask>(*Material);
		NormalXY->R = true;
		NormalXY->G = true;
		NormalXY->Input.Connect(0, Normal);
		DeriveZ->InXY.Connect(0, NormalXY);
		Terms.Add(AddComponent(*Material, DeriveZ, 2));
		UMaterialExpressionRotateAboutAxis* RotateAboutAxis = AddExpression<UMaterialExpressionRotateAboutAxis>(*Material);
		RotateAboutAxis->Period = 5.0f;
		RotateAboutAxis->NormalizedRotationAxis.Connect(0, Normal);
		RotateAboutAxis->RotationAngle.Connect(0, Time);
		RotateAboutAxis->PivotPoint.Connect(0, Camera);
		RotateAboutAxis->Position.Connect(0, Normal);
		Terms.Add(AddComponent(*Material, RotateAboutAxis, 0));
		UMaterialExpressionSphereMask* SphereMask = AddExpression<UMaterialExpressionSphereMask>(*Material);
		SphereMask->AttenuationRadius = 17.0f;
		SphereMask->HardnessPercent = 30.0f;
		SphereMask->A.Connect(0, Normal);
		SphereMask->B.Connect(0, Camera);
		Terms.Add(SphereMask);
		UMaterialExpressionTransform* Transform = AddExpression<UMaterialExpressionTransform>(*Material);
		Transform->TransformSourceType = TRANSFORMSOURCE_Local;
		Transform->TransformType = TRANSFORM_View;
		Transform->Input.Connect(0, Normal);
		Terms.Add(AddComponent(*Material, Transform, 0));
		UMaterialExpressionTransformPosition* TransformPosition = AddExpression<UMaterialExpressionTransformPosition>(*Material);
		TransformPosition->TransformSourceType = TRANSFORMPOSSOURCE_Local;
		TransformPosition->TransformType = TRANSFORMPOSSOURCE_World;
		TransformPosition->Input.Connect(0, Camera);
		Terms.Add(AddComponent(*Material, TransformPosition, 1));
	}

	// UV and constants.
	{
		UMaterialExpressionRotator* Rotator = AddExpression<UMaterialExpressionRotator>(*Material);
		Rotator->Speed = 0.75f;
		Rotator->CenterX = 0.125f;
		Terms.Add(AddComponent(*Material, Rotator, 0));
		UMaterialExpressionBumpOffset* BumpOffset = AddExpression<UMaterialExpressionBumpOffset>(*Material);
		BumpOffset->HeightRatio = 0.0625f;
		BumpOffset->Height.Connect(0, Time);
		Terms.Add(AddComponent(*Material, BumpOffset, 1));
		UMaterialExpressionScalarBlueNoise* BlueNoise = AddExpression<UMaterialExpressionScalarBlueNoise>(*Material);
		Terms.Add(BlueNoise);
		UMaterialExpressionConstant2Vector* Constant2 = AddExpression<UMaterialExpressionConstant2Vector>(*Material);
		Constant2->R = 1.875f;
		Constant2->G = 2.5f;
		Terms.Add(AddComponent(*Material, Constant2, 1));
		UMaterialExpressionConstant4Vector* Constant4 = AddExpression<UMaterialExpressionConstant4Vector>(*Material);
		Constant4->Constant = FLinearColor(0.1875f, 0.4375f, 0.6875f, 0.8125f);
		Terms.Add(AddComponent(*Material, Constant4, 3));
		UMaterialExpressionConstantDouble* ConstantDouble = AddExpression<UMaterialExpressionConstantDouble>(*Material);
		ConstantDouble->Value = 3.140625;
		Terms.Add(ConstantDouble);
	}

	UMaterialEditorOnlyData& Data = *Material->GetEditorOnlyData();
	Data.Roughness.Connect(0, AddSum(*Material, Terms));

	const FString Source = TranslateLegacy(*this, *Material);
	UTEST_FALSE(TEXT("The legacy translation produced source"), Source.IsEmpty());

	// The generated source also holds the whole material template, which uses these functions, so each check looks for the
	// assignment an expression emits into the material body, with arguments only that expression passes.
	struct FExpectation
	{
		const TCHAR* Description;
		const TCHAR* Fragment;
	};
	const FExpectation Expectations[] =
	{
		{ TEXT("Arccosine becomes acos"), TEXT("= acos(View.GameTime);") },
		{ TEXT("ArccosineFast becomes acosFast"), TEXT("= acosFast(View.GameTime);") },
		{ TEXT("Arcsine becomes asin"), TEXT("= asin(View.GameTime);") },
		{ TEXT("ArcsineFast becomes asinFast"), TEXT("= asinFast(View.GameTime);") },
		{ TEXT("Arctangent becomes atan"), TEXT("= atan(View.GameTime);") },
		{ TEXT("ArctangentFast becomes atanFast"), TEXT("= atanFast(View.GameTime);") },
		{ TEXT("Tangent scales the time by two pi over its period of 3"), TEXT("= (View.GameTime * 2.09439516f);") },
		{ TEXT("Tangent becomes tan"), TEXT("= tan(Local") },
		{ TEXT("Ceil becomes ceil"), TEXT("= ceil(View.GameTime);") },
		{ TEXT("Round becomes round"), TEXT("= round(View.GameTime);") },
		{ TEXT("Sign becomes sign"), TEXT("= sign(DERIV_BASE_VALUE(Local") },
		{ TEXT("Truncate becomes trunc"), TEXT("= trunc(View.GameTime);") },
		{ TEXT("Exponential becomes exp"), TEXT("= exp(View.GameTime);") },
		{ TEXT("Exponential2 becomes exp2"), TEXT("= exp2(View.GameTime);") },
		{ TEXT("Logarithm becomes log"), TEXT("= log(View.GameTime);") },
		{ TEXT("Logarithm2 becomes log2"), TEXT("= log2(View.GameTime);") },
		{ TEXT("Logarithm10 becomes log10"), TEXT("= log10(View.GameTime);") },
		{ TEXT("SquareRoot becomes sqrt"), TEXT("= sqrt(View.GameTime);") },
		{ TEXT("DDX takes the horizontal derivative"), TEXT("= DDX((float)View.GameTime);") },
		{ TEXT("DDY takes the vertical derivative"), TEXT("= DDY((float)View.GameTime);") },
		{ TEXT("ConstantBiasScale adds the bias then scales"), TEXT("= (1.25000000f + View.GameTime);") },
		{ TEXT("ConstantBiasScale scale"), TEXT(" * 3.50000000f);") },
		{ TEXT("Clip discards below its threshold"), TEXT("= MaterialClip(DERIV_BASE_VALUE(Local") },
		{ TEXT("Clip threshold"), TEXT("), 0.37500000f);") },
		{ TEXT("Arctangent2 takes Y then X"), TEXT("= atan2(View.GameTime,DERIV_BASE_VALUE(Local") },
		{ TEXT("Arctangent2Fast takes Y then X"), TEXT("= atan2Fast(DERIV_BASE_VALUE(Local") },
		{ TEXT("Arctangent2Fast passes the time as its X operand"), TEXT("),View.GameTime);") },
		{ TEXT("Fmod becomes fmod"), TEXT("= fmod(View.GameTime,DERIV_BASE_VALUE(Local") },
		{ TEXT("InverseLinearInterpolate subtracts A from the value"), TEXT("= (View.GameTime - DERIV_BASE_VALUE(Local") },
		{ TEXT("If selects on A >= B"), TEXT("= select((View.GameTime >= DERIV_BASE_VALUE(Local") },
		{ TEXT("If uses its less-than arm"), TEXT(", 0.62500000f);") },
		{ TEXT("Modulo of unsigned integers"), TEXT("% trunc(7.00000000f));") },
		{ TEXT("CrossProduct becomes cross"), TEXT("= cross(Parameters.WorldNormal,Parameters.CameraVector);") },
		{ TEXT("Distance is the length of the difference"), TEXT("= (Parameters.WorldNormal - Parameters.CameraVector);") },
		{ TEXT("Distance takes the length of that difference"), TEXT("= length(Local") },
		{ TEXT("Length becomes length"), TEXT("= length(Parameters.WorldNormal);") },
		{ TEXT("Desaturation dots with the sRGB luminance factors"), bWorkingColorSpaceIsSRGB ? TEXT("= dot(Parameters.WorldNormal,MaterialFloat3(0.21263900f,0.71516865f,0.07219232f));") : nullptr },
		{ TEXT("HsvToRgb scales the saturated color by saturation and value"), TEXT("+ 1) * HSV") },
		{ TEXT("RgbToHsv builds hue, saturation and value"), TEXT("= MaterialFloat3(HCV") },
		{ TEXT("SRGBColorToWorkingColorSpace keeps the camera vector in the sRGB working space"), bWorkingColorSpaceIsSRGB ? TEXT("+ Parameters.CameraVector.b);") : nullptr },
		{ TEXT("BlackBody becomes the HLSL BlackBody"), TEXT("= MaterialExpressionBlackBody(View.GameTime);") },
		{ TEXT("DeriveNormalZ dots the xy of the normal"), TEXT("= dot(Parameters.WorldNormal.rg,Parameters.WorldNormal.rg);") },
		{ TEXT("DeriveNormalZ appends the derived z"), TEXT("MaterialFloat3(Parameters.WorldNormal.rg,Local") },
		{ TEXT("RotateAboutAxis scales the angle by two pi over its period of 5"), TEXT("= (View.GameTime * 1.25663710f);") },
		{ TEXT("RotateAboutAxis becomes RotateAboutAxis"), TEXT("= RotateAboutAxis(MaterialFloat4(Parameters.WorldNormal,Local") },
		{ TEXT("SphereMask divides the distance by the radius 17"), TEXT(" * 0.05882353f);") },
		{ TEXT("SphereMask divides by one minus the hardness 0.3"), TEXT(" * 1.42857134f);") },
		{ TEXT("Transform from local to view"), TEXT("= TransformLocalVectorToWorld(Parameters, Parameters.WorldNormal);") },
		{ TEXT("Transform into view space"), TEXT("(MaterialFloat3x3)(ResolvedView.TranslatedWorldToView));") },
		{ TEXT("TransformPosition from local to world"), TEXT("= TransformLocalPositionToWorld(Parameters, Parameters.CameraVector);") },
		{ TEXT("Rotator scales the time by its speed"), TEXT("= (View.GameTime * 0.75000000f);") },
		{ TEXT("Rotator subtracts its center"), TEXT("- MaterialFloat2(0.12500000f,0.50000000f));") },
		{ TEXT("BumpOffset scales the height by the height ratio"), TEXT("= (0.06250000f * View.GameTime);") },
		{ TEXT("BumpOffset offsets by the reference plane"), TEXT("+ -0.03125000f);") },
		{ TEXT("BumpOffset reads the camera vector in tangent space"), TEXT("= mul((MaterialFloat3x3)(Parameters.TangentToWorld), Parameters.CameraVector);") },
		{ TEXT("ScalarBlueNoise reads the pixel position"), TEXT("= ViewScalarBlueNoise(GetPixelPosition(Parameters), View.StateFrameIndex);") },
		{ TEXT("Constant2Vector"), TEXT("MaterialFloat2(1.87500000f,2.50000000f)") },
		{ TEXT("Constant4Vector"), TEXT("MaterialFloat4(0.18750000f,0.43750000f,0.68750000f,0.81250000f)") },
		{ TEXT("ConstantDouble"), TEXT("3.14062500") },
	};
	for (const FExpectation& Expectation : Expectations)
	{
		if (!Expectation.Fragment)
		{
			AddInfo(FString::Printf(TEXT("Skipped, the working color space is not sRGB: %s"), Expectation.Description));
			continue;
		}
		UTEST_TRUE(Expectation.Description, Source.Contains(Expectation.Fragment, ESearchCase::CaseSensitive));
	}

	// IfThenElse with a static condition forwards the chosen arm, so the roughness is that arm's constant. The other arm is not used.
	{
		const TStrongObjectPtr<UMaterial> IfMaterial = NewLegacyMaterial();
		UMaterialExpressionStaticBool* Condition = AddExpression<UMaterialExpressionStaticBool>(*IfMaterial);
		Condition->Value = false;
		UMaterialExpressionIfThenElse* IfThenElse = AddExpression<UMaterialExpressionIfThenElse>(*IfMaterial);
		IfThenElse->Condition.Connect(0, Condition);
		IfThenElse->True.Connect(0, AddScalar(*IfMaterial, 0.25f));
		IfThenElse->False.Connect(0, AddScalar(*IfMaterial, 0.8125f));
		IfMaterial->GetEditorOnlyData()->Roughness.Connect(0, IfThenElse);
		const FString IfSource = TranslateLegacy(*this, *IfMaterial);
		UTEST_TRUE(TEXT("IfThenElse forwards the false arm of a false static condition"), IfSource.Contains(TEXT("PixelMaterialInputs.Roughness = 0.81250000f;")));
	}

	// The legacy translator does not support loops: each reports that it needs the new translator.
	{
		const TStrongObjectPtr<UMaterial> LoopMaterial = NewLegacyMaterial();
		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*LoopMaterial);
		LoopMaterial->GetEditorOnlyData()->Roughness.Connect(0, Loop);
		TArray<FString> Errors;
		TranslateLegacy(*this, *LoopMaterial, &Errors);
		UTEST_TRUE(TEXT("Loop reports it is only supported by the new translator"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Loop is only supported by the new material translator.")); }));
	}
	{
		const TStrongObjectPtr<UMaterial> IterationMaterial = NewLegacyMaterial();
		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*IterationMaterial);
		IterationMaterial->GetEditorOnlyData()->Roughness.Connect(0, Iteration);
		TArray<FString> Errors;
		TranslateLegacy(*this, *IterationMaterial, &Errors);
		UTEST_TRUE(TEXT("LoopIteration reports it is only supported by the new translator"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("Loop Iteration is only supported by the new material translator.")); }));
	}
	return true;
}

#endif
