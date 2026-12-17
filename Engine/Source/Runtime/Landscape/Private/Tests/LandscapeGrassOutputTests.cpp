// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Containers/Array.h"
#include "MaterialExpressionIO.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionLandscapeGrassOutput.h"
#include "Materials/Translation/MaterialTranslationTesting.h"
#include "MIR/MIRModule.h"
#include "UObject/NameTypes.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::Landscape::Tests::Private
{
	/** The bytes of a grass output expression and of its grass inputs, to tell whether anything wrote to them. */
	struct FGrassOutputBytes
	{
		explicit FGrassOutputBytes(const UMaterialExpressionLandscapeGrassOutput& GrassOutput)
			: Expression(reinterpret_cast<const uint8*>(&GrassOutput), sizeof(UMaterialExpressionLandscapeGrassOutput))
			, GrassInputs(reinterpret_cast<const uint8*>(GrassOutput.GrassTypes.GetData()), GrassOutput.GrassTypes.Num() * sizeof(FGrassInput))
		{
		}

		bool operator==(const FGrassOutputBytes& Other) const
		{
			return Expression == Other.Expression && GrassInputs == Other.GrassInputs;
		}

		TArray<uint8> Expression;
		TArray<uint8> GrassInputs;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLandscapeGrassOutputTranslationTest,
	"System.Engine.Materials.TranslationSharedState.LandscapeGrassOutput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLandscapeGrassOutputTranslationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Landscape::Tests::Private;
	using namespace UE::MaterialTranslationTests;

	// A material without a grass output, to tell from its entry points whether the translation below built the output.
	int32 NumEntryPointsWithoutGrassOutput = 0;
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		Material->UpdateCachedExpressionData();
		FTranslation Translation;
		UTEST_TRUE(TEXT("A material without a grass output translates"), Translation.TranslateOrError(*this, *Material));
		NumEntryPointsWithoutGrassOutput = Translation.Module.GetNumEntryPoints();
	}

	// One grass input that is connected, and one that takes its default.
	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionConstant* Weight = AddExpression<UMaterialExpressionConstant>(*Material);
	Weight->R = 0.5f;
	UMaterialExpressionLandscapeGrassOutput* GrassOutput = AddExpression<UMaterialExpressionLandscapeGrassOutput>(*Material);
	GrassOutput->GrassTypes[0].Input.Connect(0, Weight);
	GrassOutput->GrassTypes.Emplace(FName(TEXT("Unconnected")));
	Material->UpdateCachedExpressionData();

	const FGrassOutputBytes BytesBefore(*GrassOutput);

	FTranslation Translation;
	UTEST_TRUE(TEXT("A material with a grass output translates"), Translation.TranslateOrError(*this, *Material));
	UTEST_TRUE(TEXT("The translation built the grass output"), Translation.Module.GetNumEntryPoints() > NumEntryPointsWithoutGrassOutput);
	UTEST_TRUE(TEXT("The translation left the grass output and its grass inputs unchanged"), FGrassOutputBytes(*GrassOutput) == BytesBefore);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
