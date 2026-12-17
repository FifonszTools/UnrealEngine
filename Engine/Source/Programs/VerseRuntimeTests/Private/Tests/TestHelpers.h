// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Experimental/Async/ConditionVariable.h"
#include "HAL/Thread.h"
#include "Misc/MonotonicTime.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "VerseVM/Inline/VVMEnterVMInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseStruct.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

namespace Verse
{
template <typename TContext>
VUniqueString& EmptyString(TContext&& Context)
{
	return VUniqueString::New(::Forward<TContext>(Context), "");
}

struct AUTORTFM_DISABLE FEmptyLocationOpEmitter : FOpEmitter
{
	FEmptyLocationOpEmitter(FAllocationContext Context, uint32 NumPositionalParameters, uint32 NumNamedParameters)
		: FOpEmitter(Context, EmptyString(Context), EmptyString(Context), /*Package*/ nullptr, /*bCanAccessEpicInternal*/ false, NumPositionalParameters, NumNamedParameters)
	{
	}

#define VISIT_OP(Name)                                                                   \
	using FOpEmitter::Name;                                                              \
	template <typename... ArgumentTypes>                                                 \
	int32 Name(ArgumentTypes&&... Arguments)                                             \
	{                                                                                    \
		return EmitOp<FOp##Name>(EmptyLocation(), Forward<ArgumentTypes>(Arguments)...); \
	}
	VERSE_ENUM_OPS(VISIT_OP)
#undef VISIT_OP

	using FOpEmitter::Fail;

	int32 Fail()
	{
		return Fail(EmptyLocation());
	}

	int32 EndFailureContext(FLabel Done, FFailureContextId Id)
	{
		return EmitOp<FOpEndFailureContext>(EmptyLocation(), NoRegister(), Done, Id);
	}

	int32 EndFastFailureContext(FRegisterIndex OuterLeniencyIndicator, FRegisterIndex LeniencyIndicator, FLabel OnDone)
	{
		return EmitOp<FOpEndFastFailureContext>(EmptyLocation(), NoRegister(), OuterLeniencyIndicator, LeniencyIndicator, OnDone);
	}

	int32 EndBranch(FLabel Done)
	{
		return EmitOp<FOpEndBranch>(EmptyLocation(), NoRegister(), FValueOperand(), Done);
	}

	using FOpEmitter::AllocateRegister;

	FRegisterIndex AllocateRegister()
	{
		return AllocateRegister(EmptyLocation());
	}
};

AUTORTFM_DISABLE inline VFunction& MakeFunction(FRunningContext Context, FOpEmitter& Emitter)
{
	VProcedure& Procedure = Emitter.MakeProcedure(Context);
	return VFunction::New(Context, Procedure, GlobalFalse());
}

// Make a class in its own package, with a constructor that returns false.
// Pass a native struct to make a struct with a native representation.
AUTORTFM_DISABLE inline VClass& MakeTestClass(FRunningContext Context, const TArray<VArchetype::VEntry>& Fields, UVerseStruct* NativeStruct = nullptr)
{
	FEmptyLocationOpEmitter Constructor(Context, 0, 0);
	Constructor.Return(Constructor.AllocateConstant(GlobalFalse()));
	VProcedure& Body = Constructor.MakeProcedure(Context);
	VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, ""), VUniqueString::New(Context, ""), 0);
	VArchetype& Archetype = VArchetype::New(Context, VValue(), Fields);
	return VClass::New(Context, &Package, &VArray::New(Context, ""), &VArray::New(Context, "cache_test"),
		nullptr, nullptr, NativeStruct ? VValue(NativeStruct) : VValue(), false,
		NativeStruct ? VClass::EKind::Struct : VClass::EKind::Class,
		NativeStruct ? VClass::EFlags::NativeRepresentation : VClass::EFlags::None, VClass::EExtraFlags::None, {}, Archetype, Body,
		GUObjectLeniency ? nullptr : &Body);
}

template <typename... ArgTypes>
static Verse::FOpResult TransactThenInvoke(FRunningContext Context, Verse::VFunction& Function, VValue Argument, TWriteBarrier<VUniqueString>* NamedArg = nullptr)
{
	Verse::FOpResult Result{Verse::FOpResult::Error};
	Context.EnterVM([&] {
		Result = Function.Invoke(Context, Argument, NamedArg);
	});
	return Result;
}

template <typename... ArgTypes>
static Verse::FOpResult TransactThenInvoke(FRunningContext Context, Verse::VFunction& Function, VFunction::Args&& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs = {}, TArrayView<VValue> NamedArgVals = {})
{
	Verse::FOpResult Result{Verse::FOpResult::Error};
	Context.EnterVM([&] {
		Result = Function.Invoke(Context, MoveTemp(Arguments), NamedArgs, NamedArgVals);
	});
	return Result;
}

// Records the diagnostics passed to FContext::RaiseVerseRuntimeError while in scope and verifies,
// on destruction, that the list matches and is in order. The expectation is always spelled
// out, including when a scope is expected to raise nothing:
//
//     FScopedRuntimeErrorRecorder Recorder{};                                     // raises nothing
//     FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_Foo};   // raises Foo, once
//
// We also save the runtime error text in a separate Messages array which tests can reference.
//
// Do not nest recorders: each active recorder sees every broadcast error.
struct FScopedRuntimeErrorRecorder
{
	TArray<ERuntimeDiagnostic> Raised;

