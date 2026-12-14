// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionIf.h"
#include "Materials/MaterialExpressionIfThenElse.h"
#include "Materials/MaterialExpressionLoop.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInsights.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRValues.h"
#include "RenderUtils.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

// Loops through the material translator: material graphs using the loop expressions, translated and lowered to HLSL.
// How MIR builds, analyzes and places loops is tested by the MIR core, see MIRLoopTests.cpp.
namespace MaterialLoopTests
{
	using namespace UE::MaterialTranslationTests;

	static int32 CountOccurrences(const FString& Text, const TCHAR* Pattern)
	{
		int32 Count = 0;
		for (int32 Index = Text.Find(Pattern, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Text.Find(Pattern, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}

	// Translates the material, or the preview of the given expression in it, reporting its errors, whether its module contains a
	// loop, its HLSL and optionally its insights.
	static void TranslateMaterial(UMaterial& Material, TArray<FString>& OutErrors, bool& bOutHasLoop, FString& OutHLSL, UMaterialExpression* PreviewExpression = nullptr, FMaterialInsights* Insights = nullptr);

	// Returns whether the block, or any block nested in it, contains a loop.
	static bool ContainsLoop(const MIR::FBlock& Block, int32 EntryPointIndex)
	{
		for (const MIR::FInstruction* Instr = Block.Instructions; Instr; Instr = Instr->GetNext(EntryPointIndex))
		{
			if (Instr->As<MIR::FLoop>())
			{
				return true;
			}
			if (const MIR::FBranch* Branch = Instr->As<MIR::FBranch>())
			{
				if (ContainsLoop(Branch->TrueBlock[EntryPointIndex], EntryPointIndex) || ContainsLoop(Branch->FalseBlock[EntryPointIndex], EntryPointIndex))
				{
					return true;
				}
			}
			if (MIR::FSwitch const* Switch = Instr->As<MIR::FSwitch>())
			{
				for (int32 UseIndex = MIR::FSwitch::DefaultUseIndex; UseIndex < Switch->GetUses().Num(); ++UseIndex)
				{
					if (ContainsLoop(Switch->GetArmBlock(EntryPointIndex, UseIndex), EntryPointIndex))
					{
						return true;
					}
				}
			}
		}
		return false;
	}
}

// A material using the loop expressions the way a user would, translated and lowered to HLSL. An outer loop with an exit
// condition and a branch in its body runs an inner loop, which starts from the outer iteration value and adds a value only
// the outer iteration changes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLoopHLSLTest,
	"System.Engine.Materials.Loops.HLSL",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialLoopHLSLTest::RunTest(const FString& Parameters)
{
	using namespace MaterialLoopTests;

	// The pinned HLSL includes the default Substrate front material, which the translation adds only when Substrate is enabled.
	if (!Substrate::IsSubstrateEnabled())
	{
		AddInfo(TEXT("Skipped: Substrate is disabled (r.Substrate=0)."));
		return true;
	}

	TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

	// The outer loop runs up to eight iterations from 1.
	UMaterialExpressionConstant* OuterInit = AddExpression<UMaterialExpressionConstant>(*Material);
	OuterInit->R = 1.0f;
	UMaterialExpressionLoop* Outer = AddExpression<UMaterialExpressionLoop>(*Material);
	Outer->ConstCount = 8;
	Outer->Init.Connect(0, OuterInit);
	UMaterialExpressionLoopIteration* OuterIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
	OuterIteration->SetLoop(Outer);

	// The inner loop runs three iterations from the outer value, each adding half the outer index.
	UMaterialExpressionLoop* Inner = AddExpression<UMaterialExpressionLoop>(*Material);
	Inner->ConstCount = 3;
	Inner->Init.Connect(1, OuterIteration);
	UMaterialExpressionLoopIteration* InnerIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
	InnerIteration->SetLoop(Inner);
	UMaterialExpressionMultiply* HalfIndex = AddExpression<UMaterialExpressionMultiply>(*Material);
	HalfIndex->A.Connect(0, OuterIteration);
	HalfIndex->ConstB = 0.5f;
	UMaterialExpressionAdd* InnerNext = AddExpression<UMaterialExpressionAdd>(*Material);
	InnerNext->A.Connect(1, InnerIteration);
	InnerNext->B.Connect(0, HalfIndex);
	Inner->Next.Connect(0, InnerNext);

	// The next outer value doubles the inner result, except in the first iteration, which adds one to it.
	UMaterialExpressionMultiply* Doubled = AddExpression<UMaterialExpressionMultiply>(*Material);
	Doubled->A.Connect(0, Inner);
	Doubled->ConstB = 2.0f;
	UMaterialExpressionAdd* PlusOne = AddExpression<UMaterialExpressionAdd>(*Material);
	PlusOne->A.Connect(0, Inner);
	PlusOne->ConstB = 1.0f;
	UMaterialExpressionIfThenElse* OuterNext = AddExpression<UMaterialExpressionIfThenElse>(*Material);
	OuterNext->Condition.Connect(0, OuterIteration);
	OuterNext->True.Connect(0, Doubled);
	OuterNext->False.Connect(0, PlusOne);
	Outer->Next.Connect(0, OuterNext);

	// The outer loop stops once its next value reaches 1000.
	UMaterialExpressionConstant* Limit = AddExpression<UMaterialExpressionConstant>(*Material);
	Limit->R = 1000.0f;
	UMaterialExpressionConstant* One = AddExpression<UMaterialExpressionConstant>(*Material);
	One->R = 1.0f;
	UMaterialExpressionConstant* Zero = AddExpression<UMaterialExpressionConstant>(*Material);
	Zero->R = 0.0f;
	UMaterialExpressionIf* BelowLimit = AddExpression<UMaterialExpressionIf>(*Material);
	BelowLimit->A.Connect(0, OuterNext);
	BelowLimit->B.Connect(0, Limit);
	BelowLimit->ALessThanB.Connect(0, One);
	BelowLimit->AEqualsB.Connect(0, Zero);
	BelowLimit->AGreaterThanB.Connect(0, Zero);
	Outer->Condition.Connect(0, BelowLimit);

	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Outer);

	FTranslation Translation;
	if (!Translation.TranslateOrError(*this, *Material))
	{
		return false;
	}
	Translation.TranslateToHLSL();

	// The value only the outer iteration changes is computed in the outer body, the branch becomes an if, the If expression
	// a select, and the loop breaks once its condition is false.
	FTranslationTestHarness::TestShaderParameter(*this, Translation, TEXT("calc_pixel_material_inputs_other_inputs"),
		TEXT("PixelMaterialInputs.AmbientOcclusion = 1.0000000f;\n")
		TEXT("\tPixelMaterialInputs.Anisotropy = 0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.BaseColor = (float3)0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.CustomData0 = 1.0000000f;\n")
		TEXT("\tPixelMaterialInputs.CustomData1 = 0.10000000f;\n")
		TEXT("\tPixelMaterialInputs.Displacement = -1.0000000f;\n")
		TEXT("\t\n")
		TEXT("\tfloat _0 = 1.0000000f;\n")
		TEXT("\tfor (int _i0 = 0; _i0 < 8; ++_i0)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat _1 = (float(_i0) * 0.50000000f);\n")
		TEXT("\t\tfloat _2 = _0;\n")
		TEXT("\t\tfor (int _i2 = 0; _i2 < 3; ++_i2)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tfloat _3 = (_2 + _1);\n")
		TEXT("\t\t\t_2 = _3;\n")
		TEXT("\t\t}\n")
		TEXT("\t\tfloat _3;\n")
		TEXT("\t\tif ((_i0 != 0))\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\t_3 = (_2 * 2.0000000f);\n")
		TEXT("\t\t}\n")
		TEXT("\t\telse\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\t_3 = (_2 + 1.0000000f);\n")
		TEXT("\t\t}\n")
		TEXT("\t\tfloat _4 = (_3 - 1000.0000f);\n")
		TEXT("\t\tfloat _5 = abs(_4);\n")
		TEXT("\t\tbool _6 = (_5 > 9.9999997e-06f);\n")
		TEXT("\t\tfloat _7;\n")
		TEXT("\t\tif (_6)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tbool _8 = (_3 >= 1000.0000f);\n")
		TEXT("\t\t\t_7 = select(_8, 0.0000000f, 1.0000000f);\n")
		TEXT("\t\t}\n")
		TEXT("\t\telse\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\t_7 = 0.0000000f;\n")
		TEXT("\t\t}\n")
		TEXT("\t\tbool _c0 = (_7 != 0);\n")
		TEXT("\t\t_0 = _3;\n")
		TEXT("\t\tif (!_c0)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tbreak;\n")
		TEXT("\t\t}\n")
		TEXT("\t}\n")
		TEXT("\tfloat3 _1 = (float3)_0;\n")
		TEXT("\tfloat3 _2 = __Material_UB__.PreshaderBuffer[0].xyz;\n")
		TEXT("\tfloat3 _3 = (float3)__Material_UB__.PreshaderBuffer[0].w;\n")
		TEXT("\tMaterialFloat3 _4 = lerp(_1, _2, _3);\n")
		TEXT("\tPixelMaterialInputs.EmissiveColor = _4;\n")
		TEXT("\t\n")
		TEXT("\tFSubstrateData _5 = GetInitialisedSubstrateData();\n")
		TEXT("\tPixelMaterialInputs.FrontMaterial = _5;\n")
		TEXT("\tPixelMaterialInputs.Metallic = 0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.Opacity = 1.0000000f;\n")
		TEXT("\tPixelMaterialInputs.OpacityMask = 1.0000000f;\n")
		TEXT("\tPixelMaterialInputs.PixelDepthOffset = 0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.Refraction = (float3)0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.Roughness = 0.50000000f;\n")
		TEXT("\tPixelMaterialInputs.ShadingModel = 1;\n")
		TEXT("\tPixelMaterialInputs.Specular = 0.50000000f;\n")
		TEXT("\tPixelMaterialInputs.Subsurface = (float4)0.0000000f;\n")
		TEXT("\tPixelMaterialInputs.SurfaceThickness = 0.0099999998f;\n")
		TEXT("\tPixelMaterialInputs.Tangent = float3(1.0000000f, 0.0000000f, 0.0000000f);\n")
		TEXT("\t"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLoopExpressionTest,
	"System.Engine.Materials.Loops.Expressions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialLoopExpressionTest::RunTest(const FString& Parameters)
{
	using namespace MaterialLoopTests;

	// Emissive = sum over four iterations of (Value + Index), starting at 0.5. Count and Init come either from constant
	// nodes, making it a float loop, or from the ConstCount and ConstInit properties, making it a float4 loop.
	// Optionally Index is also read outside of the loop, which is an error.
	auto TranslateLoopMaterial = [](bool bCountFromNode, bool bLeakIndex, TArray<FString>& OutErrors, bool& bOutHasLoop, FString& OutHLSL)
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Material);
		if (bCountFromNode)
		{
			UMaterialExpressionConstant* Count = AddExpression<UMaterialExpressionConstant>(*Material);
			Count->R = 4.0f;
			Loop->Count.Connect(0, Count);

			UMaterialExpressionConstant* Init = AddExpression<UMaterialExpressionConstant>(*Material);
			Init->R = 0.5f;
			Loop->Init.Connect(0, Init);
		}
		else
		{
			Loop->ConstCount = 4;
			Loop->ConstInit = 0.5f;
		}

		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		Iteration->SetLoop(Loop);

		UMaterialExpressionAdd* Next = AddExpression<UMaterialExpressionAdd>(*Material);
		Next->A.Connect(1, Iteration);
		Next->B.Connect(0, Iteration);
		Loop->Next.Connect(0, Next);

		if (bLeakIndex)
		{
			UMaterialExpressionAdd* Leak = AddExpression<UMaterialExpressionAdd>(*Material);
			Leak->A.Connect(0, Loop);
			Leak->B.Connect(0, Iteration);
			Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Leak);
		}
		else
		{
			Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Loop);
		}
		TranslateMaterial(*Material, OutErrors, bOutHasLoop, OutHLSL);
	};

	for (const bool bCountFromNode : { true, false })
	{
		const TCHAR* Variant = bCountFromNode ? TEXT("count and init from nodes") : TEXT("count and init from properties");

		TArray<FString> Errors;
		bool bHasLoop = false;
		FString HLSL;
		TranslateLoopMaterial(bCountFromNode, false, Errors, bHasLoop, HLSL);
		UTEST_TRUE(*FString::Printf(TEXT("A loop material translates, %s (%s)"), Variant, *FString::Join(Errors, TEXT(" | "))), Errors.IsEmpty());
		UTEST_TRUE(*FString::Printf(TEXT("The translated module contains the loop, %s"), Variant), bHasLoop);

		const int32 LoopPosition = HLSL.Find(TEXT("for (int _i"), ESearchCase::CaseSensitive);
		UTEST_TRUE(*FString::Printf(TEXT("The generated HLSL contains the loop, %s"), Variant), LoopPosition != INDEX_NONE);
		UTEST_TRUE(*FString::Printf(TEXT("The loop count is inlined, %s"), Variant), HLSL.Contains(TEXT(" < 4; ++_i"), ESearchCase::CaseSensitive));
		UTEST_TRUE(*FString::Printf(TEXT("The loop has the type of Init, %s"), Variant), HLSL.Contains(bCountFromNode ? TEXT("float _0 = ") : TEXT("float4 _0 = "), ESearchCase::CaseSensitive));
		UTEST_FALSE(*FString::Printf(TEXT("A loop expression prints no loop control attribute, %s"), Variant), HLSL.Contains(TEXT("LOOP for ("), ESearchCase::CaseSensitive) || HLSL.Contains(TEXT("UNROLL for ("), ESearchCase::CaseSensitive));
		AddInfo(FString::Printf(TEXT("Generated loop, %s: %s"), Variant, *HLSL.Mid(FMath::Max(0, LoopPosition - 200), 500)));

		TranslateLoopMaterial(bCountFromNode, true, Errors, bHasLoop, HLSL);
		UTEST_TRUE(*FString::Printf(TEXT("Reading a loop iteration index outside of its loop is an error, %s"), Variant), Errors.ContainsByPredicate([](const FString& Error)
		{
			return Error.Contains(TEXT("used outside of"));
		}));
	}

	// MaterialAttributes = a loop over material attributes adding 0.25 to the base color at each of three iterations.
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		Material->bUseMaterialAttributes = true;

		UMaterialExpressionConstant* InitColor = AddExpression<UMaterialExpressionConstant>(*Material);
		InitColor->R = 0.5f;
		UMaterialExpressionMakeMaterialAttributes* Init = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		Init->BaseColor.Connect(0, InitColor);

		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Material);
		Loop->ConstCount = 3;
		Loop->Init.Connect(0, Init);

		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		Iteration->SetLoop(Loop);
		UMaterialExpressionBreakMaterialAttributes* Break = AddExpression<UMaterialExpressionBreakMaterialAttributes>(*Material);
		Break->MaterialAttributes.Connect(1, Iteration);

