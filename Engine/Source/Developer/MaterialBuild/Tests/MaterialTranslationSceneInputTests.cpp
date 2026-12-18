// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCachedData.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionDecalColor.h"
#include "Materials/MaterialExpressionDecalDerivative.h"
#include "Materials/MaterialExpressionDecalLifetimeOpacity.h"
#include "Materials/MaterialExpressionDecalMipmapLevel.h"
#include "Materials/MaterialExpressionDepthFade.h"
#include "Materials/MaterialExpressionParticleSubUVProperties.h"
#include "Materials/MaterialExpressionSceneColor.h"
#include "Materials/MaterialExpressionSceneDepth.h"
#include "Materials/MaterialExpressionSceneDepthWithoutWater.h"
#include "Materials/MaterialExpressionSceneTexture.h"
#include "Materials/MaterialExpressionSphericalParticleOpacity.h"
#include "Materials/MaterialExpressionUserSceneTexture.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{
// The shader template already contains helper definitions and calls. Only count what the graph adds.
static void CheckSceneEmission(const UMaterial& Material, const FTranslation& Result, const TCHAR* Expected)
{
	const TStrongObjectPtr<UMaterial> Empty = NewMaterial();
	Empty->MaterialDomain = Material.MaterialDomain;
	Empty->BlendMode = Material.BlendMode;
	const FTranslation Baseline = Translate(*Empty);
	INFO(Baseline.AllErrors());
	REQUIRE(Baseline.bSucceeded);
	const auto Count = [Expected](const FString& Source)
	{
		int32 Matches = 0;
		for (int32 Pos = Source.Find(Expected, ESearchCase::CaseSensitive); Pos != INDEX_NONE; Pos = Source.Find(Expected, ESearchCase::CaseSensitive, ESearchDir::FromStart, Pos + 1))
		{
			++Matches;
		}
		return Matches;
	};
	INFO(Expected);
	CHECK(Count(Result.MaterialSource) > Count(Baseline.MaterialSource));
}


