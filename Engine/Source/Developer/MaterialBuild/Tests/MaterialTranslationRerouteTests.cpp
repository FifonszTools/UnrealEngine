// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionReroute.h"
#include "TestHarness.h"

// Each case names the regression it catches.
namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* AddRerouteSourceScalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionNamedRerouteDeclaration* AddDeclaration(UMaterial& Material, const TCHAR* Name, UMaterialExpression* Source)
	{
		UMaterialExpressionNamedRerouteDeclaration* Declaration = AddExpression<UMaterialExpressionNamedRerouteDeclaration>(Material);
		Declaration->Name = Name;
		// Transient declarations are not given a guid, and usages find their declaration by it
		Declaration->VariableGuid = FGuid::NewGuid();
		Declaration->Input.Connect(0, Source);
		return Declaration;
	}

	UMaterialExpressionNamedRerouteUsage* AddUsage(UMaterial& Material, UMaterialExpressionNamedRerouteDeclaration* Declaration)
	{
		UMaterialExpressionNamedRerouteUsage* Usage = AddExpression<UMaterialExpressionNamedRerouteUsage>(Material);
		if (Declaration)
		{
			Usage->SetDeclaration(Declaration);
		}
		return Usage;
	}
}

// Regression: a reroute in the chain is dropped or evaluated as a constant, so the pin behind it is lost.
TEST_CASE("MaterialBuild::TranslationReroutes::A chain of reroutes passes the value through", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpression* Previous = AddRerouteSourceScalar(*Material, 0.625f);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		UMaterialExpressionReroute* Reroute = AddExpression<UMaterialExpressionReroute>(*Material);
		Reroute->Input.Connect(0, Previous);
		Previous = Reroute;
	}
	Material->GetEditorOnlyData()->Roughness.Connect(0, Previous);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
}

// Regression: a named reroute usage reads its declaration's value, not a constant or the wrong declaration.
TEST_CASE("MaterialBuild::TranslationReroutes::A named reroute usage reads its declaration", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionNamedRerouteDeclaration* Wanted = AddDeclaration(*Material, TEXT("Wanted"), AddRerouteSourceScalar(*Material, 0.625f));
	UMaterialExpressionNamedRerouteDeclaration* Other = AddDeclaration(*Material, TEXT("Other"), AddRerouteSourceScalar(*Material, 0.875f));
	REQUIRE(Wanted->VariableGuid != Other->VariableGuid);
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddUsage(*Material, Wanted));
	Material->GetEditorOnlyData()->Metallic.Connect(0, AddUsage(*Material, Other));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.87500000f"));
}

// Regression: a second usage of one declaration is evaluated empty because the declaration is consumed by the first.
TEST_CASE("MaterialBuild::TranslationReroutes::Several usages of one declaration all get the value", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionNamedRerouteDeclaration* Declaration = AddDeclaration(*Material, TEXT("Shared"), AddRerouteSourceScalar(*Material, 0.625f));
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddUsage(*Material, Declaration));
	Material->GetEditorOnlyData()->Metallic.Connect(0, AddUsage(*Material, Declaration));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.62500000f"));
}

// Regression: a usage whose declaration was deleted translates silently, so a broken graph compiles into a material that
// shows the wrong value with no error. Translate() runs the MIR translator outside compatibility mode, where the legacy
// behaviour of treating a broken usage as an open input does not apply.
TEST_CASE("MaterialBuild::TranslationReroutes::A usage without a declaration reports an error", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionNamedRerouteUsage* Usage = AddUsage(*Material, nullptr);
	Usage->DeclarationGuid = FGuid::NewGuid();
	Material->GetEditorOnlyData()->Roughness.Connect(0, Usage);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.HasError(TEXT("declaration")));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
