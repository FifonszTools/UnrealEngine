// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "HAL/Thread.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "VerseRuntimeTests.h"
#include "VerseVM/VVMInstantiationContext.h"

#include <atomic>

#if WITH_VERSE_VM
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "AutoRTFM.h"
#include "Misc/Optional.h"
#include "TestHelpers.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMGlobalHeapPtr.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMRuntimeError.h"
#endif

// The named namespace keeps using-directives local to this file in unity builds.
namespace VerseVMInstantiationContextTests
{
using namespace Verse;

// Creates a named package to use as an outer and keeps it alive.
TStrongObjectPtr<UPackage> NewOuter(const TCHAR* Name)
{
	return TStrongObjectPtr<UPackage>(CreatePackage(*FString::Printf(TEXT("/Temp/VerseVMInstantiationContext/%s"), Name)));
}

#if WITH_VERSE_VM
// Thread tag for thunk calls and errors: INDEX_NONE on the game thread, or the worker index.
thread_local int32 ThisThreadTag = INDEX_NONE;

// Records the instantiation state seen by a thread. Outer and Flags use the content-scope API.
// Tests use distinct package outers because GetInstantiationOuter substitutes another outer for null.
struct FSeen
{
	const UObject* Outer = nullptr;
	EObjectFlags Flags = RF_NoFlags;
	int32 ThreadTag = INDEX_NONE;
	FInstantiationContext Slot;
};

AUTORTFM_DISABLE FSeen SeeOnThisThread()
{
	return {verse::GetInstantiationOuter(), verse::GetInstantiationFlags(), ThisThreadTag, FInstantiationScope::Get()};
}

// Shared storage for thunk observations; cleared before each test.
UE::FMutex ThunkCallsMutex;
TArray<FSeen> ThunkCalls;

AUTORTFM_DISABLE void RecordThunkCall()
{
	FSeen Seen = SeeOnThisThread();
	UE::TUniqueLock Lock(ThunkCallsMutex);
	ThunkCalls.Add(Seen);
}

AUTORTFM_DISABLE FNativeCallResult RecordThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordThunkCall();
	V_RETURN(VValue());
}

// Records each call and suspends until its argument is concrete. Records another call when resumed.
AUTORTFM_DISABLE FNativeCallResult RecordBlockThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	RecordThunkCall();
	V_REQUIRE_CONCRETE(Arguments[0].Follow());
	V_RETURN(Arguments[0].Follow());
}

AUTORTFM_DISABLE VFunction& NewNativeFunction(FRunningContext Context, uint32 NumParameters, VNativeProcedure::FThunkFn Thunk, const char* Name)
{
	VNativeProcedure& Procedure = VNativeProcedure::New(Context, NumParameters, Thunk, VUniqueString::New(Context, Name));
	return VFunction::New(Context, Procedure, GlobalFalse());
}

