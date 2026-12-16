// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "Containers/Array.h"
#include "Internationalization/Text.h"
#include "TestHelpers.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMContextImpl.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMValue.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

BEGIN_DEFINE_SPEC(FVerseVMFailureContextReuseTestFixture,
	"VerseVMFailureContextReuse",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMFailureContextReuseTestFixture)

namespace FailureContextReuseTest
{
using namespace Verse;

// The thunks are plain function pointers, so what they observe is recorded in file-static storage.
// Every It clears it before running.
TArray<const void*> RecordedFailureContexts;
int32 NumRecordingCalls = 0;
bool bDoRetry = true;

AUTORTFM_DISABLE void ResetRecording()
{
	RecordedFailureContexts.Reset();
	NumRecordingCalls = 0;
	bDoRetry = true;
}

AUTORTFM_DISABLE void RecordFailureContext(FRunningContext Context)
{
	RecordedFailureContexts.Add(Context.NativeFrame()->FailureContext);
}

AUTORTFM_DISABLE bool AllIdentical(const TArray<const void*>& Cells)
{
	for (const void* Cell : Cells)
	{
		if (Cell == nullptr || Cell != Cells[0])
		{
			return false;
		}
	}
	return Cells.Num() > 0;
}

AUTORTFM_DISABLE bool AllDistinct(const TArray<const void*>& Cells)
{
	for (int32 Index = 0; Index < Cells.Num(); ++Index)
	{
		for (int32 Other = Index + 1; Other < Cells.Num(); ++Other)
		{
			if (Cells[Index] == Cells[Other])
			{
				return false;
			}
		}
	}
	return true;
}

AUTORTFM_DISABLE bool IsIntResult(FRunningContext Context, const FOpResult& Result, int64 Expected)
{
	return Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, Expected));
}

// Records the failure context the call runs under.
AUTORTFM_DISABLE FNativeCallResult RecordThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	V_RETURN(VValue());
}

// Records the failure context, then fails on every odd call.
AUTORTFM_DISABLE FNativeCallResult RecordFailOddThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	const bool bFail = (NumRecordingCalls++ & 1) != 0;
	V_FAIL_IF(bFail);
	V_RETURN(VValue());
}

// Records the failure context, then blocks on a placeholder argument and returns it once concrete.
AUTORTFM_DISABLE FNativeCallResult RecordBlockThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	V_REQUIRE_CONCRETE(Arguments[0]);
	V_RETURN(Arguments[0]);
}

// Records the failure context, then invokes the function in Arguments[0] with Arguments[1] from within the native call.
AUTORTFM_DISABLE FNativeCallResult ReenterThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	return Arguments[0].StaticCast<VFunction>().Invoke(Context, Arguments[1]);
}

// As ReenterThunk, but enters the VM through a new transaction.
AUTORTFM_DISABLE FNativeCallResult ReenterTransactionThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	VFunction& Function = Arguments[0].StaticCast<VFunction>();
	VValue Argument = Arguments[1];
	FOpResult Result{FOpResult::Error};
	Context.TransactThenEnterVM([&] {
		Result = Function.Invoke(Context, Argument);
	});
	return Result;
}

// Records the failure context, then aborts the AutoRTFM transaction from within the native call.
AUTORTFM_DISABLE FNativeCallResult AbortTransactionThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	return Context.Close([] {
		AutoRTFM::AbortTransaction();
	});
}

// Records the failure context, then enters a child transaction through TransactThenEnterVM and aborts it without
// invoking Verse, so only the child failure context left attached to the caller's context can reveal the call.
AUTORTFM_DISABLE FNativeCallResult AbortChildTransactionThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	Context.TransactThenEnterVM([&] {
		FOpResult Ignored = Context.Close([] {
			AutoRTFM::AbortTransaction();
		});
		(void)Ignored;
	});
	V_RETURN(VValue());
}

// Raises a runtime error and returns Error, which must stop the invocation whatever the context state.
AUTORTFM_DISABLE FNativeCallResult RuntimeErrorThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordFailureContext(Context);
	Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_NativeInternal, FText::FromString("Raised by FailureContextReuseTests."));
	return {FOpResult::Error};
}

// Retries the transaction the first time it runs.
AUTORTFM_DISABLE FNativeCallResult RetryOnceThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	return Context.Close([] {
		if (AutoRTFM::ForTheRuntime::GetRetryTransaction() == AutoRTFM::ForTheRuntime::RetryNestedToo)
		{
			return;
		}

		if (bDoRetry)
		{
			AutoRTFM::OnRetry([] { bDoRetry = false; });
			AutoRTFM::CascadingRetryTransaction();
		}
		else
		{
			AutoRTFM::OnAbort([] { bDoRetry = true; });
			AutoRTFM::OnCommit([] { bDoRetry = true; });
		}
	});
}

