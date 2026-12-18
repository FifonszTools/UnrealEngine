// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionDBufferTexture.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionOutlineLerp.h"
#include "Materials/MaterialExpressionPathTracingBufferTexture.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

TEST_CASE("MaterialBuild::SceneTextureExpressions::Serialized types keep their Engine paths", "[MaterialBuild][SceneTextureExpressions]")
{
	CHECK(UMaterialExpressionOutlineLerp::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionOutlineLerp"));
	CHECK(UMaterialExpressionDBufferTexture::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDBufferTexture"));
	CHECK(UMaterialExpressionPathTracingBufferTexture::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPathTracingBufferTexture"));
	CHECK(StaticEnum<EDBufferTextureId>()->GetPathName() == TEXT("/Script/Engine.EDBufferTextureId"));
	CHECK(StaticEnum<EPathTracingBufferTextureId>()->GetPathName() == TEXT("/Script/Engine.EPathTracingBufferTextureId"));
	CHECK(DBT_C == 2);
	CHECK(PTBT_Normal == 3);
}

TEST_CASE("MaterialBuild::SceneTextureExpressions::Buffer channels and sampling", "[MaterialBuild][SceneTextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpression* Expression = nullptr;
	const TCHAR* Lookup = nullptr;
	FString ExpectedCaption;
	SECTION("DBuffer")
	{
		auto* Buffer = AddExpression<UMaterialExpressionDBufferTexture>(*Material);
		Buffer->DBufferTextureId = DBT_C;
		Expression = Buffer;
		Lookup = TEXT("MaterialExpressionDBufferTextureLookup(Parameters,");
		ExpectedCaption = StaticEnum<EDBufferTextureId>()->GetDisplayNameTextByValue(DBT_C).ToString();
	}
	SECTION("Path tracing")
	{
		Material->MaterialDomain = MD_PostProcess;
		auto* Buffer = AddExpression<UMaterialExpressionPathTracingBufferTexture>(*Material);
		Buffer->PathTracingBufferTextureId = PTBT_Normal;
		Expression = Buffer;
		Lookup = TEXT("MaterialExpressionPathTracingBufferTextureLookup(Parameters,");
		ExpectedCaption = StaticEnum<EPathTracingBufferTextureId>()->GetDisplayNameTextByValue(PTBT_Normal).ToString();
	}
	REQUIRE(Expression);
	TArray<FString> Captions;
	Expression->GetCaption(Captions);
	REQUIRE(Captions.Num() == 1);
	CHECK(Captions[0] == ExpectedCaption);
	REQUIRE(Expression->Outputs.Num() == 3);
	CHECK(Expression->Outputs[0].MaskA);
	CHECK(Expression->Outputs[0].MaskR);
	CHECK_FALSE(Expression->Outputs[1].MaskA);
	CHECK(Expression->Outputs[1].MaskR);
	CHECK(Expression->Outputs[2].MaskA);
	CHECK_FALSE(Expression->Outputs[2].MaskR);
	Material->GetEditorOnlyData()->EmissiveColor.Connect(1, Expression);
	const FTranslation Result = Translate(*Material);
	INFO(Result.AllErrors());
	REQUIRE(Result.bSucceeded);
	CHECK(Result.MaterialSource.Contains(Lookup));
}

TEST_CASE("MaterialBuild::SceneTextureExpressions::DBuffer rejects post processing", "[MaterialBuild][SceneTextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->MaterialDomain = MD_PostProcess;
	Material->GetEditorOnlyData()->EmissiveColor.Connect(1, AddExpression<UMaterialExpressionDBufferTexture>(*Material));
	const FTranslation Result = Translate(*Material);
	CHECK_FALSE(Result.bSucceeded);
	CHECK(Result.HasError(TEXT("DBuffer scene textures are only available on opaque or masked surfaces.")));
}

TEST_CASE("MaterialBuild::SceneTextureExpressions::Outline editor presentation", "[MaterialBuild][SceneTextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpression* Expression = AddExpression<UMaterialExpressionOutlineLerp>(*Material);
	TArray<FString> Captions;
	Expression->GetCaption(Captions);
	REQUIRE(Captions.Num() == 1);
	CHECK(Captions[0] == TEXT("Outline Lerp"));
	TArray<FString> ToolTip;
	Expression->GetExpressionToolTip(ToolTip);
	CHECK(FString::Join(ToolTip, TEXT(" ")).Contains(TEXT("TSR")));
	CHECK(Expression->GetInputValueType(0) == MCT_Float3);
	for (int32 Index = 1; Index < 5; ++Index)
	{
		CHECK(Expression->GetInputValueType(Index) == MCT_Float1);
	}
	CHECK(Expression->GetOutputValueType(0) == MCT_Float3);
	for (int32 Index = 1; Index < 4; ++Index)
	{
		CHECK(Expression->GetOutputValueType(Index) == MCT_Float1);
	}
}

TEST_CASE("MaterialBuild::SceneTextureExpressions::Outline placement", "[MaterialBuild][SceneTextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	auto* Expression = AddExpression<UMaterialExpressionOutlineLerp>(*Material);
	FString Error;
	CHECK_FALSE(Expression->ValidatePlacement(Error));
	Material->MaterialDomain = MD_PostProcess;
	CHECK_FALSE(Expression->ValidatePlacement(Error));
	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Expression);
	CHECK(Expression->ValidatePlacement(Error));
	Material->bUseMaterialAttributes = true;
	CHECK_FALSE(Expression->ValidatePlacement(Error));
	auto* Attributes = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
	Material->GetEditorOnlyData()->MaterialAttributes.Connect(0, Attributes);
	Attributes->EmissiveColor.Connect(0, Expression);
	CHECK(Expression->ValidatePlacement(Error));
	AddExpression<UMaterialExpressionOutlineLerp>(*Material);
	CHECK_FALSE(Expression->ValidatePlacement(Error));
	CHECK(Error.Contains(TEXT("only one Outline Lerp")));
}

TEST_CASE("MaterialBuild::SceneTextureExpressions::Outline outputs and renderer uniforms", "[MaterialBuild][SceneTextureExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->MaterialDomain = MD_PostProcess;
	auto* Expression = AddExpression<UMaterialExpressionOutlineLerp>(*Material);
	auto* Scene = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Scene->Constant = FLinearColor(0.2f, 0.5f, 0.9f);
	auto* Mask = AddExpression<UMaterialExpressionConstant>(*Material);
	Mask->R = 0.25f;
	Expression->SceneColor.Connect(0, Scene);
	Expression->Outline.Connect(0, Mask);
	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Expression);
	const FTranslation Result = Translate(*Material);
	INFO(Result.AllErrors());
	REQUIRE(Result.bSucceeded);
	CHECK_FALSE(Result.GetPixelInput(TEXT("EmissiveColor")).IsEmpty());
	for (int32 Index = 0; Index < 4; ++Index)
	{
		CHECK(Result.MaterialSource.Contains(FString::Printf(TEXT("GetOutlineLerpOutput%d("), Index)));
	}
	const auto HasUniform = [&Result](EMaterialParameterType Type, const TCHAR* Name)
	{
		for (const FMaterialNumericParameterInfo& Parameter : Result.UniformTable.NumericParameters)
		{
			if (Parameter.ParameterType == Type && Parameter.ParameterInfo.Name == FName(Name))
			{
				return true;
			}
		}
		return false;
	};
	CHECK(HasUniform(EMaterialParameterType::Vector, TEXT("OutlineLerp.LuminanceFactors")));
	CHECK(HasUniform(EMaterialParameterType::Scalar, TEXT("OutlineLerp.DesaturationFraction")));
	CHECK(HasUniform(EMaterialParameterType::Scalar, TEXT("OutlineLerp.LineScaleMax")));
	CHECK(HasUniform(EMaterialParameterType::Scalar, TEXT("OutlineLerp.FocusFadeRadius")));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
