// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Engine.h"
#include "Engine/TextureCube.h"
#include "Engine/VolumeTexture.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionTextureSampleParameterCube.h"
#include "Materials/MaterialExpressionTextureSampleParameterVolume.h"
#include "Materials/Translation/MaterialUniforms.h"
#include "UObject/StrongObjectPtr.h"

// A texture parameter sampled twice is one entry of the uniform table, named after the parameter.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationTextureParameterDedupeTest,
	"System.Engine.Materials.Translation.Texture.ParameterSampledTwice",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationTextureParameterDedupeTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	UTEST_TRUE(TEXT("The engine default texture exists"), GEngine->DefaultTexture != nullptr);
	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

	UMaterialExpressionTextureSampleParameter2D* Samples[2] = {};
	for (UMaterialExpressionTextureSampleParameter2D*& Sample : Samples)
	{
		Sample = AddExpression<UMaterialExpressionTextureSampleParameter2D>(*Material);
		Sample->ParameterName = TEXT("Albedo");
		Sample->Texture = GEngine->DefaultTexture;
		Sample->AutoSetSampleType();
	}

	UMaterialExpressionAdd* Sum = AddExpression<UMaterialExpressionAdd>(*Material);
	Sum->A.Connect(0, Samples[0]);
	Sum->B.Connect(0, Samples[1]);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Sum);
	Material->UpdateCachedExpressionData();

	FTranslation Translation;
	UTEST_TRUE(TEXT("The material translates"), Translation.TranslateOrError(*this, *Material));

	const auto& Entries = Translation.CompilationOutput.UniformTable.TextureParameters[(uint32)EMaterialTextureParameterType::Standard2D];
	UTEST_EQUAL(TEXT("Two samples of one parameter are one table entry"), Entries.Num(), 1);
	UTEST_EQUAL(TEXT("The entry is named after the parameter"), Entries[0].ParameterInfo.GetName(), FName(TEXT("Albedo")));
	return true;
}

// Each texture parameter class registers under its own entry type of the table, which selects the sampler the shader uses.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationTextureParameterTypesTest,
	"System.Engine.Materials.Translation.Texture.ParameterTypes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationTextureParameterTypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	UTextureCube* Cube = LoadObject<UTextureCube>(nullptr, TEXT("/Engine/EngineResources/DefaultTextureCube.DefaultTextureCube"));
	UTEST_NOT_NULL(TEXT("The engine cube texture loads"), Cube);
	UVolumeTexture* Volume = LoadObject<UVolumeTexture>(nullptr, TEXT("/Engine/EngineResources/DefaultVolumeTexture.DefaultVolumeTexture"));
	UTEST_NOT_NULL(TEXT("The engine volume texture loads"), Volume);

	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

	UMaterialExpressionTextureSampleParameterCube* CubeSample = AddExpression<UMaterialExpressionTextureSampleParameterCube>(*Material);
	CubeSample->ParameterName = TEXT("Sky");
	CubeSample->Texture = Cube;
	CubeSample->AutoSetSampleType();
	CubeSample->Coordinates.Connect(0, AddExpression<UMaterialExpressionConstant3Vector>(*Material));

	UMaterialExpressionTextureSampleParameterVolume* VolumeSample = AddExpression<UMaterialExpressionTextureSampleParameterVolume>(*Material);
	VolumeSample->ParameterName = TEXT("Density");
	VolumeSample->Texture = Volume;
	VolumeSample->AutoSetSampleType();
	VolumeSample->Coordinates.Connect(0, AddExpression<UMaterialExpressionConstant3Vector>(*Material));

	UMaterialExpressionAdd* Sum = AddExpression<UMaterialExpressionAdd>(*Material);
	Sum->A.Connect(0, CubeSample);
	Sum->B.Connect(0, VolumeSample);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Sum);
	Material->UpdateCachedExpressionData();

	FTranslation Translation;
	UTEST_TRUE(TEXT("The material translates"), Translation.TranslateOrError(*this, *Material));

	const FMaterialUniformTable& Table = Translation.CompilationOutput.UniformTable;
	const auto& Cubes = Table.TextureParameters[(uint32)EMaterialTextureParameterType::Cube];
	UTEST_EQUAL(TEXT("One cube entry"), Cubes.Num(), 1);
	UTEST_EQUAL(TEXT("The cube entry is the cube parameter"), Cubes[0].ParameterInfo.GetName(), FName(TEXT("Sky")));

	const auto& Volumes = Table.TextureParameters[(uint32)EMaterialTextureParameterType::Volume];
	UTEST_EQUAL(TEXT("One volume entry"), Volumes.Num(), 1);
	UTEST_EQUAL(TEXT("The volume entry is the volume parameter"), Volumes[0].ParameterInfo.GetName(), FName(TEXT("Density")));

	UTEST_EQUAL(TEXT("Neither is a 2D entry"), Table.TextureParameters[(uint32)EMaterialTextureParameterType::Standard2D].Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