AUTORTFM_DISABLE VFunction& NewNativeFunction(FRunningContext Context, uint32 NumParameters, VNativeProcedure::FThunkFn Thunk, const char* Name)
{
	VNativeProcedure& Procedure = VNativeProcedure::New(Context, NumParameters, Thunk, VUniqueString::New(Context, Name));
	return VFunction::New(Context, Procedure, GlobalFalse());
}

// A function with one parameter that returns the constant Result.
AUTORTFM_DISABLE VFunction& NewConstantFunction(FRunningContext Context, int32 Result)
{
	FEmptyLocationOpEmitter Emitter(Context, 1, 0);
	const FConstantIndex ResultConstant = Emitter.AllocateConstant(VInt(Result));
	Emitter.Return(ResultConstant);
	return MakeFunction(Context, Emitter);
}

// A function with one parameter that fails.
AUTORTFM_DISABLE VFunction& NewFailingFunction(FRunningContext Context)
{
	FEmptyLocationOpEmitter Emitter(Context, 1, 0);
	const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
	const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));
	Emitter.Gte(Emitter.AllocateRegister(), ZeroConstant, OneConstant);
	Emitter.Return(OneConstant);
	return MakeFunction(Context, Emitter);
}

// Sums, in Value, 1 for each guarded call that succeeds and 100 for each that fails.
struct AUTORTFM_DISABLE FAccumulator
{
	FRegisterIndex Value;
	FConstantIndex Success;
	FConstantIndex Failure;
};

AUTORTFM_DISABLE FAccumulator EmitAccumulator(FEmptyLocationOpEmitter& Emitter)
{
	FAccumulator Accumulator;
	Accumulator.Value = Emitter.AllocateRegister();
	Accumulator.Success = Emitter.AllocateConstant(VInt(1));
	Accumulator.Failure = Emitter.AllocateConstant(VInt(100));
	const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
	Emitter.Move(Accumulator.Value, ZeroConstant);
	return Accumulator;
}

// Emits: BeginFailureContext; Call; EndFailureContext; Value += Success, or Value += Failure if the call failed.
AUTORTFM_DISABLE void EmitGuardedCall(FEmptyLocationOpEmitter& Emitter, FAccumulator& Accumulator, FConstantIndex Callee, TArray<FValueOperand>&& Arguments)
{
	const FOpEmitter::FLabel FailedLabel = Emitter.AllocateLabel();
	const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

	// Registers are single assignment, so each block defines a new one rather than updating Value.
	const FRegisterIndex PreviousValue = Accumulator.Value;
	Accumulator.Value = Emitter.AllocateRegister();

	FFailureContextId Id = Emitter.GetNextFailureContextId();
	Emitter.BeginFailureContext(FailedLabel, Id);
	Emitter.Call(Emitter.AllocateRegister(), Callee, MoveTemp(Arguments), TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
	Emitter.EndFailureContext(DoneLabel, Id);
	Emitter.Add(Accumulator.Value, PreviousValue, Accumulator.Success);
	Emitter.Jump(DoneLabel);
	Emitter.BindLabel(FailedLabel);
	Emitter.Add(Accumulator.Value, PreviousValue, Accumulator.Failure);
	Emitter.BindLabel(DoneLabel);
}
} // namespace FailureContextReuseTest

