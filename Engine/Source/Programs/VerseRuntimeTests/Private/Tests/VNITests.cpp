// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VNITests.h"
#include "Misc/Paths.h"
#include "Serialization/Formatters/BinaryArchiveFormatter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TestHelpers.h"
#include "ULangUEUtils.h"
#include "VNITestHelper.h"
#include "VerseContentScope.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMMarkStackVisitorInline.h"
#include "VerseVM/Inline/VVMNativeStructInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMProgram.h"
#include "VerseVM/VVMRational.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMStructuredArchiveVisitor.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMValue.h"
#include "uLang/Common/Common.h"

// VNI specific includes
#include "VerseRuntimeTests.BasicVNI.gen.h"
#include "VerseRuntimeTests.BasicVNI.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_imported_struct.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_aro_struct.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_box_class.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_class.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_implementation.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_interface.gen.ipp"
#include "VerseRuntimeTests.BasicVNI.my_native_struct.gen.ipp"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#include "VerseInteropMacros.h"

//-------------------------------------------------------------------------------------------------
// VNI implementations
//-------------------------------------------------------------------------------------------------

namespace verse
{
uint32 FNativeStructBase::ConstructCount = 0;
std::atomic_uint FNativeStructBase::DestructCount = 0;
} // namespace verse

namespace
{
// Serializes references as raw pointers, to round-trip a single cell within the process.
template <typename TArchive>
struct TPointerArchive : TArchive
{
	using TArchive::TArchive;
	using TArchive::operator<<;
	virtual FArchive& operator<<(Verse::VCell*& Value) override { return SerializePointer(Value); }
	virtual FArchive& operator<<(UObject*& Value) override { return SerializePointer(Value); }

	template <typename T>
	FArchive& SerializePointer(T*& Value)
	{
		uint64 Bits = reinterpret_cast<uint64>(Value);
		*this << Bits;
		Value = reinterpret_cast<T*>(Bits);
		return *this;
	}
};
} // namespace

namespace verse
{
namespace BasicVNI
{

FORCENOINLINE bool Negate(bool X)
{
	return !X;
}

FORCENOINLINE bool Nand(bool X, bool Y)
{
	return !(X && Y);
}

FORCENOINLINE int64 Add42(int64 X)
{
	return X + 42;
}

FORCENOINLINE int64 Sum(int64 X, int64 Y)
{
	return X + Y;
}

FORCENOINLINE double Add42(double X)
{
	return X + 42.0;
}

FORCENOINLINE double Sum(double X, double Y)
{
	return X + Y;
}

FORCENOINLINE string SayHello(const string& S)
{
	return string::Printf("Hello %s", *S);
}

FORCENOINLINE string Concat(const string& S, const string& T)
{
	return string::Printf("%s%s", *S, *T);
}

FORCENOINLINE int64 ArraySum(const TArray<int64>& A)
{
	int64 Sum = 0;
	for (const int64 Element : A)
	{
		Sum += Element;
	}
	return Sum;
}

FORCENOINLINE int64 NestedArraySum(const TArray<TArray<int64>>& A)
{
	int64 Sum = 0;
	for (const TArray<int64>& Element : A)
	{
		for (const int64 InnerElement : Element)
		{
			Sum += InnerElement;
		}
	}
	return Sum;
}

FORCENOINLINE TArray<int64> ArrayConcat(const TArray<int64>& A, const TArray<int64>& B)
{
	TArray<int64> Result;
	Result.Reserve(A.Num() + B.Num());
	Result.Append(A);
	Result.Append(B);
	return Result;
}

FORCENOINLINE TArray<int64> FlattenMapToArray(const TMap<int64, int64>& M)
{
	TArray<int64> Result;
	Result.Reserve(2 * M.Num());
	for (const TPair<int64, int64>& Pair : M)
	{
		Result.Add(Pair.Key);
		Result.Add(Pair.Value);
	}
	return Result;
}

FORCENOINLINE TMap<int64, int64> MakeMapFromArrays(const TArray<int64>& Keys, const TArray<int64>& Values)
{
	check(Keys.Num() == Values.Num());

	TMap<int64, int64> Result;
	Result.Reserve(Keys.Num());
	for (int32 Index = 0; Index < Keys.Num(); ++Index)
	{
		Result.Add(Keys[Index], Values[Index]);
	}
	return Result;
}

FORCENOINLINE FVerseResult SyncSum(TVerseCall<int64> Call, int64 X, int64 Y)
{
	return Call.Return(FExecutionContext::GetActiveContext(), X + Y);
}

struct FWaitingAdd
{
	TVerseCall<int64> Call;
	int64 X;
	int64 Y;

	template <typename TVisitor>
	friend void Visit(TVisitor& Visitor, FWaitingAdd& Value)
	{
		Visitor.Visit(Value.Call, TEXT("Call"));
	}
};

#if WITH_VERSE_VM
struct AUTORTFM_DISABLE FWaitingAddArray : public Verse::FGlobalHeapRoot
{
	void AddTask(FWaitingAdd&& Task)
	{
		UE::TUniqueLock Lock(Mutex);
		Tasks.Add(MoveTemp(Task));
	}

	TArray<FWaitingAdd> TakeTasks()
	{
		UE::TUniqueLock Lock(Mutex);
		return MoveTemp(Tasks);
	}

	void Visit(Verse::FMarkStackVisitor& Visitor) override { VisitImpl(Visitor); }
	void Visit(Verse::FAbstractVisitor& Visitor) override { VisitImpl(Visitor); }

