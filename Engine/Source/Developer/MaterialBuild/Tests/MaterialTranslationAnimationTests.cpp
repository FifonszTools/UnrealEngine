// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The time, trigonometric, min/max, step and panner expressions, which a cooker without Engine loads and translates to
// animate a material.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionPanner.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionSine.h"
#include "Materials/MaterialExpressionSmoothStep.h"
#include "Materials/MaterialExpressionStep.h"
#include "Materials/MaterialExpressionTime.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* AddScalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	// Translates a material whose roughness is Expression, and returns what the roughness is assigned.
	FString TranslateRoughness(UMaterial& Material, UMaterialExpression* Expression)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(0, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.GetPixelInput(TEXT("Roughness"));
	}

	// Translates a material whose roughness is Expression, and returns the generated Material.ush, for expressions whose
	// value the roughness assignment only names through a temporary.
	FString TranslateSource(UMaterial& Material, UMaterialExpression* Expression)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(0, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.MaterialSource;
	}

	FString Caption(const UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT("|"));
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::AnimationExpressions::The classes keep their Engine paths", "[MaterialBuild][AnimationExpressions]")
{
	CHECK(UMaterialExpressionCosine::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCosine"));
	CHECK(UMaterialExpressionMax::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMax"));
	CHECK(UMaterialExpressionMin::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMin"));
	CHECK(UMaterialExpressionPanner::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPanner"));
	CHECK(UMaterialExpressionSine::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSine"));
	CHECK(UMaterialExpressionSmoothStep::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSmoothStep"));
	CHECK(UMaterialExpressionStep::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionStep"));
	CHECK(UMaterialExpressionTime::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTime"));
}

TEST_CASE("MaterialBuild::AnimationExpressions::The editor captions", "[MaterialBuild][AnimationExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(Caption(AddExpression<UMaterialExpressionCosine>(*Material)) == TEXT("Cosine"));
	CHECK(Caption(AddExpression<UMaterialExpressionMax>(*Material)) == TEXT("Max"));
	CHECK(Caption(AddExpression<UMaterialExpressionMin>(*Material)) == TEXT("Min"));
	CHECK(Caption(AddExpression<UMaterialExpressionPanner>(*Material)) == TEXT("Panner"));
	CHECK(Caption(AddExpression<UMaterialExpressionSine>(*Material)) == TEXT("Sine"));
	CHECK(Caption(AddExpression<UMaterialExpressionSmoothStep>(*Material)) == TEXT("SmoothStep"));
	CHECK(Caption(AddExpression<UMaterialExpressionStep>(*Material)) == TEXT("Step"));

	UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
	CHECK(Caption(Time) == TEXT("Time"));
	Time->bOverride_Period = true;
	Time->Period = 0.0f;
	CHECK(Caption(Time) == TEXT("Time (Stopped)"));
	Time->Period = 2.0f;
	CHECK(Caption(Time) == TEXT("Time (Period of 2.00)"));
}

// A material that animates reads the view's time. Without the time extern the material would be frozen at its first frame.
TEST_CASE("MaterialBuild::AnimationExpressions::Time reads the view's game time or real time", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FString Roughness = TranslateRoughness(*Material, AddExpression<UMaterialExpressionTime>(*Material));
		CHECK(Roughness.Contains(TEXT("GameTime")));
		CHECK_FALSE(Roughness.Contains(TEXT("RealTime")));
	}
	{
		// Real time keeps advancing while the game is paused.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
		Time->bIgnorePause = true;
		const FString Roughness = TranslateRoughness(*Material, Time);
		CHECK(Roughness.Contains(TEXT("RealTime")));
		CHECK_FALSE(Roughness.Contains(TEXT("GameTime")));
	}
}

TEST_CASE("MaterialBuild::AnimationExpressions::Time wraps around its period", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// A period of zero stops the time.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
		Time->bOverride_Period = true;
		Time->Period = 0.0f;
		CHECK(TranslateRoughness(*Material, Time) == TEXT("0.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionTime* Time = AddExpression<UMaterialExpressionTime>(*Material);
		Time->bOverride_Period = true;
		Time->Period = 4.0f;
		const FString Source = TranslateSource(*Material, Time);
		CHECK(Source.Contains(TEXT("GameTime")));
		CHECK(Source.Contains(TEXT("4.0000000f")));
	}
}

TEST_CASE("MaterialBuild::AnimationExpressions::Sine and Cosine take their input scaled by the period", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// Without a period the input is in radians: cos(0) is 1 and sin(0) is 0.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionCosine* Cosine = AddExpression<UMaterialExpressionCosine>(*Material);
		Cosine->Period = 0.0f;
		Cosine->Input.Connect(0, AddScalar(*Material, 0.0f));
		CHECK(TranslateRoughness(*Material, Cosine) == TEXT("1.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSine* Sine = AddExpression<UMaterialExpressionSine>(*Material);
		Sine->Period = 0.0f;
		Sine->Input.Connect(0, AddScalar(*Material, 0.0f));
		CHECK(TranslateRoughness(*Material, Sine) == TEXT("0.0000000f"));
	}
	{
		// A period of 4 makes the input 1 a quarter turn: sin(2 * pi / 4) is 1.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSine* Sine = AddExpression<UMaterialExpressionSine>(*Material);
		Sine->Period = 4.0f;
		Sine->Input.Connect(0, AddScalar(*Material, 1.0f));
		CHECK(TranslateRoughness(*Material, Sine) == TEXT("1.0000000f"));
	}
}

TEST_CASE("MaterialBuild::AnimationExpressions::Sine and Cosine fail without an input", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	for (const bool bSine : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpression* Expression = bSine ? static_cast<UMaterialExpression*>(AddExpression<UMaterialExpressionSine>(*Material))
		                                        : static_cast<UMaterialExpression*>(AddExpression<UMaterialExpressionCosine>(*Material));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Expression);
		CHECK_FALSE(Translate(*Material).bSucceeded);
	}
}

TEST_CASE("MaterialBuild::AnimationExpressions::Max, Min, Step and SmoothStep use their constants for inputs that are not connected", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMax* Max = AddExpression<UMaterialExpressionMax>(*Material);
		Max->ConstA = 2.f;
		Max->ConstB = 3.f;
		CHECK(TranslateRoughness(*Material, Max) == TEXT("3.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMin* Min = AddExpression<UMaterialExpressionMin>(*Material);
		Min->ConstA = 2.f;
		Min->ConstB = 3.f;
		CHECK(TranslateRoughness(*Material, Min) == TEXT("2.0000000f"));
	}
	{
		// Step(Y, X) is 1 when X is at least Y, so the operands are not interchangeable.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStep* Step = AddExpression<UMaterialExpressionStep>(*Material);
		Step->ConstY = 2.f;
		Step->ConstX = 3.f;
		CHECK(TranslateRoughness(*Material, Step) == TEXT("1.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionStep* Step = AddExpression<UMaterialExpressionStep>(*Material);
		Step->ConstY = 3.f;
		Step->ConstX = 2.f;
		CHECK(TranslateRoughness(*Material, Step) == TEXT("0.0000000f"));
	}
	{
		// Halfway between min and max the smooth step is one half, and beyond max it is 1.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSmoothStep* SmoothStep = AddExpression<UMaterialExpressionSmoothStep>(*Material);
		SmoothStep->ConstMin = 0.f;
		SmoothStep->ConstMax = 1.f;
		SmoothStep->ConstValue = 0.5f;
		CHECK(TranslateRoughness(*Material, SmoothStep) == TEXT("0.50000000f"));
		const TStrongObjectPtr<UMaterial> Beyond = NewMaterial();
		UMaterialExpressionSmoothStep* BeyondStep = AddExpression<UMaterialExpressionSmoothStep>(*Beyond);
		BeyondStep->ConstMin = 0.f;
		BeyondStep->ConstMax = 1.f;
		BeyondStep->ConstValue = 2.f;
		CHECK(TranslateRoughness(*Beyond, BeyondStep) == TEXT("1.0000000f"));
	}
	{
		// A connected input replaces its constant.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMax* Max = AddExpression<UMaterialExpressionMax>(*Material);
		Max->ConstA = 2.f;
		Max->ConstB = 3.f;
		Max->B.Connect(0, AddScalar(*Material, 1.f));
		CHECK(TranslateRoughness(*Material, Max) == TEXT("2.0000000f"));
	}
}

// A scrolling texture coordinate needs the time: a panner without a connected time scrolls with the view's game time.
TEST_CASE("MaterialBuild::AnimationExpressions::Panner scrolls with the game time unless a time is connected", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	auto TranslatePannerX = [](UMaterialExpressionConstant* Time, const TStrongObjectPtr<UMaterial>& Material)
	{
		UMaterialExpressionPanner* Panner = AddExpression<UMaterialExpressionPanner>(*Material);
		Panner->SpeedX = 3.f;
		Panner->SpeedY = 0.f;
		if (Time)
		{
			Panner->Time.Connect(0, Time);
		}
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
		Mask->R = true;
		Mask->Input.Connect(0, Panner);
		return TranslateSource(*Material, Mask);
	};

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FString Source = TranslatePannerX(nullptr, Material);
		INFO(Source);
		CHECK(Source.Contains(TEXT("GameTime")));
		CHECK(Source.Contains(TEXT("3.0000000f")));
	}
	{
		// With the time 2 and the speed 3, the offset is 6, whatever the game time is.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FString Source = TranslatePannerX(AddScalar(*Material, 2.f), Material);
		INFO(Source);
		CHECK_FALSE(Source.Contains(TEXT("GameTime")));
		CHECK(Source.Contains(TEXT("6.0000000f")));
	}
}

TEST_CASE("MaterialBuild::AnimationExpressions::The shading vector classes keep their Engine paths and captions", "[MaterialBuild][AnimationExpressions]")
{
	CHECK(UMaterialExpressionCameraVectorWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCameraVectorWS"));
	CHECK(UMaterialExpressionFresnel::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFresnel"));
	CHECK(UMaterialExpressionNormalize::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionNormalize"));
	CHECK(UMaterialExpressionPixelNormalWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPixelNormalWS"));

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(Caption(AddExpression<UMaterialExpressionCameraVectorWS>(*Material)) == TEXT("Camera Vector"));
	CHECK(Caption(AddExpression<UMaterialExpressionFresnel>(*Material)) == TEXT("Fresnel"));
	CHECK(Caption(AddExpression<UMaterialExpressionNormalize>(*Material)) == TEXT("Normalize"));
	CHECK(Caption(AddExpression<UMaterialExpressionPixelNormalWS>(*Material)) == TEXT("PixelNormalWS"));
}

TEST_CASE("MaterialBuild::AnimationExpressions::Normalize scales a vector to unit length", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		// (3, 0, 4) has length 5, so its first component is 0.6.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionConstant3Vector* Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		Vector->Constant = FLinearColor(3.f, 0.f, 4.f);
		UMaterialExpressionNormalize* Normalize = AddExpression<UMaterialExpressionNormalize>(*Material);
		Normalize->VectorInput.Connect(0, Vector);
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
		Mask->R = true;
		Mask->Input.Connect(0, Normalize);
		CHECK(TranslateRoughness(*Material, Mask).StartsWith(TEXT("0.6000000")));
	}
	{
		// A scalar has length one after normalizing, whatever its value.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionNormalize* Normalize = AddExpression<UMaterialExpressionNormalize>(*Material);
		Normalize->VectorInput.Connect(0, AddScalar(*Material, 5.f));
		CHECK(TranslateRoughness(*Material, Normalize) == TEXT("1.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionNormalize* Normalize = AddExpression<UMaterialExpressionNormalize>(*Material);
		Material->GetEditorOnlyData()->Roughness.Connect(0, Normalize);
		CHECK_FALSE(Translate(*Material).bSucceeded);
	}
}

// The rim of a shiny surface reads the pixel normal and the camera vector; a Fresnel that dropped out of the cook would
// leave the material flat.
TEST_CASE("MaterialBuild::AnimationExpressions::Fresnel reads the pixel normal and its exponent", "[MaterialBuild][AnimationExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionFresnel* Fresnel = AddExpression<UMaterialExpressionFresnel>(*Material);
	Fresnel->Exponent = 3.f;
	Fresnel->BaseReflectFraction = 0.25f;
	const FString Source = TranslateSource(*Material, Fresnel);
	INFO(Source);
	CHECK(Source.Contains(TEXT("3.0000000f")));
	CHECK(Source.Contains(TEXT("0.25000000f")));

	const TStrongObjectPtr<UMaterial> Plain = NewMaterial();
	const FString PixelNormal = TranslateSource(*Plain, AddExpression<UMaterialExpressionPixelNormalWS>(*Plain));
	INFO(PixelNormal);
	CHECK(PixelNormal.Contains(TEXT("WorldNormal")));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