// Not covered by a spec: the Yield escape (a native that returns Yield needs a running task to yield from) and the
// SuspensionCount check on its own (a native can only leave a suspension on the caller's context by re-entering Verse,
// which already escapes it through bEnteredVMFromNative).
void FVerseVMFailureContextReuseTestFixture::Define()
{
	using namespace Verse;
	using namespace FailureContextReuseTest;

	Describe("A native function called inside a failure context", [this]() {
		It("should reuse the failure context on every iteration", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RecordFunction = NewNativeFunction(Context, 0, RecordThunk, "Record");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex RecordConstant = Emitter.AllocateConstant(RecordFunction);
				for (int32 Block = 0; Block < 8; ++Block)
				{
					EmitGuardedCall(Emitter, Accumulator, RecordConstant, TArray<FValueOperand>{});
				}
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("All eight blocks succeeded", IsIntResult(Context, Result, 8));
				TestEqual("The native function ran in every block", RecordedFailureContexts.Num(), 8);
				TestTrue("Every block reused the same failure context", AllIdentical(RecordedFailureContexts));
			});
		});

		It("should reuse the failure context after the native function fails", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RecordFailOddFunction = NewNativeFunction(Context, 0, RecordFailOddThunk, "RecordFailOdd");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex RecordFailOddConstant = Emitter.AllocateConstant(RecordFailOddFunction);
				for (int32 Block = 0; Block < 8; ++Block)
				{
					EmitGuardedCall(Emitter, Accumulator, RecordFailOddConstant, TArray<FValueOperand>{});
				}
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Four blocks succeeded and four failed", IsIntResult(Context, Result, 4 + 4 * 100));
				TestEqual("The native function ran in every block", RecordedFailureContexts.Num(), 8);
				TestTrue("Every block reused the same failure context", AllIdentical(RecordedFailureContexts));
			});
		});

		It("should reuse both nested failure contexts", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RecordFunction = NewNativeFunction(Context, 0, RecordThunk, "Record");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex RecordConstant = Emitter.AllocateConstant(RecordFunction);
				for (int32 Block = 0; Block < 4; ++Block)
				{
					const FOpEmitter::FLabel OuterFailedLabel = Emitter.AllocateLabel();
					const FOpEmitter::FLabel OuterDoneLabel = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerFailedLabel = Emitter.AllocateLabel();
					const FOpEmitter::FLabel InnerDoneLabel = Emitter.AllocateLabel();

					// Registers are single assignment, so each block defines a new one rather than updating Value.
					const FRegisterIndex PreviousValue = Accumulator.Value;
					Accumulator.Value = Emitter.AllocateRegister();

					FFailureContextId OuterId = Emitter.GetNextFailureContextId();
					FFailureContextId InnerId = Emitter.GetNextFailureContextId();
					Emitter.BeginFailureContext(OuterFailedLabel, OuterId);
					Emitter.Call(Emitter.AllocateRegister(), RecordConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
					Emitter.BeginFailureContext(InnerFailedLabel, InnerId);
					Emitter.Call(Emitter.AllocateRegister(), RecordConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
					Emitter.EndFailureContext(InnerDoneLabel, InnerId);
					Emitter.BindLabel(InnerFailedLabel);
					Emitter.BindLabel(InnerDoneLabel);
					Emitter.EndFailureContext(OuterDoneLabel, OuterId);
					Emitter.Add(Accumulator.Value, PreviousValue, Accumulator.Success);
					Emitter.Jump(OuterDoneLabel);
					Emitter.BindLabel(OuterFailedLabel);
					Emitter.Add(Accumulator.Value, PreviousValue, Accumulator.Failure);
					Emitter.BindLabel(OuterDoneLabel);
				}
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("All four blocks succeeded", IsIntResult(Context, Result, 4));
				TestEqual("The native function ran twice per block", RecordedFailureContexts.Num(), 8);

				TArray<const void*> OuterCells;
				TArray<const void*> InnerCells;
				for (int32 Index = 0; Index < RecordedFailureContexts.Num(); ++Index)
				{
					(Index % 2 == 0 ? OuterCells : InnerCells).Add(RecordedFailureContexts[Index]);
				}
				TestTrue("Every block reused the same outer failure context", AllIdentical(OuterCells));
				TestTrue("Every block reused the same inner failure context", AllIdentical(InnerCells));
				TestTrue("The outer and inner failure contexts differ", OuterCells.Num() > 0 && InnerCells.Num() > 0 && OuterCells[0] != InnerCells[0]);
			});
		});

		It("should complete when native calls are nested deeper than the cache capacity", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RecordFunction = NewNativeFunction(Context, 0, RecordThunk, "Record");

				static constexpr int32 Depth = 33;
				static constexpr int32 NumRepetitions = 2;

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FRegisterIndex ResultRegister;
				const FConstantIndex RecordConstant = Emitter.AllocateConstant(RecordFunction);
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				for (int32 Repetition = 0; Repetition < NumRepetitions; ++Repetition)
				{
					TArray<FOpEmitter::FLabel> FailedLabels;
					TArray<FFailureContextId> Ids;
					for (int32 Level = 0; Level < Depth; ++Level)
					{
						FailedLabels.Add(Emitter.AllocateLabel());
						Ids.Add(Emitter.GetNextFailureContextId());
						Emitter.BeginFailureContext(FailedLabels.Last(), Ids.Last());
					}
					Emitter.Call(Emitter.AllocateRegister(), RecordConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
					for (int32 Level = Depth - 1; Level >= 0; --Level)
					{
						const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
						Emitter.EndFailureContext(DoneLabel, Ids[Level]);
						Emitter.BindLabel(FailedLabels[Level]);
						Emitter.BindLabel(DoneLabel);
					}
					ResultRegister = Emitter.AllocateRegister();
					Emitter.Move(ResultRegister, OneConstant);
				}
				Emitter.Return(ResultRegister);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("The function returned 1", IsIntResult(Context, Result, 1));
				TestEqual("The native function ran in every repetition", RecordedFailureContexts.Num(), NumRepetitions);
			});
		});
	});

	Describe("A native function that cannot be proven to leave its failure context alone", [this]() {
		It("should complete leniently when the native function blocks on a placeholder", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RecordBlockFunction = NewNativeFunction(Context, 1, RecordBlockThunk, "RecordBlock");
				VFunction& RecordFunction = NewNativeFunction(Context, 0, RecordThunk, "Record");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex PlaceholderRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FRegisterIndex ScratchRegister = Emitter.AllocateRegister();
				const FConstantIndex RecordBlockConstant = Emitter.AllocateConstant(RecordBlockFunction);
				const FConstantIndex RecordConstant = Emitter.AllocateConstant(RecordFunction);

				// The first block ends while the native function is still blocked, so it completes leniently
				// once the placeholder is bound after the failure context.
				const FOpEmitter::FLabel FirstFailedLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel FirstDoneLabel = Emitter.AllocateLabel();
				FFailureContextId FirstId = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FirstFailedLabel, FirstId);
				Emitter.Call(ResultRegister, RecordBlockConstant, TArray<FValueOperand>{PlaceholderRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.EndFailureContext(FirstDoneLabel, FirstId);
				Emitter.BindLabel(FirstFailedLabel);
				Emitter.BindLabel(FirstDoneLabel);
				Emitter.Unify(PlaceholderRegister, ArgumentRegister);

				const FOpEmitter::FLabel SecondFailedLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel SecondDoneLabel = Emitter.AllocateLabel();
				FFailureContextId SecondId = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(SecondFailedLabel, SecondId);
				Emitter.Call(ScratchRegister, RecordConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.EndFailureContext(SecondDoneLabel, SecondId);
				Emitter.BindLabel(SecondFailedLabel);
				Emitter.BindLabel(SecondDoneLabel);
				Emitter.Return(ResultRegister);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(43));
				TestTrue("The function returned 43", IsIntResult(Context, Result, 43));
				TestTrue("The native function ran in both blocks", RecordedFailureContexts.Num() >= 2);
				if (RecordedFailureContexts.Num() >= 2)
				{
					TestTrue("The next block did not reuse the failure context the blocked native function ran under", RecordedFailureContexts[0] != RecordedFailureContexts.Last());
				}
			});
		});

		It("should not reuse the failure context after a clean re-entry", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& ReenterFunction = NewNativeFunction(Context, 2, ReenterThunk, "Reenter");
				VFunction& RecordFunction = NewNativeFunction(Context, 0, RecordThunk, "Record");
				VFunction& TrivialFunction = NewConstantFunction(Context, 7);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex ReenterConstant = Emitter.AllocateConstant(ReenterFunction);
				const FConstantIndex RecordConstant = Emitter.AllocateConstant(RecordFunction);
				const FConstantIndex TrivialConstant = Emitter.AllocateConstant(TrivialFunction);
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{TrivialConstant, ZeroConstant});
				EmitGuardedCall(Emitter, Accumulator, RecordConstant, TArray<FValueOperand>{});
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Both blocks succeeded", IsIntResult(Context, Result, 2));
				TestEqual("The native function ran in both blocks", RecordedFailureContexts.Num(), 2);
				if (RecordedFailureContexts.Num() == 2)
				{
					TestTrue("The next block did not reuse the failure context the re-entering native function ran under", RecordedFailureContexts[0] != RecordedFailureContexts[1]);
				}
			});
		});

		It("should complete when re-entering through TransactThenEnterVM", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& ReenterFunction = NewNativeFunction(Context, 2, ReenterTransactionThunk, "ReenterTransaction");
				VFunction& SucceedingFunction = NewConstantFunction(Context, 1);
				VFunction& FailingFunction = NewFailingFunction(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex ReenterConstant = Emitter.AllocateConstant(ReenterFunction);
				const FConstantIndex SucceedingConstant = Emitter.AllocateConstant(SucceedingFunction);
				const FConstantIndex FailingConstant = Emitter.AllocateConstant(FailingFunction);
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{SucceedingConstant, ZeroConstant});
				EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{FailingConstant, ZeroConstant});
				EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{SucceedingConstant, ZeroConstant});
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Two blocks succeeded and one failed", IsIntResult(Context, Result, 2 + 100));
				TestEqual("The native function ran in every block", RecordedFailureContexts.Num(), 3);
				TestTrue("No block reused the failure context of an earlier block", AllDistinct(RecordedFailureContexts));
			});
		});

		It("should alternate failure and success through re-entry", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& ReenterFunction = NewNativeFunction(Context, 2, ReenterThunk, "Reenter");
				VFunction& SucceedingFunction = NewConstantFunction(Context, 1);
				VFunction& FailingFunction = NewFailingFunction(Context);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex ReenterConstant = Emitter.AllocateConstant(ReenterFunction);
				const FConstantIndex SucceedingConstant = Emitter.AllocateConstant(SucceedingFunction);
				const FConstantIndex FailingConstant = Emitter.AllocateConstant(FailingFunction);
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				for (int32 Pair = 0; Pair < 3; ++Pair)
				{
					EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{SucceedingConstant, ZeroConstant});
					EmitGuardedCall(Emitter, Accumulator, ReenterConstant, TArray<FValueOperand>{FailingConstant, ZeroConstant});
				}
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Three blocks succeeded and three failed", IsIntResult(Context, Result, 3 + 3 * 100));
				TestEqual("The native function ran in every block", RecordedFailureContexts.Num(), 6);
				TestTrue("No block reused the failure context of an earlier block", AllDistinct(RecordedFailureContexts));
			});
		});

		It("should take the failure branch when the native aborts its transaction", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& AbortFunction = NewNativeFunction(Context, 0, AbortTransactionThunk, "AbortTransaction");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex AbortConstant = Emitter.AllocateConstant(AbortFunction);
				EmitGuardedCall(Emitter, Accumulator, AbortConstant, TArray<FValueOperand>{});
				EmitGuardedCall(Emitter, Accumulator, AbortConstant, TArray<FValueOperand>{});
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Both blocks took the failure branch", IsIntResult(Context, Result, 2 * 100));
				TestEqual("The native function ran in both blocks", RecordedFailureContexts.Num(), 2);
				TestTrue("The second block did not reuse the failure context the aborting native function ran under", AllDistinct(RecordedFailureContexts));
			});
		});


		It("should not reuse the failure context after a native aborts a child transaction without invoking Verse", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& AbortChildFunction = NewNativeFunction(Context, 0, AbortChildTransactionThunk, "AbortChildTransaction");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex AbortChildConstant = Emitter.AllocateConstant(AbortChildFunction);
				EmitGuardedCall(Emitter, Accumulator, AbortChildConstant, TArray<FValueOperand>{});
				EmitGuardedCall(Emitter, Accumulator, AbortChildConstant, TArray<FValueOperand>{});
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				TestTrue("Both blocks succeeded", IsIntResult(Context, Result, 2));
				TestEqual("The native function ran in both blocks", RecordedFailureContexts.Num(), 2);
				TestTrue("The second block did not reuse the failure context the child-aborting native function ran under", AllDistinct(RecordedFailureContexts));
			});
		});
		It("should report a runtime error raised by a native inside a failure context", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RuntimeErrorFunction = NewNativeFunction(Context, 0, RuntimeErrorThunk, "RuntimeError");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				FAccumulator Accumulator = EmitAccumulator(Emitter);
				const FConstantIndex RuntimeErrorConstant = Emitter.AllocateConstant(RuntimeErrorFunction);
				EmitGuardedCall(Emitter, Accumulator, RuntimeErrorConstant, TArray<FValueOperand>{});
				Emitter.Return(Accumulator.Value);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result;
				{
					FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_NativeInternal};
					Result = TransactThenInvoke(Context, Function, VInt(0));
				}
				TestTrue("The invocation ended with a runtime error", Result.IsError());
				TestEqual("The native function ran once", RecordedFailureContexts.Num(), 1);
			});
		});

		It("should produce the expected value when a native retries its transaction inside a failure context", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ResetRecording();
				VFunction& RetryOnceFunction = NewNativeFunction(Context, 0, RetryOnceThunk, "RetryOnce");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ScratchRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex RetryOnceConstant = Emitter.AllocateConstant(RetryOnceFunction);
				const FConstantIndex FiveConstant = Emitter.AllocateConstant(VInt(5));
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));

				const FOpEmitter::FLabel FailedLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FailedLabel, Id);
				Emitter.Call(ScratchRegister, RetryOnceConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Add(ResultRegister, ArgumentRegister, FiveConstant);
				Emitter.Return(ResultRegister);
				Emitter.BindLabel(FailedLabel);
				Emitter.Return(ZeroConstant);
				Emitter.BindLabel(DoneLabel);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(3));
				TestTrue("The function returned 8", IsIntResult(Context, Result, 8));
			});
		});
	});
}

#endif
