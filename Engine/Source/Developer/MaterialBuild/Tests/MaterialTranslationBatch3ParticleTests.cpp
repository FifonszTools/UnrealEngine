// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The particle expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the code the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCachedData.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionParticleDirection.h"
#include "Materials/MaterialExpressionParticleMacroUV.h"
#include "Materials/MaterialExpressionParticleMotionBlurFade.h"
#include "Materials/MaterialExpressionParticlePositionWS.h"
#include "Materials/MaterialExpressionParticleRadius.h"
#include "Materials/MaterialExpressionParticleRandom.h"
#include "Materials/MaterialExpressionParticleRelativeTime.h"
#include "Materials/MaterialExpressionParticleSize.h"
#include "Materials/MaterialExpressionParticleSpeed.h"
#include "Materials/MaterialExpressionParticleSpriteRotation.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// The source of a material whose roughness reads output OutputIndex of a new expression of the class.
	template <typename ExpressionType>
	FString B3PSource(int32 OutputIndex = 0, TFunctionRef<void(ExpressionType&)> Setup = [](ExpressionType&) {})
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		ExpressionType* Expression = AddExpression<ExpressionType>(*Material);
		Setup(*Expression);
		Material->GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.MaterialSource;
	}

	// Whether the source has the code once line breaks and repeated spaces are removed, since long expressions are wrapped.
	bool B3PHasCode(const FString& Source, const TCHAR* Code)
	{
		FString Flat = Source.Replace(TEXT("\r"), TEXT(""));
		Flat.ReplaceInline(TEXT("\n"), TEXT(" "));
		return Flat.Replace(TEXT("  "), TEXT(" ")).Contains(Code, ESearchCase::CaseSensitive);
	}

	// The statement that assigns the roughness, which reads the expression output, without the indentation.
	FString B3PRoughness(const FString& Source)
	{
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			if (Line.TrimStart().StartsWith(TEXT("PixelMaterialInputs.Roughness = "), ESearchCase::CaseSensitive))
			{
				return Line.TrimStartAndEnd();
			}
		}
		return FString();
	}

	FString B3PCaption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3ParticleExpressions::The classes keep their Engine paths", "[MaterialBuild][Batch3ParticleExpressions]")
{
	CHECK(UMaterialExpressionParticleColor::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleColor"));
	CHECK(UMaterialExpressionParticleDirection::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleDirection"));
	CHECK(UMaterialExpressionParticleMacroUV::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleMacroUV"));
	CHECK(UMaterialExpressionParticleMotionBlurFade::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleMotionBlurFade"));
	CHECK(UMaterialExpressionParticlePositionWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticlePositionWS"));
	CHECK(UMaterialExpressionParticleRadius::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleRadius"));
	CHECK(UMaterialExpressionParticleRandom::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleRandom"));
	CHECK(UMaterialExpressionParticleRelativeTime::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleRelativeTime"));
	CHECK(UMaterialExpressionParticleSize::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleSize"));
	CHECK(UMaterialExpressionParticleSpeed::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleSpeed"));
	CHECK(UMaterialExpressionParticleSpriteRotation::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionParticleSpriteRotation"));
}

TEST_CASE("MaterialBuild::Batch3ParticleExpressions::The editor captions, outputs and keywords", "[MaterialBuild][Batch3ParticleExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleColor>(*Material)) == TEXT("Particle Color"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleDirection>(*Material)) == TEXT("Particle Direction"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleMacroUV>(*Material)) == TEXT("Particle MacroUV"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleMotionBlurFade>(*Material)) == TEXT("Particle Motion Blur Fade"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleRadius>(*Material)) == TEXT("Particle Radius"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleRandom>(*Material)) == TEXT("Particle Random Value"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleRelativeTime>(*Material)) == TEXT("Particle Relative Time"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleSize>(*Material)) == TEXT("Particle Size"));
	CHECK(B3PCaption(AddExpression<UMaterialExpressionParticleSpeed>(*Material)) == TEXT("Particle Speed"));

	// The position names its origin, and a new node is absolute.
	UMaterialExpressionParticlePositionWS* Position = AddExpression<UMaterialExpressionParticlePositionWS>(*Material);
	Position->OriginType = EPositionOrigin::Absolute;
	CHECK(B3PCaption(Position) == TEXT("Particle Position (Absolute)"));
	Position->OriginType = EPositionOrigin::CameraRelative;
	CHECK(B3PCaption(Position) == TEXT("Particle Position (Camera Relative)"));

	// The color has the channel outputs with their names on the pins.
	UMaterialExpressionParticleColor* Color = AddExpression<UMaterialExpressionParticleColor>(*Material);
	REQUIRE(Color->Outputs.Num() == 6);
	CHECK(Color->Outputs[0].OutputName == FName(TEXT("RGB")));
	CHECK(Color->Outputs[1].OutputName == FName(TEXT("R")));
	CHECK(Color->Outputs[2].OutputName == FName(TEXT("G")));
	CHECK(Color->Outputs[3].OutputName == FName(TEXT("B")));
	CHECK(Color->Outputs[4].OutputName == FName(TEXT("A")));
	CHECK(Color->Outputs[5].OutputName == FName(TEXT("RGBA")));
	// Each output masks its channels: the color is RGB, then R, G, B, A and RGBA.
	const int32 ColorMasks[6][5] = { { 1, 1, 1, 1, 0 }, { 1, 1, 0, 0, 0 }, { 1, 0, 1, 0, 0 }, { 1, 0, 0, 1, 0 }, { 1, 0, 0, 0, 1 }, { 1, 1, 1, 1, 1 } };
	for (int32 Index = 0; Index < 6; ++Index)
	{
		const FExpressionOutput& Output = Color->Outputs[Index];
		CHECK(Output.Mask == ColorMasks[Index][0]);
		CHECK(Output.MaskR == ColorMasks[Index][1]);
		CHECK(Output.MaskG == ColorMasks[Index][2]);
		CHECK(Output.MaskB == ColorMasks[Index][3]);
		CHECK(Output.MaskA == ColorMasks[Index][4]);
	}
	CHECK(Color->bShowOutputNameOnPin);
	CHECK(Color->GetKeywords().ToString() == TEXT("particle color"));

	// The sprite rotation has radians and degrees.
	UMaterialExpressionParticleSpriteRotation* SpriteRotation = AddExpression<UMaterialExpressionParticleSpriteRotation>(*Material);
	CHECK(B3PCaption(SpriteRotation) == TEXT("Particle Sprite Rotation"));
	REQUIRE(SpriteRotation->Outputs.Num() == 2);
	CHECK(SpriteRotation->Outputs[0].OutputName == FName(TEXT("Rad")));
	CHECK(SpriteRotation->Outputs[1].OutputName == FName(TEXT("Deg")));
	CHECK((SpriteRotation->Outputs[0].Mask == 1 && SpriteRotation->Outputs[0].MaskR == 1 && SpriteRotation->Outputs[0].MaskG == 0));
	CHECK((SpriteRotation->Outputs[1].Mask == 1 && SpriteRotation->Outputs[1].MaskR == 0 && SpriteRotation->Outputs[1].MaskG == 1));
	CHECK(SpriteRotation->bShowOutputNameOnPin);
}

TEST_CASE("MaterialBuild::Batch3ParticleExpressions::The particle inputs", "[MaterialBuild][Batch3ParticleExpressions]")
{
	// The roughness reads the particle input of the expression.
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleRandom>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Random;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleRelativeTime>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.RelativeTime;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleMotionBlurFade>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.MotionBlurFade;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleSpeed>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Velocity.w;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleDirection>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Velocity.xyz.x;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleSize>()) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Size.x;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleRadius>()) == TEXT("PixelMaterialInputs.Roughness = max(Parameters.Particle.TranslatedWorldPositionAndSize.w, .001f);"));
	const FString MacroUV = B3PSource<UMaterialExpressionParticleMacroUV>();
	CHECK(B3PHasCode(MacroUV, TEXT("float2 _3 = GetParticleMacroUV(Parameters);")));
	CHECK(B3PRoughness(MacroUV) == TEXT("PixelMaterialInputs.Roughness = _3.x;"));

	// The color outputs read the color: red, green, blue, alpha and the whole color.
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(0)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.x;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(1)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.x;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(2)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.y;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(3)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.z;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(4)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.w;"));
	CHECK(B3PRoughness(B3PSource<UMaterialExpressionParticleColor>(5)) == TEXT("PixelMaterialInputs.Roughness = Parameters.Particle.Color.x;"));

	// The sprite rotation outputs are radians and degrees.
	CHECK(B3PHasCode(B3PSource<UMaterialExpressionParticleSpriteRotation>(0), TEXT("PixelMaterialInputs.Roughness = float2(Parameters.Particle.SpriteRotation, Parameters.Particle.SpriteRotation * 57.2957795131f).x;")));
	CHECK(B3PHasCode(B3PSource<UMaterialExpressionParticleSpriteRotation>(1), TEXT("PixelMaterialInputs.Roughness = float2(Parameters.Particle.SpriteRotation, Parameters.Particle.SpriteRotation * 57.2957795131f).y;")));
}

TEST_CASE("MaterialBuild::Batch3ParticleExpressions::The particle position origin", "[MaterialBuild][Batch3ParticleExpressions]")
{
	// An absolute position is a world position, and a camera relative one is translated.
	const FString Absolute = B3PSource<UMaterialExpressionParticlePositionWS>(0, [](UMaterialExpressionParticlePositionWS& Expression)
	{
		Expression.OriginType = EPositionOrigin::Absolute;
	});
	CHECK(B3PHasCode(Absolute, TEXT("FWSVector3 _3 = GetParticleWorldPosition(Parameters);")));
	CHECK_FALSE(B3PHasCode(Absolute, TEXT("float3 _3 = Parameters.Particle.TranslatedWorldPositionAndSize.xyz;")));

	const FString CameraRelative = B3PSource<UMaterialExpressionParticlePositionWS>(0, [](UMaterialExpressionParticlePositionWS& Expression)
	{
		Expression.OriginType = EPositionOrigin::CameraRelative;
	});
	CHECK(B3PHasCode(CameraRelative, TEXT("float3 _3 = Parameters.Particle.TranslatedWorldPositionAndSize.xyz;")));
	CHECK_FALSE(B3PHasCode(CameraRelative, TEXT("FWSVector3 _3 = GetParticleWorldPosition(Parameters);")));
}

TEST_CASE("MaterialBuild::Batch3ParticleExpressions::The material records the classes", "[MaterialBuild][Batch3ParticleExpressions]")
{
	// An expression that reads external code puts its class in the editor-only cached data, which keys the shader map.
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionParticleColor* Color = AddExpression<UMaterialExpressionParticleColor>(*Material);
	UMaterialExpressionParticleSize* Size = AddExpression<UMaterialExpressionParticleSize>(*Material);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Color);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Size);
	Material->UpdateCachedExpressionData();
	const TSharedPtr<FMaterialCachedExpressionEditorOnlyData> CachedData = Material->GetCachedExpressionData().EditorOnlyData;
	REQUIRE(CachedData);
	CHECK(CachedData->ReferencedExternalCodeExpressionClasses.Contains(UMaterialExpressionParticleColor::StaticClass()));
	CHECK(CachedData->ReferencedExternalCodeExpressionClasses.Contains(UMaterialExpressionParticleSize::StaticClass()));
	CHECK_FALSE(CachedData->ReferencedExternalCodeExpressionClasses.Contains(UMaterialExpressionParticleRandom::StaticClass()));
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
