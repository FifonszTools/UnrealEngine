// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRValues.h"
#include "MIR/Tests/MIRTestUtils.h"
#include "RHIShaderPlatform.h"
#include "Templates/Function.h"
#include "UObject/StrongObjectPtr.h"

// The HLSL lowering of the MIR switch instruction: a switch statement with one block per distinct arm value, grouped
// labels for cases sharing a value, the default last. How MIR builds, folds and places switches is tested by the MIR
// core, see MIRSwitchTests.cpp.
namespace UE::MaterialSwitchTests
{
	using namespace UE::MaterialTranslationTests;
	using namespace UE::MIRTests;
	using MIR::FValueRef;

	static constexpr EShaderPlatform TestShaderPlatform = SP_PCD3D_SM6;

	// The code of a translated switch material: the dedicated entry point of its output, and the first switch in it.
	struct FSwitchCode
	{
		// The whole code of the custom output entry point.
		FString Code;

		// From "switch (" to the closing brace of the switch statement.
		FString Switch;

		// The code before the switch statement and its control attribute.
		FString Prefix;

		// The code after the closing brace of the switch statement.
		FString Suffix;
	};

	// Returns the index of the brace closing the first block opened at or after InStart, INDEX_NONE if there is none.
	static int32 FindBlockEnd(FString const& InText, const int32 InStart)
	{
		const int32 Open = InText.Find(TEXT("{"), ESearchCase::CaseSensitive, ESearchDir::FromStart, InStart);
		if (Open == INDEX_NONE)
		{
			return INDEX_NONE;
		}
		int32 Depth = 0;
		for (int32 Index = Open; Index < InText.Len(); ++Index)
		{
			if (InText[Index] == TEXT('{'))
			{
				++Depth;
			}
			else if (InText[Index] == TEXT('}') && --Depth == 0)
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	// Returns the code from the label InLabel to the end of the first break statement after it, empty if there is none.
	static FString GetCaseBody(FString const& InSwitch, TCHAR const* InLabel)
	{
		const int32 Start = InSwitch.Find(InLabel, ESearchCase::CaseSensitive);
		if (Start == INDEX_NONE)
		{
			return FString();
		}
		const int32 End = InSwitch.Find(TEXT("break;"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
		return End == INDEX_NONE ? FString() : InSwitch.Mid(Start, End - Start);
	}

	// Returns the name of the local the switch result is declared as ("_5" for a "float _5" declaration right before the switch), empty
	// if the code before the switch does not end with a declaration without initializer.
	static FString GetSwitchLocal(FString const& InPrefix)
	{
		FString Trimmed = InPrefix.TrimEnd();
		if (!Trimmed.EndsWith(TEXT(";")))
		{
			return FString();
		}
		Trimmed.LeftChopInline(1);
		const int32 NameStart = Trimmed.Find(TEXT("_"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		const int32 TypeEnd = Trimmed.Find(TEXT(" "), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		if (NameStart == INDEX_NONE || TypeEnd == INDEX_NONE || TypeEnd + 1 != NameStart)
		{
			return FString();
		}
		return Trimmed.Mid(NameStart);
	}

	// Outputs the values from a custom output group with an entry point of its own, in the pixel stage only. Its code is
	// then the only code of the "custom_outputs" template parameter, and it can call graph functions built for the pixel stage.
	static void OutputFromPixelStage(FMaterialEmitter& InOutEm, TConstArrayView<FValueRef> InValues)
	{
		InOutEm.SetCustomOutputs(TEXTVIEW("SwitchOutput"), InValues, EMaterialOutputFrequency::PerPixel, EMaterialCustomOutputEvaluation::DedicatedEntryPoint);
	}

	// A selector the translation can't fold: a scalar parameter cast to int.
	static FValueRef MakeSelector(FMaterialEmitter& InOutEm)
	{
		return InOutEm.CastToInt(InOutEm.NamedPrimitiveUniform(TEXT("SwitchSelector"), InOutEm.ConstantFloat(1.0f)), 1);
	}

	// Translates a material whose output is built by InBuild, lowers it to HLSL and splits the code of its output around
	// its first switch. Reports a test error and returns false if any of it fails.
	static bool TranslateSwitch(FAutomationTestBase& InOutTest, TCHAR const* InCaseName, TFunction<void(FMaterialEmitter&)> InBuild, FTranslation& OutTranslation, FSwitchCode& OutCode)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
		FTranslationTestHarness::AddTestOutput(*Material, MoveTemp(InBuild));

		if (!OutTranslation.TranslateOrError(InOutTest, *Material))
		{
			return false;
		}
		OutTranslation.TranslateToHLSL();

		FString const* const Code = OutTranslation.ShaderParameters.Find(TEXT("custom_outputs"));
		if (!Code)
		{
			InOutTest.AddError(FString::Printf(TEXT("%s: no custom_outputs shader parameter was generated."), InCaseName));
			return false;
		}
		OutCode.Code = *Code;

		const int32 SwitchStart = Code->Find(TEXT("switch ("), ESearchCase::CaseSensitive);
		const int32 SwitchEnd = SwitchStart == INDEX_NONE ? INDEX_NONE : FindBlockEnd(*Code, SwitchStart);
		if (SwitchEnd == INDEX_NONE)
		{
			InOutTest.AddError(FString::Printf(TEXT("%s: no switch statement in the output code:\n%s"), InCaseName, **Code));
			return false;
		}
		OutCode.Switch = Code->Mid(SwitchStart, SwitchEnd + 1 - SwitchStart);
		OutCode.Suffix = Code->Mid(SwitchEnd + 1);

		const FString BeforeSwitch = Code->Left(SwitchStart);
		OutCode.Prefix = BeforeSwitch.EndsWith(TEXT("BRANCH ")) ? BeforeSwitch.LeftChop(7) : BeforeSwitch;
		return true;
	}

	// Returns the first switch of the root block of any entry point of the module, null if there is none.
	static MIR::FSwitch const* FindRootSwitch(MIR::FModule const& InModule)
	{
		for (int32 EntryPointIndex = 0; EntryPointIndex < InModule.GetNumEntryPoints(); ++EntryPointIndex)
		{
			for (MIR::FInstruction const* Instr = InModule.GetEntryPoint(EntryPointIndex).RootBlock.Instructions; Instr; Instr = Instr->GetNext(EntryPointIndex))
			{
				if (MIR::FSwitch const* Switch = Instr->As<MIR::FSwitch>())
				{
					return Switch;
				}
			}
		}
		return nullptr;
	}

	// Declares a graph function of the pixel stage returning MaterialAttributes with only BaseColor set, from a float
	// parameter. InVariant changes the body, so the functions of the test differ.
	static MIR::FFunction* BuildAttributesFunction(FMaterialEmitter& InOutEm, FStringView InName, const int32 InVariant)
	{
		MIR::FAggregate const* const Attributes = InOutEm.GetMaterialAttributesAggregate();
		const int32 BaseColorIndex = MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(MP_BaseColor);

		MIR::FFunctionGraphDesc Desc;
		Desc.Name = InName;
		Desc.ReturnType = MIR::FType::MakeAggregate(Attributes);
		Desc.PushInputOnlyParameter(FName("X"), MIR::FType::MakeFloatScalar());

		MIR::FFunction* const Function = InOutEm.BeginFunctionGraph(Desc);
		if (!Function)
		{
			return nullptr;
		}
		const FValueRef X = InOutEm.FunctionParameter(Function, 0);
		const FValueRef Sin = InOutEm.Sin(X);
		const FValueRef Cos = InOutEm.Cos(X);
		const FValueRef Color = InVariant == 0 ? InOutEm.Vector3(Sin, Cos, X) : InVariant == 1 ? InOutEm.Vector3(Cos, Sin, X) : InOutEm.Vector3(X, Sin, Cos);
		const MIR::FAttributeAssignment Assignments[] = { { Attributes->Attributes[BaseColorIndex].Name, Color } };
		if (!InOutEm.EndFunctionGraph(Function, InOutEm.Aggregate(Attributes, {}, Assignments)))
		{
			return nullptr;
		}
		return Function;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialSwitchTest, "System.Engine.Materials.Switch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialSwitchTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialSwitchTests;

	// Three cases and a default, each of its own value: one label, one block and one break per case, the default last.
	for (const MIR::ESelectionControlHint Control : { MIR::ESelectionControlHint::DontFlatten, MIR::ESelectionControlHint::Default })
	{
		const bool bBranch = Control == MIR::ESelectionControlHint::DontFlatten;
		TCHAR const* const CaseName = bBranch ? TEXT("Scalar (Branch)") : TEXT("Scalar (Default)");
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, CaseName, [Control](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef Cases[] = { Em.Sin(U), Em.Cos(V), Em.Multiply(U, V) };
			const FValueRef Outputs[] = { Em.Switch(MakeSelector(Em), Cases, Em.Add(U, V), Control) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (!bTranslated)
		{
			continue;
		}

		if (bBranch)
		{
			TestTrue(FString::Printf(TEXT("%s: the cases print in order, each closed by a break, the default last:\n%s"), CaseName, *Code.Code),
				ContainsInOrder(Code.Code, { TEXT("BRANCH switch ("), TEXT("case 0:"), TEXT("break;"), TEXT("case 1:"), TEXT("break;"), TEXT("case 2:"), TEXT("break;"), TEXT("default:"), TEXT("break;") }));
		}
		else
		{
			TestTrue(FString::Printf(TEXT("%s: a switch without control attribute is printed:\n%s"), CaseName, *Code.Code),
				Code.Code.Contains(TEXT("switch (")) && !Code.Code.Contains(TEXT("BRANCH switch")));
			TestTrue(FString::Printf(TEXT("%s: the cases print in order, the default last:\n%s"), CaseName, *Code.Code),
				ContainsInOrder(Code.Switch, { TEXT("case 0:"), TEXT("case 1:"), TEXT("case 2:"), TEXT("default:") }));
		}
		TestEqual(FString::Printf(TEXT("%s: one break per case and one for the default:\n%s"), CaseName, *Code.Switch), CountOccurrences(Code.Switch, TEXT("break;")), 4);
		TestEqual(FString::Printf(TEXT("%s: one default:\n%s"), CaseName, *Code.Switch), CountOccurrences(Code.Switch, TEXT("default:")), 1);
	}

	// Two cases holding the same value print as two labels over one block.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("SharedCase"), [](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef A = Em.Sin(U);
			const FValueRef Cases[] = { A, Em.Cos(V), A };
			const FValueRef Outputs[] = { Em.Switch(MakeSelector(Em), Cases, Em.Add(U, V), MIR::ESelectionControlHint::DontFlatten) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (bTranslated)
		{
			TestTrue(FString::Printf(TEXT("SharedCase: both labels open one block, closed by one break before case 1:\n%s"), *Code.Switch),
				ContainsInOrder(Code.Switch, { TEXT("case 0:"), TEXT("case 2:"), TEXT("{"), TEXT("break;"), TEXT("case 1:") }));
			const int32 SharedStart = Code.Switch.Find(TEXT("case 2:"), ESearchCase::CaseSensitive);
			const int32 SecondStart = Code.Switch.Find(TEXT("case 1:"), ESearchCase::CaseSensitive);
			const FString SharedBody = SharedStart != INDEX_NONE && SecondStart > SharedStart ? Code.Switch.Mid(SharedStart, SecondStart - SharedStart) : FString();
			TestEqual(FString::Printf(TEXT("SharedCase: the shared block has one break:\n%s"), *Code.Switch), CountOccurrences(SharedBody, TEXT("break;")), 1);
			TestEqual(FString::Printf(TEXT("SharedCase: three blocks, three breaks:\n%s"), *Code.Switch), CountOccurrences(Code.Switch, TEXT("break;")), 3);
		}
	}

	// A case holding the default value prints no label, it takes the default block.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("CaseEqualsDefault"), [](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef D = Em.Add(U, V);
			const FValueRef Cases[] = { D, Em.Sin(U) };
			const FValueRef Outputs[] = { Em.Switch(MakeSelector(Em), Cases, D, MIR::ESelectionControlHint::DontFlatten) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (bTranslated)
		{
			TestEqual(FString::Printf(TEXT("CaseEqualsDefault: no label for the case holding the default:\n%s"), *Code.Switch), CountOccurrences(Code.Switch, TEXT("case 0:")), 0);
			TestEqual(FString::Printf(TEXT("CaseEqualsDefault: one label for the other case:\n%s"), *Code.Switch), CountOccurrences(Code.Switch, TEXT("case 1:")), 1);
			TestEqual(FString::Printf(TEXT("CaseEqualsDefault: one default:\n%s"), *Code.Switch), CountOccurrences(Code.Switch, TEXT("default:")), 1);
		}
	}

	// A MaterialAttributes result selected whole from calls of graph functions: the result is declared without an
	// initializer, and each call runs in its own case. The default is a call too: a composite leaving Optional attributes
	// unset while the calls set them all is an error, as it is for the arms of a branch.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("Aggregate"), [](FMaterialEmitter& Em)
		{
			MIR::FFunction* const First = BuildAttributesFunction(Em, TEXTVIEW("SwitchFirstLayer"), 0);
			MIR::FFunction* const Second = BuildAttributesFunction(Em, TEXTVIEW("SwitchSecondLayer"), 1);
			MIR::FFunction* const Fallback = BuildAttributesFunction(Em, TEXTVIEW("SwitchFallbackLayer"), 2);
			if (!First || !Second || !Fallback)
			{
				return;
			}
			const int32 BaseColorIndex = MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(MP_BaseColor);

			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef Cases[] = { Em.Call(First, { U }), Em.Call(Second, { U }) };
			const FValueRef Selected = Em.Switch(MakeSelector(Em), Cases, Em.Call(Fallback, { U }), MIR::ESelectionControlHint::DontFlatten);
			const FValueRef Outputs[] = { Em.Subscript(Selected, BaseColorIndex) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (bTranslated)
		{
			const FString Local = GetSwitchLocal(Code.Prefix);
			TestTrue(FString::Printf(TEXT("Aggregate: the result is declared without initializer right before the switch:\n%s"), *Code.Code),
				!Local.IsEmpty() && Code.Prefix.TrimEnd().EndsWith(FString::Printf(TEXT("FMaterialAttributes %s;"), *Local)));
			TestTrue(FString::Printf(TEXT("Aggregate: the first call runs in case 0:\n%s"), *Code.Switch), GetCaseBody(Code.Switch, TEXT("case 0:")).Contains(TEXT("SwitchFirstLayer(")));
			TestTrue(FString::Printf(TEXT("Aggregate: the second call runs in case 1:\n%s"), *Code.Switch), GetCaseBody(Code.Switch, TEXT("case 1:")).Contains(TEXT("SwitchSecondLayer(")));
			TestEqual(FString::Printf(TEXT("Aggregate: the first function is called once:\n%s"), *Code.Code), CountOccurrences(Code.Code, TEXT("SwitchFirstLayer(")), 1);
			TestEqual(FString::Printf(TEXT("Aggregate: the second function is called once:\n%s"), *Code.Code), CountOccurrences(Code.Code, TEXT("SwitchSecondLayer(")), 1);
			TestTrue(FString::Printf(TEXT("Aggregate: the default call runs in the default case:\n%s"), *Code.Switch), GetCaseBody(Code.Switch, TEXT("default:")).Contains(TEXT("SwitchFallbackLayer(")));
			TestEqual(FString::Printf(TEXT("Aggregate: the default function is called once:\n%s"), *Code.Code), CountOccurrences(Code.Code, TEXT("SwitchFallbackLayer(")), 1);
		}
	}

	// A tuple result: each live element local is assigned in each case.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("Tuple"), [](FMaterialEmitter& Em)
		{
			const FDynamicValues Values{ Em, Em.TexCoord(0) };
			const FValueRef U = Em.Subscript(Values.UV, 0);
			const FValueRef V = Em.Subscript(Values.UV, 1);
			const FValueRef Cases[] = { Em.Tuple(Values.B, Em.Sin(U)), Em.Tuple(Values.D, Em.Cos(V)) };
			const FValueRef Selected = Em.Switch(MakeSelector(Em), Cases, Em.Tuple(Em.Vector3(U, V, U), Em.Add(U, V)), MIR::ESelectionControlHint::DontFlatten);
			const FValueRef Outputs[] = { Em.Subscript(Selected, 0), Em.Subscript(Selected, 1) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (bTranslated)
		{
			for (TCHAR const* const Label : { TEXT("case 0:"), TEXT("case 1:"), TEXT("default:") })
			{
				const FString Body = GetCaseBody(Code.Switch, Label);
				TestEqual(FString::Printf(TEXT("Tuple: the float3 element is assigned in %s\n%s"), Label, *Code.Switch), CountMatches(Body, TEXT("_\\d+_0 = ")), 1);
				TestEqual(FString::Printf(TEXT("Tuple: the float element is assigned in %s\n%s"), Label, *Code.Switch), CountMatches(Body, TEXT("_\\d+_1 = ")), 1);
			}
		}
	}

	// A switch on the iteration index of a loop: the switch is in the loop body and closes before the loop phi is updated.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("InLoop"), [](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef Iteration = Em.LoopIterationValue(MIR::FType::MakeFloatScalar());
			const FValueRef Cases[] = { Em.Sin(Em.Multiply(Iteration, U)), Em.Cos(Em.Multiply(Iteration, V)) };
			const FValueRef Selected = Em.Switch(Em.LoopIterationIndex(Iteration), Cases, Em.Add(Iteration, U), MIR::ESelectionControlHint::DontFlatten);
			const FValueRef Outputs[] = { Em.Loop(Iteration, Em.ConstantFloat(0.0f), Em.ConstantInt(3), Em.Add(Iteration, Selected)) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		if (bTranslated)
		{
			const int32 LoopStart = Code.Code.Find(TEXT("for (int"), ESearchCase::CaseSensitive);
			const int32 SwitchStart = Code.Code.Find(TEXT("switch ("), ESearchCase::CaseSensitive);
			const int32 SwitchEnd = SwitchStart == INDEX_NONE ? INDEX_NONE : FindBlockEnd(Code.Code, SwitchStart);
			const int32 LoopEnd = LoopStart == INDEX_NONE ? INDEX_NONE : FindBlockEnd(Code.Code, LoopStart);
			TestTrue(FString::Printf(TEXT("InLoop: the switch is inside the loop:\n%s"), *Code.Code), LoopStart != INDEX_NONE && LoopStart < SwitchStart && SwitchEnd < LoopEnd);
			const FString AfterSwitch = SwitchEnd != INDEX_NONE && LoopEnd > SwitchEnd ? Code.Code.Mid(SwitchEnd + 1, LoopEnd - SwitchEnd - 1) : FString();
			TestTrue(FString::Printf(TEXT("InLoop: the loop phi is assigned after the switch closes:\n%s"), *Code.Code), AfterSwitch.Contains(TEXT(" = ")));
		}
	}

	// A pixel stage case sampling a texture with automatic mips is an error, whatever the control and even with a selector
	// that is the same in every pixel: the sample is placed in its case, which neighboring pixels may not all run.
	for (const MIR::ESelectionControlHint Control : { MIR::ESelectionControlHint::DontFlatten, MIR::ESelectionControlHint::Default })
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
		FTranslationTestHarness::AddTestOutput(*Material, [Control](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef Albedo = Em.TextureUniform(TEXT("SwitchAlbedo"), GEngine->DefaultTexture, SAMPLERTYPE_Color);
			const FValueRef Cases[] = { Em.TextureSample(Albedo, UV, false, {}), Em.Vector4(U, V, U, V) };
			const FValueRef Outputs[] = { Em.Switch(MakeSelector(Em), Cases, Em.Vector4(V, U, V, U), Control) };
			OutputFromPixelStage(Em, Outputs);
		});
		UMaterialExpressionTextureObject* const TextureObject = AddExpression<UMaterialExpressionTextureObject>(*Material);
		TextureObject->Texture = GEngine->DefaultTexture;
		TextureObject->AutoSetSampleType();
		Material->UpdateCachedExpressionData();

		FTranslation Translation{ TestShaderPlatform };
		TestFalse(TEXT("PixelCaseSample: a sample with automatic mips in a case does not translate"), Translation.Translate(*Material));
		TestTrue(FString::Printf(TEXT("PixelCaseSample: the error names the case of a switch: %s"), *FString::Join(Translation.Errors, TEXT(" | "))), Translation.HasError(TEXT("in a case of a switch")));
	}

	// A half arm and a full arm: the arm whose precision differs from the switch result is assigned through a local of its
	// own, not assigned straight to the result.
	{
		FTranslation Translation{ TestShaderPlatform };
		FSwitchCode Code;
		const bool bTranslated = TranslateSwitch(*this, TEXT("HalfPrecision"), [](FMaterialEmitter& Em)
		{
			const FValueRef UV = Em.TexCoord(0);
			const FValueRef U = Em.Subscript(UV, 0);
			const FValueRef V = Em.Subscript(UV, 1);
			const FValueRef Cases[] = { Em.PrecisionCast(Em.Sin(Em.Multiply(U, V)), MIR::EPrecisionFlags::HalfRequested), Em.Cos(Em.Add(U, V)) };
			const FValueRef Outputs[] = { Em.Switch(MakeSelector(Em), Cases, Em.Cos(Em.Multiply(U, V)), MIR::ESelectionControlHint::DontFlatten) };
			OutputFromPixelStage(Em, Outputs);
		}, Translation, Code);
		MIR::FSwitch const* const Switch = bTranslated ? FindRootSwitch(Translation.Module) : nullptr;
		if (bTranslated && TestNotNull(TEXT("HalfPrecision: the module holds a switch"), Switch))
		{
			const FString Local = GetSwitchLocal(Code.Prefix);
			TestFalse(FString::Printf(TEXT("HalfPrecision: the result is declared right before the switch:\n%s"), *Code.Code), Local.IsEmpty());

			const bool bSwitchHalf = Switch->HasFlags(MIR::EValueFlags::Analysis_Half);
			TCHAR const* const Labels[] = { TEXT("default:"), TEXT("case 0:"), TEXT("case 1:") };
			int32 NumOtherPrecision = 0;
			for (int32 UseIndex = MIR::FSwitch::DefaultUseIndex; UseIndex < Switch->GetUses().Num(); ++UseIndex)
			{
				if (Switch->GetUses()[UseIndex]->HasFlags(MIR::EValueFlags::Analysis_Half) == bSwitchHalf)
				{
					continue;
				}
				++NumOtherPrecision;
				TCHAR const* const Label = Labels[UseIndex - MIR::FSwitch::DefaultUseIndex];
				const FString Body = GetCaseBody(Code.Switch, Label);
				TestEqual(FString::Printf(TEXT("HalfPrecision: the arm of %s is assigned from its own local:\n%s"), Label, *Code.Code),
					CountMatches(Body, *FString::Printf(TEXT("%s = (\\w+\\()?_\\d+\\)?;"), *Local)), 1);
			}
			TestTrue(FString::Printf(TEXT("HalfPrecision: an arm has another precision than the result:\n%s"), *Code.Code), NumOtherPrecision > 0);
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