	template <typename TVisitor>
	void VisitImpl(TVisitor& Visitor)
	{
		UE::TUniqueLock Lock(Mutex);
		Visitor.Visit(Tasks, TEXT("Tasks"));
	}

private:
	UE::FMutex Mutex;
	TArray<FWaitingAdd> Tasks;
};

Verse::TLazyInitialized<FWaitingAddArray> GWaitingAdds;

struct AUTORTFM_DISABLE FNativeStructArray : public Verse::FGlobalHeapRoot
{
	void AddNativeStruct(Verse::FAccessContext Context, Verse::VNativeStruct* NativeStruct)
	{
		UE::TUniqueLock Lock(Mutex);
		NativeStructs.Add(Verse::TWriteBarrier<Verse::VNativeStruct>(Context, NativeStruct));
	}

	void Reset()
	{
		UE::TUniqueLock Lock(Mutex);
		NativeStructs.Reset();
	}

	void Visit(Verse::FMarkStackVisitor& Visitor) override { VisitImpl(Visitor); }
	void Visit(Verse::FAbstractVisitor& Visitor) override { VisitImpl(Visitor); }

	template <typename TVisitor>
	void VisitImpl(TVisitor& Visitor)
	{
		UE::TUniqueLock Lock(Mutex);
		Visitor.Visit(NativeStructs, TEXT("NativeStructs"));
	}

private:
	UE::FMutex Mutex;
	TArray<Verse::TWriteBarrier<Verse::VNativeStruct>> NativeStructs;
};
#endif

FORCENOINLINE FVerseResult AsyncSum(TVerseCall<int64> Call, int64 X, int64 Y)
{
#if WITH_VERSE_VM
	UE_AUTORTFM_OPEN
	{
		GWaitingAdds->AddTask({Call, X, Y});
	};
#endif
	return Call.Suspend(FExecutionContext::GetActiveContext());
}

FORCENOINLINE void ResumeSum()
{
#if WITH_VERSE_VM
	UE_AUTORTFM_OPEN
	{
		FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

		TArray<FWaitingAdd> ResumedAdds = GWaitingAdds->TakeTasks();
		for (FWaitingAdd& WaitingAdd : ResumedAdds)
		{
			WaitingAdd.Call.Return(ExecContext, WaitingAdd.X + WaitingAdd.Y);
		}
	};
#endif
}

FORCENOINLINE FVerseResult SuspendWithDeferTransact(TVerseCall<void> Call)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();
	Call.Defer(ExecContext, [] { AutoRTFM::Transact([] {}); });
	return Call.Suspend(ExecContext);
}

FORCENOINLINE TNonNullPtr<verse::my_native_class> ModifyNativeClass(TNonNullPtr<verse::my_native_class> C)
{
	C->MyNativeVar = 1138;
	return C;
}

FORCENOINLINE TInterfaceInstance<verse::my_native_interface> GimmeBackMyInterface(TInterfaceInstance<verse::my_native_interface> I)
{
	return I;
}

FORCENOINLINE void MakeNativeStruct(int64 X, verse::my_native_struct& S)
{
	S = verse::my_native_struct{X + 4711};
}

FORCENOINLINE void MaybeMakeNativeStruct(int64 X, TOptional<verse::my_native_struct>& MaybeS)
{
	if (X != 0)
	{
		MaybeS = verse::my_native_struct{X + 4711};
	}
}

FORCENOINLINE int64 GetIntFromNativeStruct(const verse::my_native_struct& T)
{
	return T.MyCppInt;
}

FORCENOINLINE void MaybeMakeImportedStruct(int64 X, TOptional<verse::my_imported_struct>& MaybeS)
{
	if (X != 0)
	{
		MaybeS = verse::my_imported_struct{X + 4711};
	}
}

FORCENOINLINE int64 GetIntFromImportedStruct(const verse::my_imported_struct& T)
{
	return T.MyCppInt;
}

FORCENOINLINE tuple<double, int64> TupleTimes42(const tuple<int64, double>& T)
{
	return {T.Get<1>() * 42.0, T.Get<0>() * 42};
}

FORCENOINLINE int64 InvokeInt(TVerseFunction<int64(int64)> F, int64 Arg)
{
	TIfNoRuntimeError<int64> Result = F(FExecutionContext::GetActiveContext(), Arg);
	return Result.Get(0);
}

FORCENOINLINE bool InvokeDecides(TVerseFunction<void(FDecidesContext, int64)> F, int64 Arg)
{
	return FDecidesContext::Transact([&](FDecidesContext Context) {
		TIfNoRuntimeError<TOptional<EVerseTrue>> Result = F(FExecutionContext::GetActiveContext(), Context, Arg);
		return Result ? *Result : TOptional<EVerseTrue>{};
	}).IsSet();
}

FORCENOINLINE bool InvokeDecidesSimple(TVerseFunction<void(FDecidesContext, int64)> F, int64 Arg)
{
	TIfNoRuntimeError<TOptional<EVerseTrue>> Result = F.TransactThenInvoke(FExecutionContext::GetActiveContext(), Arg);
	return Result && Result->IsSet();
}

FORCENOINLINE TVerseFunction<int64(int64)> GimmeBackMyFunction(TVerseFunction<int64(int64)> MyFunction)
{
	return MyFunction;
}

} // namespace BasicVNI
} // namespace verse

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
//-------------------------------------------------------------------------------------------------
// FVerseVMVNITestFixture
//-------------------------------------------------------------------------------------------------

BEGIN_DEFINE_SPEC(FVerseVMVNITestFixture,
	"VerseVMVNI",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMVNITestFixture)

