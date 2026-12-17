// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The object and primitive expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the code the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCachedData.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionBounds.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionObjectBounds.h"
#include "Materials/MaterialExpressionObjectLocalBounds.h"
#include "Materials/MaterialExpressionObjectOrientation.h"
#include "Materials/MaterialExpressionObjectRadius.h"
#include "Materials/MaterialExpressionPerInstanceCustomData.h"
#include "Materials/MaterialExpressionPerInstanceFadeAmount.h"
#include "Materials/MaterialExpressionPerInstanceRandom.h"
#include "Materials/MaterialExpressionPreSkinnedLocalBounds.h"
#include "Materials/MaterialExpressionPreSkinnedNormal.h"
#include "Materials/MaterialExpressionPreSkinnedPosition.h"
#include "Materials/MaterialExpressionPrimitiveData.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// The translation of a material whose roughness the expression feeds.
	FTranslation B3OTranslate(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation;
	}

	// The source of a material whose roughness reads output OutputIndex of a new expression of the class.
	template <typename ExpressionType>
	FString B3OSource(int32 OutputIndex = 0)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		ExpressionType* Expression = AddExpression<ExpressionType>(*Material);
		return B3OTranslate(*Material, Expression, OutputIndex).MaterialSource;
	}

	// The source without line breaks and the indentation after them, since long expressions are wrapped.
	FString B3OFlat(const FString& Source)
	{
		FString Flat = Source.Replace(TEXT("\r"), TEXT(""));
		Flat.ReplaceInline(TEXT("\n"), TEXT(" "));
		return Flat;
	}

	bool B3OHasCode(const FString& Source, const TCHAR* Code)
	{
		return B3OFlat(Source).Replace(TEXT("  "), TEXT(" ")).Contains(Code);
	}

	FString B3OCaption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}

	// The tooltip as one string without whitespace, since it is wrapped into lines.
	FString B3OToolTip(UMaterialExpression* Expression)
	{
		TArray<FString> ToolTip;
		Expression->GetExpressionToolTip(ToolTip);
		FString Joined = FString::Join(ToolTip, TEXT(""));
		Joined.ReplaceInline(TEXT(" "), TEXT(""));
		return Joined;
	}

	FString B3OConnectorToolTip(UMaterialExpression* Expression, int32 OutputIndex)
	{
		TArray<FString> ToolTip;
		Expression->GetConnectorToolTip(INDEX_NONE, OutputIndex, ToolTip);
		return FString::Join(ToolTip, TEXT(" "));
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The classes keep their Engine paths", "[MaterialBuild][Batch3ObjectExpressions]")
{
	CHECK(UMaterialExpressionBounds::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionBounds"));
	CHECK(UMaterialExpressionObjectBounds::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionObjectBounds"));
	CHECK(UMaterialExpressionObjectLocalBounds::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionObjectLocalBounds"));
	CHECK(UMaterialExpressionObjectOrientation::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionObjectOrientation"));
	CHECK(UMaterialExpressionObjectRadius::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionObjectRadius"));
	CHECK(UMaterialExpressionPerInstanceCustomData::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
	CHECK(UMaterialExpressionPerInstanceCustomData3Vector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData3Vector"));
	CHECK(UMaterialExpressionPerInstanceFadeAmount::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPerInstanceFadeAmount"));
	CHECK(UMaterialExpressionPerInstanceRandom::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPerInstanceRandom"));
	CHECK(UMaterialExpressionPreSkinnedLocalBounds::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPreSkinnedLocalBounds"));
	CHECK(UMaterialExpressionPreSkinnedNormal::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPreSkinnedNormal"));
	CHECK(UMaterialExpressionPreSkinnedPosition::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPreSkinnedPosition"));
	CHECK(UMaterialExpressionPrimitiveData::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPrimitiveData"));

	// The enum of the bounds type keeps its path as well.
	const UEnum* Enum = StaticEnum<EMaterialExpressionBoundsType>();
	REQUIRE(Enum != nullptr);
	CHECK(Enum->GetPathName() == TEXT("/Script/Engine.EMaterialExpressionBoundsType"));
}

TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The editor captions, tooltips and defaults", "[MaterialBuild][Batch3ObjectExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B3OCaption(AddExpression<UMaterialExpressionObjectRadius>(*Material)) == TEXT("Object Radius"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionObjectBounds>(*Material)) == TEXT("Object Bounds"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionObjectOrientation>(*Material)) == TEXT("ObjectOrientation"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionPerInstanceRandom>(*Material)) == TEXT("PerInstanceRandom"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionPerInstanceFadeAmount>(*Material)) == TEXT("PerInstanceFadeAmount"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionPreSkinnedNormal>(*Material)) == TEXT("Pre-Skinned Local Normal"));
	CHECK(B3OCaption(AddExpression<UMaterialExpressionPreSkinnedPosition>(*Material)) == TEXT("Pre-Skinned Local Position (deprecated)"));

	UMaterialExpressionPerInstanceCustomData* CustomData = AddExpression<UMaterialExpressionPerInstanceCustomData>(*Material);
	CustomData->DataIndex = 5;
	CHECK(B3OCaption(CustomData) == TEXT("PerInstanceCustomData[5]"));
	UMaterialExpressionPerInstanceCustomData3Vector* CustomData3 = AddExpression<UMaterialExpressionPerInstanceCustomData3Vector>(*Material);
	CustomData3->DataIndex = 5;
	CHECK(B3OCaption(CustomData3) == TEXT("PerInstanceCustomData[5, 6, 7]"));

	// The primitive data names the selected property, and the node default when none is selected.
	UMaterialExpressionPrimitiveData* PrimitiveData = AddExpression<UMaterialExpressionPrimitiveData>(*Material);
	REQUIRE(PrimitiveData->ExternalCodeIdentifiers.Num() > 0);
	CHECK_FALSE(PrimitiveData->SelectedPrimitiveProperty.IsNone());
	CHECK(B3OCaption(PrimitiveData) == PrimitiveData->SelectedPrimitiveProperty.ToString());
	PrimitiveData->SelectedPrimitiveProperty = NAME_None;
	CHECK(B3OCaption(PrimitiveData) == TEXT("Primitive Data"));

	// The bounds type picks the caption.
	UMaterialExpressionBounds* Bounds = AddExpression<UMaterialExpressionBounds>(*Material);
	Bounds->Type = MEILB_InstanceLocal;
	CHECK(B3OCaption(Bounds) == TEXT("Bounds (Instance Local)"));
	Bounds->Type = MEILB_ObjectLocal;
	CHECK(B3OCaption(Bounds) == TEXT("Bounds (Object Local)"));
	Bounds->Type = MEILB_PreSkinnedLocal;
	CHECK(B3OCaption(Bounds) == TEXT("Bounds (Pre-Skinned Local)"));

	UMaterialExpressionObjectLocalBounds* ObjectLocalBounds = AddExpression<UMaterialExpressionObjectLocalBounds>(*Material);
	UMaterialExpressionPreSkinnedLocalBounds* PreSkinnedLocalBounds = AddExpression<UMaterialExpressionPreSkinnedLocalBounds>(*Material);
	CHECK(B3OCaption(ObjectLocalBounds) == TEXT("Object Local Bounds"));
	CHECK(B3OCaption(PreSkinnedLocalBounds) == TEXT("Pre-Skinned Local Bounds"));

	// The four bounds outputs are named and described, and the tooltips are wrapped.
	for (UMaterialExpression* Expression : TArray<UMaterialExpression*>{ Bounds, ObjectLocalBounds, PreSkinnedLocalBounds })
	{
		INFO(*Expression->GetClass()->GetName());
		REQUIRE(Expression->Outputs.Num() == 4);
		CHECK(Expression->Outputs[0].OutputName == FName(TEXT("Half Extents")));
		CHECK(Expression->Outputs[1].OutputName == FName(TEXT("Extents")));
		CHECK(Expression->Outputs[2].OutputName == FName(TEXT("Min")));
		CHECK(Expression->Outputs[3].OutputName == FName(TEXT("Max")));
		CHECK(Expression->bShowOutputNameOnPin);
		CHECK(B3OConnectorToolTip(Expression, 0).Contains(TEXT("Half the extent")));
		CHECK(B3OConnectorToolTip(Expression, 1).Replace(TEXT(" "), TEXT("")).Contains(TEXT("Sameas2xHalfExtents")));
		CHECK(B3OConnectorToolTip(Expression, 2).Contains(TEXT("Minimum 3D point")));
		CHECK(B3OConnectorToolTip(Expression, 3).Contains(TEXT("Maximum 3D point")));
		CHECK(B3OConnectorToolTip(Expression, 4).IsEmpty());
	}
	CHECK(B3OConnectorToolTip(ObjectLocalBounds, 0).Contains(TEXT("object bounding box")));
	CHECK(B3OConnectorToolTip(PreSkinnedLocalBounds, 0).Contains(TEXT("pre-skinned bounding box")));
	CHECK(B3OToolTip(ObjectLocalBounds).StartsWith(TEXT("Returnsvariousinfoabouttheobjectlocalboundingbox.")));
	CHECK(B3OToolTip(Bounds).StartsWith(TEXT("Returnsboundingboxinfoofthespecifiedtype.")));
	CHECK(B3OToolTip(PreSkinnedLocalBounds).Contains(TEXT("Willreturntheregularlocalspaceboundingboxforstaticmeshes.")));
	CHECK(B3OToolTip(AddExpression<UMaterialExpressionPreSkinnedNormal>(*Material)).Contains(TEXT("pre-skinnedlocalnormalforskeletalmeshes")));
	CHECK(B3OToolTip(AddExpression<UMaterialExpressionPreSkinnedPosition>(*Material)).StartsWith(TEXT("Deprecated,hasbeenmergedinto'LocalPosition'.")));

	// The deprecated position names itself, and both pre-skinned expressions have one unnamed output.
	UMaterialExpressionPreSkinnedPosition* PreSkinnedPosition = AddExpression<UMaterialExpressionPreSkinnedPosition>(*Material);
	UMaterialExpressionPreSkinnedNormal* PreSkinnedNormal = AddExpression<UMaterialExpressionPreSkinnedNormal>(*Material);
	CHECK(PreSkinnedPosition->GetCreationName().ToString() == TEXT("PreSkinnedPosition (Deprecated)"));
	CHECK(PreSkinnedPosition->GetCreationDescription().ToString().Contains(TEXT("merged into 'Local Position'")));
	CHECK(PreSkinnedPosition->GetKeywords().ToString() == TEXT("position"));
	CHECK(PreSkinnedNormal->GetKeywords().ToString() == TEXT("normal"));
	REQUIRE(PreSkinnedPosition->Outputs.Num() == 1);
	CHECK(PreSkinnedPosition->Outputs[0].OutputName.IsNone());
	REQUIRE(PreSkinnedNormal->Outputs.Num() == 1);
	CHECK(PreSkinnedNormal->Outputs[0].OutputName.IsNone());
}

TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The bounds expressions", "[MaterialBuild][Batch3ObjectExpressions]")
{
	// Each expression emits the four outputs from the primitive data: half extents, extents, minimum and maximum.
	const FString ObjectLocalHalf = TEXT("float3 _3 = ((GetPrimitiveData(Parameters).LocalObjectBoundsMax - GetPrimitiveData(Parameters).LocalObjectBoundsMin) / 2.0f);");
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectLocalBounds>(0), *ObjectLocalHalf));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectLocalBounds>(1), TEXT("float3 _3 = (GetPrimitiveData(Parameters).LocalObjectBoundsMax - GetPrimitiveData(Parameters).LocalObjectBoundsMin);")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectLocalBounds>(2), TEXT("float3 _3 = GetPrimitiveData(Parameters).LocalObjectBoundsMin;")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectLocalBounds>(3), TEXT("float3 _3 = GetPrimitiveData(Parameters).LocalObjectBoundsMax;")));

	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPreSkinnedLocalBounds>(0), TEXT("float3 _3 = ((GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMax - GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMin) / 2.0f);")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPreSkinnedLocalBounds>(1), TEXT("float3 _3 = (GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMax - GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMin);")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPreSkinnedLocalBounds>(2), TEXT("float3 _3 = GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMin;")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPreSkinnedLocalBounds>(3), TEXT("float3 _3 = GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMax;")));

	// The bounds expression reads the set its type names, with the same four outputs.
	struct FBoundsCase { EMaterialExpressionBoundsType Type; const TCHAR* Extent; const TCHAR* Min; };
	const FBoundsCase Cases[] = {
		{ MEILB_InstanceLocal, TEXT("float3 _3 = (GetPrimitiveData(Parameters).InstanceLocalBoundsExtent);"), TEXT("float3 _3 = (GetPrimitiveData(Parameters).InstanceLocalBoundsCenter - GetPrimitiveData(Parameters).InstanceLocalBoundsExtent);") },
		{ MEILB_ObjectLocal, TEXT("float3 _3 = ((GetPrimitiveData(Parameters).LocalObjectBoundsMax - GetPrimitiveData(Parameters).LocalObjectBoundsMin) / 2.0f);"), TEXT("float3 _3 = GetPrimitiveData(Parameters).LocalObjectBoundsMin;") },
		{ MEILB_PreSkinnedLocal, TEXT("float3 _3 = ((GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMax - GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMin) / 2.0f);"), TEXT("float3 _3 = GetPrimitiveData(Parameters).PreSkinnedLocalBoundsMin;") },
	};
	for (const FBoundsCase& Case : Cases)
	{
		INFO("Type " << static_cast<int32>(Case.Type));
		for (const int32 OutputIndex : { 0, 2 })
		{
			const TStrongObjectPtr<UMaterial> Material = NewMaterial();
			UMaterialExpressionBounds* Bounds = AddExpression<UMaterialExpressionBounds>(*Material);
			Bounds->Type = Case.Type;
			const FString Source = B3OTranslate(*Material, Bounds, OutputIndex).MaterialSource;
			CHECK(B3OHasCode(Source, OutputIndex == 0 ? Case.Extent : Case.Min));
		}
	}
}

TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The object and per instance expressions", "[MaterialBuild][Batch3ObjectExpressions]")
{
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectOrientation>(), TEXT("float3 _3 = GetObjectOrientation(Parameters);")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectRadius>(), TEXT("PixelMaterialInputs.Roughness = GetPrimitiveData(Parameters).ObjectRadius;")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionObjectBounds>(), TEXT("GetPrimitiveData(Parameters).ObjectBounds")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPerInstanceFadeAmount>(), TEXT("GetPerInstanceFadeAmount(Parameters)")));
	CHECK(B3OHasCode(B3OSource<UMaterialExpressionPerInstanceRandom>(), TEXT("GetPerInstanceRandom(Parameters)")));

	// The custom data passes the index and the default, which a connected input replaces.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPerInstanceCustomData* CustomData = AddExpression<UMaterialExpressionPerInstanceCustomData>(*Material);
		CustomData->DataIndex = 3;
		CustomData->ConstDefaultValue = 0.5f;
		CHECK(B3OHasCode(B3OTranslate(*Material, CustomData).MaterialSource, TEXT("MaterialFloat _3 = GetPerInstanceCustomData(Parameters, 3, 0.50000000f);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPerInstanceCustomData* CustomData = AddExpression<UMaterialExpressionPerInstanceCustomData>(*Material);
		UMaterialExpressionConstant* Default = AddExpression<UMaterialExpressionConstant>(*Material);
		Default->R = 0.25f;
		CustomData->DefaultValue.Connect(0, Default);
		CustomData->DataIndex = 1;
		CHECK(B3OHasCode(B3OTranslate(*Material, CustomData).MaterialSource, TEXT("MaterialFloat _3 = GetPerInstanceCustomData(Parameters, 1, 0.25000000f);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPerInstanceCustomData3Vector* CustomData = AddExpression<UMaterialExpressionPerInstanceCustomData3Vector>(*Material);
		CustomData->DataIndex = 4;
		CustomData->ConstDefaultValue = FLinearColor(0.25f, 0.5f, 0.75f);
		CHECK(B3OHasCode(B3OTranslate(*Material, CustomData).MaterialSource, TEXT("float3 _3 = GetPerInstanceCustomData3Vector(Parameters, 4, float3(0.25000000f, 0.50000000f, 0.75000000f));")));
		// Both custom data expressions mark the material as reading per instance custom data.
		Material->UpdateCachedExpressionData();
		CHECK(Material->GetCachedExpressionData().bHasPerInstanceCustomData);
		CHECK_FALSE(Material->GetCachedExpressionData().bHasPerInstanceRandom);
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPerInstanceCustomData* CustomData = AddExpression<UMaterialExpressionPerInstanceCustomData>(*Material);
		B3OTranslate(*Material, CustomData);
		Material->UpdateCachedExpressionData();
		CHECK(Material->GetCachedExpressionData().bHasPerInstanceCustomData);
		CHECK_FALSE(Material->GetCachedExpressionData().bHasPerInstanceRandom);
	}
}

TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The primitive data", "[MaterialBuild][Batch3ObjectExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionPrimitiveData* PrimitiveData = AddExpression<UMaterialExpressionPrimitiveData>(*Material);

	// A new node selects the first identifier, and the options list every identifier.
	REQUIRE(PrimitiveData->ExternalCodeIdentifiers.Num() > 1);
	CHECK(PrimitiveData->SelectedPrimitiveProperty == PrimitiveData->ExternalCodeIdentifiers[0]);
	// The editor reads the options through the function the property names.
	UFunction* GetOptions = PrimitiveData->FindFunction(TEXT("GetPrimitiveProperties"));
	REQUIRE(GetOptions != nullptr);
	struct FGetOptionsParams { TArray<FString> ReturnValue; } GetOptionsParams;
	PrimitiveData->ProcessEvent(GetOptions, &GetOptionsParams);
	const TArray<FString>& Options = GetOptionsParams.ReturnValue;
	REQUIRE(Options.Num() == PrimitiveData->ExternalCodeIdentifiers.Num());
	for (int32 Index = 0; Index < Options.Num(); ++Index)
	{
		CHECK(Options[Index] == PrimitiveData->ExternalCodeIdentifiers[Index].ToString());
	}

	// The selected property decides the code that is emitted.
	CHECK(PrimitiveData->SelectedPrimitiveProperty == FName(TEXT("WPOMaxExtent")));
	CHECK(B3OHasCode(B3OTranslate(*Material, PrimitiveData).MaterialSource, TEXT("MaterialFloat _3 = GetPrimitiveData(Parameters).MaxWPOExtent;")));
	const FName Selected = PrimitiveData->ExternalCodeIdentifiers.Last();
	CHECK(Selected == FName(TEXT("DeterminantSign")));
	PrimitiveData->SelectedPrimitiveProperty = Selected;
	const FString Source = B3OTranslate(*Material, PrimitiveData).MaterialSource;
	CHECK(B3OHasCode(Source, TEXT("GetPrimitive_DeterminantSign_FromFlags(GetPrimitiveData(Parameters).Flags)")));

	// A property that is not an identifier is an error.
	const TStrongObjectPtr<UMaterial> BadMaterial = NewMaterial();
	UMaterialExpressionPrimitiveData* Bad = AddExpression<UMaterialExpressionPrimitiveData>(*BadMaterial);
	Bad->SelectedPrimitiveProperty = FName(TEXT("NotAPrimitiveProperty"));
	BadMaterial->GetEditorOnlyData()->Roughness.Connect(0, Bad);
	const FTranslation BadTranslation = Translate(*BadMaterial);
	CHECK_FALSE(BadTranslation.bSucceeded);
	CHECK(BadTranslation.AllErrors().Contains(TEXT("PrimitiveData: identifier 'NotAPrimitiveProperty' not found in BaseMaterialExpressions.ini")));
}

TEST_CASE("MaterialBuild::Batch3ObjectExpressions::The pre-skinned position and normal", "[MaterialBuild][Batch3ObjectExpressions]")
{
	// Both are vertex shader inputs, so they translate through the world position offset.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPreSkinnedPosition* Position = AddExpression<UMaterialExpressionPreSkinnedPosition>(*Material);
		Material->GetEditorOnlyData()->WorldPositionOffset.Connect(0, Position);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		CHECK(B3OHasCode(Translation.MaterialSource, TEXT("Parameters.PreSkinnedPosition")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPreSkinnedNormal* Normal = AddExpression<UMaterialExpressionPreSkinnedNormal>(*Material);
		Material->GetEditorOnlyData()->WorldPositionOffset.Connect(0, Normal);
		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		CHECK(B3OHasCode(Translation.MaterialSource, TEXT("Parameters.PreSkinnedNormal")));
	}
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