TEST_CASE("MaterialBuild::SceneInputs::Saved paths and editor presentation", "[MaterialBuild][SceneInputs]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	auto CheckNode = [](UMaterialExpression* Node, const TCHAR* ClassName, const TCHAR* Caption)
	{
		INFO(ClassName);
		CHECK(Node->GetClass()->GetPathName() == FString(TEXT("/Script/Engine.MaterialExpression")) + ClassName);
		TArray<FString> Captions;
		Node->GetCaption(Captions);
		REQUIRE(Captions.Num() == 1);
		CHECK(Captions[0] == Caption);
	};
	CHECK(StaticEnum<EMaterialSceneAttributeInputMode::Type>()->GetPathName() == TEXT("/Script/Engine.EMaterialSceneAttributeInputMode"));
	auto* Color = AddExpression<UMaterialExpressionSceneColor>(*Material);
	auto* Depth = AddExpression<UMaterialExpressionSceneDepth>(*Material);
	auto* Water = AddExpression<UMaterialExpressionSceneDepthWithoutWater>(*Material);
	auto* Fade = AddExpression<UMaterialExpressionDepthFade>(*Material);
	auto* Texture = AddExpression<UMaterialExpressionSceneTexture>(*Material);
	auto* User = AddExpression<UMaterialExpressionUserSceneTexture>(*Material);
	User->UserSceneTexture = TEXT("SavedLayer");
	CheckNode(Color, TEXT("SceneColor"), TEXT("Scene Color"));
	CheckNode(Depth, TEXT("SceneDepth"), TEXT("Scene Depth"));
	CheckNode(Water, TEXT("SceneDepthWithoutWater"), TEXT("Scene Depth Without Water"));
	CheckNode(Fade, TEXT("DepthFade"), TEXT("Depth Fade"));
	UMaterialExpression* FadeNode = Fade;
	CHECK(FadeNode->GetInputName(0) == TEXT("Opacity"));
	CHECK(Water->FallbackDepth == 1000000.0f);
	Texture->SceneTextureId = PPI_SceneDepth;
	const FString TextureCaption = TEXT("SceneTexture:") + StaticEnum<ESceneTextureId>()->GetDisplayNameTextByValue(PPI_SceneDepth).ToString();
	CheckNode(Texture, TEXT("SceneTexture"), *TextureCaption);
	CheckNode(User, TEXT("UserSceneTexture"), TEXT("UserSceneTexture:SavedLayer"));
	for (UMaterialExpression* Node : { static_cast<UMaterialExpression*>(Texture), static_cast<UMaterialExpression*>(User) })
	{
		REQUIRE(Node->Outputs.Num() == 3);
		CHECK(Node->Outputs[0].OutputName == TEXT("Color"));
		CHECK(Node->Outputs[1].OutputName == TEXT("Size"));
		CHECK(Node->Outputs[2].OutputName == TEXT("InvSize"));
	}
	auto CheckMode = [](auto* Node)
	{
		UMaterialExpression* Base = Node;
		Node->InputMode = EMaterialSceneAttributeInputMode::Coordinates;
		CHECK(Base->GetInputName(0) == TEXT("Coordinates"));
		Node->InputMode = EMaterialSceneAttributeInputMode::OffsetFraction;
		CHECK(Base->GetInputName(0) == TEXT("OffsetFraction"));
		CHECK(Base->GetInputName(1).IsNone());
	};
	CheckMode(Color);
	CheckMode(Depth);
	CheckMode(Water);
	Material->UpdateCachedExpressionData();
	const FMaterialCachedExpressionData& Cached = Material->GetCachedExpressionData();
	CHECK(Cached.bHasSceneColor);
	REQUIRE(Cached.EditorOnlyData);
	CHECK(Cached.EditorOnlyData->UserSceneTextureInputs.Contains(FName(TEXT("SavedLayer"))));
	auto* Decal = AddExpression<UMaterialExpressionDecalColor>(*Material);
	CheckNode(Decal, TEXT("DecalColor"), TEXT("Decal Color"));
	REQUIRE(Decal->Outputs.Num() == 6);
	CHECK(Decal->Outputs[4].MaskA);
	CHECK_FALSE(Decal->Outputs[4].MaskR);
	CHECK(Decal->Outputs[5].MaskR);
	CHECK(Decal->Outputs[5].MaskA);
	CheckNode(AddExpression<UMaterialExpressionDecalDerivative>(*Material), TEXT("DecalDerivative"), TEXT("Decal Derivative"));
	CheckNode(AddExpression<UMaterialExpressionDecalLifetimeOpacity>(*Material), TEXT("DecalLifetimeOpacity"), TEXT("Decal Lifetime Opacity"));
	auto* Mip = AddExpression<UMaterialExpressionDecalMipmapLevel>(*Material);
	CheckNode(Mip, TEXT("DecalMipmapLevel"), TEXT("Decal Mipmap Level"));
	CHECK(Mip->ConstWidth == 256.0f);
	CHECK(Mip->ConstHeight == 256.0f);
	CheckNode(AddExpression<UMaterialExpressionSphericalParticleOpacity>(*Material), TEXT("SphericalParticleOpacity"), TEXT("Spherical Particle Opacity"));
	UMaterialExpression* SubUV = AddExpression<UMaterialExpressionParticleSubUVProperties>(*Material);
	CheckNode(SubUV, TEXT("ParticleSubUVProperties"), TEXT("Particle SubUV Properties"));
	TArray<FString> ToolTip;
	SubUV->GetExpressionToolTip(ToolTip);
	CHECK(FString::Join(ToolTip, TEXT(" ")).Contains(TEXT("particle UV frame animation")));
	REQUIRE(SubUV->Outputs.Num() == 3);
	CHECK(SubUV->Outputs[2].OutputName == TEXT("Blend"));
}

TEST_CASE("MaterialBuild::SceneInputs::Scene and particle sampling", "[MaterialBuild][SceneInputs]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->BlendMode = BLEND_Translucent;
	const TCHAR* Expected = nullptr;
	SECTION("Scene Color with offset")
	{
		auto* Node = AddExpression<UMaterialExpressionSceneColor>(*Material);
		Node->InputMode = EMaterialSceneAttributeInputMode::OffsetFraction;
		Node->ConstInput = FVector2D(0.125, 0.25);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Node);
		Expected = TEXT("DecodeSceneColorAndAlpharForMaterialNode(");
	}
	SECTION("Scene Depth with coordinates")
	{
		auto* Node = AddExpression<UMaterialExpressionSceneDepth>(*Material);
		Node->InputMode = EMaterialSceneAttributeInputMode::Coordinates;
		Node->Input.Connect(0, AddExpression<UMaterialExpressionConstant2Vector>(*Material));
		Material->GetEditorOnlyData()->Opacity.Connect(0, Node);
		Expected = TEXT("CalcSceneDepth(");
	}
	SECTION("Depth without water")
	{
		Material->MaterialDomain = MD_PostProcess;
		Material->BlendMode = BLEND_Opaque;
		auto* Node = AddExpression<UMaterialExpressionSceneDepthWithoutWater>(*Material);
		Node->FallbackDepth = 5678.0f;
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Node);
		Expected = TEXT("MaterialExpressionSceneDepthWithoutWater(");
	}
	SECTION("Depth fade")
	{
		Material->GetEditorOnlyData()->Opacity.Connect(0, AddExpression<UMaterialExpressionDepthFade>(*Material));
		Expected = TEXT("CalcSceneDepth(ScreenAlignedPosition(GetScreenPosition(Parameters)))");
	}
	SECTION("Spherical particle opacity")
	{
		Material->GetEditorOnlyData()->Opacity.Connect(0, AddExpression<UMaterialExpressionSphericalParticleOpacity>(*Material));
		Expected = TEXT("GetSphericalParticleOpacity(Parameters,");
	}
	SECTION("Particle SubUV blend")
	{
		Material->GetEditorOnlyData()->Opacity.Connect(2, AddExpression<UMaterialExpressionParticleSubUVProperties>(*Material));
		Expected = TEXT("Parameters.Particle.SubUVLerp");
	}
	const FTranslation Result = Translate(*Material);
	INFO(Result.AllErrors());
	REQUIRE(Result.bSucceeded);
	CheckSceneEmission(*Material, Result, Expected);
}

