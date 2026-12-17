// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The view and time expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the value the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionDeltaTime.h"
#include "Materials/MaterialExpressionEyeAdaptation.h"
#include "Materials/MaterialExpressionEyeAdaptationInverse.h"
#include "Materials/MaterialExpressionIsFirstPerson.h"
#include "Materials/MaterialExpressionIsOrthographic.h"
#include "Materials/MaterialExpressionSceneTexelSize.h"
#include "Materials/MaterialExpressionViewProperty.h"
#include "Materials/MaterialExpressionViewSize.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// The first component of the roughness the expression feeds, which is how the view values are read (a scalar input reads .x).
	FString B3VRoughness(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.GetPixelInput(TEXT("Roughness"));
	}

	FString B3VCaption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3ViewExpressions::The classes keep their Engine paths", "[MaterialBuild][Batch3ViewExpressions]")
{
	CHECK(UMaterialExpressionViewProperty::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionViewProperty"));
	CHECK(UMaterialExpressionViewSize::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionViewSize"));
	CHECK(UMaterialExpressionSceneTexelSize::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSceneTexelSize"));
	CHECK(UMaterialExpressionIsOrthographic::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionIsOrthographic"));
	CHECK(UMaterialExpressionIsFirstPerson::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionIsFirstPerson"));
	CHECK(UMaterialExpressionDeltaTime::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDeltaTime"));
	CHECK(UMaterialExpressionEyeAdaptation::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionEyeAdaptation"));
	CHECK(UMaterialExpressionEyeAdaptationInverse::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionEyeAdaptationInverse"));
}

TEST_CASE("MaterialBuild::Batch3ViewExpressions::The editor captions", "[MaterialBuild][Batch3ViewExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B3VCaption(AddExpression<UMaterialExpressionViewSize>(*Material)) == TEXT("ViewSize"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionSceneTexelSize>(*Material)) == TEXT("SceneTexelSize"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionIsOrthographic>(*Material)) == TEXT("IsOrthographic"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionIsFirstPerson>(*Material)) == TEXT("IsFirstPerson"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionDeltaTime>(*Material)) == TEXT("DeltaTime"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionEyeAdaptation>(*Material)) == TEXT("EyeAdaptation"));
	CHECK(B3VCaption(AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material)) == TEXT("EyeAdaptationInverse"));

	// The view property is captioned by the display name of the property it reads.
	UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
	const UEnum* ViewPropertyEnum = StaticEnum<EMaterialExposedViewProperty>();
	REQUIRE(ViewPropertyEnum);
	View->Property = MEVP_FieldOfView;
	const FString FieldOfViewCaption = B3VCaption(View);
	CHECK(FieldOfViewCaption == ViewPropertyEnum->GetDisplayNameTextByValue(MEVP_FieldOfView).ToString());
	CHECK_FALSE(FieldOfViewCaption.IsEmpty());
	View->Property = MEVP_ViewSize;
	CHECK(B3VCaption(View) == ViewPropertyEnum->GetDisplayNameTextByValue(MEVP_ViewSize).ToString());
	CHECK(B3VCaption(View) != FieldOfViewCaption);
}

TEST_CASE("MaterialBuild::Batch3ViewExpressions::The outputs", "[MaterialBuild][Batch3ViewExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();

	// The view property exposes the property and its inverse, named on the pins.
	UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
	REQUIRE(View->Outputs.Num() == 2);
	CHECK(View->Outputs[0].OutputName == FName(TEXT("Property")));
	CHECK(View->Outputs[1].OutputName == FName(TEXT("InvProperty")));
	CHECK(View->bShowOutputNameOnPin);
	CHECK(View->Property == MEVP_FieldOfView);

	UMaterialExpressionEyeAdaptation* EyeAdaptation = AddExpression<UMaterialExpressionEyeAdaptation>(*Material);
	REQUIRE(EyeAdaptation->Outputs.Num() == 1);
	CHECK(EyeAdaptation->Outputs[0].OutputName == FName(TEXT("EyeAdaptation")));
	UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
	REQUIRE(Inverse->Outputs.Num() == 1);
	CHECK(Inverse->Outputs[0].OutputName == FName(TEXT("EyeAdaptationInverse")));
}

TEST_CASE("MaterialBuild::Batch3ViewExpressions::The view values the expressions read", "[MaterialBuild][Batch3ViewExpressions]")
{
	// The view property reads the field of view, and the view size and its inverse through the same output.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
		View->Property = MEVP_FieldOfView;
		CHECK(B3VRoughness(*Material, View) == TEXT("View.FieldOfViewWideAngles.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
		View->Property = MEVP_ViewSize;
		CHECK(B3VRoughness(*Material, View, 0) == TEXT("View.ViewSizeAndInvSize.xy.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
		View->Property = MEVP_ViewSize;
		CHECK(B3VRoughness(*Material, View, 1) == TEXT("View.ViewSizeAndInvSize.zw.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
		View->Property = MEVP_ViewportOffset;
		CHECK(B3VRoughness(*Material, View) == TEXT("View.ViewRectMin.xy.x"));
	}

	// The view size is the size, and the scene texel size is its inverse.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		CHECK(B3VRoughness(*Material, AddExpression<UMaterialExpressionViewSize>(*Material)) == TEXT("View.ViewSizeAndInvSize.xy.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		CHECK(B3VRoughness(*Material, AddExpression<UMaterialExpressionSceneTexelSize>(*Material)) == TEXT("View.ViewSizeAndInvSize.zw.x"));
	}
}

// The inverse multiplies the light value by a factor the external code of the eye adaptation computes from the alpha.
TEST_CASE("MaterialBuild::Batch3ViewExpressions::The eye adaptation inverse passes its alpha to the lookup", "[MaterialBuild][Batch3ViewExpressions]")
{
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		REQUIRE(Inverse->ExternalCodeIdentifiers.Num() == 1);
		const FString Unconnected = B3VRoughness(*Material, Inverse);
		CHECK(Unconnected.Contains(TEXT("EyeAdaptationInverseLookup(1.0000000")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		UMaterialExpressionConstant* Alpha = AddExpression<UMaterialExpressionConstant>(*Material);
		Alpha->R = 0.25f;
		Inverse->AlphaInput.Connect(0, Alpha);
		const FString Connected = B3VRoughness(*Material, Inverse);
		CHECK(Connected.Contains(TEXT("EyeAdaptationInverseLookup(0.2500000")));
	}
}

// These expressions have no Build: the registered external code of the class is what the cooker emits.
TEST_CASE("MaterialBuild::Batch3ViewExpressions::The external code expressions emit their registered code", "[MaterialBuild][Batch3ViewExpressions]")
{
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDeltaTime* DeltaTime = AddExpression<UMaterialExpressionDeltaTime>(*Material);
		REQUIRE(DeltaTime->ExternalCodeIdentifiers.Num() == 1);
		CHECK(B3VRoughness(*Material, DeltaTime).Contains(TEXT("View.DeltaTime")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionIsOrthographic* IsOrthographic = AddExpression<UMaterialExpressionIsOrthographic>(*Material);
		REQUIRE(IsOrthographic->ExternalCodeIdentifiers.Num() == 1);
		CHECK(B3VRoughness(*Material, IsOrthographic).Contains(TEXT("IsOrthoProjectionFloat()")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionIsFirstPerson* IsFirstPerson = AddExpression<UMaterialExpressionIsFirstPerson>(*Material);
		REQUIRE(IsFirstPerson->ExternalCodeIdentifiers.Num() == 1);
		CHECK(B3VRoughness(*Material, IsFirstPerson).Contains(TEXT("IsFirstPerson(Parameters)")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptation* EyeAdaptation = AddExpression<UMaterialExpressionEyeAdaptation>(*Material);
		REQUIRE(EyeAdaptation->ExternalCodeIdentifiers.Num() == 1);
		CHECK(B3VRoughness(*Material, EyeAdaptation).Contains(TEXT("EyeAdaptationLookup()")));
	}
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
