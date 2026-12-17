// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The effect expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the code the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionCloudLayer.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionDepthOfFieldFunction.h"
#include "Materials/MaterialExpressionDistanceCullFade.h"
#include "Materials/MaterialExpressionLightmapUVs.h"
#include "Materials/MaterialExpressionMapARPassthroughCameraUV.h"
#include "Materials/MaterialExpressionPostVolumeUserFlagTest.h"
#include "Materials/MaterialExpressionPrecomputedAOMask.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialInput.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// The translation of a material whose roughness the expression feeds.
	FTranslation B3ETranslate(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation;
	}

	// The first line of the source, without its indentation, that defines a local of the body from a call of the function, or an empty
	// string. The template names the functions too, so only the assignments to the locals of the body count.
	FString B3ECallLine(const FString& Source, const FString& Function)
	{
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			const FString Trimmed = Line.TrimStartAndEnd();
			const int32 Local = Trimmed.Find(TEXT(" _"));
			const int32 Call = Trimmed.Find(TEXT(" = ") + Function + TEXT("("));
			if (!Trimmed.StartsWith(TEXT("//")) && Local != INDEX_NONE && Call != INDEX_NONE && Local < Call)
			{
				return Trimmed;
			}
		}
		return FString();
	}

	FString B3ECaption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}

	// The tooltip as one string without whitespace, since it is wrapped into lines.
	FString B3EToolTip(UMaterialExpression* Expression)
	{
		TArray<FString> ToolTip;
		Expression->GetExpressionToolTip(ToolTip);
		FString Joined = FString::Join(ToolTip, TEXT(""));
		Joined.ReplaceInline(TEXT(" "), TEXT(""));
		return Joined;
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3EffectExpressions::The classes keep their Engine paths", "[MaterialBuild][Batch3EffectExpressions]")
{
	CHECK(UMaterialExpressionDepthOfFieldFunction::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDepthOfFieldFunction"));
	CHECK(UMaterialExpressionDistanceCullFade::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDistanceCullFade"));
	CHECK(UMaterialExpressionPostVolumeUserFlagTest::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPostVolumeUserFlagTest"));
	CHECK(UMaterialExpressionMapARPassthroughCameraUV::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMapARPassthroughCameraUV"));
	CHECK(UMaterialExpressionLightmapUVs::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLightmapUVs"));
	CHECK(UMaterialExpressionPrecomputedAOMask::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPrecomputedAOMask"));
	CHECK(UMaterialExpressionCloudSampleAttribute::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCloudSampleAttribute"));
	CHECK(UMaterialExpressionVolumetricAdvancedMaterialInput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionVolumetricAdvancedMaterialInput"));
	CHECK(UDEPRECATED_MaterialExpressionVolumetricCloudEmptySpaceSkippingInput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionVolumetricCloudEmptySpaceSkippingInput"));

	// The enum of the depth of field function keeps its path as well.
	const UEnum* Enum = StaticEnum<EDepthOfFieldFunctionValue>();
	REQUIRE(Enum != nullptr);
	CHECK(Enum->GetPathName() == TEXT("/Script/Engine.EDepthOfFieldFunctionValue"));
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The editor captions, tooltip and defaults", "[MaterialBuild][Batch3EffectExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionDepthOfFieldFunction* DepthOfField = AddExpression<UMaterialExpressionDepthOfFieldFunction>(*Material);
	UMaterialExpressionPostVolumeUserFlagTest* PostVolume = AddExpression<UMaterialExpressionPostVolumeUserFlagTest>(*Material);
	UMaterialExpressionLightmapUVs* Lightmap = AddExpression<UMaterialExpressionLightmapUVs>(*Material);
	UMaterialExpressionPrecomputedAOMask* AOMask = AddExpression<UMaterialExpressionPrecomputedAOMask>(*Material);
	UMaterialExpressionCloudSampleAttribute* Cloud = AddExpression<UMaterialExpressionCloudSampleAttribute>(*Material);
	UMaterialExpressionVolumetricAdvancedMaterialInput* Volumetric = AddExpression<UMaterialExpressionVolumetricAdvancedMaterialInput>(*Material);

	CHECK(B3ECaption(DepthOfField) == TEXT("DepthOfFieldFunction"));
	CHECK(B3ECaption(AddExpression<UMaterialExpressionDistanceCullFade>(*Material)) == TEXT("Distance Cull Fade"));
	CHECK(B3ECaption(PostVolume) == TEXT("TestPostVolumeUserFlag"));
	CHECK(B3ECaption(AddExpression<UMaterialExpressionMapARPassthroughCameraUV>(*Material)) == TEXT("Map AR Passthrough Camera UVs"));
	CHECK(B3ECaption(Lightmap) == TEXT("LightmapUVs"));
	CHECK(B3ECaption(AOMask) == TEXT("PrecomputedAOMask"));
	CHECK(B3ECaption(Cloud) == TEXT("Cloud Sample Attributes"));
	CHECK(B3ECaption(Volumetric) == TEXT("Volumetric Advanced Input"));
	CHECK(B3EToolTip(Cloud).Contains(TEXT("Cloudsampleattributes.")));

	// The constructors set the node up: collapsed or not, the pins and what the preview shows.
	CHECK_FALSE(DepthOfField->bCollapsed);
	CHECK(PostVolume->bCollapsed);

	REQUIRE(Lightmap->Outputs.Num() == 1);
	CHECK(Lightmap->Outputs[0].OutputName.IsNone());
	CHECK(Lightmap->bShowOutputNameOnPin);
	CHECK(Lightmap->bHidePreviewWindow);

	REQUIRE(AOMask->Outputs.Num() == 1);
	CHECK(AOMask->Outputs[0].OutputName.IsNone());
	CHECK(AOMask->bShowOutputNameOnPin);
	CHECK(AOMask->bHidePreviewWindow);

	REQUIRE(Cloud->Outputs.Num() == 4);
	CHECK(Cloud->Outputs[0].OutputName == FName(TEXT("Altitude")));
	CHECK(Cloud->Outputs[1].OutputName == FName(TEXT("AltitudeInLayer")));
	CHECK(Cloud->Outputs[2].OutputName == FName(TEXT("NormAltitudeInLayer")));
	CHECK(Cloud->Outputs[3].OutputName == FName(TEXT("ShadowSampleDistance")));
	CHECK(Cloud->bShowOutputNameOnPin);

	REQUIRE(Volumetric->Outputs.Num() == 2);
	CHECK(Volumetric->Outputs[0].OutputName == FName(TEXT("ConservativeDensity as Float3")));
	CHECK(Volumetric->Outputs[1].OutputName == FName(TEXT("ConservativeDensity as Float4")));
	CHECK(Volumetric->bShowOutputNameOnPin);

	// The deprecated expression has no outputs.
	CHECK(AddExpression<UDEPRECATED_MaterialExpressionVolumetricCloudEmptySpaceSkippingInput>(*Material)->Outputs.IsEmpty());
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The depth of field function", "[MaterialBuild][Batch3EffectExpressions]")
{
	// Without a depth the pixel depth is used, and the function value names the mask.
	for (const int32 FunctionValue : { 0, 1, 2, 3 })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDepthOfFieldFunction* DepthOfField = AddExpression<UMaterialExpressionDepthOfFieldFunction>(*Material);
		DepthOfField->FunctionValue = static_cast<EDepthOfFieldFunctionValue>(FunctionValue);
		const FString Call = B3ECallLine(B3ETranslate(*Material, DepthOfField).MaterialSource, TEXT("MaterialExpressionDepthOfFieldFunction"));
		CHECK(Call.Contains(TEXT("(GetPixelDepth(Parameters),") + FString::FromInt(FunctionValue) + TEXT(")")));
	}

	// A connected depth replaces the pixel depth.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDepthOfFieldFunction* DepthOfField = AddExpression<UMaterialExpressionDepthOfFieldFunction>(*Material);
		UMaterialExpressionConstant* Depth = AddExpression<UMaterialExpressionConstant>(*Material);
		Depth->R = 0.25f;
		DepthOfField->Depth.Connect(0, Depth);
		DepthOfField->FunctionValue = TDOF_FarMask;
		const FString Call = B3ECallLine(B3ETranslate(*Material, DepthOfField).MaterialSource, TEXT("MaterialExpressionDepthOfFieldFunction"));
		CHECK(Call.Contains(TEXT("(0.25000000f,2)")));
		CHECK_FALSE(Call.Contains(TEXT("GetPixelDepth")));
	}
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The distance cull fade and the post volume user flag", "[MaterialBuild][Batch3EffectExpressions]")
{
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3ETranslate(*Material, AddExpression<UMaterialExpressionDistanceCullFade>(*Material));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("GetDistanceCullFade()"));
	}

	// The constant bit index is used only when no bit index is connected.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPostVolumeUserFlagTest* Flag = AddExpression<UMaterialExpressionPostVolumeUserFlagTest>(*Material);
		CHECK(B3ETranslate(*Material, Flag).GetPixelInput(TEXT("Roughness")) == TEXT("PostVolumeUserFlagTest(0)"));
		Flag->ConstBitIndex = 5;
		CHECK(B3ETranslate(*Material, Flag).GetPixelInput(TEXT("Roughness")) == TEXT("PostVolumeUserFlagTest(5)"));
		UMaterialExpressionConstant* BitIndex = AddExpression<UMaterialExpressionConstant>(*Material);
		BitIndex->R = 2.0f;
		Flag->BitIndex.Connect(0, BitIndex);
		CHECK(B3ETranslate(*Material, Flag).GetPixelInput(TEXT("Roughness")) == TEXT("PostVolumeUserFlagTest(2)"));
	}
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The lightmap UVs and the precomputed AO mask", "[MaterialBuild][Batch3EffectExpressions]")
{
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3ETranslate(*Material, AddExpression<UMaterialExpressionLightmapUVs>(*Material));
		CHECK(B3ECallLine(Translation.MaterialSource, TEXT("GetLightmapUVs")).Contains(TEXT("float2 _3 = GetLightmapUVs(Parameters);")));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("_3.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3ETranslate(*Material, AddExpression<UMaterialExpressionPrecomputedAOMask>(*Material));
		CHECK(Translation.MaterialSource.Contains(TEXT(" _3 = Parameters.AOMaterialMask;")));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("_3"));
	}
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The AR passthrough camera UVs", "[MaterialBuild][Batch3EffectExpressions]")
{
	// The coordinates are required.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMapARPassthroughCameraUV* MapAR = AddExpression<UMaterialExpressionMapARPassthroughCameraUV>(*Material);
		Material->GetEditorOnlyData()->Roughness.Connect(0, MapAR);
		const FTranslation Translation = Translate(*Material);
		CHECK_FALSE(Translation.bSucceeded);
		CHECK(Translation.AllErrors().Contains(TEXT("Missing 'Coordinates' input value.")));
	}

	// A connected constant is interpolated between the two camera UV sets.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionMapARPassthroughCameraUV* MapAR = AddExpression<UMaterialExpressionMapARPassthroughCameraUV>(*Material);
		UMaterialExpressionConstant* Coordinates = AddExpression<UMaterialExpressionConstant>(*Material);
		Coordinates->R = 0.25f;
		MapAR->Coordinates.Connect(0, Coordinates);
		const FString Source = B3ETranslate(*Material, MapAR).MaterialSource;
		CHECK(Source.Contains(TEXT("lerp(ResolvedView.XRPassthroughCameraUVs[0], ResolvedView.XRPassthroughCameraUVs[1], (float4)0.25000000f)")));
	}
}

TEST_CASE("MaterialBuild::Batch3EffectExpressions::The cloud sample attributes and the volumetric advanced input", "[MaterialBuild][Batch3EffectExpressions]")
{
	// Each output of the cloud sample reads another attribute.
	const TCHAR* Functions[] =
	{
		TEXT("MaterialExpressionCloudSampleAltitude"),
		TEXT("MaterialExpressionCloudSampleAltitudeInLayer"),
		TEXT("MaterialExpressionCloudSampleNormAltitudeInLayer"),
	};
	for (int32 OutputIndex = 0; OutputIndex < UE_ARRAY_COUNT(Functions); ++OutputIndex)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionCloudSampleAttribute* Cloud = AddExpression<UMaterialExpressionCloudSampleAttribute>(*Material);
		const FString Call = B3ECallLine(B3ETranslate(*Material, Cloud, OutputIndex).MaterialSource, Functions[OutputIndex]);
		CHECK(Call.Contains(FString(Functions[OutputIndex]) + TEXT("(Parameters)")));
	}

	// The shadow sample distance has no function in the template, and is read from the parameters.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionCloudSampleAttribute* Cloud = AddExpression<UMaterialExpressionCloudSampleAttribute>(*Material);
		const FTranslation Translation = B3ETranslate(*Material, Cloud, 3);
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("_3"));
		TArray<FString> Lines;
		Translation.MaterialSource.ParseIntoArrayLines(Lines);
		FString Definition;
		for (const FString& Line : Lines)
		{
			if (Line.Contains(TEXT(" _3 = ")))
			{
				Definition = Line.TrimStartAndEnd();
				break;
			}
		}
		INFO("definition [" << TCHAR_TO_UTF8(*Definition) << "]");
		CHECK(Definition.Contains(TEXT("ShadowSampleDistance")));
	}

	// The two outputs of the volumetric input are the same density, as float3 and as float4.
	for (const int32 OutputIndex : { 0, 1 })
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionVolumetricAdvancedMaterialInput* Volumetric = AddExpression<UMaterialExpressionVolumetricAdvancedMaterialInput>(*Material);
		const FTranslation Translation = B3ETranslate(*Material, Volumetric, OutputIndex);
		const FString Call = B3ECallLine(Translation.MaterialSource, TEXT("MaterialExpressionVolumeSampleConservativeDensity"));
		if (OutputIndex == 0)
		{
			CHECK(Call.Contains(TEXT("float3 _3 = MaterialExpressionVolumeSampleConservativeDensity(Parameters).xyz;")));
		}
		else
		{
			CHECK(Call.Contains(TEXT("float4 _3 = MaterialExpressionVolumeSampleConservativeDensity(Parameters);")));
		}
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("_3.x"));
	}
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