		UMaterialExpressionConstant* Step = AddExpression<UMaterialExpressionConstant>(*Material);
		Step->R = 0.25f;
		UMaterialExpressionAdd* NextColor = AddExpression<UMaterialExpressionAdd>(*Material);
		NextColor->A.Connect(0, Break);
		NextColor->B.Connect(0, Step);
		UMaterialExpressionMakeMaterialAttributes* Next = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		Next->BaseColor.Connect(0, NextColor);
		Loop->Next.Connect(0, Next);

		Material->GetEditorOnlyData()->MaterialAttributes.Connect(0, Loop);
		Material->UpdateCachedExpressionData();

		UTEST_TRUE(TEXT("A loop over material attributes results in material attributes"), Loop->IsResultMaterialAttributes(0, {}));
		UTEST_TRUE(TEXT("The iteration value of a loop over material attributes is material attributes"), Iteration->IsResultMaterialAttributes(1, {}));
		UTEST_FALSE(TEXT("The iteration index of a loop over material attributes is not material attributes"), Iteration->IsResultMaterialAttributes(0, {}));

		TArray<FString> Errors;
		bool bHasLoop = false;
		FString HLSL;
		TranslateMaterial(*Material, Errors, bHasLoop, HLSL);
		UTEST_TRUE(*FString::Printf(TEXT("A material attributes loop translates (%s)"), *FString::Join(Errors, TEXT(" | "))), Errors.IsEmpty());
		UTEST_TRUE(TEXT("The translated module contains the material attributes loop"), bHasLoop);

