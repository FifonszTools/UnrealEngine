// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/StringView.h"
#include "TestHelpers.h"
#include "UObject/GarbageCollection.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMMutableArrayInline.h"
#include "VerseVM/Inline/VVMRefInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMHeapInt.h"
#include "VerseVM/VVMIntrinsics.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMOption.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMRational.h"
#include "VerseVM/VVMRef.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMUnionVariant.h"
#include "VerseVM/VVMUnionVariantTag.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

BEGIN_DEFINE_SPEC(FVerseVMBytecodeTestFixture,
	"VerseVMBytecode",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMBytecodeTestFixture)

static int64 Factorial64(int64 N)
{
	int64 Result = 1;
	while (N > 1)
	{
		Result *= N;
		--N;
	};
	return Result;
}

void FVerseVMBytecodeTestFixture::Define()
{
	using namespace Verse;

	static constexpr int32 LoopCount = 21;

	Describe("Invoking an iterative factorial function", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NonZeroLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				Emitter.Move(ResultRegister, OneConstant);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				const FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				Emitter.BeginFailureContext(NonZeroLabel, Id);
				Emitter.Unify(ArgumentRegister, ZeroConstant);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(ResultRegister);

				Emitter.BindLabel(NonZeroLabel);

				Emitter.Reset(Temp);
				Emitter.Mul(Temp, ArgumentRegister, ResultRegister);
				Emitter.Reset(ResultRegister);
				Emitter.Move(ResultRegister, Temp);

				Emitter.Reset(Temp);
				Emitter.Sub(Temp, ArgumentRegister, OneConstant);
				Emitter.Reset(ArgumentRegister);
				Emitter.Unify(ArgumentRegister, Temp);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Factorial64(N))));
				}
			});
		});
	});

	Describe("Invoking a lenient iterative factorial function", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FRegisterIndex StartRegister = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NonZeroLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				Emitter.Move(ResultRegister, StartRegister);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				const FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				Emitter.BeginFailureContext(NonZeroLabel, Id);
				Emitter.Unify(ArgumentRegister, ZeroConstant);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Unify(StartRegister, OneConstant);
				Emitter.Return(ResultRegister);

				Emitter.BindLabel(NonZeroLabel);

				Emitter.Reset(Temp);
				Emitter.Mul(Temp, ArgumentRegister, ResultRegister);
				Emitter.Reset(ResultRegister);
				Emitter.Move(ResultRegister, Temp);

				Emitter.Reset(Temp);
				Emitter.Sub(Temp, ArgumentRegister, OneConstant);
				Emitter.Reset(ArgumentRegister);
				Emitter.Unify(ArgumentRegister, Temp);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Factorial64(N))));
				}
			});
		});
	});

	Describe("Invoking a recursive factorial function", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRestValue FunctionPlaceholder(0);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex TempRegister = Emitter.AllocateRegister();
				const FRegisterIndex OutgoingArgument = Emitter.AllocateRegister();
				const FRegisterIndex CallResult = Emitter.AllocateRegister();
				const FRegisterIndex MulResult = Emitter.AllocateRegister();

				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(FunctionPlaceholder.Get(Context));
				const FOpEmitter::FLabel NonZeroLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(NonZeroLabel, Id);
				Emitter.Unify(ArgumentRegister, ZeroConstant);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(OneConstant);

				Emitter.BindLabel(NonZeroLabel);
				Emitter.Sub(OutgoingArgument, ArgumentRegister, OneConstant);
				Emitter.Call(CallResult, FunctionConstant, TArray<FValueOperand>{OutgoingArgument}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Mul(MulResult, ArgumentRegister, CallResult);
				Emitter.Return(MulResult);
				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);
				VSuspension* Suspensions = FunctionPlaceholder.Get(Context).AsPlaceholder().SetValue(Context, Function);
				V_DIE_UNLESS(Suspensions == nullptr);

				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Factorial64(N))));
				}
			});
		});
	});

	Describe("Simple add", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				Emitter.Add(ResultRegister, OneConstant, ArgumentRegister);
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + I)));
				}
			});
		});
	});

	Describe("Invoking a lenient function", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				Emitter.Add(ResultRegister, OneConstant, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Invoking a lenient function 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, RHSRegister2, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Unify(RHSRegister2, ArgumentRegister);
				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + I)));
				}
			});
		});
	});

	Describe("Invoking a lenient function 3", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, RHSRegister2, Temp1);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Unify(RHSRegister2, ArgumentRegister);
				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1 + I)));
				}
			});
		});
	});

	Describe("Lenient function where input to a function is a placeholder", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* SetArgumentFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));

					Emitter.Unify(ArgumentRegister, OneConstant);
					Emitter.Return(FortyTwo);

					SetArgumentFunc = &MakeFunction(Context, Emitter);
				}

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
					const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
					const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
					const FRegisterIndex CallResult = Emitter.AllocateRegister();
					const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VValue(*SetArgumentFunc));

					Emitter.Add(ResultRegister, ArgumentRegister, RHSRegister);
					Emitter.Call(CallResult, FunctionConstant, TArray<FValueOperand>{RHSRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Return(ResultRegister);

					VFunction& Function = MakeFunction(Context, Emitter);

					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
					}
				}
			});
		});
	});

	Describe("Lenient function where output of a function is a placeholder", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* ReturnFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
					const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

					Emitter.Add(ResultRegister, ArgumentRegister, OneConstant);
					Emitter.Return(ResultRegister);

					ReturnFunc = &MakeFunction(Context, Emitter);
				}

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FRegisterIndex InputRegister = Emitter.AllocateRegister();
					const FRegisterIndex CallResult = Emitter.AllocateRegister();
					const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VValue(*ReturnFunc));

					Emitter.Call(CallResult, FunctionConstant, TArray<FValueOperand>{InputRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, ArgumentRegister, ArgumentRegister);
					Emitter.Unify(InputRegister, UnifyTemp);
					Emitter.Return(CallResult);

					VFunction& Function = MakeFunction(Context, Emitter);

					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + I + 1)));
					}
				}
			});
		});
	});

	Describe("Lenient function where output of a function is set by caller", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* ReturnFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
					const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, ResultRegister, OneConstant);
					Emitter.Unify(ArgumentRegister, UnifyTemp);
					Emitter.Return(ResultRegister);

					ReturnFunc = &MakeFunction(Context, Emitter);
				}

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FRegisterIndex CallResult = Emitter.AllocateRegister();
					const FRegisterIndex CalleeAddResult = Emitter.AllocateRegister();
					const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VValue(*ReturnFunc));

					Emitter.Call(CallResult, FunctionConstant, TArray<FValueOperand>{CalleeAddResult}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Unify(CallResult, ArgumentRegister);
					Emitter.Return(CalleeAddResult);

					VFunction& Function = MakeFunction(Context, Emitter);

					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
					}
				}
			});
		});
	});

	Describe("Lenient callee", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* ReturnFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
					const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

					Emitter.Return(OneConstant);

					ReturnFunc = &MakeFunction(Context, Emitter);
				}

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VValue(*ReturnFunc));
					const FConstantIndex Arg = Emitter.AllocateConstant(VInt(42));
					const FRegisterIndex Callee = Emitter.AllocateRegister();
					const FRegisterIndex Return1 = Emitter.AllocateRegister();
					const FRegisterIndex Return2 = Emitter.AllocateRegister();
					const FRegisterIndex Return3 = Emitter.AllocateRegister();
					const FRegisterIndex Return4 = Emitter.AllocateRegister();
					const FRegisterIndex Temp1 = Emitter.AllocateRegister();
					const FRegisterIndex Temp2 = Emitter.AllocateRegister();
					const FRegisterIndex Temp3 = Emitter.AllocateRegister();

					Emitter.Call(Return1, Callee, TArray<FValueOperand>{Arg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Call(Return2, Callee, TArray<FValueOperand>{Arg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Call(Return3, Callee, TArray<FValueOperand>{Arg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Call(Return4, Callee, TArray<FValueOperand>{Arg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

					Emitter.Unify(Callee, FunctionConstant);
					Emitter.Add(Temp1, Return1, Return2);
					Emitter.Add(Temp2, Return3, Return4);
					Emitter.Add(Temp3, Temp1, Temp2);
					Emitter.Return(Temp3);

					VFunction& Function = MakeFunction(Context, Emitter);

					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, 4)));
					}
				}
			});
		});
	});

	Describe("Lenient callee with named params", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& V0Str = VUniqueString::New(Context, "V0");
				VUniqueString& V1Str = VUniqueString::New(Context, "V1");
				TArray<TWriteBarrier<VUniqueString>> NamedArgs{
					{Context, V0Str},
					{Context, V1Str}
                };
				TArray<TWriteBarrier<VUniqueString>> NamedArgsReverse{
					{Context, V1Str},
					{Context, V0Str}
                };

				VFunction* SubFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 2);

					const FRegisterIndex ArgumentRegister0 = Emitter.Argument(0);
					const FRegisterIndex ArgumentRegister1 = Emitter.Argument(1);
					Emitter.AddRegisterName(Context, ArgumentRegister0, V0Str);
					Emitter.AddRegisterName(Context, ArgumentRegister1, V1Str);
					const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
					Emitter.NamedParameters.Emplace(Context, V0Str, ArgumentRegister0);
					Emitter.NamedParameters.Emplace(Context, V1Str, ArgumentRegister1);
					Emitter.Sub(ResultRegister, ArgumentRegister0, ArgumentRegister1);
					Emitter.Return(ResultRegister);

					SubFunc = &MakeFunction(Context, Emitter);
				}

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VValue(*SubFunc));
					const FRegisterIndex Arg10 = Emitter.AllocateRegister();
					const FConstantIndex Arg20 = Emitter.AllocateConstant(VInt(20));
					const FConstantIndex Arg30 = Emitter.AllocateConstant(VInt(30));
					const FConstantIndex Arg50 = Emitter.AllocateConstant(VInt(50));

					const FRegisterIndex Callee = Emitter.AllocateRegister();
					const FRegisterIndex Return1 = Emitter.AllocateRegister();
					const FRegisterIndex Return2 = Emitter.AllocateRegister();
					const FRegisterIndex Return3 = Emitter.AllocateRegister();
					const FRegisterIndex Return4 = Emitter.AllocateRegister();
					const FRegisterIndex Temp1 = Emitter.AllocateRegister();
					const FRegisterIndex Temp2 = Emitter.AllocateRegister();
					const FRegisterIndex Temp3 = Emitter.AllocateRegister();
					const FRegisterIndex Temp4 = Emitter.AllocateRegister();

					Emitter.Call(Return1, Callee, TArray<FValueOperand>{}, NamedArgs, TArray<FValueOperand>{Arg10, Arg20}, /*bSuspends*/ false);        //-10
					Emitter.Call(Return2, Callee, TArray<FValueOperand>{}, NamedArgsReverse, TArray<FValueOperand>{Arg10, Arg50}, /*bSuspends*/ false); // 40
					Emitter.Call(Return3, Callee, TArray<FValueOperand>{}, NamedArgs, TArray<FValueOperand>{Arg30, Arg50}, /*bSuspends*/ false);        //-20
					Emitter.Call(Return4, Callee, TArray<FValueOperand>{}, NamedArgsReverse, TArray<FValueOperand>{Arg20, Arg50}, /*bSuspends*/ false); // 30

					Emitter.Unify(Arg10, Emitter.AllocateConstant(VInt(10)));

					Emitter.Add(Temp1, Return1, Return2); // 30
					Emitter.Sub(Temp2, Return3, Return4); //-50
					Emitter.Mul(Temp3, Temp1, Temp2);     //-1500
					Emitter.Add(Temp4, Temp3, ArgumentRegister);

					Emitter.Unify(Callee, FunctionConstant);

					Emitter.Return(Temp4);

					VFunction& Function = MakeFunction(Context, Emitter);

					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, -1500 + I)));
					}
				}
			});
		});
	});

	Describe("Double suspend on the same instruction leniency", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex LHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				Emitter.Add(ResultRegister, LHSRegister, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Unify(LHSRegister, OneConstant);
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Many suspensions on the same variable leniency", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Add(Temp4, Temp1, Temp2);
				Emitter.Add(Temp5, Temp4, Temp3);
				Emitter.Return(Temp5);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3 * (I + 1))));
				}
			});
		});
	});

	Describe("Suspension chain", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister);
				Emitter.Add(Temp4, Temp1, Temp2);
				Emitter.Add(Temp5, Temp4, Temp3);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Return(Temp5);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3 * (I + 1))));
				}
			});
		});
	});

	Describe("Re-suspending an existing suspension during the suspension loop onto a placeholder that already has a suspension waiting on its queue", [this]() {
		It("should work", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex XRegister = Emitter.AllocateRegister();
				const FRegisterIndex YRegister = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, XRegister, YRegister);                   // Add will first suspend on `X` since it is not concrete.
				Emitter.Neg(Temp2, YRegister);                              // Neg suspends because `Y` is not concrete.
				Emitter.Unify(XRegister, Emitter.AllocateConstant(VInt(3))); // Now `X` is concrete and unblocks `Add` in the suspension loop, which re-suspends on trying to add `Y`. `Neg` is still suspended on `Y`.
				Emitter.Unify(YRegister, Emitter.AllocateConstant(VInt(4))); // Now `Add` unsuspends, then `Neg` should also un-suspend as well.
				Emitter.Add(Temp3, Temp1, Temp2);                           // This is just to check the result and that we didn't drop any suspensions from the queues. Should be `(3 + 4) + (-4)`
				Emitter.Return(Temp3);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
				}
			});
		});
	});

	Describe("Unifying with suspensions", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Unify(RHSRegister, RHSRegister2);
				Emitter.Unify(RHSRegister, ArgumentRegister);

				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Unifying with suspensions 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Unify(RHSRegister2, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);

				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Unifying with suspensions 3", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Unify(RHSRegister2, RHSRegister);
				Emitter.Unify(RHSRegister, ArgumentRegister);

				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Unifying with suspensions 4", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Unify(RHSRegister, ArgumentRegister);
				Emitter.Unify(RHSRegister2, RHSRegister);

				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Unifying with suspensions 5", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Unify(RHSRegister2, ArgumentRegister);
				Emitter.Unify(RHSRegister, RHSRegister2);

				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Unifying with suspensions 6", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				const FRegisterIndex RHSRegister2 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();

				Emitter.Add(Temp1, OneConstant, RHSRegister);
				Emitter.Add(Temp2, OneConstant, RHSRegister);
				Emitter.Add(Temp3, OneConstant, RHSRegister2);
				Emitter.Add(Temp4, OneConstant, RHSRegister2);
				Emitter.Unify(RHSRegister2, RHSRegister);
				Emitter.Unify(RHSRegister2, ArgumentRegister);

				Emitter.Add(Temp5, Temp1, Temp2);
				Emitter.Add(Temp6, Temp3, Temp4);
				Emitter.Add(Temp7, Temp5, Temp6);
				Emitter.Return(Temp7);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4 * (I + 1))));
				}
			});
		});
	});

	Describe("Var basic", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ArgumentRegister);
				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Var basic 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, OneConstant);
				Emitter.RefGet(Temp, Var);
				Emitter.Add(Return, ArgumentRegister, Temp);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Var basic leniency", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.RefSet(Var, ArgumentRegister);
				Emitter.RefGet(Return, Var);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp, FValueOperand{});
				Emitter.Unify(Var, UnifyTemp);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Var basic leniency 1", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex Var1 = Emitter.AllocateRegister();
				const FRegisterIndex Var2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));

				Emitter.Sub(Return, Temp2, Temp1);
				Emitter.NewRef(Var1, FValueOperand{});
				Emitter.RefSet(Var2, One);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, Var2);
				Emitter.Unify(Temp1, UnifyTemp);
				Emitter.RefSet(Var1, FortyTwo);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp2, Var2);
				Emitter.Unify(Temp2, UnifyTemp2);
				Emitter.Unify(Var1, Var2);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(41)));
				}
			});
		});
	});

	Describe("Var basic leniency 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Value = Emitter.AllocateRegister();

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, Value);
				Emitter.RefGet(Temp, Var);
				Emitter.Add(Return, Temp, OneConstant);
				Emitter.Unify(Value, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Var basic leniency 3", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Value = Emitter.AllocateRegister();

				Emitter.Move(Value, ArgumentRegister);
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, Value);
				Emitter.Add(Return, Temp, OneConstant);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, Var);
				Emitter.Unify(Temp, UnifyTemp);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Var basic leniency 4", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Value = Emitter.AllocateRegister();

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, Value);
				Emitter.Add(Return, Temp, OneConstant);
				Emitter.Unify(Value, ArgumentRegister);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, Var);
				Emitter.Unify(Temp, UnifyTemp);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Var basic leniency 5", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Var = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex Value = Emitter.AllocateRegister();

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, Value);
				Emitter.Add(Return, Temp, OneConstant);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, Var);
				Emitter.Unify(Temp, UnifyTemp);
				Emitter.Unify(Value, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Var + Call leniency", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& Var = VRef::New(Context);
				VFunction* MulByTwoFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
					const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
					const FRegisterIndex Temp = Emitter.AllocateRegister();
					const FRegisterIndex Temp2 = Emitter.AllocateRegister();

					Emitter.RefGet(Temp, VarConstant);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(VarConstant, Temp2);
					Emitter.Return(Two);

					MulByTwoFunc = &MakeFunction(Context, Emitter);
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
				const FConstantIndex MulByTwoConst = Emitter.AllocateConstant(VValue(*MulByTwoFunc));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Func = Emitter.AllocateRegister();

				Emitter.RefGet(Temp, VarConstant);
				Emitter.Add(Temp2, Temp, One);
				Emitter.RefSet(VarConstant, Temp2);

				Emitter.Reset(Temp);
				Emitter.Call(Temp, Func, TArray<FValueOperand>{Temp2}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, VarConstant);
				Emitter.Add(Temp2, Temp, FortyTwo);
				Emitter.RefSet(VarConstant, Temp2);

				Emitter.Unify(Func, MulByTwoConst);

				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					Var.SetNonTransactionally(Context, VInt(0));
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn()
						  && Result.Value == Var.Get(Context)
						  && VInt::Eq(Context, Var.Get(Context).AsInt(), VInt(1 * 2 + 42)));
				}
			});
		});
	});

	Describe("Return unlocking multiple suspensions", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& Var = VRef::New(Context);
				VFunction* MulByTwoFunc = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
					const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
					const FRegisterIndex Temp = Emitter.AllocateRegister();
					const FRegisterIndex Temp2 = Emitter.AllocateRegister();

					Emitter.RefGet(Temp, VarConstant);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(VarConstant, Temp2);
					Emitter.Reset(Temp2);
					Emitter.RefGet(Temp2, VarConstant);
					Emitter.Return(Temp2);

					MulByTwoFunc = &MakeFunction(Context, Emitter);
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
				const FConstantIndex MulByTwoConst = Emitter.AllocateConstant(VValue(*MulByTwoFunc));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Func = Emitter.AllocateRegister();

				Emitter.RefGet(Temp, VarConstant);
				Emitter.Add(Temp2, Temp, One);
				Emitter.RefSet(VarConstant, Temp2);

				Emitter.Reset(Temp);
				Emitter.Call(Temp, Func, TArray<FValueOperand>{Temp2}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Add(Temp4, Temp, Temp);
				Emitter.RefGet(Temp3, VarConstant);
				Emitter.Add(Temp5, Temp3, Temp4);

				Emitter.Unify(Func, MulByTwoConst);

				Emitter.Return(Temp5);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					Var.SetNonTransactionally(Context, VInt(0));
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VInt::Eq(Context, Var.Get(Context).AsInt(), VInt(2))
						  && Result.IsReturn()
						  && VInt::Eq(Context, Result.Value.AsInt(), VInt(6)));
				}
			});
		});
	});

	Describe("Nested failure contexts", [this]() {
		It("nested failures across calls", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* ReturnOneOrFortyTwo = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FOpEmitter::FLabel NotOne = Emitter.AllocateLabel();
					const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
					const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));

					FFailureContextId Id = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(NotOne, Id);
					Emitter.Unify(ArgumentRegister, One);
					Emitter.EndFailureContext(DoneLabel, Id);
					Emitter.Return(One);

					Emitter.BindLabel(NotOne);
					Emitter.Return(FortyTwo);
					Emitter.BindLabel(DoneLabel);

					ReturnOneOrFortyTwo = &MakeFunction(Context, Emitter);
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex InnerFunc = Emitter.AllocateConstant(VValue(*ReturnOneOrFortyTwo));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex TwoValue = Emitter.AllocateRegister();
				const FRegisterIndex ThreeValue = Emitter.AllocateRegister();
				const FRegisterIndex CallResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NotOne = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

				Emitter.Move(TwoValue, Two);
				Emitter.Move(ThreeValue, Three);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(NotOne, Id2);
				Emitter.Call(CallResult, InnerFunc, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(CallResult, One);
				Emitter.EndFailureContext(DoneLabel, Id2);
				Emitter.Return(TwoValue);

				Emitter.BindLabel(NotOne);
				Emitter.Return(ThreeValue);

				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn());
					if (I == 1)
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(2)));
					}
					else
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
					}
				}
			});
		});

		It("inner call failure", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* EqualOne = nullptr;

				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FOpEmitter::FLabel NotOne = Emitter.AllocateLabel();
					const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));

					Emitter.Unify(ArgumentRegister, One);
					Emitter.Return(ArgumentRegister);
					EqualOne = &MakeFunction(Context, Emitter);
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex InnerFunc = Emitter.AllocateConstant(VValue(*EqualOne));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex TwoValue = Emitter.AllocateRegister();
				const FRegisterIndex ThreeValue = Emitter.AllocateRegister();
				const FRegisterIndex CallResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NotOne = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

				Emitter.Move(TwoValue, Two);
				Emitter.Move(ThreeValue, Three);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(NotOne, Id);
				Emitter.Call(CallResult, InnerFunc, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(TwoValue);

				Emitter.BindLabel(NotOne);
				Emitter.Return(ThreeValue);

				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn());
					if (I == 1)
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(2)));
					}
					else
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
					}
				}
			});
		});

		It("nested failure contexts in the same function", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));

				const FOpEmitter::FLabel IsOne = Emitter.AllocateLabel();
				const FOpEmitter::FLabel CheckForTwo = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Return42 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Return42, Id);

				Emitter.BeginFailureContext(CheckForTwo, Id2);
				Emitter.Unify(ArgumentRegister, One);
				Emitter.EndFailureContext(DoneLabel, Id2);
				Emitter.Jump(IsOne);

				Emitter.BindLabel(CheckForTwo);
				Emitter.Unify(ArgumentRegister, Two);
				Emitter.BindLabel(IsOne);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(ArgumentRegister);

				Emitter.BindLabel(Return42);
				Emitter.Return(FortyTwo);

				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn());
					if (I == 1 || I == 2)
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
					}
					else
					{
						check(VInt::Eq(Context, Result.Value.AsInt(), VInt(42)));
					}
				}
			});
		});
	});

	Describe("Create, Initialize, and Get an Array", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewArray(Array, TArray<FValueOperand>{OneConstant, ArgumentRegister});

				Emitter.Call(Temp2, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp1, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

				Emitter.Add(Return, Temp1, Temp2);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Define an Array using the variadic opcode variant", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewArray(Array, TArray<FValueOperand>{ThreeConstant, TwoConstant, OneConstant, ZeroConstant});
				Emitter.Length(Temp7, Array);
				Emitter.Call(Temp0, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);  // 3
				Emitter.Call(Temp1, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);   // 2
				Emitter.Call(Temp2, Array, TArray<FValueOperand>{TwoConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);   // 1
				Emitter.Call(Temp3, Array, TArray<FValueOperand>{ThreeConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // 0
				Emitter.Add(Temp4, Temp0, Temp1);                                                                                                                       // Temp4 = 3 + 2
				Emitter.Add(Temp5, Temp4, Temp2);                                                                                                                       // Temp5 = 5 + 1
				Emitter.Add(Temp6, Temp5, Temp3);                                                                                                                       // Temp6 = 6 + 0
				Emitter.Add(Return, Temp7, Temp6);                                                                                                                      // Return = 6 + 4
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(10)));
				}
			});
		});
	});

	Describe("Create a mutable Array with placeholders and set them later", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex MutableArray = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewMutableArray(MutableArray, TArray<FValueOperand>{Temp0, Temp1});
				Emitter.Unify(Temp0, ThreeConstant);                      // Array is now {3, placeholder}
				Emitter.CallSet(MutableArray, OneConstant, TwoConstant); // Array is now {3, 2}
				Emitter.Call(Temp2, MutableArray, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp3, MutableArray, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Add(Return, Temp2, Temp3); // Return := 3 + 2
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(5)));
				}
			});
		});
	});

	Describe("Create an Array and get its size", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);
					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FRegisterIndex Array = Emitter.AllocateRegister();
					const FRegisterIndex Return = Emitter.AllocateRegister();

					TArray<FValueOperand> Operands;
					for (int32 J = 0; J < I; ++J)
					{
						Operands.Add(Emitter.AllocateConstant(VInt(J)));
					}

					Emitter.NewArray(Array, MoveTemp(Operands));
					Emitter.Length(Return, Array);
					Emitter.Return(Return);

					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Create, Set and unify an Array", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex First = Emitter.AllocateRegister();
				const FRegisterIndex Second = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex TenConstant = Emitter.AllocateConstant(VInt(10));
				const FRegisterIndex Array2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				// Array := (1, Argument)
				Emitter.NewArray(Array, TArray<FValueOperand>{OneConstant, ArgumentRegister});

				// First : int
				Emitter.NewRef(First, FValueOperand{});

				// Second : int
				Emitter.NewRef(Second, FValueOperand{});

				// Array2 := (First, Second)
				Emitter.RefGet(Temp1, First);
				Emitter.RefGet(Temp2, Second);
				Emitter.NewArray(Array2, TArray<FValueOperand>{Temp1, Temp2});

				// Array2 = Array1
				Emitter.Unify(Array2, Array);

				// return First + 10 * Second
				Emitter.Reset(Temp1);
				Emitter.RefGet(Temp1, Second);
				Emitter.Mul(Temp3, TenConstant, Temp1);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp2, First);
				Emitter.Add(Return, Temp2, Temp3);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 10 * I)));
				}
			});
		});
	});

	Describe("Create, Set and Get an Array with leniency 1", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				// Use Array before its created
				Emitter.Call(Temp2, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp1, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

				Emitter.Add(Return, Temp1, Temp2);

				// Create Array
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.NewArray(UnifyTemp, TArray<FValueOperand>{OneConstant, ArgumentRegister});
				Emitter.Unify(Array, UnifyTemp);

				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Create, Set and Get an Array with leniency 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Blank1 = Emitter.AllocateRegister();
				const FRegisterIndex Blank2 = Emitter.AllocateRegister();

				// Create Array
				Emitter.NewArray(Array, TArray<FValueOperand>{Blank1, Blank2});

				// Use Array before its parts have values
				Emitter.Call(Temp2, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp1, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

				Emitter.Add(Return, Temp1, Temp2);

				// Give values to the parts of the Array
				Emitter.Call(Temp0, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp0, OneConstant);
				Emitter.Reset(Temp0);
				Emitter.Call(Temp0, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp0, ArgumentRegister);

				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I + 1)));
				}
			});
		});
	});

	Describe("Create, Set and unify an Array with leniency 1", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex First = Emitter.AllocateRegister();
				const FRegisterIndex Second = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex TenConstant = Emitter.AllocateConstant(VInt(10));
				const FRegisterIndex Array2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Temp8 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				// This is the same as "Create, Set and unify a Array", but testing leniency

				// Define the Arrays last

				// First + 10 * Second, i.e, the return value
				Emitter.RefGet(Temp0, Second);
				Emitter.Mul(Temp1, TenConstant, Temp0);
				Emitter.RefGet(Temp2, First);
				Emitter.Add(Return, Temp2, Temp1);

				// Array2 = Array1
				Emitter.Move(Array2, Array);

				// First : int
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp, FValueOperand{});
				Emitter.Unify(First, UnifyTemp);

				// Second : int
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp2, FValueOperand{});
				Emitter.Unify(Second, UnifyTemp2);

				// Array2 := (First, Second), except we haven't created the Array yet
				Emitter.RefGet(Temp3, First);
				Emitter.RefGet(Temp5, Second);

				// Array := (1, Argument), except we haven't created the Array yet
				Emitter.Call(Temp7, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp7, OneConstant);
				Emitter.Call(Temp8, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp8, ArgumentRegister);

				// Define the Arrays last
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.NewArray(UnifyTemp3, TArray<FValueOperand>{OneConstant, ArgumentRegister});
				Emitter.Unify(Array, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.NewArray(UnifyTemp4, TArray<FValueOperand>{Temp3, Temp5});
				Emitter.Unify(Array2, UnifyTemp4);

				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 10 * I)));
				}
			});
		});
	});

	Describe("Create, Set and unify a Array with leniency 2", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex First = Emitter.AllocateRegister();
				const FRegisterIndex Second = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex TenConstant = Emitter.AllocateConstant(VInt(10));
				const FRegisterIndex Array2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Temp8 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				// This is the same as "Create, Set and unify a Array", but testing leniency

				// First + 10 * Second, i.e, the return value
				Emitter.RefGet(Temp0, Second);
				Emitter.Mul(Temp1, TenConstant, Temp0);
				Emitter.RefGet(Temp2, First);
				Emitter.Add(Return, Temp2, Temp1);

				// Array2 = Array1
				Emitter.Move(Array2, Array);

				// First : int
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp, FValueOperand{});
				Emitter.Unify(First, UnifyTemp);

				// Second : int
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp2, FValueOperand{});
				Emitter.Unify(Second, UnifyTemp2);

				// Array2 := (First, Second), except we haven't created the Array yet
				Emitter.RefGet(Temp3, First);
				Emitter.RefGet(Temp5, Second);

				// Array := (1, Argument), except we haven't created the Array yet
				Emitter.Call(Temp7, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp7, OneConstant);
				Emitter.Call(Temp8, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp8, ArgumentRegister);

				// Define the other Array at the end
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.NewArray(UnifyTemp3, TArray<FValueOperand>{Temp3, Temp5});
				Emitter.Unify(Array2, UnifyTemp3);

				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 10 * I)));
				}
			});
		});
	});

	Describe("Create, Set and unify a Array with leniency 3", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FRegisterIndex First = Emitter.AllocateRegister();
				const FRegisterIndex Second = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex SizeConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex TenConstant = Emitter.AllocateConstant(VInt(10));
				const FRegisterIndex Array2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Temp8 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				// This is the same as "Create, Set and unify a Array", but testing leniency

				// First + 10 * Second, i.e, the return value
				Emitter.RefGet(Temp0, Second);
				Emitter.Mul(Temp1, TenConstant, Temp0);
				Emitter.RefGet(Temp2, First);
				Emitter.Add(Return, Temp2, Temp1);

				// First : int
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp, FValueOperand{});
				Emitter.Unify(First, UnifyTemp);

				// Second : int
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.NewRef(UnifyTemp2, FValueOperand{});
				Emitter.Unify(Second, UnifyTemp2);

				// Array2 := (First, Second), except we haven't created the Array yet
				Emitter.RefGet(Temp3, First);
				Emitter.RefGet(Temp5, Second);

				// Array := (1, Argument), except we haven't created the Array yet
				Emitter.Call(Temp7, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp7, OneConstant);
				Emitter.Call(Temp8, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(Temp8, ArgumentRegister);

				// Define the other Array at the end
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.NewArray(UnifyTemp3, TArray<FValueOperand>{Temp3, Temp5});
				Emitter.Unify(Array, UnifyTemp3);

				// Array2 = Array1
				Emitter.Move(Array2, Array);

				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 10 * I)));
				}
			});
		});
	});

	Describe("Create, Add to, and Get an Array's size", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MutableArray0 = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FRegisterIndex MutableArray1 = Emitter.AllocateRegister();
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex MutableArray2 = Emitter.AllocateRegister();
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex MutableArray3 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewMutableArrayWithCapacity(MutableArray0, ThreeConstant);
				Emitter.ArrayAdd(MutableArray1, MutableArray0, OneConstant, false);
				Emitter.ArrayAdd(MutableArray2, MutableArray1, TwoConstant, false);
				Emitter.ArrayAdd(MutableArray3, MutableArray2, ThreeConstant, false);
				Emitter.Length(Return, MutableArray3);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
				}
			});
		});
	});

	Describe("Create two arrays and concatenate them", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MutableArray00 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray01 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray02 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray03 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray10 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray11 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray12 = Emitter.AllocateRegister();
				const FRegisterIndex Array2 = Emitter.AllocateRegister();

				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();

				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Temp8 = Emitter.AllocateRegister();
				const FRegisterIndex Temp9 = Emitter.AllocateRegister();
				const FRegisterIndex Temp10 = Emitter.AllocateRegister();

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex FourConstant = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex FiveConstant = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex TenConstant = Emitter.AllocateConstant(VInt(10));
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewMutableArrayWithCapacity(MutableArray00, ThreeConstant);     // 0: {}
				Emitter.ArrayAdd(MutableArray01, MutableArray00, OneConstant, false);   // 0: {1}
				Emitter.ArrayAdd(MutableArray02, MutableArray01, TwoConstant, false);   // 0: {1, 2}
				Emitter.ArrayAdd(MutableArray03, MutableArray02, ThreeConstant, false); // 0: {1, 2, 3}

				Emitter.NewMutableArrayWithCapacity(MutableArray10, TwoConstant);      // 1: {}
				Emitter.ArrayAdd(MutableArray11, MutableArray10, FourConstant, false); // 1: {4}
				Emitter.ArrayAdd(MutableArray12, MutableArray11, FiveConstant, false); // 1: {4, 5}
				Emitter.Add(Array2, MutableArray03, MutableArray12);                   // 2: {1, 2, 3, 4, 5}

				Emitter.Call(Temp0, Array2, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp1, Array2, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp2, Array2, TArray<FValueOperand>{TwoConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp3, Array2, TArray<FValueOperand>{ThreeConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp4, Array2, TArray<FValueOperand>{FourConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Length(Temp9, Array2); // 9: 5

				Emitter.Add(Temp5, Temp0, Temp1);
				Emitter.Add(Temp6, Temp5, Temp2);
				Emitter.Add(Temp7, Temp6, Temp3);
				Emitter.Add(Temp8, Temp7, Temp4);  // 8: 1 + 2 + 3 + 4 + 5 = 15
				Emitter.Add(Temp10, Temp8, Temp9); // 10: 15 + 5 = 20

				Emitter.Return(Temp10);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(20)));
				}
			});
		});
	});

	Describe("Create an Array using the variadic opcode variant", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex Array = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex Temp5 = Emitter.AllocateRegister();
				const FRegisterIndex Temp6 = Emitter.AllocateRegister();
				const FRegisterIndex Temp7 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewArray(Array, TArray<FValueOperand>{ThreeConstant, TwoConstant, OneConstant, ZeroConstant});
				Emitter.Length(Temp7, Array);
				Emitter.Call(Temp0, Array, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);  // 3
				Emitter.Call(Temp1, Array, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);   // 2
				Emitter.Call(Temp2, Array, TArray<FValueOperand>{TwoConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);   // 1
				Emitter.Call(Temp3, Array, TArray<FValueOperand>{ThreeConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // 0
				Emitter.Add(Temp4, Temp0, Temp1);                                                                                                                       // Temp4 = 3 + 2
				Emitter.Add(Temp5, Temp4, Temp2);                                                                                                                       // Temp5 = 5 + 1
				Emitter.Add(Temp6, Temp5, Temp3);                                                                                                                       // Temp6 = 6 + 0
				Emitter.Add(Return, Temp7, Temp6);                                                                                                                      // Return = 4 + 6
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(10)));
				}
			});
		});
	});

	Describe("Create an array with placeholders and set them later", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex MutableArray = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ThreeConstant = Emitter.AllocateConstant(VInt(3));
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewMutableArray(MutableArray, TArray<FValueOperand>{Temp0, Temp1});
				Emitter.Unify(Temp0, ThreeConstant);                      // Array is now {3, placeholder}
				Emitter.CallSet(MutableArray, OneConstant, TwoConstant); // Array is now {3, 2}
				Emitter.Call(Temp2, MutableArray, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Call(Temp3, MutableArray, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Add(Return, Temp2, Temp3); // Return := 3 + 2
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(5)));
				}
			});
		});
	});

	Describe("Create, Add to, Set and Get an Array's value", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MutableArray0 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray1 = Emitter.AllocateRegister();
				const FRegisterIndex MutableArray2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp0 = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex Return = Emitter.AllocateRegister();

				Emitter.NewMutableArrayWithCapacity(MutableArray0, TwoConstant);
				Emitter.ArrayAdd(MutableArray1, MutableArray0, ArgumentRegister, false);                                                                                      // `{I}`
				Emitter.ArrayAdd(MutableArray2, MutableArray1, OneConstant, false);                                                                                           // This should automatically expand the array to `{I, 1}`.
				Emitter.Call(Temp0, MutableArray2, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // Temp0 = 1
				Emitter.CallSet(MutableArray2, OneConstant, ArgumentRegister);                                                                                                // Now the array should be `{I, I}`.

				Emitter.Call(Temp1, MutableArray2, TArray<FValueOperand>{ZeroConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // Temp1 = I
				Emitter.Call(Temp2, MutableArray2, TArray<FValueOperand>{OneConstant}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);  // Temp2 = I

				Emitter.Add(Temp3, Temp0, Temp1);  // Temp3 = 1 + I
				Emitter.Add(Return, Temp3, Temp2); // return 1 + I + I
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = LoopCount - 1; I < LoopCount; ++I)
				{
					const FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + I + I)));
				}
			});
		});
	});

	Describe("Lenient Failure", [this]() {
		It("fail leniently before executing EndFailureContext", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex AddResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(AddResult, FortyTwo);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, OneValue, OneConstant);
				Emitter.Unify(AddResult, UnifyTemp); // this will fail, 2 != 42
				Emitter.Unify(OneValue, OneConstant);
				Emitter.EndFailureContext(Done, Id);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefSet(Var, FortyTwo);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(42)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("fail leniently after executing EndFailureContext", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex AddResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(AddResult, FortyTwo);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, OneValue, OneConstant);
				Emitter.Unify(AddResult, UnifyTemp); // this will fail, 2 != 42
				Emitter.EndFailureContext(Done, Id);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefSet(Var, FortyTwo);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.Unify(OneValue, OneConstant);
				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(42)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("fail/succeed leniently after executing EndFailureContext", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex FortyThree = Emitter.AllocateConstant(VInt(43));
				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, OneConstant);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, TestValue, ZeroConstant);
				Emitter.Unify(OneValue, UnifyTemp); // Fails if argument doesn't equal 1
				Emitter.EndFailureContext(Done, Id);
				Emitter.RefSet(Var, FortyThree);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefSet(Var, FortyTwo);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.RefGet(Return, Var); // Make sure this waits till effeects in the if/then/else
				Emitter.Unify(TestValue, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					int X = I % 2;
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(X));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(X == 1 ? 43 : 42)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("Nested suspended contexts with inner lenient success", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex FortyThree = Emitter.AllocateConstant(VInt(43));
				const FConstantIndex Ten = Emitter.AllocateConstant(VInt(10));
				const FConstantIndex Twenty = Emitter.AllocateConstant(VInt(20));
				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex LenientArg = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex InnerValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, OneConstant);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);

				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					const FOpEmitter::FLabel InnerFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
					Emitter.BeginFailureContext(InnerFail, Id2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, LenientArg, ZeroConstant);
					Emitter.Unify(OneValue, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.RefSet(Var, Ten);
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerFail);
					Emitter.RefSet(Var, Twenty);
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerDone);
				}

				Emitter.EndFailureContext(Done, Id);
				Emitter.RefGet(Temp, Var);
				Emitter.Add(Temp2, Temp, OneConstant);
				Emitter.RefSet(Var, Temp2);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefGet(Temp, Var);
				Emitter.Add(Temp2, Temp, TwoConstant);
				Emitter.RefSet(Var, Temp2);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.Unify(LenientArg, ArgumentRegister);
				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					int X = I % 2;
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(X));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(X == 1 ? 11 : 21)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("Nested suspended contexts with double lenient failure", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex LenientArg = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, OneConstant);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);

				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					const FOpEmitter::FLabel InnerFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
					Emitter.BeginFailureContext(InnerFail, Id2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, LenientArg, ZeroConstant);
					Emitter.Unify(OneValue, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.Unify(OneValue, TwoConstant); // fail
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerFail);
					Emitter.Unify(OneValue, TwoConstant); // fail
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(Done, Id);
				Emitter.RefSet(Var, ZeroConstant);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefSet(Var, FortyTwo); // should always runs
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.Unify(LenientArg, ArgumentRegister);
				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					int X = I % 2;
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(X));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(42)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("Inner suspended failure context unlocks outer failure context to run", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& VarCell = VRef::New(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Ten = Emitter.AllocateConstant(VInt(10));
				const FConstantIndex Twenty = Emitter.AllocateConstant(VInt(20));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex LenientArg = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, OneConstant);
				Emitter.RefSet(Var, OneConstant);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id);

				{
					const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerFail = Emitter.AllocateLabel();
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerFail, Id2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, LenientArg, ZeroConstant);
					Emitter.Unify(OneValue, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.RefSet(Var, Ten);
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerFail);
					Emitter.RefSet(Var, Twenty);
					Emitter.EndBranch(InnerDone);

					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(Done, Id);
				Emitter.RefGet(Temp, Var);
				Emitter.Add(Temp2, Temp, OneConstant);
				Emitter.RefSet(Var, Temp2);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(OnFail);
				Emitter.RefSet(Var, FortyTwo); // should never run
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);
				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientArg, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VarCell.SetNonTransactionally(Context, VInt(0));
					int X = I % 2;
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(X));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(X == 1 ? 11 : 21)));
					check(Result.Value == VarCell.Get(Context));
				}
			});
		});

		It("Suspended failure context in loops", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// var Counter1:int = 0
				// var Counter2:int = 0
				// One:int;
				// loop {
				//     if (Counter1 = 5)
				//     {
				//         break;
				//     }
				//     else
				//     {
				//         set Counter1 += One;
				//         if (true?)
				//         {
				//             set Counter2 += Counter1 * 2;
				//         }
				//     }
				//     One = 1;
				// }

				VRef& VarCounter1 = VRef::New(Context);
				VRef& VarCounter2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Five = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex Counter = Emitter.AllocateConstant(VValue(VarCounter1));
				const FConstantIndex Counter2 = Emitter.AllocateConstant(VValue(VarCounter2));
				const FRegisterIndex ToAdd = Emitter.AllocateRegister();
				const FRegisterIndex ToAdd2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex LenientOne = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NotFive = Emitter.AllocateLabel();
				const FOpEmitter::FLabel IfDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DummyFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LoopAround = Emitter.AllocateLabel();

				Emitter.RefSet(Counter, Zero);
				Emitter.RefSet(Counter2, Zero);

				Emitter.Move(ToAdd, One);
				const FOpEmitter::FLabel LoopHeader = Emitter.AllocateAndBindLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(NotFive, Id);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, Counter);
				Emitter.Unify(Temp, Five);
				Emitter.EndFailureContext(Done, Id);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(NotFive);

				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, Counter);
				Emitter.Add(Temp2, Temp, ToAdd);
				Emitter.RefSet(Counter, Temp2);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LoopAround, Id2);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientOne, Zero);
				Emitter.Unify(LenientOne, UnifyTemp); // always true
				Emitter.EndFailureContext(LoopAround, Id2);

				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.Reset(Temp3);
				Emitter.RefGet(Temp, Counter);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, Counter2);
				Emitter.Add(Temp3, Temp2, Temp);
				Emitter.RefSet(Counter2, Temp3);
				Emitter.EndBranch(LoopAround);

				Emitter.BindLabel(LoopAround);
				Emitter.Unify(LenientOne, One);
				Emitter.Jump(LoopHeader);

				Emitter.BindLabel(Done);
				Emitter.Return(Zero);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VInt::Eq(Context, VarCounter1.Get(Context).AsInt(), VInt(5)));
					check(VInt::Eq(Context, VarCounter2.Get(Context).AsInt(), VInt(4 * 4 + 3 * 3 + 2 * 2 + 1 * 1)));
				}
			});
		});

		It("Suspended failure context in loops 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// var Counter1:int = 0
				// var Counter2:int = 0
				// loop {
				//     if (Counter1 = 5)
				//     {
				//         break;
				//     }
				//     else
				//     {
				//         set Counter1 += One;
				//         if (true?)
				//         {
				//             set Counter2 += Counter1 * 2;
				//         }
				//     }
				//     One:int = 1;
				// }

				VRef& VarCounter1 = VRef::New(Context);
				VRef& VarCounter2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Five = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex Counter = Emitter.AllocateConstant(VValue(VarCounter1));
				const FConstantIndex Counter2 = Emitter.AllocateConstant(VValue(VarCounter2));
				const FRegisterIndex ToAdd = Emitter.AllocateRegister();
				const FRegisterIndex ToAdd2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex LenientOne = Emitter.AllocateRegister();

				const FOpEmitter::FLabel NotFive = Emitter.AllocateLabel();
				const FOpEmitter::FLabel IfDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DummyFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LoopAround = Emitter.AllocateLabel();

				Emitter.RefSet(Counter, Zero);
				Emitter.RefSet(Counter2, Zero);

				Emitter.Move(ToAdd, One);
				const FOpEmitter::FLabel LoopHeader = Emitter.AllocateAndBindLabel();
				Emitter.Reset(LenientOne);
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(NotFive, Id);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, Counter);
				Emitter.Unify(Temp, Five);
				Emitter.EndFailureContext(Done, Id);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(NotFive);

				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, Counter);
				Emitter.Add(Temp2, Temp, ToAdd);
				Emitter.RefSet(Counter, Temp2);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LoopAround, Id2);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientOne, Zero);
				Emitter.Unify(LenientOne, UnifyTemp); // always true
				Emitter.EndFailureContext(LoopAround, Id2);

				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.Reset(Temp3);
				Emitter.RefGet(Temp, Counter);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, Counter2);
				Emitter.Add(Temp3, Temp2, Temp);
				Emitter.RefSet(Counter2, Temp3);
				Emitter.EndBranch(LoopAround);

				Emitter.BindLabel(LoopAround);
				Emitter.Unify(LenientOne, One);
				Emitter.Jump(LoopHeader);

				Emitter.BindLabel(Done);
				Emitter.Return(Zero);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VInt::Eq(Context, VarCounter1.Get(Context).AsInt(), VInt(5)));
					check(VInt::Eq(Context, VarCounter2.Get(Context).AsInt(), VInt(4 * 4 + 3 * 3 + 2 * 2 + 1 * 1)));
				}
			});
		});

		It("Suspended failure context should capture frame", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex LenientOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueTwo = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.RefSet(Var, Zero);
				Emitter.Move(ValueOne, One);
				Emitter.Move(ValueTwo, Two);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Done, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientOne, Zero);
				Emitter.Unify(LenientOne, UnifyTemp); // succeeds always
				Emitter.EndFailureContext(Done, Id);
				Emitter.Add(Temp1, ValueOne, ValueTwo);
				Emitter.RefSet(Var, Temp1);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);

				// frame should be captured, so this shouldn't matter
				Emitter.Reset(ValueOne);
				Emitter.Reset(ValueTwo);
				Emitter.Unify(ValueOne, FortyTwo);
				Emitter.Unify(ValueTwo, FortyTwo);

				Emitter.RefGet(Temp2, Var);
				Emitter.Unify(LenientOne, One);
				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 2)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(1 + 2)));
				}
			});
		});

		It("Suspended failure context should capture frame 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex LenientOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueTwo = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.RefSet(Var, Zero);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Done, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientOne, Zero);
				Emitter.Unify(LenientOne, UnifyTemp); // succeeds always
				Emitter.EndFailureContext(Done, Id);
				Emitter.Add(Temp1, ValueOne, ValueTwo);
				Emitter.RefSet(Var, Temp1);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);

				Emitter.RefGet(Temp2, Var);
				Emitter.Unify(LenientOne, One);
				Emitter.Unify(ValueOne, One);
				Emitter.Unify(ValueTwo, Two);
				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 2)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(1 + 2)));
				}
			});
		});

		It("Suspended failure context should capture frame 3", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex FortyTwo = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex LenientOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueOne = Emitter.AllocateRegister();
				const FRegisterIndex ValueTwo = Emitter.AllocateRegister();
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.RefSet(Var, Zero);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Done, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientOne, Zero);
				Emitter.Unify(LenientOne, UnifyTemp); // succeeds always
				Emitter.EndFailureContext(Done, Id);
				Emitter.Add(Temp1, ValueOne, ValueTwo);
				Emitter.RefSet(Var, Temp1);
				Emitter.EndBranch(Done);

				Emitter.BindLabel(Done);

				Emitter.RefGet(Temp2, Var);
				Emitter.Unify(ValueOne, One);
				Emitter.Unify(ValueTwo, Two);
				Emitter.Unify(LenientOne, One);
				Emitter.Return(Temp2);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1 + 2)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(1 + 2)));
				}
			});
		});

		It("Empty suspended then/else defs effect token", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex LenientArgument = Emitter.AllocateRegister();

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, One);
				Emitter.RefSet(Var, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Done, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, LenientArgument, Zero);
				Emitter.Unify(OneValue, UnifyTemp);
				Emitter.EndFailureContext(Done, Id);
				Emitter.BindLabel(Done);

				Emitter.RefSet(Var, Two);
				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientArgument, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					int X = I % 2;
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(X));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(2)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(2)));
				}
			});
		});
	});

	Describe("Lenient function call creates another suspension", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* MakeMoreSuspensions = nullptr;
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FRegisterIndex Return = Emitter.AllocateRegister();
					const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
					Emitter.Add(Return, ArgumentRegister, Zero);
					Emitter.Return(Return);

					MakeMoreSuspensions = &MakeFunction(Context, Emitter);
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex LenientArg = Emitter.AllocateRegister();
				const FRegisterIndex LenientFunc = Emitter.AllocateRegister();

				Emitter.Call(Return, LenientFunc, TArray<FValueOperand>{LenientArg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Unify(LenientFunc, Emitter.AllocateConstant(VValue(*MakeMoreSuspensions)));
				Emitter.Unify(LenientArg, ArgumentRegister);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Comparison operations", [this]() {
		It("Simple Double Neq", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 5.3
				// if (value != 0.0 != 1.5 != 2.7)
				//    value = 40.1
				// if (value != 123.0 != 100.5 != 32.9)
				//    value = 32.9
				// if (value != 5.3)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const5_3 = Emitter.AllocateConstant(VFloat(5.3));
				const FConstantIndex Const40_1 = Emitter.AllocateConstant(VFloat(40.1));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				// Set1
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const1_5 = Emitter.AllocateConstant(VFloat(1.5));
				const FConstantIndex Const2_7 = Emitter.AllocateConstant(VFloat(2.7));

				// Set2
				const FConstantIndex Const123_0 = Emitter.AllocateConstant(VFloat(123.0));
				const FConstantIndex Const100_5 = Emitter.AllocateConstant(VFloat(100.5));
				const FConstantIndex Const32_9 = Emitter.AllocateConstant(VFloat(32.9));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInSet1 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotInSet2 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotOurOriginalValue = Emitter.AllocateLabel();

				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();
				// --------------------

				Emitter.RefSet(ConstValue, Const5_3);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet1, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegValue, Const0_0);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Neq(UnifyTemp, RegTempLogicResult, Const1_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.Neq(UnifyTemp2, RegTempLogicResult, Const2_7);
				Emitter.Unify(RegTempLogicResult, UnifyTemp2);
				Emitter.EndFailureContext(LabelNotInSet1, Id);

				Emitter.RefSet(ConstValue, Const40_1);

				Emitter.BindLabel(LabelNotInSet1);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet2, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegValue, Const123_0);
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Neq(UnifyTemp3, RegTempLogicResult, Const100_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.Neq(UnifyTemp4, RegTempLogicResult, Const32_9);
				Emitter.Unify(RegTempLogicResult, UnifyTemp4);
				Emitter.EndFailureContext(LabelNotInSet2, Id2);

				Emitter.RefSet(ConstValue, Const32_9);

				Emitter.BindLabel(LabelNotInSet2);

				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotOurOriginalValue, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegValue, Const5_3);
				Emitter.EndFailureContext(LabelNotOurOriginalValue, Id3);

				// Value = 42.0
				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelNotOurOriginalValue);

				// --------------------

				Emitter.BindLabel(LabelDone);
				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("Simple Double Lt", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 5.3
				// if (value < 0.0 < 1.5 < 2.7)
				//    value = 40.1
				// if (value < 123.0 < 100.5 < 32.9)
				//    value = 32.9
				// if (value < 5.3)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const5_3 = Emitter.AllocateConstant(VFloat(5.3));
				const FConstantIndex Const40_1 = Emitter.AllocateConstant(VFloat(40.1));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				// Set1
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const1_5 = Emitter.AllocateConstant(VFloat(1.5));
				const FConstantIndex Const2_7 = Emitter.AllocateConstant(VFloat(2.7));

				// Set2
				const FConstantIndex Const123_0 = Emitter.AllocateConstant(VFloat(123.0));
				const FConstantIndex Const100_5 = Emitter.AllocateConstant(VFloat(100.5));
				const FConstantIndex Const32_9 = Emitter.AllocateConstant(VFloat(32.9));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInSet1 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotInSet2 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotOurOriginalValue = Emitter.AllocateLabel();

				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();
				// --------------------

				Emitter.RefSet(ConstValue, Const5_3);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet1, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const0_0);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Lt(UnifyTemp, RegTempLogicResult, Const1_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.Lt(UnifyTemp2, RegTempLogicResult, Const2_7);
				Emitter.Unify(RegTempLogicResult, UnifyTemp2);
				Emitter.EndFailureContext(LabelNotInSet1, Id);

				Emitter.RefSet(ConstValue, Const40_1);

				Emitter.BindLabel(LabelNotInSet1);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet2, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const123_0);
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Lt(UnifyTemp3, RegTempLogicResult, Const100_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.Lt(UnifyTemp4, RegTempLogicResult, Const32_9);
				Emitter.Unify(RegTempLogicResult, UnifyTemp4);
				Emitter.EndFailureContext(LabelNotInSet2, Id2);

				Emitter.RefSet(ConstValue, Const32_9);

				Emitter.BindLabel(LabelNotInSet2);

				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotOurOriginalValue, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const5_3);
				Emitter.EndFailureContext(LabelNotOurOriginalValue, Id3);

				// Value = 42.0
				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelNotOurOriginalValue);

				// --------------------

				Emitter.BindLabel(LabelDone);
				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(32.9));
				}
			});
		});

		It("Simple Double Lte", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 5.3
				// if (value <= 0.0 <= 1.5 <= 2.7)
				//    value = 40.1
				// if (value <= 123.0 <= 100.5 <= 32.9)
				//    value = 32.9
				// if (value <= 5.3)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const5_3 = Emitter.AllocateConstant(VFloat(5.3));
				const FConstantIndex Const40_1 = Emitter.AllocateConstant(VFloat(40.1));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				// Set1
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const1_5 = Emitter.AllocateConstant(VFloat(1.5));
				const FConstantIndex Const2_7 = Emitter.AllocateConstant(VFloat(2.7));

				// Set2
				const FConstantIndex Const123_0 = Emitter.AllocateConstant(VFloat(123.0));
				const FConstantIndex Const100_5 = Emitter.AllocateConstant(VFloat(100.5));
				const FConstantIndex Const32_9 = Emitter.AllocateConstant(VFloat(32.9));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInSet1 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotInSet2 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotOurOriginalValue = Emitter.AllocateLabel();

				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();
				// --------------------

				Emitter.RefSet(ConstValue, Const5_3);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet1, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const0_0);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Lte(UnifyTemp, RegTempLogicResult, Const1_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.Lte(UnifyTemp2, RegTempLogicResult, Const2_7);
				Emitter.Unify(RegTempLogicResult, UnifyTemp2);
				Emitter.EndFailureContext(LabelNotInSet1, Id);

				Emitter.RefSet(ConstValue, Const40_1);

				Emitter.BindLabel(LabelNotInSet1);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet2, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const123_0);
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Lte(UnifyTemp3, RegTempLogicResult, Const100_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.Lte(UnifyTemp4, RegTempLogicResult, Const32_9);
				Emitter.Unify(RegTempLogicResult, UnifyTemp4);
				Emitter.EndFailureContext(LabelNotInSet2, Id2);

				Emitter.RefSet(ConstValue, Const32_9);

				Emitter.BindLabel(LabelNotInSet2);

				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotOurOriginalValue, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const5_3);
				Emitter.EndFailureContext(LabelNotOurOriginalValue, Id3);

				// Value = 42.0
				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelNotOurOriginalValue);

				// --------------------

				Emitter.BindLabel(LabelDone);
				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(32.9));
				}
			});
		});

		It("Simple Double Gt", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 5.3
				// if (value > 0.0 > 1.5 > 2.7)
				//    value = 40.1
				// if (value > 123.0 > 100.5 > 32.9)
				//    value = 32.9
				// if (value > 5.3)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const5_3 = Emitter.AllocateConstant(VFloat(5.3));
				const FConstantIndex Const40_1 = Emitter.AllocateConstant(VFloat(40.1));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				// Set1
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const1_5 = Emitter.AllocateConstant(VFloat(1.5));
				const FConstantIndex Const2_7 = Emitter.AllocateConstant(VFloat(2.7));

				// Set2
				const FConstantIndex Const123_0 = Emitter.AllocateConstant(VFloat(123.0));
				const FConstantIndex Const100_5 = Emitter.AllocateConstant(VFloat(100.5));
				const FConstantIndex Const32_9 = Emitter.AllocateConstant(VFloat(32.9));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInSet1 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotInSet2 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotOurOriginalValue = Emitter.AllocateLabel();

				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();
				// --------------------

				Emitter.RefSet(ConstValue, Const5_3);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet1, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue, Const0_0);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Gt(UnifyTemp, RegTempLogicResult, Const1_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.Gt(UnifyTemp2, RegTempLogicResult, Const2_7);
				Emitter.Unify(RegTempLogicResult, UnifyTemp2);
				Emitter.EndFailureContext(LabelNotInSet1, Id);

				Emitter.RefSet(ConstValue, Const40_1);

				Emitter.BindLabel(LabelNotInSet1);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet2, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue, Const123_0);
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Gt(UnifyTemp3, RegTempLogicResult, Const100_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.Gt(UnifyTemp4, RegTempLogicResult, Const32_9);
				Emitter.Unify(RegTempLogicResult, UnifyTemp4);
				Emitter.EndFailureContext(LabelNotInSet2, Id2);

				Emitter.RefSet(ConstValue, Const32_9);

				Emitter.BindLabel(LabelNotInSet2);

				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotOurOriginalValue, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue, Const5_3);
				Emitter.EndFailureContext(LabelNotOurOriginalValue, Id3);

				// Value = 42.0
				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelNotOurOriginalValue);

				// --------------------

				Emitter.BindLabel(LabelDone);
				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("Simple Double Gte", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 5.3
				// if (value >= 0.0 >= 1.5 >= 2.7)
				//    value = 40.1
				// if (value >= 123.0 >= 100.5 >= 32.9)
				//    value = 32.9
				// if (value >= 5.3)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const5_3 = Emitter.AllocateConstant(VFloat(5.3));
				const FConstantIndex Const40_1 = Emitter.AllocateConstant(VFloat(40.1));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				// Set1
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const1_5 = Emitter.AllocateConstant(VFloat(1.5));
				const FConstantIndex Const2_7 = Emitter.AllocateConstant(VFloat(2.7));

				// Set2
				const FConstantIndex Const123_0 = Emitter.AllocateConstant(VFloat(123.0));
				const FConstantIndex Const100_5 = Emitter.AllocateConstant(VFloat(100.5));
				const FConstantIndex Const32_9 = Emitter.AllocateConstant(VFloat(32.9));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInSet1 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotInSet2 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotOurOriginalValue = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const5_3);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet1, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue, Const0_0);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Gte(UnifyTemp, RegTempLogicResult, Const1_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp);
				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.Gte(UnifyTemp2, RegTempLogicResult, Const2_7);
				Emitter.Unify(RegTempLogicResult, UnifyTemp2);
				Emitter.EndFailureContext(LabelNotInSet1, Id);

				Emitter.RefSet(ConstValue, Const40_1);

				Emitter.BindLabel(LabelNotInSet1);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInSet2, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue, Const123_0);
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Gte(UnifyTemp3, RegTempLogicResult, Const100_5);
				Emitter.Unify(RegTempLogicResult, UnifyTemp3);
				const FRegisterIndex UnifyTemp4 = Emitter.AllocateRegister();
				Emitter.Gte(UnifyTemp4, RegTempLogicResult, Const32_9);
				Emitter.Unify(RegTempLogicResult, UnifyTemp4);
				Emitter.EndFailureContext(LabelNotInSet2, Id2);

				Emitter.RefSet(ConstValue, Const32_9);

				Emitter.BindLabel(LabelNotInSet2);

				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotOurOriginalValue, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue, Const5_3);
				Emitter.EndFailureContext(LabelNotOurOriginalValue, Id3);

				// Value = 42.0
				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelNotOurOriginalValue);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("Value != NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// if (value != NaN1)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));

				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelAfterComparison, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegValue, ConstNaN);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelAfterComparison);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("Value < NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// if (value < NaN1)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, ConstNaN);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("Value <= NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// if (value <= NaN1)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, ConstNaN);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("Value > NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// if (value > NaN1)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue, ConstNaN);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("Value >= NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// if (value >= NaN1)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue, ConstNaN);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("NaN != NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// NaN2 = 0.0/0.0
				// if (NaN1 != NaN2)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN1 = Emitter.AllocateConstant(VFloat::NaN());
				const FConstantIndex ConstNaN2 = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, ConstNaN1, ConstNaN2);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("NaN < NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// NaN2 = 0.0/0.0
				// if (NaN1 < NaN2)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN1 = Emitter.AllocateConstant(VFloat::NaN());
				const FConstantIndex ConstNaN2 = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, ConstNaN1, ConstNaN2);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("NaN <= NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// NaN2 = 0.0/0.0
				// if (NaN1 <= NaN2)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN1 = Emitter.AllocateConstant(VFloat::NaN());
				const FConstantIndex ConstNaN2 = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, ConstNaN1, ConstNaN2);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("NaN > NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// NaN2 = 0.0/0.0
				// if (NaN1 > NaN2)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN1 = Emitter.AllocateConstant(VFloat::NaN());
				const FConstantIndex ConstNaN2 = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, ConstNaN1, ConstNaN2);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(0.0));
				}
			});
		});

		It("NaN >= NaN", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1 = 0.0/0.0
				// NaN2 = 0.0/0.0
				// if (NaN1 >= NaN2)
				//    value = 42.0

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0_0 = Emitter.AllocateConstant(VFloat(0.0));
				const FConstantIndex Const42_0 = Emitter.AllocateConstant(VFloat(42.0));
				const FConstantIndex ConstNaN1 = Emitter.AllocateConstant(VFloat::NaN());
				const FConstantIndex ConstNaN2 = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonFail = Emitter.AllocateLabel();

				// --------------------

				Emitter.RefSet(ConstValue, Const0_0);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonFail, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, ConstNaN1, ConstNaN2);
				Emitter.EndFailureContext(LabelComparisonFail, Id);

				Emitter.RefSet(ConstValue, Const42_0);

				Emitter.BindLabel(LabelComparisonFail);

				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsFloat() && VarValue.Get(Context).AsFloat() == VFloat(42.0));
				}
			});
		});

		It("Array(NaN) <> Array(NaN)", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// NaN1Array1 = Array(0.0/0.0)
				// NaN2Array2 = Array(0.0/0.0)
				// if (NaN1Array1 <> NaN2Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex ConstNaN = Emitter.AllocateConstant(VFloat::NaN());

				const FConstantIndex ConstArraySize = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1Elem0 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2Elem0 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{ConstNaN});
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{ConstNaN});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.Jump(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(84)));
				}
			});
		});

		It("Array(1,2,3) <> Array(1,2,3)", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3)
				// Array2 = Array(1,2,3)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3});
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Const2, Const3});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.Jump(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(84)));
				}
			});
		});

		It("Array(1,2,3) <> Array(1,2) - unequal lengths are never equal", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3)
				// Array2 = Array(1,2)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));

				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3});
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Const2});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.Jump(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(42)));
				}
			});
		});

		It("Array(1,2,3) <> Array(1,3,2)", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3)
				// Array2 = Array(1,3,2)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3});
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Const3, Const2});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.Jump(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(42)));
				}
			});
		});

		It("Lenient Array(1,2,3) <> Array(1,??,3)", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3)
				// Array2 = Array(1,??,3)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				const FRegisterIndex Blank = Emitter.AllocateRegister();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3});

				// ---Don't assign Array2[1] = 2 just yet---
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Blank, Const3});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.EndBranch(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				// Unify Array2[1] = 2 which allows the comparison to continue
				Emitter.Reset(RegArrayElem);
				Emitter.Call(RegArrayElem, RegArray2, TArray<FValueOperand>{Const1}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // Get Array2 element 1 = 2
				Emitter.Unify(RegArrayElem, Const2);

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(84)));
				}
			});
		});

		It("Multi-lenient Array(1,2,3,??,5) <> Array(1,??,3,4,5)", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3,??,5)
				// Array2 = Array(1,??,3,4,5)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const4 = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex Const5 = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				const FRegisterIndex Blank1 = Emitter.AllocateRegister();
				const FRegisterIndex Blank2 = Emitter.AllocateRegister();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				// ---Don't assign Array1[3] = 4 just yet---
				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3, Blank1, Const5});

				// ---Don't assign Array2[1] = 2 just yet---
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Blank2, Const3, Const4, Const5});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.EndBranch(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				// Unify Array1[3] = 4 which allows the comparison to continue
				Emitter.Reset(RegArrayElem);
				Emitter.Call(RegArrayElem, RegArray1, TArray<FValueOperand>{Const3}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // Get Array1 element 3 = 4
				Emitter.Unify(RegArrayElem, Const4);

				// Unify Array2[1] = 2 which allows the comparison to continue
				Emitter.Reset(RegArrayElem);
				Emitter.Call(RegArrayElem, RegArray2, TArray<FValueOperand>{Const1}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false); // Get Array2 element 1 = 2
				Emitter.Unify(RegArrayElem, Const2);

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(84)));
				}
			});
		});

		It("Lenient Array(1,2,3) <> Array(1,??,4) that doesn't need to be resolved", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// value = 0
				// Array1 = Array(1,2,3)
				// Array2 = Array(1,??,4)
				// if (Array1 <> Array2)
				//    value = 42
				// else
				//    value = 82

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const4 = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex Const42 = Emitter.AllocateConstant(VInt(42));
				const FConstantIndex Const84 = Emitter.AllocateConstant(VInt(84));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegArray1 = Emitter.AllocateRegister();
				const FRegisterIndex RegArray2 = Emitter.AllocateRegister();

				const FRegisterIndex RegArrayElem = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelComparisonElse = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				const FRegisterIndex Blank = Emitter.AllocateRegister();

				// --------------------
				Emitter.RefSet(ConstValue, Const0);

				Emitter.NewArray(RegArray1, TArray<FValueOperand>{Const1, Const2, Const3});

				// ---Don't assign Array2[1] = 2---
				Emitter.NewArray(RegArray2, TArray<FValueOperand>{Const1, Blank, Const4});

				// if (Array1 <> Array2)
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelComparisonElse, Id);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Neq(RegTempLogicResult, RegArray1, RegArray2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// then
				//   value = 42
				Emitter.RefSet(ConstValue, Const42);
				Emitter.EndBranch(LabelAfterComparison);

				// else
				//   value = 84
				Emitter.BindLabel(LabelComparisonElse);

				Emitter.RefSet(ConstValue, Const84);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);
				// --------------------

				Emitter.Return(ConstValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(42)));
				}
			});
		});

		It("Lenient int Lt", [this]() {
			// value1 = ??
			// value2 = ??
			// if (value1 < value2)
			//     result = value1 + value2
			// else
			//     result = value2 - value1
			//
			// value1 = 123 (unify)
			// value2 = 987 (unify)
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarResult = VRef::New(Context);
				VRef& VarValue1 = VRef::New(Context);
				VRef& VarValue2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex ConstResult = Emitter.AllocateConstant(VValue(VarResult));
				const FConstantIndex ConstValue1 = Emitter.AllocateConstant(VValue(VarValue1));
				const FConstantIndex ConstValue2 = Emitter.AllocateConstant(VValue(VarValue2));

				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const123 = Emitter.AllocateConstant(VInt(123));
				const FConstantIndex Const987 = Emitter.AllocateConstant(VInt(987));

				const FRegisterIndex RegResult = Emitter.AllocateRegister();
				const FRegisterIndex RegValue1 = Emitter.AllocateRegister();
				const FRegisterIndex RegValue2 = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelElseCase = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				Emitter.RefSet(ConstResult, Const0);

				// -------------------------
				// if value1 < value2
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelElseCase, Id);

				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue1, RegValue2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// result = value1 + value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Add(RegResult, RegValue1, RegValue2);
				Emitter.RefSet(ConstResult, RegResult);

				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelElseCase);

				// result = value1 - value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Sub(RegResult, RegValue2, RegValue1);
				Emitter.RefSet(ConstResult, RegResult);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);

				// Now we can fill out our values to complete the comparison
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, ConstValue1);
				Emitter.Unify(RegValue1, UnifyTemp);
				Emitter.Unify(RegValue1, Const123);
				Emitter.RefSet(ConstValue1, RegValue1);

				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp2, ConstValue2);
				Emitter.Unify(RegValue2, UnifyTemp2);
				Emitter.Unify(RegValue2, Const987);
				Emitter.RefSet(ConstValue2, RegValue2);

				// --------------------

				Emitter.Return(ConstResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarResult.Get(Context).IsInt() && VInt::Eq(Context, VarResult.Get(Context).AsInt(), VInt(123 + 987)));
				}
			});
		});

		It("Lenient int Gt", [this]() {
			// value1 = ??
			// value2 = ??
			// if (value1 > value2)
			//     result = value1 + value2
			// else
			//     result = value2 - value1
			//
			// value1 = 123 (unify)
			// value2 = 987 (unify)
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarResult = VRef::New(Context);
				VRef& VarValue1 = VRef::New(Context);
				VRef& VarValue2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex ConstResult = Emitter.AllocateConstant(VValue(VarResult));
				const FConstantIndex ConstValue1 = Emitter.AllocateConstant(VValue(VarValue1));
				const FConstantIndex ConstValue2 = Emitter.AllocateConstant(VValue(VarValue2));

				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const123 = Emitter.AllocateConstant(VInt(123));
				const FConstantIndex Const987 = Emitter.AllocateConstant(VInt(987));

				const FRegisterIndex RegResult = Emitter.AllocateRegister();
				const FRegisterIndex RegValue1 = Emitter.AllocateRegister();
				const FRegisterIndex RegValue2 = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelElseCase = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				Emitter.RefSet(ConstResult, Const0);

				// -------------------------
				// if value1 < value2
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelElseCase, Id);

				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue1, RegValue2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// result = value1 + value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Add(RegResult, RegValue1, RegValue2);
				Emitter.RefSet(ConstResult, RegResult);

				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelElseCase);

				// result = value1 - value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Sub(RegResult, RegValue2, RegValue1);
				Emitter.RefSet(ConstResult, RegResult);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);

				// Now we can fill out our values to complete the comparison
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, ConstValue1);
				Emitter.Unify(RegValue1, UnifyTemp);
				Emitter.Unify(RegValue1, Const123);
				Emitter.RefSet(ConstValue1, RegValue1);

				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp2, ConstValue2);
				Emitter.Unify(RegValue2, UnifyTemp2);
				Emitter.Unify(RegValue2, Const987);
				Emitter.RefSet(ConstValue2, RegValue2);

				// --------------------

				Emitter.Return(ConstResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarResult.Get(Context).IsInt() && VInt::Eq(Context, VarResult.Get(Context).AsInt(), VInt(987 - 123)));
				}
			});
		});

		It("Lenient int Lte", [this]() {
			// value1 = ??
			// value2 = ??
			// if (value1 <= value2)
			//     result = value1 + value2
			// else
			//     result = value2 - value1
			//
			// value1 = 123 (unify)
			// value2 = 123 (unify)
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarResult = VRef::New(Context);
				VRef& VarValue1 = VRef::New(Context);
				VRef& VarValue2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex ConstResult = Emitter.AllocateConstant(VValue(VarResult));
				const FConstantIndex ConstValue1 = Emitter.AllocateConstant(VValue(VarValue1));
				const FConstantIndex ConstValue2 = Emitter.AllocateConstant(VValue(VarValue2));

				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const123 = Emitter.AllocateConstant(VInt(123));

				const FRegisterIndex RegResult = Emitter.AllocateRegister();
				const FRegisterIndex RegValue1 = Emitter.AllocateRegister();
				const FRegisterIndex RegValue2 = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelElseCase = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				Emitter.RefSet(ConstResult, Const0);

				// -------------------------
				// if value1 < value2
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelElseCase, Id);

				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue1, RegValue2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// result = value1 + value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Add(RegResult, RegValue1, RegValue2);
				Emitter.RefSet(ConstResult, RegResult);

				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelElseCase);

				// result = value1 - value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Sub(RegResult, RegValue2, RegValue1);
				Emitter.RefSet(ConstResult, RegResult);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);

				// Now we can fill out our values to complete the comparison
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, ConstValue1);
				Emitter.Unify(RegValue1, UnifyTemp);
				Emitter.Unify(RegValue1, Const123);
				Emitter.RefSet(ConstValue1, RegValue1);

				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp2, ConstValue2);
				Emitter.Unify(RegValue2, UnifyTemp2);
				Emitter.Unify(RegValue2, Const123);
				Emitter.RefSet(ConstValue2, RegValue2);

				// --------------------

				Emitter.Return(ConstResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarResult.Get(Context).IsInt() && VInt::Eq(Context, VarResult.Get(Context).AsInt(), VInt(123 + 123)));
				}
			});
		});

		It("Lenient int Gte", [this]() {
			// value1 = ??
			// value2 = ??
			// if (value1 >= value2)
			//     result = value1 + value2
			// else
			//     result = value2 - value1
			//
			// value1 = 765 (unify)
			// value2 = 876 (unify)
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarResult = VRef::New(Context);
				VRef& VarValue1 = VRef::New(Context);
				VRef& VarValue2 = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex ConstResult = Emitter.AllocateConstant(VValue(VarResult));
				const FConstantIndex ConstValue1 = Emitter.AllocateConstant(VValue(VarValue1));
				const FConstantIndex ConstValue2 = Emitter.AllocateConstant(VValue(VarValue2));

				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const765 = Emitter.AllocateConstant(VInt(765));
				const FConstantIndex Const876 = Emitter.AllocateConstant(VInt(876));

				const FRegisterIndex RegResult = Emitter.AllocateRegister();
				const FRegisterIndex RegValue1 = Emitter.AllocateRegister();
				const FRegisterIndex RegValue2 = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelElseCase = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterComparison = Emitter.AllocateLabel();

				Emitter.RefSet(ConstResult, Const0);

				// -------------------------
				// if value1 < value2
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelElseCase, Id);

				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue1, RegValue2);
				Emitter.EndFailureContext(LabelAfterComparison, Id);

				// result = value1 + value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Add(RegResult, RegValue1, RegValue2);
				Emitter.RefSet(ConstResult, RegResult);

				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelElseCase);

				// result = value1 - value2
				Emitter.Reset(RegValue1);
				Emitter.RefGet(RegValue1, ConstValue1);
				Emitter.Reset(RegValue2);
				Emitter.RefGet(RegValue2, ConstValue2);

				Emitter.Reset(RegResult);
				Emitter.Sub(RegResult, RegValue2, RegValue1);
				Emitter.RefSet(ConstResult, RegResult);
				Emitter.EndBranch(LabelAfterComparison);

				Emitter.BindLabel(LabelAfterComparison);

				// Now we can fill out our values to complete the comparison
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp, ConstValue1);
				Emitter.Unify(RegValue1, UnifyTemp);
				Emitter.Unify(RegValue1, Const765);
				Emitter.RefSet(ConstValue1, RegValue1);

				const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
				Emitter.RefGet(UnifyTemp2, ConstValue2);
				Emitter.Unify(RegValue2, UnifyTemp2);
				Emitter.Unify(RegValue2, Const876);
				Emitter.RefSet(ConstValue2, RegValue2);

				// --------------------

				Emitter.Return(ConstResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(VarResult.Get(Context).IsInt() && VInt::Eq(Context, VarResult.Get(Context).AsInt(), VInt(876 - 765)));
				}
			});
		});

		It("Int Lt", [this]() {
			// value = 1024
			// loopcount = 0
			//
			// loop {
			//   if value < 32
			//     break;
			//   if value < 64
			//     value += 1
			//   if value < 128
			//     value += 2
			//   if value < 256
			//     value += 4
			//   if value < 512
			//     value += 8
			//
			//   value = value - 128
			//   loopcount += 1
			// }
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarValue = VRef::New(Context);
				VRef& VarLoopCount = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const4 = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex Const8 = Emitter.AllocateConstant(VInt(8));
				const FConstantIndex Const32 = Emitter.AllocateConstant(VInt(32));
				const FConstantIndex Const64 = Emitter.AllocateConstant(VInt(64));
				const FConstantIndex Const128 = Emitter.AllocateConstant(VInt(128));
				const FConstantIndex Const256 = Emitter.AllocateConstant(VInt(256));
				const FConstantIndex Const512 = Emitter.AllocateConstant(VInt(512));
				const FConstantIndex Const1024 = Emitter.AllocateConstant(VInt(1024));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));
				const FConstantIndex ConstLoopCount = Emitter.AllocateConstant(VValue(VarLoopCount));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegLoopCount = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();
				const FRegisterIndex RegTempValuePlusConst = Emitter.AllocateRegister();
				const FRegisterIndex RegTempValueSub128 = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLoopCountPlusOne = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotLt32 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt64 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt128 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt256 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt512 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();

				Emitter.RefSet(ConstValue, Const1024);
				Emitter.RefSet(ConstLoopCount, Const0);

				// loop:
				const FOpEmitter::FLabel LabelTopOfLoop = Emitter.AllocateAndBindLabel();

				// -------------------------
				// if <32 then break
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt32, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				// LogicResult = Value < 32;
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const32);
				Emitter.EndFailureContext(LabelDone, Id);
				// break
				Emitter.Jump(LabelDone);

				Emitter.BindLabel(LabelNotLt32);

				// -------------------------
				// if <64 then add 1
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt64, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const64);
				Emitter.EndFailureContext(LabelDone, Id2);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const1);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt64);

				// -------------------------
				// if <128 then add 2
				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt128, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const128);
				Emitter.EndFailureContext(LabelDone, Id3);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const2);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt128);

				// -------------------------
				// if <256 then add 4
				FFailureContextId Id4 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt256, Id4);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const256);
				Emitter.EndFailureContext(LabelDone, Id4);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const4);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt256);

				// -------------------------
				// if <512 then add 8
				FFailureContextId Id5 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt512, Id5);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lt(RegTempLogicResult, RegValue, Const512);
				Emitter.EndFailureContext(LabelDone, Id5);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const8);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt512);

				// -------------------------
				// Value = Value - 128
				Emitter.Reset(RegValue);
				Emitter.Reset(RegTempValueSub128);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Sub(RegTempValueSub128, RegValue, Const128);
				Emitter.RefSet(ConstValue, RegTempValueSub128);

				// LoopCount = LoopCount + 1
				Emitter.Reset(RegLoopCount);
				Emitter.Reset(RegTempLoopCountPlusOne);
				Emitter.RefGet(RegLoopCount, ConstLoopCount);
				Emitter.Add(RegTempLoopCountPlusOne, RegLoopCount, Const1);
				Emitter.RefSet(ConstLoopCount, RegTempLoopCountPlusOne);

				Emitter.Jump(LabelTopOfLoop);

				// End Loop
				Emitter.BindLabel(LabelDone);
				// -------------------

				Emitter.Return(Const0);

				// Loop |  Value
				//   1  |  896
				//   2  |  768
				//   3  |  640
				//   4  |  512
				//   5  |  384  +8
				//   6  |  264  +8
				//   7  |  144  +8+4
				//   8  |  28   break

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VarLoopCount.Get(Context).IsInt() && VInt::Eq(Context, VarLoopCount.Get(Context).AsInt(), VInt(8)));
					check(VarValue.Get(Context).IsInt() && VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(28)));
				}
			});
		});

		It("Int Lte", [this]() {
			// value = 1024
			// loopcount = 0
			//
			// loop {
			//   if value <= 32
			//     break;
			//   if value <= 64
			//     value += 1
			//   if value <= 128
			//     value += 2
			//   if value <= 256
			//     value += 4
			//   if value <= 512
			//     value += 8
			//
			//   value = value - 128
			//   loopcount += 1
			// }
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarValue = VRef::New(Context);
				VRef& VarLoopCount = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const4 = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex Const8 = Emitter.AllocateConstant(VInt(8));
				const FConstantIndex Const32 = Emitter.AllocateConstant(VInt(32));
				const FConstantIndex Const64 = Emitter.AllocateConstant(VInt(64));
				const FConstantIndex Const128 = Emitter.AllocateConstant(VInt(128));
				const FConstantIndex Const256 = Emitter.AllocateConstant(VInt(256));
				const FConstantIndex Const512 = Emitter.AllocateConstant(VInt(512));
				const FConstantIndex Const1024 = Emitter.AllocateConstant(VInt(1024));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));
				const FConstantIndex ConstLoopCount = Emitter.AllocateConstant(VValue(VarLoopCount));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegLoopCount = Emitter.AllocateRegister();

				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();
				const FRegisterIndex RegTempValuePlusConst = Emitter.AllocateRegister();
				const FRegisterIndex RegTempValueSub128 = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLoopCountPlusOne = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotLt32 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt64 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt128 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt256 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotLt512 = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();

				Emitter.RefSet(ConstValue, Const1024);
				Emitter.RefSet(ConstLoopCount, Const0);

				// loop:
				const FOpEmitter::FLabel LabelTopOfLoop = Emitter.AllocateAndBindLabel();

				// -------------------------
				// if <=32 then break
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt32, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const32);
				Emitter.EndFailureContext(LabelDone, Id);

				Emitter.Jump(LabelDone);

				Emitter.BindLabel(LabelNotLt32);

				// -------------------------
				// if <=64 then add 1
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt64, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const64);
				Emitter.EndFailureContext(LabelDone, Id2);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const1);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt64);

				// -------------------------
				// if <=128 then add 2
				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt128, Id3);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const128);
				Emitter.EndFailureContext(LabelDone, Id3);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const2);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt128);

				// -------------------------
				// if <=256 then add 4
				FFailureContextId Id4 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt256, Id4);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const256);
				Emitter.EndFailureContext(LabelDone, Id4);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const4);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt256);

				// -------------------------
				// if <=512 then add 8
				FFailureContextId Id5 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotLt512, Id5);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);

				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Lte(RegTempLogicResult, RegValue, Const512);
				Emitter.EndFailureContext(LabelDone, Id5);

				Emitter.Reset(RegTempValuePlusConst);
				Emitter.Add(RegTempValuePlusConst, RegValue, Const8);
				Emitter.RefSet(ConstValue, RegTempValuePlusConst);

				Emitter.BindLabel(LabelNotLt512);

				// -------------------------
				// Value = Value - 128
				Emitter.Reset(RegValue);
				Emitter.Reset(RegTempValueSub128);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Sub(RegTempValueSub128, RegValue, Const128);
				Emitter.RefSet(ConstValue, RegTempValueSub128);

				// LoopCount = LoopCount + 1
				Emitter.Reset(RegLoopCount);
				Emitter.Reset(RegTempLoopCountPlusOne);
				Emitter.RefGet(RegLoopCount, ConstLoopCount);
				Emitter.Add(RegTempLoopCountPlusOne, RegLoopCount, Const1);
				Emitter.RefSet(ConstLoopCount, RegTempLoopCountPlusOne);

				Emitter.Jump(LabelTopOfLoop);

				// End Loop
				Emitter.BindLabel(LabelDone);
				// -------------------

				Emitter.Return(Const0);

				// Loop |  Value
				//   1  |  896
				//   2  |  768
				//   3  |  640
				//   4  |  512  +8
				//   5  |  392  +8
				//   6  |  272  +8
				//   7  |  152  +8+4
				//   8  |  36   +8+4+2+1
				//   9  |  -77  break

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VInt::Eq(Context, VarLoopCount.Get(Context).AsInt(), VInt(9)));
					check(VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(-77)));
				}
			});
		});

		It("Integer Gt and Lt", [this]() {
			// value = 1
			// loop:
			//     value *= 2
			//     if ( value > 12 < 250)
			//        value *= 3
			//     if (value >= 576)
			//       exit
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarValue = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Const2 = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Const3 = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Const12 = Emitter.AllocateConstant(VInt(12));
				const FConstantIndex Const250 = Emitter.AllocateConstant(VInt(250));
				const FConstantIndex Const576 = Emitter.AllocateConstant(VInt(576));

				const FConstantIndex ConstValue = Emitter.AllocateConstant(VValue(VarValue));

				const FRegisterIndex RegValue = Emitter.AllocateRegister();
				const FRegisterIndex RegTempLogicResult = Emitter.AllocateRegister();
				const FRegisterIndex RegTempMathResult = Emitter.AllocateRegister();

				const FOpEmitter::FLabel LabelNotInRange = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelNotTooLarge = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();

				Emitter.RefSet(ConstValue, Const1);

				// -------------------------------
				const FOpEmitter::FLabel LabelTopOfLoop = Emitter.AllocateAndBindLabel();

				// -------------------------------
				// Value *= 2
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempMathResult);
				Emitter.Mul(RegTempMathResult, RegValue, Const2);
				Emitter.RefSet(ConstValue, RegTempMathResult);

				// -------------------------------
				//  if ( value > 12 < 250 )
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotInRange, Id);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gt(RegTempLogicResult, RegValue, Const12);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Lt(UnifyTemp, RegTempLogicResult, Const250);
				Emitter.Unify(RegTempLogicResult, UnifyTemp); // can we reuse?
				Emitter.EndFailureContext(LabelDone, Id);

				// value *= 3
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempMathResult);
				Emitter.Mul(RegTempMathResult, RegValue, Const3);
				Emitter.RefSet(ConstValue, RegTempMathResult);

				Emitter.BindLabel(LabelNotInRange);

				// -------------------------------
				// if value >= 500
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelNotTooLarge, Id2);
				Emitter.Reset(RegValue);
				Emitter.RefGet(RegValue, ConstValue);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Reset(RegTempLogicResult);
				Emitter.Gte(RegTempLogicResult, RegValue, Const576);
				Emitter.EndFailureContext(LabelDone, Id2);

				// break;
				Emitter.Jump(LabelDone);

				Emitter.BindLabel(LabelNotTooLarge);
				Emitter.Jump(LabelTopOfLoop);

				// -------------------------------
				Emitter.BindLabel(LabelDone);

				Emitter.Return(Const0);
				// Loop |  Value
				//   0  |  1    *2
				//   1  |  2    *2
				//   2  |  4    *2
				//   3  |  8    *2*3
				//   4  |  48   *2*3
				//   5  |  288  *2
				//   6  |  576  break

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VInt::Eq(Context, VarValue.Get(Context).AsInt(), VInt(576)));
				}
			});
		});

		It("Not Equals Taken from the lenient example above", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				// var Counter1:int = 0
				// var Counter2:int = 0
				// One:int;
				// loop {
				//     if (Counter1 != 5)
				//     {
				//         set Counter1 += One;
				//         if (true?)
				//         {
				//             set Counter2 += Counter1 * 2;
				//         }
				//     }
				//     else
				//     {
				//         break;
				//     }
				//     One = 1;
				// }

				VRef& VarCounter1 = VRef::New(Context);
				VRef& VarCounter2 = VRef::New(Context);

				const FConstantIndex ConstZero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex ConstOne = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex ConstTwo = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex ConstFive = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex ConstTrue = Emitter.AllocateConstant(VValue::FromBool(true));

				const FConstantIndex ConstCounter1 = Emitter.AllocateConstant(VValue(VarCounter1));
				const FConstantIndex ConstCounter2 = Emitter.AllocateConstant(VValue(VarCounter2));

				const FOpEmitter::FLabel LabelElseIsFive = Emitter.AllocateLabel();
				const FOpEmitter::FLabel LabelAfterIfElse = Emitter.AllocateLabel();

				const FOpEmitter::FLabel LabelDone = Emitter.AllocateLabel();
				const FRegisterIndex RegCounter1Temp = Emitter.AllocateRegister();
				const FRegisterIndex RegCounter1TempPlusOne = Emitter.AllocateRegister();
				const FRegisterIndex RegCounter1TempMulTwo = Emitter.AllocateRegister();

				const FRegisterIndex RegCounter2Temp = Emitter.AllocateRegister();
				const FRegisterIndex RegCounter2TempSum = Emitter.AllocateRegister();

				const FRegisterIndex RegLogicResult = Emitter.AllocateRegister();

				const FRegisterIndex RegLenientOne = Emitter.AllocateRegister();

				const FRegisterIndex RegAddOne = Emitter.AllocateRegister();
				Emitter.Move(RegAddOne, ConstOne);

				Emitter.RefSet(ConstCounter1, ConstZero);
				Emitter.RefSet(ConstCounter2, ConstZero);

				// loop:
				const FOpEmitter::FLabel LabelLoopHeader = Emitter.AllocateAndBindLabel();

				// if Counter1 != 5:
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelElseIsFive, Id);

				// RegCounterTemp = Counter
				Emitter.Reset(RegCounter1Temp);
				Emitter.RefGet(RegCounter1Temp, ConstCounter1);

				// LogicResult = Counter(Temp) != Constant_5;
				Emitter.Reset(RegLogicResult);
				Emitter.Neq(RegLogicResult, RegCounter1Temp, ConstFive); // RegLogicResult = RegCounter1Temp else fail

				Emitter.EndFailureContext(LabelDone, Id);

				// -------------------
				// Start if-case

				// set Counter1 += One;
				Emitter.Reset(RegCounter1Temp);
				Emitter.RefGet(RegCounter1Temp, ConstCounter1);

				Emitter.Reset(RegCounter1TempPlusOne);
				Emitter.Add(RegCounter1TempPlusOne, RegCounter1Temp, RegAddOne);
				Emitter.RefSet(ConstCounter1, RegCounter1TempPlusOne);

				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(LabelAfterIfElse, Id2);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, RegLenientOne, ConstZero);
				Emitter.Unify(RegLenientOne, UnifyTemp); // always true
				Emitter.EndFailureContext(LabelAfterIfElse, Id2);

				// set Counter2 += Counter1 * 2;
				// Load Counter1
				Emitter.Reset(RegCounter1Temp);
				Emitter.RefGet(RegCounter1Temp, ConstCounter1);

				// Counter1 * 2
				Emitter.Reset(RegCounter1TempMulTwo);
				Emitter.Mul(RegCounter1TempMulTwo, RegCounter1Temp, ConstTwo);

				// Load Counter2
				Emitter.Reset(RegCounter2Temp);
				Emitter.RefGet(RegCounter2Temp, ConstCounter2);

				// add terms  (Counter2, Counter1*2)
				Emitter.Reset(RegCounter2TempSum);
				Emitter.Add(RegCounter2TempSum, RegCounter2Temp, RegCounter1TempMulTwo);

				// set Counter2 with result
				Emitter.RefSet(ConstCounter2, RegCounter2TempSum);

				// End if-case (skip else-code)
				// -------------------
				Emitter.EndBranch(LabelAfterIfElse);

				// -------------------
				// Start else-case
				Emitter.BindLabel(LabelElseIsFive);
				// break - leave
				Emitter.EndBranch(LabelDone);
				// End else-case
				// -------------------

				Emitter.BindLabel(LabelAfterIfElse);

				// One = 1 (unify)
				Emitter.Unify(RegLenientOne, ConstOne);

				// Loop to the top
				Emitter.Jump(LabelLoopHeader);

				// End Loop
				Emitter.BindLabel(LabelDone);
				// -------------------

				Emitter.Return(ConstZero);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(VInt::Eq(Context, VarCounter1.Get(Context).AsInt(), VInt(5)));
					checkf(VInt::Eq(Context, VarCounter2.Get(Context).AsInt(), VInt(4 * 4 + 3 * 3 + 2 * 2 + 1 * 1)), TEXT("%lld != %lld"), VarCounter2.Get(Context).AsInt().AsInt64(), VInt(4 * 4 + 3 * 3 + 2 * 2 + 1 * 1).AsInt64());
				}
			});
		});

		It("Comparison with mixed int and rational operands", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// Returns 1 if `Arg <cmp> Rhs` holds, 0 if it fails. Arg is the function
				// argument so it can be an int or a rational at runtime.
				const auto Eval = [&Context](auto EmitCompare, VValue Lhs, VValue Rhs) -> int64 {
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FRegisterIndex RegResult = Emitter.AllocateRegister();

					const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
					const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex ConstRhs = Emitter.AllocateConstant(Rhs);

					const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

					FFailureContextId Id = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(OnFail, Id);
					EmitCompare(Emitter, ArgumentRegister, ConstRhs);
					Emitter.EndFailureContext(Done, Id);

					Emitter.Move(RegResult, Const1);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(OnFail);
					Emitter.Move(RegResult, Const0);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(Done);
					Emitter.Return(RegResult);

					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, Lhs);
					check(Result.IsReturn() && Result.Value.IsInt());
					return Result.Value.AsInt().AsInt64();
				};

				const auto Lt = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Lt(E.AllocateRegister(), L, R);
				};
				const auto Lte = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Lte(E.AllocateRegister(), L, R);
				};
				const auto Gt = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Gt(E.AllocateRegister(), L, R);
				};
				const auto Gte = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Gte(E.AllocateRegister(), L, R);
				};
				const auto Neq = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Neq(E.AllocateRegister(), L, R);
				};
				// Unify expresses equality, failing if the operands differ.
				const auto Eq = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Unify(L, R);
				};

				// 987/23 ~= 42.913, so the ints 42 and 43 straddle it.
				const auto Frac = [&Context]() -> VValue {
					return VValue(VRational::New(Context, VInt(987), VInt(23)));
				};
				// 84/2 reduces to 42/1: a VRational equal to the int 42.
				const auto WholeIs42 = [&Context]() -> VValue {
					return VValue(VRational::New(Context, VInt(84), VInt(2)));
				};
				const VValue Int42 = VInt(42);
				const VValue Int43 = VInt(43);

				check(Eval(Lt, Frac(), Int43) == 1);
				check(Eval(Lt, Frac(), Int42) == 0);
				check(Eval(Lte, Frac(), Int43) == 1);
				check(Eval(Gt, Frac(), Int42) == 1);
				check(Eval(Gt, Frac(), Int43) == 0);
				check(Eval(Gte, Frac(), Int42) == 1);

				check(Eval(Lt, Int42, Frac()) == 1);
				check(Eval(Lt, Int43, Frac()) == 0);
				check(Eval(Gt, Int43, Frac()) == 1);
				check(Eval(Gte, Int43, Frac()) == 1);
				check(Eval(Lte, Int43, Frac()) == 0);

				check(Eval(Lte, WholeIs42(), Int42) == 1);
				check(Eval(Gte, WholeIs42(), Int42) == 1);
				check(Eval(Lt, WholeIs42(), Int42) == 0);
				check(Eval(Gt, Int42, WholeIs42()) == 0);
				check(Eval(Lte, Int42, WholeIs42()) == 1);

				check(Eval(Neq, Frac(), Int43) == 1);
				check(Eval(Neq, Int43, Frac()) == 1);
				check(Eval(Neq, WholeIs42(), Int42) == 0);
				check(Eval(Neq, Int42, WholeIs42()) == 0);

				check(Eval(Eq, WholeIs42(), Int42) == 1);
				check(Eval(Eq, Int42, WholeIs42()) == 1);
				check(Eval(Eq, Frac(), Int43) == 0);
				check(Eval(Eq, Int43, Frac()) == 0);
			});
		});

		It("Fast-fail comparison with mixed int and rational operands", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// As above, but exercises the fused fast-fail comparison opcodes.
				const auto Eval = [&Context](auto EmitFastFailCompare, VValue Lhs, VValue Rhs) -> int64 {
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
					const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex ConstRhs = Emitter.AllocateConstant(Rhs);
					const FRegisterIndex RegResult = Emitter.AllocateRegister();

					const FRegisterIndex OuterToken = Emitter.AllocateRegister();
					const FRegisterIndex InnerToken = Emitter.AllocateRegister();
					const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

					EmitFastFailCompare(Emitter, InnerToken, ArgumentRegister, ConstRhs, OnFail);
					Emitter.EndFastFailureContext(OuterToken, InnerToken, Done);

					Emitter.Move(RegResult, Const1);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(OnFail);
					Emitter.Move(RegResult, Const0);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(Done);
					Emitter.Return(RegResult);

					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, Lhs);
					check(Result.IsReturn() && Result.Value.IsInt());
					return Result.Value.AsInt().AsInt64();
				};

				const auto LtFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.LtFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto LteFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.LteFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto GtFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.GtFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto GteFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.GteFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto EqFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.EqFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto NeqFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.NeqFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};

				// 987/23 ~= 42.913, so the ints 42 and 43 straddle it.
				const auto Frac = [&Context]() -> VValue {
					return VValue(VRational::New(Context, VInt(987), VInt(23)));
				};
				// 84/2 reduces to 42/1: a VRational equal to the int 42.
				const auto WholeIs42 = [&Context]() -> VValue {
					return VValue(VRational::New(Context, VInt(84), VInt(2)));
				};
				const VValue Int42 = VInt(42);
				const VValue Int43 = VInt(43);

				check(Eval(LtFF, Frac(), Int43) == 1);
				check(Eval(LtFF, Frac(), Int42) == 0);
				check(Eval(LteFF, Frac(), Int43) == 1);
				check(Eval(GtFF, Frac(), Int42) == 1);
				check(Eval(GteFF, Frac(), Int42) == 1);

				check(Eval(LtFF, Int42, Frac()) == 1);
				check(Eval(LtFF, Int43, Frac()) == 0);
				check(Eval(GtFF, Int43, Frac()) == 1);
				check(Eval(GteFF, Int43, Frac()) == 1);
				check(Eval(LteFF, Int43, Frac()) == 0);

				check(Eval(LteFF, WholeIs42(), Int42) == 1);
				check(Eval(GteFF, WholeIs42(), Int42) == 1);
				check(Eval(LtFF, WholeIs42(), Int42) == 0);

				check(Eval(EqFF, WholeIs42(), Int42) == 1);
				check(Eval(EqFF, Int42, WholeIs42()) == 1);
				check(Eval(EqFF, Frac(), Int43) == 0);
				check(Eval(NeqFF, Frac(), Int43) == 1);
				check(Eval(NeqFF, Int43, Frac()) == 1);
				check(Eval(NeqFF, WholeIs42(), Int42) == 0);
			});
		});

		It("Equality of a heap int and an inline int with the same value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// FromInt64 builds a heap int even for a value that fits in int32, so this is a
				// non-canonical heap int holding 5; it must compare equal to the inline int 5.
				const auto HeapFive = [&Context]() -> VValue {
					return VValue(VHeapInt::FromInt64(Context, 5));
				};
				const VValue Inline5 = VInt(5);
				const VValue Inline6 = VInt(6);

				// Drives the fused fast-fail comparison opcodes; returns 1 if the compare holds.
				const auto EvalFastFail = [&Context](auto EmitFastFailCompare, VValue Lhs, VValue Rhs) -> int64 {
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
					const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex ConstRhs = Emitter.AllocateConstant(Rhs);
					const FRegisterIndex RegResult = Emitter.AllocateRegister();

					const FRegisterIndex OuterToken = Emitter.AllocateRegister();
					const FRegisterIndex InnerToken = Emitter.AllocateRegister();
					const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

					EmitFastFailCompare(Emitter, InnerToken, ArgumentRegister, ConstRhs, OnFail);
					Emitter.EndFastFailureContext(OuterToken, InnerToken, Done);

					Emitter.Move(RegResult, Const1);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(OnFail);
					Emitter.Move(RegResult, Const0);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(Done);
					Emitter.Return(RegResult);

					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, Lhs);
					check(Result.IsReturn() && Result.Value.IsInt());
					return Result.Value.AsInt().AsInt64();
				};

				// Drives a comparison op inside a normal failure context.
				const auto EvalFailureContext = [&Context](auto EmitCompare, VValue Lhs, VValue Rhs) -> int64 {
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
					const FConstantIndex Const0 = Emitter.AllocateConstant(VInt(0));
					const FConstantIndex Const1 = Emitter.AllocateConstant(VInt(1));
					const FConstantIndex ConstRhs = Emitter.AllocateConstant(Rhs);
					const FRegisterIndex RegResult = Emitter.AllocateRegister();

					const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
					const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

					FFailureContextId Id = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(OnFail, Id);
					EmitCompare(Emitter, ArgumentRegister, ConstRhs);
					Emitter.EndFailureContext(Done, Id);

					Emitter.Move(RegResult, Const1);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(OnFail);
					Emitter.Move(RegResult, Const0);
					Emitter.EndBranch(Done);
					Emitter.BindLabel(Done);
					Emitter.Return(RegResult);

					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, Lhs);
					check(Result.IsReturn() && Result.Value.IsInt());
					return Result.Value.AsInt().AsInt64();
				};

				const auto EqFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.EqFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				const auto NeqFF = [](FEmptyLocationOpEmitter& E, FRegisterIndex Tok, FRegisterIndex L, FConstantIndex R, FOpEmitter::FLabel Fail) {
					E.NeqFastFail(E.AllocateRegister(), Tok, L, R, Fail);
				};
				// In a normal failure context, equality unifies L with R (failing if unequal).
				const auto Eq = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Unify(L, R);
				};
				const auto Neq = [](FEmptyLocationOpEmitter& E, FRegisterIndex L, FConstantIndex R) {
					E.Neq(E.AllocateRegister(), L, R);
				};

				// Fast-fail context.
				check(EvalFastFail(EqFF, Inline5, HeapFive()) == 1);
				check(EvalFastFail(EqFF, HeapFive(), Inline5) == 1);
				check(EvalFastFail(EqFF, Inline6, HeapFive()) == 0);
				check(EvalFastFail(NeqFF, Inline5, HeapFive()) == 0);
				check(EvalFastFail(NeqFF, HeapFive(), Inline5) == 0);
				check(EvalFastFail(NeqFF, Inline6, HeapFive()) == 1);

				// Normal failure context.
				check(EvalFailureContext(Eq, Inline5, HeapFive()) == 1);
				check(EvalFailureContext(Eq, HeapFive(), Inline5) == 1);
				check(EvalFailureContext(Eq, Inline6, HeapFive()) == 0);
				check(EvalFailureContext(Neq, Inline5, HeapFive()) == 0);
				check(EvalFailureContext(Neq, HeapFive(), Inline5) == 0);
				check(EvalFailureContext(Neq, Inline6, HeapFive()) == 1);
			});
		});
	});

	Describe("Transaction rollback basics", [this]() {
		It("we should roll back stores to vars", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

				Emitter.Move(OneValue, One);
				Emitter.RefSet(Var, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(Done, Id);
				Emitter.RefSet(Var, Two);
				Emitter.Unify(OneValue, Zero);
				Emitter.EndFailureContext(Done, Id);
				Emitter.BindLabel(Done);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(1)));
				}
			});
		});

		It("outer nest success with inner success/failure", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, One); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 3 : 2;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success/failure with inner success", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.Unify(ArgumentRegister, One); // arg == 1?
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 3 : 1;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest fails with inner success/failure", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();
				const FRegisterIndex ZeroValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);
				Emitter.Move(ZeroValue, Zero);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, One); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.Unify(OneValue, ZeroValue); // fail
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = 1;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success with inner success/failure leniently", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, ArgumentRegister, LenientZero);
					Emitter.Unify(OneValue, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 3 : 2;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success with multiple inner success/failure", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone2 = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, One); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);

					Emitter.Reset(Temp);
					Emitter.Reset(Temp2);

					FFailureContextId Id3 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone2, Id3);
					Emitter.RefGet(Temp, Var);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, Zero); // arg == 0?
					Emitter.EndFailureContext(InnerDone2, Id3);
					Emitter.BindLabel(InnerDone2);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 3 : 4;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success with multiple inner success/failure 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone2 = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, One); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);

					Emitter.Reset(Temp);
					Emitter.Reset(Temp2);

					FFailureContextId Id3 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone2, Id3);
					Emitter.RefGet(Temp, Var);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(Var, Temp2);
					Emitter.Unify(ArgumentRegister, One); // arg == 1?
					Emitter.EndFailureContext(InnerDone2, Id3);
					Emitter.BindLabel(InnerDone2);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 2;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success with multiple inner success/failure leniently", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone2 = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, One, LenientZero);
					Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);

					Emitter.Reset(Temp);
					Emitter.Reset(Temp2);

					FFailureContextId Id3 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone2, Id3);
					Emitter.RefGet(Temp, Var);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, Zero, LenientZero);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 0?
					Emitter.EndFailureContext(InnerDone2, Id3);
					Emitter.BindLabel(InnerDone2);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 3 : 4;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("outer nest success with multiple inner success/failure leniently 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp1 = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();
				const FRegisterIndex Temp4 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone2 = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp1, Var);
					Emitter.Add(Temp2, Temp1, One);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, One, LenientZero);
					Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);

					FFailureContextId Id3 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone2, Id3);
					Emitter.RefGet(Temp3, Var);
					Emitter.Mul(Temp4, Temp3, Two);
					Emitter.RefSet(Var, Temp4);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone2, Id3);
					Emitter.BindLabel(InnerDone2);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 2;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("lenient outer nest failure/success with multiple inner transactions lenient", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero2 = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone2 = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterDone, Id);
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);

					Emitter.Reset(Temp);
					Emitter.Reset(Temp2);

					FFailureContextId Id3 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone2, Id3);
					Emitter.RefGet(Temp, Var);
					Emitter.Mul(Temp2, Temp, Two);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone2, Id3);
					Emitter.BindLabel(InnerDone2);
				}
				const FRegisterIndex UnifyTemp3 = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp3, One, LenientZero);
				Emitter.Unify(ArgumentRegister, UnifyTemp3); // arg == 1?
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Unify(LenientZero2, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 1;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("lenient outer nest failure/success with inner transaction lenient 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero2 = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel OuterFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, One, LenientZero);
				Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
				Emitter.RefSet(Var, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, Var);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(Var, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, Var);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.RefSet(Var, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterFail);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, Var);
				Emitter.Mul(Temp2, Temp, Three);
				Emitter.RefSet(Var, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Unify(LenientZero2, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 3;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("lenient effect token with lenient outer nest failure/success with inner transaction lenient", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientVar = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel OuterFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, One, LenientZero);
				Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
				Emitter.RefSet(LenientVar, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, LenientVar);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(LenientVar, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterFail);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Three);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, LenientVar);
				Emitter.Unify(LenientVar, Var);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Unify(LenientZero2, Zero);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 3;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("lenient effect token with lenient outer nest failure/success with inner transaction lenient 2", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientVar = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel OuterFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(Var, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, One, LenientZero);
				Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
				Emitter.RefSet(LenientVar, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, LenientVar);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(LenientVar, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterFail);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Three);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, LenientVar);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Unify(LenientZero2, Zero);
				Emitter.Unify(LenientVar, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 3;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});

		It("lenient effect token with lenient outer nest failure/success with inner transaction lenient 3", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& VarCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Var = Emitter.AllocateConstant(VValue(VarCell));
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero = Emitter.AllocateRegister();
				const FRegisterIndex LenientZero2 = Emitter.AllocateRegister();
				const FRegisterIndex LenientVar = Emitter.AllocateRegister();
				const FRegisterIndex OneValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OuterDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel OuterFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel InnerDone = Emitter.AllocateLabel();

				Emitter.RefSet(LenientVar, One);
				Emitter.Move(OneValue, One);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OuterFail, Id);
				const FRegisterIndex UnifyTemp = Emitter.AllocateRegister();
				Emitter.Add(UnifyTemp, One, LenientZero);
				Emitter.Unify(ArgumentRegister, UnifyTemp); // arg == 1?
				Emitter.RefSet(LenientVar, Two);
				{
					FFailureContextId Id2 = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(InnerDone, Id2);
					Emitter.RefGet(Temp, LenientVar);
					Emitter.Add(Temp2, Temp, One);
					Emitter.RefSet(LenientVar, Temp2);
					const FRegisterIndex UnifyTemp2 = Emitter.AllocateRegister();
					Emitter.Add(UnifyTemp2, One, LenientZero2);
					Emitter.Unify(ArgumentRegister, UnifyTemp2); // arg == 1?
					Emitter.EndFailureContext(InnerDone, Id2);
					Emitter.BindLabel(InnerDone);
				}
				Emitter.EndFailureContext(OuterDone, Id);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Two);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterFail);
				Emitter.Reset(Temp);
				Emitter.Reset(Temp2);
				Emitter.RefGet(Temp, LenientVar);
				Emitter.Mul(Temp2, Temp, Three);
				Emitter.RefSet(LenientVar, Temp2);
				Emitter.EndBranch(OuterDone);
				Emitter.BindLabel(OuterDone);

				Emitter.RefGet(Return, LenientVar);
				Emitter.Unify(LenientZero, Zero);
				Emitter.Unify(LenientZero2, Zero);
				Emitter.Unify(LenientVar, Var);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I % 2));
					int32 Expected = (I % 2) == 1 ? 6 : 3;
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Expected)));
					check(VInt::Eq(Context, VarCell.Get(Context).AsInt(), VInt(Expected)));
				}
			});
		});
	});

	Describe("Query Logic and Option", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// func(I:int): int =
				//     var Result: int = 0
				//     var Done: logic = false
				//     var MaybeANumber : ?int = false
				//
				//     loop:
				//         if(Done?):
				//             break
				//         if (Number := MaybeANumber?):
				//             Result += Number?
				//             Done := true
				//         else:
				//             set MaybeANumber := option{I}
				//
				//     return Result

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& ResultCell = VRef::New(Context);
				VRef& MaybeANumberCell = VRef::New(Context);
				VRef& DoneCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex False = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex True = Emitter.AllocateConstant(VValue(GlobalTrue()));
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex QueryResult = Emitter.AllocateRegister();
				const FRegisterIndex AddResult = Emitter.AllocateRegister();
				const FRegisterIndex TempReg = Emitter.AllocateRegister();

				const FConstantIndex ResultVar = Emitter.AllocateConstant(VValue(ResultCell));
				const FConstantIndex MaybeANumberVar = Emitter.AllocateConstant(VValue(MaybeANumberCell));
				const FConstantIndex DoneVar = Emitter.AllocateConstant(VValue(DoneCell));

				const FOpEmitter::FLabel Break = Emitter.AllocateLabel();
				const FOpEmitter::FLabel IfNotDone = Emitter.AllocateLabel();
				const FOpEmitter::FLabel IfNotNumber = Emitter.AllocateLabel();

				Emitter.RefSet(ResultVar, Zero);
				Emitter.RefSet(MaybeANumberVar, False);
				Emitter.RefSet(DoneVar, False);

				const FOpEmitter::FLabel LoopHeader = Emitter.AllocateAndBindLabel();

				// ------------------------
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(IfNotDone, Id);
				Emitter.Reset(TempReg);
				Emitter.RefGet(TempReg, DoneVar);
				Emitter.Reset(QueryResult);
				Emitter.Query(QueryResult, TempReg);
				Emitter.EndFailureContext(IfNotDone, Id);

				Emitter.Jump(Break);
				Emitter.BindLabel(IfNotDone);

				// ------------------------
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(IfNotNumber, Id2);
				Emitter.Reset(TempReg);
				Emitter.RefGet(TempReg, MaybeANumberVar);
				Emitter.Reset(QueryResult);
				Emitter.Query(QueryResult, TempReg);
				Emitter.EndFailureContext(IfNotNumber, Id2);

				Emitter.Reset(TempReg);
				Emitter.RefGet(TempReg, ResultVar);
				Emitter.Reset(AddResult);
				Emitter.Add(AddResult, TempReg, QueryResult);
				Emitter.RefSet(ResultVar, AddResult);
				Emitter.RefSet(DoneVar, True);
				Emitter.Jump(LoopHeader);
				Emitter.BindLabel(IfNotNumber);

				// ------------------------
				Emitter.Reset(TempReg);
				Emitter.NewOption(TempReg, ArgumentRegister);
				Emitter.RefSet(MaybeANumberVar, TempReg);

				// ------------------------
				Emitter.Jump(LoopHeader);
				Emitter.BindLabel(Break);

				Emitter.RefGet(Return, ResultVar);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Creating and unboxing nested Options", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// func(I:?option): logic =
				//     temp := I
				//     loop:
				//         if(Value := temp?):
				//             temp := Value
				//         else:
				//             break
				//
				//     return temp

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& TempCell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex QueryResult = Emitter.AllocateRegister();
				const FRegisterIndex TempReg = Emitter.AllocateRegister();
				const FConstantIndex TempVar = Emitter.AllocateConstant(VValue(TempCell));

				const FOpEmitter::FLabel Break = Emitter.AllocateLabel();
				const FOpEmitter::FLabel QueryFail = Emitter.AllocateLabel();

				Emitter.RefSet(TempVar, ArgumentRegister);

				const FOpEmitter::FLabel LoopHeader = Emitter.AllocateAndBindLabel();

				// ------------------------
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(QueryFail, Id);
				Emitter.Reset(TempReg);
				Emitter.RefGet(TempReg, TempVar);
				Emitter.Reset(QueryResult);
				Emitter.Query(QueryResult, TempReg);
				Emitter.EndFailureContext(QueryFail, Id);

				Emitter.RefSet(TempVar, QueryResult);
				Emitter.Jump(LoopHeader);

				// ------------------------
				Emitter.BindLabel(QueryFail);
				Emitter.Reset(TempReg);
				Emitter.RefGet(TempReg, TempVar);
				Emitter.Return(TempReg);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					VValue NestedOption(GlobalFalse());
					for (int32 J = 0; J < I; ++J)
					{
						NestedOption = VValue(VOption::New(Context, NestedOption));
					}

					FOpResult Result = TransactThenInvoke(Context, Function, NestedOption);
					check(Result.IsReturn() && Result.Value.IsLogic() && !Result.Value.AsBool());
				}
			});
		});
	});

	Describe("Option Eq", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// func(I:int): logic =
				//     temp1:?int = option{I}
				//     temp2:?int = option{I + I % 2}
				//     return temp1 = temp2

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& Temp1Cell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();

				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex False = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex True = Emitter.AllocateConstant(VValue(GlobalTrue()));
				const FRegisterIndex AddResult = Emitter.AllocateRegister();
				const FRegisterIndex TempReg = Emitter.AllocateRegister();
				const FRegisterIndex TempReg2 = Emitter.AllocateRegister();
				const FConstantIndex Temp1 = Emitter.AllocateConstant(VValue(Temp1Cell));

				const FOpEmitter::FLabel OnNotEqual = Emitter.AllocateLabel();

				// ------------------------
				Emitter.Reset(TempReg);
				Emitter.NewOption(TempReg, ArgumentRegister);
				Emitter.RefSet(Temp1, TempReg);

				Emitter.Reset(TempReg);
				Emitter.Mod(TempReg, ArgumentRegister, Two);
				Emitter.Reset(AddResult);
				Emitter.Add(AddResult, ArgumentRegister, TempReg);
				Emitter.Reset(TempReg);
				Emitter.NewOption(TempReg, AddResult);

				// ------------------------
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnNotEqual, Id);
				Emitter.RefGet(TempReg2, Temp1);
				Emitter.Unify(TempReg, TempReg2);
				Emitter.EndFailureContext(OnNotEqual, Id);

				Emitter.Move(Return, True);
				Emitter.Return(Return);
				Emitter.BindLabel(OnNotEqual);

				// ------------------------
				Emitter.Move(Return, False);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() != !!(I % 2));
				}
			});
		});
	});

	Describe("Option Neq", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// func(I:int): logic =
				//     temp1:?int = option{I}
				//     temp2:?int = option{I + I % 2}
				//     return temp1 != temp2

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& Temp1Cell = VRef::New(Context);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();

				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex False = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex True = Emitter.AllocateConstant(VValue(GlobalTrue()));
				const FRegisterIndex AddResult = Emitter.AllocateRegister();
				const FRegisterIndex NeqResult = Emitter.AllocateRegister();
				const FRegisterIndex TempReg = Emitter.AllocateRegister();
				const FRegisterIndex TempReg2 = Emitter.AllocateRegister();
				const FConstantIndex Temp1 = Emitter.AllocateConstant(VValue(Temp1Cell));

				const FOpEmitter::FLabel OnEqual = Emitter.AllocateLabel();

				// ------------------------
				Emitter.Reset(TempReg);
				Emitter.NewOption(TempReg, ArgumentRegister);
				Emitter.RefSet(Temp1, TempReg);

				Emitter.Reset(TempReg);
				Emitter.Mod(TempReg, ArgumentRegister, Two);
				Emitter.Reset(AddResult);
				Emitter.Add(AddResult, ArgumentRegister, TempReg);
				Emitter.Reset(TempReg);
				Emitter.NewOption(TempReg, AddResult);

				// ------------------------
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnEqual, Id);
				Emitter.RefGet(TempReg2, Temp1);
				Emitter.Reset(NeqResult);
				Emitter.Neq(NeqResult, TempReg, TempReg2);
				Emitter.EndFailureContext(OnEqual, Id);

				Emitter.Move(Return, True);
				Emitter.Return(Return);
				Emitter.BindLabel(OnEqual);

				// ------------------------
				Emitter.Move(Return, False);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() == !!(I % 2));
				}
			});
		});
	});

	Describe("VMap initialization, add, and equality (with all keys).", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// # Constructs a map from two arrays and then compares it to a map initialized with identical values
				// func(): logic =
				//      Keys : []comparable = array{
				//            false,                                                 #logic
				//            2147483647,                                            #int32_max
				//            9223372036854775807,                                   #int64_max
				//            100.00,                                                #double
				//            "TestString",                                          #string
				//            option{true},                                          #optional
				//            array{"1", "2", "3", "4", "5"},                        #array
				//            mutableArray{"1", "2", "3", "4", "5"},                 #mutableArray
				//            map{"1" => 1, "2" => 2, "3" => 3, "4" => 4, "5" => 5}  #map
				//      }
				//
				//      Values : []int = array{ 0, 1, 2, 3, 4, 5, 6, 7, 8 }
				//
				//      var NewMap : [comparable]comparable = map{}
				//      var Counter : int = 0
				//
				//      loop:
				//          if(Counter >= Keys.Length):
				//              break
				//          if(set NewMap[Keys[Counter]] = Values[Counter]):
				//              set Counter += 1
				//          else:
				//              break
				//
				//      var ExpectedMap : [comparable]comparable = map{
				//          false => 0,                                                 #logic
				//          2147483647 => 1,                                            #int32_max
				//          9223372036854775807 => 2,                                   #int64_max
				//          100.00 => 3,                                                #double
				//          "TestString" => 4,                                          #string
				//          option{true} => 5,                                          #optional
				//          array{"1", "2", "3", "4", "5"} => 6,                        #array
				//          mutableArray("1", "2", "3", "4", "5") => 7,                 #mutableArray
				//          map{"1" => 1, "2" => 2, "3" => 3, "4" => 4, "5" => 5} => 8  #map
				//      }
				//
				//      if(NewMap.Length = ExpectedMap.Length and NewMap = ExpectedResult):
				//          return true
				//      else:
				//          return false

				// Construct containers for constants
				TArray<VValue> StringValues{
					VValue(VArray::New(Context, FUtf8StringView("One"))),
					VValue(VArray::New(Context, FUtf8StringView("Two"))),
					VValue(VArray::New(Context, FUtf8StringView("Three"))),
					VValue(VArray::New(Context, FUtf8StringView("Four"))),
					VValue(VArray::New(Context, FUtf8StringView("Five")))};

				VArray& ArrayVal = VArray::New(Context, 5, [](int32 Index) {
					return VValue(VInt(Index));
				});

				VMutableArray& MutableArrayVal = VMutableArray::New(Context);
				for (int i = 0; i < StringValues.Num(); ++i)
				{
					MutableArrayVal.AddValue(Context, StringValues[i]);
				}

				VMapBase& MutableMapVal = VMapBase::New<VMutableMap>(Context, 5);
				for (int i = 0; i < StringValues.Num(); ++i)
				{
					MutableMapVal.Add(Context, StringValues[i], ArrayVal.GetValue(i));
				}

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex Return = Emitter.AllocateRegister();

				VRef& CounterCell = VRef::New(Context);

				const FConstantIndex CounterVar = Emitter.AllocateConstant(VValue(CounterCell));

				// Key types of VMap (missing class, enum, char)
				const FConstantIndex Logic = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex Int32 = Emitter.AllocateConstant(VValue(VInt(int32(INT32_MAX))));
				const FConstantIndex Int64 = Emitter.AllocateConstant(VValue(VInt(Context, int64(INT64_MAX))));
				const FConstantIndex Float = Emitter.AllocateConstant(VValue(VFloat(double(100.00))));
				const FConstantIndex String = Emitter.AllocateConstant(VValue(VArray::New(Context, FUtf8StringView("TestString"))));
				const FConstantIndex Option = Emitter.AllocateConstant(VValue(VOption::New(Context, VValue(GlobalTrue()))));
				const FConstantIndex Array = Emitter.AllocateConstant(VValue(ArrayVal));
				const FConstantIndex MutableArray = Emitter.AllocateConstant(VValue(MutableArrayVal));
				const FConstantIndex MutableMap = Emitter.AllocateConstant(VValue(MutableMapVal));

				const FConstantIndex Zero = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex One = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex Two = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex Three = Emitter.AllocateConstant(VInt(3));
				const FConstantIndex Four = Emitter.AllocateConstant(VInt(4));
				const FConstantIndex Five = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex Six = Emitter.AllocateConstant(VInt(6));
				const FConstantIndex Seven = Emitter.AllocateConstant(VInt(7));
				const FConstantIndex Eight = Emitter.AllocateConstant(VInt(8));

				const FRegisterIndex Keys = Emitter.AllocateRegister();
				const FRegisterIndex Values = Emitter.AllocateRegister();
				const FConstantIndex NewMutableMap = Emitter.AllocateConstant(VMapBase::New<VMutableMap>(Context, 0));
				const FRegisterIndex ExpectedMap = Emitter.AllocateRegister();

				const FConstantIndex False = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex True = Emitter.AllocateConstant(VValue(GlobalTrue()));

				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Temp2 = Emitter.AllocateRegister();
				const FRegisterIndex Temp3 = Emitter.AllocateRegister();

				const FOpEmitter::FLabel DoneLoop = Emitter.AllocateLabel();
				const FOpEmitter::FLabel FailedCounterGte = Emitter.AllocateLabel();
				const FOpEmitter::FLabel FailedSetMap = Emitter.AllocateLabel();
				const FOpEmitter::FLabel FailedEqualMaps = Emitter.AllocateLabel();

				Emitter.NewArray(Keys, TArray<FValueOperand>{Logic, Int32, Int64, Float, String, Option, Array, MutableArray, MutableMap});
				Emitter.NewArray(Values, TArray<FValueOperand>{Zero, One, Two, Three, Four, Five, Six, Seven, Eight});

				Emitter.RefSet(CounterVar, Zero);

				// ------------------------
				const FOpEmitter::FLabel LoopHead = Emitter.AllocateAndBindLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FailedCounterGte, Id);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, CounterVar);
				Emitter.Reset(Temp2);
				Emitter.Length(Temp2, Keys);
				Emitter.Reset(Temp3);
				Emitter.Gte(Temp3, Temp, Temp2);
				Emitter.EndFailureContext(FailedCounterGte, Id);
				Emitter.Jump(DoneLoop);

				Emitter.BindLabel(FailedCounterGte);

				// ------------------------
				FFailureContextId Id2 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FailedSetMap, Id2);
				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, CounterVar);
				Emitter.Reset(Temp2);
				Emitter.Call(Temp2, Keys, TArray<FValueOperand>{Temp}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Reset(Temp3);
				Emitter.Call(Temp3, Values, TArray<FValueOperand>{Temp}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.CallSet(NewMutableMap, Temp2, Temp3);
				Emitter.EndFailureContext(FailedSetMap, Id2);

				Emitter.Reset(Temp);
				Emitter.RefGet(Temp, CounterVar);
				Emitter.Reset(Temp2);
				Emitter.Add(Temp2, Temp, One);
				Emitter.RefSet(CounterVar, Temp2);
				Emitter.Jump(LoopHead);

				Emitter.BindLabel(FailedSetMap);
				Emitter.BindLabel(DoneLoop);

				// ------------------------
				Emitter.NewMap(ExpectedMap,
					TArray<FValueOperand>{Logic, Int32, Int64, Float, String, Option, Array, MutableArray, MutableMap},
					TArray<FValueOperand>{Zero, One, Two, Three, Four, Five, Six, Seven, Eight});

				// ------------------------
				FFailureContextId Id3 = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FailedEqualMaps, Id3);
				Emitter.Reset(Temp);
				Emitter.Length(Temp, NewMutableMap);
				Emitter.Reset(Temp2);
				Emitter.Length(Temp2, ExpectedMap);
				Emitter.Unify(Temp, Temp2);
				Emitter.EndFailureContext(FailedEqualMaps, Id3);

				Emitter.Move(Return, True);
				Emitter.Return(Return);

				Emitter.BindLabel(FailedEqualMaps);
				Emitter.Move(Return, False);
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool());
				}
			});
		});
	});

	Describe("Arity fixup", [this]() {
		It("test fixup", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* Add = nullptr;
				{
					const uint32 NumParams = 2;
					FEmptyLocationOpEmitter Emitter(Context, NumParams, 0);

					const FRegisterIndex LHS = Emitter.Argument(0);
					const FRegisterIndex RHS = Emitter.Argument(1);
					const FRegisterIndex Result = Emitter.AllocateRegister();

					Emitter.Add(Result, LHS, RHS);
					Emitter.Return(Result);

					Add = &MakeFunction(Context, Emitter);
				}

				// Invoke with an Array and unbox
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);
					{
						const FRegisterIndex LHS = Emitter.Argument(0);
						const FConstantIndex RHS = Emitter.AllocateConstant(VInt(42));
						const FRegisterIndex Args = Emitter.AllocateRegister();
						const FRegisterIndex Result = Emitter.AllocateRegister();
						const FConstantIndex AddFunc = Emitter.AllocateConstant(VValue(*Add));

						Emitter.NewArray(Args, TArray<FValueOperand>{LHS, RHS});
						Emitter.Call(Result, AddFunc, TArray<FValueOperand>{Args}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
						Emitter.Return(Result);
					}

					VFunction& Function = MakeFunction(Context, Emitter);
					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42 + I);

						VArray& ArrayArgs = VArray::New(Context, {VValue(VInt(666)), VValue(VInt(I))});
						Result = TransactThenInvoke(Context, *Add, VFunction::Args{VValue(ArrayArgs)});
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 666 + I);
					}
				}

				// Invoke without an Array
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);
					{
						const FRegisterIndex LHS = Emitter.Argument(0);
						const FConstantIndex RHS = Emitter.AllocateConstant(VInt(42));
						const FRegisterIndex Result = Emitter.AllocateRegister();
						const FConstantIndex AddFunc = Emitter.AllocateConstant(VValue(*Add));

						Emitter.Call(Result, AddFunc, TArray<FValueOperand>{LHS, RHS}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
						Emitter.Return(Result);
					}

					VFunction& Function = MakeFunction(Context, Emitter);
					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42 + I);

						Result = TransactThenInvoke(Context, *Add, VFunction::Args{VInt(666), VInt(I)});
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 666 + I);
					}
				}
			});
		});

		It("test boxing args into an Array", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* Add = nullptr;
				{
					const uint32 NumParams = 1;
					FEmptyLocationOpEmitter Emitter(Context, NumParams, 0);

					const FRegisterIndex ArgArray = Emitter.Argument(0);
					const FRegisterIndex LHS = Emitter.AllocateRegister();
					const FRegisterIndex RHS = Emitter.AllocateRegister();
					const FRegisterIndex Result = Emitter.AllocateRegister();

					Emitter.Call(LHS, ArgArray, TArray<FValueOperand>{Emitter.AllocateConstant(VInt(0))}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Call(RHS, ArgArray, TArray<FValueOperand>{Emitter.AllocateConstant(VInt(1))}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);

					Emitter.Add(Result, LHS, RHS);
					Emitter.Return(Result);

					Add = &MakeFunction(Context, Emitter);
				}

				// Invoke without an Array and it should get boxed
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);
					{
						const FRegisterIndex LHS = Emitter.Argument(0);
						const FConstantIndex RHS = Emitter.AllocateConstant(VInt(42));
						const FRegisterIndex Result = Emitter.AllocateRegister();
						const FConstantIndex AddFunc = Emitter.AllocateConstant(VValue(*Add));

						Emitter.Call(Result, AddFunc, TArray<FValueOperand>{LHS, RHS}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
						Emitter.Return(Result);
					}

					VFunction& Function = MakeFunction(Context, Emitter);
					for (int32 I = 0; I < LoopCount; ++I)
					{
						FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42 + I);

						Result = TransactThenInvoke(Context, *Add, VFunction::Args{VInt(666), VInt(I)});
						check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 666 + I);
					}
				}
			});
		});

		It("test single param Array shouldn't box/unbox", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction* Add = nullptr;
				{
					const uint32 NumParams = 1;
					FEmptyLocationOpEmitter Emitter(Context, NumParams, 0);

					const FRegisterIndex ArgArray = Emitter.Argument(0);
					const FRegisterIndex LHS = Emitter.AllocateRegister();
					const FConstantIndex RHS = Emitter.AllocateConstant(VInt(42));
					const FRegisterIndex Result = Emitter.AllocateRegister();

					Emitter.Call(LHS, ArgArray, TArray<FValueOperand>{Emitter.AllocateConstant(VInt(0))}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Add(Result, LHS, RHS);
					Emitter.Return(Result);

					Add = &MakeFunction(Context, Emitter);
				}

				// Invoke with single param Array
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				{
					const FRegisterIndex LHS = Emitter.Argument(0);
					const FRegisterIndex Arg = Emitter.AllocateRegister();
					const FRegisterIndex Result = Emitter.AllocateRegister();
					const FConstantIndex AddFunc = Emitter.AllocateConstant(VValue(*Add));

					Emitter.NewArray(Arg, TArray<FValueOperand>{LHS});
					Emitter.Call(Result, AddFunc, TArray<FValueOperand>{Arg}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.Return(Result);
				}

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42 + I);

					Result = TransactThenInvoke(Context, Function, VFunction::Args{VInt(I)});
					check(Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 42 + I);
				}
			});
		});
	});

	Describe("Melt array", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MeltResult = Emitter.AllocateRegister();

				Emitter.Melt(MeltResult, ArgumentRegister);
				Emitter.Return(MeltResult);

				// array{array{1,2,3}, array{1,2,3}}
				VArray& Array = VArray::New(Context, 2, [&Context](int32 Index) {
					return VValue(VArray::New(Context, 3, [](int32 Index) {
						return VValue(VInt(Index));
					}));
				});

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VValue(Array));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VMutableArray>());
					check(&Result.Value.AsCell() != &Array);

					VMutableArray& ResultArray = Result.Value.StaticCast<VMutableArray>();
					check(ResultArray.GetValue(0).IsCellOfType<VMutableArray>());
					check(&ResultArray.GetValue(0).AsCell() != &Array.GetValue(0).AsCell());
					check(ResultArray.GetValue(1).IsCellOfType<VMutableArray>());
					check(&ResultArray.GetValue(1).AsCell() != &Array.GetValue(1).AsCell());
				}
			});
		});
	});

	Describe("Freeze array", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex FreezeResult = Emitter.AllocateRegister();

				Emitter.Freeze(FreezeResult, ArgumentRegister);
				Emitter.Return(FreezeResult);

				// var array{array{1,2,3}, array{1,2,3}}
				VMutableArray& Array = VMutableArray::New(Context, 2, [&Context](int32 Index) {
					return VValue(VMutableArray::New(Context, 3, [](int32 Index) {
						return VValue(VInt(Index));
					}));
				});

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VValue(Array));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VArray>());
					check(&Result.Value.AsCell() != &Array);

					VArray& ResultArray = Result.Value.StaticCast<VArray>();
					check(ResultArray.GetValue(0).IsCellOfType<VArray>());
					check(&ResultArray.GetValue(0).AsCell() != &Array.GetValue(0).AsCell());
					check(ResultArray.GetValue(1).IsCellOfType<VArray>());
					check(&ResultArray.GetValue(1).AsCell() != &Array.GetValue(1).AsCell());
				}
			});
		});
	});

	Describe("Melt map", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MeltResult = Emitter.AllocateRegister();

				Emitter.Melt(MeltResult, ArgumentRegister);
				Emitter.Return(MeltResult);

				// map{(0, map{(1, 2), (2, 4), (3, 6)}), (1, map{(1, 2), (2, 4), (3, 6)})}
				VMapBase& Map = VMapBase::New<VMap>(Context, 2, [&Context](int32 Index) {
					return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VMapBase::New<VMap>(Context, 3, [](int32 Index) {
						return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VInt(Index * 2)));
					})));
				});

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VValue(Map));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VMutableMap>());
					check(&Result.Value.AsCell() != &Map);

					VMutableMap& ResultMap = Result.Value.StaticCast<VMutableMap>();
					check(ResultMap.Find(Context, VValue(VInt(0))).IsCellOfType<VMutableMap>());
					check(&ResultMap.Find(Context, VValue(VInt(0))).AsCell() != &Map.Find(Context, VValue(VInt(0))).AsCell());
					check(ResultMap.Find(Context, VValue(VInt(1))).IsCellOfType<VMutableMap>());
					check(&ResultMap.Find(Context, VValue(VInt(1))).AsCell() != &Map.Find(Context, VValue(VInt(1))).AsCell());
				}
			});
		});
	});

	Describe("Freeze map", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex FreezeResult = Emitter.AllocateRegister();

				Emitter.Freeze(FreezeResult, ArgumentRegister);
				Emitter.Return(FreezeResult);

				// var map{(0, map{(1, 2), (2, 4), (3, 6)}), (1, map{(1, 2), (2, 4), (3, 6)})}
				VMapBase& Map = VMapBase::New<VMutableMap>(Context, 2, [&Context](int32 Index) {
					return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VMapBase::New<VMutableMap>(Context, 3, [](int32 Index) {
						return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VInt(Index * 2)));
					})));
				});

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VValue(Map));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VMap>());
					check(&Result.Value.AsCell() != &Map);

					VMap& ResultMap = Result.Value.StaticCast<VMap>();
					check(ResultMap.Find(Context, VValue(VInt(0))).IsCellOfType<VMap>());
					check(&ResultMap.Find(Context, VValue(VInt(0))).AsCell() != &Map.Find(Context, VValue(VInt(0))).AsCell());
					check(ResultMap.Find(Context, VValue(VInt(1))).IsCellOfType<VMap>());
					check(&ResultMap.Find(Context, VValue(VInt(1))).AsCell() != &Map.Find(Context, VValue(VInt(1))).AsCell());
				}
			});
		});
	});

	Describe("Melt should suspend on encountering placeholder value", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex MeltResult = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg1 = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg2 = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg3 = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();

				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				Emitter.NewArray(ArrayReg1, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.NewArray(ArrayReg2, TArray<FValueOperand>{Blank, TwoConstant});
				Emitter.NewArray(ArrayReg3, TArray<FValueOperand>{ArrayReg1, ArrayReg2});

				Emitter.Melt(MeltResult, ArrayReg3);
				Emitter.Unify(Blank, ArgumentRegister);

				Emitter.Return(MeltResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VMutableArray>());
					check(VInt::Eq(Context, Result.Value.StaticCast<VMutableArray>().GetValue(1).StaticCast<VMutableArray>().GetValue(0).AsInt(), VInt(I)));
				}
			});
		});
	});

	Describe("Melt should suspend on encountering a placeholder effect token", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& Var = VRef::New(Context);
				const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
				const FRegisterIndex MeltResult = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				Emitter.NewArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.RefSet(VarConstant, ArrayReg);

				Emitter.RefGet(Temp, Blank); // should suspend and create placeholder effect token
				Emitter.Melt(MeltResult, Temp);
				Emitter.Unify(Blank, VarConstant);

				Emitter.Return(MeltResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VMutableArray>());
				}
			});
		});
	});

	Describe("Freeze should suspend on encountering a placeholder effect token", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& Var = VRef::New(Context);
				const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
				const FRegisterIndex FreezeResult = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex Temp = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				Emitter.NewMutableArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.RefSet(VarConstant, ArrayReg);

				Emitter.RefGet(Temp, Blank); // should suspend and create placeholder effect token
				Emitter.Freeze(FreezeResult, Temp);
				Emitter.Unify(Blank, VarConstant);

				Emitter.Return(FreezeResult);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsCellOfType<VArray>());
				}
			});
		});
	});

	// Confirm LengthWithEffects waits for the effect token to be concrete before reading Array.Length
	Describe("Length under FreezeIfAccessor should observe post-mutation length", [this]() {
		It("returns 3 because the second append is pending", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex FrozenArr = Emitter.AllocateRegister();
				const FRegisterIndex Len = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				VArray& AppendArr = VArray::New(Context, {VValue(VInt(99))});
				const FConstantIndex AppendArrConst = Emitter.AllocateConstant(VValue(AppendArr));

				Emitter.NewMutableArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.FastAppendToArray(ArrayReg, Blank);
				Emitter.FreezeIfAccessor(FrozenArr, ArrayReg);
				Emitter.LengthWithEffects(Len, FrozenArr);
				Emitter.Unify(Blank, AppendArrConst);
				Emitter.Return(Len);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
				}
			});
		});
	});

	Describe("LengthWithEffects runs after first appends and reads length 3", [this]() {
		It("returns 3 because the 2nd append is still pending", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex FrozenArr = Emitter.AllocateRegister();
				const FRegisterIndex Len = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				VArray& AppendArr = VArray::New(Context, {VValue(VInt(99))});
				const FConstantIndex AppendArrConst = Emitter.AllocateConstant(VValue(AppendArr));

				Emitter.NewMutableArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.FastAppendToArray(ArrayReg, Blank);
				Emitter.FreezeIfAccessor(FrozenArr, ArrayReg);
				Emitter.LengthWithEffects(Len, FrozenArr);           // the effect token ensures that this instruction runs before
				Emitter.FastAppendToArray(ArrayReg, AppendArrConst); // this instruction
				Emitter.Unify(Blank, AppendArrConst);
				Emitter.Return(Len);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3)));
				}
			});
		});
	});

	Describe("LengthWithEffects runs after both appends and reads length 4", [this]() {
		It("returns 4 because both appends complete before the length read", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex FrozenArr = Emitter.AllocateRegister();
				const FRegisterIndex Len = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				VArray& AppendArr = VArray::New(Context, {VValue(VInt(99))});
				const FConstantIndex AppendArrConst = Emitter.AllocateConstant(VValue(AppendArr));

				Emitter.NewMutableArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.FastAppendToArray(ArrayReg, Blank);
				Emitter.FreezeIfAccessor(FrozenArr, ArrayReg);
				Emitter.FastAppendToArray(ArrayReg, AppendArrConst);
				Emitter.LengthWithEffects(Len, FrozenArr); // the effect token ensures that this instruction runs after the above instruction
				Emitter.Unify(Blank, AppendArrConst);
				Emitter.Return(Len);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(4)));
				}
			});
		});
	});

	Describe("LengthWithEffects suspension dispatch with VRef container", [this]() {
		It("should resolve Container=VRef through the captures-struct instantiation", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				VRef& Var = VRef::New(Context);
				const FConstantIndex VarConstant = Emitter.AllocateConstant(VValue(Var));
				const FRegisterIndex Len = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();
				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				Emitter.NewMutableArray(ArrayReg, TArray<FValueOperand>{OneConstant, TwoConstant});
				Emitter.RefSet(VarConstant, ArrayReg); // Suspend on a placeholder
				Emitter.LengthWithEffects(Len, Blank);
				Emitter.Unify(Blank, VarConstant);

				Emitter.Return(Len);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(2)));
				}
			});
		});
	});

	Describe("Melt test w/ vars & multiple suspension leniency", [this]() {
		It("should yield the expected value", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArrayReg = Emitter.AllocateRegister();
				const FRegisterIndex ArrayElemReg = Emitter.AllocateRegister();
				const FRegisterIndex ContainerReg1 = Emitter.AllocateRegister();
				const FRegisterIndex ContainerReg2 = Emitter.AllocateRegister();

				const FRegisterIndex Container = Emitter.AllocateRegister();

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FRegisterIndex NeqResult = Emitter.AllocateRegister();
				const FRegisterIndex Return = Emitter.AllocateRegister();
				const FRegisterIndex Blank = Emitter.AllocateRegister();

				const FOpEmitter::FLabel Done = Emitter.AllocateLabel();
				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();

				Emitter.NewRef(Container, FValueOperand{});
				Emitter.NewArray(ArrayReg, TArray<FValueOperand>{Blank, TwoConstant});
				Emitter.Reset(ContainerReg1);
				Emitter.Melt(ContainerReg1, ArrayReg); // should copy & suspend
				Emitter.RefSet(Container, ContainerReg1);

				Emitter.CallSet(ContainerReg1, OneConstant, OneConstant); // change should not reflect in ArrayReg

				Emitter.Reset(ContainerReg1);
				Emitter.RefGet(ContainerReg1, Container);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFail, Id); // Where to go on failure
				Emitter.Reset(NeqResult);                // if condition
				Emitter.Neq(NeqResult, ContainerReg1, ArrayReg);
				Emitter.EndFailureContext(Done, Id); // Where to go on suspension
				{                                    // then body
					Emitter.Move(Return, ZeroConstant);
					Emitter.EndBranch(Done);
				}
				Emitter.BindLabel(OnFail);
				{ // else body
					Emitter.Move(Return, OneConstant);
					Emitter.EndBranch(Done);
				}
				Emitter.BindLabel(Done);

				Emitter.Unify(Blank, OneConstant); // unify to unblock suspensions
				Emitter.Return(Return);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(!VInt::Eq(Context, Result.Value.AsInt(), VInt(1))); // RefSet did not Deep Copy
				}
			});
		});
	});

	Describe("Op locations", [this] {
		It("should store op locations", [this] {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FOpEmitter Emitter(Context, EmptyString(Context), EmptyString(Context), /*Package*/ nullptr, /*bCanAccessEpicInternal*/ false, 1, 0);
				auto ZeroConstant = Emitter.AllocateConstant(VInt{0});
				auto ReturnOffset = Emitter.Return(FLocation{13}, ZeroConstant);
				VProcedure& Procedure = Emitter.MakeProcedure(Context);
				check(Procedure.GetOpLocationsEnd() - Procedure.GetOpLocationsBegin() == 1);
				auto ReturnLocation = Procedure.GetLocation(ReturnOffset);
				check(ReturnLocation);
				check(*ReturnLocation == FLocation{13});
			});
		});
		It("should not store an additional entry when identical to the preceding op offset location", [this] {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FOpEmitter Emitter(Context, EmptyString(Context), EmptyString(Context), /*Package*/ nullptr, /*bCanAccessEpicInternal*/ false, 1, 0);
				auto ZeroRegister = Emitter.AllocateRegister(FLocation{13});
				auto ZeroConstant = Emitter.AllocateConstant(VInt{0});
				auto MoveOffset = Emitter.Move(FLocation{13}, ZeroRegister, ZeroConstant);
				auto ReturnOffset = Emitter.Return(FLocation{13}, ZeroRegister);
				VProcedure& Procedure = Emitter.MakeProcedure(Context);
				check(Procedure.GetOpLocationsEnd() - Procedure.GetOpLocationsBegin() == 1);
				auto MoveLocation = Procedure.GetLocation(MoveOffset);
				check(MoveLocation);
				check(*MoveLocation == FLocation{13});
				auto ReturnLocation = Procedure.GetLocation(ReturnOffset);
				check(ReturnLocation);
				check(*ReturnLocation == FLocation{13});
			});
		});
		It("should store an additional entry when not identical to the preceding op offset location", [this] {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FOpEmitter Emitter(Context, EmptyString(Context), EmptyString(Context), /*Package*/ nullptr, /*bCanAccessEpicInternal*/ false, 1, 0);
				auto ZeroRegister = Emitter.AllocateRegister(FLocation{1});
				auto ZeroConstant = Emitter.AllocateConstant(VInt{0});
				auto MoveOffset = Emitter.Move(FLocation{2}, ZeroRegister, ZeroConstant);
				auto ReturnOffset = Emitter.Return(FLocation{3}, ZeroRegister);
				VProcedure& Procedure = Emitter.MakeProcedure(Context);
				check(Procedure.GetOpLocationsEnd() - Procedure.GetOpLocationsBegin() == 3);
				auto MoveLocation = Procedure.GetLocation(MoveOffset);
				check(MoveLocation);
				check(*MoveLocation == FLocation{2});
				auto ReturnLocation = Procedure.GetLocation(ReturnOffset);
				check(ReturnLocation);
				check(*ReturnLocation == FLocation{3});
			});
		});
	});

	Describe("Register names", [this] {
		It("should store register names", [this] {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& RegisterName1 = VUniqueString::New(Context, "X");
				VUniqueString& RegisterName2 = VUniqueString::New(Context, "Y");
				FOpEmitter Emitter(Context, EmptyString(Context), EmptyString(Context), /*Package*/ nullptr, /*bCanAccessEpicInternal*/ false, 1, 0);
				auto Register1 = Emitter.AllocateRegister(Context, RegisterName1, FLocation{1});
				auto Register2 = Emitter.AllocateRegister(Context, RegisterName2, FLocation{1});
				Emitter.Return(FLocation{1}, Register1);
				VProcedure& Procedure = Emitter.MakeProcedure(Context);
				auto I = Procedure.GetRegisterNamesBegin();
				auto J = Procedure.GetRegisterNamesEnd();
				check(J - I == 2);
				check(I[0].Name.Get() == &RegisterName1);
				check(I[0].Index == FRegisterIndex{FRegisterIndex::PARAMETER_START + 1});
				check(I[1].Name.Get() == &RegisterName2);
				check(I[1].Index == FRegisterIndex{FRegisterIndex::PARAMETER_START + 2});
			});
		});
	});

