// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionDeltaTime.h"
#include "Materials/MaterialExpressionDepthOfFieldFunction.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionSphericalParticleOpacity.h"
#include "Misc/App.h"
#include "RHIGlobals.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace MaterialExternalCodeReferencesTests
{
	template <typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetEditorOnlyData()->ExpressionCollection.Expressions.Add(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	static UMaterialExpressionMultiply* AddProduct(UMaterial& InOutMaterial, UMaterialExpression* A, UMaterialExpression* B)
	{
		UMaterialExpressionMultiply* Product = AddExpression<UMaterialExpressionMultiply>(InOutMaterial);
		Product->A.Connect(0, A);
		Product->B.Connect(0, B);
		return Product;
	}

	/**
	 * Translates a translucent material with InProfile and returns its generated source, empty when it does not translate. With
	 * bInWithExternalCode, DeltaTime, the spherical particle opacity and the depth of field function feed its emissive color.
	 * The opacity reads the scene depth, which only translucent and post process materials may.
	 */
	static FString TranslateSource(EMaterialTranslatorProfile InProfile, bool bInWithExternalCode)
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = InProfile;
		Material->BlendMode = BLEND_Translucent;
		if (bInWithExternalCode)
		{
			UMaterialExpressionDeltaTime* DeltaTime = AddExpression<UMaterialExpressionDeltaTime>(*Material);
			UMaterialExpressionSphericalParticleOpacity* Opacity = AddExpression<UMaterialExpressionSphericalParticleOpacity>(*Material);
			UMaterialExpressionDepthOfFieldFunction* DepthOfField = AddExpression<UMaterialExpressionDepthOfFieldFunction>(*Material);
			Material->GetEditorOnlyData()->EmissiveColor.Connect(0, AddProduct(*Material, AddProduct(*Material, DeltaTime, Opacity), DepthOfField));
		}
		Material->ForceRecompileForRendering();

		FString Source;
		if (FMaterialResource* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform))
		{
			Resource->FinishCompilation();
			if (!Resource->GetMaterialExpressionSource(Source))
			{
				Source.Reset();
			}
		}
		return Source;
	}

	static int32 CountOccurrences(const FString& InSource, const TCHAR* InText)
	{
		int32 Count = 0;
		for (int32 Index = InSource.Find(InText, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = InSource.Find(InText, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMaterialExternalCodeReferencesTranslateTest,
	"System.Engine.Materials.ExternalCodeReferences.Translate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialExternalCodeReferencesTranslateTest::RunTest(const FString& Parameters)
{
	using namespace MaterialExternalCodeReferencesTests;

	// The translation reads the material's rendering resource, which only a process that can render creates.
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process cannot render."));
		return true;
	}

	// DeltaTime translates with the external code base class: its legacy translation and its build. The other two pass their inputs
	// to their declarations as arguments, one and two of them. The shader template may name the declarations' functions too, so
	// each must appear more often than in the same material without the expressions.
	const TCHAR* const Calls[] = { TEXT("View.DeltaTime"), TEXT("GetSphericalParticleOpacity(Parameters,"), TEXT("MaterialExpressionDepthOfFieldFunction(") };
	const EMaterialTranslatorProfile Profiles[] = { EMaterialTranslatorProfile::Legacy, EMaterialTranslatorProfile::Compatibility };
	for (EMaterialTranslatorProfile Profile : Profiles)
	{
		const TCHAR* ProfileName = Profile == EMaterialTranslatorProfile::Legacy ? TEXT("legacy") : TEXT("new");
		const FString Source = TranslateSource(Profile, true);
		const FString BaselineSource = TranslateSource(Profile, false);
		if (!TestFalse(*FString::Printf(TEXT("The %s translator's material source translates"), ProfileName), Source.IsEmpty())
			|| !TestFalse(*FString::Printf(TEXT("The %s translator's baseline material source translates"), ProfileName), BaselineSource.IsEmpty()))
		{
			continue;
		}
		for (const TCHAR* Call : Calls)
		{
			TestTrue(*FString::Printf(TEXT("The %s translator emits %s"), ProfileName, Call), CountOccurrences(Source, Call) > CountOccurrences(BaselineSource, Call));
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