		const int32 LoopPosition = HLSL.Find(TEXT("for (int _i"), ESearchCase::CaseSensitive);
		UTEST_TRUE(TEXT("The generated HLSL contains the material attributes loop"), LoopPosition != INDEX_NONE);
		UTEST_TRUE(TEXT("The material attributes loop count is inlined"), HLSL.Contains(TEXT(" < 3; ++_i"), ESearchCase::CaseSensitive));
		const int32 LastLoopPosition = HLSL.Find(TEXT("for (int _i"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		AddInfo(FString::Printf(TEXT("Generated material attributes loop: %s"), *HLSL.Mid(FMath::Max(0, LastLoopPosition - 2500), 3500)));
	}

	// Emissive = an outer loop over three iterations adding the result of an inner loop, which adds the outer index twice.
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

		UMaterialExpressionConstant* Zero = AddExpression<UMaterialExpressionConstant>(*Material);

		UMaterialExpressionLoop* Outer = AddExpression<UMaterialExpressionLoop>(*Material);
		Outer->ConstCount = 3;
		Outer->Init.Connect(0, Zero);
		UMaterialExpressionLoopIteration* OuterIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		OuterIteration->SetLoop(Outer);

		UMaterialExpressionLoop* Inner = AddExpression<UMaterialExpressionLoop>(*Material);
		Inner->ConstCount = 2;
		Inner->Init.Connect(0, Zero);
		UMaterialExpressionLoopIteration* InnerIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		InnerIteration->SetLoop(Inner);

		UMaterialExpressionAdd* InnerNext = AddExpression<UMaterialExpressionAdd>(*Material);
		InnerNext->A.Connect(1, InnerIteration);
		InnerNext->B.Connect(0, OuterIteration);
		Inner->Next.Connect(0, InnerNext);

		UMaterialExpressionAdd* OuterNext = AddExpression<UMaterialExpressionAdd>(*Material);
		OuterNext->A.Connect(1, OuterIteration);
		OuterNext->B.Connect(0, Inner);
		Outer->Next.Connect(0, OuterNext);

		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Outer);

