// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRModule.h"
#include "MIR/Tests/MIRTestUtils.h"
#include "MIR/MIRValues.h"
#include "RenderUtils.h"

// Tuples through the material translator: custom outputs and HLSL lowering. No material expression emits tuples, so the
// tests emit them from a test custom output. How MIR builds and analyzes tuples is tested by the MIR core, see
// MIRTupleTests.cpp.
namespace UE::TupleTranslationTests
{

using namespace UE::MaterialTranslationTests;
using namespace UE::MIRTests;
using MIR::FType;
using MIR::FValueRef;

static constexpr EShaderPlatform TestShaderPlatform = SP_PCD3D_SM6;

struct FHLSLCase
{
	const TCHAR* Name;
	TFunction<void(FMaterialEmitter&)> Build;

	// The code the custom outputs add to the pixel material inputs, see GetCustomOutputCode.
	const TCHAR* Expected;
};

// Returns the code of the pixel material inputs after the material outputs, which computes the custom outputs.
static FString GetCustomOutputCode(const FTranslation& Translation)
{
	const FString* Code = Translation.ShaderParameters.Find(TEXT("calc_pixel_material_inputs_other_inputs"));
	if (!Code)
	{
		return FString();
	}
	const int32 LastMaterialOutput = Code->Find(TEXT("PixelMaterialInputs."), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
	const int32 End = LastMaterialOutput == INDEX_NONE ? INDEX_NONE : Code->Find(TEXT("\n\t\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, LastMaterialOutput);
	return End == INDEX_NONE ? FString() : Code->Mid(End + 3);
}

// Each case emits its tuples in a material of its own, so the values of other cases don't change what is live.
static TArray<FHLSLCase> MakeHLSLCases()
{
	TArray<FHLSLCase> Cases;

	// Both elements of a branched tuple are live.
	Cases.Add({ TEXT("TupleFull"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Tuple = Em.Branch(Values.Condition, Em.Tuple(Values.B, Values.A), Em.Tuple(Values.D, Values.C));
		const FValueRef Outputs[] = { Em.Subscript(Tuple, 0), Em.Subscript(Tuple, 1) };
		Em.SetCustomOutputs(TEXTVIEW("TupleFull"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tbool _5 = (_4.x < 0.50000000f);\n")
		TEXT("\tfloat3 _6_0;\n")
		TEXT("\tfloat2 _6_1;\n")
		TEXT("\tif (_5)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat _7 = sin(_4.x);\n")
		TEXT("\t\tfloat _8 = cos(_4.y);\n")
		TEXT("\t\tfloat _9 = (_4.x * _4.y);\n")
		TEXT("\t\tfloat3 _10 = float3(_7, _8, _9);\n")
		TEXT("\t\tfloat2 _11 = sin(_4);\n")
		TEXT("\t\t_6_0 = _10;\n")
		TEXT("\t\t_6_1 = _11;\n")
		TEXT("\t}\n")
		TEXT("\telse\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat _7 = cos(_4.x);\n")
		TEXT("\t\tfloat _8 = sin(_4.y);\n")
		TEXT("\t\tfloat _9 = (_4.x + _4.y);\n")
		TEXT("\t\tfloat3 _10 = float3(_7, _8, _9);\n")
		TEXT("\t\tfloat2 _11 = cos(_4);\n")
		TEXT("\t\t_6_0 = _10;\n")
		TEXT("\t\t_6_1 = _11;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleFull0 = _6_0;\n")
		TEXT("\tParameters.TupleFull1 = _6_1;\n")
		TEXT("\t") });

	// Only the second element is live: the first gets neither a local nor assignments.
	Cases.Add({ TEXT("TuplePartial"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Tuple = Em.Branch(Values.Condition, Em.Tuple(Values.B, Values.A), Em.Tuple(Values.D, Values.C));
		const FValueRef Outputs[] = { Em.Subscript(Tuple, 1) };
		Em.SetCustomOutputs(TEXTVIEW("TuplePartial"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tbool _5 = (_4.x < 0.50000000f);\n")
		TEXT("\tfloat2 _6_1;\n")
		TEXT("\tif (_5)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = sin(_4);\n")
		TEXT("\t\t_6_1 = _7;\n")
		TEXT("\t}\n")
		TEXT("\telse\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = cos(_4);\n")
		TEXT("\t\t_6_1 = _7;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TuplePartial0 = _6_1;\n")
		TEXT("\t") });

	// A side effect passes only the read elements of a tuple through: the others get no local.
	Cases.Add({ TEXT("TupleSideEffect"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Tuple = Em.Branch(Values.Condition, Em.Tuple(Values.B, Values.A), Em.Tuple(Values.D, Values.C));
		const FValueRef Wrapped = Em.SideEffect(Tuple, Em.Extern<FTupleTestEffectExtern>({}));
		const FValueRef Outputs[] = { Em.Subscript(Wrapped, 1) };
		Em.SetCustomOutputs(TEXTVIEW("TupleSideEffect"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tbool _5 = (_4.x < 0.50000000f);\n")
		TEXT("\tfloat2 _6_1;\n")
		TEXT("\tif (_5)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = sin(_4);\n")
		TEXT("\t\t_6_1 = _7;\n")
		TEXT("\t}\n")
		TEXT("\telse\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = cos(_4);\n")
		TEXT("\t\t_6_1 = _7;\n")
		TEXT("\t}\n")
		TEXT("\t\n")
		TEXT("\tParameters.TupleSideEffect0 = _6_1;\n")
		TEXT("\t") });

	// A side effect around a tuple stage switch: the tuples are composites of values with locals, so the read element is
	// read straight from them.
	Cases.Add({ TEXT("TupleStageSideEffect"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef VertexTuple = Em.Tuple(Values.B, Values.A);
		const FValueRef PixelTuple = Em.Tuple(Values.D, Values.C);
		const FValueRef PerStage = Em.StageSwitch(VertexTuple->Type, VertexTuple, PixelTuple, PixelTuple);
		const FValueRef Wrapped = Em.SideEffect(PerStage, Em.Extern<FTupleTestEffectExtern>({}));
		const FValueRef Outputs[] = { Em.Subscript(Wrapped, 0) };
		Em.SetCustomOutputs(TEXTVIEW("TupleStageSideEffect"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tfloat _5 = cos(_4.x);\n")
		TEXT("\tfloat _6 = sin(_4.y);\n")
		TEXT("\tfloat _7 = (_4.x + _4.y);\n")
		TEXT("\tfloat3 _8 = float3(_5, _6, _7);\n")
		TEXT("\tParameters.TupleStageSideEffect0 = _8;\n")
		TEXT("\t") });

	// A half element is read at full precision: the tuple keeps a full precision local for it.
	Cases.Add({ TEXT("TupleStageHalfElement"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef VertexTuple = Em.Tuple(Em.PrecisionCast(Em.Multiply(Values.B, Values.B), MIR::EPrecisionFlags::HalfRequested), Values.A);
		const FValueRef PixelTuple = Em.Tuple(Em.PrecisionCast(Em.Multiply(Values.D, Values.D), MIR::EPrecisionFlags::HalfRequested), Values.C);
		const FValueRef PerStage = Em.StageSwitch(VertexTuple->Type, VertexTuple, PixelTuple, PixelTuple);
		const FValueRef Wrapped = Em.SideEffect(PerStage, Em.Extern<FTupleTestEffectExtern>({}));
		const FValueRef Outputs[] = { Em.Subscript(Wrapped, 0) };
		Em.SetCustomOutputs(TEXTVIEW("TupleStageHalfElement"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tfloat _5 = cos(_4.x);\n")
		TEXT("\tfloat _6 = sin(_4.y);\n")
		TEXT("\tfloat _7 = (_4.x + _4.y);\n")
		TEXT("\tfloat3 _8 = float3(_5, _6, _7);\n")
		TEXT("\tfloat3 _9 = (_8 * _8);\n")
		TEXT("\tMaterialFloat3 _10 = _9;\n")
		TEXT("\tfloat3 _11_0;\n")
		TEXT("\t_11_0 = _10;\n")
		TEXT("\tParameters.TupleStageHalfElement0 = _11_0;\n")
		TEXT("\t") });

	// Nested branches, a shared element, mixed scalar kinds, and a tuple used in the pixel and vertex stages.
	Cases.Add({ TEXT("TupleNested"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef OuterCondition = Em.LessThan(Em.Subscript(Values.UV, 1), Em.ConstantFloat(0.25f));
		const FValueRef Index = Em.Cast(Em.Multiply(Em.Subscript(Values.UV, 0), Em.ConstantFloat(8.0f)), FType::MakeIntScalar());
		const FValueRef Inner = Em.Branch(Values.Condition, Em.Tuple(Values.B, Index, Values.A), Em.Tuple(Values.D, Em.ConstantInt(1), Values.A));
		const FValueRef Outer = Em.Branch(OuterCondition, Inner, Em.Tuple(Values.B, Em.ConstantInt(2), Values.C));
		const FValueRef PixelOutputs[] = { Em.Subscript(Outer, 0), Em.Cast(Em.Subscript(Outer, 1), FType::MakeFloatScalar()), Em.Subscript(Outer, 2) };
		Em.SetCustomOutputs(TEXTVIEW("TupleNested"), PixelOutputs, EMaterialOutputFrequency::PerPixel);
		const FValueRef VertexOutputs[] = { Em.Subscript(Outer, 2) };
		Em.SetCustomOutputs(TEXTVIEW("TupleNestedVertex"), VertexOutputs, EMaterialOutputFrequency::PerVertex);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tbool _5 = (_4.y < 0.25000000f);\n")
		TEXT("\tfloat _6 = sin(_4.x);\n")
		TEXT("\tfloat _7 = cos(_4.y);\n")
		TEXT("\tfloat _8 = (_4.x * _4.y);\n")
		TEXT("\tfloat3 _9 = float3(_6, _7, _8);\n")
		TEXT("\tfloat3 _10_0;\n")
		TEXT("\tint _10_1;\n")
		TEXT("\tfloat2 _10_2;\n")
		TEXT("\tif (_5)\n")
		TEXT("\t{\n")
		TEXT("\t\tbool _11 = (_4.x < 0.50000000f);\n")
		TEXT("\t\tfloat3 _12_0;\n")
		TEXT("\t\tint _12_1;\n")
		TEXT("\t\tif (_11)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tfloat _13 = (_4.x * 8.0000000f);\n")
		TEXT("\t\t\t_12_0 = _9;\n")
		TEXT("\t\t\t_12_1 = int(_13);\n")
		TEXT("\t\t}\n")
		TEXT("\t\telse\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tfloat _13 = cos(_4.x);\n")
		TEXT("\t\t\tfloat _14 = sin(_4.y);\n")
		TEXT("\t\t\tfloat _15 = (_4.x + _4.y);\n")
		TEXT("\t\t\tfloat3 _16 = float3(_13, _14, _15);\n")
		TEXT("\t\t\t_12_0 = _16;\n")
		TEXT("\t\t\t_12_1 = 1;\n")
		TEXT("\t\t}\n")
		TEXT("\t\tfloat2 _13 = sin(_4);\n")
		TEXT("\t\t_10_0 = _12_0;\n")
		TEXT("\t\t_10_1 = _12_1;\n")
		TEXT("\t\t_10_2 = _13;\n")
		TEXT("\t}\n")
		TEXT("\telse\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _11 = cos(_4);\n")
		TEXT("\t\t_10_0 = _9;\n")
		TEXT("\t\t_10_1 = 2;\n")
		TEXT("\t\t_10_2 = _11;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleNested0 = _10_0;\n")
		TEXT("\tParameters.TupleNested1 = float(_10_1);\n")
		TEXT("\tParameters.TupleNested2 = _10_2;\n")
		TEXT("\t") });

	// A branched tuple holding a tuple and an aggregate: the inner tuple gets a local per element, the aggregate one local.
	Cases.Add({ TEXT("TupleNesting"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef U = Em.Subscript(Values.UV, 0);
		const FValueRef TrueStructElements[] = { Values.B, U };
		const FValueRef FalseStructElements[] = { Values.D, Em.Subscript(Values.UV, 1) };
		const FValueRef True = Em.Tuple(Em.Tuple(Values.A, U), Em.Aggregate(GetTestAggregate(), {}, TrueStructElements));
		const FValueRef False = Em.Tuple(Em.Tuple(Values.C, Em.Cos(U)), Em.Aggregate(GetTestAggregate(), {}, FalseStructElements));
		const FValueRef Tuple = Em.Branch(Values.Condition, True, False);
		const FValueRef Inner = Em.Subscript(Tuple, 0);
		const FValueRef Outputs[] = { Em.Subscript(Inner, 0), Em.Subscript(Inner, 1), Em.Subscript(Em.Subscript(Tuple, 1), 0) };
		Em.SetCustomOutputs(TEXTVIEW("TupleNesting"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tbool _5 = (_4.x < 0.50000000f);\n")
		TEXT("\tfloat2 _6_0_0;\n")
		TEXT("\tfloat _6_0_1;\n")
		TEXT("\tFTupleTestStruct _6_1;\n")
		TEXT("\tif (_5)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = sin(_4);\n")
		TEXT("\t\tfloat2 _8_0;\n")
		TEXT("\t\tfloat _8_1;\n")
		TEXT("\t\t_8_0 = _7;\n")
		TEXT("\t\t_8_1 = _4.x;\n")
		TEXT("\t\tfloat _9 = sin(_4.x);\n")
		TEXT("\t\tfloat _10 = cos(_4.y);\n")
		TEXT("\t\tfloat _11 = (_4.x * _4.y);\n")
		TEXT("\t\tfloat3 _12 = float3(_9, _10, _11);\n")
		TEXT("\t\tFTupleTestStruct _13;\n")
		TEXT("\t\t_13.Color = _12;\n")
		TEXT("\t\t_6_0_0 = _8_0;\n")
		TEXT("\t\t_6_0_1 = _8_1;\n")
		TEXT("\t\t_6_1 = _13;\n")
		TEXT("\t}\n")
		TEXT("\telse\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _7 = cos(_4);\n")
		TEXT("\t\tfloat _8 = cos(_4.x);\n")
		TEXT("\t\tfloat _9 = sin(_4.y);\n")
		TEXT("\t\tfloat _10 = (_4.x + _4.y);\n")
		TEXT("\t\tfloat3 _11 = float3(_8, _9, _10);\n")
		TEXT("\t\tFTupleTestStruct _12;\n")
		TEXT("\t\t_12.Color = _11;\n")
		TEXT("\t\t_6_0_0 = _7;\n")
		TEXT("\t\t_6_0_1 = _8;\n")
		TEXT("\t\t_6_1 = _12;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleNesting0 = _6_0_0;\n")
		TEXT("\tParameters.TupleNesting1 = _6_0_1;\n")
		TEXT("\tParameters.TupleNesting2 = _6_1.Color;\n")
		TEXT("\t") });

	// A loop over a tuple holding a tuple and an aggregate, with an exit condition. The weight only feeds the iterations,
	// yet its element gets a local, while the second counter only feeds itself and gets none.
	Cases.Add({ TEXT("TupleLoop"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef InitStructElements[] = { Values.D, Em.ConstantFloat(1.0f) };
		const FValueRef Init = Em.Tuple(Em.ConstantZero(Float(2)), Em.ConstantFloat(1.0f), Em.Tuple(Em.ConstantFloat(0.0f), Em.ConstantFloat(0.0f)), Em.Aggregate(GetTestAggregate(), {}, InitStructElements));
		const FValueRef Iteration = Em.LoopIterationValue(Init->Type);

		const FValueRef Sum = Em.Subscript(Iteration, 0);
		const FValueRef Weight = Em.Subscript(Iteration, 1);
		const FValueRef Counters = Em.Subscript(Iteration, 2);
		const FValueRef Struct = Em.Subscript(Iteration, 3);
		const FValueRef NextStructElements[] = { Em.Add(Em.Subscript(Struct, 0), Values.B), Weight };
		const FValueRef Next = Em.Tuple(
			Em.Add(Sum, Em.Multiply(Values.A, Weight)),
			Em.Multiply(Weight, Em.ConstantFloat(0.5f)),
			Em.Tuple(Em.Add(Em.Subscript(Counters, 0), Em.ConstantFloat(1.0f)), Em.Add(Em.Subscript(Counters, 1), Weight)),
			Em.Aggregate(GetTestAggregate(), {}, NextStructElements));
		const FValueRef Condition = Em.GreaterThan(Em.Subscript(Sum, 0), Em.ConstantFloat(0.25f));

		const FValueRef Loop = Em.Loop(Iteration, Init, Em.ConstantInt(4), Next, Condition);
		const FValueRef Outputs[] = { Em.Subscript(Loop, 0), Em.Subscript(Em.Subscript(Loop, 2), 0), Em.Subscript(Em.Subscript(Loop, 3), 0) };
		Em.SetCustomOutputs(TEXTVIEW("TupleLoop"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tfloat _5 = cos(_4.x);\n")
		TEXT("\tfloat _6 = sin(_4.y);\n")
		TEXT("\tfloat _7 = (_4.x + _4.y);\n")
		TEXT("\tfloat3 _8 = float3(_5, _6, _7);\n")
		TEXT("\tFTupleTestStruct _9;\n")
		TEXT("\t_9.Color = _8;\n")
		TEXT("\tfloat2 _10 = sin(_4);\n")
		TEXT("\tfloat _11 = sin(_4.x);\n")
		TEXT("\tfloat _12 = cos(_4.y);\n")
		TEXT("\tfloat _13 = (_4.x * _4.y);\n")
		TEXT("\tfloat3 _14 = float3(_11, _12, _13);\n")
		TEXT("\tfloat2 _15_0;\n")
		TEXT("\tfloat _15_1;\n")
		TEXT("\tfloat _15_2_0;\n")
		TEXT("\tFTupleTestStruct _15_3;\n")
		TEXT("\t_15_0 = (float2)0.0000000f;\n")
		TEXT("\t_15_1 = 1.0000000f;\n")
		TEXT("\t_15_2_0 = 0.0000000f;\n")
		TEXT("\t_15_3 = _9;\n")
		TEXT("\tfor (int _i15 = 0; _i15 < 4; ++_i15)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _16 = (float2)_15_1;\n")
		TEXT("\t\tfloat2 _17 = (_10 * _16);\n")
		TEXT("\t\tfloat2 _18 = (_15_0 + _17);\n")
		TEXT("\t\tfloat _19 = (_15_1 * 0.50000000f);\n")
		TEXT("\t\tfloat _20 = (_15_2_0 + 1.0000000f);\n")
		TEXT("\t\tfloat3 _21 = (_15_3.Color + _14);\n")
		TEXT("\t\tFTupleTestStruct _22;\n")
		TEXT("\t\t_22.Color = _21;\n")
		TEXT("\t\tbool _23 = (_15_0.x > 0.25000000f);\n")
		TEXT("\t\tbool _c15 = _23;\n")
		TEXT("\t\t_15_0 = _18;\n")
		TEXT("\t\t_15_1 = _19;\n")
		TEXT("\t\t_15_2_0 = _20;\n")
		TEXT("\t\t_15_3 = _22;\n")
		TEXT("\t\tif (!_c15)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tbreak;\n")
		TEXT("\t\t}\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleLoop0 = _15_0;\n")
		TEXT("\tParameters.TupleLoop1 = _15_2_0;\n")
		TEXT("\tParameters.TupleLoop2 = _15_3.Color;\n")
		TEXT("\t") });

	// A loop swapping its two elements. Its next value reads the iteration value, so it keeps locals of its own: assigning
	// the elements of the loop one by one straight from it would overwrite the first before the second reads it.
	Cases.Add({ TEXT("TupleLoopSwap"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Init = Em.Tuple(Values.A, Values.C);
		const FValueRef Iteration = Em.LoopIterationValue(Init->Type);
		const FValueRef Loop = Em.Loop(Iteration, Init, Em.ConstantInt(3), Em.Tuple(Em.Subscript(Iteration, 1), Em.Subscript(Iteration, 0)));
		const FValueRef Outputs[] = { Em.Subscript(Loop, 0) };
		Em.SetCustomOutputs(TEXTVIEW("TupleLoopSwap"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tfloat2 _5 = sin(_4);\n")
		TEXT("\tfloat2 _6 = cos(_4);\n")
		TEXT("\tfloat2 _7_0;\n")
		TEXT("\tfloat2 _7_1;\n")
		TEXT("\t_7_0 = _5;\n")
		TEXT("\t_7_1 = _6;\n")
		TEXT("\tfor (int _i7 = 0; _i7 < 3; ++_i7)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat2 _8_0;\n")
		TEXT("\t\tfloat2 _8_1;\n")
		TEXT("\t\t_8_0 = _7_1;\n")
		TEXT("\t\t_8_1 = _7_0;\n")
		TEXT("\t\t_7_0 = _8_0;\n")
		TEXT("\t\t_7_1 = _8_1;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleLoopSwap0 = _7_0;\n")
		TEXT("\t") });

	// Two nested loops accumulating into tuples. The tuple the outer loop carries holds the tuple the inner loop carries:
	// the inner loop starts from it and hands its result back to the next outer iteration.
	Cases.Add({ TEXT("TupleNestedLoops"), [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Init = Em.Tuple(
			Em.ConstantZero(Float(2)),
			Em.ConstantFloat(1.0f),
			Em.Tuple(Em.ConstantZero(Float(3)), Em.ConstantFloat(0.0f), Em.ConstantFloat(0.0f)),
			Em.ConstantFloat(0.0f));
		const FValueRef Outer = Em.LoopIterationValue(Init->Type);
		const FValueRef OuterWeight = Em.Subscript(Outer, 1);

		const FValueRef InnerInit = Em.Subscript(Outer, 2);
		const FValueRef Inner = Em.LoopIterationValue(InnerInit->Type);
		const FValueRef InnerCount = Em.Subscript(Inner, 1);
		const FValueRef Step = Em.Multiply(Values.B, Values.D);
		const FValueRef InnerNext = Em.Tuple(
			Em.Add(Em.Subscript(Inner, 0), Step),
			Em.Add(InnerCount, OuterWeight),
			Em.Add(Em.Subscript(Inner, 2), InnerCount));
		const FValueRef InnerResult = Em.Loop(Inner, InnerInit, Em.ConstantInt(3), InnerNext, Em.LessThan(InnerCount, Em.ConstantFloat(8.0f)));

		const FValueRef OuterNext = Em.Tuple(
			Em.Add(Em.Subscript(Outer, 0), Em.Multiply(Values.A, Em.Subscript(InnerResult, 1))),
			Em.Multiply(OuterWeight, Em.ConstantFloat(0.5f)),
			InnerResult,
			Em.Add(Em.Subscript(Outer, 3), Em.ConstantFloat(1.0f)));
		const FValueRef OuterResult = Em.Loop(Outer, Init, Em.ConstantInt(4), OuterNext);

		const FValueRef Outputs[] = { Em.Subscript(OuterResult, 0), Em.Add(Em.Subscript(Em.Subscript(OuterResult, 2), 0), Values.D) };
		Em.SetCustomOutputs(TEXTVIEW("TupleNestedLoops"), Outputs, EMaterialOutputFrequency::PerPixel);
	},
		TEXT("\tfloat2 _4 = Parameters.TexCoords[0];\n")
		TEXT("\tfloat2 _5 = sin(_4);\n")
		TEXT("\tfloat _6 = sin(_4.x);\n")
		TEXT("\tfloat _7 = cos(_4.y);\n")
		TEXT("\tfloat _8 = (_4.x * _4.y);\n")
		TEXT("\tfloat3 _9 = float3(_6, _7, _8);\n")
		TEXT("\tfloat _10 = cos(_4.x);\n")
		TEXT("\tfloat _11 = sin(_4.y);\n")
		TEXT("\tfloat _12 = (_4.x + _4.y);\n")
		TEXT("\tfloat3 _13 = float3(_10, _11, _12);\n")
		TEXT("\tfloat3 _14 = (_9 * _13);\n")
		TEXT("\tfloat2 _15_0;\n")
		TEXT("\tfloat _15_1;\n")
		TEXT("\tfloat3 _15_2_0;\n")
		TEXT("\tfloat _15_2_1;\n")
		TEXT("\t_15_0 = (float2)0.0000000f;\n")
		TEXT("\t_15_1 = 1.0000000f;\n")
		TEXT("\t_15_2_0 = (float3)0.0000000f;\n")
		TEXT("\t_15_2_1 = 0.0000000f;\n")
		TEXT("\tfor (int _i15 = 0; _i15 < 4; ++_i15)\n")
		TEXT("\t{\n")
		TEXT("\t\tfloat3 _16_0;\n")
		TEXT("\t\tfloat _16_1;\n")
		TEXT("\t\t_16_0 = _15_2_0;\n")
		TEXT("\t\t_16_1 = _15_2_1;\n")
		TEXT("\t\tfor (int _i16 = 0; _i16 < 3; ++_i16)\n")
		TEXT("\t\t{\n")
		TEXT("\t\t\tfloat3 _17 = (_16_0 + _14);\n")
		TEXT("\t\t\tfloat _18 = (_16_1 + _15_1);\n")
		TEXT("\t\t\tbool _19 = (_16_1 < 8.0000000f);\n")
		TEXT("\t\t\tbool _c16 = _19;\n")
		TEXT("\t\t\t_16_0 = _17;\n")
		TEXT("\t\t\t_16_1 = _18;\n")
		TEXT("\t\t\tif (!_c16)\n")
		TEXT("\t\t\t{\n")
		TEXT("\t\t\t\tbreak;\n")
		TEXT("\t\t\t}\n")
		TEXT("\t\t}\n")
		TEXT("\t\tfloat2 _17 = (float2)_16_1;\n")
		TEXT("\t\tfloat2 _18 = (_5 * _17);\n")
		TEXT("\t\tfloat2 _19 = (_15_0 + _18);\n")
		TEXT("\t\tfloat _20 = (_15_1 * 0.50000000f);\n")
		TEXT("\t\t_15_0 = _19;\n")
		TEXT("\t\t_15_1 = _20;\n")
		TEXT("\t\t_15_2_0 = _16_0;\n")
		TEXT("\t\t_15_2_1 = _16_1;\n")
		TEXT("\t}\n")
		TEXT("\tParameters.TupleNestedLoops0 = _15_0;\n")
		TEXT("\t\n")
		TEXT("\tfloat3 _16 = (_15_2_0 + _13);\n")
		TEXT("\tParameters.TupleNestedLoops1 = _16;\n")
		TEXT("\t") });

	return Cases;
}

} // namespace UE::TupleTranslationTests

// A tuple custom output is an error.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTupleTranslationCustomOutputTest, "System.Engine.Materials.Translation.Tuple.CustomOutput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTupleTranslationCustomOutputTest::RunTest(const FString& Parameters)
{
	using namespace UE::TupleTranslationTests;

	TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Compatibility);
	FTranslationTestHarness::AddTestOutput(*Material, [](FMaterialEmitter& Em)
	{
		const FDynamicValues Values{ Em, Em.TexCoord(0) };
		const FValueRef Outputs[] = { Values.A, Em.Tuple(Values.B, Values.A) };
		Em.SetCustomOutputs(TEXTVIEW("TupleOutput"), Outputs, EMaterialOutputFrequency::PerPixel);
	});

	FTranslation Translation{ TestShaderPlatform };
	TestFalse(TEXT("Translation fails"), Translation.Translate(*Material));
	TestTrue(FString::Printf(TEXT("The tuple custom output is reported: %s"), *FString::Join(Translation.Errors, TEXT("; "))), Translation.HasError(TEXT("Custom output 'TupleOutput1' cannot be a tuple.")));
	TestTrue(TEXT("No custom output group is declared"), MaterialTranslation::GetCustomOutputGroups(Translation.Module).IsEmpty());
	return true;
}

// HLSL lowering of tuples: a local per live element, assigned in both arms of a branch, none for dead elements, a local
// per element of a nested tuple and one per aggregate, and loops carrying tuples.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTupleTranslationHLSLTest, "System.Engine.Materials.Translation.Tuple.HLSL", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTupleTranslationHLSLTest::RunTest(const FString& Parameters)
{
	using namespace UE::TupleTranslationTests;

	// The pinned HLSL numbers its locals after the default Substrate front material, which the translation adds only when
	// Substrate is enabled.
	if (!Substrate::IsSubstrateEnabled())
	{
		AddInfo(TEXT("Skipped: Substrate is disabled (r.Substrate=0)."));
		return true;
	}

	for (const FHLSLCase& Case : MakeHLSLCases())
	{
		TStrongObjectPtr<UMaterial> Material = NewTestMaterial(EMaterialTranslatorProfile::Standard);
		FTranslationTestHarness::AddTestOutput(*Material, Case.Build);

		FTranslation Translation{ TestShaderPlatform };
		if (!Translation.TranslateOrError(*this, *Material))
		{
			continue;
		}
		Translation.TranslateToHLSL();
		const FString Code = GetCustomOutputCode(Translation);
		if (!Code.Equals(Case.Expected, ESearchCase::CaseSensitive))
		{
			AddError(FString::Printf(TEXT("%s: HLSL mismatch.\nExpected:\n%s\nActual:\n%s"), Case.Name, Case.Expected, *Code));
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