AUTORTFM_DISABLE void EmitCallRecord(FRunningContext Context, FEmptyLocationOpEmitter& Emitter)
{
	Emitter.Call(Emitter.AllocateRegister(), Emitter.AllocateConstant(NewNativeFunction(Context, 0, RecordThunk, "Record")),
		TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
}

// Emits a thunk call that suspends on the placeholder in argument 0.
AUTORTFM_DISABLE void EmitCallBlockOnArgument(FRunningContext Context, FEmptyLocationOpEmitter& Emitter)
{
	Emitter.Call(Emitter.AllocateRegister(), Emitter.AllocateConstant(NewNativeFunction(Context, 1, RecordBlockThunk, "RecordBlock")),
		TArray<FValueOperand>{Emitter.Argument(0)}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
}

// Binds argument 0's placeholder, resuming the suspended call before the next opcode.
AUTORTFM_DISABLE void EmitBindArgument(FEmptyLocationOpEmitter& Emitter)
{
	Emitter.Unify(Emitter.Argument(0), Emitter.AllocateConstant(VValue::FromInt32(7)));
}

// Records runtime errors from all threads with their ThisThreadTag.
// Bind on the game thread before starting workers; check results with Test* after joining them.
// Errors are broadcast after rollback, outside closed code.
class FScopedThreadRuntimeErrorRecorder
{
public:
	FScopedThreadRuntimeErrorRecorder()
		: bPreviousLogErrors(FVerseRuntimeErrorDelegates::bLogErrors)
	{
		FVerseRuntimeErrorDelegates::bLogErrors = false;
		Handle = FVerseRuntimeErrorDelegates::OnVerseRuntimeError.AddLambda(
			[this](ERuntimeDiagnostic Diagnostic, const FText&, const FString&) {
				UE::TUniqueLock Lock(Mutex);
				Raised.Add({ThisThreadTag, Diagnostic});
			});
	}

	~FScopedThreadRuntimeErrorRecorder()
	{
		FVerseRuntimeErrorDelegates::OnVerseRuntimeError.Remove(Handle);
		FVerseRuntimeErrorDelegates::bLogErrors = bPreviousLogErrors;
	}

	FScopedThreadRuntimeErrorRecorder(const FScopedThreadRuntimeErrorRecorder&) = delete;
	FScopedThreadRuntimeErrorRecorder& operator=(const FScopedThreadRuntimeErrorRecorder&) = delete;

	// Returns diagnostic names for this thread tag in the order they were raised.
	FString DescribeRaisedOn(int32 ThreadTag)
	{
		UE::TUniqueLock Lock(Mutex);
		TArray<FString> Names;
		for (const TPair<int32, ERuntimeDiagnostic>& Entry : Raised)
		{
			if (Entry.Key == ThreadTag)
			{
				Names.Add(GetRuntimeDiagnosticInfo(Entry.Value).Name);
			}
		}
		return FString::Join(Names, TEXT(", "));
	}

private:
	UE::FMutex Mutex;
	TArray<TPair<int32, ERuntimeDiagnostic>> Raised;
	FDelegateHandle Handle;
	bool bPreviousLogErrors;
};

struct FTransactOutcome
{
	AutoRTFM::ETransactionResult Result = AutoRTFM::ETransactionResult::Committed;
	FInstantiationContext Inside;
	FInstantiationContext After;
};

// Opens a scope in a transaction that commits or aborts. Abort occurs while the scope is active.
FTransactOutcome TransactWithScope(const FInstantiationContext& NewContext, bool bAbort)
{
	FTransactOutcome Outcome;
	Outcome.Result = AutoRTFM::Transact([&] {
		FInstantiationScope Scope(NewContext);
		AutoRTFM::Open([&] {
			Outcome.Inside = FInstantiationScope::Get();
		});
		if (bAbort)
		{
			AutoRTFM::AbortTransaction();
		}
	});
	Outcome.After = FInstantiationScope::Get();
	return Outcome;
}
#endif
} // namespace VerseVMInstantiationContextTests

BEGIN_DEFINE_SPEC(FVerseVMInstantiationContextTestFixture, "VerseVMInstantiationContext",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	void TestSlot(const FString& What, const Verse::FInstantiationContext& Actual, const Verse::FInstantiationContext& Expected);
#if WITH_VERSE_VM
	void TestSeen(const FString& What, const VerseVMInstantiationContextTests::FSeen& Seen, const UObject* Outer, EObjectFlags Flags);
#endif
END_DEFINE_SPEC(FVerseVMInstantiationContextTestFixture)

void FVerseVMInstantiationContextTestFixture::TestSlot(
	const FString& What, const Verse::FInstantiationContext& Actual, const Verse::FInstantiationContext& Expected)
{
	TestEqual(What + TEXT(": outer"), GetPathNameSafe(Actual.Outer), GetPathNameSafe(Expected.Outer));
	TestEqual(What + TEXT(": flags"), static_cast<int32>(Actual.Flags), static_cast<int32>(Expected.Flags));
	TestEqual(What + TEXT(": bCallInitInstanceFunctions"), Actual.bCallInitInstanceFunctions, Expected.bCallInitInstanceFunctions);
	TestEqual(What + TEXT(": bModuleTopLevel"), Actual.bModuleTopLevel, Expected.bModuleTopLevel);
}

#if WITH_VERSE_VM
void FVerseVMInstantiationContextTestFixture::TestSeen(
	const FString& What, const VerseVMInstantiationContextTests::FSeen& Seen, const UObject* Outer, EObjectFlags Flags)
{
	TestEqual(What + TEXT(": outer"), GetPathNameSafe(Seen.Outer), GetPathNameSafe(Outer));
	TestEqual(What + TEXT(": flags"), static_cast<int32>(Seen.Flags), static_cast<int32>(Flags));
}
#endif

void FVerseVMInstantiationContextTestFixture::Define()
{
	using namespace Verse;
	using namespace VerseVMInstantiationContextTests;

	BeforeEach([] {
#if WITH_VERSE_VM
		VerseRuntimeTestsCpp::EnterFrankenGCContext();
		VerseRuntimeTestsCpp::ExitVMContext();
		UE::TUniqueLock Lock(ThunkCallsMutex);
		ThunkCalls.Reset();
#endif
	});
	AfterEach([this] {
		TestSlot(TEXT("The game thread's slot is left at its default"), FInstantiationScope::Get(), FInstantiationContext());
#if WITH_VERSE_VM
		VerseRuntimeTestsCpp::EnterVMContext();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		VerseRuntimeTestsCpp::ResetGlobalProgramAndExitFrankenGCContext();
#endif
	});

	It("Nested scopes each restore the context they replaced", [this] {
		const TStrongObjectPtr<UPackage> Outers[] = {NewOuter(TEXT("Nest0")), NewOuter(TEXT("Nest1")), NewOuter(TEXT("Nest2"))};
		const FInstantiationContext Contexts[] = {
			{.Outer = Outers[0].Get(), .Flags = RF_Public},
			{.Outer = Outers[1].Get(), .Flags = RF_Transactional, .bCallInitInstanceFunctions = false},
			{.Outer = Outers[2].Get(), .Flags = RF_DefaultSubObject, .bModuleTopLevel = true},
		};
		{
			FInstantiationScope Scope0(Contexts[0]);
			TestSlot(TEXT("The outer scope applies"), FInstantiationScope::Get(), Contexts[0]);
			{
				FInstantiationScope Scope1(Contexts[1]);
				TestSlot(TEXT("The middle scope applies"), FInstantiationScope::Get(), Contexts[1]);
				{
					FInstantiationScope Scope2(Contexts[2]);
					TestSlot(TEXT("The inner scope applies"), FInstantiationScope::Get(), Contexts[2]);
				}
				TestSlot(TEXT("The middle scope applies again after the inner one"), FInstantiationScope::Get(), Contexts[1]);
			}
			TestSlot(TEXT("The outer scope applies again after the middle one"), FInstantiationScope::Get(), Contexts[0]);
		}
		TestSlot(TEXT("The default applies after the outer scope"), FInstantiationScope::Get(), FInstantiationContext());
	});

#if WITH_VERSE_BPVM
	It("BPVM has one slot, shared by every thread", [this] {
		const TStrongObjectPtr<UPackage> GameThreadOuter = NewOuter(TEXT("GameThread"));
		const TStrongObjectPtr<UPackage> WorkerOuter = NewOuter(TEXT("Worker"));
		const FInstantiationContext GameThreadContext{.Outer = GameThreadOuter.Get(), .Flags = RF_Public};
		const FInstantiationContext WorkerContext{.Outer = WorkerOuter.Get(), .Flags = RF_Transactional, .bModuleTopLevel = true};
		FInstantiationContext WorkerSees;
		FInstantiationContext GameThreadSees;
		{
			FInstantiationScope GameThreadScope(GameThreadContext);
			FThread(TEXT("VerseInstantiationContextTest"), [&] {
				WorkerSees = FInstantiationScope::Get();
			}).Join();
		}
		std::atomic<bool> bWorkerInScope = false;
		std::atomic<bool> bGameThreadChecked = false;
		FThread Worker(TEXT("VerseInstantiationContextTest"), [&] {
			FInstantiationScope WorkerScope(WorkerContext);
			bWorkerInScope = true;
			VerseRuntimeTestsCpp::SpinUntil([&] { return bGameThreadChecked.load(); }, TEXT("the game thread to check the slot"));
		});
		VerseRuntimeTestsCpp::SpinUntil([&] { return bWorkerInScope.load(); }, TEXT("the worker to open its scope"));
		GameThreadSees = FInstantiationScope::Get();
		bGameThreadChecked = true;
		Worker.Join();
		TestSlot(TEXT("A worker sees the game thread's scope"), WorkerSees, GameThreadContext);
		TestSlot(TEXT("The game thread sees a worker's scope"), GameThreadSees, WorkerContext);
	});
#endif

#if WITH_VERSE_VM
	It("A scope on the game thread and a scope on a worker are invisible to each other", [this] {
		const TStrongObjectPtr<UPackage> GameThreadOuter = NewOuter(TEXT("GameThread"));
		const TStrongObjectPtr<UPackage> WorkerOuter = NewOuter(TEXT("Worker"));
		FSeen WorkerBeforeScope;
		FSeen WorkerInScope;
		FSeen GameThreadWhileWorkerInScope;
		std::atomic<bool> bWorkerInScope = false;
		std::atomic<bool> bGameThreadChecked = false;
		{
			// Nest the worker's scope inside the game thread's so a shared slot would also return to its default.
			FInstantiationScope GameThreadScope(FInstantiationContext{.Outer = GameThreadOuter.Get(), .Flags = RF_Public});
			FThread Worker(TEXT("VerseInstantiationContextTest"), [&] {
				FIOContext::Create([&](FIOContext) {
					WorkerBeforeScope = SeeOnThisThread();
					FInstantiationScope WorkerScope(FInstantiationContext{.Outer = WorkerOuter.Get(), .Flags = RF_Transactional});
					WorkerInScope = SeeOnThisThread();
					bWorkerInScope = true;
					VerseRuntimeTestsCpp::SpinUntil([&] { return bGameThreadChecked.load(); }, TEXT("the game thread to check its scope"));
				});
			});
			VerseRuntimeTestsCpp::SpinUntil([&] { return bWorkerInScope.load(); }, TEXT("the worker to open its scope"));
			GameThreadWhileWorkerInScope = SeeOnThisThread();
			bGameThreadChecked = true;
			Worker.Join();
		}
		TestSeen(TEXT("The worker does not see the game thread's scope"), WorkerBeforeScope, GetTransientPackage(), RF_NoFlags);
		TestSeen(TEXT("The worker sees its own scope"), WorkerInScope, WorkerOuter.Get(), RF_Transactional);
		TestSeen(TEXT("The game thread does not see the worker's scope"), GameThreadWhileWorkerInScope, GameThreadOuter.Get(), RF_Public);
	});

	It("Concurrent workers each run under their own scope", [this] {
		// Disable retries so each worker records one thunk call.
		VerseRuntimeTestsCpp::FScopedRetryMode Retry(AutoRTFM::ForTheRuntime::NoRetry);
		const TStrongObjectPtr<UPackage> Outers[] = {NewOuter(TEXT("Worker0")), NewOuter(TEXT("Worker1"))};
		const FInstantiationContext Contexts[] = {
			{.Outer = Outers[0].Get(), .Flags = RF_Public, .bModuleTopLevel = true},
			{.Outer = Outers[1].Get(), .Flags = RF_Transactional},
		};
		TGlobalHeapPtr<VFunction> Function;
		bool bReturned[] = {false, false};
		FScopedThreadRuntimeErrorRecorder Errors;
		FRunningContext::Create([&](FRunningContext Context) {
			// Record the context, then allocate a variable to check that module scope rejects it.
			FEmptyLocationOpEmitter Emitter(Context, 0, 0);
			EmitCallRecord(Context, Emitter);
			Emitter.NewRef(Emitter.AllocateRegister(), FValueOperand{});
			Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
			Function.Set(Context, &MakeFunction(Context, Emitter));

			// Run both workers with both scopes active. Nest worker 1's scope inside worker 0's
			// so a shared slot would also return to its default.
			FWorkerBarrier Barrier(2);
			RunWorkers(Context, 2, [&](FRunningContext Worker, int32 Index) {
				ThisThreadTag = Index;
				TOptional<FInstantiationScope> Scope;
				if (Index == 0)
				{
					Scope.Emplace(Contexts[Index]);
				}
				Barrier.ArriveAndWait(Worker);
				if (Index == 1)
				{
					Scope.Emplace(Contexts[Index]);
				}
				Barrier.ArriveAndWait(Worker);
				bReturned[Index] = TransactThenInvoke(Worker, *Function, VFunction::Args{}).IsReturn();
				Barrier.ArriveAndWait(Worker);
				if (Index == 1)
				{
					Scope.Reset();
				}
				Barrier.ArriveAndWait(Worker);
			});
		});

		TestEqual(TEXT("The thunk is called once per worker"), ThunkCalls.Num(), 2);
		for (int32 Index = 0; Index < 2; ++Index)
		{
			const FSeen* Call = ThunkCalls.FindByPredicate([Index](const FSeen& Seen) { return Seen.ThreadTag == Index; });
			if (TestNotNull(*FString::Printf(TEXT("Worker %d calls the thunk"), Index), Call))
			{
				TestSeen(FString::Printf(TEXT("Worker %d's call sees its own scope"), Index), *Call, Outers[Index].Get(), Contexts[Index].Flags);
				TestSlot(FString::Printf(TEXT("Worker %d's call sees its whole scope"), Index), Call->Slot, Contexts[Index]);
			}
		}
		TestEqual(TEXT("Worker 0 raises one error, at module top level"), Errors.DescribeRaisedOn(0),
			FString(GetRuntimeDiagnosticInfo(ERuntimeDiagnostic::ErrRuntime_UnimplementedGlobalVariable).Name));
		TestEqual(TEXT("Worker 1 raises no error"), Errors.DescribeRaisedOn(1), FString());
		TestFalse(TEXT("Worker 0's invocation fails"), bReturned[0]);
		TestTrue(TEXT("Worker 1's invocation returns"), bReturned[1]);
	});

	// Keep suspension and resume in one invocation; a suspended effect token cannot cross top-level entries.
	// BeginModule/EndModule change the active scope while bytecode runs.
	// Open the module scope before suspending, while the effect token is concrete.
	It("A call suspended under one scope and resumed under another sees the scope it was suspended under", [this] {
		VerseRuntimeTestsCpp::FScopedRetryMode Retry(AutoRTFM::ForTheRuntime::NoRetry);
		const TStrongObjectPtr<UPackage> ResumerOuter = NewOuter(TEXT("Resumer"));
		const FInstantiationContext Resumer{.Outer = ResumerOuter.Get(), .Flags = RF_Transactional, .bCallInitInstanceFunctions = false};
		bool bReturned = false;
		FInstantiationContext AfterInvoke;
		FRunningContext::Create([&](FRunningContext Context) {
			VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, "VerseRuntimeTests/InstantiationContextResume"),
				VUniqueString::New(Context, "/VerseRuntimeTests"), 0);
			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex Module = Emitter.AllocateRegister();
			Emitter.BeginModule(Context, Module, Emitter.AllocateConstant(Package), VUniqueString::New(Context, "InstantiationContextModule"));
			EmitCallBlockOnArgument(Context, Emitter);
			Emitter.EndModule(Module);
			EmitBindArgument(Emitter);
			EmitCallRecord(Context, Emitter);
			Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
			VFunction& Function = MakeFunction(Context, Emitter);

			FInstantiationScope ResumerScope(Resumer);
			bReturned = TransactThenInvoke(Context, Function, VFunction::Args{VValue::Placeholder(VPlaceholder::New(Context, 0))}).IsReturn();
			AfterInvoke = FInstantiationScope::Get();
		});

		TestTrue(TEXT("The invocation returns"), bReturned);
		if (TestEqual(TEXT("The block thunk is called to block and on resume, then the record thunk once"), ThunkCalls.Num(), 3))
		{
			UObject* ModuleOuter = ThunkCalls[0].Slot.Outer;
			if (TestNotNull(TEXT("The blocking call sees an outer"), ModuleOuter))
			{
				TestTrue(TEXT("The blocking call's outer is the module's default object"),
					ModuleOuter->HasAnyFlags(RF_ClassDefaultObject) && ModuleOuter->GetClass()->GetName() == TEXT("InstantiationContextModule"));
			}
			TestSlot(TEXT("The blocking call sees the module's scope"), ThunkCalls[0].Slot,
				{.Outer = ModuleOuter, .Flags = RF_Public, .bModuleTopLevel = true});
			TestSlot(TEXT("The resumed call sees the outer and flags captured under the module's scope"), ThunkCalls[1].Slot,
				{.Outer = ModuleOuter, .Flags = RF_Public});
			TestSlot(TEXT("The call after the resume sees the resumer's scope again"), ThunkCalls[2].Slot, Resumer);
		}
		TestSlot(TEXT("The resumer's scope applies after the invocation"), AfterInvoke, Resumer);
	});

	// Suspensions capture only Outer and Flags. Resume resets bCallInitInstanceFunctions and bModuleTopLevel to their defaults.
	It("A resumed call sees the captured outer and flags, with both bools reset to their defaults", [this] {
		VerseRuntimeTestsCpp::FScopedRetryMode Retry(AutoRTFM::ForTheRuntime::NoRetry);
		const TStrongObjectPtr<UPackage> Outer = NewOuter(TEXT("Captured"));
		const FInstantiationContext Captured{
			.Outer = Outer.Get(), .Flags = RF_Transactional, .bCallInitInstanceFunctions = false, .bModuleTopLevel = true};
		bool bReturned = false;
		FInstantiationContext AfterInvoke;
		FRunningContext::Create([&](FRunningContext Context) {
			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			EmitCallBlockOnArgument(Context, Emitter);
			EmitBindArgument(Emitter);
			Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
			VFunction& Function = MakeFunction(Context, Emitter);

			FInstantiationScope Scope(Captured);
			bReturned = TransactThenInvoke(Context, Function, VFunction::Args{VValue::Placeholder(VPlaceholder::New(Context, 0))}).IsReturn();
			AfterInvoke = FInstantiationScope::Get();
		});

		TestTrue(TEXT("The invocation returns"), bReturned);
		if (TestEqual(TEXT("The block thunk is called to block and on resume"), ThunkCalls.Num(), 2))
		{
			TestSlot(TEXT("The blocking call sees the whole scope"), ThunkCalls[0].Slot, Captured);
			TestSlot(TEXT("The resumed call sees the outer and flags, with both bools at their defaults"), ThunkCalls[1].Slot,
				{.Outer = Outer.Get(), .Flags = RF_Transactional});
		}
		TestSlot(TEXT("The scope applies whole again after the invocation"), AfterInvoke, Captured);
	});

	It("A thread keeps its scope whether or not it holds a Verse context", [this] {
		const TStrongObjectPtr<UPackage> Outers[] = {NewOuter(TEXT("GameThread")), NewOuter(TEXT("Worker"))};
		const FInstantiationContext GameThreadContext{.Outer = Outers[0].Get(), .Flags = RF_Public, .bModuleTopLevel = true};
		const FInstantiationContext WorkerContext{.Outer = Outers[1].Get(), .Flags = RF_DefaultSubObject};
		FSeen BeforeScope;
		FInstantiationContext InScope;
		FInstantiationContext DuringClaim;
		FInstantiationContext AfterRelease;
		FInstantiationContext AtEnd;
		FInstantiationContext GameThreadAfterWorker;
		{
			FInstantiationScope GameThreadScope(GameThreadContext);
			FThread Worker(TEXT("VerseInstantiationContextTest"), [&] {
				BeforeScope = SeeOnThisThread();
				{
					FInstantiationScope WorkerScope(WorkerContext);
					InScope = FInstantiationScope::Get();
					FIOContext::Create([&](FIOContext) {
						DuringClaim = FInstantiationScope::Get();
					});
					AfterRelease = FInstantiationScope::Get();
				}
				AtEnd = FInstantiationScope::Get();
			});
			Worker.Join();
			GameThreadAfterWorker = FInstantiationScope::Get();
		}
		TestSlot(TEXT("A new thread reads the default"), BeforeScope.Slot, FInstantiationContext());
		TestSeen(TEXT("A new thread's content-scope API reads the default"), BeforeScope, GetTransientPackage(), RF_NoFlags);
		TestSlot(TEXT("A thread without a Verse context can open a scope"), InScope, WorkerContext);
		TestSlot(TEXT("Claiming a Verse context keeps the thread's scope"), DuringClaim, WorkerContext);
		TestSlot(TEXT("Releasing the Verse context keeps the thread's scope"), AfterRelease, WorkerContext);
		TestSlot(TEXT("Closing the scope restores the default"), AtEnd, FInstantiationContext());
		TestSlot(TEXT("The worker never touches the game thread's scope"), GameThreadAfterWorker, GameThreadContext);
	});

	for (const bool bRetry : {false, true})
	{
		for (const bool bAbort : {false, true})
		{
			It(FString::Printf(TEXT("A scope opened in a transaction that %s leaves the slot as it was%s"), bAbort ? TEXT("aborts") : TEXT("commits"),
				   bRetry ? TEXT(" (retrying transactions)") : TEXT("")),
				[this, bAbort, bRetry] {
					if (bAbort && !AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
					{
						return;
					}
					VerseRuntimeTestsCpp::FScopedRetryMode Retry(bRetry ? AutoRTFM::ForTheRuntime::RetryNestedToo : AutoRTFM::ForTheRuntime::NoRetry);
					const TStrongObjectPtr<UPackage> Outers[] = {NewOuter(TEXT("BeforeTransaction")), NewOuter(TEXT("InTransaction"))};
					const FInstantiationContext Before{.Outer = Outers[0].Get(), .Flags = RF_Public, .bModuleTopLevel = true};
					const FInstantiationContext Inside{.Outer = Outers[1].Get(), .Flags = RF_Transactional, .bCallInitInstanceFunctions = false};
					FTransactOutcome Outcome;
					FRunningContext::Create([&](FRunningContext Context) {
						FInstantiationScope BeforeScope(Before);
						Outcome = TransactWithScope(Inside, bAbort);
					});
					TestTrue(TEXT("The transaction ends as requested"),
						Outcome.Result == (bAbort ? AutoRTFM::ETransactionResult::AbortedByRequest : AutoRTFM::ETransactionResult::Committed));
					TestSlot(TEXT("The scope applies inside the transaction"), Outcome.Inside, Inside);
					TestSlot(TEXT("The slot is as it was after the transaction"), Outcome.After, Before);
				});
		}
	}

	// Tests rollback when open and closed scopes write the same slot.
	// An abort restores the value logged before the first closed write. Open writes rely on their scope's destructor.
	// If the open scope ends before the abort, the original value is restored.
	// If it outlives the abort, its destructor restores the aborted closed scope's value until an enclosing scope ends.
	// Disable AutoRTFMSan for the open writes: it treats this combination as a fatal error.
	Describe("Open scopes inside a closed scope in a transaction that aborts", [this] {
		struct FMixedContexts
		{
			TStrongObjectPtr<UPackage> Outers[3] = {NewOuter(TEXT("MixedBefore")), NewOuter(TEXT("MixedClosed")), NewOuter(TEXT("MixedOpen"))};
			FInstantiationContext Before{.Outer = Outers[0].Get(), .Flags = RF_Public};
			FInstantiationContext Closed{.Outer = Outers[1].Get(), .Flags = RF_Transactional, .bModuleTopLevel = true};
			FInstantiationContext Open{.Outer = Outers[2].Get(), .Flags = RF_DefaultSubObject, .bCallInitInstanceFunctions = false};
		};

		It("An open scope that closes inside the transaction leaves the slot as it was before the transaction", [this] {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			VerseRuntimeTestsCpp::FScopedRetryMode Retry(AutoRTFM::ForTheRuntime::NoRetry);
			const FMixedContexts Contexts;
			AutoRTFM::ETransactionResult Result = AutoRTFM::ETransactionResult::Committed;
			FInstantiationContext InOpenScope;
			FInstantiationContext AfterOpenScope;
			FInstantiationContext AfterAbort;
			FRunningContext::Create([&](FRunningContext Context) {
				FInstantiationScope BeforeScope(Contexts.Before);
				Result = AutoRTFM::Transact([&] {
					FInstantiationScope ClosedScope(Contexts.Closed);
					AutoRTFM::Open([&] {
						AUTORTFM_SANITIZER_DISABLE_SCOPE();
						{
							FInstantiationScope OpenScope(Contexts.Open);
							InOpenScope = FInstantiationScope::Get();
						}
						AfterOpenScope = FInstantiationScope::Get();
					});
					AutoRTFM::AbortTransaction();
				});
				AfterAbort = FInstantiationScope::Get();
			});
			TestTrue(TEXT("The transaction aborts"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
			TestSlot(TEXT("The open scope applies"), InOpenScope, Contexts.Open);
			TestSlot(TEXT("The open scope restores the closed one"), AfterOpenScope, Contexts.Closed);
			TestSlot(TEXT("The abort restores the slot from before the transaction"), AfterAbort, Contexts.Before);
		});

		It("An open scope still open at the abort loses its value, then restores the aborted closed scope's", [this] {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			VerseRuntimeTestsCpp::FScopedRetryMode Retry(AutoRTFM::ForTheRuntime::NoRetry);
			const FMixedContexts Contexts;
			AutoRTFM::ETransactionResult Result = AutoRTFM::ETransactionResult::Committed;
			FInstantiationContext InOpenScope;
			FInstantiationContext AfterAbort;
			FInstantiationContext AfterOpenScopeCloses;
			FRunningContext::Create([&](FRunningContext Context) {
				// The outer scope restores the default after the test.
				FInstantiationScope BeforeScope(Contexts.Before);
				TOptional<FInstantiationScope> OpenScope;
				Result = AutoRTFM::Transact([&] {
					FInstantiationScope ClosedScope(Contexts.Closed);
					AutoRTFM::Open([&] {
						AUTORTFM_SANITIZER_DISABLE_SCOPE();
						OpenScope.Emplace(Contexts.Open);
						InOpenScope = FInstantiationScope::Get();
					});
					AutoRTFM::AbortTransaction();
				});
				AfterAbort = FInstantiationScope::Get();
				OpenScope.Reset();
				AfterOpenScopeCloses = FInstantiationScope::Get();
			});
			TestTrue(TEXT("The transaction aborts"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
			TestSlot(TEXT("The open scope applies"), InOpenScope, Contexts.Open);
			TestSlot(TEXT("The abort writes back the value the closed scope logged, though the open scope is still open"), AfterAbort,
				Contexts.Before);
			TestSlot(TEXT("The open scope then restores the aborted closed scope's context"), AfterOpenScopeCloses, Contexts.Closed);
		});
	});
#endif
}
