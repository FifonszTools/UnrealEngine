// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MIR/Tests/MIRTestUtils.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Texture.h"
#include "Internationalization/Regex.h"
#include "MIR/MIRDebug.h"
#include "MIR/MIRModuleAnalyzer.h"
#include "MIR/Tests/MIRTestInterpreter.h"
#include "Misc/MemStack.h"
#include "GlobalBeginCompileShader.h"

namespace UE::MIRTests
{
	// The uniforms FTestEmitter declared in a module, by name, and the default value of each primitive one.
	struct FTestUniforms
	{
		TMap<FName, MIR::FValue*> PrimitiveUniforms;
		TMap<FName, MIR::FValue*> TextureUniforms;
		TMap<const MIR::FValue*, MIR::FValue*> Defaults;

		// The uniform table of the module, the one of its entry points.
		MIR::FUniformTableId Table;
	};

	// Returns an already declared uniform, notifying the frontend of the new emission.
	static MIR::FValueRef ReuseUniform(MIR::FEmitter& Em, MIR::FValue* Uniform)
	{
		Em.GetFrontend()->OnValueEmitted(Uniform);
		return Uniform;
	}

	MIR::FValueRef FTestEmitter::NamedPrimitiveUniform(FName Name, MIR::FValueRef DefaultConstant)
	{
		if (DefaultConstant.IsNullOrPoison())
		{
			return DefaultConstant;
		}

		FTestUniforms& TestUniforms = ModuleUserData().GetOrSetNew<FTestUniforms>();
		if (MIR::FValue* Uniform = TestUniforms.PrimitiveUniforms.FindRef(Name))
		{
			return ReuseUniform(*this, Uniform);
		}

		// The analysis allocates the uniform in the table of the entry points reading it, the one of the module.
		(void)GetUniformTable();
		MIR::FValueRef Uniform = PrimitiveUniform(DefaultConstant->Type);
		if (!Uniform.IsNullOrPoison())
		{
			TestUniforms.PrimitiveUniforms.Add(Name, Uniform);
			TestUniforms.Defaults.Add(Uniform, DefaultConstant);
		}
		return Uniform;
	}

	MIR::FValueRef FTestEmitter::TextureUniform(FName Name, UTexture* Texture, MIR::FType Type)
	{
		FTestUniforms& TestUniforms = ModuleUserData().GetOrSetNew<FTestUniforms>();
		if (MIR::FValue* Uniform = TestUniforms.TextureUniforms.FindRef(Name))
		{
			return ReuseUniform(*this, Uniform);
		}

		(void)GetUniformTable();
		MIR::FValueRef Uniform = MIR::FEmitter::TextureUniform(Type, Texture);
		if (!Uniform.IsNullOrPoison())
		{
			TestUniforms.TextureUniforms.Add(Name, Uniform);
		}
		return Uniform;
	}

	const MIR::FValue* FTestEmitter::GetUniformDefault(const MIR::FModule& Module, const MIR::FPrimitiveUniformRef* Uniform)
	{
		const FTestUniforms* TestUniforms = Module.UserData().Get<FTestUniforms>();
		check(TestUniforms);
		return TestUniforms->Defaults.FindChecked(Uniform);
	}

	FTestEmitter::FTestEmitter(const MIR::FEmitterParams& InParams, bool bInCompatibilityMode)
		: MIR::FEmitter(InParams)
	{
		bCompatibilityMode = bInCompatibilityMode;
		for (int32& EntryPointIndex : StageEntryPoints)
		{
			EntryPointIndex = INDEX_NONE;
		}
	}

	void FTestEmitter::Outputs(FStringView Name, TConstArrayView<MIR::FValueRef> Values, MIR::EStage Stage)
	{
		const int32 EntryPointIndex = GetStageEntryPoint(Stage);
		for (int32 Index = 0; Index < Values.Num(); ++Index)
		{
			if (Values[Index])
			{
				RootOutput(EntryPointIndex, FString::Printf(TEXT("%.*s%d"), Name.Len(), Name.GetData(), Index), Values[Index]);
			}
		}
	}

