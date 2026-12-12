// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Containers/UnrealString.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRExtern.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRModuleAnalyzer.h"
#include "MIR/MIRTypes.h"
#include "MIR/MIRUserData.h"
#include "MIR/MIRValues.h"
#include "RHIShaderPlatform.h"
#include "Templates/Function.h"

#define UE_API MATERIALBUILD_API

// Helpers shared by the tests of the MIR core.
namespace UE::MIRTests
{
	// A dynamic float2 input with analytical derivatives, like a texture coordinate, so the values derived from it are
	// neither constant nor uniform.
	struct FTestInputExtern
	{
		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name = TEXT("TestInput"),
				.Type = MIR::FType::MakeFloatVector(2),
				.Flags = MIR::EExternFlags::Inline | MIR::EExternFlags::Pure,
			};
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
			Printer << TEXT("TestInput") << MIR::ExternTag_DD << TEXT("()");
		}
	};

	// User data that MaterialBuild's code sets for the type token tests of other modules to read back.
	struct FTestUserData
	{
		int32 Value = 0;
	};

	// Emits FTestInputExtern from MaterialBuild's code, for tests in other modules checking that the extern they emit for
	// the same definition merges with it (see MIR::GetTypeToken).
	UE_API MIR::FValueRef EmitTestInputFromMaterialBuild(MIR::FEmitter& Em);

	// Sets FTestUserData to Value in UserData from MaterialBuild's code, for tests in other modules reading it back.
	UE_API void SetTestUserDataFromMaterialBuild(MIR::FUserData& UserData, int32 Value);

	// A core emitter following the compatibility or the standard semantics, which outputs values from one entry point
	// per stage.
	struct FTestEmitter : MIR::FEmitter
	{
		UE_API FTestEmitter(const MIR::FEmitterParams& InParams, bool bInCompatibilityMode);

		// Returns the input FTestInputExtern emits.
		MIR::FValueRef TestInput() { return Extern<FTestInputExtern>({}); }

		// Returns the primitive uniform of the given name, declared on first use with DefaultConstant as its default value.
		UE_API MIR::FValueRef NamedPrimitiveUniform(FName Name, MIR::FValueRef DefaultConstant);

		// Returns the texture uniform of the given name, declared on first use bound to Texture.
		UE_API MIR::FValueRef TextureUniform(FName Name, UTexture* Texture, MIR::FType Type);

		// Returns the default value of a named primitive uniform.
		UE_API static const MIR::FValue* GetUniformDefault(const MIR::FModule& Module, const MIR::FPrimitiveUniformRef* Uniform);

		// Outputs each value as "<Name><Index>" from the entry point of the given stage, skipping null ones.
		UE_API void Outputs(FStringView Name, TConstArrayView<MIR::FValueRef> Values, MIR::EStage Stage = MIR::Stage_Pixel);

		// Returns the entry point of the given stage, adding it on first use.
		UE_API int32 GetStageEntryPoint(MIR::EStage Stage);

		// Returns VertexInterpolator(InVertexValue), with the interpolator writes evaluated in the vertex stage entry point.
		MIR::FValueRef TestVertexInterpolator(MIR::FValueRef InVertexValue);

		// Returns the uniform table of the module, the one its entry points read their uniforms from unless told otherwise,
		// adding it with UniformTableSettings on first use.
		UE_API MIR::FUniformTableId GetUniformTable();

		MIR::FUniformTableSettings UniformTableSettings;

	private:
		int32 StageEntryPoints[MIR::NumStages];
	};

	struct FTestErrorCollector : MIR::FNullFrontend
	{
		TArray<FString> Errors;

		virtual void ReportError(FStringView Message, const MIR::FValue* Value, uint32 ReportIndex) override
		{
			Errors.Emplace(Message);
		}
	};

	// A module built with FTestEmitter and analyzed, collecting error messages.
	struct FTestModule
	{
		explicit FTestModule(EShaderPlatform InShaderPlatform = GMaxRHIShaderPlatform)
			: ShaderPlatform(InShaderPlatform)
		{
		}

		UE_NONCOPYABLE(FTestModule);

		// The shader platform the module is analyzed for.
		const EShaderPlatform ShaderPlatform;

		// Optional setting, read by Build.
		bool bDefaultUniformsHalf = false;

		MIR::FModule Module;

		// The uniform table of the module, the one its entry points read their uniforms from unless told otherwise. Set by
		// Build.
		MIR::FUniformTableId UniformTable;

		// What the analysis of the module produced.
		MIR::FModuleAnalysisResult AnalysisResult;

		// The messages of the errors the module reported.
		TArray<FString> Errors;

		// Builds the module with BuildFunction, then analyzes it unless building reported an error. Returns whether both
		// succeeded, Errors is never empty otherwise.
		UE_API bool Build(bool bCompatibilityMode, TFunctionRef<void(FTestEmitter&)> BuildFunction);

		// Builds, reporting a failure as a test error.
		UE_API bool BuildOrError(FAutomationTestBase& Test, bool bCompatibilityMode, TFunctionRef<void(FTestEmitter&)> BuildFunction);

		// Returns whether an error contains Text.
		UE_API bool HasError(const TCHAR* Text) const;

		// Returns the debug dump of the module, see MIR::DebugDumpIR.
		UE_API FString Dump() const;
	};

	inline constexpr TCHAR const* TestFunctionName = TEXT("LoopTestFunction");
	inline constexpr TCHAR const* PureTestFunctionName = TEXT("LoopTestPureFunction");

	// Calls a user HLSL function returning a float, impure unless bPure, whose runs the interpreter counts. It takes
	// Argument if set. The function is named InName if set, TestFunctionName or PureTestFunctionName otherwise, so that a
	// test can count the runs of several distinct functions.
	UE_API MIR::FValueRef CallTestFunction(FTestEmitter& Em, bool bPure = false, MIR::FValueRef Argument = {}, TCHAR const* InName = nullptr);

	// A float to float extern with the given flags, named after them.
	struct FEffectTestExtern
	{
		MIR::EExternFlags Flags;

		static TCHAR const* GetName(MIR::EExternFlags InFlags)
		{
			return EnumHasAnyFlags(InFlags, MIR::EExternFlags::Pure) ? TEXT("PureTestExtern") : TEXT("TestExtern");
		}

		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name = GetName(Flags),
				.Type = MIR::FType::MakeFloatScalar(),
				.Flags = MIR::EExternFlags::ZeroDifferentials | Flags,
			};
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
			Printer << TEXTVIEW("EffectTest($0)");
		}
	};

	inline MIR::FValueRef EffectExtern(FTestEmitter& Em, MIR::EExternFlags Flags, MIR::FValueRef Argument)
	{
		return Em.Extern<FEffectTestExtern>({ Flags }, Argument);
	}

	// A module outputting one value from its pixel entry point, analyzed and run through the interpreter.
	struct FEffectsModule
	{
		FTestModule Test;
		int32 EntryPointIndex = INDEX_NONE;

		TArray<double> Value;

		// How many times each user function and extern ran, by name.
		TMap<FString, int32> NumRuns;

		// Builds, analyzes and runs the module outputting the value Build returns. Failing is a test error.
		UE_API bool Run(FAutomationTestBase& AutomationTest, bool bCompatibilityMode, TFunctionRef<MIR::FValueRef(FTestEmitter&)> Build);

		MIR::FBlock const* GetBlock(MIR::FValueRef Instr) const
		{
			return MIR::AsInstruction(Instr.Value)->Linkage[EntryPointIndex].Block;
		}
	};

	// Returns the number of occurrences of Needle in Text.
	UE_API int32 CountOccurrences(const FString& Text, const FString& Needle);

	// Returns whether each of Parts is found in Text after the previous one.
	UE_API bool ContainsInOrder(const FString& Text, TConstArrayView<const TCHAR*> Parts);

	// Returns the number of matches of the regular expression Pattern in Text.
	UE_API int32 CountMatches(const FString& Text, const TCHAR* Pattern);

	// Checks that a property of a module dump holds, logging the dump otherwise. Returns whether it holds.
	UE_API bool TestDump(FAutomationTestBase& Test, const TCHAR* What, bool bHolds, const FString& Dump);

	inline MIR::FType Float(int32 NumComponents)
	{
		return MIR::FType::MakeFloatVector(NumComponents);
	}

	// A side effect emitting no code.
	struct FTupleTestEffectExtern
	{
		MIR::FExternInfo GetInfo() const
		{
			return {
				.Name = TEXT("TupleTestEffect"),
				.Type = MIR::FType::MakeVoid(),
				.Flags = MIR::EExternFlags::ZeroDifferentials,
			};
		}

		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const
		{
		}
	};

	// An aggregate the tests hold in tuples, with a float3 Color and a float Weight.
	inline const MIR::FAggregate* GetTestAggregate()
	{
		static MIR::FAggregateAttribute Attributes[] = {
			{ .Name = FName("Color"), .Type = MIR::FType::MakeFloatVector(3) },
			{ .Name = FName("Weight"), .Type = MIR::FType::MakeFloatScalar() },
		};
		static const MIR::FAggregate Aggregate = MIR::FAggregate::Declare(FName("TupleTestStruct"), Attributes);
		return &Aggregate;
	}

	// Values the tests build tuples from, derived from a dynamic float2 so they are neither constant nor uniform.
	struct FDynamicValues
	{
		MIR::FValueRef UV;        // float2
		MIR::FValueRef Condition; // bool
		MIR::FValueRef A;         // float2
		MIR::FValueRef B;         // float3
		MIR::FValueRef C;         // float2
		MIR::FValueRef D;         // float3

		FDynamicValues(MIR::FEmitter& Em, MIR::FValueRef InUV)
			: UV(InUV)
		{
			const MIR::FValueRef U = Em.Subscript(UV, 0);
			const MIR::FValueRef V = Em.Subscript(UV, 1);
			Condition = Em.LessThan(U, Em.ConstantFloat(0.5f));
			A = Em.Sin(UV);
			B = Em.Vector3(Em.Sin(U), Em.Cos(V), Em.Multiply(U, V));
			C = Em.Cos(UV);
			D = Em.Vector3(Em.Cos(U), Em.Sin(V), Em.Add(U, V));
		}
	};
}

#undef UE_API

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
