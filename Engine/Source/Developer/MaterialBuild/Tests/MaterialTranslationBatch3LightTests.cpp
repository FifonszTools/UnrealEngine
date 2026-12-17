// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The light and sky expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the code the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionAtmosphericFogColor.h"
#include "Materials/MaterialExpressionAtmosphericLightColor.h"
#include "Materials/MaterialExpressionAtmosphericLightVector.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionLightVector.h"
#include "Materials/MaterialExpressionMainDirectionalLight.h"
#include "Materials/MaterialExpressionSkyAtmosphereLightDirection.h"
#include "Materials/MaterialExpressionSkyAtmosphereLightIlluminance.h"
#include "Materials/MaterialExpressionSkyAtmosphereViewLuminance.h"
#include "Materials/MaterialExpressionSkyLightEnvMapSample.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// The generated source of a material whose roughness the expression feeds. The external code of these expressions is called in a
	// local of the body, so the roughness alone names only that local.
	FString B3LRoughness(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		REQUIRE_FALSE(Translation.GetPixelInput(TEXT("Roughness")).IsEmpty());
		return Translation.MaterialSource;
	}

	// The line that defines the local the call passes as its last argument, or an empty string.
	FString B3LLastArgumentDefinition(const FString& Source, const FString& Call)
	{
		const int32 Close = Call.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		const int32 Comma = Call.Find(TEXT(", "), ESearchCase::CaseSensitive, ESearchDir::FromEnd, Close == INDEX_NONE ? Call.Len() : Close);
		if (Close == INDEX_NONE || Comma == INDEX_NONE)
		{
			return FString();
		}
		const FString Name = Call.Mid(Comma + 2, Close - Comma - 2);
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			const FString Trimmed = Line.TrimStartAndEnd();
			if (!Trimmed.StartsWith(TEXT("//")) && Trimmed.Contains(TEXT(" ") + Name + TEXT(" = ")))
			{
				return Trimmed;
			}
		}
		return FString();
	}

	// The first line of the source, without its indentation, that assigns a local from a call of the function, or an empty string. The
	// template names the functions too, in their definitions and in the functions that call them, so only the assignments in the body count.
	FString B3LCallLine(const FString& Source, const FString& Function)
	{
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			const FString Trimmed = Line.TrimStartAndEnd();
			if (Trimmed.StartsWith(TEXT("float")) && Trimmed.Contains(TEXT(" = ") + Function + TEXT("(")))
			{
				return Trimmed;
			}
		}
		return FString();
	}

	FString B3LCaption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}

	// The tooltip as one string without whitespace, since it is wrapped into lines.
	FString B3LToolTip(UMaterialExpression* Expression)
	{
		TArray<FString> ToolTip;
		Expression->GetExpressionToolTip(ToolTip);
		FString Joined = FString::Join(ToolTip, TEXT(""));
		Joined.ReplaceInline(TEXT(" "), TEXT(""));
		return Joined;
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3LightExpressions::The classes keep their Engine paths", "[MaterialBuild][Batch3LightExpressions]")
{
	CHECK(UMaterialExpressionLightVector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLightVector"));
	CHECK(UMaterialExpressionAtmosphericLightColor::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAtmosphericLightColor"));
	CHECK(UMaterialExpressionAtmosphericLightVector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAtmosphericLightVector"));
	CHECK(UMaterialExpressionAtmosphericFogColor::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAtmosphericFogColor"));
	CHECK(UMaterialExpressionSkyAtmosphereLightIlluminance::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereLightIlluminance"));
	CHECK(UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereLightIlluminanceOnGround"));
	CHECK(UMaterialExpressionSkyAtmosphereLightDiskLuminance::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereLightDiskLuminance"));
	CHECK(UMaterialExpressionSkyAtmosphereAerialPerspective::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereAerialPerspective"));
	CHECK(UMaterialExpressionSkyAtmosphereDistantLightScatteredLuminance::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereDistantLightScatteredLuminance"));
	CHECK(UMaterialExpressionSkyAtmosphereLightDirection::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereLightDirection"));
	CHECK(UMaterialExpressionSkyAtmosphereViewLuminance::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereViewLuminance"));
	CHECK(UMaterialExpressionSkyLightEnvMapSample::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSkyLightEnvMapSample"));
	CHECK(UMaterialExpressionMainDirectionalLight::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMainDirectionalLight"));
}

TEST_CASE("MaterialBuild::Batch3LightExpressions::The editor captions and tooltips", "[MaterialBuild][Batch3LightExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B3LCaption(AddExpression<UMaterialExpressionLightVector>(*Material)) == TEXT("Light Vector"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionAtmosphericLightVector>(*Material)) == TEXT("Atmosphere Sun Light Vector"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionAtmosphericLightColor>(*Material)) == TEXT("Atmosphere Sun Light Illuminance On Ground (not per pixel)"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionAtmosphericFogColor>(*Material)) == TEXT("Atmospheric Fog Color (deprecated)"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionSkyAtmosphereAerialPerspective>(*Material)) == TEXT("SkyAtmosphereAerialPerspective"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionSkyAtmosphereDistantLightScatteredLuminance>(*Material)) == TEXT("SkyAtmosphereDistantLightScatteredLuminance"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionSkyAtmosphereViewLuminance>(*Material)) == TEXT("SkyAtmosphereViewLuminance"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionSkyLightEnvMapSample>(*Material)) == TEXT("Sky Light Env Map Sample"));
	CHECK(B3LCaption(AddExpression<UMaterialExpressionMainDirectionalLight>(*Material)) == TEXT("Forward Selected Directional Light"));

	// The captions of the expressions with a light index show it.
	UMaterialExpressionSkyAtmosphereLightIlluminance* Illuminance = AddExpression<UMaterialExpressionSkyAtmosphereLightIlluminance>(*Material);
	UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround* OnGround = AddExpression<UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround>(*Material);
	UMaterialExpressionSkyAtmosphereLightDiskLuminance* Disk = AddExpression<UMaterialExpressionSkyAtmosphereLightDiskLuminance>(*Material);
	UMaterialExpressionSkyAtmosphereLightDirection* Direction = AddExpression<UMaterialExpressionSkyAtmosphereLightDirection>(*Material);
	for (const int32 LightIndex : { 0, 1 })
	{
		Illuminance->LightIndex = LightIndex;
		OnGround->LightIndex = LightIndex;
		Disk->LightIndex = LightIndex;
		Direction->LightIndex = LightIndex;
		CHECK(B3LCaption(Illuminance) == FString::Printf(TEXT("SkyAtmosphereLightIlluminance[%i]"), LightIndex));
		CHECK(B3LCaption(OnGround) == FString::Printf(TEXT("SkyAtmosphereLightIlluminanceOnGround[%i]"), LightIndex));
		CHECK(B3LCaption(Disk) == FString::Printf(TEXT("SkyAtmosphereLightDiskLuminance[%i]"), LightIndex));
		CHECK(B3LCaption(Direction) == FString::Printf(TEXT("SkyAtmosphereLightDirection[%i]"), LightIndex));
	}

	// The two sky atmosphere illuminances explain themselves on the node.
	CHECK(B3LToolTip(Illuminance).Contains(TEXT("samplesthetransmitancetextureonce")));
	CHECK(B3LToolTip(OnGround).Contains(TEXT("doesnotsamplethetransmitancetexture")));
	CHECK(B3LToolTip(AddExpression<UMaterialExpressionMainDirectionalLight>(*Material)).Contains(TEXT("maindirectionallight")));
}

TEST_CASE("MaterialBuild::Batch3LightExpressions::The main directional light outputs", "[MaterialBuild][Batch3LightExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionMainDirectionalLight* Light = AddExpression<UMaterialExpressionMainDirectionalLight>(*Material);
	REQUIRE(Light->Outputs.Num() == 2);
	CHECK(Light->Outputs[0].OutputName == FName(TEXT("Illuminance")));
	CHECK(Light->Outputs[1].OutputName == FName(TEXT("Direction")));
	CHECK(Light->bShowOutputNameOnPin);
	CHECK(Light->GetOutputValueType(0) == MCT_Float3);
	CHECK(Light->GetOutputValueType(1) == MCT_Float3);
	CHECK(Light->MenuCategories.Num() == 1);

	UMaterialExpressionAtmosphericFogColor* Fog = AddExpression<UMaterialExpressionAtmosphericFogColor>(*Material);
	CHECK_FALSE(Fog->bCollapsed);
}

// The expressions of the sky atmosphere emit the registered external code with the light index and the position they read.
TEST_CASE("MaterialBuild::Batch3LightExpressions::The sky atmosphere expressions emit their code", "[MaterialBuild][Batch3LightExpressions]")
{
	for (const int32 LightIndex : { 0, 1 })
	{
		const FString Index = FString::FromInt(LightIndex);
		{
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionSkyAtmosphereLightDirection* Direction = AddExpression<UMaterialExpressionSkyAtmosphereLightDirection>(*Material);
			Direction->LightIndex = LightIndex;
			REQUIRE(Direction->ExternalCodeIdentifiers.Num() == 1);
			CHECK(B3LCallLine(B3LRoughness(*Material, Direction), TEXT("MaterialExpressionSkyAtmosphereLightDirection")).Contains(TEXT("(Parameters, ") + Index + TEXT(")")));
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround* OnGround = AddExpression<UMaterialExpressionSkyAtmosphereLightIlluminanceOnGround>(*Material);
			OnGround->LightIndex = LightIndex;
			REQUIRE(OnGround->ExternalCodeIdentifiers.Num() == 1);
			CHECK(B3LCallLine(B3LRoughness(*Material, OnGround), TEXT("MaterialExpressionSkyAtmosphereLightIlluminanceOnGround")).Contains(TEXT("(Parameters, ") + Index + TEXT(")")));
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionSkyAtmosphereLightIlluminance* Illuminance = AddExpression<UMaterialExpressionSkyAtmosphereLightIlluminance>(*Material);
			Illuminance->LightIndex = LightIndex;
			REQUIRE(Illuminance->ExternalCodeIdentifiers.Num() == 1);
			// The call passes the world position, then the light index.
				const FString Source = B3LCallLine(B3LRoughness(*Material, Illuminance), TEXT("MaterialExpressionSkyAtmosphereLightIlluminance"));
			CHECK(Source.Contains(TEXT("(Parameters, ")));
			CHECK(Source.Contains(TEXT(", ") + Index + TEXT(")")));
		}
	}

	// The disk luminance converts the angular diameter that overrides the radius of the disk, and passes whether to conserve the energy.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSkyAtmosphereLightDiskLuminance* Disk = AddExpression<UMaterialExpressionSkyAtmosphereLightDiskLuminance>(*Material);
		REQUIRE(Disk->ExternalCodeIdentifiers.Num() == 1);
		const FString Default = B3LCallLine(B3LRoughness(*Material, Disk), TEXT("MaterialExpressionSkyAtmosphereLightDiskLuminance"));
		CHECK(Default.Contains(TEXT("(Parameters, 0, -1.0000000")));
		CHECK(Default.Contains(TEXT(", false)")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSkyAtmosphereLightDiskLuminance* Disk = AddExpression<UMaterialExpressionSkyAtmosphereLightDiskLuminance>(*Material);
		UMaterialExpressionConstant* Diameter = AddExpression<UMaterialExpressionConstant>(*Material);
		Diameter->R = 0.5f;
		Disk->DiskAngularDiameterOverride.Connect(0, Diameter);
		Disk->EnergyConservationForOverridenDiscAngle = true;
		const FString Overridden = B3LCallLine(B3LRoughness(*Material, Disk), TEXT("MaterialExpressionSkyAtmosphereLightDiskLuminance"));
		CHECK(Overridden.Contains(TEXT("(Parameters, 0, ")));
		CHECK_FALSE(Overridden.Contains(TEXT(", -1.0000000")));
		CHECK(Overridden.Contains(TEXT(", true)")));
	}

	// The aerial perspective and the fog color read the world position and the reference space of it.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSkyAtmosphereAerialPerspective* Aerial = AddExpression<UMaterialExpressionSkyAtmosphereAerialPerspective>(*Material);
		REQUIRE(Aerial->ExternalCodeIdentifiers.Num() == 1);
		const FString AbsoluteSource = B3LRoughness(*Material, Aerial);
		const FString Absolute = B3LCallLine(AbsoluteSource, TEXT("MaterialExpressionSkyAtmosphereAerialPerspective"));
		CHECK(Absolute.Contains(TEXT("(Parameters, ")));
		Aerial->WorldPositionOriginType = EPositionOrigin::CameraRelative;
		const FString RelativeSource = B3LRoughness(*Material, Aerial);
		const FString Relative = B3LCallLine(RelativeSource, TEXT("MaterialExpressionSkyAtmosphereAerialPerspective"));
		CHECK(Relative.Contains(TEXT("(Parameters, ")));
		// The position the call receives is another one in each reference space.
		const FString AbsolutePosition = B3LLastArgumentDefinition(AbsoluteSource, Absolute);
		const FString RelativePosition = B3LLastArgumentDefinition(RelativeSource, Relative);
		CHECK_FALSE(AbsolutePosition.IsEmpty());
		CHECK_FALSE(RelativePosition.IsEmpty());
		CHECK(RelativePosition != AbsolutePosition);
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionAtmosphericFogColor* Fog = AddExpression<UMaterialExpressionAtmosphericFogColor>(*Material);
		REQUIRE(Fog->ExternalCodeIdentifiers.Num() == 1);
		CHECK(B3LCallLine(B3LRoughness(*Material, Fog), TEXT("MaterialExpressionSkyAtmosphereAerialPerspective")).Contains(TEXT("(Parameters, ")));
	}

	// The view luminance looks along the camera vector, turned around, unless a direction is connected.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSkyAtmosphereViewLuminance* View = AddExpression<UMaterialExpressionSkyAtmosphereViewLuminance>(*Material);
		REQUIRE(View->ExternalCodeIdentifiers.Num() == 1);
		const FString Source = B3LRoughness(*Material, View);
		// The direction is minus the camera vector, in a local that the call receives.
		FString DirectionLocal;
		TArray<FString> Lines;
		Source.ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			const FString Trimmed = Line.TrimStartAndEnd();
			if (Trimmed.StartsWith(TEXT("float3 _")) && Trimmed.Contains(TEXT("(float3)-1.0000000f * Parameters.CameraVector")))
			{
				const int32 EqualsAt = Trimmed.Find(TEXT(" = "));
				DirectionLocal = Trimmed.Mid(7, EqualsAt - 7);
				break;
			}
		}
		REQUIRE_FALSE(DirectionLocal.IsEmpty());
		const FString Call = B3LCallLine(Source, TEXT("MaterialExpressionSkyAtmosphereViewLuminance"));
		CHECK(Call.Contains(TEXT("(Parameters, ") + DirectionLocal + TEXT(")")));
	}

	// A connected direction replaces the camera vector.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSkyAtmosphereViewLuminance* View = AddExpression<UMaterialExpressionSkyAtmosphereViewLuminance>(*Material);
		UMaterialExpressionConstant3Vector* Direction = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		Direction->Constant = FLinearColor(0.0f, 1.0f, 0.0f);
		// WorldDirection is private, so reach it through reflection.
		const FStructProperty* DirectionProperty = CastField<FStructProperty>(View->GetClass()->FindPropertyByName(TEXT("WorldDirection")));
		REQUIRE(DirectionProperty != nullptr);
		DirectionProperty->ContainerPtrToValuePtr<FExpressionInput>(View)->Connect(0, Direction);
		const FString Source = B3LRoughness(*Material, View);
		const FString Call = B3LCallLine(Source, TEXT("MaterialExpressionSkyAtmosphereViewLuminance"));
		CHECK(Call.Contains(TEXT("(Parameters, ")));
		// The call receives the connected constant, either inline or through the local that defines it.
		const FString Argument = Call + TEXT(" ") + B3LLastArgumentDefinition(Source, Call);
		CHECK(Argument.Contains(TEXT("0.0000000f, 1.0000000f, 0.0000000f")));
		CHECK_FALSE(Argument.Contains(TEXT("CameraVector")));
	}
}

TEST_CASE("MaterialBuild::Batch3LightExpressions::The sky light environment map sample", "[MaterialBuild][Batch3LightExpressions]")
{
	// The direction defaults to up and the roughness to zero.
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionSkyLightEnvMapSample* Sample = AddExpression<UMaterialExpressionSkyLightEnvMapSample>(*Material);
	REQUIRE(Sample->ExternalCodeIdentifiers.Num() == 1);
	const FString Default = B3LCallLine(B3LRoughness(*Material, Sample), TEXT("MaterialExpressionSkyLightEnvMapSample"));
	CHECK(Default.StartsWith(TEXT("float3 _")));
	CHECK(Default.Contains(TEXT("(float3(0.0000000f, 0.0000000f, 1.0000000f), 0.0000000f)")));

	const TStrongObjectPtr<UMaterial> RoughMaterial = NewMaterial();
	UMaterialExpressionSkyLightEnvMapSample* RoughSample = AddExpression<UMaterialExpressionSkyLightEnvMapSample>(*RoughMaterial);
	UMaterialExpressionConstant* RoughnessValue = AddExpression<UMaterialExpressionConstant>(*RoughMaterial);
	RoughnessValue->R = 0.75f;
	RoughSample->Roughness.Connect(0, RoughnessValue);
	// The roughness is the second argument and the direction stays the default.
	const FString Rough = B3LCallLine(B3LRoughness(*RoughMaterial, RoughSample), TEXT("MaterialExpressionSkyLightEnvMapSample"));
	CHECK(Rough.Contains(TEXT("(float3(0.0000000f, 0.0000000f, 1.0000000f), 0.7500000")));
	CHECK_FALSE(Default.Contains(TEXT("0.7500000")));
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
