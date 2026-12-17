// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "MaterialDomain.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionClearCoatNormalCustomOutput.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Materials/MaterialInterfaceBuildData.h"
#include "Misc/App.h"
#include "RHIGlobals.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * The FMaterial and FMaterialInterfaceBuildData bodies that need Engine's legacy HLSL translator: the expression source dump, the preshader
 * stats, the translate validation flags, the property, custom output and translation analysis, and the texture reference lookup. Each runs on a
 * material that samples a texture into BaseColor and scales a scalar parameter into EmissiveColor, once with the legacy translator
 * and once with the new one. An instance of that material compiles its parent's graph. The editor helpers test covers the
 * parentless instance, the parameter group sort priorities and the plane preview choice, which need no rendering.
 */
namespace MaterialLegacyCompileTests
{
	template <typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetEditorOnlyData()->ExpressionCollection.Expressions.Add(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	static TStrongObjectPtr<UMaterial> CreateMaterial(EMaterialTranslatorProfile InProfile, UTexture* InTexture)
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = InProfile;

		UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(*Material);
		Sample->Texture = InTexture;
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Sample);

		UMaterialExpressionScalarParameter* Scale = AddExpression<UMaterialExpressionScalarParameter>(*Material);
		Scale->ParameterName = TEXT("Scale");
		Scale->DefaultValue = 2.0f;
		UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		Color->Constant = FLinearColor(0.25f, 0.5f, 0.75f);
		UMaterialExpressionMultiply* Multiply = AddExpression<UMaterialExpressionMultiply>(*Material);
		Multiply->A.Connect(0, Color);
		Multiply->B.Connect(0, Scale);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Multiply);

		return Material;
	}

	static TStrongObjectPtr<UMaterialInstanceConstant> CreateInstance(UMaterialInterface* InParent)
	{
		TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		if (InParent)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(InParent);
		}
		return Instance;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLegacyCompileEngineBoundBodiesTest,
	"System.Engine.Materials.LegacyCompile.EngineBoundBodies",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialLegacyCompileEngineBoundBodiesTest::RunTest(const FString& Parameters)
{
	using namespace MaterialLegacyCompileTests;

	// The analysis and texture lookup read the material's rendering resource, which only a process that can render creates.
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process cannot render."));
		return true;
	}

	UTexture2D* Texture = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
	if (!TestNotNull(TEXT("The engine's default texture loads"), Texture))
	{
		return false;
	}

	const EMaterialTranslatorProfile Profiles[] = { EMaterialTranslatorProfile::Legacy, EMaterialTranslatorProfile::Compatibility };
	for (EMaterialTranslatorProfile Profile : Profiles)
	{
		const TCHAR* ProfileName = Profile == EMaterialTranslatorProfile::Legacy ? TEXT("legacy") : TEXT("new");
		TStrongObjectPtr<UMaterial> Material = CreateMaterial(Profile, Texture);
		Material->ForceRecompileForRendering();

		FMaterialResource* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform);
		if (!TestNotNull(*FString::Printf(TEXT("The %s translator's material has a resource"), ProfileName), Resource))
		{
			continue;
		}
		Resource->FinishCompilation();

		// The expression source is the generated Material.ush. Translating it runs the resource's compile state check and
		// UMaterial::CompileProperty for each property.
		FString Source;
		TestTrue(*FString::Printf(TEXT("The %s translator's material source translates"), ProfileName), Resource->GetMaterialExpressionSource(Source));
		TestFalse(*FString::Printf(TEXT("The %s translator's material source is not empty"), ProfileName), Source.IsEmpty());

		// The scalar parameter reaches the preshaders that fill the uniform buffer.
		FPreshaderStats Stats;
		Resource->GetPreshaderStats(Stats);
		TestTrue(*FString::Printf(TEXT("The %s translator's shader map has preshader outputs"), ProfileName), Stats.NumOutputs > 0);

		// A material is strict about runtime virtual textures until it relaxes the restriction.
		TestTrue(*FString::Printf(TEXT("The %s translator's material validates runtime virtual textures strictly"), ProfileName),
			EnumHasAnyFlags(Resource->GetMaterialTranslateValidationFlags(), EMaterialTranslateValidationFlags::Strict_RuntimeVirtualTexture));
		Material->bRelaxRuntimeVirtualTextureRestrictions = true;
		TestEqual(*FString::Printf(TEXT("The %s translator's relaxed material has no validation flags"), ProfileName),
			Resource->GetMaterialTranslateValidationFlags(), EMaterialTranslateValidationFlags::None);
		Material->bRelaxRuntimeVirtualTextureRestrictions = false;

		// Analysis of BaseColor sees the texture coordinate its sample reads; EmissiveColor reads none.
		FMaterialAnalysisResult BaseColorAnalysis;
		Material->GetPartial<FMaterialInterfaceBuildData>().AnalyzeMaterialPropertyEx(MP_BaseColor, BaseColorAnalysis);
		TestTrue(*FString::Printf(TEXT("The %s translator's BaseColor analysis uses a texture coordinate"), ProfileName), BaseColorAnalysis.TextureCoordinates.Contains(true));
		FMaterialAnalysisResult EmissiveAnalysis;
		Material->GetPartial<FMaterialInterfaceBuildData>().AnalyzeMaterialPropertyEx(MP_EmissiveColor, EmissiveAnalysis);
		TestFalse(*FString::Printf(TEXT("The %s translator's EmissiveColor analysis uses no texture coordinate"), ProfileName), EmissiveAnalysis.TextureCoordinates.Contains(true));

		// An instance compiles its parent's graph, so it sees the same texture coordinate.
		TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(Material.Get());
		FMaterialAnalysisResult InstanceAnalysis;
		Instance->GetPartial<FMaterialInterfaceBuildData>().AnalyzeMaterialPropertyEx(MP_BaseColor, InstanceAnalysis);
		TestTrue(*FString::Printf(TEXT("The %s translator's instance BaseColor analysis uses its parent's texture coordinate"), ProfileName), InstanceAnalysis.TextureCoordinates.Contains(true));

		FMaterialAnalysisResult TranslationAnalysis;
		Material->GetPartial<FMaterialInterfaceBuildData>().AnalyzeMaterialTranslationOutput(Resource, GMaxRHIShaderPlatform, false, TranslationAnalysis);
		TestTrue(*FString::Printf(TEXT("The %s translator's translation analysis succeeds"), ProfileName), TranslationAnalysis.bTranslationSuccess);
		TestTrue(*FString::Printf(TEXT("The %s translator's translation analysis counts a pixel texture sample"), ProfileName), TranslationAnalysis.EstimatedNumTextureSamplesPS > 0);

		// The texture is referenced through BaseColor only.
		TestTrue(*FString::Printf(TEXT("The %s translator's BaseColor references the texture"), ProfileName), Material->GetPartial<FMaterialInterfaceBuildData>().IsTextureReferencedByProperty(MP_BaseColor, Texture));
		TestFalse(*FString::Printf(TEXT("The %s translator's EmissiveColor does not reference the texture"), ProfileName), Material->GetPartial<FMaterialInterfaceBuildData>().IsTextureReferencedByProperty(MP_EmissiveColor, Texture));

		// Analysis of a custom output sees the texture coordinate of the sample that feeds it.
		UMaterialExpressionTextureSample* CustomSample = AddExpression<UMaterialExpressionTextureSample>(*Material);
		CustomSample->Texture = Texture;
		UMaterialExpressionClearCoatNormalCustomOutput* CustomOutput = AddExpression<UMaterialExpressionClearCoatNormalCustomOutput>(*Material);
		CustomOutput->Input.Connect(0, CustomSample);
		FMaterialAnalysisResult CustomOutputAnalysis;
		Material->GetPartial<FMaterialInterfaceBuildData>().AnalyzeMaterialCustomOutput(CustomOutput, 0, CustomOutputAnalysis);
		TestTrue(*FString::Printf(TEXT("The %s translator's custom output analysis uses a texture coordinate"), ProfileName), CustomOutputAnalysis.TextureCoordinates.Contains(true));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLegacyCompileEditorHelpersTest,
	"System.Engine.Materials.LegacyCompile.EditorHelpers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialLegacyCompileEditorHelpersTest::RunTest(const FString& Parameters)
{
	using namespace MaterialLegacyCompileTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial(EMaterialTranslatorProfile::Legacy, nullptr);
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(Material.Get());
	TStrongObjectPtr<UMaterialInstanceConstant> Orphan = CreateInstance(nullptr);

	// An instance without a parent has no graph to compile; the compiler is never reached.
	TestEqual(TEXT("An instance without a parent compiles no property"),
		Orphan->GetPartial<FMaterialInterfaceBuildData>().CompilePropertyEx(nullptr, FMaterialAttributeDefinitionMap::GetID(MP_BaseColor)), INDEX_NONE);

	// Group sort priorities live on the base material; an instance reads its base material's.
	Material->GetEditorOnlyData()->ParameterGroupData.Add(FParameterGroupData(TEXT("Surface"), 7));
	int32 Priority = 0;
	TestTrue(TEXT("The material finds its group's sort priority"), Material->GetPartial<FMaterialInterfaceBuildData>().GetGroupSortPriority(TEXT("Surface"), Priority));
	TestEqual(TEXT("The material's group sort priority"), Priority, 7);
	Priority = 0;
	TestTrue(TEXT("The instance finds its base material's group sort priority"), Instance->GetPartial<FMaterialInterfaceBuildData>().GetGroupSortPriority(TEXT("Surface"), Priority));
	TestEqual(TEXT("The instance's group sort priority"), Priority, 7);
	TestFalse(TEXT("The material has no priority for an unknown group"), Material->GetPartial<FMaterialInterfaceBuildData>().GetGroupSortPriority(TEXT("Missing"), Priority));

	// An instance previews on a plane only when asked to; a surface material does not, a UI material always does.
	TestFalse(TEXT("An instance does not force a plane preview by default"), Instance->GetPartial<FMaterialInterfaceBuildData>().ShouldForcePlanePreview());
	Instance->SetShouldForcePlanePreview(true);
	TestTrue(TEXT("An instance forces a plane preview when asked to"), Instance->GetPartial<FMaterialInterfaceBuildData>().ShouldForcePlanePreview());
	TestFalse(TEXT("A surface material does not force a plane preview"), Material->GetPartial<FMaterialInterfaceBuildData>().ShouldForcePlanePreview());
	Material->MaterialDomain = MD_UI;
	TestTrue(TEXT("A UI material forces a plane preview"), Material->GetPartial<FMaterialInterfaceBuildData>().ShouldForcePlanePreview());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
