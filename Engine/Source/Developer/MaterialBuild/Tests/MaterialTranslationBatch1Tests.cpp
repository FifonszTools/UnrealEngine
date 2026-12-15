// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The inverse trigonometric, rounding, logarithmic, selection, constant, color, UV and transform expressions that moved from Engine
// to MaterialBuild, which a cooker without Engine loads and translates. Each case folds constant inputs so the expected value
// names the function that was built, or reads a value only the right function can produce.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "ColorManagement/ColorSpace.h"
#include "MaterialTranslationTestHelpers.h"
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
#include "Materials/MaterialExpressionCeil.h"
#include "Materials/MaterialExpressionClip.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionConstantBiasScale.h"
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
#include "Materials/MaterialExpressionRgbToHsv.h"
#include "Materials/MaterialExpressionRotateAboutAxis.h"
#include "Materials/MaterialExpressionRotator.h"
#include "Materials/MaterialExpressionRound.h"
#include "Materials/MaterialExpressionScalarBlueNoise.h"
#include "Materials/MaterialExpressionSign.h"
#include "Materials/MaterialExpressionSphereMask.h"
#include "Materials/MaterialExpressionSquareRoot.h"
#include "Materials/MaterialExpressionSRGBColorToWorkingColorSpace.h"
#include "Materials/MaterialExpressionTangent.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionTruncate.h"
#include "Materials/MaterialExpressionTruncateLWC.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* B1Scalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionConstant2Vector* B1Vector2(UMaterial& Material, float X, float Y)
	{
		UMaterialExpressionConstant2Vector* Constant = AddExpression<UMaterialExpressionConstant2Vector>(Material);
		Constant->R = X;
		Constant->G = Y;
		return Constant;
	}

	UMaterialExpressionConstant3Vector* B1Vector3(UMaterial& Material, float X, float Y, float Z)
	{
		UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Constant->Constant = FLinearColor(X, Y, Z);
		return Constant;
	}

	// The component of a vector expression, as a scalar.
	UMaterialExpressionComponentMask* B1Component(UMaterial& Material, UMaterialExpression* Input, int32 Component, int32 OutputIndex = 0)
	{
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(Material);
		Mask->R = Component == 0;
		Mask->G = Component == 1;
		Mask->B = Component == 2;
		Mask->A = Component == 3;
		Mask->Input.Connect(OutputIndex, Input);
		return Mask;
	}

	// Translates a material whose roughness (or base color) is the output of Expression, and returns what the pixel input is assigned.
	FString B1Pixel(UMaterial& Material, UMaterialExpression* Expression, const TCHAR* PixelInput, int32 OutputIndex = 0)
	{
		UMaterialEditorOnlyData& Data = *Material.GetEditorOnlyData();
		if (FCString::Strcmp(PixelInput, TEXT("BaseColor")) == 0)
		{
			Data.BaseColor.Connect(OutputIndex, Expression);
		}
		else
		{
			Data.Roughness.Connect(OutputIndex, Expression);
		}
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.GetPixelInput(PixelInput);
	}

	// The generated Material.ush of a material whose roughness is the output of Expression.
	FString B1Source(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.MaterialSource;
	}

	FString B1Body(const FString& Source)
	{
		const int32 End = Source.Find(TEXT("PixelMaterialInputs.Roughness = "), ESearchCase::CaseSensitive);
		return End == INDEX_NONE ? Source.Left(600) : Source.Mid(FMath::Max(0, End - 500), 560);
	}

	FString B1Roughness(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		return B1Pixel(Material, Expression, TEXT("Roughness"), OutputIndex);
	}

	FString B1Color(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		return B1Pixel(Material, Expression, TEXT("BaseColor"), OutputIndex);
	}

	// The numbers of a folded HLSL expression such as "float3(0.5f, 1.0f, 1.5f)", skipping identifiers like float3 and the f suffixes.
	TArray<float> B1Numbers(const FString& Text)
	{
		TArray<float> Numbers;
		const int32 Len = Text.Len();
		int32 Index = 0;
		while (Index < Len)
		{
			const TCHAR Char = Text[Index];
			if (FChar::IsAlpha(Char) || Char == TEXT('_'))
			{
				while (Index < Len && (FChar::IsAlnum(Text[Index]) || Text[Index] == TEXT('_')))
				{
					++Index;
				}
			}
			else if (FChar::IsDigit(Char) || ((Char == TEXT('-') || Char == TEXT('.')) && Index + 1 < Len && FChar::IsDigit(Text[Index + 1])))
			{
				const int32 Start = Index;
				++Index;
				while (Index < Len && (FChar::IsDigit(Text[Index]) || Text[Index] == TEXT('.')))
				{
					++Index;
				}
				if (Index + 1 < Len && (Text[Index] == TEXT('e') || Text[Index] == TEXT('E')) && (FChar::IsDigit(Text[Index + 1]) || Text[Index + 1] == TEXT('-') || Text[Index + 1] == TEXT('+')))
				{
					Index += 2;
					while (Index < Len && FChar::IsDigit(Text[Index]))
					{
						++Index;
					}
				}
				Numbers.Add(FCString::Atof(*Text.Mid(Start, Index - Start)));
			}
			else
			{
				++Index;
			}
		}
		return Numbers;
	}

	// Checks that Text folded to the numbers in Expected, within Tolerance.
	bool B1Folds(const FString& Text, TArrayView<const float> Expected, float Tolerance = 1e-4f)
	{
		const TArray<float> Numbers = B1Numbers(Text);
		if (Numbers.Num() != Expected.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			if (!FMath::IsNearlyEqual(Numbers[Index], Expected[Index], Tolerance))
			{
				return false;
			}
		}
		return true;
	}

	bool B1Folds(const FString& Text, float Expected, float Tolerance = 1e-4f)
	{
		return B1Folds(Text, MakeArrayView(&Expected, 1), Tolerance);
	}

	FString B1Caption(const UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT("|"));
	}

	// Translates Expression on a scalar constant input and returns the folded roughness.
	template<typename ExpressionType>
	FString B1Unary(float Value)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		ExpressionType* Expression = AddExpression<ExpressionType>(*Material);
		Expression->Input.Connect(0, B1Scalar(*Material, Value));
		return B1Roughness(*Material, Expression);
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch1Expressions::The classes keep their Engine paths", "[MaterialBuild][Batch1Expressions]")
{
	CHECK(UMaterialExpressionArccosine::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArccosine"));
	CHECK(UMaterialExpressionArccosineFast::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArccosineFast"));
	CHECK(UMaterialExpressionArcsine::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArcsine"));
	CHECK(UMaterialExpressionArcsineFast::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArcsineFast"));
	CHECK(UMaterialExpressionArctangent::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArctangent"));
	CHECK(UMaterialExpressionArctangentFast::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArctangentFast"));
	CHECK(UMaterialExpressionArctangent2::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArctangent2"));
	CHECK(UMaterialExpressionArctangent2Fast::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionArctangent2Fast"));
	CHECK(UMaterialExpressionTangent::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTangent"));
	CHECK(UMaterialExpressionCrossProduct::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCrossProduct"));
	CHECK(UMaterialExpressionDDX::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDDX"));
	CHECK(UMaterialExpressionDDY::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDDY"));
	CHECK(UMaterialExpressionDistance::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDistance"));
	CHECK(UMaterialExpressionLength::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLength"));
	CHECK(UMaterialExpressionCeil::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCeil"));
	CHECK(UMaterialExpressionRound::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRound"));
	CHECK(UMaterialExpressionSign::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSign"));
	CHECK(UMaterialExpressionTruncate::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTruncate"));
	CHECK(UMaterialExpressionTruncateLWC::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTruncateLWC"));
	// Saved FloatToUInt expressions store the mode enum by its /Script/Engine path.
	CHECK(StaticEnum<EFloatToIntMode>()->GetPathName() == TEXT("/Script/Engine.EFloatToIntMode"));
	CHECK(UMaterialExpressionFmod::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFmod"));
	CHECK(UMaterialExpressionModulo::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionModulo"));
	CHECK(UMaterialExpressionExponential::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionExponential"));
	CHECK(UMaterialExpressionExponential2::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionExponential2"));
	CHECK(UMaterialExpressionLogarithm::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLogarithm"));
	CHECK(UMaterialExpressionLogarithm2::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLogarithm2"));
	CHECK(UMaterialExpressionLogarithm10::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLogarithm10"));
	CHECK(UMaterialExpressionSquareRoot::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSquareRoot"));
	CHECK(UMaterialExpressionIf::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionIf"));
	CHECK(UMaterialExpressionIfThenElse::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionIfThenElse"));
	CHECK(UMaterialExpressionInverseLinearInterpolate::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionInverseLinearInterpolate"));
	CHECK(UMaterialExpressionClip::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionClip"));
	CHECK(UMaterialExpressionConstant2Vector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionConstant2Vector"));
	CHECK(UMaterialExpressionConstant4Vector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionConstant4Vector"));
	CHECK(UMaterialExpressionConstantBiasScale::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionConstantBiasScale"));
	CHECK(UMaterialExpressionGenericConstant::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionGenericConstant"));
	CHECK(UMaterialExpressionConstantDouble::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionConstantDouble"));
	CHECK(UMaterialExpressionLoop::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLoop"));
	CHECK(UMaterialExpressionLoopIteration::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLoopIteration"));
	CHECK(UMaterialExpressionDesaturation::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDesaturation"));
	CHECK(UMaterialExpressionHsvToRgb::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionHsvToRgb"));
	CHECK(UMaterialExpressionRgbToHsv::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRgbToHsv"));
	CHECK(UMaterialExpressionSRGBColorToWorkingColorSpace::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSRGBColorToWorkingColorSpace"));
	CHECK(UMaterialExpressionBlackBody::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBlackBody"));
	CHECK(UMaterialExpressionFloatToUInt::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFloatToUInt"));
	CHECK(UMaterialExpressionUIntToFloat::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionUIntToFloat"));
	CHECK(UMaterialExpressionDeriveNormalZ::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDeriveNormalZ"));
	CHECK(UMaterialExpressionRotator::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRotator"));
	CHECK(UMaterialExpressionRotateAboutAxis::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionRotateAboutAxis"));
	CHECK(UMaterialExpressionSphereMask::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSphereMask"));
	CHECK(UMaterialExpressionBumpOffset::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBumpOffset"));
	CHECK(UMaterialExpressionTransform::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTransform"));
	CHECK(UMaterialExpressionTransformPosition::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTransformPosition"));
	CHECK(UMaterialExpressionScalarBlueNoise::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionScalarBlueNoise"));
}

TEST_CASE("MaterialBuild::Batch1Expressions::The editor captions", "[MaterialBuild][Batch1Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B1Caption(AddExpression<UMaterialExpressionArccosine>(*Material)) == TEXT("Arccosine"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArccosineFast>(*Material)) == TEXT("ArccosineFast"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArcsine>(*Material)) == TEXT("Arcsine"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArcsineFast>(*Material)) == TEXT("ArcsineFast"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArctangent>(*Material)) == TEXT("Arctangent"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArctangentFast>(*Material)) == TEXT("ArctangentFast"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArctangent2>(*Material)) == TEXT("Arctangent2"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionArctangent2Fast>(*Material)) == TEXT("Arctangent2Fast"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionTangent>(*Material)) == TEXT("Tangent"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionCrossProduct>(*Material)) == TEXT("Cross"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionDDX>(*Material)) == TEXT("DDX"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionDDY>(*Material)) == TEXT("DDY"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionDistance>(*Material)) == TEXT("Distance"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionLength>(*Material)) == TEXT("Length"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionCeil>(*Material)) == TEXT("Ceil"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionRound>(*Material)) == TEXT("Round"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionSign>(*Material)) == TEXT("Sign"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionTruncate>(*Material)) == TEXT("Truncate"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionFmod>(*Material)) == TEXT("Fmod"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionModulo>(*Material)) == TEXT("Modulo"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionExponential>(*Material)) == TEXT("Exp"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionExponential2>(*Material)) == TEXT("Exp2"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionLogarithm>(*Material)) == TEXT("Log"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionLogarithm2>(*Material)) == TEXT("Log2"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionLogarithm10>(*Material)) == TEXT("Log10"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionSquareRoot>(*Material)) == TEXT("Sqrt"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionIf>(*Material)) == TEXT("If"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionIfThenElse>(*Material)) == TEXT("If"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Material)) == TEXT("InvLerp"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionClip>(*Material)) == TEXT("Clip"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionConstantBiasScale>(*Material)) == TEXT("ConstantBiasScale"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionLoop>(*Material)) == TEXT("Loop"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionHsvToRgb>(*Material)) == TEXT("HSVToRGB"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionRgbToHsv>(*Material)) == TEXT("RGBToHSV"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionSRGBColorToWorkingColorSpace>(*Material)) == TEXT("sRGBColorToWorkingColorSpace"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionBlackBody>(*Material)) == TEXT("BlackBody"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionFloatToUInt>(*Material)) == TEXT("FloatToUInt"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionUIntToFloat>(*Material)) == TEXT("UIntToFloat"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionDeriveNormalZ>(*Material)) == TEXT("DeriveNormalZ"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionRotator>(*Material)) == TEXT("Rotator"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionRotateAboutAxis>(*Material)) == TEXT("RotateAboutAxis"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionSphereMask>(*Material)) == TEXT("SphereMask"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionBumpOffset>(*Material)) == TEXT("BumpOffset"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionScalarBlueNoise>(*Material)) == TEXT("Scalar Blue Noise"));

	// The constants show their values, and the transforms their basis change.
	UMaterialExpressionConstant2Vector* Constant2 = AddExpression<UMaterialExpressionConstant2Vector>(*Material);
	Constant2->R = 1.5f;
	Constant2->G = 2.f;
	CHECK(B1Caption(Constant2) == TEXT("1.5,2"));
	UMaterialExpressionConstant4Vector* Constant4 = AddExpression<UMaterialExpressionConstant4Vector>(*Material);
	Constant4->Constant = FLinearColor(0.25f, 0.5f, 0.75f, 1.f);
	CHECK(B1Caption(Constant4) == TEXT("0.25,0.5,0.75,1"));
	CHECK(B1Caption(AddExpression<UMaterialExpressionTransform>(*Material)).EndsWith(TEXT("|TransformVector")));
	CHECK(B1Caption(AddExpression<UMaterialExpressionTransformPosition>(*Material)).EndsWith(TEXT("|TransformPosition")));
}

// The inverse trigonometric functions each fold to their own angle: an arcsine built as an arccosine would give pi/2 minus it.
TEST_CASE("MaterialBuild::Batch1Expressions::Inverse trigonometric expressions build their own function", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	// acos(0.5) is pi/3 and asin(0.5) is pi/6; atan(1) is pi/4.
	CHECK(B1Folds(B1Unary<UMaterialExpressionArccosine>(0.5f), 1.0471976f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionArcsine>(0.5f), 0.5235988f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionArctangent>(1.f), 0.7853982f));
	// The fast versions approximate the same angles.
	CHECK(B1Folds(B1Unary<UMaterialExpressionArccosineFast>(0.5f), 1.0471976f, 0.01f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionArcsineFast>(0.5f), 0.5235988f, 0.01f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionArctangentFast>(1.f), 0.7853982f, 0.01f));

	// atan2 uses the signs to find the quadrant: Y 1 and X -1 is three quarters of pi.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionArctangent2Fast* Atan2 = AddExpression<UMaterialExpressionArctangent2Fast>(*Material);
		Atan2->Y.Connect(0, B1Scalar(*Material, 1.f));
		Atan2->X.Connect(0, B1Scalar(*Material, -1.f));
		CHECK(B1Folds(B1Roughness(*Material, Atan2), 2.3561945f, 0.01f));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::Tangent scales its input by the period", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// Without a period the input is in radians.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTangent* Tangent = AddExpression<UMaterialExpressionTangent>(*Material);
		Tangent->Period = 0.f;
		Tangent->Input.Connect(0, B1Scalar(*Material, 0.5f));
		CHECK(B1Folds(B1Roughness(*Material, Tangent), 0.5463025f));
	}
	{
		// A period of 8 makes the input 1 an eighth of a turn: tan(pi / 4) is 1.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTangent* Tangent = AddExpression<UMaterialExpressionTangent>(*Material);
		Tangent->Period = 8.f;
		Tangent->Input.Connect(0, B1Scalar(*Material, 1.f));
		CHECK(B1Folds(B1Roughness(*Material, Tangent), 1.f));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::Cross product is perpendicular to both inputs in order", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionCrossProduct* Cross = AddExpression<UMaterialExpressionCrossProduct>(*Material);
	Cross->A.Connect(0, B1Vector3(*Material, 1.f, 0.f, 0.f));
	Cross->B.Connect(0, B1Vector3(*Material, 0.f, 1.f, 0.f));
	const float Expected[] = { 0.f, 0.f, 1.f };
	CHECK(B1Folds(B1Color(*Material, Cross), Expected));
}

// A 3-4-5 triangle: a node that returned a component or a sum instead of the Euclidean norm would not give 5.
TEST_CASE("MaterialBuild::Batch1Expressions::Distance and Length give the Euclidean norm", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDistance* Distance = AddExpression<UMaterialExpressionDistance>(*Material);
		Distance->A.Connect(0, B1Vector3(*Material, 1.f, 2.f, 3.f));
		Distance->B.Connect(0, B1Vector3(*Material, 4.f, 6.f, 3.f));
		CHECK(B1Folds(B1Roughness(*Material, Distance), 5.f));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLength* Length = AddExpression<UMaterialExpressionLength>(*Material);
		Length->Input.Connect(0, B1Vector2(*Material, 3.f, 4.f));
		CHECK(B1Folds(B1Roughness(*Material, Length), 5.f));
	}
}

// The derivative of the texture coordinate is a function of the screen: a folded constant would flatten the derivative to zero.
TEST_CASE("MaterialBuild::Batch1Expressions::DDX and DDY take the screen space derivative of their input", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	for (const bool bX : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpression* Derivative;
		if (bX)
		{
			UMaterialExpressionDDX* DDX = AddExpression<UMaterialExpressionDDX>(*Material);
			DDX->Value.Connect(0, AddExpression<UMaterialExpressionTextureCoordinate>(*Material));
			Derivative = DDX;
		}
		else
		{
			UMaterialExpressionDDY* DDY = AddExpression<UMaterialExpressionDDY>(*Material);
			DDY->Value.Connect(0, AddExpression<UMaterialExpressionTextureCoordinate>(*Material));
			Derivative = DDY;
		}
		const FString Source = B1Source(*Material, B1Component(*Material, Derivative, 0));
		INFO(B1Body(Source));
		CHECK(Source.Contains(bX ? TEXT("= DDX((Parameters.TexCoords[0]));") : TEXT("= DDY((Parameters.TexCoords[0]));")));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::Rounding expressions pick their own integer", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	// Ceil goes up, even for the negative; floor would give 1 and -2.
	CHECK(B1Folds(B1Unary<UMaterialExpressionCeil>(1.2f), 2.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionCeil>(-1.2f), -1.f));
	// Round goes to the nearest: 2.6 up to 3 where truncate and floor give 2, and 2.4 down to 2 where ceil gives 3.
	CHECK(B1Folds(B1Unary<UMaterialExpressionRound>(2.6f), 3.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionRound>(2.4f), 2.f));
	// Truncate goes toward zero: -1.7 to -1, where floor and round give -2.
	CHECK(B1Folds(B1Unary<UMaterialExpressionTruncate>(-1.7f), -1.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionSign>(-3.f), -1.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionSign>(0.f), 0.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionSign>(5.f), 1.f));
	// A float needs no truncation for the LWC precision, so it passes through.
	CHECK(B1Folds(B1Unary<UMaterialExpressionTruncateLWC>(1.5f), 1.5f));
}

TEST_CASE("MaterialBuild::Batch1Expressions::Modulo keeps the sign of the dividend", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionModulo* Modulo = AddExpression<UMaterialExpressionModulo>(*Material);
	Modulo->A.Connect(0, B1Scalar(*Material, 7.5f));
	Modulo->B.Connect(0, B1Scalar(*Material, 2.f));
	CHECK(B1Folds(B1Roughness(*Material, Modulo), 1.5f));

	// A negative dividend gives a negative remainder, where a floored modulo would give +0.5.
	const TStrongObjectPtr<UMaterial> NegativeMaterial = NewMaterial();
	UMaterialExpressionModulo* NegativeModulo = AddExpression<UMaterialExpressionModulo>(*NegativeMaterial);
	NegativeModulo->A.Connect(0, B1Scalar(*NegativeMaterial, -7.5f));
	NegativeModulo->B.Connect(0, B1Scalar(*NegativeMaterial, 2.f));
	CHECK(B1Folds(B1Roughness(*NegativeMaterial, NegativeModulo), -1.5f));
}

TEST_CASE("MaterialBuild::Batch1Expressions::Exponential and logarithmic expressions use their base", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	CHECK(B1Folds(B1Unary<UMaterialExpressionExponential>(1.f), 2.7182817f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionExponential2>(3.f), 8.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionLogarithm>(7.3890561f), 2.f));
	CHECK(B1Folds(B1Unary<UMaterialExpressionSquareRoot>(9.f), 3.f));

	// Log2 and Log10 take the input X.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLogarithm2* Log2 = AddExpression<UMaterialExpressionLogarithm2>(*Material);
		Log2->X.Connect(0, B1Scalar(*Material, 8.f));
		CHECK(B1Folds(B1Roughness(*Material, Log2), 3.f));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLogarithm10* Log10 = AddExpression<UMaterialExpressionLogarithm10>(*Material);
		Log10->X.Connect(0, B1Scalar(*Material, 1000.f));
		CHECK(B1Folds(B1Roughness(*Material, Log10), 3.f));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::InverseLinearInterpolate finds where the value lies between A and B", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// 3 is a quarter of the way from 2 to 6.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionInverseLinearInterpolate* InvLerp = AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Material);
		InvLerp->ConstA = 2.f;
		InvLerp->ConstB = 6.f;
		InvLerp->ConstValue = 3.f;
		CHECK(B1Folds(B1Roughness(*Material, InvLerp), 0.25f));
	}
	{
		// A value past B is 2.5 unless the result is clamped.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionInverseLinearInterpolate* InvLerp = AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Material);
		InvLerp->ConstA = 2.f;
		InvLerp->ConstB = 6.f;
		InvLerp->ConstValue = 12.f;
		CHECK(B1Folds(B1Roughness(*Material, InvLerp), 2.5f));
		const TStrongObjectPtr<UMaterial> Clamped = NewMaterial();
		UMaterialExpressionInverseLinearInterpolate* ClampedInvLerp = AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Clamped);
		ClampedInvLerp->ConstA = 2.f;
		ClampedInvLerp->ConstB = 6.f;
		ClampedInvLerp->ConstValue = 12.f;
		ClampedInvLerp->bClampResult = true;
		CHECK(B1Folds(B1Roughness(*Clamped, ClampedInvLerp), 1.f));
	}
	{
		// A connected input replaces its constant.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionInverseLinearInterpolate* InvLerp = AddExpression<UMaterialExpressionInverseLinearInterpolate>(*Material);
		InvLerp->ConstA = 2.f;
		InvLerp->ConstB = 6.f;
		InvLerp->ConstValue = 3.f;
		InvLerp->Value.Connect(0, B1Scalar(*Material, 4.f));
		CHECK(B1Folds(B1Roughness(*Material, InvLerp), 0.5f));
	}
}

// A pixel discard only runs in a masked or translucent material, and the cooker must know the material discards.
TEST_CASE("MaterialBuild::Batch1Expressions::Clip discards pixels and needs a masked or translucent material", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		Material->BlendMode = BLEND_Masked;
		UMaterialExpressionClip* Clip = AddExpression<UMaterialExpressionClip>(*Material);
		Clip->Value.Connect(0, B1Scalar(*Material, 0.5f));
		Clip->ConstThreshold = 0.25f;
		Material->GetEditorOnlyData()->Roughness.Connect(0, Clip);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		CHECK(Translation.MaterialSource.Contains(TEXT("MaterialClip(0.50000000f, 0.25000000f)")));
		CHECK(Translation.bUsesCustomHLSLPixelDiscard);
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionClip* Clip = AddExpression<UMaterialExpressionClip>(*Material);
		Clip->Value.Connect(0, B1Scalar(*Material, 0.5f));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Clip);
		const FTranslation Translation = Translate(*Material);
		CHECK_FALSE(Translation.bSucceeded);
		CHECK(Translation.HasError(TEXT("Clip cannot be used in Opaque surface materials")));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::The vector constants output their components", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// Output 3 is blue and output 5 is RGB, without the alpha.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionConstant4Vector* Constant = AddExpression<UMaterialExpressionConstant4Vector>(*Material);
		Constant->Constant = FLinearColor(0.25f, 0.5f, 0.75f, 0.125f);
		CHECK(B1Folds(B1Roughness(*Material, Constant, 3), 0.75f));
		const TStrongObjectPtr<UMaterial> Rgb = NewMaterial();
		UMaterialExpressionConstant4Vector* RgbConstant = AddExpression<UMaterialExpressionConstant4Vector>(*Rgb);
		RgbConstant->Constant = FLinearColor(0.25f, 0.5f, 0.75f, 0.125f);
		const float Expected[] = { 0.25f, 0.5f, 0.75f };
		CHECK(B1Folds(B1Color(*Rgb, RgbConstant, 5), Expected));
	}
	{
		// Output 2 of the 2D constant is its green, which is Y.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		CHECK(B1Folds(B1Roughness(*Material, B1Vector2(*Material, 1.25f, 2.5f), 2), 2.5f));
	}
	{
		// The bias is added before the scale: (1 + 2) * 0.5.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionConstantBiasScale* BiasScale = AddExpression<UMaterialExpressionConstantBiasScale>(*Material);
		BiasScale->Bias = 1.f;
		BiasScale->Scale = 0.5f;
		BiasScale->Input.Connect(0, B1Scalar(*Material, 2.f));
		CHECK(B1Folds(B1Roughness(*Material, BiasScale), 1.5f));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionConstantDouble* Double = AddExpression<UMaterialExpressionConstantDouble>(*Material);
		Double->Value = 0.5;
		CHECK(B1Folds(B1Roughness(*Material, Double), 0.5f));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::FloatToUInt truncates and UIntToFloat converts back", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionFloatToUInt* ToUInt = AddExpression<UMaterialExpressionFloatToUInt>(*Material);
	ToUInt->Input.Connect(0, B1Scalar(*Material, 2.7f));
	UMaterialExpressionUIntToFloat* ToFloat = AddExpression<UMaterialExpressionUIntToFloat>(*Material);
	ToFloat->Input.Connect(0, ToUInt);
	CHECK(B1Folds(B1Roughness(*Material, ToFloat), 2.f));
}

TEST_CASE("MaterialBuild::Batch1Expressions::Hue conversions rebuild the color", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// Hue one half is cyan, at half value.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionHsvToRgb* HsvToRgb = AddExpression<UMaterialExpressionHsvToRgb>(*Material);
		HsvToRgb->Input.Connect(0, B1Vector3(*Material, 0.5f, 1.f, 0.5f));
		const float Expected[] = { 0.f, 0.5f, 0.5f };
		CHECK(B1Folds(B1Color(*Material, HsvToRgb), Expected));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionRgbToHsv* RgbToHsv = AddExpression<UMaterialExpressionRgbToHsv>(*Material);
		RgbToHsv->Input.Connect(0, B1Vector3(*Material, 0.f, 0.5f, 0.5f));
		const float Expected[] = { 0.5f, 1.f, 0.5f };
		CHECK(B1Folds(B1Color(*Material, RgbToHsv), Expected, 1e-3f));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSRGBColorToWorkingColorSpace* Convert = AddExpression<UMaterialExpressionSRGBColorToWorkingColorSpace>(*Material);
		Convert->Input.Connect(0, B1Vector3(*Material, 0.25f, 0.5f, 0.75f));
		// In the sRGB working color space the conversion keeps the color. Without the expression the input has no value.
		if (UE::Color::FColorSpace::GetWorking().Equals(UE::Color::FColorSpace::GetSRGB()))
		{
			const float Expected[] = { 0.25f, 0.5f, 0.75f };
			CHECK(B1Folds(B1Color(*Material, Convert), Expected));
		}
		else
		{
			// Another working space changes the color, so only that the expression produced a value is checked.
			CHECK_FALSE(B1Color(*Material, Convert).IsEmpty());
		}
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionBlackBody* BlackBody = AddExpression<UMaterialExpressionBlackBody>(*Material);
		BlackBody->Temp.Connect(0, B1Scalar(*Material, 6500.f));
		// The temperature goes to the HLSL BlackBody function, which the generated material calls.
		CHECK(B1Color(*Material, BlackBody) == TEXT("MaterialExpressionBlackBody(6500.0000f)"));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::DeriveNormalZ completes a unit normal", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	// With x 0.3 and y 0.4, z is sqrt(1 - 0.09 - 0.16).
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionDeriveNormalZ* DeriveZ = AddExpression<UMaterialExpressionDeriveNormalZ>(*Material);
	DeriveZ->InXY.Connect(0, B1Vector2(*Material, 0.3f, 0.4f));
	const float Expected[] = { 0.3f, 0.4f, 0.8660254f };
	CHECK(B1Folds(B1Color(*Material, DeriveZ), Expected));
}

TEST_CASE("MaterialBuild::Batch1Expressions::Rotators turn around their center or axis", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// A quarter turn (time pi/2 at speed 1) about (0.5, 0.5) takes (1, 2) to (-1, 1): U' = -(V - 0.5) + 0.5, V' = (U - 0.5) + 0.5.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionRotator* Rotator = AddExpression<UMaterialExpressionRotator>(*Material);
		Rotator->Speed = 1.f;
		Rotator->Time.Connect(0, B1Scalar(*Material, 1.5707964f));
		Rotator->Coordinate.Connect(0, B1Vector2(*Material, 1.f, 2.f));
		CHECK(B1Folds(B1Roughness(*Material, B1Component(*Material, Rotator, 0)), -1.f));
		const TStrongObjectPtr<UMaterial> Second = NewMaterial();
		UMaterialExpressionRotator* SecondRotator = AddExpression<UMaterialExpressionRotator>(*Second);
		SecondRotator->Speed = 1.f;
		SecondRotator->Time.Connect(0, B1Scalar(*Second, 1.5707964f));
		SecondRotator->Coordinate.Connect(0, B1Vector2(*Second, 1.f, 2.f));
		CHECK(B1Folds(B1Roughness(*Second, B1Component(*Second, SecondRotator, 1)), 1.f));
	}
	{
		// Rotating the point (1, 0, 0) a quarter turn about the Z axis returns the offset to (0, 1, 0), which is (-1, 1, 0).
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionRotateAboutAxis* Rotate = AddExpression<UMaterialExpressionRotateAboutAxis>(*Material);
		Rotate->Period = 1.f;
		Rotate->NormalizedRotationAxis.Connect(0, B1Vector3(*Material, 0.f, 0.f, 1.f));
		Rotate->RotationAngle.Connect(0, B1Scalar(*Material, 0.25f));
		Rotate->PivotPoint.Connect(0, B1Vector3(*Material, 0.f, 0.f, 0.f));
		Rotate->Position.Connect(0, B1Vector3(*Material, 1.f, 0.f, 0.f));
		const float Expected[] = { -1.f, 1.f, 0.f };
		CHECK(B1Folds(B1Color(*Material, Rotate), Expected));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::SphereMask falls off with the distance over the radius and hardness", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	auto TranslateMask = [](float Hardness, float BX, float BY)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSphereMask* Mask = AddExpression<UMaterialExpressionSphereMask>(*Material);
		Mask->AttenuationRadius = 10.f;
		Mask->HardnessPercent = Hardness;
		Mask->A.Connect(0, B1Vector3(*Material, 0.f, 0.f, 0.f));
		Mask->B.Connect(0, B1Vector3(*Material, BX, BY, 0.f));
		return B1Roughness(*Material, Mask);
	};

	// A distance of 5 over the radius 10 is half way, and a soft mask returns that half.
	CHECK(B1Folds(TranslateMask(0.f, 3.f, 4.f), 0.5f));
	// A hardness of 20 percent divides by 0.8: 0.5 / 0.8.
	CHECK(B1Folds(TranslateMask(20.f, 3.f, 4.f), 0.625f));
	// Beyond the radius the mask is clamped to zero.
	CHECK(B1Folds(TranslateMask(0.f, 30.f, 40.f), 0.f));
}

TEST_CASE("MaterialBuild::Batch1Expressions::Transforms between the same basis keep the vector", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const float Expected[] = { 1.f, 2.f, 3.f };
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTransformPosition* Transform = AddExpression<UMaterialExpressionTransformPosition>(*Material);
		Transform->TransformSourceType = TRANSFORMPOSSOURCE_World;
		Transform->TransformType = TRANSFORMPOSSOURCE_World;
		Transform->Input.Connect(0, B1Vector3(*Material, 1.f, 2.f, 3.f));
		CHECK(B1Folds(B1Color(*Material, Transform), Expected));
	}
	{
		// A position in local space reads the object's transform, so it is no longer the constant.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTransformPosition* Transform = AddExpression<UMaterialExpressionTransformPosition>(*Material);
		Transform->TransformSourceType = TRANSFORMPOSSOURCE_Local;
		Transform->TransformType = TRANSFORMPOSSOURCE_World;
		Transform->Input.Connect(0, B1Vector3(*Material, 1.f, 2.f, 3.f));
		const FString Source = B1Source(*Material, B1Component(*Material, Transform, 0));
		INFO(B1Body(Source));
		CHECK(Source.Contains(TEXT("PixelMaterialInputs.Roughness = WSDemote(WSGetX(TransformLoc")));
	}
}

TEST_CASE("MaterialBuild::Batch1Expressions::Screen dependent expressions read the screen", "[MaterialBuild][Batch1Expressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FString Source = B1Source(*Material, AddExpression<UMaterialExpressionScalarBlueNoise>(*Material));
		INFO(B1Body(Source));
		CHECK(Source.Contains(TEXT("= ViewScalarBlueNoise(GetPixelPosition(Parameters), View.StateFrameIndex);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionBumpOffset* Bump = AddExpression<UMaterialExpressionBumpOffset>(*Material);
		Bump->Height.Connect(0, B1Scalar(*Material, 0.75f));
		// The camera vector goes to tangent space, and its xy scales by the height ratio 0.05 times (0.75 - 0.5), added to the texcoord.
		const FString Source = B1Source(*Material, B1Component(*Material, Bump, 0));
		INFO(B1Body(Source));
		CHECK(Source.Contains(TEXT("= mul((float3x3)Parameters.TangentToWorld, Parameters.CameraVector);")));
		CHECK(Source.Contains(TEXT("(float2)0.012500001f")));
		CHECK(Source.Contains(TEXT("+ Parameters.TexCoords[0]);")));
	}
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