		TArray<FString> Errors;
		bool bHasLoop = false;
		FString HLSL;
		TranslateMaterial(*Material, Errors, bHasLoop, HLSL);
		UTEST_TRUE(*FString::Printf(TEXT("Nested loop expressions translate (%s)"), *FString::Join(Errors, TEXT(" | "))), Errors.IsEmpty());
		UTEST_TRUE(TEXT("The translated module contains the nested loops"), bHasLoop);
		UTEST_TRUE(TEXT("The generated HLSL contains both nested loops"), CountOccurrences(HLSL, TEXT("for (int _i")) >= 2);
	}

	// Emissive = a material function call returning the sum over four iterations of (Value + Scale), Scale being a function
	// input read by the loop body.
	{
		TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));

		UMaterialExpressionFunctionInput* Scale = AddExpression<UMaterialExpressionFunctionInput>(*Function);
		Scale->InputName = TEXT("Scale");
		Scale->InputType = FunctionInput_Scalar;
		Scale->ConditionallyGenerateId(true);

		UMaterialExpressionConstant* Init = AddExpression<UMaterialExpressionConstant>(*Function);
		Init->R = 0.5f;
		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Function);
		Loop->ConstCount = 4;
		Loop->Init.Connect(0, Init);
		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*Function);
		Iteration->SetLoop(Loop);

		UMaterialExpressionAdd* Next = AddExpression<UMaterialExpressionAdd>(*Function);
		Next->A.Connect(1, Iteration);
		Next->B.Connect(0, Scale);
		Loop->Next.Connect(0, Next);

		UMaterialExpressionFunctionOutput* Output = AddExpression<UMaterialExpressionFunctionOutput>(*Function);
		Output->OutputName = TEXT("Result");
		Output->ConditionallyGenerateId(true);
		Output->A.Connect(0, Loop);

		TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
		Call->SetMaterialFunction(Function.Get());
		UTEST_EQUAL(TEXT("The loop function has one input"), Call->FunctionInputs.Num(), 1);
		UTEST_EQUAL(TEXT("The loop function has one output"), Call->FunctionOutputs.Num(), 1);

		UMaterialExpressionConstant* ScaleValue = AddExpression<UMaterialExpressionConstant>(*Material);
		ScaleValue->R = 0.25f;
		Call->FunctionInputs[0].Input.Connect(0, ScaleValue);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Call);

		TArray<FString> Errors;
		bool bHasLoop = false;
		FString HLSL;
		TranslateMaterial(*Material, Errors, bHasLoop, HLSL);
		UTEST_TRUE(*FString::Printf(TEXT("A loop in a material function translates (%s)"), *FString::Join(Errors, TEXT(" | "))), Errors.IsEmpty());
		UTEST_TRUE(TEXT("The translated module contains the loop of the material function"), bHasLoop);
		UTEST_TRUE(TEXT("The generated HLSL contains the loop of the material function"), HLSL.Contains(TEXT(" < 4; ++_i"), ESearchCase::CaseSensitive));
	}

	// A loop can be previewed, but not yet the nodes inside it, which the insights of the material tell apart for the editor.
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Material);
		Loop->ConstCount = 4;
		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		Iteration->SetLoop(Loop);

		UMaterialExpressionAdd* Next = AddExpression<UMaterialExpressionAdd>(*Material);
		Next->A.Connect(1, Iteration);
		Next->B.Connect(0, Iteration);
		Loop->Next.Connect(0, Next);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Loop);

		{
			FMaterialInsights Insights;
			TArray<FString> Errors;
			bool bHasLoop = false;
			FString HLSL;
			TranslateMaterial(*Material, Errors, bHasLoop, HLSL, nullptr, &Insights);
			UTEST_TRUE(*FString::Printf(TEXT("The loop material translates with insights (%s)"), *FString::Join(Errors, TEXT(" | "))), Errors.IsEmpty());
			for (const UMaterialExpression* Expression : TArray<const UMaterialExpression*>{ Loop, Next, Iteration })
			{
				const FMaterialInsights::FConnectionInsight* Insight = Insights.ConnectionInsights.FindByPredicate([Expression](const FMaterialInsights::FConnectionInsight& Candidate) { return Candidate.OutputExpression == Expression; });
				UTEST_NOT_NULL(*FString::Printf(TEXT("The insights record a connection from %s"), *Expression->GetName()), Insight);
				UTEST_EQUAL(*FString::Printf(TEXT("The connection from %s is in a loop only if it is in the loop body"), *Expression->GetName()), Insight->bInLoop, Expression != Loop);
			}
		}

		for (UMaterialExpression* PreviewExpression : TArray<UMaterialExpression*>{ Loop, Next, Iteration })
		{
			TArray<FString> Errors;
			bool bHasLoop = false;
			FString HLSL;
			TranslateMaterial(*Material, Errors, bHasLoop, HLSL, PreviewExpression);
			const FString Joined = FString::Join(Errors, TEXT(" | "));
			if (PreviewExpression == Loop)
			{
				UTEST_TRUE(*FString::Printf(TEXT("The preview of a loop translates (%s)"), *Joined), Errors.IsEmpty());
				UTEST_TRUE(TEXT("The preview of a loop contains it"), bHasLoop);
			}
			else
			{
				UTEST_TRUE(*FString::Printf(TEXT("The preview of %s inside a loop fails (%s)"), *PreviewExpression->GetName(), *Joined), Joined.Contains(TEXT("never closed")));
				UTEST_TRUE(TEXT("The preview error is shown on a node"), Next->LastErrorText.Contains(TEXT("never closed")) || Iteration->LastErrorText.Contains(TEXT("never closed")));
			}
		}
	}


	// Two Loop Iteration nodes of the same loop: the index of one and the value of the other, which feeds the coordinates of a
	// texture sample, are both read by the next value.
	for (const bool bInitFromNode : { false, true })
	{
		for (const bool bLoopToOutput : { true, false })
		{
			TStrongObjectPtr<UMaterial> Material = NewTestMaterial();

			UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Material);
			Loop->ConstCount = 4;
			if (bInitFromNode)
			{
				UMaterialExpressionConstant* Init = AddExpression<UMaterialExpressionConstant>(*Material);
				Init->R = 0.5f;
				Loop->Init.Connect(0, Init);
			}
			UMaterialExpressionLoopIteration* IndexIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
			IndexIteration->SetLoop(Loop);
			UMaterialExpressionLoopIteration* ValueIteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
			ValueIteration->SetLoop(Loop);

			UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(*Material);
			Sample->Texture = GEngine->DefaultTexture;
			Sample->MipValueMode = TMVM_MipLevel;
			Sample->Coordinates.Connect(1, ValueIteration);

			UMaterialExpressionAdd* Next = AddExpression<UMaterialExpressionAdd>(*Material);
			Next->A.Connect(1, Sample);
			Next->B.Connect(0, IndexIteration);
			Loop->Next.Connect(0, Next);
			Material->GetEditorOnlyData()->EmissiveColor.Connect(0, bLoopToOutput ? static_cast<UMaterialExpression*>(Loop) : Sample);
			Material->UpdateCachedExpressionData();

			TArray<FString> Errors;
			bool bHasLoop = false;
			FString HLSL;
			TranslateMaterial(*Material, Errors, bHasLoop, HLSL);
			const FString Variant = FString::Printf(TEXT("init %s, %s"), bInitFromNode ? TEXT("from a node") : TEXT("from the property"), bLoopToOutput ? TEXT("loop to output") : TEXT("sample to output"));
			const FString Joined = FString::Join(Errors, TEXT(" | "));
			if (bLoopToOutput)
			{
				UTEST_TRUE(*FString::Printf(TEXT("Two iteration nodes of a loop translate, %s (%s)"), *Variant, *Joined), Errors.IsEmpty());
				UTEST_TRUE(*FString::Printf(TEXT("The translated module contains the loop of two iteration nodes, %s"), *Variant), bHasLoop);
			}
			else
			{
				UTEST_TRUE(*FString::Printf(TEXT("A sample in a loop never closed is an error, %s (%s)"), *Variant, *Joined), Joined.Contains(TEXT("never closed")));
			}
		}
	}

	// A loop over material attributes whose iteration value feeds the coordinates of a texture sample reports an error.
	// The standard profile, as the compatibility one reads material attributes in a primitive socket as an attribute.
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);

		UMaterialExpressionMakeMaterialAttributes* Init = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		UMaterialExpressionLoop* Loop = AddExpression<UMaterialExpressionLoop>(*Material);
		Loop->ConstCount = 4;
		Loop->Init.Connect(0, Init);
		UMaterialExpressionLoopIteration* Iteration = AddExpression<UMaterialExpressionLoopIteration>(*Material);
		Iteration->SetLoop(Loop);

		UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(*Material);
		Sample->Texture = GEngine->DefaultTexture;
		Sample->MipValueMode = TMVM_MipLevel;
		Sample->Coordinates.Connect(1, Iteration);
		UMaterialExpressionMakeMaterialAttributes* Next = AddExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
		Next->BaseColor.Connect(0, Sample);
		Loop->Next.Connect(0, Next);

		UMaterialExpressionBreakMaterialAttributes* Break = AddExpression<UMaterialExpressionBreakMaterialAttributes>(*Material);
		Break->MaterialAttributes.Connect(0, Loop);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Break);
		Material->UpdateCachedExpressionData();

		TArray<FString> Errors;
		bool bHasLoop = false;
		FString HLSL;
		TranslateMaterial(*Material, Errors, bHasLoop, HLSL);
		const FString Joined = FString::Join(Errors, TEXT(" | "));
		UTEST_TRUE(*FString::Printf(TEXT("Sampling a texture at material attributes is an error (%s)"), *Joined), Joined.Contains(TEXT("Cannot construct")));
	}

	return true;
}