void FVerseVMVNITestFixture::Define()
{
	using namespace Verse;

	static constexpr int32 LoopCount = 5;

	//=== Tests with hard-coded native functions ===

	// A thunk that takes a single integer argument, adds 42 to it and returns the result
	const VNativeProcedure::FThunkFn Add42Thunk = [](FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments) -> FNativeCallResult {
		// Marshal the arguments
		V_DIE_UNLESS(Arguments.Num() == 1);
		V_REQUIRE_CONCRETE(Arguments[0]);
		VInt IntArgument(Arguments[0]);
		if (!IntArgument.IsInt64())
		{
			Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_NativeInternal, FText::FromString("Integer argument passed to function Add42Thunk is out of int64 range."));
			return {FOpResult::Error};
		}
		int64 NativeArgument = IntArgument.AsInt64();

		// Perform actual computation
		int64 NativeResult = NativeArgument + 42;

		// Marshal result
		VInt IntResult(Context, NativeResult);
		V_RETURN(IntResult);
	};

	// A thunk that fails if the argument is equal to 1
	const VNativeProcedure::FThunkFn FailOneThunk = [](FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments) -> FNativeCallResult {
		// Marshal the arguments
		V_DIE_UNLESS(Arguments.Num() == 1);
		V_REQUIRE_CONCRETE(Arguments[0]);
		VInt IntArgument(Arguments[0]);
		if (!IntArgument.IsInt64())
		{
			Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_NativeInternal, FText::FromString("Integer argument passed to function FailOneThunk is out of int64 range."));
			return {FOpResult::Error};
		}
		int64 NativeArgument = IntArgument.AsInt64();
		bool bFailed = false;

		// Perform actual computation
		bFailed = (NativeArgument == 1);

		// Marshal result
		V_FAIL_IF(bFailed);
		V_RETURN(VValue()); // Void
	};

	Describe("Invoking a VFunction which invokes a VNativeProcedure", [this, Add42Thunk]() {
		It("should yield the expected value", [this, Add42Thunk]() {
			WithRunningContextAndFrankenGC([this, Add42Thunk](FRunningContext Context) {
				VNativeProcedure& Add42Function = VNativeProcedure::New(Context, 1, Add42Thunk, VUniqueString::New(Context, "Add42"));

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VFunction::New(Context, Add42Function, GlobalFalse()));

				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				// Now run the actual tests
				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 42)));
				}
			});
		});
	});

	Describe("Invoking a VFunction which invokes a VNativeProcedure with leniency", [this, Add42Thunk]() {
		It("should yield the expected value", [this, Add42Thunk]() {
			WithRunningContextAndFrankenGC([this, Add42Thunk](FRunningContext Context) {
				VNativeProcedure& Add42Function = VNativeProcedure::New(Context, 1, Add42Thunk, VUniqueString::New(Context, "Add42"));

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FRegisterIndex TempRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VFunction::New(Context, Add42Function, GlobalFalse()));

				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{TempRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}); // Pass in a placeholder
				Emitter.Move(TempRegister, ArgumentRegister);                                                                                                         // Then later assign to the placeholder
				Emitter.Return(ResultRegister);

				VFunction& Function = MakeFunction(Context, Emitter);

				// Now run the actual tests
				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 42)));
				}
			});
		});
	});

	Describe("Invoking a VFunction which invokes a VNativeProcedure that fails when the argument is 1", [this, FailOneThunk]() {
		It("should fail under the correct circumstances", [this, FailOneThunk]() {
			WithRunningContextAndFrankenGC([this, FailOneThunk](FRunningContext Context) {
				VNativeProcedure& FailOneFunction = VNativeProcedure::New(Context, 1, FailOneThunk, VUniqueString::New(Context, "FailOne"));

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(VFunction::New(Context, FailOneFunction, GlobalFalse()));
				const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FOpEmitter::FLabel FailedLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(FailedLabel, Id);
				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(OneConstant); // Return 1 on success
				Emitter.BindLabel(FailedLabel);
				Emitter.Return(ZeroConstant); // Return 0 on failure
				Emitter.BindLabel(DoneLabel);

				VFunction& Function = MakeFunction(Context, Emitter);

				// Now run the actual tests
				for (int32 N = 0; N < LoopCount; ++N)
				{
					FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
					check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, int64(N != 1))));
				}
			});
		});
	});

	//=== Tests with VNI-generated native functions ===

	Describe("When testing VNI-generated functionality", [this]() {
		It("the code should compile without errors", [this]() {
			FVNITestHelper::Begin();
		});

		It("`Negate(:logic)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Negate(:logic)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < 2; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VValue::FromBool(!!N));
				check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() == !N);
			}
		});

		It("`Nand(:logic,:logic)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Nand(:logic,:logic)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			const FConstantIndex TrueConstant = Emitter.AllocateConstant(VValue::FromBool(true));
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < 4; ++N)
			{
				const bool X = !!(N & 1);
				const bool Y = !!(N & 2);
				FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue::FromBool(!!X), VValue::FromBool(!!Y)});
				check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() == !(X && Y));
			}
		});

		It("`Add42(:int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Add42(:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 42)));
			}
		});

		It("`Sum(:int,:int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Sum(:int,:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));
			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{FortySevenElevenConstant, ArgumentRegister});
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("`Add42(:float)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Add42(:float)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VFloat(N));
				check(Result.IsReturn() && Result.Value.IsFloat() && Result.Value.AsFloat() == VFloat(N + 42));
			}
		});

		It("`Sum(:float,:float)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Sum(:float,:float)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VFloat(4711.0));
			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{FortySevenElevenConstant, ArgumentRegister});
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VFloat(N));
				check(Result.IsReturn() && Result.Value.IsFloat() && Result.Value.AsFloat() == VFloat(N + 4711));
			}
		});

		It("`SayHello(:[]char)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)SayHello(:[]char)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual test
			FOpResult Result = TransactThenInvoke(Context, Function, VArray::New(Context, "World"));
			check(Result.IsReturn() && Result.Value.IsCell() && Result.Value.AsCell().StaticCast<VArray>().Equals("Hello World"));
		});

		It("`Concat(:[]char,:[]char)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)Concat(:[]char,:[]char)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			const FConstantIndex WorldStringConstant = Emitter.AllocateConstant(VArray::New(Context, "World"));
			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{ArgumentRegister, WorldStringConstant});
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);
			VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();

			// Now run the actual test
			FOpResult Result = TransactThenInvoke(Context, Function, VArray::New(Context, "Hello "));
			check(Result.IsReturn() && Result.Value.IsCell() && Result.Value.AsCell().StaticCast<VArray>().Equals("Hello World"));
		});

		It("`ArraySum(:[]int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ArraySum(:[]int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VArray::New(Context, {VInt(N), VInt(2 * N), VInt(42)}));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3 * N + 42)));
			}
		});

		It("`NestedArraySum(:[][]int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)NestedArraySum(:[][]int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VArray::New(Context, {VArray::New(Context, {VInt(N), VInt(42)}), VArray::New(Context, {VInt(2 * N), VInt(4711)})}));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(3 * N + 42 + 4711)));
			}
		});

		It("`ArrayConcat(:[]int,:[]int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ArrayConcat(:[]int,:[]int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VArray::New(Context, {VInt(N), VInt(42)}), VArray::New(Context, {VInt(2 * N), VInt(4711)})});
				check(Result.IsReturn()
					  && Result.Value.IsCellOfType<VArray>()
					  && Result.Value.StaticCast<VArray>().Num() == 4
					  && Result.Value.StaticCast<VArray>().GetValue(0).AsInt32() == N
					  && Result.Value.StaticCast<VArray>().GetValue(1).AsInt32() == 42
					  && Result.Value.StaticCast<VArray>().GetValue(2).AsInt32() == 2 * N
					  && Result.Value.StaticCast<VArray>().GetValue(3).AsInt32() == 4711);
			}
		});

		It("`FlattenMapToArray(:[int]int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)FlattenMapToArray(:[int]int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				TArray<TPair<VValue, VValue>> Pairs = {
					{    VInt(N),   VInt(42)},
					{VInt(2 * N), VInt(4711)}
                };
				FOpResult Result = TransactThenInvoke(Context, Function, VMapBase::New<VMap>(Context, Pairs.Num(), [&](uint32 I) { return Pairs[I]; }));
				check(Result.IsReturn()
					  && Result.Value.IsCellOfType<VArray>()
					  && Result.Value.StaticCast<VArray>().Num() == 4
					  && Result.Value.StaticCast<VArray>().GetValue(0).AsInt32() == N
					  && Result.Value.StaticCast<VArray>().GetValue(1).AsInt32() == 42
					  && Result.Value.StaticCast<VArray>().GetValue(2).AsInt32() == 2 * N
					  && Result.Value.StaticCast<VArray>().GetValue(3).AsInt32() == 4711);
			}
		});

		It("`MakeMapFromArrays(:[]int,:[]int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MakeMapFromArrays(:[]int,:[]int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VArray::New(Context, {VInt(N), VInt(2 * N)}), VArray::New(Context, {VInt(42), VInt(4711)})});
				check(Result.IsReturn()
					  && Result.Value.IsCellOfType<VMap>()
					  && Result.Value.StaticCast<VMap>().Num() == 2
					  && Result.Value.StaticCast<VMap>().Find(Context, VInt(N)).IsInt32()
					  && Result.Value.StaticCast<VMap>().Find(Context, VInt(N)).AsInt32() == 42
					  && Result.Value.StaticCast<VMap>().Find(Context, VInt(2 * N)).IsInt32()
					  && Result.Value.StaticCast<VMap>().Find(Context, VInt(2 * N)).AsInt32() == 4711);
			}
		});

		It("`SyncSum(:int,:int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "SyncSum(:int,:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));
			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{FortySevenElevenConstant, ArgumentRegister});
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("`AsyncSum(:int,:int)` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& SumNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "AsyncSum(:int,:int)");
			VFunction& ResumeNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ResumeSum");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex TaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex SumConstant = Emitter.AllocateConstant(SumNativeFunction);
			const FConstantIndex ResumeConstant = Emitter.AllocateConstant(ResumeNativeFunction);
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));
			const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));

			const FOpEmitter::FLabel YieldLabel = Emitter.AllocateLabel();

			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{FortySevenElevenConstant, ArgumentRegister});
			Emitter.BeginTask(TaskRegister, FValueOperand(), /*bAddToTaskGroup*/ false, YieldLabel);
			Emitter.Call(ResultRegister, SumConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(YieldLabel);
			Emitter.Call(Emitter.AllocateRegister(), ResumeConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("unblocking a <suspends> call from the same task should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& SumNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "AsyncSum(:int,:int)");
			VFunction& ResumeNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ResumeSum");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex TempRegister = Emitter.AllocateRegister();
			const FRegisterIndex TaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex CallRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex SumConstant = Emitter.AllocateConstant(SumNativeFunction);
			const FConstantIndex ResumeConstant = Emitter.AllocateConstant(ResumeNativeFunction);
			const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));

			const FOpEmitter::FLabel YieldLabel = Emitter.AllocateLabel();

			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{TempRegister, ArgumentRegister});
			Emitter.BeginTask(TaskRegister, FValueOperand(), /*bAddToTaskGroup*/ false, YieldLabel);
			Emitter.Call(CallRegister, SumConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Move(TempRegister, FortySevenElevenConstant);
			Emitter.Add(ResultRegister, CallRegister, ZeroConstant);
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(YieldLabel);
			Emitter.Call(Emitter.AllocateRegister(), ResumeConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("unblocking a <suspends> call from a parent task should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& SumNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "AsyncSum(:int,:int)");
			VFunction& ResumeNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ResumeSum");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex TempRegister = Emitter.AllocateRegister();
			const FRegisterIndex TaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex CallRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex SumConstant = Emitter.AllocateConstant(SumNativeFunction);
			const FConstantIndex ResumeConstant = Emitter.AllocateConstant(ResumeNativeFunction);
			const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));

			const FOpEmitter::FLabel YieldLabel = Emitter.AllocateLabel();

			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{TempRegister, ArgumentRegister});
			Emitter.BeginTask(TaskRegister, FValueOperand(), /*bAddToTaskGroup*/ false, YieldLabel);
			Emitter.Call(CallRegister, SumConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Add(ResultRegister, CallRegister, ZeroConstant);
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(YieldLabel);
			Emitter.Move(TempRegister, FortySevenElevenConstant);
			Emitter.Call(Emitter.AllocateRegister(), ResumeConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("unblocking a <suspends> call from a child task should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& SumNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "AsyncSum(:int,:int)");
			VFunction& ResumeNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ResumeSum");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex TempRegister = Emitter.AllocateRegister();
			const FRegisterIndex OuterTaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex ArrayRegister = Emitter.AllocateRegister();
			const FRegisterIndex InnerTaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex CallRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex SumConstant = Emitter.AllocateConstant(SumNativeFunction);
			const FConstantIndex ResumeConstant = Emitter.AllocateConstant(ResumeNativeFunction);
			const FConstantIndex ZeroConstant = Emitter.AllocateConstant(VInt(0));
			const FConstantIndex FortySevenElevenConstant = Emitter.AllocateConstant(VInt(4711));

			const FOpEmitter::FLabel OuterYieldLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel InnerYieldLabel = Emitter.AllocateLabel();

			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{TempRegister, ArgumentRegister});
			Emitter.BeginTask(OuterTaskRegister, FValueOperand(), /*bAddToTaskGroup*/ false, OuterYieldLabel);
			Emitter.Call(CallRegister, SumConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.BeginTask(InnerTaskRegister, FValueOperand(), /*bAddToTaskGroup*/ false, InnerYieldLabel);
			Emitter.Move(TempRegister, FortySevenElevenConstant);
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(InnerYieldLabel);
			Emitter.Add(ResultRegister, CallRegister, ZeroConstant);
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(OuterYieldLabel);
			Emitter.Call(Emitter.AllocateRegister(), ResumeConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}
		});

		It("a runtime error in a task resumed from C++ should terminate its content scope after unwinding", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& DeferNativeFunction = FVNITestHelper::FindFunctionChecked(Context, "SuspendWithDeferTransact");
			VFunction& SumNativeFunction   = FVNITestHelper::FindFunctionChecked(Context, "AsyncSum(:int,:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex    DeferTaskRegister = Emitter.AllocateRegister();
			const FRegisterIndex    ErrTaskRegister   = Emitter.AllocateRegister();
			const FRegisterIndex    ArrayRegister     = Emitter.AllocateRegister();
			const FConstantIndex    DeferConstant     = Emitter.AllocateConstant(DeferNativeFunction);
			const FConstantIndex    SumConstant       = Emitter.AllocateConstant(SumNativeFunction);
			const FConstantIndex    ZeroConstant      = Emitter.AllocateConstant(VInt(0));

			const FOpEmitter::FLabel DeferYieldLabel = Emitter.AllocateLabel();
			const FOpEmitter::FLabel ErrYieldLabel   = Emitter.AllocateLabel();

			// A task with a native defer that calls AutoRTFM::Transact.
			Emitter.BeginTask(DeferTaskRegister, FValueOperand(), /*bAddToTaskGroup*/ true, DeferYieldLabel);
			Emitter.Call(Emitter.AllocateRegister(), DeferConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(DeferYieldLabel);

			// A task that raises a runtime error when resumed.
			Emitter.NewArray(ArrayRegister, TArray<FValueOperand>{ZeroConstant, ZeroConstant});
			Emitter.BeginTask(ErrTaskRegister, FValueOperand(), /*bAddToTaskGroup*/ true, ErrYieldLabel);
			Emitter.Call(Emitter.AllocateRegister(), SumConstant, TArray<FValueOperand>{ArrayRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Err();
			Emitter.EndTask(Emitter.NoRegister(), Emitter.NoRegister(), ZeroConstant, FValueOperand(), FValueOperand());
			Emitter.BindLabel(ErrYieldLabel);

			Emitter.Return(ZeroConstant);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Start both tasks in a new content scope, committing the native defer.
			TSharedRef<verse::FContentScope> ContentScope = verse::MakeContentScope(GetTransientPackage());
			{
				verse::FContentScopeGuard ContentScopeGuard(ContentScope);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(0));
				check(Result.IsReturn());
			}

			// Resume the error task from outside of a transaction, so it terminates the content scope and runs the defer.
			{
				FScopedRuntimeErrorRecorder Recorder({ERuntimeDiagnostic::ErrRuntime_Internal}, /*bInLogErrors*/ true);
				AddExpectedError(TEXT("ErrRuntime_Internal"), EAutomationExpectedErrorFlags::Contains, 1);
				verse::BasicVNI::ResumeSum();
			}
			check(ContentScope->WasTerminated());
		});

		It("`ModifyNativeClass()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)ModifyNativeClass(:(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)my_native_class)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				verse::my_native_class* MyNewObject = NewObject<verse::my_native_class>(GetTransientPackage(), NAME_None);
				FOpResult Result = TransactThenInvoke(Context, Function, VValue(MyNewObject));
				check(Result.IsReturn()
					  && Result.Value.IsUObject()
					  && Result.Value.AsUObject() == MyNewObject
					  && MyNewObject->MyNativeVar.Get() == 1138);
			}
		});

		It("``IncrementMyNativeVar()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			// Note: Case-insensitive comparison, but this is only for Epic-internal use so no need to be 100% watertight
			FName FunctionName = Verse::Names::VerseFuncToUEFName(TEXT("(/Verse.org/Tests/VerseRuntimeTests/BasicVNI/my_native_class:)IncrementMyNativeVar"));

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				verse::my_native_class* MyNewObject = NewObject<verse::my_native_class>(GetTransientPackage(), NAME_None);
				MyNewObject->MyNativeVar = 4711 + N;
				UFunction* IncrementFunction = MyNewObject->FindFunctionChecked(FunctionName);
				MyNewObject->ProcessEvent(IncrementFunction, nullptr);
				check(MyNewObject->MyNativeVar.Get() == 4711 + N + 1);
			}
		});

		It("`GimmeBackMyInterface()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)GimmeBackMyInterface(:(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)my_native_interface)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				verse::my_native_implementation* MyNewObject = NewObject<verse::my_native_implementation>(GetTransientPackage(), NAME_None);
				FOpResult Result = TransactThenInvoke(Context, Function, VValue(MyNewObject));
				check(Result.IsReturn()
					  && Result.Value.IsUObject()
					  && Result.Value.AsUObject() == MyNewObject);
			}
		});

		It("`MakeNativeStruct()`/`GetIntFromNativeStruct()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction1 = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MakeNativeStruct(:int)");
			VFunction& NativeFunction2 = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)GetIntFromNativeStruct(:(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)my_native_struct)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex StructRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant1 = Emitter.AllocateConstant(NativeFunction1);
			const FConstantIndex FunctionConstant2 = Emitter.AllocateConstant(NativeFunction2);
			Emitter.Call(StructRegister, FunctionConstant1, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Call(ResultRegister, FunctionConstant2, TArray<FValueOperand>{StructRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			check(verse::my_native_struct::ConstructCount == verse::my_native_struct::DestructCount.load());
			verse::my_native_struct::ConstructCount = 0;
			verse::my_native_struct::DestructCount.store(0);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711)));
			}

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// After garbage collection, we should be back at equilibrium
			// 3 * LoopCount because both the optional inside the marshalling wrapper and MakeNativeStruct() create a temp each
			check(verse::my_native_struct::ConstructCount == 3 * LoopCount);
			check(verse::my_native_struct::DestructCount.load() == 3 * LoopCount);
		});

		It("`MaybeMakeNativeStruct()` should fail when the argument is 0", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MaybeMakeNativeStruct(:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex StructRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(StructRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(StructRegister);

			check(verse::my_native_struct::ConstructCount == verse::my_native_struct::DestructCount.load());
			verse::my_native_struct::ConstructCount = 0;
			verse::my_native_struct::DestructCount.store(0);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(N == 0 ? Result.Kind == FOpResult::Fail : (Result.IsReturn() && Result.Value.StaticCast<VNativeStruct>().GetStruct<verse::my_native_struct>().MyCppInt == N + 4711));
			}

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// After garbage collection, we should be back at equilibrium
			// 3 * (LoopCount - 1) because both the optional inside the marshalling wrapper and MakeNativeStruct() create a temp each, but only for success
			check(verse::my_native_struct::ConstructCount == 3 * (LoopCount - 1));
			check(verse::my_native_struct::DestructCount.load() == 3 * (LoopCount - 1));
		});

		It("`MaybeMakeImportedStruct()` should fail when the argument is 0", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MaybeMakeImportedStruct(:int)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex StructRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(StructRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(StructRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(N == 0 ? Result.Kind == FOpResult::Fail : (Result.IsReturn() && Result.Value.StaticCast<VNativeStruct>().GetStruct<verse::my_imported_struct>().MyCppInt == N + 4711));
			}
		});

		It("`VNativeStruct`s should be visited by GC", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MakeNativeStruct(:int)");

			static verse::BasicVNI::FNativeStructArray NativeStructArray;

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex StructRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(StructRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(StructRegister);

			check(verse::my_native_struct::ConstructCount == verse::my_native_struct::DestructCount.load());
			verse::my_native_struct::ConstructCount = 0;
			verse::my_native_struct::DestructCount.store(0);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(Result.Kind == FOpResult::Return && Result.Value.StaticCast<VNativeStruct>().GetStruct<verse::my_native_struct>().MyCppInt == N + 4711);

				// Store the native struct so we can observe what happens during GC
				NativeStructArray.AddNativeStruct(Context, &Result.Value.StaticCast<VNativeStruct>());
			}

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// There should be LoopCount native structs around at this point
			check(verse::my_native_struct::ConstructCount - verse::my_native_struct::DestructCount.load() == LoopCount);

			// Now let them go
			NativeStructArray.Reset();

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// After garbage collection, we should be back at equilibrium
			check(verse::my_native_struct::ConstructCount == 3 * LoopCount);
			check(verse::my_native_struct::DestructCount.load() == 3 * LoopCount);
		});

		It("`VNativeStruct`s should be visited by GC and ARO'd", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			static verse::BasicVNI::FNativeStructArray NativeStructArray;

			check(verse::my_native_aro_struct::ConstructCount == verse::my_native_aro_struct::DestructCount.load());
			verse::my_native_aro_struct::ConstructCount = 0;
			verse::my_native_aro_struct::DestructCount.store(0);

			// Build a chain of my_native_aro_struct -> my_native_box_class -> my_native_aro_struct -> my_native_box_class -> my_native_aro_struct -> my_native_box_class -> my_native_aro_struct -> my_native_box_class
			// and check that the chain stays intact after GC
			VClass& MyNativeAroStructClass = StaticVClass<verse::my_native_aro_struct>();
			verse::my_native_box_class* NativeBox4 = NewObject<verse::my_native_box_class>(GetTransientPackage(), FName("NativeBox4"));
			NativeBox4->MyVValue.Init(FVerseValue::EConstruct::UninitializedValue, NativeBox4);
			VNativeStruct& NativeStruct4 = MyNativeAroStructClass.NewNativeStruct(Context, verse::my_native_aro_struct(NativeBox4));
			verse::my_native_box_class* NativeBox3 = NewObject<verse::my_native_box_class>(GetTransientPackage(), FName("NativeBox3"));
			NativeBox3->MyVValue.Init(FVerseValue(VValue(NativeStruct4)), NativeBox3);
			VNativeStruct& NativeStruct3 = MyNativeAroStructClass.NewNativeStruct(Context, verse::my_native_aro_struct(NativeBox3));
			verse::my_native_box_class* NativeBox2 = NewObject<verse::my_native_box_class>(GetTransientPackage(), FName("NativeBox2"));
			NativeBox2->MyVValue.Init(FVerseValue(VValue(NativeStruct3)), NativeBox2);
			VNativeStruct& NativeStruct2 = MyNativeAroStructClass.NewNativeStruct(Context, verse::my_native_aro_struct(NativeBox2));
			verse::my_native_box_class* NativeBox1 = NewObject<verse::my_native_box_class>(GetTransientPackage(), FName("NativeBox1"));
			NativeBox1->MyVValue.Init(FVerseValue(VValue(NativeStruct2)), NativeBox1);
			VNativeStruct& NativeStruct1 = MyNativeAroStructClass.NewNativeStruct(Context, verse::my_native_aro_struct(NativeBox1));
			NativeStructArray.AddNativeStruct(Context, &NativeStruct1);

#if WITH_VERSE_VM_LAYOUT
			// 4 VNativeStructs (FVerseValue stores a VValue reference without copying).
			constexpr int32 ExpectedLiveCount = 4;
#else
			// 4 VNativeStructs plus 3 copies stored by value inside NativeBox1..3's FDynamicallyTypedValue.
			constexpr int32 ExpectedLiveCount = 7;
#endif
			check(verse::my_native_aro_struct::ConstructCount - verse::my_native_aro_struct::DestructCount.load() == ExpectedLiveCount);

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

#if WITH_VERSE_VM_LAYOUT
			check(verse::my_native_aro_struct::ConstructCount - verse::my_native_aro_struct::DestructCount.load() == ExpectedLiveCount);
#else
			// NativeStruct2..4 are unreferenced after being copied into NativeBox1..3, so only NativeStruct1 + the 3 copies survive.
			check(verse::my_native_aro_struct::ConstructCount - verse::my_native_aro_struct::DestructCount.load() == 4);
#endif

			// Now let them go
			NativeStructArray.Reset();

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// After garbage collection, we should be back at equilibrium
			check(verse::my_native_struct::ConstructCount == verse::my_native_struct::DestructCount.load());
		});

		It("`VNativeStruct`s should be constructed before their fields are loaded", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			verse::my_native_box_class* Box = NewObject<verse::my_native_box_class>(GetTransientPackage());
			Box->MyVValue.Init(FVerseValue::EConstruct::UninitializedValue, Box);
			VCell* Original = &StaticVClass<verse::my_native_aro_struct>().NewNativeStruct(Context, verse::my_native_aro_struct(Box));

			TArray<uint8> Buffer;
			{
				TPointerArchive<FMemoryWriter> Writer(Buffer);
				FBinaryArchiveFormatter Formatter(Writer);
				FStructuredArchive StructuredArchive(Formatter);
				FStructuredArchiveVisitor Visitor(Context, StructuredArchive.Open().EnterRecord());
				VNativeStruct::StaticCppClassInfo.SerializeLayout(Context, Original, Visitor);
				Original->Serialize(Context, Visitor);
			}

			TPointerArchive<FMemoryReader> Reader(Buffer);
			FBinaryArchiveFormatter Formatter(Reader);
			FStructuredArchive StructuredArchive(Formatter);
			FStructuredArchiveVisitor Visitor(Context, StructuredArchive.Open().EnterRecord());
			VCell* Loaded = nullptr;
			VNativeStruct::StaticCppClassInfo.SerializeLayout(Context, Loaded, Visitor);
			const uint32 ConstructCount = verse::my_native_aro_struct::ConstructCount;
			Loaded->Serialize(Context, Visitor);

			check(verse::my_native_aro_struct::ConstructCount == ConstructCount + 1);
			check(Loaded->StaticCast<VNativeStruct>().GetStruct<verse::my_native_aro_struct>().MyBox.Get() == Box);
		});

		It("`MaybeMakeImportedStruct()`/`GetIntFromImportedStruct()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction1 = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)MaybeMakeImportedStruct(:int)");
			VFunction& NativeFunction2 = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)GetIntFromImportedStruct(:(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)my_imported_struct)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex StructRegister = Emitter.AllocateRegister();
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant1 = Emitter.AllocateConstant(NativeFunction1);
			const FConstantIndex FunctionConstant2 = Emitter.AllocateConstant(NativeFunction2);
			Emitter.Call(StructRegister, FunctionConstant1, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Call(ResultRegister, FunctionConstant2, TArray<FValueOperand>{StructRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 0; N <= LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VInt(N));
				check(N == 0 ? Result.Kind == FOpResult::Fail : (Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 4711))));
			}
		});

		It("`TupleTimes42()` should yield the expected value", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)TupleTimes42(:int,:float)");

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
			const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
			const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
			Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
			Emitter.Return(ResultRegister);

			VFunction& Function = MakeFunction(Context, Emitter);

			// Now run the actual tests
			for (int32 N = 1; N <= LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, Function, VArray::New(Context, {VInt(N), VFloat(N + 7.0)}));
				check(Result.IsReturn()
					  && Result.Value.IsCellOfType<VArrayBase>()
					  && Result.Value.StaticCast<VArrayBase>().Num() == 2
					  && Result.Value.StaticCast<VArrayBase>().GetValue(0).IsFloat()
					  && Result.Value.StaticCast<VArrayBase>().GetValue(0).AsFloat().AsDouble() == (N + 7.0) * 42.0
					  && Result.Value.StaticCast<VArrayBase>().GetValue(1).IsInt32()
					  && Result.Value.StaticCast<VArrayBase>().GetValue(1).AsInt32() == N * 42);
			}
		});