	int32 FTestEmitter::GetStageEntryPoint(MIR::EStage Stage)
	{
		int32& EntryPointIndex = StageEntryPoints[Stage];
		if (EntryPointIndex == INDEX_NONE)
		{
			EntryPointIndex = GetModule().AddEntryPoint(MIR::LexToString(Stage), Stage);
		}
		return EntryPointIndex;
	}

	MIR::FValueRef FTestEmitter::TestVertexInterpolator(MIR::FValueRef InVertexValue)
	{
		if (VertexInterpolatorsEntryPointIndex == INDEX_NONE)
		{
			VertexInterpolatorsEntryPointIndex = GetStageEntryPoint(MIR::Stage_Vertex);
		}
		return VertexInterpolator(InVertexValue);
	}

	MIR::FUniformTableId FTestEmitter::GetUniformTable()
	{
		FTestUniforms& TestUniforms = ModuleUserData().GetOrSetNew<FTestUniforms>();
		if (!TestUniforms.Table.IsValid())
		{
			TestUniforms.Table = GetModule().AddUniformTable(UniformTableSettings);
		}
		return TestUniforms.Table;
	}

	bool FTestModule::Build(bool bCompatibilityMode, TFunctionRef<void(FTestEmitter&)> BuildFunction)
	{
		FMemMark MemMark{ FMemStack::Get() };
		FTestErrorCollector ErrorCollector;
		{
			FTestEmitter Emitter{ { .Module = &Module, .Frontend = &ErrorCollector }, bCompatibilityMode };
			Emitter.UniformTableSettings = {
				.bDefaultUniformsHalf = bDefaultUniformsHalf,
				.bVertexStageUniformsFirst = UseMaterialVSUniformBuffer(),
				.bPadUniforms = FDataDrivenShaderPlatformInfo::GetPreferPaddedUniformBufferLayout(ShaderPlatform),
			};
			UniformTable = Emitter.GetUniformTable();
			BuildFunction(Emitter);
		}

		bool bSucceeded = ErrorCollector.Errors.IsEmpty();
		if (bSucceeded)
		{
			const MIR::FModuleAnalysisParams AnalysisParams{
				.Module = &Module,
				.Frontend = &ErrorCollector,
				.NumVertexInterpolatorSlotsPerPage = 2,
				.MaxNumVertexInterpolatorPages = 16,
			};
			bSucceeded = MIR::AnalyzeModule(AnalysisParams, AnalysisResult);
		}

		Errors.Append(MoveTemp(ErrorCollector.Errors));
		if (!bSucceeded && Errors.IsEmpty())
		{
			Errors.Add(TEXT("The module failed without reporting an error."));
		}
		return bSucceeded;
	}

	bool FTestModule::BuildOrError(FAutomationTestBase& Test, bool bCompatibilityMode, TFunctionRef<void(FTestEmitter&)> BuildFunction)
	{
		if (Build(bCompatibilityMode, BuildFunction))
		{
			return true;
		}
		Test.AddError(FString::Printf(TEXT("The module failed: %s"), *FString::Join(Errors, TEXT(" | "))));
		return false;
	}

	bool FTestModule::HasError(const TCHAR* Text) const
	{
		return Errors.ContainsByPredicate([Text](const FString& Error)
		{
			return Error.Contains(Text, ESearchCase::CaseSensitive);
		});
	}

	FString FTestModule::Dump() const
	{
		return MIR::DebugDumpIR(TEXTVIEW("Test"), Module, &AnalysisResult);
	}

	// A type token is the hash of the type's name without a class or struct keyword, the same in every module. The type
	// token tests of Engine check the same.
	static_assert(MIR::GetTypeToken<FTestInputExtern>() == MIR::HashTypeName("UE::MIRTests::FTestInputExtern"));