#if WITH_VERSE_VM_LAYOUT
	// Disabled when WITH_VERSE_VM_LAYOUT is 0 because this synthetic test constructs unbound VClasses without BindNativeClass (expecting VValueObjects).
	Describe("Test calling superclass methods from blocks", [this]() {
		It("should work", [this]() {
			using namespace Verse;
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				/*
				 * Calling `(super:)` from blocks is not allowed in ShipVerse yet - but we could support some version of this in MaxVerse.
				 *
				 * ```
				 * c := class:
				 *     Foo():int = 42 # This is a constant, so it'll live in the shape for the class.
				 *
				 * d := class(c):
				 *    var Bar:int = 33
				 *    Foo<override>():int = (super:)Foo() + 20
				 *    block:
				 *        set Bar = (super:)Foo() + 3
				 * ```
				 */
				VUniqueString& CNameFoo = VUniqueString::New(Context, "(c:)Foo");
				VUniqueString& CNameBar = VUniqueString::New(Context, "(c:)Bar");
				VUniqueString& DNameFoo = VUniqueString::New(Context, "(d:)Foo");
				VUniqueString& DNameBar = VUniqueString::New(Context, "(d:)Bar");

				VProcedure* CFoo;
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);

					Emitter.Return(Emitter.AllocateConstant(VInt{42}));
					CFoo = &Emitter.MakeProcedure(Context);
				}

				VProcedure* DFoo;
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);

					FRegisterIndex CFooResult = Emitter.AllocateRegister();
					FRegisterIndex CFooField = Emitter.AllocateRegister();
					Emitter.LoadFieldFromSuper(Context, CFooField, Emitter.Scope(), Emitter.Self(), CNameFoo);
					Emitter.Call(CFooResult, CFooField, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					FRegisterIndex ResultAdd = Emitter.AllocateRegister();
					Emitter.Add(ResultAdd, CFooResult, Emitter.AllocateConstant(VInt{20}));
					Emitter.Return(ResultAdd);
					DFoo = &Emitter.MakeProcedure(Context);
				}

				VProcedure* CImpl;
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FOpEmitter::FLabel AfterFooLabel = Emitter.AllocateLabel();
					FRegisterIndex LeniencyIndicator = Emitter.AllocateRegister();
					Emitter.CreateField(Context, LeniencyIndicator, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Self(), CNameFoo, AfterFooLabel);
					Emitter.EndFastFailureContext(Emitter.AllocateRegister(), LeniencyIndicator, AfterFooLabel);
					Emitter.UnifyField(Context, Emitter.Self(), CNameFoo, Emitter.AllocateConstant(*CFoo));
					Emitter.EndBranch(AfterFooLabel);
					Emitter.BindLabel(AfterFooLabel);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					CImpl = &Emitter.MakeProcedure(Context);
				}

				VProcedure* CBlocks = nullptr;
				if (!CVarUObjectLeniency.GetValueOnAnyThread())
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					CBlocks = &Emitter.MakeProcedure(Context);
				}

				VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, "BytecodeTestPkg"), VUniqueString::New(Context, "/BytecodeTestPkg"), 32);
				TArray<VArchetype::VEntry> CEntries{
					VArchetype::VEntry::Constant(Context, CNameFoo, VValue(), *CFoo),
				};
				VArchetype& CArchetype = VArchetype::New(Context, VValue(), CEntries);
				VClass& CClass = VClass::New(
					Context,
					&Package,
					&VArray::New(Context, ""),
					&VArray::New(Context, "c"),
					nullptr,
					nullptr,
					VValue(),
					false,
					VClass::EKind::Class,
					VClass::EFlags::None,
					VClass::EExtraFlags::None,
					{},
					CArchetype,
					*CImpl,
					CBlocks);

				VProcedure* DImpl;
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FOpEmitter::FLabel AfterBarLabel = Emitter.AllocateLabel();
					FRegisterIndex LeniencyIndicator = Emitter.AllocateRegister();
					FConstantIndex CreateFieldMarker = Emitter.AllocateConstant(VValue::CreateFieldMarker());
					Emitter.CreateField(Context, LeniencyIndicator, CreateFieldMarker, Emitter.Self(), DNameBar, AfterBarLabel);
					Emitter.EndFastFailureContext(Emitter.AllocateRegister(), LeniencyIndicator, AfterBarLabel);
					FConstantIndex DefaultValueBar = Emitter.AllocateConstant(VInt{33});
					FRegisterIndex MeltedValueBar = Emitter.AllocateRegister();
					Emitter.Melt(MeltedValueBar, DefaultValueBar);
					Emitter.InitializeVar(Context, Emitter.AllocateRegister(), CreateFieldMarker, Emitter.Self(), DNameBar, MeltedValueBar, FValueOperand{}, true);
					Emitter.EndBranch(AfterBarLabel);
					Emitter.BindLabel(AfterBarLabel);

					// Code for the `block`. Just putting this in as-is without the `defer` stuff.
					{
						const FRegisterIndex FooField = Emitter.AllocateRegister();
						const FRegisterIndex FooResult = Emitter.AllocateRegister();
						const FRegisterIndex BarField = Emitter.AllocateRegister();
						const FRegisterIndex AddResult = Emitter.AllocateRegister();
						Emitter.LoadFieldFromSuper(Context, FooField, Emitter.Scope(), Emitter.Self(), CNameFoo);
						Emitter.Call(FooResult, FooField, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
						Emitter.Add(AddResult, FooResult, Emitter.AllocateConstant(VInt{3}));

						Emitter.LoadField(Context, BarField, Emitter.Self(), DNameBar);
						FRegisterIndex MeltedBar = Emitter.AllocateRegister();
						Emitter.Melt(MeltedBar, AddResult);
						Emitter.RefSet(BarField, MeltedBar);
					}

					const FRegisterIndex ShouldCallBaseImplArgument = Emitter.Argument(0);
					const FOpEmitter::FLabel AfterCallToBaseImplLabel = Emitter.AllocateLabel();
					Emitter.JumpIfInitialized(ShouldCallBaseImplArgument, AfterCallToBaseImplLabel);
					const FRegisterIndex Unused = Emitter.AllocateRegister();
					// In the real code generator, this function is looked up from the symbol table using the class definition.
					// Here, we're just mimicking that since we're not storing a symbol table in the bytecode tests.
					const FConstantIndex CImplFunctionRegister = Emitter.AllocateConstant(CClass.GetConstructor());
					Emitter.CallWithSelf(Unused, CImplFunctionRegister, Emitter.Self(), TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.BindLabel(AfterCallToBaseImplLabel);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					DImpl = &Emitter.MakeProcedure(Context);
				}

				VProcedure* DBlocks = nullptr;
				if (!CVarUObjectLeniency.GetValueOnAnyThread())
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					DBlocks = &Emitter.MakeProcedure(Context);
				}

				TArray<VArchetype::VEntry> DEntries{
					VArchetype::VEntry::Field(Context, DNameBar, VValue()),
					VArchetype::VEntry::Constant(Context, DNameFoo, VValue(), *DFoo)};
				VArchetype& DArchetype = VArchetype::New(Context, VValue(), DEntries);
				VClass& DClass = VClass::New(
					Context,
					&Package,
					&VArray::New(Context, ""),
					&VArray::New(Context, "d"),
					nullptr,
					nullptr,
					VValue(),
					false,
					VClass::EKind::Class,
					VClass::EFlags::None,
					VClass::EExtraFlags::None,
					{&CClass},
					DArchetype,
					*DImpl,
					DBlocks);

				// Equivalent of: `Test := d{}; Test.Bar = 42 + 3`
				{
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);

					const FConstantIndex DClassRegister = Emitter.AllocateConstant(DClass);
					const FRegisterIndex BarField = Emitter.AllocateRegister();
					const FRegisterIndex BarResult = Emitter.AllocateRegister();

					constexpr int32 ExpectedValue = 42 + 3;
					const FRegisterIndex ObjectRegister = Emitter.AllocateRegister();
					FConstantIndex ConstructorRegister = Emitter.AllocateConstant(DClass.GetArchetype());
					FRegisterIndex Unused = Emitter.AllocateRegister();
					FConstantIndex FalseRegister = Emitter.AllocateConstant(GlobalFalse());

					FConstantIndex DImplFunctionRegister = Emitter.AllocateConstant(DClass.GetConstructor());
					Emitter.NewObject(ObjectRegister, ConstructorRegister, DClassRegister);
					// In this case, the convention is that an uninitialized `VValue` means `false`, and any initialized one
					// (even `GlobalFalse()`) means `true`.
					Emitter.CallWithSelf(Unused, DImplFunctionRegister, ObjectRegister, TArray<FValueOperand>{/*bCallBaseImpl*/ FalseRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
					Emitter.LoadField(Context, BarField, ObjectRegister, DNameBar);
					Emitter.RefGet(BarResult, BarField);
					Emitter.Return(BarResult);
					VFunction& Function = MakeFunction(Context, Emitter);
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn());
					TestTrue("Expected values should match", Result.Value.IsInt32() && Result.Value.AsInt32() == ExpectedValue);
				}
			});
		});
	});
