// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialCachedData.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialCachedDataAnalysis.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "Materials/MaterialExpressionOutlineLerp.h"
#include "Materials/MaterialExpressionPerInstanceRandom.h"
#include "Materials/MaterialExpressionUserSceneTexture.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"

// The analysis of a material's graph lets each expression's class add what it tells about the material through
// UMaterialExpression::AnalyzeCachedData. A subclass that overrides it keeps what its base class adds, and an expression
// whose class adds nothing only goes through the analysis every expression gets.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCachedDataAnalysisClassOverridesTest,
	"System.Engine.Materials.CachedDataAnalysis.ClassOverrides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialCachedDataAnalysisClassOverridesTest::RunTest(const FString& Parameters)
{
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	// The material never gets cached expression data. It is marked as garbage on every exit, so the next garbage
	// collection removes it instead of leaving it for later tests that go through every material.
	ON_SCOPE_EXIT
	{
		Material->MarkAsGarbage();
	};
	FMaterialExpressionCollection& Collection = Material->GetPartial<FMaterialBuildData>().GetExpressionCollection();

	// External code base class and its subclass's own flag
	UMaterialExpressionPerInstanceRandom* PerInstanceRandom = NewObject<UMaterialExpressionPerInstanceRandom>(Material, NAME_None, RF_Transient);
	Collection.AddExpression(PerInstanceRandom);

	UMaterialExpressionUserSceneTexture* UserSceneTexture = NewObject<UMaterialExpressionUserSceneTexture>(Material, NAME_None, RF_Transient);
	UserSceneTexture->UserSceneTexture = FName("CachedDataAnalysisInput");
	Collection.AddExpression(UserSceneTexture);

	UMaterialExpressionDynamicParameter* DynamicParameter = NewObject<UMaterialExpressionDynamicParameter>(Material, NAME_None, RF_Transient);
	DynamicParameter->ParamNames = { TEXT("First"), TEXT("Second") };
	Collection.AddExpression(DynamicParameter);

	Collection.AddExpression(NewObject<UMaterialExpressionWorldPosition>(Material, NAME_None, RF_Transient));

	// Adds parameters of its own through the analysis
	UMaterialExpressionOutlineLerp* OutlineLerp = NewObject<UMaterialExpressionOutlineLerp>(Material, NAME_None, RF_Transient);
	OutlineLerp->MaterialExpressionGuid = FGuid::NewGuid();
	Collection.AddExpression(OutlineLerp);

	// A class with no override
	Collection.AddExpression(NewObject<UMaterialExpressionAdd>(Material, NAME_None, RF_Transient));

	FMaterialCachedExpressionData Data;
	UE::MaterialBuild::AnalyzeMaterialGraphCachedExpressionData(Data, *Material, nullptr);

	UTEST_TRUE(TEXT("Per Instance Random sets its flag"), Data.bHasPerInstanceRandom);
	UTEST_TRUE(TEXT("Per Instance Random keeps its external code base's record of its class"), Data.EditorOnlyData->ReferencedExternalCodeExpressionClasses.Contains(UMaterialExpressionPerInstanceRandom::StaticClass()));
	UTEST_EQUAL(TEXT("Only the external code expression's class is recorded"), Data.EditorOnlyData->ReferencedExternalCodeExpressionClasses.Num(), 1);
	UTEST_TRUE(TEXT("User Scene Texture lists its input"), Data.EditorOnlyData->UserSceneTextureInputs.Contains(FName("CachedDataAnalysisInput")));
	UTEST_EQUAL(TEXT("Dynamic Parameter lists its names"), Data.DynamicParameterNames, TArray<FName>({ FName("First"), FName("Second") }));
	UTEST_TRUE(TEXT("World Position sets its flag"), Data.bHasWorldPosition);
	UTEST_FALSE(TEXT("No expression reads the scene color"), Data.bHasSceneColor);

	// The renderer reads these by their cooked names. Use literals so a change to a shared getter cannot mask a rename.
	const auto HasParameter = [&Data](EMaterialParameterType Type, const TCHAR* Name)
	{
		const FMemoryImageMaterialParameterInfo Info{ FMaterialParameterInfo(FName(Name)) };
		return Data.FindParameterIndex(Type, Info) != INDEX_NONE;
	};
	UTEST_TRUE(TEXT("Outline luminance"), HasParameter(EMaterialParameterType::Vector, TEXT("OutlineLerp.LuminanceFactors")));
	UTEST_TRUE(TEXT("Outline desaturation"), HasParameter(EMaterialParameterType::Scalar, TEXT("OutlineLerp.DesaturationFraction")));
	UTEST_TRUE(TEXT("Outline maximum line scale"), HasParameter(EMaterialParameterType::Scalar, TEXT("OutlineLerp.LineScaleMax")));
	UTEST_TRUE(TEXT("Outline focus fade"), HasParameter(EMaterialParameterType::Scalar, TEXT("OutlineLerp.FocusFadeRadius")));
	return true;
}

// The pedantic checks of a translation ask the material whether it is in a valid state, and a material whose cached
// expression data was never built has nothing to report. A material made with NewObject is one; translating every
// live material, as a quality level change does, reaches it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildEngineDataValidStateWithoutCachedDataTest,
	"System.Engine.Materials.BuildEngineData.ValidStateWithoutCachedData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialBuildEngineDataValidStateWithoutCachedDataTest::RunTest(const FString& Parameters)
{
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	ON_SCOPE_EXIT
	{
		Material->MarkAsGarbage();
	};

	UTEST_TRUE(TEXT("A new material has no cached expression data"), &Material->GetCachedExpressionData() == &FMaterialCachedExpressionData::EmptyData);
	// No compiler is passed: with nothing to report, the check must not use one.
	UTEST_TRUE(TEXT("A material without cached expression data is in a valid state"), Material->GetPartial<FMaterialBuildEngineData>().CheckInValidStateForCompilation(nullptr));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