#if WITH_VERSE_VM_LAYOUT
		// These tests pass anonymous closures to TVerseFunction parameters, which are unsupported under legacy layout.
		It("`InvokeInt()` takes a FVerseFunction and an integer argument, invokes the function with the argument, and passes the result back", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction* Functor;
			{
				// Take an integer argument and add 42 to it
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FortyTwoConstant = Emitter.AllocateConstant(VInt(42));
				Emitter.Add(ResultRegister, FortyTwoConstant, ArgumentRegister);
				Emitter.Return(ResultRegister);

				Functor = &MakeFunction(Context, Emitter);
			}

			VFunction* Function;
			{
				VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)InvokeInt(:type{_(:int)<computes>:int},:int)");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctorConstant = Emitter.AllocateConstant(*Functor);
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{FunctorConstant, ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.Return(ResultRegister);

				Function = &MakeFunction(Context, Emitter);
			}

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, *Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsInt() && VInt::Eq(Context, Result.Value.AsInt(), VInt(Context, N + 42)));
			}
		});

		It("`InvokeDecides()`/`InvokeDecidesSimple()` takes a <decides> FVerseFunction, invokes it, and returns a Boolean indicating if it failed", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			constexpr int32 CompareAgainst = 3;
			static_assert(0 <= CompareAgainst && CompareAgainst < LoopCount, "CompareAgainst must occur during looping");

			VFunction* Functor;
			{
				// Take an integer argument and compare with CompareAgainst. Fail if not equal
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex CompareConstant = Emitter.AllocateConstant(VInt(CompareAgainst));
				Emitter.Move(ResultRegister, CompareConstant);
				Emitter.Move(ResultRegister, ArgumentRegister);
				Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

				Functor = &MakeFunction(Context, Emitter);
			}

			VFunction* Function;
			{
				VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)InvokeDecides(:type{_(:int)<computes><decides>:void},:int)");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctorConstant = Emitter.AllocateConstant(*Functor);
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{FunctorConstant, ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.Return(ResultRegister);

				Function = &MakeFunction(Context, Emitter);
			}

			VFunction* FunctionSimple;
			{
				VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)InvokeDecidesSimple(:type{_(:int)<computes><decides>:void},:int)");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctorConstant = Emitter.AllocateConstant(*Functor);
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{FunctorConstant, ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.Return(ResultRegister);

				FunctionSimple = &MakeFunction(Context, Emitter);
			}

			// Now run the actual tests
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, *Function, VInt(N));
				check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() == (N == CompareAgainst));
			}
			for (int32 N = 0; N < LoopCount; ++N)
			{
				FOpResult Result = TransactThenInvoke(Context, *FunctionSimple, VInt(N));
				check(Result.IsReturn() && Result.Value.IsLogic() && Result.Value.AsBool() == (N == CompareAgainst));
			}
		});

		It("`GimmeBackMyFunction()` should return the function that was passed in", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			VFunction* Functor;
			{
				// Dummy function that returns 42
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FConstantIndex ResultConstant = Emitter.AllocateConstant(VInt(42));
				Emitter.Return(ResultConstant);

				Functor = &MakeFunction(Context, Emitter);
			}

			VFunction* Function;
			{
				VFunction& NativeFunction = FVNITestHelper::FindFunctionChecked(Context, "(/Verse.org/Tests/VerseRuntimeTests/BasicVNI:)GimmeBackMyFunction(:type{_(:int)<computes>:int})");

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex FunctionConstant = Emitter.AllocateConstant(NativeFunction);
				Emitter.Call(ResultRegister, FunctionConstant, TArray<FValueOperand>{ArgumentRegister}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});
				Emitter.Return(ResultRegister);

				Function = &MakeFunction(Context, Emitter);
			}

			// Now run the actual test
			FOpResult Result = TransactThenInvoke(Context, *Function, *Functor);
			check(Result.IsReturn() && &Result.Value.StaticCast<VFunction>() == Functor);
		});

		It("Invoking a `TVerseFunction` from C++ should pass the same arguments when the transaction is retried", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			FRunningContext Context = FRunningContextPromise{};

			// A native function that calls `CascadingRetryTransaction` the first time it is invoked,
			// like a sync load from within a Verse transaction would.
			static bool bDoRetry = true;
			VNativeProcedure::FThunkFn RetryOnceThunk = [](FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments) -> FNativeCallResult {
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
			};
			VNativeProcedure& RetryOnceProcedure = VNativeProcedure::New(Context, 0, RetryOnceThunk, VUniqueString::New(Context, "RetryOnce"));

			VFunction* Function;
			{
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex CallRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FConstantIndex RetryConstant = Emitter.AllocateConstant(VFunction::New(Context, RetryOnceProcedure, GlobalFalse()));
				const FConstantIndex FiveConstant = Emitter.AllocateConstant(VInt(5));

				const FOpEmitter::FLabel FailedLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();

				// Abort and retry the transaction started by EnterVM.
				Emitter.Call(CallRegister, RetryConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{});

				// Do something that requires the argument have its expected type.
				Emitter.Add(ResultRegister, ArgumentRegister, FiveConstant);
				Emitter.Return(ResultRegister);

				Function = &MakeFunction(Context, Emitter);
			}

			// Invoke from outside any transaction, so `EnterVM` starts the outermost transaction itself.
			check(!AutoRTFM::IsTransactional());
			TVerseFunction<int64(int64)> VerseFunction(EDefaultConstructVerseFunction::UnsafeDoNotUse);
			VerseFunction.Function.Set(Context, *Function);
			TIfNoRuntimeError<int64> Result = VerseFunction(verse::FExecutionContext::GetActiveContext(), 3);

			check(Result.Get(0) == 8);
		});
#endif

		It("VNI test helper should shut down without issue", [this]() {
			FVNITestHelper::End();
		});
	});
}
#endif
