// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Hash/xxhash.h"
#include "MaterialCachedData.h"
#include "MaterialExternalCodeExpressionTestTypes.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/IMaterialCompileHost.h"
#include "Materials/MaterialExternalCodeRegistry.h"
#include "TestHarness.h"
#include "UObject/UnrealType.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialBuildTestExternalCodeExpression* AddExternalCode(UMaterial& Material, TArray<FName> Identifiers)
	{
		UMaterialBuildTestExternalCodeExpression* Expression = AddExpression<UMaterialBuildTestExternalCodeExpression>(Material);
		Expression->ExternalCodeIdentifiers = MoveTemp(Identifiers);
		return Expression;
	}

	// The references hash reads the identifiers of each class's default object, which come from config. Sets them for one test:
	// EyeAdaptation, an undeclared identifier and DeltaTime for the other class, DeltaTime for the main one.
	struct FDefaultIdentifiersGuard
	{
		TArray<FName>& Other = GetMutableDefault<UMaterialBuildTestOtherExternalCodeExpression>()->ExternalCodeIdentifiers;
		TArray<FName>& Main = GetMutableDefault<UMaterialBuildTestExternalCodeExpression>()->ExternalCodeIdentifiers;
		const TArray<FName> SavedOther = Other;
		const TArray<FName> SavedMain = Main;

		FDefaultIdentifiersGuard()
		{
			Other = { TEXT("EyeAdaptation"), TEXT("NotDeclared"), TEXT("DeltaTime") };
			Main = { TEXT("DeltaTime") };
		}
		~FDefaultIdentifiersGuard()
		{
			Other = SavedOther;
			Main = SavedMain;
		}
	};

	uint64 HashClasses(TArray<TObjectPtr<UClass>> Classes)
	{
		FMaterialCachedExpressionData CachedData;
		CachedData.EditorOnlyData->ReferencedExternalCodeExpressionClasses = MoveTemp(Classes);
		return UE::Materials::GetMaterialCompileHost().GetExternalCodeReferencesHash(CachedData);
	}
}

// The expression classes and their config sections name /Script/Engine paths, and saved materials name the class by it.
TEST_CASE("MaterialBuild::ExternalCodeExpression::The base class keeps its Engine path", "[MaterialBuild][ExternalCode]")
{
	CHECK(UMaterialExpressionExternalCodeBase::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionExternalCodeBase"));
}

// The class list feeds the external code hash of the shader map id; a class missing from it leaves stale shaders when the
// declarations change.
TEST_CASE("MaterialBuild::ExternalCodeExpression::Analysis records the class once", "[MaterialBuild][ExternalCode]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestExternalCodeExpression* First = AddExternalCode(*Material, { TEXT("DeltaTime") });
	UMaterialBuildTestExternalCodeExpression* Second = AddExternalCode(*Material, { TEXT("DeltaTime") });
	Material->GetEditorOnlyData()->Roughness.Connect(0, First);
	Material->GetEditorOnlyData()->Metallic.Connect(0, Second);

	Material->UpdateCachedExpressionData();
	const TSharedPtr<FMaterialCachedExpressionEditorOnlyData> CachedData = Material->GetCachedExpressionData().EditorOnlyData;
	REQUIRE(CachedData);
	CHECK(CachedData->ReferencedExternalCodeExpressionClasses == TArray<TObjectPtr<UClass>>{ UMaterialBuildTestExternalCodeExpression::StaticClass() });
}

// The class list names editor-only expression classes. Cooked games must not import them, while cooked editors that compile
// shaders on demand still need the list, so it lives in the editor-only data the optional packages carry.
TEST_CASE("MaterialBuild::ExternalCodeExpression::The class list is editor-only data", "[MaterialBuild][ExternalCode]")
{
	CHECK(FindFProperty<FProperty>(FMaterialCachedExpressionData::StaticStruct(), TEXT("ReferencedExternalCodeExpressionClasses")) == nullptr);
	CHECK(FindFProperty<FProperty>(FMaterialCachedExpressionEditorOnlyData::StaticStruct(),
		GET_MEMBER_NAME_CHECKED(FMaterialCachedExpressionEditorOnlyData, ReferencedExternalCodeExpressionClasses)) != nullptr);
}

// The shader map id stores the hash, so the same classes must give the same value and a change to a declaration they read must
// change it.
TEST_CASE("MaterialBuild::ExternalCodeExpression::The references hash covers each class's declarations in order", "[MaterialBuild][ExternalCode]")
{
	const FMaterialExternalCodeDeclaration* DeltaTime = MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("DeltaTime"));
	const FMaterialExternalCodeDeclaration* EyeAdaptation = MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("EyeAdaptation"));
	REQUIRE(DeltaTime);
	REQUIRE(EyeAdaptation);
	REQUIRE(!MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("NotDeclared")));
	FDefaultIdentifiersGuard Identifiers;

	// Each class's declared identifiers in order, undeclared ones skipped.
	FXxHash64Builder Expected;
	EyeAdaptation->UpdateHash(Expected);
	DeltaTime->UpdateHash(Expected);
	DeltaTime->UpdateHash(Expected);
	const TArray<TObjectPtr<UClass>> Classes = { UMaterialBuildTestOtherExternalCodeExpression::StaticClass(), UMaterialBuildTestExternalCodeExpression::StaticClass() };
	const uint64 Hash = HashClasses(Classes);
	CHECK(Hash == Expected.Finalize().Hash);

	const uint64 EmptyHash = HashClasses({});
	CHECK(Hash != EmptyHash);
	CHECK(HashClasses({ Classes[1], Classes[0] }) != Hash);

	// Cooked editors without the optional editor-only data can't compile the material and hash no classes.
	FMaterialCachedExpressionData NoEditorOnlyData;
	NoEditorOnlyData.EditorOnlyData.Reset();
	CHECK(UE::Materials::GetMaterialCompileHost().GetExternalCodeReferencesHash(NoEditorOnlyData) == EmptyHash);

	CHECK(HashClasses({ nullptr, Classes[0], Classes[1], nullptr }) == Hash);
}