#endif

	Describe("Fast fail suspensions", [this]() {
		auto CompileIf = [](FEmptyLocationOpEmitter& Emitter, FRegisterIndex LeniencyIndicator, auto Condition, auto Then, auto Else) {
			const FRegisterIndex InnerLeniencyIndicator = Emitter.AllocateRegister();
			const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
			const FOpEmitter::FLabel Done = Emitter.AllocateLabel();

			Condition(InnerLeniencyIndicator, OnFail);
			Emitter.EndFastFailureContext(LeniencyIndicator, InnerLeniencyIndicator, Done);

			Then();
			Emitter.EndBranch(Done);
			Emitter.BindLabel(OnFail);

			Else();
			Emitter.EndBranch(Done);
			Emitter.BindLabel(Done);
		};

		It("should suspend with one fallible expression", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FRegisterIndex SetValue = Emitter.AllocateRegister();

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) { Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail); },
					[&] { Emitter.Move(SetValue, OneConstant); },
					[&] { Emitter.Move(SetValue, TwoConstant); });

				// unsuspend
				Emitter.Unify(TestValue, Emitter.Argument(0));

				// return val
				Emitter.Return(SetValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 2; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(I == 0 ? 2 : 1)));
				}
			});
		});

		It("should only run the else branch once", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FRegisterIndex Var = Emitter.AllocateRegister();

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));

				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
						Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, OneConstant, Fail);
					},
					[&] { Emitter.RefSet(Var, OneConstant); },
					[&] {
						const FRegisterIndex Load = Emitter.AllocateRegister();
						const FRegisterIndex Store = Emitter.AllocateRegister();
						Emitter.RefGet(Load, Var);
						Emitter.Add(Store, Load, TwoConstant);
						Emitter.RefSet(Var, Store);
					});

				// unsuspend
				Emitter.Unify(TestValue, Emitter.Argument(0));

				// return val
				const FRegisterIndex Ret = Emitter.AllocateRegister();
				Emitter.RefGet(Ret, Var);
				Emitter.Return(Ret);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 3; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(I == 2 ? 1 : 2)));
				}
			});
		});

		It("should handle nested suspensions", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FRegisterIndex SetValue = Emitter.AllocateRegister();

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
				const FConstantIndex TwoConstant = Emitter.AllocateConstant(VInt(2));
				const FConstantIndex False = Emitter.AllocateConstant(VValue(GlobalFalse()));
				const FConstantIndex True = Emitter.AllocateConstant(VValue(GlobalTrue()));

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						const FRegisterIndex Query = Emitter.AllocateRegister();
						CompileIf(
							Emitter,
							Token,
							[&](auto Token, auto Fail) {
								Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
							},
							[&] { Emitter.Move(Query, True); },
							[&] { Emitter.Move(Query, False); });
						Emitter.QueryFastFail(Emitter.AllocateRegister(), Token, Query, Fail);
					},
					[&] { Emitter.Move(SetValue, OneConstant); },
					[&] { Emitter.Move(SetValue, TwoConstant); });

				// unsuspend
				Emitter.Unify(TestValue, Emitter.Argument(0));

				// return val
				Emitter.Return(SetValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 2; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(I == 0 ? 2 : 1)));
				}
			});
		});

		It("should capture the AwaitPC", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 3, 0);
				const FRegisterIndex TestValue = Emitter.AllocateRegister();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				Emitter.BeginAwait();
				const FOpEmitter::FLabel AwaitPC = Emitter.AllocateAndBindLabel();
				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) { Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail); },
					[&] { Emitter.RefGet(Emitter.AllocateRegister(), Emitter.Argument(0)); },
					[&] { Emitter.RefGet(Emitter.AllocateRegister(), Emitter.Argument(1)); });
				Emitter.EndAwait();
				Emitter.Unify(TestValue, Emitter.Argument(2));
				Emitter.Yield(AwaitPC);

				VFunction& Function = MakeFunction(Context, Emitter);
				{
					VRef& Ref0 = VRef::New(Context);
					VRef& Ref1 = VRef::New(Context);
					FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{Ref0, Ref1, VInt(0)});
					check(Result.Kind == FOpResult::EKind::Yield);
					int Ref0AwaitCount = 0;
					Ref0.ForEachAwaitTask([&](VTask&) {
						++Ref0AwaitCount;
					});
					check(Ref0AwaitCount == 0);
					int Ref1AwaitCount = 0;
					Ref1.ForEachAwaitTask([&](VTask&) {
						++Ref1AwaitCount;
					});
					check(Ref1AwaitCount == 1);
				}
				{
					VRef& Ref0 = VRef::New(Context);
					VRef& Ref1 = VRef::New(Context);
					FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{Ref0, Ref1, VInt(1)});
					check(Result.Kind == FOpResult::EKind::Yield);
					int Ref0AwaitCount = 0;
					Ref0.ForEachAwaitTask([&](VTask&) {
						++Ref0AwaitCount;
					});
					check(Ref0AwaitCount == 1);
					int Ref1AwaitCount = 0;
					Ref1.ForEachAwaitTask([&](VTask&) {
						++Ref1AwaitCount;
					});
					check(Ref1AwaitCount == 0);
				}
			});
		});

		It("don't run then/else more than once", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						const FRegisterIndex TestValue1 = Emitter.AllocateRegister();
						const FRegisterIndex TestValue2 = Emitter.AllocateRegister();
						Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue1, ZeroConstant, Fail);
						Emitter.Unify(TestValue1, OneConstant);

						Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue2, ZeroConstant, Fail);
						Emitter.Unify(TestValue2, OneConstant);
					},
					[&] {
						const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
						Emitter.RefGet(LoadedValue, Var);
						const FRegisterIndex Plus1 = Emitter.AllocateRegister();
						Emitter.Add(Plus1, OneConstant, LoadedValue);
						Emitter.RefSet(Var, Plus1);
					},
					[&] { Emitter.Err(); });

				const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});

		It("don't run then/else more than once 2", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						const FRegisterIndex TestValue1 = Emitter.AllocateRegister();
						const FRegisterIndex TestValue2 = Emitter.AllocateRegister();

						CompileIf(
							Emitter,
							Token,
							[&](auto Token, auto Fail) {
								Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue1, ZeroConstant, Fail);
							},
							[&] {},
							[&] { Emitter.Err(); });
						Emitter.Unify(TestValue1, OneConstant);

						CompileIf(
							Emitter,
							Token,
							[&](auto Token, auto Fail) {
								Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue2, ZeroConstant, Fail);
							},
							[&] {},
							[&] { Emitter.Err(); });
						Emitter.Unify(TestValue2, OneConstant);
					},
					[&] {
						const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
						Emitter.RefGet(LoadedValue, Var);
						const FRegisterIndex Plus1 = Emitter.AllocateRegister();
						Emitter.Add(Plus1, OneConstant, LoadedValue);
						Emitter.RefSet(Var, Plus1);
					},
					[&] { Emitter.Err(); });

				const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});

		It("don't run parent fast failure context if inner then/else fail", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						CompileIf(
							Emitter,
							Token,
							[&](auto Token, auto Fail) {
								Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
							},
							[&] {
								// Fail.
								Emitter.EqFastFail(Emitter.AllocateRegister(), Token, OneConstant, ZeroConstant, Fail);
							},
							[&] { Emitter.Err(); });
					},
					[&] { Emitter.Err(); },
					[&] {
						const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
						Emitter.RefGet(LoadedValue, Var);
						const FRegisterIndex Plus1 = Emitter.AllocateRegister();
						Emitter.Add(Plus1, OneConstant, LoadedValue);
						Emitter.RefSet(Var, Plus1);
					});

				const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);

				Emitter.Unify(TestValue, OneConstant);

				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});

		It("don't run parent fast failure context if inner then/else fail 2", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						CompileIf(
							Emitter,
							Token,
							[&](auto Token, auto Fail) {
								Emitter.NeqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
							},
							[&] {
								// Fail.
								Emitter.EqFastFail(Emitter.AllocateRegister(), Token, OneConstant, ZeroConstant, Fail);
							},
							[&] { Emitter.Err(); });
					},
					[&] { Emitter.Err(); },
					[&] {
						const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
						Emitter.RefGet(LoadedValue, Var);
						const FRegisterIndex Plus1 = Emitter.AllocateRegister();
						Emitter.Add(Plus1, OneConstant, LoadedValue);
						Emitter.RefSet(Var, Plus1);
					});

				Emitter.Unify(TestValue, OneConstant);

				const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});

		It("bump the effect token through lenient failure context suspension", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				// F():int =
				//     var X:int = 0
				//     Y:int
				//     if (Y = 0):
				//         set X += 1
				//     Z := X
				//     Y = 0
				//     Z

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						Emitter.EqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
					},
					[&] {
						const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
						Emitter.RefGet(LoadedValue, Var);
						const FRegisterIndex Plus1 = Emitter.AllocateRegister();
						Emitter.Add(Plus1, OneConstant, LoadedValue);
						Emitter.RefSet(Var, Plus1);
					},
					[&] { Emitter.Err(); });

				const FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Unify(TestValue, ZeroConstant);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn() && Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});

		It("run in the correct parent failure context leniently", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				// F():int =
				//     var Y:int = 0
				//     X:int
				//     if: # normal failure context
				//         if (X = 0) { 0 = 1 } else { Err() } # fast failure context
				//     then:
				//         Err()
				//     else:
				//         set Y += 1
				//     Z := Y
				//     X = 0
				//     Z

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFailLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFailLabel, Id);

				CompileIf(
					Emitter,
					Emitter.AllocateRegister(),
					[&](auto Token, auto Fail) {
						Emitter.EqFastFail(Emitter.AllocateRegister(), Token, TestValue, ZeroConstant, Fail);
					},
					[&] { Emitter.Fail(); },
					[&] { Emitter.Err(); });

				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Err();
				Emitter.BindLabel(OnFailLabel);
				{
					FRegisterIndex LoadedValue = Emitter.AllocateRegister();
					Emitter.RefGet(LoadedValue, Var);
					const FRegisterIndex Plus1 = Emitter.AllocateRegister();
					Emitter.Add(Plus1, OneConstant, LoadedValue);
					Emitter.RefSet(Var, Plus1);
					Emitter.EndBranch(DoneLabel);
				}
				Emitter.BindLabel(DoneLabel);

				FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Unify(TestValue, ZeroConstant);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn());
					check(Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});
	});

	Describe("Nested lenient failure contexts", [this]() {
		It("propagate failure in nested lenient failure contexts", [&, this]() {
			WithRunningContextAndFrankenGC([&, this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				// F():int =
				//     var Y:int = 0
				//     X:int
				//     if:
				//         if (X = 0) { 0 = 1 } else { Err() }
				//     then:
				//         Err()
				//     else:
				//         set Y += 1
				//     Z := Y
				//     X = 0
				//     Z

				const FRegisterIndex Var = Emitter.AllocateRegister();
				Emitter.NewRef(Var, FValueOperand{});
				Emitter.RefSet(Var, ZeroConstant);

				const FRegisterIndex TestValue = Emitter.AllocateRegister();

				const FOpEmitter::FLabel OnFailLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(OnFailLabel, Id);

				{
					FFailureContextId InnerId = Emitter.GetNextFailureContextId();
					const FOpEmitter::FLabel InnerDoneLabel = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerOnFailLabel = Emitter.AllocateLabel();
					Emitter.BeginFailureContext(InnerOnFailLabel, InnerId);
					Emitter.Gte(Emitter.AllocateRegister(), TestValue, ZeroConstant);
					Emitter.EndFailureContext(InnerDoneLabel, InnerId);
					Emitter.Fail();
					Emitter.BindLabel(InnerOnFailLabel);
					Emitter.Err();
					Emitter.BindLabel(InnerDoneLabel);
				}

				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Err();
				Emitter.BindLabel(OnFailLabel);
				{
					FRegisterIndex LoadedValue = Emitter.AllocateRegister();
					Emitter.RefGet(LoadedValue, Var);
					const FRegisterIndex Plus1 = Emitter.AllocateRegister();
					Emitter.Add(Plus1, OneConstant, LoadedValue);
					Emitter.RefSet(Var, Plus1);
					Emitter.EndBranch(DoneLabel);
				}
				Emitter.BindLabel(DoneLabel);

				FRegisterIndex LoadedValue = Emitter.AllocateRegister();
				Emitter.RefGet(LoadedValue, Var);
				Emitter.Unify(TestValue, ZeroConstant);
				Emitter.Return(LoadedValue);

				VFunction& Function = MakeFunction(Context, Emitter);
				for (int32 I = 0; I < 10; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
					check(Result.IsReturn());
					check(Result.Value.IsInt());
					check(VInt::Eq(Context, Result.Value.AsInt(), VInt(1)));
				}
			});
		});
	});

	Describe("Invoking bitwise intrinsics", [this]() {
		const auto CheckBinary = [this](TWriteBarrier<VFunction> VIntrinsics::*Member, int64 Lhs, int64 Rhs, int64 Expected) {
			WithRunningContextAndFrankenGC([this, Member, Lhs, Rhs, Expected](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex LhsRegister = Emitter.AllocateRegister();
				const FRegisterIndex RhsRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

				const FConstantIndex IntrinsicConstant = Emitter.AllocateConstant(*(GlobalProgram->GetIntrinsics().*Member).Get());
				const FConstantIndex LhsConstant = Emitter.AllocateConstant(VInt(Context, Lhs));
				const FConstantIndex RhsConstant = Emitter.AllocateConstant(VInt(Context, Rhs));

				Emitter.Move(LhsRegister, LhsConstant);
				Emitter.Move(RhsRegister, RhsConstant);
				Emitter.Call(ResultRegister, IntrinsicConstant, TArray<FValueOperand>{LhsRegister, RhsRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Expected)));
			});
		};

		It("BitAnd should yield the bitwise AND of its arguments", [this, CheckBinary]() {
			CheckBinary(&VIntrinsics::BitAnd, 12, 10, 12 & 10);
		});

		It("BitOr should yield the bitwise OR of its arguments", [this, CheckBinary]() {
			CheckBinary(&VIntrinsics::BitOr, 12, 10, 12 | 10);
		});

		It("BitXor should yield the bitwise XOR of its arguments", [this, CheckBinary]() {
			CheckBinary(&VIntrinsics::BitXor, 12, 10, 12 ^ 10);
		});

		It("BitNot should yield the bitwise NOT of its argument", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ValueRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

				const FConstantIndex IntrinsicConstant = Emitter.AllocateConstant(*GlobalProgram->GetIntrinsics().BitNot.Get());
				const FConstantIndex ValueConstant = Emitter.AllocateConstant(VInt(Context, 12));

				Emitter.Move(ValueRegister, ValueConstant);
				Emitter.Call(ResultRegister, IntrinsicConstant, TArray<FValueOperand>{ValueRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, ~static_cast<int64>(12))));
			});
		});
	});

	Describe("NewUnionVariant with placeholder operands", [this]() {
		It("should suspend on REQUIRE_CONCRETE and resume once Tag and Payload resolve", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& TagName = VUniqueString::New(Context, "Variant");
				VUnionVariantTag& RealTag = VUnionVariantTag::New(Context, &TagName);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex TagRegister = Emitter.AllocateRegister();
				const FRegisterIndex PayloadRegister = Emitter.AllocateRegister();
				const FRegisterIndex VariantResult = Emitter.AllocateRegister();
				const FConstantIndex RealTagConstant = Emitter.AllocateConstant(VValue(RealTag));
				const FConstantIndex PayloadValue = Emitter.AllocateConstant(VInt(42));

				Emitter.NewUnionVariant(VariantResult, TagRegister, PayloadRegister);
				Emitter.Unify(TagRegister, RealTagConstant);
				Emitter.Unify(PayloadRegister, PayloadValue);
				Emitter.Return(VariantResult);

				VFunction& Function = MakeFunction(Context, Emitter);

				for (int32 I = 0; I < LoopCount; ++I)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(I));
					check(Result.IsReturn());
					VUnionVariant* V = Result.Value.AsCell().DynamicCast<VUnionVariant>();
					check(V != nullptr);
					check(V->GetTag() == &RealTag);
					check(V->GetPayload().IsInt());
					check(VInt::Eq(Context, V->GetPayload().AsInt(), VInt(42)));
				}
			});
		});
	});

	Describe("A function with no procedure", [this]() {
		It("should report no procedure, but a resolved self", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction& Function = VFunction::NewWithoutProcedure(Context);
				check(!Function.HasProcedure());

				// `Self` is `VFalse`, which counts as resolved: there is nothing for `Bind` to
				// supply a receiver to.
				check(Function.HasSelf());
			});
		});

		It("should raise a runtime error when called", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall};

				// Invoked with an empty argument list because it takes no positional parameters:
				// the single-value overload would treat one argument as a packed tuple.
				FOpResult Result = TransactThenInvoke(Context, VFunction::NewWithoutProcedure(Context), VFunction::Args{});
				check(Result.IsError());
			});
		});

		It("should raise a runtime error when spawned", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall};

				FOpResult Result{FOpResult::Error};
				Context.EnterVM([&] {
					Result = VFunction::NewWithoutProcedure(Context).Spawn(Context, VFunction::Args{});
				});
				check(Result.IsError());
			});
		});

		It("should be printable", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				// The missing-procedure singleton is a VNativeProcedure, so AppendToStringImpl still finds
				// a name to print. Both diagnostics and the debugger reach this path.
				VValue Function = VValue(VFunction::NewWithoutProcedure(Context));
				check(!Function.ToString(Context, EValueStringFormat::Diagnostic).IsEmpty());
				check(!Function.ToString(Context, EValueStringFormat::Cells).IsEmpty());
			});
		});

		It("should not be confused with an ordinary function", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				Emitter.Return(Emitter.Argument(0));
				check(MakeFunction(Context, Emitter).HasProcedure());
			});
		});
	});

	Describe("Invoking bit shift intrinsics", [this]() {
		// Returns the shift's result, or 0.0 if the intrinsic failed.
		const auto InvokeShift = [this](FRunningContext Context, TWriteBarrier<VFunction> VIntrinsics::*Member, int64 Value, int64 Count) -> FOpResult {
			FEmptyLocationOpEmitter Emitter(Context, 1, 0);

			const FRegisterIndex ValueRegister = Emitter.AllocateRegister();
			const FRegisterIndex CountRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();

			const FConstantIndex IntrinsicConstant = Emitter.AllocateConstant(*(GlobalProgram->GetIntrinsics().*Member).Get());
			const FConstantIndex ValueConstant = Emitter.AllocateConstant(VInt(Context, Value));
			const FConstantIndex CountConstant = Emitter.AllocateConstant(VInt(Context, Count));
			const FConstantIndex FailedConstant = Emitter.AllocateConstant(VFloat(0.0));

			const FOpEmitter::FLabel OnFailLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

			Emitter.Move(ValueRegister, ValueConstant);
			Emitter.Move(CountRegister, CountConstant);
			const FFailureContextId Id = Emitter.GetNextFailureContextId();
			Emitter.BeginFailureContext(OnFailLabel, Id);
			Emitter.Call(ResultRegister, IntrinsicConstant, TArray<FValueOperand>{ValueRegister, CountRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
			Emitter.EndFailureContext(DoneLabel, Id);
			Emitter.Return(ResultRegister);
			Emitter.BindLabel(OnFailLabel);
			Emitter.Return(FailedConstant);
			Emitter.BindLabel(DoneLabel);

			VFunction& Function = MakeFunction(Context, Emitter);
			return TransactThenInvoke(Context, Function, VInt(0));
		};

		const auto CheckShift = [this, InvokeShift](TWriteBarrier<VFunction> VIntrinsics::*Member, int64 Value, int64 Count, int64 Expected) {
			WithRunningContextAndFrankenGC([this, InvokeShift, Member, Value, Count, Expected](FRunningContext Context) {
				FOpResult Result = InvokeShift(Context, Member, Value, Count);
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Expected)));
			});
		};

		const auto CheckShiftFails = [this, InvokeShift](TWriteBarrier<VFunction> VIntrinsics::*Member, int64 Value, int64 Count) {
			WithRunningContextAndFrankenGC([this, InvokeShift, Member, Value, Count](FRunningContext Context) {
				FScopedRuntimeErrorRecorder Recorder{};

				FOpResult Result = InvokeShift(Context, Member, Value, Count);
				check(Result.IsReturn() && Result.Value.IsFloat());
			});
		};

		const auto CheckShiftRaises = [this, InvokeShift](TWriteBarrier<VFunction> VIntrinsics::*Member, int64 Value, int64 Count) {
			WithRunningContextAndFrankenGC([this, InvokeShift, Member, Value, Count](FRunningContext Context) {
				FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_MathIntrinsicCallFailure};

				FOpResult Result = InvokeShift(Context, Member, Value, Count);
				check(Result.Kind == FOpResult::Error);
			});
		};

		It("BitShiftLeft should multiply its argument by a power of two", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftLeft, 3, 5, 3 * 32);
		});

		It("BitShiftLeft should widen past int32 onto the heap-int path", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftLeft, 1, 62, int64(1) << 62);
		});

		It("BitShiftRight should floor-divide its argument by a power of two", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftRight, 96, 5, 3);
		});

		It("BitShiftRight should floor a negative argument away from zero", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftRight, -97, 5, -4);
			CheckShift(&VIntrinsics::BitShiftRight, INT64_MIN, 63, -1);
		});

		It("BitShiftRight past the width of its argument should yield the sign fill", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftRight, -1, 4096, -1);
			CheckShift(&VIntrinsics::BitShiftRight, 5, 4096, 0);
		});

		It("Shifting zero by a large count should still be zero", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftLeft, 0, int64(1) << 40, 0);
		});

		It("BitShiftLeft of a negative value should multiply it by a power of two", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftLeft, -5, 2, -20);
			CheckShift(&VIntrinsics::BitShiftLeft, -1, 0, -1);
			CheckShift(&VIntrinsics::BitShiftLeft, -1, 63, INT64_MIN);
			CheckShift(&VIntrinsics::BitShiftLeft, -(int64(1) << 62), 1, INT64_MIN);
		});

		It("BitShiftLeft with a negative count should fail", [this, CheckShiftFails]() {
			CheckShiftFails(&VIntrinsics::BitShiftLeft, 5, -2);
			CheckShiftFails(&VIntrinsics::BitShiftLeft, 0, -1);
			CheckShiftFails(&VIntrinsics::BitShiftLeft, 5, INT64_MIN);
		});

		It("BitShiftRight with a negative count should fail", [this, CheckShiftFails]() {
			CheckShiftFails(&VIntrinsics::BitShiftRight, 5, -2);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 2, -5);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 5, -1);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 0, -1);
			CheckShiftFails(&VIntrinsics::BitShiftRight, -5, -2);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 5, INT32_MIN);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 5, int64(INT32_MIN) - 1);
			CheckShiftFails(&VIntrinsics::BitShiftRight, 5, INT64_MIN);
			CheckShiftFails(&VIntrinsics::BitShiftRight, int64(1) << 40, -2);
			CheckShiftFails(&VIntrinsics::BitShiftRight, INT64_MIN, -2);
			CheckShiftFails(&VIntrinsics::BitShiftRight, INT64_MAX, -1);
		});

		It("BitShiftLeft should raise a runtime error when the result exceeds MaxLengthBits", [this, CheckShiftRaises]() {
			CheckShiftRaises(&VIntrinsics::BitShiftLeft, 1, VHeapInt::MaxLengthBits);
			CheckShiftRaises(&VIntrinsics::BitShiftLeft, 1, INT64_MAX);
		});

		It("BitShiftLeft of a negative value should raise a runtime error when the result exceeds MaxLengthBits", [this, CheckShiftRaises]() {
			CheckShiftRaises(&VIntrinsics::BitShiftLeft, -1, VHeapInt::MaxLengthBits);
		});

		It("BitShiftLeft up to exactly MaxLengthBits should succeed", [this, InvokeShift]() {
			WithRunningContextAndFrankenGC([this, InvokeShift](FRunningContext Context) {
				FOpResult Result = InvokeShift(Context, &VIntrinsics::BitShiftLeft, 1, VHeapInt::MaxLengthBits - 1);
				check(Result.IsReturn() && Result.Value.IsInt());
				check(Result.Value.StaticCast<VHeapInt>().GetMagnitudeBits() == VHeapInt::MaxLengthBits);
			});
		});

		It("BitShiftLeft of a multi-digit heap int up to MaxLengthBits should not overflow its allocation", [this, InvokeShift]() {
			WithRunningContextAndFrankenGC([this, InvokeShift](FRunningContext Context) {
				FOpResult Result = InvokeShift(Context, &VIntrinsics::BitShiftLeft, int64(1) << 40, VHeapInt::MaxLengthBits - 64);
				check(Result.IsReturn() && Result.Value.IsInt());
				check(Result.Value.StaticCast<VHeapInt>().GetMagnitudeBits() == 41 + VHeapInt::MaxLengthBits - 64);
			});
		});

		It("BitShiftLeft should handle the exact int64 boundaries", [this, CheckShift]() {
			CheckShift(&VIntrinsics::BitShiftLeft, (int64(1) << 62) - 1, 1, INT64_MAX - 1);
			CheckShift(&VIntrinsics::BitShiftLeft, int64(1) << 31, 31, int64(1) << 62);
		});
	});

	Describe("Emitting ops that have padding", [this]() {
		It("should leave the padding bytes zeroed", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				static constexpr int32 NumMoves = 1024;

				// Free blocks full of nonzero bytes in each size the emitter's op buffer grows through, so that the buffer reuses them.
				for (int32 Round = 0; Round < 4; ++Round)
				{
					TArray<uint8> DirtyBuffers[8];
					for (TArray<uint8>& DirtyBuffer : DirtyBuffers)
					{
						for (int32 Index = 0; Index <= NumMoves; ++Index)
						{
							DirtyBuffer.AddUninitialized(sizeof(FOpMove));
							FMemory::Memset(DirtyBuffer.GetData(), 0xA5, DirtyBuffer.Max());
						}
					}
				}

				FEmptyLocationOpEmitter Emitter(Context, 0, 0);
				Emitter.DisableRegisterAllocation();
				const FRegisterIndex Dest = Emitter.AllocateRegisterNoReset();
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				for (int32 Index = 0; Index < NumMoves; ++Index)
				{
					Emitter.Move(Dest, ZeroConstant);
				}
				Emitter.Return(Dest);
				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				auto CountNonZeroBytes = [](const uint8* Begin, const uint8* End) {
					int32 NumNonZeroBytes = 0;
					for (const uint8* Byte = Begin; Byte < End; ++Byte)
					{
						NumNonZeroBytes += *Byte != 0;
					}
					return NumNonZeroBytes;
				};

				int32 NumPaddingBytes = 0;
				int32 NumNonZeroPaddingBytes = 0;
				const FOpMove* Moves = BitCast<const FOpMove*>(Procedure.GetOpsBegin());
				for (int32 Index = 0; Index < NumMoves; ++Index)
				{
					const FOpMove& Move = Moves[Index];
					const uint8* OpcodeEnd = BitCast<const uint8*>(&Move.Opcode) + sizeof(Move.Opcode);
					const uint8* DestBegin = BitCast<const uint8*>(&Move.Dest);
					const uint8* SourceEnd = BitCast<const uint8*>(&Move.Source) + sizeof(Move.Source);
					const uint8* MoveEnd = BitCast<const uint8*>(&Move + 1);
					NumPaddingBytes += static_cast<int32>((DestBegin - OpcodeEnd) + (MoveEnd - SourceEnd));
					NumNonZeroPaddingBytes += CountNonZeroBytes(OpcodeEnd, DestBegin) + CountNonZeroBytes(SourceEnd, MoveEnd);
				}

				// If Move stops having padding, this test needs another op.
				TestTrue(TEXT("Move has padding bytes"), NumPaddingBytes > 0);
				TestEqual(TEXT("Nonzero padding bytes"), NumNonZeroPaddingBytes, 0);
			});
		});
	});
}
#endif
