// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The view and time expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the value the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionDeltaTime.h"
#include "Materials/MaterialExpressionEyeAdaptation.h"
#include "Materials/MaterialExpressionEyeAdaptationInverse.h"
#include "Materials/MaterialExpressionIsFirstPerson.h"
#include "Materials/MaterialExpressionIsOrthographic.h"
#include "Materials/MaterialExpressionSceneTexelSize.h"
#include "Materials/MaterialExpressionViewProperty.h"
#include "Materials/MaterialExpressionViewSize.h"
#include "Materials/MaterialExpressionWorldPosition.h"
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

	// One component of an output of the expression, read through a mask on the roughness.
	FString B3VComponent(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex, int32 Component)
	{
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(Material);
		Mask->R = Component == 0;
		Mask->G = Component == 1;
		Mask->B = Component == 2;
		Mask->A = Component == 3;
		Mask->Input.Connect(OutputIndex, Expression);
		return B3VRoughness(Material, Mask);
	}

	// The line of the translated source that declares a local, without its indentation.
	FString B3VDeclaration(const FString& Source, const FString& Local)
	{
		const int32 Declaration = Source.Find(FString::Printf(TEXT(" %s = "), *Local));
		if (Declaration == INDEX_NONE)
		{
			return FString();
		}
		const int32 LineStart = Source.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromEnd, Declaration) + 1;
		const int32 LineEnd = Source.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Declaration);
		return Source.Mid(LineStart, LineEnd - LineStart).TrimStartAndEnd();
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

	// The buffer size reads the view size, the size scene texture lookups use, in both components of both outputs.
	for (int32 OutputIndex = 0; OutputIndex < 2; ++OutputIndex)
	{
		for (int32 Component = 0; Component < 2; ++Component)
		{
			INFO("Output " << OutputIndex << ", component " << Component);
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
			View->Property = MEVP_BufferSize;
			const FString Size = B3VComponent(*Material, View, OutputIndex, Component);
			CHECK(Size.StartsWith(OutputIndex == 0 ? TEXT("View.ViewSizeAndInvSize.xy") : TEXT("View.ViewSizeAndInvSize.zw")));
			CHECK(Size.EndsWith(Component == 0 ? TEXT(".x") : TEXT(".y")));
		}
	}

	// The viewport offset is zero in both components of both outputs, and reads nothing from the view.
	for (int32 OutputIndex = 0; OutputIndex < 2; ++OutputIndex)
	{
		for (int32 Component = 0; Component < 2; ++Component)
		{
			INFO("Output " << OutputIndex << ", component " << Component);
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionViewProperty* View = AddExpression<UMaterialExpressionViewProperty>(*Material);
			View->Property = MEVP_ViewportOffset;
			const FString Offset = B3VComponent(*Material, View, OutputIndex, Component);
			INFO(Offset);
			CHECK_FALSE(Offset.Contains(TEXT("View.")));
			CHECK((!Offset.IsEmpty() && FChar::IsDigit(Offset[0])));
			CHECK(FCString::Atof(*Offset) == 0.0f);
		}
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

// The inverse scales the light value with the type it has, so a four component light value keeps its fourth component.
TEST_CASE("MaterialBuild::Batch3ViewExpressions::The eye adaptation inverse keeps the type of the light value", "[MaterialBuild][Batch3ViewExpressions]")
{
	const auto ComponentOf = [](UMaterial& Material, UMaterialExpression* Input, bool bAlpha)
	{
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(Material);
		Mask->B = !bAlpha;
		Mask->A = bAlpha;
		Mask->Input.Connect(0, Input);
		return Mask;
	};

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		UMaterialExpressionConstant4Vector* LightValue = AddExpression<UMaterialExpressionConstant4Vector>(*Material);
		LightValue->Constant = FLinearColor(0.25f, 0.5f, 0.75f, 2.0f);
		Inverse->LightValueInput.Connect(0, LightValue);
		Material->GetEditorOnlyData()->Roughness.Connect(0, ComponentOf(*Material, Inverse, true));
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		CHECK(Translation.bSucceeded);
		if (Translation.bSucceeded)
		{
			// The roughness reads the fourth component of a local, which the whole light value times the lookup defines.
			const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
			INFO(Roughness);
			REQUIRE(Roughness.EndsWith(TEXT(".w")));
			const FString Product = B3VDeclaration(Translation.MaterialSource, Roughness.LeftChop(2));
			INFO(Product);
			CHECK(Product.StartsWith(TEXT("float4 ")));
			CHECK(Product.Contains(TEXT("2.0000000f) * ")));

			// The factor is a local the lookup defines.
			const int32 FactorStart = Product.Find(TEXT(") * ")) + 4;
			const int32 FactorEnd = Product.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromStart, FactorStart);
			const FString Factor = B3VDeclaration(Translation.MaterialSource, Product.Mid(FactorStart, FactorEnd - FactorStart));
			INFO(Factor);
			CHECK(Factor.Contains(TEXT("EyeAdaptationInverseLookup(1.0000000")));
		}
	}

	// A scalar light value stays a scalar, so the roughness reads the product itself, not a component of a vector.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		UMaterialExpressionConstant* LightValue = AddExpression<UMaterialExpressionConstant>(*Material);
		LightValue->R = 0.5f;
		Inverse->LightValueInput.Connect(0, LightValue);
		Material->GetEditorOnlyData()->Roughness.Connect(0, Inverse);
		const FTranslation ScalarTranslation = Translate(*Material);
		INFO(ScalarTranslation.AllErrors());
		REQUIRE(ScalarTranslation.bSucceeded);

		// The roughness reads a local; the line that declares it names the type of the product.
		const FString Line = B3VDeclaration(ScalarTranslation.MaterialSource, ScalarTranslation.GetPixelInput(TEXT("Roughness")));
		INFO(Line);
		CHECK(Line.Contains(TEXT("EyeAdaptationInverseLookup(1.0000000")));
		CHECK(Line.StartsWith(TEXT("MaterialFloat ")));
	}

	// A large world coordinate light value is scaled in large world coordinates, not demoted to float first.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		Inverse->LightValueInput.Connect(0, AddExpression<UMaterialExpressionWorldPosition>(*Material));
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
		Mask->R = true;
		Mask->Input.Connect(0, Inverse);
		Material->GetEditorOnlyData()->Roughness.Connect(0, Mask);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		INFO(Translation.MaterialSource);
		CHECK(Translation.MaterialSource.Contains(TEXT("WSMultiply(")));
	}

	// Unconnected, the light value is a three component one: its third component is there and a fourth is not.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		CHECK(B3VRoughness(*Material, ComponentOf(*Material, Inverse, false)).Contains(TEXT("EyeAdaptationInverseLookup(1.0000000")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionEyeAdaptationInverse* Inverse = AddExpression<UMaterialExpressionEyeAdaptationInverse>(*Material);
		Material->GetEditorOnlyData()->Roughness.Connect(0, ComponentOf(*Material, Inverse, true));
		CHECK_FALSE(Translate(*Material).bSucceeded);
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
