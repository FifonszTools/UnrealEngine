// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The position and camera expressions that moved from Engine to MaterialBuild, which a cooker without Engine loads and translates.
// Each case translates a material with the new translator and reads the value the expression emits.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialCachedData.h"
#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionActorPositionWS.h"
#include "Materials/MaterialExpressionCameraPositionWS.h"
#include "Materials/MaterialExpressionDeterminantSign.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionObjectPositionWS.h"
#include "Materials/MaterialExpressionPixelDepth.h"
#include "Materials/MaterialExpressionPixelNormalWS.h"
#include "Materials/MaterialExpressionReflectionVectorWS.h"
#include "Materials/MaterialExpressionScreenPosition.h"
#include "Materials/MaterialExpressionTwoSidedSign.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// Translates a material whose roughness is the output of Expression, and returns the translation.
	FTranslation B3Translate(UMaterial& Material, UMaterialExpression* Expression, int32 OutputIndex = 0)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(OutputIndex, Expression);
		FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation;
	}

	FString B3Caption(UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT(" "));
	}

	FString B3ToolTip(UMaterialExpression* Expression)
	{
		TArray<FString> ToolTip;
		Expression->GetExpressionToolTip(ToolTip);
		return FString::Join(ToolTip, TEXT(" "));
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::Batch3Expressions::The classes keep their Engine paths", "[MaterialBuild][Batch3Expressions]")
{
	CHECK(UMaterialExpressionCameraPositionWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCameraPositionWS"));
	CHECK(UMaterialExpressionWorldPosition::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionWorldPosition"));
	CHECK(UMaterialExpressionLocalPosition::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLocalPosition"));
	CHECK(UMaterialExpressionActorPositionWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionActorPositionWS"));
	CHECK(UMaterialExpressionObjectPositionWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionObjectPositionWS"));
	CHECK(UMaterialExpressionScreenPosition::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionScreenPosition"));
	CHECK(UMaterialExpressionPixelDepth::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPixelDepth"));
	CHECK(UMaterialExpressionReflectionVectorWS::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionReflectionVectorWS"));
	CHECK(UMaterialExpressionTwoSidedSign::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionTwoSidedSign"));
	CHECK(UMaterialExpressionDeterminantSign::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDeterminantSign"));
}

TEST_CASE("MaterialBuild::Batch3Expressions::The editor captions", "[MaterialBuild][Batch3Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(B3Caption(AddExpression<UMaterialExpressionCameraPositionWS>(*Material)) == TEXT("Camera Position"));
	CHECK(B3Caption(AddExpression<UMaterialExpressionScreenPosition>(*Material)) == TEXT("ScreenPosition"));
	CHECK(B3Caption(AddExpression<UMaterialExpressionPixelDepth>(*Material)) == TEXT("PixelDepth"));
	CHECK(B3Caption(AddExpression<UMaterialExpressionReflectionVectorWS>(*Material)) == TEXT("Reflection Vector"));
	CHECK(B3Caption(AddExpression<UMaterialExpressionTwoSidedSign>(*Material)) == TEXT("TwoSidedSign"));
	CHECK(B3Caption(AddExpression<UMaterialExpressionDeterminantSign>(*Material)) == TEXT("DeterminantSign"));

	// The world position names its offsets.
	UMaterialExpressionWorldPosition* World = AddExpression<UMaterialExpressionWorldPosition>(*Material);
	CHECK(B3Caption(World) == TEXT("Absolute World Position"));
	World->WorldPositionShaderOffset = WPT_ExcludeAllShaderOffsets;
	CHECK(B3Caption(World) == TEXT("Absolute World Position (Excluding Material Offsets)"));
	World->WorldPositionShaderOffset = WPT_CameraRelative;
	CHECK(B3Caption(World) == TEXT("Camera Relative World Position"));
	World->WorldPositionShaderOffset = WPT_CameraRelativeNoOffsets;
	CHECK(B3Caption(World) == TEXT("Camera Relative World Position (Excluding Material Offsets)"));

	// The local position names its origin and offsets.
	UMaterialExpressionLocalPosition* Local = AddExpression<UMaterialExpressionLocalPosition>(*Material);
	CHECK(B3Caption(Local) == TEXT("Local Position"));
	Local->IncludedOffsets = EPositionIncludedOffsets::ExcludeOffsets;
	CHECK(B3Caption(Local) == TEXT("Local Position (Excluding Material Offsets)"));
	Local->LocalOrigin = ELocalPositionOrigin::Primitive;
	CHECK(B3Caption(Local) == TEXT("Component Local Position (Excluding Material Offsets)"));
	Local->IncludedOffsets = EPositionIncludedOffsets::IncludeOffsets;
	CHECK(B3Caption(Local) == TEXT("Component Local Position"));
	Local->LocalOrigin = ELocalPositionOrigin::InstancePreSkinning;
	CHECK(B3Caption(Local) == TEXT("Pre-Skinned Local Position"));

	// The actor and object positions name their origin, and the object position names a light in a light function.
	UMaterialExpressionActorPositionWS* Actor = AddExpression<UMaterialExpressionActorPositionWS>(*Material);
	Actor->OriginType = EPositionOrigin::Absolute;
	CHECK(B3Caption(Actor) == TEXT("Actor Position (Absolute)"));
	Actor->OriginType = EPositionOrigin::CameraRelative;
	CHECK(B3Caption(Actor) == TEXT("Actor Position (Camera Relative)"));
	UMaterialExpressionObjectPositionWS* Object = AddExpression<UMaterialExpressionObjectPositionWS>(*Material);
	Object->OriginType = EPositionOrigin::Absolute;
	CHECK(B3Caption(Object) == TEXT("Object Position  (Absolute)"));
	Object->OriginType = EPositionOrigin::CameraRelative;
	CHECK(B3Caption(Object) == TEXT("Object Position  (Camera Relative)"));
	Material->MaterialDomain = MD_LightFunction;
	CHECK(B3Caption(Object) == TEXT("Light Position  (Camera Relative)"));
}

TEST_CASE("MaterialBuild::Batch3Expressions::The tool tips and keywords", "[MaterialBuild][Batch3Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionDeterminantSign* Determinant = AddExpression<UMaterialExpressionDeterminantSign>(*Material);
	// The tool tips wrap at 40 characters, so the checks name single words.
	CHECK(B3ToolTip(Determinant).Contains(TEXT("mirrored")));
	CHECK(Determinant->GetCreationDescription().ToString().Contains(TEXT("negatively scaled on an odd number of axes")));

	UMaterialExpressionLocalPosition* Local = AddExpression<UMaterialExpressionLocalPosition>(*Material);
	CHECK(B3ToolTip(Local).Contains(TEXT("mesh")));

	// The object position tool tip depends on the domain of the material.
	UMaterialExpressionObjectPositionWS* Object = AddExpression<UMaterialExpressionObjectPositionWS>(*Material);
	CHECK(B3ToolTip(Object).Contains(TEXT("mesh")));
	CHECK_FALSE(B3ToolTip(Object).Contains(TEXT("Atlas")));
	Material->MaterialDomain = MD_LightFunction;
	CHECK(B3ToolTip(Object).Contains(TEXT("Atlas")));
	Material->MaterialDomain = MD_PostProcess;
	CHECK(B3ToolTip(Object).Contains(TEXT("PostProcess")));
}

TEST_CASE("MaterialBuild::Batch3Expressions::The outputs", "[MaterialBuild][Batch3Expressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();

	// The positions expose the vector, its xy and its z.
	UMaterialExpressionWorldPosition* World = AddExpression<UMaterialExpressionWorldPosition>(*Material);
	REQUIRE(World->Outputs.Num() == 3);
	CHECK(World->Outputs[0].OutputName == FName(TEXT("XYZ")));
	CHECK(World->Outputs[1].OutputName == FName(TEXT("XY")));
	CHECK(World->Outputs[2].OutputName == FName(TEXT("Z")));
	CHECK(World->bShowOutputNameOnPin);
	CHECK(World->WorldPositionShaderOffset == WPT_Default);
	UMaterialExpressionLocalPosition* Local = AddExpression<UMaterialExpressionLocalPosition>(*Material);
	REQUIRE(Local->Outputs.Num() == 3);
	CHECK(Local->Outputs[2].OutputName == FName(TEXT("Z")));
	CHECK(Local->bShowOutputNameOnPin);

	UMaterialExpressionScreenPosition* Screen = AddExpression<UMaterialExpressionScreenPosition>(*Material);
	REQUIRE(Screen->Outputs.Num() == 2);
	CHECK(Screen->Outputs[0].OutputName == FName(TEXT("ViewportUV")));
	CHECK(Screen->Outputs[1].OutputName == FName(TEXT("PixelPosition")));
	CHECK(Screen->bShowOutputNameOnPin);

	UMaterialExpressionPixelDepth* Depth = AddExpression<UMaterialExpressionPixelDepth>(*Material);
	REQUIRE(Depth->Outputs.Num() == 1);
}

// The world and actor positions tell the cached data of the material that it reads the world position.
TEST_CASE("MaterialBuild::Batch3Expressions::The world position reaches the cached data", "[MaterialBuild][Batch3Expressions]")
{
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		AddExpression<UMaterialExpressionCameraPositionWS>(*Material);
		Material->UpdateCachedExpressionData();
		CHECK_FALSE(Material->GetCachedExpressionData().bHasWorldPosition);
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		AddExpression<UMaterialExpressionWorldPosition>(*Material);
		Material->UpdateCachedExpressionData();
		CHECK(Material->GetCachedExpressionData().bHasWorldPosition);
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		AddExpression<UMaterialExpressionActorPositionWS>(*Material);
		Material->UpdateCachedExpressionData();
		CHECK(Material->GetCachedExpressionData().bHasWorldPosition);
	}
}

TEST_CASE("MaterialBuild::Batch3Expressions::The translation reads each position", "[MaterialBuild][Batch3Expressions]")
{
	// The camera position is the world camera origin.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionCameraPositionWS>(*Material));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("WSDemote(WSGetX(GetWorldCameraOrigin(Parameters)))"));
	}

	// The world position reads the absolute position, and its xy and z outputs read the same value.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionWorldPosition>(*Material), 1);
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetWorldPosition(Parameters);")));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")).StartsWith(TEXT("WSDemote(WSGetX(_")));
	}

	// The local position of the primitive without offsets, output z.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLocalPosition* Local = AddExpression<UMaterialExpressionLocalPosition>(*Material);
		Local->IncludedOffsets = EPositionIncludedOffsets::ExcludeOffsets;
		Local->LocalOrigin = ELocalPositionOrigin::Primitive;
		const FTranslation Translation = B3Translate(*Material, Local, 2);
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("GetPositionPrimitiveSpace_NoMaterialOffsets(Parameters).z"));
	}

	// The actor position relative to the camera, and the object position in absolute world space.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionActorPositionWS* Actor = AddExpression<UMaterialExpressionActorPositionWS>(*Material);
		Actor->OriginType = EPositionOrigin::CameraRelative;
		const FTranslation Translation = B3Translate(*Material, Actor);
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetActorTranslatedWorldPosition(Parameters);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionObjectPositionWS* Object = AddExpression<UMaterialExpressionObjectPositionWS>(*Material);
		Object->OriginType = EPositionOrigin::Absolute;
		const FTranslation Translation = B3Translate(*Material, Object);
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetObjectWorldPosition(Parameters);")));
	}

	// The screen position outputs the viewport UV and the pixel position, and the pixel depth the depth.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionScreenPosition>(*Material), 0);
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetViewportUV(Parameters);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionScreenPosition>(*Material), 1);
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetPixelPosition(Parameters);")));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionPixelDepth>(*Material));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("GetPixelDepth(Parameters)"));
	}

	// The reflection vector is the builtin unless a normal is connected, then it reflects the camera vector about the normal.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionReflectionVectorWS>(*Material));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("Parameters.ReflectionVector.x"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionReflectionVectorWS* Reflection = AddExpression<UMaterialExpressionReflectionVectorWS>(*Material);
		Reflection->CustomWorldNormal.Connect(0, AddExpression<UMaterialExpressionPixelNormalWS>(*Material));
		Reflection->bNormalizeCustomWorldNormal = true;
		const FTranslation Translation = B3Translate(*Material, Reflection);
		CHECK(Translation.MaterialSource.Contains(TEXT("* 2.0000000f);")));
		CHECK(Translation.MaterialSource.Contains(TEXT("- Parameters.CameraVector);")));
		CHECK_FALSE(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("Parameters.ReflectionVector.x"));
	}

	// The two sided sign and the determinant sign read their builtins.
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionTwoSidedSign>(*Material));
		CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("Parameters.TwoSidedSign"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		const FTranslation Translation = B3Translate(*Material, AddExpression<UMaterialExpressionDeterminantSign>(*Material));
		CHECK(Translation.MaterialSource.Contains(TEXT("= GetPrimitive_DeterminantSign_FromFlags(GetPrimitiveData(Parameters).Flags);")));
	}
}

}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
