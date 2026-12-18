// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialExpressions/MaterialExpressionWaterDisplacement.h"
#include "MaterialExpressions/MaterialExpressionWaterFoamSim.h"
#include "MaterialExpressions/MaterialExpressionWaterNormal.h"
#include "MaterialExpressions/MaterialExpressionWaterRoughness.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "MIR/MIRValues.h"
#include "Materials/Translation/MaterialTranslationTesting.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterMaterialExpressionTest, "Water.MaterialExpressions.AtlasSampling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterMaterialExpressionTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	struct FSampler
	{
		FExpressionInput& Position;
		const TCHAR* Function;
		FLinearColor Coordinates;

		bool UsesSuppliedXY(const MIR::FModule& Module) const
		{
			for (const MIR::FValue* Value : Module.GetValues())
			{
				if (Value == nullptr)
				{
					continue;
				}

				const MIR::FCall* Call = Value->As<MIR::FCall>();
				if (Call == nullptr || Call->Function == nullptr || Call->Function->Name != Function || Call->NumArguments != 1)
				{
					continue;
				}

				const MIR::FValue* XY = Call->Arguments[0];
				if (XY == nullptr || XY->Type != MIR::FType::MakeFloatVector(2))
				{
					return false;
				}

				return XY->EqualsConstant(FVector4f(Coordinates.R, Coordinates.G, 0, 0));
			}

			return false;
		}
	};

	struct FNormalCase
	{
		int32 Output;
		bool bTangentSpaceNormal;
		bool bExpectTangent;
	};

	constexpr FNormalCase NormalCases[] = {
		{ 0, false, false }, // Auto
		{ 0, true, true },
		{ 1, true, false },  // World
		{ 2, false, true }   // Tangent
	};

	using EProfile = EMaterialTranslatorProfile;
	for (EProfile Profile : { EProfile::Standard, EProfile::Compatibility })
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial(Profile);
		if (Material.Get() == nullptr)
		{
			AddError(TEXT("Could not create a test material"));
			return false;
		}

		UMaterialEditorOnlyData* Data = Material->GetEditorOnlyData();
		if (Data == nullptr)
		{
			AddError(TEXT("Missing test material editor data"));
			return false;
		}

		UMaterialExpressionWaterDisplacement* Displacement = AddExpression<UMaterialExpressionWaterDisplacement>(*Material);
		UMaterialExpressionWaterNormal* Normal = AddExpression<UMaterialExpressionWaterNormal>(*Material);
		UMaterialExpressionWaterRoughness* Roughness = AddExpression<UMaterialExpressionWaterRoughness>(*Material);
		UMaterialExpressionWaterFoamSim* Foam = AddExpression<UMaterialExpressionWaterFoamSim>(*Material);
		if (Displacement == nullptr || Normal == nullptr || Roughness == nullptr || Foam == nullptr)
		{
			AddError(TEXT("Could not create water expressions"));
			return false;
		}

		Data->WorldPositionOffset.Connect(0, Displacement);
		Data->Roughness.Connect(0, Roughness);
		Data->Metallic.Connect(0, Foam);

		const FSampler Samplers[] = {
			{ Displacement->Position, TEXT("WaterDisplacement"), FLinearColor(1, 2, 3) },
			{ Normal->Position, TEXT("WaterNormal"), FLinearColor(4, 5, 6) },
			{ Roughness->Position, TEXT("WaterRoughness"), FLinearColor(7, 8, 9) },
			{ Foam->Position, TEXT("WaterFoamSim"), FLinearColor(10, 11, 12) }
		};

		for (bool bExplicitPosition : { false, true })
		{
			if (bExplicitPosition)
			{
				for (const FSampler& Sampler : Samplers)
				{
					UMaterialExpressionConstant3Vector* Position = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
					if (Position == nullptr)
					{
						AddError(TEXT("Could not create a sample position"));
						return false;
					}

					Position->Constant = Sampler.Coordinates;
					Sampler.Position.Connect(0, Position);
				}
			}

			for (const FNormalCase& NormalCase : NormalCases)
			{
				Data->Normal.Connect(NormalCase.Output, Normal);
				Material->bTangentSpaceNormal = NormalCase.bTangentSpaceNormal;

				FTranslation Translation;
				if (!Translation.TranslateOrError(*this, *Material))
				{
					return false;
				}

				const FString HLSL = Translation.TranslateToHLSL();
				TestTrue(TEXT("Water shader included"), HLSL.Contains(TEXT("/Plugin/Water/Private/WaterDataFunctions.ush")));
				TestTrue(TEXT("Sample displacement"), HLSL.Contains(TEXT("GetWaterDisplacement(")));
				TestTrue(TEXT("Sample normals"), HLSL.Contains(TEXT("GetWaterPixelNormal(")));
				TestTrue(TEXT("Sample foam"), HLSL.Contains(TEXT("GetWaterFoam(")));
				TestTrue(TEXT("Sample roughness"), HLSL.Contains(TEXT("GetWaterRoughness(")));
				TestEqual(FString::Printf(TEXT("Water Normal pin %d with Tangent Space Normal %d"), NormalCase.Output, NormalCase.bTangentSpaceNormal),
					HLSL.Contains(TEXT("(float3x3)Parameters.TangentToWorld")), NormalCase.bExpectTangent);
				TestEqual(TEXT("Only default vertex samples use the pre-wave position"),
					HLSL.Contains(TEXT("GetWaterUndisplacedWorldPosition(Parameters)")), !bExplicitPosition);
				TestEqual(TEXT("Only default pixel samples request the no-offset position"),
					HLSL.Contains(TEXT("GetTranslatedWorldPosition_NoMaterialOffsets(Parameters)")), !bExplicitPosition);

				if (bExplicitPosition)
				{
					for (const FSampler& Sampler : Samplers)
					{
						TestTrue(FString::Printf(TEXT("%s uses its supplied X and Y"), Sampler.Function), Sampler.UsesSuppliedXY(Translation.Module));
					}
				}
			}
		}
	}

	return true;
}

#endif