TEST_CASE("MaterialBuild::SceneInputs::Scene texture and named input", "[MaterialBuild][SceneInputs]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->MaterialDomain = MD_PostProcess;
	auto* Texture = AddExpression<UMaterialExpressionSceneTexture>(*Material);
	Texture->SceneTextureId = PPI_PostProcessInput0;
	auto* User = AddExpression<UMaterialExpressionUserSceneTexture>(*Material);
	User->UserSceneTexture = TEXT("BloomInput");
	User->bFiltered = true;
	User->bClamped = true;
	SECTION("Filtered named lookup")
	{
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, User);
		const FTranslation Result = Translate(*Material);
		INFO(Result.AllErrors());
		REQUIRE(Result.bSucceeded);
		CheckSceneEmission(*Material, Result, TEXT("ClampSceneTextureUV(GetDefaultSceneTextureUV("));
	}
	SECTION("Texture lookup")
	{
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Texture);
		const FTranslation Result = Translate(*Material);
		INFO(Result.AllErrors());
		REQUIRE(Result.bSucceeded);
		CheckSceneEmission(*Material, Result, TEXT("GetDefaultSceneTextureUV(Parameters,"));
	}
	SECTION("Texture dimensions")
	{
		User->Coordinates.Connect(1, Texture);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, User);
		const FTranslation Result = Translate(*Material);
		INFO(Result.AllErrors());
		REQUIRE(Result.bSucceeded);
		CheckSceneEmission(*Material, Result, TEXT("GetSceneTextureViewSize("));
	}
}

TEST_CASE("MaterialBuild::SceneInputs::Decal channels and derivatives", "[MaterialBuild][SceneInputs]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->MaterialDomain = MD_DeferredDecal;
	Material->BlendMode = BLEND_Translucent;
	auto* Data = Material->GetEditorOnlyData();
	const TCHAR* Expected = nullptr;
	SECTION("Derivatives")
	{
		auto* Derivative = AddExpression<UMaterialExpressionDecalDerivative>(*Material);
		auto* Mip = AddExpression<UMaterialExpressionDecalMipmapLevel>(*Material);
		Mip->TextureSize.Connect(0, Derivative);
		Data->Roughness.Connect(0, Mip);
		Expected = TEXT("ComputeDecalDDX(Parameters)");
	}
	SECTION("Mip level")
	{
		Data->Roughness.Connect(0, AddExpression<UMaterialExpressionDecalMipmapLevel>(*Material));
		Expected = TEXT("ComputeDecalMipmapLevel(");
	}
	SECTION("Color")
	{
		Data->BaseColor.Connect(0, AddExpression<UMaterialExpressionDecalColor>(*Material));
		Expected = TEXT("DecalColor()");
	}
	SECTION("Lifetime opacity")
	{
		Data->Opacity.Connect(0, AddExpression<UMaterialExpressionDecalLifetimeOpacity>(*Material));
		Expected = TEXT("DecalLifetimeOpacity()");
	}
	const FTranslation Result = Translate(*Material);
	INFO(Result.AllErrors());
	REQUIRE(Result.bSucceeded);
	CheckSceneEmission(*Material, Result, Expected);
}

TEST_CASE("MaterialBuild::SceneInputs::Reject decal-only expressions on surfaces", "[MaterialBuild][SceneInputs]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	SECTION("Derivatives")
	{
		Material->GetEditorOnlyData()->Roughness.Connect(0, AddExpression<UMaterialExpressionDecalDerivative>(*Material));
	}
	SECTION("Mip level")
	{
		Material->GetEditorOnlyData()->Roughness.Connect(0, AddExpression<UMaterialExpressionDecalMipmapLevel>(*Material));
	}
	const FTranslation Result = Translate(*Material);
	CHECK_FALSE(Result.bSucceeded);
	CHECK(Result.HasError(TEXT("MD_Surface")));
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
