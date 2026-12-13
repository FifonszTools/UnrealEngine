// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionScalarParameter* AddScalarParameter(UMaterial& Material, const TCHAR* Name, float DefaultValue)
	{
		UMaterialExpressionScalarParameter* Parameter = AddExpression<UMaterialExpressionScalarParameter>(Material);
		Parameter->ParameterName = Name;
		Parameter->DefaultValue = DefaultValue;
		return Parameter;
	}

	bool ReadsUniformBuffer(const FString& Expression)
	{
		return Expression.StartsWith(TEXT("__Material_UB__.PreshaderBuffer["));
	}

	// The default value the table gives the numeric parameter of that name and type. Fails the test when the table has no such
	// parameter, which is what instances not being able to set it looks like.
	UE::Shader::FValue GetTableDefault(const FMaterialUniformTable& Table, EMaterialParameterType Type, const TCHAR* Name)
	{
		for (const FMaterialNumericParameterInfo& Parameter : Table.NumericParameters)
		{
			if (Parameter.ParameterType == Type && Parameter.ParameterInfo.Name == FName(Name))
			{
				return Table.GetDefaultParameterValue(Parameter.ParameterType, Parameter.DefaultValueOffset);
			}
		}
		INFO("The table has " << Table.NumericParameters.Num() << " numeric parameters, none is " << TCHAR_TO_UTF8(Name));
		FAIL_CHECK("Parameter missing from the uniform table");
		return UE::Shader::FValue();
	}
}

TEST_CASE("MaterialBuild::TranslationParameters::A scalar parameter is read from the uniform buffer", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddScalarParameter(*Material, TEXT("Rough"), 0.1f));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	INFO(Roughness);
	CHECK(ReadsUniformBuffer(Roughness));
}

TEST_CASE("MaterialBuild::TranslationParameters::The default value of a parameter is not part of the shader", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Material, TEXT("Rough"), 0.1f);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Parameter);
	const FTranslation Before = Translate(*Material);

	// Instances change the value without recompiling, so the shader cannot depend on it
	Parameter->DefaultValue = 0.9f;
	const FTranslation After = Translate(*Material);

	REQUIRE(Before.bSucceeded);
	REQUIRE(After.bSucceeded);
	CHECK(Before.MaterialSource == After.MaterialSource);
}

TEST_CASE("MaterialBuild::TranslationParameters::Parameters of different names get different slots", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionScalarParameter* First = AddScalarParameter(*Material, TEXT("First"), 0.1f);
	UMaterialExpressionScalarParameter* Second = AddScalarParameter(*Material, TEXT("Second"), 0.2f);
	Material->GetEditorOnlyData()->Roughness.Connect(0, First);
	Material->GetEditorOnlyData()->Metallic.Connect(0, Second);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	const FString Metallic = Translation.GetPixelInput(TEXT("Metallic"));
	INFO(Roughness);
	INFO(Metallic);
	CHECK(ReadsUniformBuffer(Roughness));
	CHECK(ReadsUniformBuffer(Metallic));
	CHECK(Roughness != Metallic);
}

TEST_CASE("MaterialBuild::TranslationParameters::One parameter read twice is the same slot", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Material, TEXT("Shared"), 0.1f);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Parameter);
	Material->GetEditorOnlyData()->Metallic.Connect(0, Parameter);

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	INFO(Roughness);
	CHECK(ReadsUniformBuffer(Roughness));
	CHECK(Roughness == Translation.GetPixelInput(TEXT("Metallic")));
}

TEST_CASE("MaterialBuild::TranslationParameters::A vector parameter is read from the uniform buffer", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionVectorParameter* Parameter = AddExpression<UMaterialExpressionVectorParameter>(*Material);
	Parameter->ParameterName = TEXT("Tint");
	Parameter->DefaultValue = FLinearColor(0.1f, 0.2f, 0.3f, 1.f);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Parameter);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString BaseColor = Translation.GetPixelInput(TEXT("BaseColor"));
	INFO(BaseColor);
	// Not a literal: the value is only known when the parameter is set, so the shader reads it through a local, which is
	// what differs from the same material with the parameter disconnected
	const TStrongObjectPtr<UMaterial> Disconnected = NewMaterial();
	const FTranslation DisconnectedTranslation = Translate(*Disconnected);
	REQUIRE(DisconnectedTranslation.bSucceeded);
	CHECK(!BaseColor.IsEmpty());
	CHECK(BaseColor != DisconnectedTranslation.GetPixelInput(TEXT("BaseColor")));
	CHECK(!BaseColor.Contains(TEXT("0.1000000")));
	// The value comes from the uniform buffer
	CHECK(Translation.MaterialSource.Contains(TEXT("__Material_UB__.PreshaderBuffer[")));
	CHECK(BaseColor.StartsWith(TEXT("_")));
}

TEST_CASE("MaterialBuild::TranslationParameters::A scalar parameter default is stored in the table under its name", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Material, TEXT("Rough"), 0.25f);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Parameter);
	const FTranslation Before = Translate(*Material);

	// The shader reads the value by slot, so a new default only changes the table
	Parameter->DefaultValue = 0.75f;
	const FTranslation After = Translate(*Material);

	INFO(Before.AllErrors());
	INFO(After.AllErrors());
	REQUIRE(Before.bSucceeded);
	REQUIRE(After.bSucceeded);
	CHECK(GetTableDefault(Before.UniformTable, EMaterialParameterType::Scalar, TEXT("Rough")).AsFloatScalar() == 0.25f);
	CHECK(GetTableDefault(After.UniformTable, EMaterialParameterType::Scalar, TEXT("Rough")).AsFloatScalar() == 0.75f);
}

TEST_CASE("MaterialBuild::TranslationParameters::A vector parameter default keeps all four channels", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionVectorParameter* Parameter = AddExpression<UMaterialExpressionVectorParameter>(*Material);
	Parameter->ParameterName = TEXT("Tint");
	Parameter->DefaultValue = FLinearColor(0.1f, 0.2f, 0.3f, 0.4f);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Parameter);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	// A channel that was dropped or stored as a scalar differs by far more than the tolerance
	const FLinearColor Default = GetTableDefault(Translation.UniformTable, EMaterialParameterType::Vector, TEXT("Tint")).AsLinearColor();
	CHECK(Default.Equals(FLinearColor(0.1f, 0.2f, 0.3f, 0.4f), UE_KINDA_SMALL_NUMBER));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