	MIR::FValueRef EmitTestInputFromMaterialBuild(MIR::FEmitter& Em)
	{
		return Em.Extern<FTestInputExtern>({});
	}

	void SetTestUserDataFromMaterialBuild(MIR::FUserData& UserData, int32 Value)
	{
		UserData.Set(FTestUserData{ Value });
	}

	MIR::FValueRef CallTestFunction(FTestEmitter& Em, bool bPure, MIR::FValueRef Argument, TCHAR const* InName)
	{
		MIR::FFunctionHLSLDesc Desc;
		Desc.Name = InName ? InName : (bPure ? PureTestFunctionName : TestFunctionName);
		Desc.ReturnType = MIR::FType::MakeFloatScalar();
		Desc.Code = TEXTVIEW("return 1.0f;");
		Desc.bPure = bPure;
		if (!Argument)
		{
			return Em.Call(Em.FunctionHLSL(Desc), {});
		}
		verify(Desc.PushInputOnlyParameter(TEXT("X"), Argument->Type));
		return Em.Call(Em.FunctionHLSL(Desc), { Argument });
	}

	bool FEffectsModule::Run(FAutomationTestBase& AutomationTest, bool bCompatibilityMode, TFunctionRef<MIR::FValueRef(FTestEmitter&)> Build)
	{
		const bool bBuilt = Test.BuildOrError(AutomationTest, bCompatibilityMode, [this, &Build](FTestEmitter& Em)
		{
			const MIR::FValueRef Output = Build(Em);
			EntryPointIndex = Em.GetStageEntryPoint(MIR::Stage_Pixel);
			Em.RootOutput(EntryPointIndex, TEXT("EffectsTest"), Output);
		});
		if (!bBuilt)
		{
			return false;
		}

		FInterpreter Interpreter{ Test.Module, EntryPointIndex };
		Interpreter.GetUniformDefault = [this](MIR::FPrimitiveUniformRef const* Uniform) { return FTestEmitter::GetUniformDefault(Test.Module, Uniform); };
		FString InterpreterError;
		if (!Interpreter.Run(Value, InterpreterError))
		{
			AutomationTest.AddError(InterpreterError);
			return false;
		}
		NumRuns = Interpreter.GetNumRuns();
		return true;
	}

	int32 CountOccurrences(const FString& Text, const FString& Needle)
	{
		int32 Count = 0;
		for (int32 Index = Text.Find(Needle, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Text.Find(Needle, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + Needle.Len()))
		{
			++Count;
		}
		return Count;
	}

	bool ContainsInOrder(const FString& Text, TConstArrayView<const TCHAR*> Parts)
	{
		int32 SearchPosition = 0;
		for (const TCHAR* Part : Parts)
		{
			SearchPosition = Text.Find(Part, ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchPosition);
			if (SearchPosition == INDEX_NONE)
			{
				return false;
			}
			++SearchPosition;
		}
		return true;
	}

	int32 CountMatches(const FString& Text, const TCHAR* Pattern)
	{
		FRegexMatcher Matcher(FRegexPattern(Pattern), Text);
		int32 Count = 0;
		while (Matcher.FindNext())
		{
			++Count;
		}
		return Count;
	}

	const MIR::FAggregate* GetTestAggregate()
	{
		static MIR::FAggregateAttribute Attributes[] = {
			{ .Name = FName("Color"), .Type = MIR::FType::MakeFloatVector(3) },
			{ .Name = FName("Weight"), .Type = MIR::FType::MakeFloatScalar() },
		};
		static const MIR::FAggregate Aggregate = MIR::FAggregate::Declare(FName("TupleTestStruct"), Attributes);
		return &Aggregate;
	}

	bool TestDump(FAutomationTestBase& Test, const TCHAR* What, bool bHolds, const FString& Dump)
	{
		if (!Test.TestTrue(What, bHolds))
		{
			Test.AddInfo(FString::Printf(TEXT("Dump:\n%s"), *Dump));
			return false;
		}
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