// The loop control hint of a loop prints as the HLSL attribute before it, and the default prints none.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLoopControlTest,
	"System.Engine.Materials.Loops.Control",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialLoopControlTest::RunTest(const FString& Parameters)
{
	using namespace MaterialLoopTests;

	TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
	FTranslationTestHarness::AddTestOutput(*Material, [](FMaterialEmitter& Em)
	{
		// Each loop starts from a texture coordinate, so none of them folds to a constant.
		const MIR::FValueRef Start = Em.Subscript(Em.TexCoord(0), 0);
		const MIR::ELoopControlHint Controls[] = { MIR::ELoopControlHint::Default, MIR::ELoopControlHint::DontUnroll, MIR::ELoopControlHint::Unroll };
		// A distinct count per loop ties each printed hint to the loop that asked for it.
		const int32 Counts[] = { 4, 5, 6 };
		MIR::FValueRef Sum = Em.ConstantFloat(0.0f);
		for (int32 LoopIndex = 0; LoopIndex < UE_ARRAY_COUNT(Controls); ++LoopIndex)
		{
			const MIR::FValueRef Value = Em.LoopIterationValue(MIR::FType::MakeFloatScalar());
			const MIR::FValueRef Next = Em.Add(Value, Em.CastToFloat(Em.LoopIterationIndex(Value), 1));
			Sum = Em.Add(Sum, Em.Loop(Value, Start, Em.ConstantInt(Counts[LoopIndex]), Next, {}, Controls[LoopIndex]));
		}
		const MIR::FValueRef Outputs[] = { Sum };
		const bool DedicatedEntryPointFlags[] = { true };
		Em.SetCustomOutputs(TEXTVIEW("LoopControlOutput"), Outputs, EMaterialOutputFrequency::PerPixel, DedicatedEntryPointFlags);
	});

	FTranslation Translation{ SP_PCD3D_SM6 };
	if (!Translation.TranslateOrError(*this, *Material))
	{
		return false;
	}
	const FString HLSL = Translation.TranslateToHLSL();

	UTEST_EQUAL("All three loops are printed", CountOccurrences(HLSL, TEXT("for (int _i")), 3);
	UTEST_EQUAL("One loop is marked LOOP", CountOccurrences(HLSL, TEXT("LOOP for (int _i")), 1);
	UTEST_EQUAL("One loop is marked UNROLL", CountOccurrences(HLSL, TEXT("UNROLL for (int _i")), 1);
	UTEST_EQUAL("One loop counts to 4", CountOccurrences(HLSL, TEXT(" < 4; ++_i")), 1);

	const int32 LoopHintAt = HLSL.Find(TEXT("LOOP for (int _i"), ESearchCase::CaseSensitive);
	const int32 UnrollHintAt = HLSL.Find(TEXT("UNROLL for (int _i"), ESearchCase::CaseSensitive);
	UTEST_TRUE("LOOP is on the loop that counts to 5", LoopHintAt != INDEX_NONE && HLSL.Mid(LoopHintAt, 64).Contains(TEXT(" < 5; ++_i")));
	UTEST_TRUE("UNROLL is on the loop that counts to 6", UnrollHintAt != INDEX_NONE && HLSL.Mid(UnrollHintAt, 64).Contains(TEXT(" < 6; ++_i")));
	return true;
}

void MaterialLoopTests::TranslateMaterial(UMaterial& Material, TArray<FString>& OutErrors, bool& bOutHasLoop, FString& OutHLSL, UMaterialExpression* PreviewExpression, FMaterialInsights* Insights)
{
	FTranslation Translation;
	Translation.PreviewExpression = PreviewExpression;
	Translation.Insights = Insights;

	bOutHasLoop = false;
	OutHLSL.Reset();
	const bool bTranslated = Translation.Translate(Material);
	OutErrors = MoveTemp(Translation.Errors);
	if (!bTranslated)
	{
		return;
	}

	for (int32 EntryPointIndex = 0; EntryPointIndex < Translation.Module.GetNumEntryPoints(); ++EntryPointIndex)
	{
		bOutHasLoop |= ContainsLoop(Translation.Module.GetEntryPoint(EntryPointIndex).RootBlock, EntryPointIndex);
	}
	OutHLSL = Translation.TranslateToHLSL();
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