// A material resource's shader map id reads the hash through RenderAssets, which routes it to the compile host MaterialBuild
// registers.
TEST_CASE("MaterialBuild::ExternalCodeExpression::A material resource hashes the classes its material reads", "[MaterialBuild][ExternalCode]")
{
	FDefaultIdentifiersGuard Identifiers;
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestExternalCodeExpression* Main = AddExternalCode(*Material, { TEXT("DeltaTime") });
	UMaterialBuildTestOtherExternalCodeExpression* Other = AddExpression<UMaterialBuildTestOtherExternalCodeExpression>(*Material);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Main);
	Material->GetEditorOnlyData()->Metallic.Connect(0, Other);
	Material->UpdateCachedExpressionData();

	FMaterialResource Resource;
	Resource.SetMaterial(Material.Get(), nullptr, SP_PCD3D_SM6, EMaterialQualityLevel::High);
	FMaterialShaderMapId ShaderMapId;
	Resource.BuildShaderMapId(ShaderMapId, nullptr);
	const uint64 Hash = ShaderMapId.ExternalCodeReferencesHash;
	CHECK(Hash == HashClasses(Material->GetCachedExpressionData().EditorOnlyData->ReferencedExternalCodeExpressionClasses));
	CHECK(Hash != HashClasses({}));
}

// The base Build is what every external code expression without its own Build translates with, so a material reading one
// gets its declaration's code.
TEST_CASE("MaterialBuild::ExternalCodeExpression::One identifier is read by every output", "[MaterialBuild][Translation][ExternalCode]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	REQUIRE(MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("DeltaTime")));

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestExternalCodeExpression* Expression = AddExternalCode(*Material, { TEXT("DeltaTime") });
	Expression->Outputs.Add(FExpressionOutput(TEXT("Second")));
	Material->GetEditorOnlyData()->Roughness.Connect(0, Expression);
	Material->GetEditorOnlyData()->Metallic.Connect(1, Expression);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")).Contains(TEXT("View.DeltaTime")));
	CHECK(Translation.GetPixelInput(TEXT("Metallic")).Contains(TEXT("View.DeltaTime")));
}

// With several identifiers, output N reads identifier N and no other.
TEST_CASE("MaterialBuild::ExternalCodeExpression::Several identifiers are read one per output", "[MaterialBuild][Translation][ExternalCode]")
{
	FDefaultTranslatorsGuard DefaultTranslators;
	REQUIRE(MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("DeltaTime")));
	REQUIRE(MaterialExternalCodeRegistry::Get().FindExternalCode(TEXT("EyeAdaptation")));

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestExternalCodeExpression* Expression = AddExternalCode(*Material, { TEXT("DeltaTime"), TEXT("EyeAdaptation") });
	Expression->Outputs.Add(FExpressionOutput(TEXT("Second")));
	Material->GetEditorOnlyData()->Roughness.Connect(0, Expression);
	Material->GetEditorOnlyData()->Metallic.Connect(1, Expression);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	const FString Metallic = Translation.GetPixelInput(TEXT("Metallic"));
	INFO(Roughness << TEXT(" | ") << Metallic);
	CHECK(Roughness.Contains(TEXT("View.DeltaTime")));
	CHECK(!Roughness.Contains(TEXT("EyeAdaptationLookup")));
	CHECK(Metallic.Contains(TEXT("EyeAdaptationLookup")));
	CHECK(!Metallic.Contains(TEXT("View.DeltaTime")));
}

// An expression whose identifiers and outputs disagree would read past one of them, so it fails to translate instead.
TEST_CASE("MaterialBuild::ExternalCodeExpression::Identifiers that do not match the outputs are an error", "[MaterialBuild][Translation][ExternalCode]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialBuildTestExternalCodeExpression* Expression = AddExternalCode(*Material, { TEXT("DeltaTime"), TEXT("EyeAdaptation") });
	Material->GetEditorOnlyData()->Roughness.Connect(0, Expression);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.HasError(TEXT("does not match the number of expression outputs")));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