	// The messages associated with each raised runtime error.
	// Message text is not enforced by this class, but it's available for tests to reference.
	TArray<FString> Messages;

	explicit FScopedRuntimeErrorRecorder(std::initializer_list<ERuntimeDiagnostic> InExpected, bool bInLogErrors = false)
		: Expected(InExpected)
		, bPreviousLogErrors(FVerseRuntimeErrorDelegates::bLogErrors)
	{
		FVerseRuntimeErrorDelegates::bLogErrors = bInLogErrors;
		Handle = FVerseRuntimeErrorDelegates::OnVerseRuntimeError.AddLambda(
			[this](ERuntimeDiagnostic Diagnostic, const FText& MessageText, const FString&) {
				Raised.Add(Diagnostic);
				Messages.Add(MessageText.ToString());
			});
	}

	~FScopedRuntimeErrorRecorder()
	{
		FVerseRuntimeErrorDelegates::OnVerseRuntimeError.Remove(Handle);
		FVerseRuntimeErrorDelegates::bLogErrors = bPreviousLogErrors;

		// Fail if the runtime error expectations did not match reality.
		checkf(Raised == Expected, TEXT("Raised [%ls], expected [%ls]"), *Describe(Raised), *Describe(Expected));
	}

	FScopedRuntimeErrorRecorder(const FScopedRuntimeErrorRecorder&) = delete;
	FScopedRuntimeErrorRecorder& operator=(const FScopedRuntimeErrorRecorder&) = delete;

private:
	static FString Describe(const TArray<ERuntimeDiagnostic>& Diagnostics)
	{
		return FString::JoinBy(Diagnostics, TEXT(", "), [](const ERuntimeDiagnostic Diagnostic) -> FString {
			return GetRuntimeDiagnosticInfo(Diagnostic).Name;
		});
	}

	TArray<ERuntimeDiagnostic> Expected;
	FDelegateHandle Handle;
	bool bPreviousLogErrors;
};

// Enables the FrankenGC, calls Callback with a FRunningContext then re-disables
// the FrankenGC.
template <typename CallbackFn>
static void WithRunningContextAndFrankenGC(const CallbackFn& Callback)
{
	// Enable Franken GC just for these tests. This mirrors FHeap::Initialize.
	{
		check(!UE::GC::IsFrankenGCEnabled());
		FIOContext IOContext = FIOContext::CreateForManualStackScanning();
		IOContext.AcquireAccessForManualStackScanning();
		UE::GC::EnableFrankenGCMode(true);
	}

	FRunningContext RunningContext{FRunningContextPromise{}};
	Callback(RunningContext);

	// Re-disable FrankenGC and release the context for other tests to run.
	{
		check(UE::GC::IsFrankenGCEnabled());
		UE::GC::EnableFrankenGCMode(false);
		FIOContext IOContext = RunningContext.RelinquishAccessForManualStackScanning();
		IOContext.ReleaseForManualStackScanning();
	}
}

// A reusable barrier: each call of ArriveAndWait returns once every worker has called it the same number of times.
// Waiters block instead of spinning, so on an oversubscribed machine the threads that have not arrived yet get the CPU.
class FWorkerBarrier
{
public:
	explicit FWorkerBarrier(int32 InNumWorkers)
		: NumWorkers(InNumWorkers)
	{
	}

	// Waits without heap access, so that other threads can reach safepoints and GC handshakes.
	// No transaction may be active here. Fails the test process if the other workers do not arrive within 30 s.
	AUTORTFM_DISABLE void ArriveAndWait(FRunningContext Context)
	{
		Context.RelinquishAccess([this](FIOContext) {
			const UE::FMonotonicTimePoint Deadline = UE::FMonotonicTimePoint::Now() + UE::FMonotonicTimeSpan::FromSeconds(30.0);
			UE::TUniqueLock Lock(Mutex);
			const uint32 Round = NumCompletedRounds;
			if (++NumArrived == NumWorkers)
			{
				NumArrived = 0;
				++NumCompletedRounds;
				Condition.NotifyAll();
			}
			while (NumCompletedRounds == Round)
			{
				checkf(UE::FMonotonicTimePoint::Now() < Deadline, TEXT("Timed out with %d of %d workers at the barrier"), NumArrived, NumWorkers);
				Condition.WaitUntil(Mutex, Deadline);
			}
		});
	}

private:
	UE::FMutex Mutex;
	UE::FConditionVariable Condition;
	const int32 NumWorkers;
	int32 NumArrived = 0;
	uint32 NumCompletedRounds = 0;
};

// Start cache access only when all workers have heap access.
// Run automation assertions after joining the workers.
AUTORTFM_DISABLE inline void RunWorkers(FRunningContext Parent, int32 NumWorkers, TFunctionRef<void(FRunningContext, int32)> Work)
{
	Parent.RelinquishAccess([&](FIOContext) {
		FWorkerBarrier StartBarrier(NumWorkers);
		TArray<TUniquePtr<FThread>> Workers;
		for (int32 Index = 0; Index < NumWorkers; ++Index)
		{
			Workers.Add(MakeUnique<FThread>(TEXT("VerseThreadingTest"), [&, Index] {
				FRunningContext::Create([&](FRunningContext Context) {
					StartBarrier.ArriveAndWait(Context);
					// Releasing the context stops its watchdog before the thread exits.
					Work(Context, Index);
				});
			}));
		}
		for (const auto& Worker : Workers)
		{
			Worker->Join();
		}
	});
}

} // namespace Verse
#endif
