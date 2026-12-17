// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "AutoRTFM.h"

#include "Containers/StaticArray.h"
#include "Containers/StringConv.h"
#include "Containers/Utf8String.h"

#include "HAL/Platform.h"
#include "HAL/PlatformMisc.h"

#include "UObject/OverridableManager.h"
#include "UObject/UnrealType.h"
#include "UObject/VerseValueProperty.h"

#include "VVMInterpreterProfiler.h"
#include "VerseVM/Inline/VVMArrayBaseInline.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMEqualInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMMutableArrayInline.h"
#include "VerseVM/Inline/VVMNativeConstructorWrapperInline.h"
#include "VerseVM/Inline/VVMPlaceholderInline.h"
#include "VerseVM/Inline/VVMRationalInline.h"
#include "VerseVM/Inline/VVMRefInline.h"
#include "VerseVM/Inline/VVMScopeInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/Inline/VVMValueObjectInline.h"
#include "VerseVM/Inline/VVMVerseClassInline.h"
#include "VerseVM/Inline/VVMWriteBarrierInline.h"
#include "VerseVM/VVMAccessor.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMArrayBase.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeOps.h"
#include "VerseVM/VVMBytecodesAndCaptures.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMCreateFieldInlineCache.h"
#include "VerseVM/VVMDebugger.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMFailureContext.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFastFailureContext.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMFrame.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalHeapPtr.h"
#include "VerseVM/VVMInstantiationContext.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMLoadFieldInlineCache.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMNativeRef.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMOption.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMProfilingLibrary.h"
#include "VerseVM/VVMRational.h"
#include "VerseVM/VVMRef.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMSamplingProfiler.h"
#include "VerseVM/VVMSuspension.h"
#include "VerseVM/VVMTask.h"
#include "VerseVM/VVMTupleType.h"
#include "VerseVM/VVMUnionVariant.h"
#include "VerseVM/VVMUnionVariantTag.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMUnreachable.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "VerseVM/VVMVerse.h"
#include "VerseVM/VVMVerseModuleClass.h"

#include <cstdio>

#if WITH_VERSE_VM_SELF_PROFILER
#define VVM_PROFILE_OP_DISPATCH()                                                                             \
	do                                                                                                        \
	{                                                                                                         \
		if (State.PC != &StopInterpreterSentry && State.PC != &ThrowRuntimeErrorSentry)                       \
		{                                                                                                     \
			VVM_PROFILE_DISPATCH(                                                                             \
				*State.Frame->Procedure, State.PC->Opcode, State.Frame->Procedure->BytecodeOffset(State.PC)); \
		}                                                                                                     \
	}                                                                                                         \
	while (false)
#define VVM_PROFILE_OP_IC_MISS(Category) \
	VVM_PROFILE_IC_MISS(                 \
		*State.Frame->Procedure, Op.Opcode, State.Frame->Procedure->BytecodeOffset(State.PC), Category)
#else
#define VVM_PROFILE_OP_DISPATCH()
#define VVM_PROFILE_OP_IC_MISS(...)
#endif

namespace Verse
{

// The Interpreter is organized into two main execution loops: the main loop and the suspension loop.
// The main loop works like a normal interpreter loop. Control flow falls through from one bytecode
// to the next. We also have jump instructions which can divert control flow. However, since Verse
// also has failure, the bytecode has support for any bytecode that fails jumping to the current
// failure context's "on fail" bytecode destination. The way this works is that the BeginFailureContext
// and EndFailureContext bytecodes form a pair. The BeginFailureContext specifies where to jump to in
// the event of failure. Notably, if failure doesn't happen, the EndFailureContext bytecode must execute.
// This means that BeginFailureContext and EndFailureContext should be control equivalent -- we can't
// have jumps that jump over an EndFailureContext bytecode from within the failure context range.
//
// The bytecode also has builtin support for Verse's lenient execution model. This support is fundamental
// to the execution model of the bytecode. Bytecode instructions can suspend when a needed input
// operand is not concrete -- it's a placeholder -- and then resume execution when the input operand
// becomes concrete. Bytecode suspensions will capture their input operands and use the captured operands
// when they resume execution. When a placeholder becomes concrete unlocking a suspension, that suspension
// will execute in the suspension interpreter loop. The reason bytecode suspensions capture their input
// operands is so that those bytecode frame slots can be reused by the rest of the bytecode program.
// Because the operands aren't reloaded from the frame, and instead from the suspension, our bytecode
// generator can have a virtual register allocation algorithm that doesn't need to take into account
// liveness constraints dictated by leniency. This invariant has interesting implications executing a
// failure context leniently. In that scenario, we need to capture everything that's used both in the
// then/else branch. (For now, we implement this by just cloning the entire frame.) It's a goal to
// share as much code as we can between the main and suspension interpreter loops. That's why there
// are overloaded functions and interpreter-loop-specific macros that can handle both bytecode
// structs and suspension captures.
//
// Because of leniency, the interpreter needs to be careful about executing effects in program order. For
// example, if you have two effectful bytecodes one after the other, and the first one suspends, then the
// second one can't execute until the first one finishes. To handle this, we track an effect token that we
// thread through the program. Effectful operations will require the effect token to be concrete. They only
// execute after the token is concrete. Effectful operations always define a new non-concrete effect token.
// Only after the operation executes will it set the effect token to be concrete.
//
// Slots in the bytecode are all unification variables in support of Verse's general unification variable
// semantics. In our runtime, a unification variable is either a normal concrete value or a placeholder.
// A placeholder is used to support leniency. A placeholder can be used to unify two non-concrete variables.
// A placeholder can also point at a list of suspensions to fire when it becomes concrete. And finally, a
// placeholder can be mutated to point at a concrete value. When the runtime mutates a placeholder to
// point at a concrete value, it will fire its list of suspensions.
//
// Logically, a bytecode frame is initialized with empty placeholders. Every local variable in Verse is a
// unification variable. However, we really want to avoid this placeholder allocation for every local. After
// all, most locals will be defined before they're used. We optimize this by making these slots VRestValue
// instead of VPlaceholder. A VRestValue can be thought of a promise to produce a VPlaceholder if it's used
// before it has a concretely defined value. However, if we define a value in a bytecode slot before it's
// used, we can elide the allocation of the VPlaceholder altogether.

/*
  # Object archetype construction semantics
  ## Basic terminology

  A class **constructor** contains the bytecode of its body (including field initializers, `block`s, `let`s, etc.).  A
  **constructor** represents a similar thing for the body of constructor functions. These are also referred to as **body
  worker functions**.

  An **archetype** is a data structure that just represents the fields that can be initialized by a constructor/body
  worker function, along with storing the type of each field. We use this for determining the shape of an object and
  which fields' data will live in the object versus living in the shape; this tells us how to allocate the memory for
  said object.


  ## Constructors, delegating constructors, and side effects

  Constructors can forward to other constructors (this is also referred to as a _delegating constructor_).
  The semantics here are illustrated in the following examples:

  A basic example:

  ```
  c1 := class { A:int = 1 }

  MakeC1_1<constructor>():= c1:
	  block{SideEffectB()}
	  A := 3 # This doesn't unify because `MakeC1` already initializes `A`
	  block{SideEffectC()}}

  MakeC1<constructor>():= c1:
	  A := 2
	  block{SideEffectA()}
	  MakeC1_1<constructor>() # This is to a call of `c1`, which executes as per-normal.

  O:= MakeC1()
  O.A = 2
  # The order of the side effects are as indicated by the function names in lexicographical order.
  ```
  The side effects execute in the order `SideEffectA`, then `SideEffectB`, and then finally `SideEffectC`.

  However, in the case of a delegating constructor to a base class, the semantics are slightly different. In such a
  case, before the call to the delegating constructor, the current class's body is run first, along with any side
  effects that it produces, _then_ the call to the delegating constructor is made. The following example illustrates:

  ```
  c1 := class { A:int = 1 }
  c2 := class(c1):
	  block {SideEffectB()}
	  A<override>:int = 2 # This is what actually initializes `A`
	  block {SideEffectC()}

  MakeC1_1<constructor>():= c1:
	  block{SideEffectE()}
	  A := 3
	  block{SideEffectF()}}

  MakeC1<constructor>():= c1:
	  A := 4
	  block{SideEffectD()}
	  MakeC1_1<constructor>() # This is to a call of `c1`, which executes as per-normal.

  MakeC2<constructor>():= c2:
	  block{SideEffectA()}
	  # Before `MakeC1` is called, we call `c2`'s constructor.
	  # Note that we skip calling `c1`'s constructor from `c2`'s constructor in this case.
	  MakeC1<constructor>()

  O:= MakeC2()
  O.A = 2
  # The order of the side effects are as indicated by the function names in lexicographical order.
  ```

  Similarly, the side effects here execute in the order `SideEffectA`, then `SideEffectB`, then `SideEffectC`, and so on.

  In order to implement these semantics correctly, we keep track of fields that we've already initialized using the
  `CreateField` instruction, relying on the invariant that an uninitialized `VValue` represents an uninitialized field.

  In the archetypes, we set them to either point to the delegating archetype representing the nested constructor,
  or, if none exists, we set it to the class body constructor (since an archetype may not initialize all fields in the class).
  The base class body archetype will, naturally, point to nothing. When we construct a new object, we walk the archetype
  linked list and determine the entries that will be initialized in the object/shape, which is how we determine the emergent
  type to create/vend for the object.
 */

// This is used as a special PC to get the interpreter to break out of its loop.
COREUOBJECT_API FOpErr StopInterpreterSentry;
// This is used as a special PC to get the interpreter to throw a runtime error from the watchdog.
FOpErr ThrowRuntimeErrorSentry;

namespace
{

struct AUTORTFM_DISABLE FExecutionState
{
	FOp* PC{nullptr};
	VFrame* Frame{nullptr};

	const TWriteBarrier<VValue>* Constants{nullptr};
	VRestValue* Registers{nullptr};
	FValueOperand* Operands{nullptr};
	FLabelOffset* Labels{nullptr};

	FExecutionState(FOp* PC, VFrame* Frame)
		: PC(PC)
		, Frame(Frame)
		, Constants(Frame->Procedure->GetConstantsBegin())
		, Registers(Frame->GetRegisters())
		, Operands(Frame->Procedure->GetOperandsBegin())
		, Labels(Frame->Procedure->GetLabelsBegin())
	{
	}

	FExecutionState() = default;
	FExecutionState(const FExecutionState&) = default;
	FExecutionState(FExecutionState&&) = default;
	FExecutionState& operator=(const FExecutionState&) = default;
};

// In Verse, all functions conceptually take a single argument tuple
// To avoid unnecessary boxing and unboxing of VValues, we add an optimization where we try to avoid boxing/unboxing as much as possible
// This function reconciles the number of expected parameters with the number of provided arguments and boxes/unboxes only as needed
template <typename ArgFunction, typename StoreFunction>
AUTORTFM_DISABLE static void CopyPositionalArguments(
	FAllocationContext Context,
	uint32 NumArgs,
	ArgFunction GetArg,
	StoreFunction StoreArg)
{
	/* direct passing */
	for (uint32 Arg = 0; Arg < NumArgs; ++Arg)
	{
		StoreArg(Arg, GetArg(Arg));
	}
}

template <typename ArgFunction, typename StoreFunction>
AUTORTFM_DISABLE static void CopyPositionalArguments(
	FAllocationContext Context,
	uint32 NumParams,
	uint32 NumArgs,
	ArgFunction GetArg,
	StoreFunction StoreArg)
{
	if (NumArgs == NumParams)
	{
		CopyPositionalArguments(Context, NumArgs, GetArg, StoreArg);
	}
	else if (NumArgs == 1)
	{
		// Function wants loose arguments but a tuple is provided - unbox them
		VValue IncomingArg = GetArg(0);
		VArrayBase& Args = IncomingArg.StaticCast<VArrayBase>();

		V_DIE_UNLESS(NumParams == Args.Num());
		for (uint32 Param = 0; Param < NumParams; ++Param)
		{
			StoreArg(Param, Args.GetValue(Param));
		}
	}
	else if (NumParams == 1)
	{
		// Function wants loose arguments in a box, ie:
		// F(X:tuple(int, int)):int = X(0) + X(1)
		// F(3, 5) = 8 <-- we need to box these
		VArray& ArgArray = VArray::New(Context, NumArgs, GetArg);
		StoreArg(0, ArgArray);
	}
	else
	{
		V_DIE("Unexpected parameter/argument count mismatch");
	}
}

template <typename NamedArgFunction, typename NamedStoreFunction>
AUTORTFM_DISABLE static void CopyNamedArguments(
	FAllocationContext Context,
	uint32 NumNamedParams,
	FNamedParam* NamedParams,
	TArrayView<TWriteBarrier<VUniqueString>> NamedArgs,
	NamedArgFunction GetNamedArg,
	NamedStoreFunction StoreNamedArg)
{
	const uint32 NumNamedArgs = NamedArgs.Num();
	for (uint32 NamedParamIdx = 0; NamedParamIdx < NumNamedParams; ++NamedParamIdx)
	{
		VValue ValueToStore;
		for (uint32 NamedArgIdx = 0; NamedArgIdx < NumNamedArgs; ++NamedArgIdx)
		{
			if (NamedParams[NamedParamIdx].Name.Get() == NamedArgs[NamedArgIdx].Get())
			{
				ValueToStore = GetNamedArg(NamedArgIdx);
				break;
			}
		}
		StoreNamedArg(NamedParamIdx, ValueToStore);
	}
}

template <typename ArgFunction, typename StoreFunction, typename NamedArgFunction, typename NamedStoreFunction>
AUTORTFM_DISABLE static void CopyArguments(
	FAllocationContext Context,
	uint32 NumParams,
	uint32 NumNamedParams,
	uint32 NumArgs,
	FNamedParam* NamedParams,
	TArrayView<TWriteBarrier<VUniqueString>> NamedArgs,
	ArgFunction GetArg,
	StoreFunction StoreArg,
	NamedArgFunction GetNamedArg,
	NamedStoreFunction StoreNamedArg)
{
	CopyPositionalArguments(Context, NumParams, NumArgs, GetArg, StoreArg);
	CopyNamedArguments(Context, NumNamedParams, NamedParams, NamedArgs, GetNamedArg, StoreNamedArg);
}

template <typename ReturnSlotType>
AUTORTFM_DISABLE V_FORCEINLINE static VFrame* TryMakeFrameForCallee(
	FRunningContext Context,
	FOp* CallerPC,
	VFrame* CallerFrame,
	ReturnSlotType ReturnSlot,
	VProcedure& Procedure,
	VValue Self,
	VScope* Scope)
{
	VFrame* Frame = TryMakeFrameForProcedure(Context, CallerPC, CallerFrame, ReturnSlot, Procedure);
	if (UNLIKELY(!Frame))
	{
		return nullptr;
	}
	// Function report: every call into a Verse procedure comes through here. Native calls are counted in VNativeProcedure::CallThunk.
	if (Procedure.ReportedFunction)
	{
		Procedure.ReportedFunction->CountCall();
	}

	check(FRegisterIndex::PARAMETER_START + Procedure.NumPositionalParameters + Procedure.NumNamedParameters <= Procedure.NumRegisters);

	V_INLINE_UNLESS_DEBUG_BUILD Frame->GetRegisters()[FRegisterIndex::SELF].Set(Context, Self);
	V_INLINE_UNLESS_DEBUG_BUILD Frame->GetRegisters()[FRegisterIndex::SCOPE].Set(Context, Scope ? VValue(*Scope) : VValue(GlobalFalse()));

	return Frame;
}

template <typename ReturnSlotType, typename ArgFunction>
AUTORTFM_DISABLE V_FORCEINLINE static VFrame* TryMakeFrameForCallee(
	FRunningContext Context,
	FOp* CallerPC,
	VFrame* CallerFrame,
	ReturnSlotType ReturnSlot,
	VProcedure& Procedure,
	VValue Self,
	VScope* Scope,
	ArgFunction GetArg)
{
	VFrame* Frame = TryMakeFrameForCallee(Context, CallerPC, CallerFrame, ReturnSlot, Procedure, Self, Scope);
	if (UNLIKELY(!Frame))
	{
		return nullptr;
	}

	CopyPositionalArguments(
		Context, Procedure.NumPositionalParameters,
		GetArg,
		[&](uint32 Param, VValue Value) {
			V_PGO_CALLSITE_FORCEINLINE Frame->GetRegisters()[FRegisterIndex::PARAMETER_START + Param].Set(Context, Value);
		});

	return Frame;
}

template <typename ReturnSlotType, typename ArgFunction, typename NamedArgFunction>
AUTORTFM_DISABLE V_FORCEINLINE static VFrame* TryMakeFrameForCallee(
	FRunningContext Context,
	FOp* CallerPC,
	VFrame* CallerFrame,
	ReturnSlotType ReturnSlot,
	VProcedure& Procedure,
	VValue Self,
	VScope* Scope,
	const uint32 NumArgs,
	TArrayView<TWriteBarrier<VUniqueString>> NamedArgs,
	ArgFunction GetArg,
	NamedArgFunction GetNamedArg)
{
	VFrame* Frame = TryMakeFrameForCallee(Context, CallerPC, CallerFrame, ReturnSlot, Procedure, Self, Scope);
	if (UNLIKELY(!Frame))
	{
		return nullptr;
	}

	CopyArguments(
		Context, Procedure.NumPositionalParameters, Procedure.NumNamedParameters, NumArgs, Procedure.GetNamedParamsBegin(), NamedArgs,
		GetArg,
		[&](uint32 Param, VValue Value) {
			Frame->GetRegisters()[FRegisterIndex::PARAMETER_START + Param].Set(Context, Value);
		},
		GetNamedArg,
		[&](uint32 NamedParam, VValue Value) {
			Frame->GetRegisters()[Procedure.GetNamedParamsBegin()[NamedParam].Index.Index].Set(Context, Value);
		});

	return Frame;
}

AUTORTFM_DISABLE static FOpResult::EKind RaiseStackOverflow(FRunningContext Context)
{
	Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_StackOverflow, FText::FromString(TEXT("Exceeded maximum Verse stack size.")));
	return FOpResult::Error;
}
} // namespace

static constexpr bool DoStats = false;
static double NumReuses;
static double TotalNumFailureContexts;

bool ShouldTrace()
{
	return CVarTrace.GetValueOnAnyThread() && GetTraceFuncList().IsEmpty();
}

AUTORTFM_DISABLE bool ShouldTrace(VProcedure& Procedure)
{
	const TArray<FString>& FuncList = GetTraceFuncList();
	if (FuncList.IsEmpty() || FuncList.Contains(Procedure.Name->AsString()))
	{
		return true;
	}
	return false;
}

#if UE_TRACE_MINIMAL_ENABLED
// Acknowledges pending handshakes and, if a sample was requested, samples the native call on top of the stack. Does
// nothing unless a native function is on top of the stack, i.e. no interpreter is current and the native frame has a
// callee: otherwise the handshake is left to the next op.
AUTORTFM_DISABLE V_COLD FORCENOINLINE static void HandleNativeCallHandshake(FRunningContext Context)
{
	FOp* PC = nullptr;
	VFrame* Frame = nullptr;
	VTask* Task = nullptr;
	Context.GetCurrentPC(PC, Frame, Task);
	if (PC || !Context.NativeFrame()->Callee)
	{
		return;
	}

	// Before acknowledging, which can wait on a stop request: the sample is of the moment the native function returned
	// or entered Verse.
	const uint64 Cycles = FPlatformTime::Cycles64();
	Context.CheckForHandshake([&] {
		if (FSamplingProfiler* Sampler = GetRunningSamplingProfiler())
		{
			if (const uint32 SleepCycles = Sampler->SampleRequestSleepCycles.exchange(0, std::memory_order_relaxed))
			{
				Sampler->SampleNativeCall(Context, SleepCycles, Cycles);
			}
		}
	});
}
#endif

// Answers a sample request at a native call boundary: see HandleNativeCallHandshake(). Before a native function calls
// back into Verse, call this before constructing the FInterpreter, which takes the native function's place on top of
// the stack. Only sampling needs these checks, so they compile out without trace.
AUTORTFM_DISABLE V_FORCEINLINE static void CheckForNativeCallHandshake(FRunningContext Context)
{
#if UE_TRACE_MINIMAL_ENABLED
	if (UNLIKELY(Context.NeedsHandshake()))
	{
		HandleNativeCallHandshake(Context);
	}
#endif
}

class AUTORTFM_DISABLE FInterpreter
{
	FRunningContext Context;

	FExecutionState State;

	VRestValue EffectToken{0};
	VSuspension* UnblockedSuspensionQueue{nullptr};

	VFailureContext* const OutermostFailureContext;
	VTask* OutermostTask;
	// When a failure context is finished leniently, this marks the end of its `then`/`else` block.
	FOp* OutermostEndPC;

	FInterpreter* PreviousInterpreter;

	FString ExecutionTrace;
	FExecutionState SavedStateForTracing;

	// Dynamically-scoped contexts. These are mirrored to and from FNativeFrame when passing between C++ and Verse.

	// TODO(SOL-7928): Remove these contexts. They are hacks for BPVM compatibility.
	TArray<FInstantiationScope> InstantiationContext;
	TArray<FPackageScope> PackageContext;

	VTask* Task;

	VBatchedRefs* BatchedRefs;

	static constexpr uint32 CachedFailureContextsCapacity = 32;
	uint32 NumCachedFailureContexts = 0; // This represents how many elements are in CachedFailureContexts.
	VFailureContext* CachedFailureContexts[CachedFailureContextsCapacity];

	// These fields are in service of the dynamic escape analysis we do of failure contexts.
	// At a high level, failure contexts escape during leniency and when a native call might have captured them (see
	// EscapeFailureContextIfCapturedByNative). If a failure context doesn't escape, we cache it for reuse. An unescaped failure context
	// is put back in the cache if we finish executing inside that failure context or if we fail.
	uint32 NumUnescapedFailureContexts = 0; // This represents the number of failure contexts at the top of the failure context stack that have not escaped yet.
	VFailureContext* _FailureContext = nullptr;

	void PushReusableFailureContext()
	{
		checkSlow(NumUnescapedFailureContexts > 0);
		NumUnescapedFailureContexts -= 1;

#if DO_GUARD_SLOW
		V_DIE_IF(_FailureContext->SuspensionCount);
		V_DIE_IF(_FailureContext->LastChild);
		V_DIE_IF(_FailureContext->bExecutedEndFailureContextOpcode);
		V_DIE_IF(_FailureContext->bEnteredVMFromNative);
		V_DIE_IF(_FailureContext == OutermostFailureContext);
#endif

		if (NumCachedFailureContexts < CachedFailureContextsCapacity)
		{
			CachedFailureContexts[NumCachedFailureContexts] = _FailureContext;
			++NumCachedFailureContexts;
		}
	}

	VFailureContext* PopReusableFailureContext()
	{
		if (!NumCachedFailureContexts)
		{
			return nullptr;
		}

		if constexpr (DoStats)
		{
			NumReuses += 1.0;
		}

		--NumCachedFailureContexts;
		return CachedFailureContexts[NumCachedFailureContexts];
	}

	void EscapeFailureContext()
	{
		NumUnescapedFailureContexts = 0;
	}

	VFailureContext* FailureContext()
	{
		EscapeFailureContext();
		return _FailureContext;
	}

	// Called right after a native returns, having been given _FailureContext without escaping it. Escapes the context if the native
	// might have retained or modified it. Each condition is required for soundness; do not remove one as redundant.
	void EscapeFailureContextIfCapturedByNative(FOpResult::EKind ResultKind)
	{
		if (NumUnescapedFailureContexts
			// HandleAutoRTFMFailure fails the context from outside without detaching it.
			&& (_FailureContext->bFailed
				// A native-only TransactThenEnterVM child that aborted stays attached as a child of this context.
				|| _FailureContext->LastChild
				// Re-entered Verse may have left suspensions or children whose trail points at this context, e.g. a committed TransactThenEnterVM child.
				|| _FailureContext->bEnteredVMFromNative
				// A live suspension makes the context unsafe to reuse. Natives only leave one by re-entering Verse, which the check above covers.
				|| _FailureContext->SuspensionCount
				// The task switches away while still inside the context.
				|| ResultKind == FOpResult::Yield))
		{
			EscapeFailureContext();
		}
	}

	V_FORCEINLINE FOp* ClampToOutermostEndPC(FOp* TargetPC) const
	{
		if (UNLIKELY(OutermostEndPC && !State.Frame->CallerFrame && TargetPC >= OutermostEndPC))
		{
			return &StopInterpreterSentry;
		}
		return TargetPC;
	}

	V_FORCEINLINE VValue GetOperand(FValueOperand Operand)
	{
		if (Operand.IsRegister())
		{
			return State.Registers[Operand.AsRegister().Index].Get(Context);
		}
		else if (Operand.IsConstant())
		{
			return State.Constants[Operand.AsConstant().Index].Get().Follow();
		}
		else
		{
			return VValue();
		}
	}

	static VValue GetOperand(VValue Value)
	{
		return Value.Follow();
	}

	static VValue GetOperand(const TWriteBarrier<VValue>& Value)
	{
		return GetOperand(Value.Get());
	}

	V_FORCEINLINE VValue GetOperandIfConcrete(FValueOperand Operand)
	{
		if (Operand.IsRegister())
		{
			return GetOperandIfConcrete(Operand.AsRegister());
		}
		if (Operand.IsConstant())
		{
			VValue Value = State.Constants[Operand.AsConstant().Index].Get().Follow();
			return Value.IsPlaceholder() ? VValue() : Value;
		}
		return VValue();
	}

	V_FORCEINLINE VValue GetOperandIfConcrete(FRegisterIndex RegisterIndex)
	{
		auto& RegSlot = State.Registers[RegisterIndex.Index];
		if (RegSlot.IsRoot())
		{
			return VValue();
		}
		VValue Value = RegSlot.Get(Context);
		return Value.IsPlaceholder() ? VValue() : Value;
	}

	static VValue GetOperandIfConcrete(const TWriteBarrier<VValue>& Value)
	{
		VValue Followed = Value.Get().Follow();
		return Followed.IsPlaceholder() ? VValue() : Followed;
	}

	TArrayView<FValueOperand> GetOperands(TOperandRange<FValueOperand> Operands)
	{
		return TArrayView<FValueOperand>(State.Operands + Operands.Index, Operands.Num);
	}

	template <typename CellType>
	TArrayView<TWriteBarrier<CellType>> GetOperands(TOperandRange<TWriteBarrier<CellType>> Immediates)
	{
		TWriteBarrier<CellType>* Constants = BitCast<TWriteBarrier<CellType>*>(State.Constants);
		return TArrayView<TWriteBarrier<CellType>>{Constants + Immediates.Index, Immediates.Num};
	}

	static TArrayView<TWriteBarrier<VValue>> GetOperands(TArray<TWriteBarrier<VValue>>& Operands)
	{
		return TArrayView<TWriteBarrier<VValue>>(Operands);
	}

	TArrayView<FLabelOffset> GetConstants(TOperandRange<FLabelOffset> Constants)
	{
		return TArrayView<FLabelOffset>(State.Labels + Constants.Index, Constants.Num);
	}

	template <typename OpType, typename = void>
	struct HasDest : std::false_type
	{
	};
	template <typename OpType>
	struct HasDest<OpType, std::void_t<decltype(OpType::Dest)>> : std::true_type
	{
	};

	// Construct a return slot for the "Dest" field of "Op" if it has one.
	template <typename OpType>
	auto MakeReturnSlot(OpType& Op)
	{
		return MakeReturnSlot(Op, HasDest<OpType>{});
	}

	template <typename OpType>
	VRestValue* MakeReturnSlot(OpType& Op, std::false_type)
	{
		return nullptr;
	}

	template <typename OpType>
	auto MakeReturnSlot(OpType& Op, std::true_type)
	{
		return MakeOperandReturnSlot(Op.Dest);
	}

	// Never used as an actual instruction operand- just for CallSetter to ignore a return value.
	VRestValue* MakeOperandReturnSlot(VRestValue* Dest)
	{
		return Dest;
	}

	VRestValue* MakeOperandReturnSlot(FRegisterIndex Dest)
	{
		return &State.Frame->GetRegisters()[Dest.Index];
	}

	VValue MakeOperandReturnSlot(const TWriteBarrier<VValue>& Dest)
	{
		return GetOperand(Dest);
	}

	// The live task for "Op" if it is a `Live` op, otherwise null.
	template <typename OpType>
	VValue GetLiveTask(OpType& Op)
	{
		if constexpr (IsSetLiveOp<OpType>())
		{
			return GetOperand(Op.Task);
		}
		else
		{
			return VValue();
		}
	}

	template <typename OpType>
	void AssertMayYield(OpType& Op)
	{
		if constexpr (!OpType::bYields)
		{
			V_DIE("Unexpected yield");
		}
	}

	void AssertMayYield(FOpCall& Op) { V_DIE_UNLESS(Op.bCalleeYields); }
	void AssertMayYield(FOpCallWithSelf& Op) { V_DIE_UNLESS(Op.bCalleeYields); }

	// Include autogenerated functions to create captures
#include "VVMMakeCapturesFuncs.gen.h"

	void PrintOperandOrValue(FString& String, FRegisterIndex Operand)
	{
		if (Operand.Index == FRegisterIndex::UNINITIALIZED)
		{
			String += "(UNINITIALIZED)";
		}
		else
		{
			String += State.Frame->GetRegisters()[Operand.Index].ToString(Context, EValueStringFormat::CellsWithAddresses);
		}
	}

	void PrintOperandOrValue(FString& String, FValueOperand Operand)
	{
		if (Operand.IsRegister())
		{
			String += State.Frame->GetRegisters()[Operand.AsRegister().Index].ToString(Context, EValueStringFormat::CellsWithAddresses);
		}
		else if (Operand.IsConstant())
		{
			String += State.Constants[Operand.AsConstant().Index].Get().ToString(Context, EValueStringFormat::CellsWithAddresses);
		}
		else
		{
			String += "Empty";
		}
	}

	template <typename T>
	void PrintOperandOrValue(FString& String, TWriteBarrier<T>& Operand)
	{
		if constexpr (std::is_same_v<T, VValue>)
		{
			String += Operand.Get().ToString(Context, EValueStringFormat::CellsWithAddresses);
		}
		else
		{
			if (Operand)
			{
				String += Operand->ToString(Context, EValueStringFormat::CellsWithAddresses);
			}
			else
			{
				String += "(NULL)";
			}
		}
	}

	void PrintOperandOrValue(FString& String, TOperandRange<FValueOperand> Operands)
	{
		String += TEXT("(");
		const TCHAR* Separator = TEXT("");
		for (int32 Index = 0; Index < Operands.Num; ++Index)
		{
			String += Separator;
			Separator = TEXT(", ");
			PrintOperandOrValue(String, State.Operands[Operands.Index + Index]);
		}
		String += TEXT(")");
	}

	template <typename T>
	void PrintOperandOrValue(FString& String, TOperandRange<TWriteBarrier<T>> Operands)
	{
		TWriteBarrier<T>* Constants = BitCast<TWriteBarrier<T>*>(State.Constants);
		String += TEXT("(");
		const TCHAR* Separator = TEXT("");
		for (int32 Index = 0; Index < Operands.Num; ++Index)
		{
			String += Separator;
			Separator = TEXT(", ");
			PrintOperandOrValue(String, Constants[Operands.Index + Index]);
		}
		String += TEXT(")");
	}

	template <typename T>
	void PrintOperandOrValue(FString& String, TArray<TWriteBarrier<T>>& Operands)
	{
		String += TEXT("(");
		const TCHAR* Separator = TEXT("");
		for (TWriteBarrier<T>& Operand : Operands)
		{
			String += Separator;
			Separator = TEXT(", ");
			PrintOperandOrValue(String, Operand);
		}
		String += TEXT(")");
	}

	template <typename OpOrCaptures>
	FString TraceOperandsImpl(OpOrCaptures& Op, TArray<EOperandRole> RolesToPrint)
	{
		FString String;
		const TCHAR* Separator = TEXT("");
		Op.ForEachOperand([&](EOperandRole Role, auto& OperandOrValue, const TCHAR* Name) {
			if (RolesToPrint.Find(Role) != INDEX_NONE)
			{
				String += Separator;
				Separator = TEXT(", ");
				String.Append(Name).Append("=");
				PrintOperandOrValue(String, OperandOrValue);
			}
		});
		return String;
	}

	template <typename OpOrCaptures>
	FString TraceInputs(OpOrCaptures& Op)
	{
		return TraceOperandsImpl(Op, {EOperandRole::Use, EOperandRole::Immediate});
	}

	template <typename OpOrCaptures>
	FString TraceOutputs(OpOrCaptures& Op)
	{
		return TraceOperandsImpl(Op, {EOperandRole::UnifyDef, EOperandRole::ClobberDef});
	}

	FString TracePrefix(VProcedure* Procedure, VRestValue* CurrentEffectToken, EOpcode Opcode, uint32 BytecodeOffset, bool bLenient)
	{
		FString String;
		String += FString::Printf(TEXT("%p"), Procedure);
		String += FString::Printf(TEXT("#%u|"), BytecodeOffset);
		if (CurrentEffectToken)
		{
			String += TEXT("EffectToken=");
			String += CurrentEffectToken->ToString(Context, EValueStringFormat::CellsWithAddresses);
			String += TEXT("|");
		}
		if (bLenient)
		{
			String += TEXT("Lenient|");
		}
		String += ToString(Opcode);
		return String;
	}

	void BeginTrace()
	{
		SavedStateForTracing = State;
		if (!ShouldTrace(*State.Frame->Procedure))
		{
			return;
		}

		if (CVarTraceSingleStep.GetValueOnAnyThread())
		{
			getchar();
		}

		if (State.PC == &StopInterpreterSentry)
		{
			UE_LOGF(LogVerseVM, Display, "StoppingExecution, encountered StopInterpreterSentry");
			return;
		}

		if (State.PC == &ThrowRuntimeErrorSentry)
		{
			UE_LOGF(LogVerseVM, Display, "StoppingExecution, encountered ThrowRuntimeErrorSentry");
			return;
		}

		// Concurrent cache fills can change the opcode, so read it once.
		const EOpcode Opcode = State.PC->Opcode;
		ExecutionTrace = TEXT("StartingOpcode|");
		ExecutionTrace += TracePrefix(State.Frame->Procedure.Get(), &EffectToken, Opcode, State.Frame->Procedure->BytecodeOffset(*State.PC), false);
		ExecutionTrace += TEXT("(");

#define VISIT_OP(Name)                                                     \
	case EOpcode::Name:                                                    \
	{                                                                      \
		ExecutionTrace += TraceInputs(*static_cast<FOp##Name*>(State.PC)); \
		break;                                                             \
	}

		switch (Opcode)
		{
			VERSE_ENUM_OPS(VISIT_OP)
#undef VISIT_OP
		}

		ExecutionTrace += TEXT(")");
		UE_LOGF(LogVerseVM, Display, "%ls", *ExecutionTrace);
	}

	template <typename CaptureType>
	void BeginTrace(CaptureType& Captures, VBytecodeSuspension& Suspension)
	{
		if (!ShouldTrace(*State.Frame->Procedure))
		{
			return;
		}

		if (CVarTraceSingleStep.GetValueOnAnyThread())
		{
			getchar();
		}

		ExecutionTrace = TEXT("StartingOpcode|");
		ExecutionTrace += TracePrefix(Suspension.Procedure.Get(), nullptr, Suspension.Opcode, Suspension.BytecodeOffset, true);
		ExecutionTrace += TEXT("(");
		ExecutionTrace += TraceInputs(Captures);
		ExecutionTrace += TEXT(")");
		UE_LOGF(LogVerseVM, Display, "%ls", *ExecutionTrace);
	}

	void EndTrace(bool bSuspended, bool bFailed)
	{
		if (!ShouldTrace(*State.Frame->Procedure))
		{
			return;
		}

		FExecutionState CurrentState = State;
		State = SavedStateForTracing;

		FString Temp;

		// Concurrent cache fills can change the opcode, so read it once.
		const EOpcode Opcode = State.PC->Opcode;

#define VISIT_OP(Name)                                           \
	case EOpcode::Name:                                          \
	{                                                            \
		Temp = TraceOutputs(*static_cast<FOp##Name*>(State.PC)); \
		break;                                                   \
	}

		switch (Opcode)
		{
			VERSE_ENUM_OPS(VISIT_OP)
#undef VISIT_OP
		}

		ExecutionTrace = TEXT("EndingOpcode  |");
		ExecutionTrace += TracePrefix(State.Frame->Procedure.Get(), &EffectToken, Opcode, State.Frame->Procedure->BytecodeOffset(*State.PC), false);

		if (!Temp.IsEmpty())
		{
			ExecutionTrace += TEXT("|");
			ExecutionTrace += Temp;
		}

		if (bSuspended)
		{
			ExecutionTrace += TEXT("|Suspending");
		}

		if (bFailed)
		{
			ExecutionTrace += TEXT("|Failed");
		}

		UE_LOGF(LogVerseVM, Display, "%ls", *ExecutionTrace);

		State = CurrentState;
	}

	template <typename CaptureType>
	void EndTraceWithCaptures(CaptureType& Captures, VBytecodeSuspension& Suspension, bool bSuspended, bool bFailed)
	{
		if (!ShouldTrace(*State.Frame->Procedure))
		{
			return;
		}

		ExecutionTrace = TEXT("EndingOpcode  |");
		ExecutionTrace += TracePrefix(Suspension.Procedure.Get(), nullptr, Suspension.Opcode, Suspension.BytecodeOffset, true);
		ExecutionTrace += TEXT("|");
		ExecutionTrace += TraceOutputs(Captures);
		if (bSuspended)
		{
			ExecutionTrace += TEXT("|Suspending");
		}

		if (bFailed)
		{
			ExecutionTrace += TEXT("|Failed");
		}
		UE_LOGF(LogVerseVM, Display, "%ls", *ExecutionTrace);
	}

	static void AddSuspension(FAllocationContext Context, VSuspension*& SuspensionQueue, VSuspension* Suspension)
	{
		if (SuspensionQueue)
		{
			SuspensionQueue->Last().Next.Set(Context, Suspension);
		}
		else
		{
			SuspensionQueue = Suspension;
		}
	}

	static ECompares Unify(FRunningContext Context, FTrail& Trail, VValue Left, VValue Right, VSuspension*& SuspensionsToFire)
	{
		// The comparison returns equal if we encounter a placeholder
		return VValue::Equal(Context, Left, Right, [&](VValue LeftPlaceholder, VValue RightPlaceholder) {
			// Given how the interpreter is structured, we know these must be resolved
			// to placeholders. They can't be pointing to values or we should be using
			// the value they point to.
			checkSlow(!LeftPlaceholder.IsPlaceholder() || LeftPlaceholder.Follow().IsPlaceholder());
			checkSlow(!RightPlaceholder.IsPlaceholder() || RightPlaceholder.Follow().IsPlaceholder());

			if (LeftPlaceholder.IsPlaceholder())
			{
				if (RightPlaceholder.IsPlaceholder())
				{
					LeftPlaceholder.GetRootPlaceholder().Unify(Context, Trail, RightPlaceholder.GetRootPlaceholder());
				}
				else
				{
					AddSuspension(Context, SuspensionsToFire, LeftPlaceholder.GetRootPlaceholder().SetValue(Context, RightPlaceholder));
				}
			}
			else
			{
				AddSuspension(Context, SuspensionsToFire, RightPlaceholder.GetRootPlaceholder().SetValue(Context, LeftPlaceholder));
			}
		});
	}

	ECompares Unify(FTrail& Trail, VValue Left, VValue Right)
	{
		return Unify(Context, Trail, Left, Right, UnblockedSuspensionQueue);
	}

	V_FORCEINLINE static ECompares Unify(FRunningContext Context, FTrail& Trail, VRestValue& Left, VValue Right, VSuspension*& SuspensionsToFire)
	{
		// TODO: This needs to consider split depth eventually.
		if (LIKELY(Left.CanDefQuickly()))
		{
			Left.SetTrailed(Context, Trail, Right);
			return ECompares::Eq;
		}
		return Unify(Context, Trail, Left.Get(Context), Right, SuspensionsToFire);
	}

	V_FORCEINLINE ECompares Unify(FTrail& Trail, VRestValue& Left, VValue Right)
	{
		return Unify(Context, Trail, Left, Right, UnblockedSuspensionQueue);
	}

	V_FORCEINLINE ECompares Unify(FTrail& Trail, FValueOperand Left, FValueOperand Right)
	{
		if (Left.IsRegister())
		{
			return Unify(Trail, State.Frame->GetRegisters()[Left.AsRegister().Index], GetOperand(Right));
		}
		if (Right.IsRegister())
		{
			return Unify(Trail, State.Frame->GetRegisters()[Right.AsRegister().Index], GetOperand(Left));
		}
		return Unify(Trail, GetOperand(Left), GetOperand(Right));
	}

	V_FORCEINLINE static ECompares UnifyNonTrailed(FRunningContext Context, FTrail& Trail, VRestValue& Left, VValue Right, VSuspension*& SuspensionsToFire)
	{
		// TODO: This needs to consider split depth eventually.
		if (LIKELY(Left.CanDefQuickly()))
		{
			V_PGO_CALLSITE_FORCEINLINE Left.Set(Context, Right);
			return ECompares::Eq;
		}
		return Unify(Context, Trail, Left.Get(Context), Right, SuspensionsToFire);
	}

	V_FORCEINLINE ECompares UnifyNonTrailed(FTrail& Trail, VRestValue& Left, VValue Right)
	{
		return UnifyNonTrailed(Context, Trail, Left, Right, UnblockedSuspensionQueue);
	}

	ECompares Def(FTrail& Trail, const TWriteBarrier<VValue>& ResultSlot, VValue Value)
	{
		return Unify(Trail, GetOperand(ResultSlot), Value);
	}

	V_FORCEINLINE ECompares Def(FTrail& Trail, VRestValue& ResultSlot, VValue Value)
	{
		// Note: once `Move` no longer immediately follows `Reset`, this
		// `UnifyNonTrailed` will need to be `Unify`.
		return UnifyNonTrailed(Trail, ResultSlot, Value);
	}

	V_FORCEINLINE ECompares Def(FTrail& Trail, FRegisterIndex ResultSlot, VValue Value)
	{
		return Def(Trail, State.Frame->GetRegisters()[ResultSlot.Index], Value);
	}

	// Never used as an actual instruction operand- just for CallSetter to ignore a return value.
	V_FORCEINLINE ECompares Def(FTrail& Trail, VRestValue* ResultSlot, VValue Value)
	{
		if (ResultSlot)
		{
			return UnifyNonTrailed(Trail, *ResultSlot, Value);
		}
		else
		{
			return ECompares::Eq;
		}
	}

	template <bool bTrailed>
	V_FORCEINLINE static ECompares DefReturnSlotImpl(FRunningContext Context, FTrail& Trail, FReturnSlot& ReturnSlot, VValue Value, VSuspension*& SuspensionsToFire)
	{
		if (ReturnSlot.Kind == FReturnSlot::EReturnKind::RestValue)
		{
			if (ReturnSlot.RestValue)
			{
				if constexpr (bTrailed)
				{
					return Unify(Context, Trail, *ReturnSlot.RestValue, Value, SuspensionsToFire);
				}
				else
				{
					return UnifyNonTrailed(Context, Trail, *ReturnSlot.RestValue, Value, SuspensionsToFire);
				}
			}
			else
			{
				return ECompares::Eq;
			}
		}
		else
		{
			checkSlow(ReturnSlot.Kind == FReturnSlot::EReturnKind::Value);
			// If this ends up doing a placeholder unification, placeholder unifications are always trailed.
			return Unify(Context, Trail, ReturnSlot.Value.Get(), Value, SuspensionsToFire);
		}
	}

	ECompares DefReturnSlotTrailed(FTrail& Trail, FReturnSlot& ReturnSlot, VValue Value)
	{
		return DefReturnSlotImpl<true>(Context, Trail, ReturnSlot, Value, UnblockedSuspensionQueue);
	}

	ECompares DefReturnSlot(FTrail& Trail, FReturnSlot& ReturnSlot, VValue Value)
	{
		return DefReturnSlotImpl<false>(Context, Trail, ReturnSlot, Value, UnblockedSuspensionQueue);
	}

	// ValueForOp returns a reference for the value of the given operand.
	// This is overloaded for a `TWriteBarrier<VValue>&` or `FRegisterIndex`
	// parameter type to match the main loop and the suspension loop operand
	// types.
	V_FORCEINLINE TWriteBarrier<VValue>& ValueForOp(TWriteBarrier<VValue>& Op)
	{
		return Op;
	}
	V_FORCEINLINE VRestValue& ValueForOp(FRegisterIndex Op)
	{
		return State.Frame->GetRegisters()[Op.Index];
	}

	void BumpEffectEpoch()
	{
		EffectToken.Reset(0);
	}

	FOpResult::EKind FinishedExecutingFailureContextLeniently(
		VFailureContext& FailureContext,
		FOp* StartPC,
		FOp* EndPC,
		VValue NextEffectToken)
	{
		VFailureContext* ParentFailure = FailureContext.Parent.Get();

		FOpResult::EKind Result = FOpResult::Return;

		if (StartPC < EndPC)
		{
			VFrame* Frame = FailureContext.Frame.Get();

			// When we cloned the frame for lenient execution, we guarantee the caller info
			// isn't set because when this is done executing, it should not return to the
			// caller at the time of creation of the failure context. It should return back here.
			V_DIE_IF(Frame->CallerFrame || Frame->CallerPC);

			V_DIE_UNLESS(ParentFailure);

			FInterpreter Interpreter(
				Context,
				FExecutionState(StartPC, Frame),
				NextEffectToken,
				ParentFailure,
				FailureContext.Task.Get(),
				FailureContext.BatchedRefs.Get(),
				EndPC);
			Result = Interpreter.Execute(Context.GetStackPointer());
			if (Result == FOpResult::Error)
			{
				return Result;
			}
			if (Result != FOpResult::Fail)
			{
				ParentFailure->Trail.Exit(Context);
			}

			// TODO: We need to think through exactly what control flow inside
			// of the then/else of a failure context means. For example, then/else
			// can contain a break/return, but we might already be executing past
			// that then/else leniently. So we need to somehow find a way to transfer
			// control of the non-lenient execution. This likely means the below
			// def of the effect token isn't always right.

			// This can't fail.
			Unify(ParentFailure->Trail, FailureContext.DoneEffectToken, Interpreter.EffectToken.Get(Context));
		}
		else
		{
			// This can't fail.
			Unify(ParentFailure->Trail, FailureContext.DoneEffectToken, NextEffectToken);
		}

		if (ParentFailure && !ParentFailure->bFailed)
		{
			// We increment the suspension count for our parent failure
			// context when this failure context sees lenient execution.
			// So this is the decrement to balance that out that increment.
			return FinishedExecutingSuspensionIn(*ParentFailure);
		}
		return Result;
	}

	FOpResult::EKind FinishedExecutingSuspensionIn(VFailureContext& FailureContext)
	{
		// This is reachable because lenient instructions in a fast failure context will run this
		// after unblocking code that might cause a then/else to run which might cause an outer
		// failure context to fail. Below, the unification of X with zero causes the inner fast-failure
		// if to unblock, which causes the outer if to fail. After that chain reaction from unblocking
		// the suspension, we call this function.
		//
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
		if (FailureContext.bFailed)
		{
			return FOpResult::Fail;
		}

		V_DIE_IF(FailureContext.bFailed);

		V_DIE_UNLESS(FailureContext.SuspensionCount);
		uint32 RemainingCount = --FailureContext.SuspensionCount;
		if (RemainingCount)
		{
			return FOpResult::Return;
		}

		if (LIKELY(!FailureContext.bExecutedEndFailureContextOpcode))
		{
			return FOpResult::Return;
		}

		FailureContext.FinishedExecuting(Context);
		FOp* StartPC = FailureContext.ThenPC;
		FOp* EndPC = FailureContext.DonePC;
		// Since we finished executing all suspensions in this failure context without failure, we can now commit the transaction
		VValue NextEffectToken = FailureContext.BeforeThenEffectToken.Get(Context);
		if (NextEffectToken.IsPlaceholder())
		{
			VValue NewNextEffectToken = VValue::Placeholder(VPlaceholder::New(Context, 0));
			DoTransactionActionWhenEffectTokenIsConcrete<TransactAction::Commit>(FailureContext, *FailureContext.Task, FailureContext.BatchedRefs.Get(), NextEffectToken, NewNextEffectToken);
			NextEffectToken = NewNextEffectToken;
		}
		else
		{
			FailureContext.Transaction.Commit(Context);
		}

		return FinishedExecutingFailureContextLeniently(FailureContext, StartPC, EndPC, NextEffectToken);
	}

	FOpResult::EKind Fail()
	{
#if DO_GUARD_SLOW
		if (NumUnescapedFailureContexts)
		{
			V_DIE_IF(_FailureContext->SuspensionCount);
			V_DIE_IF(_FailureContext->bExecutedEndFailureContextOpcode);
		}
#endif
		// This doesn't escape the failure context.
		return Fail(*_FailureContext);
	}

	FOpResult::EKind Fail(VFailureContext& FailureContext)
	{
		if (FailureContext.bFailed)
		{
			// Fail() can be called more than once when CallNativeFunction()
			// calls back into the VM, which then triggers a failure using the
			// same FailureContext.
			// FailureContext.bFailed is set to true by VFailureContext::Fail(),
			// so we early out here if it is already set.
			return FOpResult::Return;
		}

		V_DIE_UNLESS(Task == FailureContext.Task.Get());

		FailureContext.Fail(Context);
		FailureContext.FinishedExecuting(Context);

		if (LIKELY(!FailureContext.bExecutedEndFailureContextOpcode))
		{
			return FOpResult::Return;
		}

		FOp* StartPC = FailureContext.FailurePC;
		FOp* EndPC = FailureContext.DonePC;
		VValue NextEffectToken = FailureContext.IncomingEffectToken.Get();

		return FinishedExecutingFailureContextLeniently(FailureContext, StartPC, EndPC, NextEffectToken);
	}

	// Returns true if unwinding succeeded. False if we are trying to unwind past
	// the outermost frame of this Interpreter instance.
	bool UnwindIfNeeded()
	{
		if (NumUnescapedFailureContexts)
		{
			// When we suspend in a failure context, we escape that failure context.
			// When we unblock a suspension, we also escape all unescaped failure contexts
			// at the top of the stack.
			//
			// So, if we make it here after encountering failure, it means we could only
			// have failed in a non-lenient context, so therefore, we could only have failed
			// at the top-most failure context.
#if DO_GUARD_SLOW
			{
				VFailureContext* FailureContext = _FailureContext->Parent.Get();
				for (uint32 I = 0; I < NumUnescapedFailureContexts - 1; ++I)
				{
					V_DIE_IF(FailureContext->bFailed);
					FailureContext = FailureContext->Parent.Get();
				}
			}
#endif

			if (_FailureContext->bFailed)
			{
				PushReusableFailureContext();
				// SavedStackPointer is stale once the failure context has ended.
				V_DIE_IF(_FailureContext->bExecutedEndFailureContextOpcode);
				Context.PopStackFramesTo(_FailureContext->SavedStackPointer);
				State = FExecutionState(_FailureContext->FailurePC, _FailureContext->Frame.Get());
				EffectToken.Set(Context, _FailureContext->IncomingEffectToken.Get());
				_FailureContext = _FailureContext->Parent.Get();
			}

			return true;
		}

		if (!FailureContext()->bFailed)
		{
			return true;
		}

		VFailureContext* FailedContext = FailureContext();
		while (true)
		{
			if (FailedContext == OutermostFailureContext)
			{
				return false;
			}

			VFailureContext* Parent = FailedContext->Parent.Get();
			if (!Parent->bFailed)
			{
				break;
			}
			FailedContext = Parent;
		}

		V_DIE_IF(FailedContext->bExecutedEndFailureContextOpcode);
		Context.PopStackFramesTo(FailedContext->SavedStackPointer);
		State = FExecutionState(FailedContext->FailurePC, FailedContext->Frame.Get());
		_FailureContext = FailedContext->Parent.Get();
		EffectToken.Set(Context, FailedContext->IncomingEffectToken.Get());

		return true;
	}

	template <typename ReturnSlotType>
	void Suspend(VTask& SuspendingTask, ReturnSlotType ResumeSlot)
	{
		SuspendingTask.Suspend(Context);
		SuspendingTask.ResumeSlot.SetTransactionally(Context, ResumeSlot);
	}

	// Returns FOpResult::Return if yielding succeeded, or FOpResult::Yield if we
	// are trying to yield past the outermost frame of this Interpreter instance.
	// Returns FOpResult::Error if the transaction has aborted.
	FOpResult::EKind YieldIfNeeded(FOp* NextPC)
	{
		while (true)
		{
			if (Task->bRunning)
			{
				// The task is still active or already unwinding.
				if (Task->Phase != VTask::EPhase::CancelStarted)
				{
					return FOpResult::Return;
				}

				FOpResult::EKind CancelResult = Task->CancelChildren(Context);
				if (CancelResult == FOpResult::Return)
				{
					return BeginUnwind(NextPC);
				}
				if (CancelResult == FOpResult::Error)
				{
					return FOpResult::Error;
				}

				Task->Suspend(Context);
			}
			else
			{
				if (Task->Phase == VTask::EPhase::CancelRequested)
				{
					Task->SetPhaseTransactionally(Context, VTask::EPhase::CancelStarted);
					FOpResult::EKind CancelResult = Task->CancelChildren(Context);
					if (CancelResult == FOpResult::Return)
					{
						Task->Resume(Context);
						return BeginUnwind(NextPC);
					}
					if (CancelResult == FOpResult::Error)
					{
						return FOpResult::Error;
					}
				}
			}

			VTask* SuspendedTask = Task;

			// Save the current state for when the task is resumed.
			V_DIE_IF(State.Frame->IsStackFrame());
			SuspendedTask->SetResumePCTransactionally(Context, NextPC);
			SuspendedTask->ResumeFrame.SetTransactionally(Context, static_cast<VHeapFrame*>(State.Frame));

			// Switch back to the task that started or resumed this one.
			State = FExecutionState(SuspendedTask->YieldPC, SuspendedTask->YieldFrame.Get());
			Task = SuspendedTask->YieldTask.Get();

			// Detach the task from the stack.
			SuspendedTask->SetYieldPCTransactionally(Context, &StopInterpreterSentry);
			SuspendedTask->YieldFrame.SetTransactionally(Context, VHeapFrame::GlobalEmptyFrame.Get());
			SuspendedTask->YieldTask.ResetTransactionally(Context);

			if (SuspendedTask == OutermostTask)
			{
				return FOpResult::Yield;
			}

			NextPC = State.PC;
		}
	}

	// Jump from PC to its associated unwind label, in the current function or some transitive caller.
	// There must always be some unwind label, because unwinding always terminates at EndTask.
	// Returns FOpResult::Error if a native defer aborted the transaction.
	FOpResult::EKind BeginUnwind(FOp* PC)
	{
		V_DIE_UNLESS(Task->bRunning);

		Task->SetPhaseTransactionally(Context, VTask::EPhase::CancelUnwind);
		FOpResult::EKind DeferResult = Task->ExecNativeDefer(Context);
		if (DeferResult == FOpResult::Error)
		{
			return FOpResult::Error;
		}

		for (VFrame* Frame = State.Frame; Frame != nullptr; PC = Frame->CallerPC, Frame = Frame->CallerFrame)
		{
			VProcedure* Procedure = Frame->Procedure.Get();
			int32 Offset = Procedure->BytecodeOffset(PC);

			for (
				FUnwindEdge* UnwindEdge = Procedure->GetUnwindEdgesBegin();
				UnwindEdge != Procedure->GetUnwindEdgesEnd() && UnwindEdge->Begin < Offset;
				++UnwindEdge)
			{
				if (Offset <= UnwindEdge->End)
				{
					State = FExecutionState(UnwindEdge->OnUnwind.GetLabeledPC(), Frame);
					return FOpResult::Return;
				}
			}
		}

		VERSE_UNREACHABLE();
	}

	enum class TransactAction
	{
		Start,
		Commit
	};

	template <TransactAction Action>
	void DoTransactionActionWhenEffectTokenIsConcrete(VFailureContext& FailureContext, VTask& TaskContext, VBatchedRefs* BatchedRefsContext, VValue IncomingEffectToken, VValue NextEffectToken)
	{
		VLambdaSuspension& Suspension = VLambdaSuspension::New(
			Context, FailureContext, TaskContext, BatchedRefsContext,
			[](FRunningContext TheContext, VLambdaSuspension& LambdaSuspension, VSuspension*& SuspensionsToFire) {
				if constexpr (Action == TransactAction::Start)
				{
					LambdaSuspension.FailureContext->Transaction.Start(TheContext);
				}
				else
				{
					LambdaSuspension.FailureContext->Transaction.Commit(TheContext);
				}
				VValue NextEffectToken = LambdaSuspension.Args()[0].Get();
				FInterpreter::Unify(TheContext, LambdaSuspension.FailureContext->Parent->Trail, NextEffectToken, VValue::EffectDoneMarker(), SuspensionsToFire);
			},
			NextEffectToken);

		IncomingEffectToken.EnqueueSuspension(Context, Suspension);
	}

	// Macros to be used both directly in the interpreter loops and impl functions.
	// Parameterized over the implementation of ENQUEUE_SUSPENSION, FAIL, and YIELD.

#define REQUIRE_CONCRETE(Value)          \
	if (UNLIKELY(Value.IsPlaceholder())) \
	{                                    \
		ENQUEUE_SUSPENSION(Value);       \
	}

#define DEF(Result, Value) \
	DEF_RESULT_HELPER(Def(_FailureContext->Trail, Result, Value))

#define UNIFY(Left, Right) \
	DEF_RESULT_HELPER(Unify(_FailureContext->Trail, Left, Right))

#define UNIFY_NON_TRAILED(Left, Right) \
	DEF_RESULT_HELPER(UnifyNonTrailed(_FailureContext->Trail, Left, Right))

#define DEF_RESULT_HELPER(Result)             \
	switch (Result)                           \
	{                                         \
		case ECompares::Eq:                   \
			break;                            \
		case ECompares::Neq:                  \
			FAIL();                           \
		case ECompares::Undecidable:          \
			V_DIE("Undecidable unification"); \
		case ECompares::RuntimeError:         \
			RUNTIME_ERROR();                  \
		default:                              \
			VERSE_UNREACHABLE();              \
	}

#define OP_RESULT_HELPER(Result)                  \
	if (!Result.IsReturn())                       \
	{                                             \
		if (Result.Kind == FOpResult::Block)      \
		{                                         \
			check(Result.Value.IsPlaceholder());  \
			ENQUEUE_SUSPENSION(Result.Value);     \
		}                                         \
		else if (Result.Kind == FOpResult::Fail)  \
		{                                         \
			FAIL();                               \
		}                                         \
		else if (Result.Kind == FOpResult::Yield) \
		{                                         \
			YIELD();                              \
		}                                         \
		else if (Result.Kind == FOpResult::Error) \
		{                                         \
			RUNTIME_ERROR(Result.Value);          \
		}                                         \
		else                                      \
		{                                         \
			VERSE_UNREACHABLE();                  \
		}                                         \
	}

	// Macro definitions to be used in impl functions.

#define ENQUEUE_SUSPENSION(Value) \
	return FOpResult              \
	{                             \
		FOpResult::Block, Value   \
	}

#define FAIL()          \
	return FOpResult    \
	{                   \
		FOpResult::Fail \
	}

#define YIELD()          \
	return FOpResult     \
	{                    \
		FOpResult::Yield \
	}

#define RUNTIME_ERROR(Value)    \
	return FOpResult            \
	{                           \
		FOpResult::Error, Value \
	}

#define RAISE_RUNTIME_ERROR_CODE(Context, Diagnostic)                                           \
	const Verse::SRuntimeDiagnosticInfo& DiagnosticInfo = GetRuntimeDiagnosticInfo(Diagnostic); \
	Context.RaiseVerseRuntimeError(Diagnostic, FText::FromString(DiagnosticInfo.Description));

#define RAISE_RUNTIME_ERROR_FORMAT(Context, Diagnostic, FormatString, ...) \
	Context.RaiseVerseRuntimeError(Diagnostic, FText::FromString(FString::Printf(FormatString, ##__VA_ARGS__)));

	template <typename Token>
	V_FORCEINLINE VFastFailureContext& UpdateIndicatorForSuspend(FTrail& Trail, Token LeniencyIndicator, FOp* OnFailure)
	{
		VValue LeniencyIndicatorValue = GetOperand(LeniencyIndicator);
		if constexpr (std::is_same_v<Token, FRegisterIndex>)
		{
			VFastFailureContext* FastContext;
			if (!LeniencyIndicatorValue.IsPlaceholder())
			{
				FastContext = &LeniencyIndicatorValue.StaticCast<VFastFailureContext>();
			}
			else
			{
				FastContext = &VFastFailureContext::New(Context);
				FastContext->BatchedRefs.Set(Context, BatchedRefs);
				FastContext->IncomingEffectToken.Set(Context, EffectToken.Get(Context));
			}
			FastContext->Suspensions++;
			checkSlow(!FastContext->FailurePC || FastContext->FailurePC == OnFailure);
			FastContext->FailurePC = OnFailure;
			UnifyNonTrailed(Trail, State.Registers[LeniencyIndicator.Index], VValue(*FastContext));
			return *FastContext;
		}
		else
		{
			VFastFailureContext& FastContext = LeniencyIndicatorValue.StaticCast<VFastFailureContext>();
			FastContext.Suspensions++;
			return FastContext;
		}
	}

	template <typename OpType>
	V_FORCEINLINE FOpResult SuspendOnLeniencyIndicator(OpType& Op, VValue ToSuspendOn)
	{
		UpdateIndicatorForSuspend(_FailureContext->Trail, Op.LeniencyIndicator, Op.OnFailure.GetLabeledPC());
		ENQUEUE_SUSPENSION(ToSuspendOn);
	}

	template <typename OpType, typename Exec, typename LVal, typename RVal>
	V_FORCEINLINE FOpResult FastFailHelper(OpType& Op, FOp*& NextPC, LVal VLhs, RVal VRhs, Exec F)
	{
		VValue Lhs = GetOperand(VLhs);
		if (UNLIKELY(Lhs.IsPlaceholder()))
		{
			return SuspendOnLeniencyIndicator(Op, Lhs);
		}
		VValue Rhs = GetOperand(VRhs);
		if (UNLIKELY(Rhs.IsPlaceholder()))
		{
			return SuspendOnLeniencyIndicator(Op, Rhs);
		}

		FOpResult Ret = F(Lhs, Rhs);
		if (Ret.Kind != FOpResult::Fail)
		{
			if constexpr (HasDest<OpType>::value)
			{
				DEF(Op.Dest, Ret.Value);
			}
		}
		else
		{
			NextPC = Op.OnFailure.GetLabeledPC();

			if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
			{
				VFastFailureContext& FastFailureContext = LeniencyIndicator.StaticCast<VFastFailureContext>();
				FastFailureContext.bFailed = true;

				if constexpr (std::is_base_of_v<FOp, OpType>) // We're a normal, non-suspension, op.
				{
					checkSlow(!FastFailureContext.FailurePC || FastFailureContext.FailurePC == Op.OnFailure.GetLabeledPC());
					FastFailureContext.FailurePC = Op.OnFailure.GetLabeledPC();

					if (FastFailureContext.DidExecuteEndFastFailureContext())
					{
						// We can only get here, I think (I hope?), when we are resuming an inner fast failure
						// context's then/else leniently. We are in a nested interpreter instance because we're
						// running normal interpreter code but within a fast failure context that already ran its
						// EndFastFailureContext opcode. In such a case, we should run our else, and then bail out
						// of the inner interpreter loop, since its execution was limited to be within a then or else.
						FOpResult Result = ExecuteFastFailureThenOrElseLeniently(FastFailureContext);
						if (Result.Kind == FOpResult::Error)
						{
							return Result;
						}
						NextPC = &StopInterpreterSentry;
					}
				}
			}
		}
		return FOpResult{FOpResult::Return};
	}

	V_FORCEINLINE FOpResult ExecuteFastFailureThenOrElseLeniently(VFastFailureContext& FastFailureContext)
	{
		FOp* NextPC = FastFailureContext.bFailed ? FastFailureContext.FailurePC : FastFailureContext.ThenPC;
		VFailureContext* EnclosingFailureContext = FastFailureContext.EnclosingFailureContext.Get();
		if (NextPC < FastFailureContext.DonePC)
		{
			FInterpreter Interpreter(
				Context,
				FExecutionState(NextPC, FastFailureContext.LenientFrame.Get()),
				// Because we don't allow <writes> in a fast failure context, it's OK to use this effect token both for the then/else.
				FastFailureContext.IncomingEffectToken.Get(Context),
				EnclosingFailureContext,
				Task,
				FastFailureContext.BatchedRefs.Get(),
				FastFailureContext.DonePC);
			FOpResult::EKind Result = Interpreter.Execute(Context.GetStackPointer());
			if (Result == FOpResult::Error)
			{
				return FOpResult{FOpResult::Error};
			}

			if (Result != FOpResult::Fail)
			{
				EnclosingFailureContext->Trail.Exit(Context);
			}

			// This can't fail.
			Unify(EnclosingFailureContext->Trail, FastFailureContext.DoneEffectToken, Interpreter.EffectToken.Get(Context));
		}
		else
		{
			// This can't fail.
			Unify(EnclosingFailureContext->Trail, FastFailureContext.DoneEffectToken, FastFailureContext.IncomingEffectToken.Get(Context));
		}

		// Now that we have executed, unblock our parent, if any.
		// And, if we were the last thing blocking the parent, recursively run it as well.
		if (VFastFailureContext* Parent = FastFailureContext.Parent.Get();
			Parent
			&& !Parent->bFailed
			&& --Parent->Suspensions == 0
			&& Parent->DidExecuteEndFastFailureContext())
		{
			[[clang::musttail]] return ExecuteFastFailureThenOrElseLeniently(*FastFailureContext.Parent);
		}

		return FOpResult{FOpResult::Return};
	}

	template <typename OpType, typename Exec>
	V_FORCEINLINE FOpResult FastFailSuspensionHelper(OpType& Op, Exec F)
	{
		VValue LeniencyIndicator = Op.LeniencyIndicator.Get();
		checkSlow(!LeniencyIndicator.IsPlaceholder());
		VFastFailureContext& FastFailContext = LeniencyIndicator.StaticCast<VFastFailureContext>();
		if (FastFailContext.bFailed)
		{
			return FOpResult{FOpResult::Return};
		}

		FOp* NextPC = nullptr;
		FOpResult Ret = F(Op, NextPC);
		if (Ret.Kind == FOpResult::Block)
		{
			return Ret;
		}

		// If we failed, run the if's else.
		if (FastFailContext.bFailed)
		{
			return ExecuteFastFailureThenOrElseLeniently(FastFailContext);
		}

		V_DIE_UNLESS(FastFailContext.Suspensions > 0);
		// If we ran our last suspension and the failure context finished running, run the if's then.
		if (--FastFailContext.Suspensions == 0 && FastFailContext.DidExecuteEndFastFailureContext())
		{
			return ExecuteFastFailureThenOrElseLeniently(FastFailContext);
		}

		return FOpResult{FOpResult::Return};
	}

	VRational& PrepareRationalSourceHelper(VValue& Source)
	{
		if (VRational* RationalSource = Source.DynamicCast<VRational>())
		{
			return *RationalSource;
		}

		V_DIE_UNLESS_MSG(Source.IsInt(), "Unsupported operands were passed to a Rational operation!");

		return VRational::New(Context, Source.AsInt(), VInt(Context, 1));
	}

	template <typename OpType>
	FOpResult AddImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsInt() && RightSource.IsInt())
		{
			DEF(Op.Dest, VInt::Add(Context, LeftSource.AsInt(), RightSource.AsInt()));
		}
		else if (LeftSource.IsFloat() && RightSource.IsFloat())
		{
			DEF(Op.Dest, LeftSource.AsFloat() + RightSource.AsFloat());
		}
		else if (LeftSource.IsCellOfType<VRational>() || RightSource.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(LeftSource);
			VRational& RightRational = PrepareRationalSourceHelper(RightSource);

			DEF(Op.Dest, VRational::Add(Context, LeftRational, RightRational).StaticCast<VCell>());
		}
		else if (LeftSource.IsCellOfType<VArrayBase>() && RightSource.IsCellOfType<VArrayBase>())
		{
			// Array concatenation.
			VArrayBase& LeftArray = LeftSource.StaticCast<VArrayBase>();
			VArrayBase& RightArray = RightSource.StaticCast<VArrayBase>();

			DEF(Op.Dest, VArray::Concat(Context, LeftArray, RightArray));
		}
		else if (LeftSource.IsFalse())
		{
			DEF(Op.Dest, RightSource);
		}
		else if (RightSource.IsFalse())
		{
			DEF(Op.Dest, LeftSource);
		}
		else
		{
			auto LeftString = LeftSource.ToString(Context, EValueStringFormat::VerseSyntax);
			auto RightString = RightSource.ToString(Context, EValueStringFormat::VerseSyntax);
			V_DIE("Unsupported operands %s and %s were passed to a `Add` operation!", ToCStr(LeftString), ToCStr(RightString));
		}

		return {FOpResult::Return};
	}

	// TODO: Add the ability for bytecode instructions to have optional arguments so instead of having this bytecode
	//		 we can just have 'Add' which can take a boolean telling it whether the result should be mutable.
	template <typename OpType>
	FOpResult MutableAddImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsCellOfType<VArrayBase>() && RightSource.IsCellOfType<VArrayBase>())
		{
			// Array concatenation.
			VArrayBase& LeftArray = LeftSource.StaticCast<VArrayBase>();
			VArrayBase& RightArray = RightSource.StaticCast<VArrayBase>();

			DEF(Op.Dest, VMutableArray::Concat(Context, LeftArray, RightArray));
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `MutableAdd` operation!");
		}

		return {FOpResult::Return};
	}

	FOpResult CanFastAppendToArrayFastFailImplHelper(VValue Ref, VValue MaybeMutableArray)
	{
		// We can do a fast += on a var array if it's a plain non-native Verse array.
		// We don't support accessors or domain functions for vars.
		if (VRef* RealRef = Ref.DynamicCast<VRef>())
		{
			if (RealRef->GetDomain())
			{
				return FOpResult{FOpResult::Fail};
			}
		}
		else
		{
			// Right now, accessors and native refs don't have callable domains. This
			// code will have to change if we grant them those capabilities.

			// Also, note that code path for appending to an array in a struct field will pass
			// in the empty VValue (VValue()) to this code path for Ref.
		}

		if (MaybeMutableArray.IsCellOfType<VMutableArray>())
		{
			return FOpResult{FOpResult::Return};
		}
		return FOpResult{FOpResult::Fail};
	}

	template <typename OpType>
	FOpResult FastAppendToArrayImpl(OpType& Op, FOp*& NextPC, VValue IncomingEffectToken)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		VArrayBase* Right = RightSource.DynamicCast<VArrayBase>();
		V_DIE_UNLESS(Right);
		VMutableArray& MutableArray = LeftSource.StaticCast<VMutableArray>();
		// This is needed for live variables to work. The very first write into an array in a transaction
		// will upgrade it to be VValue backed. This is because when you do await{Array}, we non-transactionally
		// upgrade the array to be VValue backed. Because it's non-transactional, this doesn't play well with
		// transactional updates. There are situations where we could end up with a stale VBuffer in the array
		// after the transaction aborts. Therefore, all transactional writes must see the same VValue backed
		// array that the await sees.
		//
		// This isn't a fundamental limitation, and we should lift it at some point. But for now, this is the
		// most expedient path to get to correctly working code.
		{
			AUTORTFM_SANITIZER_DISABLE_SCOPE();
			MutableArray.ConvertDataToVValues<EWriteMode::NonTransactional>(Context);
		}
		for (uint32 Num = Right->Num(), I = 0; I < Num; ++I)
		{
			VValue MeltedValue = VValue::Melt(Context, Right->GetValue(I));
			if (MeltedValue.IsPlaceholder())
			{
				AUTORTFM_SANITIZER_DISABLE_SCOPE();
				// This doesn't need to be transactional because the first AddValueTransactionally will
				// already have already changed the length transactionally.
				MutableArray.Truncate(I);
				REQUIRE_CONCRETE(MeltedValue);
				VERSE_UNREACHABLE();
			}
			MutableArray.AddValueTransactionally(Context, MeltedValue);
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult SubImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsInt() && RightSource.IsInt())
		{
			DEF(Op.Dest, VInt::Sub(Context, LeftSource.AsInt(), RightSource.AsInt()));
		}
		else if (LeftSource.IsFloat() && RightSource.IsFloat())
		{
			DEF(Op.Dest, LeftSource.AsFloat() - RightSource.AsFloat());
		}
		else if (LeftSource.IsCellOfType<VRational>() || RightSource.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(LeftSource);
			VRational& RightRational = PrepareRationalSourceHelper(RightSource);

			DEF(Op.Dest, VRational::Sub(Context, LeftRational, RightRational).StaticCast<VCell>());
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Sub` operation!");
		}

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult MulImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsInt())
		{
			if (RightSource.IsInt())
			{
				DEF(Op.Dest, VInt::Mul(Context, LeftSource.AsInt(), RightSource.AsInt()));
				return {FOpResult::Return};
			}
			else if (RightSource.IsFloat())
			{
				DEF(Op.Dest, LeftSource.AsInt().ConvertToFloat() * RightSource.AsFloat());
				return {FOpResult::Return};
			}
		}
		else if (LeftSource.IsFloat())
		{
			if (RightSource.IsInt())
			{
				DEF(Op.Dest, LeftSource.AsFloat() * RightSource.AsInt().ConvertToFloat());
				return {FOpResult::Return};
			}
			else if (RightSource.IsFloat())
			{
				DEF(Op.Dest, LeftSource.AsFloat() * RightSource.AsFloat());
				return {FOpResult::Return};
			}
		}

		if (LeftSource.IsCellOfType<VRational>() || RightSource.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(LeftSource);
			VRational& RightRational = PrepareRationalSourceHelper(RightSource);

			DEF(Op.Dest, VRational::Mul(Context, LeftRational, RightRational).StaticCast<VCell>());
			return {FOpResult::Return};
		}

		V_DIE("Unsupported operands were passed to a `Mul` operation!");
	}

	template <typename OpType>
	FOpResult DivImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsInt() && RightSource.IsInt())
		{
			if (RightSource.AsInt().IsZero())
			{
				FAIL();
			}

			DEF(Op.Dest, VRational::NewInlined(Context, LeftSource.AsInt(), RightSource.AsInt()).StaticCast<VCell>());
		}
		else if (LeftSource.IsFloat() && RightSource.IsFloat())
		{
			DEF(Op.Dest, LeftSource.AsFloat() / RightSource.AsFloat());
		}
		else if (LeftSource.IsCellOfType<VRational>() || RightSource.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(LeftSource);
			VRational& RightRational = PrepareRationalSourceHelper(RightSource);
			if (RightRational.IsZero())
			{
				FAIL();
			}

			DEF(Op.Dest, VRational::Div(Context, LeftRational, RightRational).StaticCast<VCell>());
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Div` operation!");
		}

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult ModImpl(OpType& Op)
	{
		VValue LeftSource = GetOperand(Op.LeftSource);
		VValue RightSource = GetOperand(Op.RightSource);
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);

		if (LeftSource.IsInt() && RightSource.IsInt())
		{
			if (RightSource.AsInt().IsZero())
			{
				FAIL();
			}

			DEF(Op.Dest, VInt::Mod(Context, LeftSource.AsInt(), RightSource.AsInt()));
		}
		// TODO: VRational could support Mod in limited circumstances
		else
		{
			V_DIE("Unsupported operands were passed to a `Mod` operation!");
		}

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NegImpl(OpType& Op)
	{
		VValue Source = GetOperand(Op.Source);
		REQUIRE_CONCRETE(Source);

		if (Source.IsInt())
		{
			DEF(Op.Dest, VInt::Neg(Context, Source.AsInt()));
		}
		else if (Source.IsFloat())
		{
			DEF(Op.Dest, -(Source.AsFloat()));
		}
		else if (Source.IsCellOfType<VRational>())
		{
			DEF(Op.Dest, VRational::Neg(Context, Source.StaticCast<VRational>()));
		}
		else
		{
			V_DIE("Unimplemented type passed to VM `Neg` operation");
		}

		return {FOpResult::Return};
	}

	FOpResult QueryImplHelper(VValue Source)
	{
		if (Source.ExtractCell() == GlobalFalsePtr.Get())
		{
			return FOpResult{FOpResult::Fail};
		}
		else if (VOption* Option = Source.DynamicCast<VOption>()) // True = VOption(VFalse), which is handled by this case
		{
			return FOpResult{FOpResult::Return, Option->GetValue()};
		}
		else if (!Source.IsUObject())
		{
			V_DIE("Unimplemented type passed to VM `Query` operation");
		}

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult QueryImpl(OpType& Op)
	{
		VValue Source = GetOperand(Op.Source);
		REQUIRE_CONCRETE(Source);
		FOpResult Value = QueryImplHelper(Source);

		if (Value.IsReturn())
		{
			DEF(Op.Dest, Value.Value);
			return {FOpResult::Return};
		}

		FAIL();
	}

	template <typename OpType>
	FOpResult MapKeyImpl(OpType& Op)
	{
		VValue Map = GetOperand(Op.Map);
		VValue Index = GetOperand(Op.Index);
		REQUIRE_CONCRETE(Map);
		REQUIRE_CONCRETE(Index);

		if (Map.IsCellOfType<VMapBase>() && Index.IsInt())
		{
			DEF(Op.Dest, Map.StaticCast<VMapBase>().GetKey(Index.AsInt32()));
		}
		else
		{
			V_DIE("Unimplemented type passed to VM `MapKey` operation!");
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult MapValueImpl(OpType& Op)
	{
		VValue Map = GetOperand(Op.Map);
		VValue Index = GetOperand(Op.Index);
		REQUIRE_CONCRETE(Map);
		REQUIRE_CONCRETE(Index);

		if (Map.IsCellOfType<VMapBase>() && Index.IsInt())
		{
			DEF(Op.Dest, Map.StaticCast<VMapBase>().GetValue(Index.AsInt32()));
		}
		else
		{
			V_DIE("Unimplemented type passed to VM `MapValue` operation!");
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LengthImpl(OpType& Op)
	{
		VValue Container = GetOperand(Op.Container);
		// We need this to be concrete before we can attempt to get its size, even if the values in the container
		// might be placeholders.
		REQUIRE_CONCRETE(Container);

		// Handle ref types that arrive when the codegen skips Freeze for .Length.
		if constexpr (std::is_same_v<OpType, FOpLengthWithEffects> || std::is_same_v<OpType, FLengthWithEffectsSuspensionCaptures>)
		{
			if (VRef* Ref = Container.DynamicCast<VRef>())
			{
				Container = Ref->Get(Context);
			}
			else if (VNativeRef* NativeRef = Container.DynamicCast<VNativeRef>())
			{
				FOpResult Result = NativeRef->GetLength(Context);
				if (Result.Kind != FOpResult::Return)
				{
					return Result;
				}
				DEF(Op.Dest, Result.Value);
				return {FOpResult::Return};
			}
		}

		if (const VArrayBase* Array = Container.DynamicCast<VArrayBase>())
		{
			DEF(Op.Dest, VInt{static_cast<int32>(Array->Num())});
		}
		else if (const VMapBase* Map = Container.DynamicCast<VMapBase>())
		{
			// The `.Length` fast path skips Freeze, which is what registers an awaiting task on a mutable
			// map's key set. Register here instead, since adding or removing a key changes the length
			if (Task->AwaitPC)
			{
				if (VMutableMap* MutableMap = Container.DynamicCast<VMutableMap>())
				{
					MutableMap->AddKeySetAwaitTask(Context, *Task);
				}
			}
			DEF(Op.Dest, VInt{static_cast<int32>(Map->Num())});
		}
		else if (Container.IsFalse())
		{
			DEF(Op.Dest, VInt{0});
		}
		else
		{
			V_DIE("Unsupported container type passed!");
		}

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LengthWithEffectsImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		REQUIRE_CONCRETE(IncomingEffectToken);
		return LengthImpl(Op);
	}

	// TODO (SOL-5813) : Optimize melt to start at the value it suspended on rather
	// than re-doing the entire melt Op again which is what we do currently.
	//
	// When we implement FOX we need to examine whether this should thread effects
	// Currently we leave it un-ordered as we use it in conjunction with `InitializeVar`
	// for class construction which doesn't want to suspend on the effect token.
	template <typename OpType>
	FOpResult MeltImpl(OpType& Op)
	{
		VValue Value = GetOperand(Op.Value);
		VValue Result = VValue::Melt(Context, Value);
		REQUIRE_CONCRETE(Result);
		DEF(Op.Dest, Result);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult FreezeImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		VValue Value = GetOperand(Op.Value);
		REQUIRE_CONCRETE(Value);
		if (VAccessorRef* AccessorRef = Value.DynamicCast<VAccessorRef>())
		{
			return CallGetter(Op, *AccessorRef, NextPC, IncomingEffectToken);
		}
		else
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			FOpResult Result = VValue::Freeze(Context, Value, Task);
			if (Result.IsReturn())
			{
				DEF(Op.Dest, Result.Value);
			}
			return Result.Kind;
		}
	}

	template <typename OpType>
	FOpResult FreezeIfAccessorImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		VValue Value = GetOperand(Op.Value);
		REQUIRE_CONCRETE(Value);
		if (VAccessorRef* AccessorRef = Value.DynamicCast<VAccessorRef>())
		{
			return CallGetter(Op, *AccessorRef, NextPC, IncomingEffectToken);
		}
		DEF(Op.Dest, Value);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult RefGetImpl(OpType& Op, FOp*& NextPC, VValue IncomingEffectToken)
	{
		VValue RefValue = GetOperand(Op.Ref);
		REQUIRE_CONCRETE(RefValue);
		VValue Result;
		if (VRef* Ref = RefValue.DynamicCast<VRef>())
		{
			if (Task->AwaitPC)
			{
				Ref->AddAwaitTask(Context, *Task);
			}
			Result = Ref->Get(Context);
		}
		else if (VNativeRef* NativeRef = RefValue.DynamicCast<VNativeRef>())
		{
			Result = *NativeRef;
		}
		else if (VAccessorRef* AccessorRef = RefValue.DynamicCast<VAccessorRef>())
		{
			Result = *AccessorRef;
		}
		else
		{
			VCell* Cell = RefValue.ExtractCell();
			V_DIE("Unexpected ref type %ls", Cell ? *Cell->DebugName() : TEXT("VValue"));
		}
		DEF(Op.Dest, Result);
		return {FOpResult::Return};
	}

	bool EndBatch()
	{
		V_DIE_UNLESS(BatchedRefs);
		BatchedRefs->EndBatch(Context);
		if (BatchedRefs->Batched())
		{
			return true;
		}
		// Collect every batched ref's awaiters before signalling any, then check each one again just before signalling
		// it: signalling one task can move another past its await. A task awaiting several of the refs is signalled
		// once. A ref written several times in the batch is listed once per write, but nothing can change its awaiters
		// between these calls, so its later copies would match its first: collect it once.
		FRefAwaiterSnapshots Awaiters;
		TSet<VRef*, DefaultKeyFuncs<VRef*>, TInlineSetAllocator<8>> CollectedRefs;
		BatchedRefs->ForEach([&Awaiters, &CollectedRefs](VRef& BatchedRef) {
			bool bAlreadyCollected = false;
			CollectedRefs.Add(&BatchedRef, &bAlreadyCollected);
			if (bAlreadyCollected)
			{
				return;
			}

			BatchedRef.AppendAwaiters(Awaiters);
		});
		TSet<VTask*, DefaultKeyFuncs<VTask*>, TInlineSetAllocator<8>> SignaledTasks;
		for (const FRefAwaiterSnapshot& Awaiter : Awaiters)
		{
			if (!Awaiter.RareData->IsStillAwaiting(Awaiter))
			{
				continue;
			}
			bool bAlreadySignaled = false;
			SignaledTasks.Add(Awaiter.Task, &bAlreadySignaled);
			if (bAlreadySignaled)
			{
				continue;
			}
			if (!SignalAwaiter(VValue::EffectDoneMarker(), *Awaiter.Task))
			{
				return false;
			}
		}
		BatchedRefs->Reset(Context);
		return true;
	}

	bool CancelLiveTask(VRef& Ref, VValue CurrentLiveTask)
	{
		VTask* LiveTask = Ref.GetLiveTask();
		if (!LiveTask)
		{
			return true;
		}
		if (CurrentLiveTask && LiveTask == &CurrentLiveTask.StaticCast<VTask>())
		{
			return true;
		}
		FOpResult Result = LiveTask->Cancel(Context, nullptr);
		switch (Result.Kind)
		{
			case FOpResult::Return:
			case FOpResult::Block:
			case FOpResult::Yield:
				return true;
			case FOpResult::Fail:
				V_DIE("Illegal failure at `live` right-hand side");
			case FOpResult::Error:
				return false;
			default:
				VERSE_UNREACHABLE();
		}
	}

	bool SignalAwaiter(VValue IncomingEffectToken, VTask& AwaitTask)
	{
		FOpResult::EKind Result = Context.PushNativeFrame(
			FailureContext(),
			Task,
			BatchedRefs,
			IncomingEffectToken,
			nullptr,
			nullptr,
			nullptr,
			[&] { return Resume(Context, GlobalFalse(), AwaitTask, AwaitTask.ResumePC); });
		switch (Result)
		{
			case FOpResult::Return:
			case FOpResult::Yield:
				return true;
			case FOpResult::Error:
				return false;
			case FOpResult::Block:
			case FOpResult::Fail:
			default:
				VERSE_UNREACHABLE();
		}
	}

	bool SignalAwaiters(VRef& Ref, VValue IncomingEffectToken)
	{
		if (BatchedRefs && BatchedRefs->Batched())
		{
			BatchedRefs->Add(Context, Ref);
			return true;
		}
		return !Ref.AnyAwaitTask([&](VTask& AwaitTask) {
			return !SignalAwaiter(IncomingEffectToken, AwaitTask);
		});
	}

	// Call after adding a new key to Map. Awaiting tasks normally depend on individual elements through
	// transparent refs: VRefs that replace an element's value in its slot when an awaiting task reads it,
	// and that wake those tasks when the element is set. A key that did not exist when the task read the
	// map has no slot, so no such ref, and adding it would wake no one. Tasks that depend on which keys
	// exist (by freezing the map, or by a lookup that missed) are parked on the map's KeyAddedSignal instead.
	bool SignalKeySetAwaiters(VMutableMap& Map, VValue IncomingEffectToken)
	{
		VRef* KeyAddedSignal = Map.GetKeyAddedSignal();
		return !KeyAddedSignal || SignalAwaiters(*KeyAddedSignal, IncomingEffectToken);
	}

	FOpResult RefSetImpl(
		VRef& Ref,
		VValue Value,
		VValue& IncomingEffectToken,
		VValue CurrentLiveTask)
	{
		REQUIRE_CONCRETE(IncomingEffectToken);
		if (!CancelLiveTask(Ref, CurrentLiveTask))
		{
			RUNTIME_ERROR();
		}
		if (CurrentLiveTask)
		{
			Ref.SetLiveTask(Context, &CurrentLiveTask.StaticCast<VTask>());
		}
		Ref.Set(Context, Value);
		if (!SignalAwaiters(Ref, IncomingEffectToken))
		{
			RUNTIME_ERROR();
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult RefSetImpl(
		OpType& Op,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		VValue CurrentLiveTask = GetLiveTask(Op);
		VValue RefValue = GetOperand(Op.Ref);
		VValue Value = GetOperand(Op.Value);
		REQUIRE_CONCRETE(RefValue);
		if (VRef* Ref = RefValue.DynamicCast<VRef>())
		{
			return RefSetImpl(*Ref, Value, IncomingEffectToken, CurrentLiveTask);
		}
		if (VNativeRef* NativeRef = RefValue.DynamicCast<VNativeRef>())
		{
			V_DIE_IF(CurrentLiveTask);
			REQUIRE_CONCRETE(IncomingEffectToken);
			return NativeRef->Set(Context, Value);
		}
		if (VAccessorRef* AccessorRef = RefValue.DynamicCast<VAccessorRef>())
		{
			V_DIE_IF(CurrentLiveTask);
			return CallSetter(Op, *AccessorRef, Value, NextPC, IncomingEffectToken);
		}
		VCell* Cell = RefValue.ExtractCell();
		V_DIE("Unexpected ref type %ls", Cell ? *Cell->DebugName() : TEXT("VValue"));
	}

	template <typename OpType>
	FOpResult CallSetImpl(
		OpType& Op,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		VValue CurrentLiveTask = GetLiveTask(Op);
		const VValue Container = GetOperand(Op.Container);
		const VValue Argument = GetOperand(Op.Index);
		const VValue ValueToSet = GetOperand(Op.ValueToSet);
		REQUIRE_CONCRETE(Container);
		REQUIRE_CONCRETE(Argument);

		if (VAccessorRef* AccessorRef = Container.DynamicCast<VAccessorRef>())
		{
			V_DIE_IF(CurrentLiveTask);
			VAccessorRef& NewAccessorRef = VAccessorRef::New(Context, *AccessorRef, Argument);
			return CallSetter(Op, NewAccessorRef, ValueToSet, NextPC, IncomingEffectToken);
		}
		if (VNativeRef* NativeRef = Container.DynamicCast<VNativeRef>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			FOpResult Result = NativeRef->Call(Context, Argument, /*bSet*/ true);
			OP_RESULT_HELPER(Result);
			return Result.Value.StaticCast<VNativeRef>().Set(Context, ValueToSet);
		}
		if (VMutableArray* Array = Container.DynamicCast<VMutableArray>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			// Bounds check since this index access in Verse is fallible.
			if (!Argument.IsUint32())
			{
				FAIL();
			}
			uint32 Index = Argument.AsUint32();
			if (!Array->IsInBounds(Index))
			{
				FAIL();
			}
			{
				// This is needed for live variables to work. See comment above in FastAppendToArrayImpl.
				AUTORTFM_SANITIZER_DISABLE_SCOPE();
				Array->ConvertDataToVValues<EWriteMode::NonTransactional>(Context);
			}
			if (VRef* Ref = Array->GetValue(Index).ExtractTransparentRef())
			{
				return RefSetImpl(*Ref, ValueToSet, IncomingEffectToken, CurrentLiveTask);
			}
			Array->SetValueTransactionally(Context, Index, ValueToSet);
			return {FOpResult::Return};
		}
		// NOTE: `VPersistentMap` is a subtype of `VMutableMap`, so keep it above `VMutableMap`
		if (VPersistentMap* PMap = Container.DynamicCast<VPersistentMap>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			if (!VerseVM::GetEngineEnvironment()->IsValidWeakMapKey(Argument))
			{
				RAISE_VERSE_RUNTIME_ERROR_CODE(ERuntimeDiagnostic::ErrRuntime_WeakMapInvalidKey);
				return {FOpResult::Error};
			}

			VValue ExistingValue = PMap->Find(Context, Argument);
			if (VRef* Ref = ExistingValue.ExtractTransparentRef())
			{
				return RefSetImpl(*Ref, ValueToSet, IncomingEffectToken, CurrentLiveTask);
			}
			PMap->AddTransactionally(Context, Argument, ValueToSet);
			if (ExistingValue.IsUninitialized())
			{
				if (!SignalKeySetAwaiters(*PMap, IncomingEffectToken))
				{
					RUNTIME_ERROR();
				}
			}
			return {FOpResult::Return};
		}
		if (VMutableMap* Map = Container.DynamicCast<VMutableMap>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			VValue ExistingValue = Map->Find(Context, Argument);
			if (VRef* Ref = ExistingValue.ExtractTransparentRef())
			{
				return RefSetImpl(*Ref, ValueToSet, IncomingEffectToken, CurrentLiveTask);
			}
			Map->AddTransactionally(Context, Argument, ValueToSet);
			if (ExistingValue.IsUninitialized() && !SignalKeySetAwaiters(*Map, IncomingEffectToken))
			{
				RUNTIME_ERROR();
			}
			return {FOpResult::Return};
		}
		V_DIE("Unsupported container type passed!");
	}

	// `set M[K] : false`. Wakes two groups of waiting tasks: the ones waiting on the map's set of
	// keys (see SignalKeySetAwaiters), and, if K's value was boxed in a ref, the ones waiting on that ref
	template <typename OpType>
	FOpResult CallRemoveImpl(
		OpType& Op,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		const VValue Container = GetOperand(Op.Container);
		const VValue Key = GetOperand(Op.Index);
		REQUIRE_CONCRETE(Container);
		REQUIRE_CONCRETE(Key);

		if (VAccessorRef* AccessorRef = Container.DynamicCast<VAccessorRef>())
		{
			VAccessorRef& NewAccessorRef = VAccessorRef::New(Context, *AccessorRef, Key);
			return CallRemover(Op, NewAccessorRef, NextPC, IncomingEffectToken);
		}
		if (VNativeRef* NativeRef = Container.DynamicCast<VNativeRef>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			return NativeRef->Remove(Context, Key);
		}
		if (VMutableMap* Map = Container.DynamicCast<VMutableMap>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);
			VValue ExistingValue = Map->Find(Context, Key);
			if (ExistingValue.IsUninitialized())
			{
				return {FOpResult::Return}; // The key isn't there, so nothing changes and no one needs waking
			}
			Map->RemoveTransactionally(Context, Key);
			if (VRef* Ref = ExistingValue.ExtractTransparentRef())
			{
				if (!SignalAwaiters(*Ref, IncomingEffectToken))
				{
					RUNTIME_ERROR();
				}
			}
			if (!SignalKeySetAwaiters(*Map, IncomingEffectToken))
			{
				RUNTIME_ERROR();
			}
			return {FOpResult::Return};
		}
		V_DIE("Unsupported container type passed to CallRemove!");
	}

	template <typename OpType>
	FOpResult RefCallDomainImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		VValue RefValue = GetOperand(Op.Ref);
		REQUIRE_CONCRETE(RefValue);
		VValue Argument = GetOperand(Op.Argument);
		if (VRef* Ref = RefValue.DynamicCast<VRef>())
		{
			TArrayView<VValue> Arguments{&Argument, 1};
			VValue Domain = Ref->GetDomain();
			if (!Domain)
			{
				DEF(Op.Dest, Argument);
				return {FOpResult::Return};
			}
			VFunction& Function = Domain.StaticCast<VFunction>();
			return CallFunction(
				Op,
				Function,
				Function.Self.Get(),
				Arguments,
				TArrayView<TWriteBarrier<VUniqueString>>{},
				TArrayView<TWriteBarrier<VValue>>{},
				Op.Dest,
				NextPC,
				IncomingEffectToken);
		}
		if (VNativeRef* NativeRef = RefValue.DynamicCast<VNativeRef>())
		{
			DEF(Op.Dest, Argument);
			return {FOpResult::Return};
		}
		if (VAccessorRef* Ref = RefValue.DynamicCast<VAccessorRef>())
		{
			DEF(Op.Dest, Argument);
			return {FOpResult::Return};
		}
		VCell* Cell = RefValue.ExtractCell();
		V_DIE("Unexpected ref type %ls", Cell ? *Cell->DebugName() : TEXT("VValue"));
	}

	// Caution: This function may return with a different frame, so register to
	// value lookups must be performed before calling.
	template <typename OpType, typename ArgumentType, typename NamedArgumentType, typename NamedArgumentValueType, typename DestOperandType>
	FOpResult CallFunction(
		OpType& Op,
		VFunction& Function,
		VValue Self,
		TArrayView<ArgumentType> Arguments,
		TArrayView<NamedArgumentType> NamedArguments,
		TArrayView<NamedArgumentValueType> NamedArgumentValues,
		DestOperandType Dest,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		if (VProcedure* Procedure = Function.Procedure.Get().DynamicCast<VProcedure>())
		{
			VVM_PROFILE_VERSE_CALL();

			if (NextPC)
			{
				VFrame* NewFrame = TryMakeFrameForCallee(
					Context, NextPC, State.Frame, MakeOperandReturnSlot(Dest), *Procedure, Self, Function.ParentScope.Get(),
					Arguments.Num(), NamedArguments,
					[&](uint32 Arg) { return GetOperand(Arguments[Arg]); },
					[&](uint32 NamedArg) { return GetOperand(NamedArgumentValues[NamedArg]); });
				if (UNLIKELY(!NewFrame))
				{
					return RaiseStackOverflow(Context);
				}
				auto UpdateExecutionState = [&](FOp* PC, VFrame* Frame) {
					V_PGO_CALLSITE_FORCEINLINE State = FExecutionState(PC, Frame);
					NextPC = PC;
				};
				UpdateExecutionState(Procedure->GetOpsBegin(), NewFrame);
				return {FOpResult::Return};
			}
			else
			{
				FOp* CallerPC = nullptr;
				VFrame* CallerFrame = nullptr;
				void* const StackPointer = Context.GetStackPointer();
				VFrame* NewFrame = TryMakeFrameForCallee(
					Context, CallerPC, CallerFrame, MakeOperandReturnSlot(Dest), *Procedure, Self, Function.ParentScope.Get(),
					Arguments.Num(), NamedArguments,
					[&](uint32 Arg) { return GetOperand(Arguments[Arg]); },
					[&](uint32 NamedArg) { return GetOperand(NamedArgumentValues[NamedArg]); });
				if (UNLIKELY(!NewFrame))
				{
					return RaiseStackOverflow(Context);
				}
				return Context.PushNativeFrame(
					FailureContext(),
					Task,
					BatchedRefs,
					IncomingEffectToken,
					/*Callee*/ nullptr,
					State.PC,
					State.Frame,
					[&] {
						FInterpreter Interpreter(
							Context,
							FExecutionState(Procedure->GetOpsBegin(), NewFrame),
							IncomingEffectToken,
							FailureContext(),
							Task,
							BatchedRefs);
						FOpResult::EKind Result = Interpreter.Execute(StackPointer);
						// Becomes `IncomingEffectToken` once the native frame is popped.
						Context.NativeFrame()->EffectToken = Interpreter.EffectToken.Get(Context);
						return Result;
					});
			}
		}
		else if (VNativeProcedure* NativeProcedure = Function.Procedure.Get().DynamicCast<VNativeProcedure>())
		{
			return CallNativeFunction(
				Op,
				NativeProcedure,
				Self,
				Arguments,
				Dest,
				NextPC,
				IncomingEffectToken);
		}
		else
		{
			VERSE_UNREACHABLE();
		}
	}

	template <typename OpType, typename ArgumentType, typename DestOperandType>
	FOpResult CallNativeFunction(
		OpType& Op,
		VNativeProcedure* NativeProcedure,
		VValue Self,
		TArrayView<ArgumentType> Arguments,
		DestOperandType Dest,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		REQUIRE_CONCRETE(Self);

		VFunction::Args Args;
		Args.AddUninitialized(NativeProcedure->NumPositionalParameters);
		CopyPositionalArguments(
			Context, NativeProcedure->NumPositionalParameters, Arguments.Num(),
			[&](uint32 Arg) { return GetOperand(Arguments[Arg]); },
			[&](uint32 Param, VValue Value) { new (Args.GetData() + Param) VValue(Value); });

		VValue OpEffectToken = IncomingEffectToken;

		VVM_PROFILE_NATIVE_CALL(*NativeProcedure);

		// We do not REQUIRE_CONCRETE(IncomingEffectToken) here- the native function glue does that only when necessary.
		FNativeCallResult Result = Context.PushNativeFrame(
			_FailureContext,
			Task,
			BatchedRefs,
			IncomingEffectToken,
			NativeProcedure,
			State.PC,
			State.Frame,
			[&] {
				FNativeCallResult NativeResult = NativeProcedure->CallThunk(Context, Self, Args);
				if (UNLIKELY(_FailureContext->Transaction.IsUnwinding()))
				{
					return FNativeCallResult{FOpResult::Error};
				}
				CheckForNativeCallHandshake(Context);
				return NativeResult;
			});

		EscapeFailureContextIfCapturedByNative(Result.Kind);

		// We do not currently support arbitrary native functions consuming the effect token.
		V_DIE_UNLESS(IncomingEffectToken == OpEffectToken);

		// TODO: <converges> calls do not have to consume the effect token when suspending.
		OP_RESULT_HELPER(Result);
		DEF(Dest, Result.Value);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult CallImpl(OpType& Op, VValue Callee)
	{
		// Handles FOpCall for all non-function calls
		check(!Callee.IsPlaceholder());

		auto Arguments = GetOperands(Op.Arguments);
		V_DIE_UNLESS(Arguments.Num() == 1);

		VValue Argument = GetOperand(Arguments[0]);
		if (VAccessorRef* AccessorRef = Callee.DynamicCast<VAccessorRef>())
		{
			VAccessorRef& NewAccessorRef = VAccessorRef::New(Context, *AccessorRef, Argument);
			DEF(Op.Dest, NewAccessorRef);
		}
		else if (VNativeRef* NativeRef = Callee.DynamicCast<VNativeRef>())
		{
			REQUIRE_CONCRETE(Argument);
			FOpResult Result = NativeRef->Call(Context, Argument, /*bSet*/ false);
			OP_RESULT_HELPER(Result);
			DEF(Op.Dest, Result.Value);
		}
		else if (VArray* Array = Callee.DynamicCast<VArray>())
		{
			REQUIRE_CONCRETE(Argument);
			// Bounds check since this index access in Verse is fallible.
			if (Argument.IsUint32() && Array->IsInBounds(Argument.AsUint32()))
			{
				DEF(Op.Dest, Array->GetValue(Argument.AsUint32()));
			}
			else
			{
				FAIL();
			}
		}
		else if (VMutableArray* MutableArray = Callee.DynamicCast<VMutableArray>())
		{
			REQUIRE_CONCRETE(Argument);
			// Bounds check since this index access in Verse is fallible.
			if (!Argument.IsUint32())
			{
				FAIL();
			}
			uint32 Index = Argument.AsUint32();
			if (!MutableArray->IsInBounds(Index))
			{
				FAIL();
			}
			VValue Element = UnwrapTransparentRef(Context, MutableArray->GetValue(Index), Task, [&](VValue Element) {
				AUTORTFM_SANITIZER_DISABLE_SCOPE();
				MutableArray->SetValue(Context, Index, Element);
			});
			DEF(Op.Dest, Element);
		}
		else if (VMap* Map = Callee.DynamicCast<VMap>())
		{
			// TODO SOL-5621: We need to ensure the entire Key structure is concrete, not just the top-level.
			REQUIRE_CONCRETE(Argument);
			if (VValue Result = Map->Find(Context, Argument))
			{
				DEF(Op.Dest, Result);
			}
			else
			{
				FAIL();
			}
		}
		else if (VMutableMap* MutableMap = Callee.DynamicCast<VMutableMap>())
		{
			// TODO SOL-5621: We need to ensure the entire Key structure is concrete, not just the top-level.
			REQUIRE_CONCRETE(Argument);

			if (Callee.IsCellOfType<VPersistentMap>() && !VerseVM::GetEngineEnvironment()->IsValidWeakMapKey(Argument))
			{
				RAISE_VERSE_RUNTIME_ERROR_CODE(ERuntimeDiagnostic::ErrRuntime_WeakMapInvalidKey);
				return {FOpResult::Error};
			}

			VMutableMap::SequenceType Slot;
			VValue WrappedValue = MutableMap->FindWithSlot(Context, Argument, &Slot);
			if (!WrappedValue)
			{
				if (Task->AwaitPC)
				{
					MutableMap->AddKeySetAwaitTask(Context, *Task);
				}
				FAIL();
			}
			VValue Value = UnwrapTransparentRef(Context, WrappedValue, Task, [&](VValue Value) {
				AUTORTFM_SANITIZER_DISABLE_SCOPE();
				MutableMap->GetPairTable()[Slot].Value.Set(Context, Value);
			});
			DEF(Op.Dest, Value);
		}
		else if (VType* Type = Callee.DynamicCast<VType>())
		{
			REQUIRE_CONCRETE(Argument);
			if (Type->Subsumes(Context, Argument))
			{
				DEF(Op.Dest, Argument);
			}
			else
			{
				FAIL();
			}
		}
		else if (VUnionVariantTag* VariantTag = Callee.DynamicCast<VUnionVariantTag>())
		{
			REQUIRE_CONCRETE(Argument);
			DEF(Op.Dest, VUnionVariant::New(Context, VariantTag, Argument));
		}
		else
		{
			V_DIE("Unknown callee");
		}

		return {FOpResult::Return};
	}

	// Caution: This function may return with a different frame, so register to
	// value lookups must be performed before calling.
	template <typename OpType>
	FOpResult CallGetter(
		OpType& Op,
		VAccessorRef& AccessorRef,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		auto& Dest = Op.Dest;
		TArray<TWriteBarrier<VValue>> Arguments;
		VAccessorRef& Field = AccessorRef.Flatten(Context, Arguments, 0);
		VAccessor& Accessor = Field.Member.Get().StaticCast<VAccessor>();
		VUniqueString& FieldName = *Accessor.FindGetter(Arguments.Num());
		return CallAccessor(Op, Dest, Field.Base.Follow(), FieldName, Arguments, NextPC, IncomingEffectToken);
	}

	// Caution: This function may return with a different frame, so register to
	// value lookups must be performed before calling.
	template <typename OpType>
	FOpResult CallSetter(
		OpType& Op,
		VAccessorRef& AccessorRef,
		VValue Value,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		VRestValue* Dest = nullptr;
		// It is safe to freeze without the effect token, because it is always freshly melted.
		// TODO(SOL-10290): Can we avoid this by skipping the melt in the first place?
		FOpResult FrozenValue = VValue::Freeze(Context, Value, Task);
		OP_RESULT_HELPER(FrozenValue);
		TArray<TWriteBarrier<VValue>> Arguments;
		VAccessorRef& Field = AccessorRef.Flatten(Context, Arguments, 1);
		Arguments.Emplace(Context, FrozenValue.Value);
		VAccessor& Accessor = Field.Member.Get().StaticCast<VAccessor>();
		VUniqueString& FieldName = *Accessor.FindSetter(Arguments.Num());
		return CallAccessor(Op, Dest, Field.Base.Follow(), FieldName, Arguments, NextPC, IncomingEffectToken);
	}

	// Caution: This function may return with a different frame, so register to
	// value lookups must be performed before calling.
	template <typename OpType>
	FOpResult CallRemover(
		OpType& Op,
		VAccessorRef& AccessorRef,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		VRestValue* Dest = nullptr;
		TArray<TWriteBarrier<VValue>> Arguments;
		VAccessorRef& Field = AccessorRef.Flatten(Context, Arguments, 0);
		VAccessor& Accessor = Field.Member.Get().StaticCast<VAccessor>();
		VUniqueString& FieldName = *Accessor.FindRemover(Arguments.Num());
		return CallAccessor(Op, Dest, Field.Base.Follow(), FieldName, Arguments, NextPC, IncomingEffectToken);
	}

	// Caution: This function may return with a different frame, so register to
	// value lookups must be performed before calling.
	template <typename OpType, typename DestOperandType>
	FOpResult CallAccessor(
		OpType& Op,
		DestOperandType Dest,
		VValue Self,
		VUniqueString& FieldName,
		TArrayView<TWriteBarrier<VValue>> Arguments,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		REQUIRE_CONCRETE(Self);

		VValue Callee;
		if (VValueObject* Object = Self.DynamicCast<VValueObject>())
		{
			VEmergentType* EmergentType = Object->GetEmergentType();
			const VShape::VEntry* Field = EmergentType->Shape->GetField(FieldName);
			V_DIE_UNLESS(Field && Field->Type == EFieldType::Constant);
			Callee = Field->Value.Get();
		}
		else if (UObject* UEObject = Self.ExtractUObject())
		{
			VShape& Shape = UVerseClass::GetShapeForLoadField(Context, UEObject->GetClass());
			const VShape::VEntry* Field = Shape.GetField(FieldName);
			V_DIE_UNLESS(Field && Field->Type == EFieldType::Constant);
			Callee = Field->Value.Get();
		}
		V_DIE_IF(Callee.IsUninitialized());

		VFunction& Function = Callee.StaticCast<VFunction>();
		return CallFunction(
			Op,
			Function,
			Self,
			Arguments,
			TArrayView<TWriteBarrier<VUniqueString>>{},
			TArrayView<TWriteBarrier<VValue>>{},
			Dest,
			NextPC,
			IncomingEffectToken);
	}

	template <typename OpType>
	FOpResult NewArrayImpl(OpType& Op)
	{
		auto Values = GetOperands(Op.Values);
		const uint32 NumValues = Values.Num();
		VArray& NewArray = VArray::New(Context, NumValues, [this, &Values](uint32 Index) { return GetOperand(Values[Index]); });
		DEF(Op.Dest, NewArray);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewMutableArrayImpl(OpType& Op)
	{
		auto Values = GetOperands(Op.Values);
		const uint32 NumValues = Values.Num();
		VMutableArray& NewArray = VMutableArray::New(Context, NumValues, [this, &Values](uint32 Index) { return GetOperand(Values[Index]); });
		DEF(Op.Dest, NewArray);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewMutableArrayWithCapacityImpl(OpType& Op)
	{
		const VValue Size = GetOperand(Op.Size);
		REQUIRE_CONCRETE(Size); // Must be an Int32 (although UInt32 is better)
		// TODO: We should kill this opcode until we actually have a use for it.
		// Allocating this with None array type means we're not actually reserving a
		// capacity. The way to do this right in the future is to use profiling to
		// guide what array type we pick. This opcode is currently only being
		// used in our bytecode tests.
		DEF(Op.Dest, VMutableArray::New(Context, 0, static_cast<uint32>(Size.AsInt32()), EArrayType::None));

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult ArrayAddImpl(OpType& Op)
	{
		const VValue Container = GetOperand(Op.Container);
		const VValue ValueToAdd = GetOperand(Op.ValueToAdd);
		REQUIRE_CONCRETE(Container);
		if (VMutableArray* Array = Container.DynamicCast<VMutableArray>())
		{
			if (Op.bTransactional)
			{
				Array->AddValueTransactionally(Context, ValueToAdd);
			}
			else
			{
				Array->AddValue(Context, ValueToAdd);
			}
		}
		else
		{
			V_DIE("Unimplemented type passed to VM `ArrayAdd` operation!");
		}
		DEF(Op.Dest, Container);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult InPlaceMakeImmutableImpl(OpType& Op)
	{
		const VValue Container = GetOperand(Op.Container);
		REQUIRE_CONCRETE(Container);
		if (VMutableArray* MutableArray = Container.DynamicCast<VMutableArray>())
		{
			_FailureContext->Trail.LogEmergentTypeBeforeWrite(Context, MutableArray);
			MutableArray->InPlaceMakeImmutable(Context);
			checkSlow(Container.IsCellOfType<VArray>() && !Container.IsCellOfType<VMutableArray>());
		}
		else
		{
			V_DIE("Unimplemented type passed to VM `InPlaceMakeImmutable` operation!");
		}
		DEF(Op.Dest, Container);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewOptionImpl(OpType& Op)
	{
		VValue Value = GetOperand(Op.Value);

		DEF(Op.Dest, VOption::New(Context, Value));

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewUnionVariantImpl(OpType& Op)
	{
		VValue TagVal = GetOperand(Op.Tag);
		REQUIRE_CONCRETE(TagVal)
		VValue Payload = GetOperand(Op.Payload);
		REQUIRE_CONCRETE(Payload)

		VUnionVariantTag* Tag = &TagVal.StaticCast<VUnionVariantTag>();

		DEF(Op.Dest, VUnionVariant::New(Context, Tag, Payload));

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult GetUnionVariantPayloadImpl(OpType& Op)
	{
		VValue SourceVal = GetOperand(Op.Source);
		REQUIRE_CONCRETE(SourceVal)

		VUnionVariant* Variant = &SourceVal.StaticCast<VUnionVariant>();

		DEF(Op.Dest, Variant->GetPayload());

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult GetUnionVariantTagImpl(OpType& Op)
	{
		VValue SourceVal = GetOperand(Op.Source);
		REQUIRE_CONCRETE(SourceVal)

		VUnionVariant* Variant = &SourceVal.StaticCast<VUnionVariant>();

		DEF(Op.Dest, VValue(*Variant->GetTag()));

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewMapImpl(OpType& Op)
	{
		auto Keys = GetOperands(Op.Keys);
		auto Values = GetOperands(Op.Values);

		const uint32 NumKeys = Keys.Num();
		V_DIE_UNLESS(NumKeys == static_cast<uint32>(Values.Num()));

		// TODO(SOL-5621): Keys must be deeply concrete.
		for (int32 Index = 0; Index < NumKeys; ++Index)
		{
			REQUIRE_CONCRETE(GetOperand(Keys[Index]));
		}

		VMapBase& NewMap = VMapBase::New<VMap>(Context, NumKeys, [this, &Keys, &Values](uint32 Index) {
			return TPair<VValue, VValue>(GetOperand(Keys[Index]), GetOperand(Values[Index]));
		});

		DEF(Op.Dest, NewMap);

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewClassImpl(OpType& Op)
	{
		auto AttrIndices = GetOperands(Op.AttributeIndices);
		auto Attrs = GetOperands(Op.Attributes);
		VArray* AttrIndicesValue = nullptr;
		VArray* AttrsValue = nullptr;
		if (Attrs.Num() > 0)
		{
			AttrIndicesValue = &VArray::New(Context, AttrIndices.Num(), [this, &AttrIndices](uint32 Index) {
				return AttrIndices[Index].Get();
			});
			AttrsValue = &VArray::New(Context, Attrs.Num(), [this, &Attrs](uint32 Index) {
				return GetOperand(Attrs[Index]);
			});
		}
		VValue ImportStruct = GetOperand(Op.ImportStruct);

		bool bNativeRepresentation = Op.bNativeBound;
		bool bPredicts = false;

		auto Inherited = GetOperands(Op.Inherited);
		TArray<VClass*> InheritedClasses;
		int32 NumInherited = Inherited.Num();
		InheritedClasses.Reserve(NumInherited);
		for (int32 Index = 0; Index < NumInherited; ++Index)
		{
			const VValue CurrentArg = GetOperand(Inherited[Index]);
			REQUIRE_CONCRETE(CurrentArg);
			VClass& Class = CurrentArg.StaticCast<VClass>();
			bNativeRepresentation |= Class.IsNativeRepresentation();
			bPredicts |= Class.IsPredicts();
			InheritedClasses.Add(&Class);
		}

		for (int32 Index = 0; Index < Op.Archetype->NumEntries; ++Index)
		{
			VArchetype::VEntry& Entry = Op.Archetype->Entries[Index];
			bNativeRepresentation |= EnumHasAnyFlags(Entry.Flags, EArchetypeEntryFlags::NativeRepresentation);
			bPredicts |= EnumHasAnyFlags(Entry.Flags, EArchetypeEntryFlags::Predicts);
		}

		VClass::EFlags Flags = Op.Flags;
		if (bNativeRepresentation || bPredicts)
		{
			EnumAddFlags(Flags, VClass::EFlags::NativeRepresentation);
		}
		if (bPredicts)
		{
			EnumAddFlags(Flags, VClass::EFlags::Predicts);
		}

		// We're doing this because the placeholder during codegen time isn't yet concrete.
		REQUIRE_CONCRETE(Op.Archetype->NextArchetype.Get(Context));
		VClass& NewClass = VClass::New(
			Context,
			Op.Package.Get(),
			Op.RelativePath.Get(),
			Op.ClassName.Get(),
			AttrIndicesValue,
			AttrsValue,
			ImportStruct,
			Op.bNativeBound,
			Op.ClassKind,
			Flags,
			Op.ExtraFlags,
			InheritedClasses,
			*Op.Archetype,
			*Op.ConstructorBody,
			Op.Blocks.Get());

		DEF(Op.ClassDest, NewClass);
		DEF(Op.ScopeDest, *NewClass.GetConstructor().ParentScope);
		DEF(Op.ArchetypeDest, NewClass.GetArchetype());
		DEF(Op.ConstructorDest, NewClass.GetConstructor());
		if (!GUObjectLeniency)
		{
			if (Op.ClassKind == VClass::EKind::Class)
			{
				DEF(Op.BlocksDest, NewClass.GetBlocks());
			}
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult BindNativeClassImpl(OpType& Op)
	{
		VValue ClassValue = GetOperand(Op.Class);
		REQUIRE_CONCRETE(ClassValue);

		VClass& Class = ClassValue.StaticCast<VClass>();

		if (Class.Attributes)
		{
			const uint32 NumAttributes = Class.Attributes->Num();
			for (uint32 Index = 0; Index < NumAttributes; ++Index)
			{
				VValue AttributeValue = Class.Attributes->GetValue(Index);
				REQUIRE_CONCRETE(AttributeValue);
			}
		}

		FOpResult Result = RequireConcreteClassLayout(Class);
		if (!Result.IsReturn())
		{
			return Result;
		}

		// TODO: Native functions should require this shape (and by proxy the UClass) to be concrete before being called.
		REQUIRE_CONCRETE(Class.NativeType.Follow());
		UStruct* Struct = Class.GetOrCreateNativeType(Context);
		FOpResult ShapeResult = Class.BindNativeClass(Context, Op.bImported);
		if (!ShapeResult.IsReturn())
		{
			return ShapeResult;
		}

		VRestValue* StructShape = nullptr;
		if (UVerseClass* VerseClass = Cast<UVerseClass>(Struct))
		{
			StructShape = &VerseClass->Shape;
		}
		else if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct))
		{
			StructShape = &VerseStruct->Shape;
		}

		if (StructShape)
		{
			VShape& Shape = ShapeResult.Value.StaticCast<VShape>();
			ECompares Compares = Unify(_FailureContext->Trail, *StructShape, Shape);
			V_DIE_UNLESS(Compares == ECompares::Eq);

			if (GUObjectArray.IsDisregardForGC(Struct))
			{
				// Placeholders between the field and the shape will not be traced- just bypass them now that the shape is concrete.
				StructShape->SetTrailed(Context, _FailureContext->Trail, Shape);
				Shape.AddRef(Context);
			}
		}

		return {FOpResult::Return};
	}

	FOpResult RequireConcreteClassLayout(VClass& Class)
	{
		for (TWriteBarrier<VClass>& Inherited : Class.GetInherited())
		{
			REQUIRE_CONCRETE(Inherited->NativeType.Follow());
			UStruct* Super = Inherited->GetOrCreateNativeType(Context);
			if (UVerseClass* VerseSuper = Cast<UVerseClass>(Super))
			{
				REQUIRE_CONCRETE(VerseSuper->Shape.Get(Context));
			}
		}

		const uint32 NumArchetypeEntries = Class.GetArchetype().NumEntries;
		for (uint32 Index = 0; Index < NumArchetypeEntries; ++Index)
		{
			VArchetype::VEntry& Entry = Class.GetArchetype().Entries[Index];
			if (VValue FieldType = Entry.Type.Follow(); !FieldType.IsUninitialized())
			{
				FOpResult Result = RequireConcreteFieldLayout(Entry.UsesNativeRepresentation(), Entry.Type.Follow());
				if (!Result.IsReturn())
				{
					return Result;
				}
			}
		}

		return {FOpResult::Return};
	}

	FOpResult RequireConcreteFieldLayout(bool bNativeRepresentation, VValue Type)
	{
		REQUIRE_CONCRETE(Type);
		if (VTypeType* TypeType = Type.DynamicCast<VTypeType>())
		{
			return RequireConcreteFieldLayout(bNativeRepresentation, TypeType->PositiveType.Get(Context));
		}
		else if (VClass* ClassType = Type.DynamicCast<VClass>())
		{
			if (bNativeRepresentation)
			{
				REQUIRE_CONCRETE(ClassType->NativeType.Follow());
			}
			if (ClassType->IsStruct())
			{
				REQUIRE_CONCRETE(ClassType->NativeType.Follow());
				UStruct* Struct = ClassType->GetOrCreateNativeType(Context);
				if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct))
				{
					REQUIRE_CONCRETE(VerseStruct->Shape.Get(Context));
				}
			}
		}
		else if (VArrayType* ArrayType = Type.DynamicCast<VArrayType>())
		{
			return RequireConcreteFieldLayout(bNativeRepresentation, ArrayType->ElementType.Get(Context));
		}
		else if (VGeneratorType* GeneratorType = Type.DynamicCast<VGeneratorType>())
		{
			return RequireConcreteFieldLayout(bNativeRepresentation, GeneratorType->ElementType.Get(Context));
		}
		else if (VMapType* MapType = Type.DynamicCast<VMapType>())
		{
			FOpResult KeyResult = RequireConcreteFieldLayout(bNativeRepresentation, MapType->KeyType.Get(Context));
			if (!KeyResult.IsReturn())
			{
				return KeyResult;
			}
			FOpResult ValueResult = RequireConcreteFieldLayout(bNativeRepresentation, MapType->ValueType.Get(Context));
			if (!ValueResult.IsReturn())
			{
				return ValueResult;
			}
		}
		else if (VPointerType* PointerType = Type.DynamicCast<VPointerType>())
		{
			return RequireConcreteFieldLayout(bNativeRepresentation, PointerType->ValueType.Get(Context));
		}
		else if (VOptionType* OptionType = Type.DynamicCast<VOptionType>())
		{
			return RequireConcreteFieldLayout(bNativeRepresentation, OptionType->ValueType.Get(Context));
		}
		else if (VTupleType* Tuple = Type.DynamicCast<VTupleType>())
		{
			for (TWriteBarrier<VValue>& Element : Tuple->GetElements())
			{
				FOpResult Result = RequireConcreteFieldLayout(bNativeRepresentation, Element.Follow());
				if (!Result.IsReturn())
				{
					return Result;
				}
			}
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult EndModuleDataImpl(OpType& Op)
	{
		const VValue Operand = GetOperand(Op.Value);

		// TODO: this REQUIRE_CONCRETE call is too shallow; it'll miss nonconcrete subexpressions in
		//       Operand
		REQUIRE_CONCRETE(Operand);

		UObject* Module = FInstantiationScope::Get().Outer;
		VUniqueString& FieldName = *Op.FieldName.Get();

#if WITH_EDITORONLY_DATA
		UVerseClass::TrackDefaultInitializedPropertiesOfGlobalField(Context, Module, Operand);
#endif

		UVerseClass::RenameSubobjectsOfGlobalField(Context, Module, FString(FieldName.AsStringView()), Operand);

		return FOpResult{FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LoadConstructorImpl(OpType& Op)
	{
		VValue ClassOperand = GetOperand(Op.Class);
		REQUIRE_CONCRETE(ClassOperand);
		VClass& Class = ClassOperand.StaticCast<VClass>();
		DEF(Op.Dest, Class.GetConstructor());
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewObjectImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		VValue ArchetypeOperand = GetOperand(Op.Archetype);
		REQUIRE_CONCRETE(ArchetypeOperand);
		VArchetype& Archetype = ArchetypeOperand.StaticCast<VArchetype>();

		VValue ClassOperand = GetOperand(Op.Class);
		REQUIRE_CONCRETE(ClassOperand);
		VClass& Class = ClassOperand.StaticCast<VClass>();

		// TODO: (yiliang.siew) We also need the delegating archetype to be concrete here, but we'll get
		// into a suspension loop if we do so because the class isn't yet concrete.
		REQUIRE_CONCRETE(Archetype.NextArchetype.Get(Context));

		// UObject/VNativeStruct or VObject?
		bool bNativeRepresentation = Class.UsesNativeRepresentation();
		if (!Class.IsStruct())
		{
			// CDO subobjects use traditional UE object construction, which also requires they be UObjects.
			bNativeRepresentation |= EnumHasAnyFlags(FInstantiationScope::Get().Flags, RF_DefaultSubObject);

			if (!EnumHasAnyFlags(Class.Flags, VClass::EFlags::CustomAttribute))
			{
				// Module-toplevel objects (aka. "globals") are represented as UObjects
				bNativeRepresentation |= FInstantiationScope::Get().bModuleTopLevel;

				// Debugging functionality. This lets us test that both paths work as expected and not just with the smaller
				// subset of code that uses native Verse interop.
				if (!bNativeRepresentation)
				{
					const float UObjectProbability = GUObjectProbability;
					bNativeRepresentation = UObjectProbability > 0.0f && (UObjectProbability > RandomUObjectProbability.FRand());
				}
			}
		}

		if constexpr (std::is_same_v<OpType, FOpNewObjectICClass>)
		{
			// Read the cache pointer once; the type check and the allocation use this local.
			VEmergentType* CachedEmergentType = Op.CachedEmergentType;
			TSAN_AFTER(&Op.CachedEmergentType);
			if (!bNativeRepresentation && CachedEmergentType && CachedEmergentType->Type.Get() == &Class)
			{
				VValue NewObject = Class.NewVObjectOfEmergentType(Context, *CachedEmergentType);
				DEF(Op.Dest, NewObject);
				return {FOpResult::Return};
			}

			VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::Changed);
		}

		VValue NewObject;
		if (bNativeRepresentation)
		{
			if (Class.IsStruct())
			{
				REQUIRE_CONCRETE(Class.NativeType.Follow());
				if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(Class.GetOrCreateNativeType(Context)))
				{
					REQUIRE_CONCRETE(VerseStruct->Shape.Get(Context));
				}

				NewObject = Class.NewNativeStruct(Context);
			}
			else
			{
				REQUIRE_CONCRETE(Class.NativeType.Follow());
				UStruct* Struct = Class.GetOrCreateNativeType(Context);
				if (UVerseClass* VerseClass = Cast<UVerseClass>(Struct))
				{
					REQUIRE_CONCRETE(VerseClass->Shape.Get(Context));
				}

				if (!verse::CanAllocateUObjects())
				{
					RAISE_RUNTIME_ERROR_FORMAT(Context, ERuntimeDiagnostic::ErrRuntime_MemoryLimitExceeded, TEXT("Ran out of memory for allocating `UObject`s while attempting to construct a Verse object of type %s!"), *Class.GetBaseName().AsString());
					return {FOpResult::Error};
				}

				// TODO: Consider eliding this FailureContext() when the object can be allocated entirely in the open.
				FOpResult Result = Context.PushNativeFrame(FailureContext(), Task, BatchedRefs, IncomingEffectToken, /*Callee*/ nullptr, State.PC, State.Frame, [&] {
					return Class.NewUObject(Context, Archetype);
				});
				if (!Result.IsReturn())
				{
					return Result;
				}
				NewObject = Result.Value;
			}
		}
		else
		{
			VEmergentType& EmergentType = Class.GetOrCreateEmergentTypeForVObject(Context, &VValueObject::StaticCppClassInfo, Archetype);
			NewObject = Class.NewVObjectOfEmergentType(Context, EmergentType);
			if constexpr (!std::is_same_v<OpType, FNewObjectSuspensionCaptures> && !std::is_same_v<OpType, FNewObjectICClassSuspensionCaptures>)
			{
				if constexpr (std::is_same_v<OpType, FOpNewObject>)
				{
					VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::FirstFill);
				}

				// Publish the type before the opcode.
				// Readers validate whatever pointer they see, so the opcode store needs no ordering.
				TSAN_BEFORE(&Op.CachedEmergentType);
				StoreStoreFence();
				Op.CachedEmergentType = &EmergentType;
				Op.Opcode = EOpcode::NewObjectICClass;
			}
		}
		DEF(Op.Dest, NewObject);

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LoadFieldImpl(OpType& Op)
	{
		VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);
		VUniqueString& FieldName = *Op.Name.Get();

		if constexpr (IsInlineCacheOp<OpType>())
		{
			if (ObjectOperand.IsCell())
			{
				VCell& Cell = ObjectOperand.AsCell();

				// Load one entry and read everything through the local: the address dependency orders the reads; no fence.
				// Its type keeps it alive while the guard can match.
				const VLoadFieldCacheEntry* Entry = Op.Cache;
				TSAN_AFTER(&Op.Cache);

				// Fills take the procedure's lock and only publish to the base opcode, so two fills cannot pair one's opcode with the other's entry.
				// This path takes no lock, and the opcode and the pointer are not published or loaded together, so it can still load
				// another fill's entry, of another kind. For example:
				//   R:      dispatches LoadFieldICOffset                      (entry E1 guards T1)
				//   census: Op.Cache = nullptr; Op.Opcode = LoadField         (T1 died)
				//   M:      Op.Cache = E2; Op.Opcode = LoadFieldICConstant    (T2, under the lock)
				//   R:      loads Op.Cache == E2
				// R's object has type T2, so the type guard passes: check the kind before reading the payload.
				if (Entry
					&& Entry->Kind == OpType::CacheKind
					&& Entry->EmergentTypeOffset == Cell.EmergentTypeOffset)
				{
					VValue Result;
					if constexpr (std::is_same_v<OpType, FOpLoadFieldICOffset>)
					{
						VRestValue* RestValue = BitCast<VRestValue*>(BitCast<char*>(&Cell) + Entry->Offset);
						Result = UnwrapTransparentRef(Context, RestValue->Get(Context), Task, [&](VValue Value) {
							AUTORTFM_SANITIZER_DISABLE_SCOPE();
							RestValue->Set(Context, Value);
						});
					}
					if constexpr (std::is_same_v<OpType, FOpLoadFieldICConstant>)
					{
						Result = Entry->Value.Get();
					}
					if constexpr (std::is_same_v<OpType, FOpLoadFieldICFunction>)
					{
						Result = Entry->Value.Get().StaticCast<VFunction>().Bind(Context, Cell.StaticCast<VObject>());
					}
					if constexpr (std::is_same_v<OpType, FOpLoadFieldICAccessor>)
					{
						Result = VAccessorRef::New(Context, Cell, Entry->Value.Get().StaticCast<VAccessor>());
					}
					// LoadFieldForCall caches the unbound method.
					if constexpr (std::is_same_v<OpType, FOpLoadFieldForCallICFunction>)
					{
						Result = Entry->Value.Get();
					}
					DEF(Op.Dest, Result);
					return {FOpResult::Return};
				}
			}

			VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::Changed);
		}

		VValue Self = ObjectOperand;
		VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>();
		if (Wrapper)
		{
			ObjectOperand = Wrapper->WrappedObject();
			Self = Wrapper->SelfPlaceholder.Get(Context);
		}

		if (VAccessorRef* AccessorRef = ObjectOperand.DynamicCast<VAccessorRef>())
		{
			// for deep mutability accessors (such as an array of structs)
			//   SetAS(:accessor, J:int, Member:string, K:int, Value:int)<transacts><decides>:void
			//   set T.AS[0].AI[0] = 666 <-- we are grabbing `accessor, 0, '<verse_path_to>AI', 0, 666`
			// we must trim the verse-path from our field name
			VUniqueString& Field = VUniqueString::New(Context, Verse::Names::RemoveQualifier(FieldName.AsStringView()));
			VAccessorRef& NewAccessorRef = VAccessorRef::New(Context, *AccessorRef, Field);
			DEF(Op.Dest, NewAccessorRef);
			return {FOpResult::Return};
		}
		else if (VNativeRef* NativeRef = ObjectOperand.DynamicCast<VNativeRef>())
		{
			VValue FieldValue = NativeRef->LoadField(Context, FieldName);
			if (UNLIKELY(FieldValue.IsUninitialized()))
			{
				RAISE_RUNTIME_ERROR_CODE(Context, ERuntimeDiagnostic::ErrRuntime_InvalidRef);
				return {FOpResult::Error};
			}
			DEF(Op.Dest, FieldValue);
			return {FOpResult::Return};
		}
		else if (VObject* Object = ObjectOperand.DynamicCast<VObject>())
		{
			VEmergentType* EmergentType = Object->GetEmergentType();
			VShape& Shape = *EmergentType->Shape;
			int32 FieldIndex = Shape.GetFieldIndex(FieldName);
			const VShape::VEntry& Field = Shape.GetField(FieldIndex);
			if (Wrapper)
			{
				if (VValue Placeholder = Wrapper->LoadField(Context, FieldIndex))
				{
					DEF(Op.Dest, Placeholder);
					return {FOpResult::Return};
				}
			}

			FLoadFieldCacheCase CacheCase;
			// clang-format off
			if constexpr (
				std::is_same_v<OpType, FOpLoadFieldForCall> ||
				std::is_same_v<OpType, FOpLoadFieldForCallICFunction> ||
				std::is_same_v<OpType, FLoadFieldForCallSuspensionCaptures> ||
				std::is_same_v<OpType, FLoadFieldForCallICFunctionSuspensionCaptures>)
			// clang-format on
			{
				if (VFunction* Function = Field.TryAsMethod())
				{
					if constexpr (std::is_same_v<OpType, FOpLoadFieldForCall>)
					{
						VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::FirstFill);

						// Published like LoadField's entries below, but with no lock:
						// there is one cached form, so racing fills cannot mismatch the opcode and the entry.
						VLoadFieldCacheEntry& Entry = EmergentType->GetOrCreateLoadFieldCacheEntry(Context, FieldIndex, FLoadFieldCacheCase::Method(EmergentType, Function));
						TSAN_BEFORE(&Op.Cache);
						StoreStoreFence();
						Op.Cache = &Entry;
						Op.Opcode = EOpcode::LoadFieldForCallICFunction;
					}
					DEF(Op.Dest, *Function);
					return {FOpResult::Return};
				}
			}

			FOpResult FieldResult = Object->LoadField(Context, *EmergentType, &Field, Self, &CacheCase);
			if (!FieldResult.IsReturn())
			{
				V_DIE_UNLESS(FieldResult.IsError());
				return {FOpResult::Error};
			}

			if constexpr (std::is_same_v<OpType, FOpLoadField>)
			{
				if (CacheCase)
				{
					VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::FirstFill);

					EOpcode NewOpcode;
					switch (CacheCase.Kind)
					{
						case FLoadFieldCacheCase::EKind::Offset:
							NewOpcode = EOpcode::LoadFieldICOffset;
							break;
						case FLoadFieldCacheCase::EKind::ConstantValue:
							NewOpcode = EOpcode::LoadFieldICConstant;
							break;
						case FLoadFieldCacheCase::EKind::ConstantFunction:
							NewOpcode = EOpcode::LoadFieldICFunction;
							break;
						case FLoadFieldCacheCase::EKind::Accessor:
							NewOpcode = EOpcode::LoadFieldICAccessor;
							break;
						default:
							VERSE_UNREACHABLE();
					}

					// Create the type's shared entry before taking the procedure's lock: creating it allocates and takes the type's lock.
					// The lock serializes fills, and only a fill that still sees the base opcode publishes, so two fills cannot pair one's opcode
					// with the other's entry. Nothing under the lock allocates or handshakes.
					// Hit paths and census take no lock. The fence orders the entry's contents before the pointer. The pointer and the opcode are
					// not ordered against each other, so readers validate the entry they load.
					VLoadFieldCacheEntry& Entry = EmergentType->GetOrCreateLoadFieldCacheEntry(Context, FieldIndex, CacheCase);
					FCellUniqueLock Lock(State.Frame->Procedure->Mutex);
					if (Op.Opcode == EOpcode::LoadField)
					{
						TSAN_BEFORE(&Op.Cache);
						StoreStoreFence();
						Op.Cache = &Entry;
						Op.Opcode = NewOpcode;
					}
				}
			}

			VValue Result = FieldResult.Value;
			if (Field.Type != EFieldType::Constant)
			{
				Result = UnwrapTransparentRef(Context, Result, Task, [&](VValue Value) {
					AUTORTFM_SANITIZER_DISABLE_SCOPE();
					Object->SetField(Context, FieldName, Value);
				});
			}

			DEF(Op.Dest, Result);
			return {FOpResult::Return};
		}
		else if (UObject* NativeObject = ObjectOperand.ExtractUObject())
		{
			// TODO(SOL-9782): Prefabs always declare their superclass as `entity`, which can be wrong.
			// To compensate, use GetShapeForLoadField to use a superclass shape if necessary.
			VShape& Shape{UVerseClass::GetShapeForLoadField(Context, NativeObject->GetClass())};
			int32 FieldIndex{Shape.GetFieldIndex(FieldName)};

			if (Wrapper)
			{
				if (VValue Placeholder = Wrapper->LoadField(Context, FieldIndex))
				{
					DEF(Op.Dest, Placeholder);
					return {FOpResult::Return};
				}
			}

			const VShape::VEntry& Field{Shape.GetField(FieldIndex)};
			// clang-format off
			if constexpr (
				std::is_same_v<OpType, FOpLoadFieldForCall> ||
				std::is_same_v<OpType, FOpLoadFieldForCallICFunction> ||
				std::is_same_v<OpType, FLoadFieldForCallSuspensionCaptures> ||
				std::is_same_v<OpType, FLoadFieldForCallICFunctionSuspensionCaptures>)
			// clang-format on
			{
				if (VFunction* Function = Field.TryAsMethod())
				{
					DEF(Op.Dest, *Function);
					return {FOpResult::Return};
				}
			}

			FOpResult FieldResult = UVerseClass::LoadField(Context, NativeObject, &Field, Self);
			if (FieldResult.IsReturn())
			{
				DEF(Op.Dest, FieldResult.Value);
				return {FOpResult::Return};
			}
			else
			{
				V_DIE_UNLESS(FieldResult.IsError());
				return {FOpResult::Error};
			}
		}

		V_DIE("Unsupported operand to a `LoadField` operation when loading: %ls!", *FieldName.AsString());
	}

	template <typename OpType>
	FOpResult LoadFieldFromSuperImpl(OpType& Op)
	{
		const VValue ScopeOperand = GetOperand(Op.Scope);
		REQUIRE_CONCRETE(ScopeOperand);

		const VValue SelfOperand = GetOperand(Op.Self);
		REQUIRE_CONCRETE(SelfOperand);

		VUniqueString& FieldName = *Op.Name.Get();

		// Currently, we only allow object instances (of classes) to be referred to by `Self`.
		V_DIE_UNLESS(SelfOperand.IsCellOfType<VValueObject>() || SelfOperand.IsUObject());
		if (VValueObject* SelfValueObject = SelfOperand.DynamicCast<VValueObject>())
		{
			V_DIE_IF(SelfValueObject->IsStruct()); // Structs don't support inheritance or methods.
		}

		// NOTE: (yiliang.siew) We need to allocate a new function here for now in order to support passing methods around
		// as first-class values, since the method for each caller can't just be shared as the function from the
		// shape/constructor.
		VScope& Scope = ScopeOperand.StaticCast<VScope>().GetRootScope();
		V_DIE_UNLESS(Scope.NumCaptures == 1);

		VValue ArchetypeValue = Scope.Captures[0].Get();
		REQUIRE_CONCRETE(ArchetypeValue);
		VArchetype& Archetype = ArchetypeValue.StaticCast<VArchetype>();
		VValue ArchetypeClassValue = Archetype.Class.Get(Context);
		REQUIRE_CONCRETE(ArchetypeClassValue);
		VClass& ArchetypeClass = ArchetypeClassValue.StaticCast<VClass>();

		VValue FunctionWithSelf;
		VArchetype* NextArchetype = Archetype.NextArchetype.Get(Context).DynamicCast<VArchetype>();
		VClass::WalkArchetypeChain(Context, Archetype, ArchetypeClass, NextArchetype, {},
			[&](VClass& Class, VArchetype& Archetype) {
				if (&Class == &ArchetypeClass)
				{
					return;
				}

				if (!FunctionWithSelf)
				{
					// TODO: we'll probably want to teach `WalkArchetypeChain` how to stop iterating
					FunctionWithSelf = Class.Archetype->LoadFunction(Context, FieldName, SelfOperand);
				}
			});

		V_DIE_UNLESS(FunctionWithSelf);
		DEF(Op.Dest, FunctionWithSelf);

		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewScopeImpl(OpType& Op)
	{
		VValue ParentScopeValue = GetOperand(Op.ParentScope);
		VScope* ParentScope = ParentScopeValue.DynamicCast<VScope>();
		auto Captures = GetOperands(Op.Captures);
		VScope& Scope = VScope::New(Context, ParentScope, Captures.Num());
		auto J = Scope.Captures;
		for (auto I = Captures.begin(), Last = Captures.end(); I != Last; ++I, ++J)
		{
			J->Set(Context, GetOperand(*I));
		}
		DEF(Op.Dest, Scope);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult NewFunctionImpl(OpType& Op)
	{
		VValue ProcedureValue = GetOperand(Op.Procedure);
		REQUIRE_CONCRETE(ProcedureValue);
		VProcedure& Procedure = ProcedureValue.StaticCast<VProcedure>();
		VValue ParentScopeValue = GetOperand(Op.ParentScope);
		REQUIRE_CONCRETE(ParentScopeValue);
		VScope* ParentScope = ParentScopeValue.DynamicCast<VScope>();
		VFunction& Function = VFunction::New(Context, Procedure, GetOperand(Op.Self), ParentScope);
		DEF(Op.Dest, Function);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LoadParentScopeImpl(OpType& Op)
	{
		VValue ScopeValue = GetOperand(Op.Scope);
		REQUIRE_CONCRETE(ScopeValue);
		VScope& Scope = ScopeValue.StaticCast<VScope>();
		V_DIE_UNLESS(Scope.ParentScope);
		DEF(Op.Dest, *Scope.ParentScope);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult LoadCaptureImpl(OpType& Op)
	{
		VValue ScopeValue = GetOperand(Op.Scope);
		REQUIRE_CONCRETE(ScopeValue);
		VScope& Scope = ScopeValue.StaticCast<VScope>();
		checkSlow(Op.Index < Scope.NumCaptures);
		DEF(Op.Dest, Scope.Captures[Op.Index].Get());
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult UnifyFieldImpl(
		OpType& Op,
		FOp*& NextPC,
		const VValue& IncomingEffectToken)
	{
		if (!IsSuspensionOp<OpType>() && !GUObjectLeniency)
		{
			BumpEffectEpoch();
			REQUIRE_CONCRETE(IncomingEffectToken);
		}

		VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);
		VUniqueString& FieldName = *Op.Name.Get();
		VValue ValueOperand = GetOperand(Op.Value);

		VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>();
		if (Wrapper)
		{
			ObjectOperand = Wrapper->WrappedObject();
		}

		if (VObject* Object = ObjectOperand.DynamicCast<VObject>())
		{
			const VEmergentType* EmergentType = Object->GetEmergentType();
			VShape* Shape = EmergentType->Shape.Get();
			int32 FieldIndex = Shape->GetFieldIndex(FieldName);
			const VShape::VEntry& Field = Shape->GetField(FieldIndex);
			switch (Field.Type)
			{
				case EFieldType::Offset:
					checkSlow(Object->IsA<VValueObject>());
					UNIFY_NON_TRAILED(Object->GetFieldData(*EmergentType->CppClassInfo)[Field.Index], ValueOperand);
					break;

				// NOTE: VNativeRef::Set only makes sense here because UnifyField is only used for initialization.
				case EFieldType::FProperty:
				{
					checkSlow(Wrapper && Object->IsA<VNativeStruct>());
					void* ObjectData = Object->GetData(*EmergentType->CppClassInfo);
					FOpResult Result = GUObjectLeniency
										 ? VNativeRef::Set<EWriteMode::NonTransactional>(Context, nullptr, nullptr, ObjectData, Field.UProperty, ValueOperand)
										 : VNativeRef::Set<EWriteMode::Transactional>(Context, &Object->StaticCast<VNativeStruct>(), Field.UProperty, ObjectData, Field.UProperty, ValueOperand);
					OP_RESULT_HELPER(Result);
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, ValueOperand);
					}
					break;
				}

				case EFieldType::FVerseProperty:
				{
					checkSlow(Wrapper && Object->IsA<VNativeStruct>());
					VRestValue& Slot = *Field.UProperty->ContainerPtrToValuePtr<VRestValue>(Object->GetData(*EmergentType->CppClassInfo));
					if (GUObjectLeniency)
					{
						UNIFY_NON_TRAILED(Slot, ValueOperand);
					}
					else
					{
						Slot.SetTransactionally(Context, ValueOperand);
					}
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, ValueOperand);
					}
					break;
				}

				case EFieldType::FPropertyVar:
				case EFieldType::Constant:
					V_DIE("Field %ls has an unsupported type; cannot unify!", *FieldName.AsString());
					break;
			}
		}
		else if (UObject* NativeObject = ObjectOperand.ExtractUObject())
		{
			UVerseClass* Class = CastChecked<UVerseClass>(NativeObject->GetClass());
			VShape& Shape = Class->Shape.Get(Context).StaticCast<VShape>();
			int32 FieldIndex = Shape.GetFieldIndex(FieldName);
			const VShape::VEntry& Field = Shape.GetField(FieldIndex);
			switch (Field.Type)
			{
				// NOTE: VNativeRef::Set only makes sense here because UnifyField is only used for initialization.
				case EFieldType::FProperty:
				{
					FOpResult Result = GUObjectLeniency
										 ? VNativeRef::Set<EWriteMode::NonTransactional>(Context, nullptr, nullptr, NativeObject, Field.UProperty, ValueOperand)
										 : VNativeRef::Set<EWriteMode::Transactional>(Context, NativeObject, Field.UProperty, NativeObject, Field.UProperty, ValueOperand);
					OP_RESULT_HELPER(Result);
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, ValueOperand);
					}
					break;
				}

				case EFieldType::FVerseProperty:
				{
					VRestValue& Slot = *Field.UProperty->ContainerPtrToValuePtr<VRestValue>(NativeObject);
					if (LIKELY(Slot.CanDefQuickly()) && ValueOperand.IsCell() && GUObjectArray.IsDisregardForGC(NativeObject))
					{
						ValueOperand.AsCell().AddRef(Context);
					}

					if (GUObjectLeniency)
					{
						UNIFY_NON_TRAILED(Slot, ValueOperand);
					}
					else
					{
						V_DIE_UNLESS(Slot.CanDefQuickly());
						Slot.SetTransactionally(Context, ValueOperand);
					}

					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, ValueOperand);
					}
					break;
				}

				case EFieldType::Offset:
				case EFieldType::FPropertyVar:
				case EFieldType::Constant:
					V_DIE("Field: %ls has an unsupported type; cannot unify!", *FieldName.AsString());
					break;
			}
		}
		else
		{
			V_DIE("Unsupported object operand to UnifyField");
		}

		if (!IsSuspensionOp<OpType>() && !GUObjectLeniency)
		{
			UNIFY_NON_TRAILED(EffectToken, IncomingEffectToken);
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult InitializeVarImpl(
		OpType& Op,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		if (!IsSuspensionOp<OpType>() && !GUObjectLeniency)
		{
			BumpEffectEpoch();
			REQUIRE_CONCRETE(IncomingEffectToken);
		}

		VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);
		VUniqueString& FieldName = *Op.Name.Get();
		VValue ValueOperand = GetOperand(Op.Value);
		VValue ValueDomainOperand = GetOperand(Op.ValueDomain);

		VValue Self = ObjectOperand;
		VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>();
		if (Wrapper)
		{
			ObjectOperand = Wrapper->WrappedObject();
			Self = Wrapper->SelfPlaceholder.Get(Context);
		}

		if (UNLIKELY(Verse::FInstantiationScope::Get().bModuleTopLevel)
			&& Op.bCheckIfVariableAllocationIsAllowed)
		{
			RAISE_RUNTIME_ERROR_FORMAT(Context,
				ERuntimeDiagnostic::ErrRuntime_UnimplementedGlobalVariable,
				TEXT("Can't allocate mutable var field %s while initializing module."),
				*FieldName.AsString());
			return {FOpResult::Error};
		}

		// Lookup the value for Op.TokenDest early, as CallSetter() may change
		// the frame, resulting in an incorrect register lookup.
		auto& TokenDestValue = ValueForOp(Op.TokenDest);
		VValue TokenOperand = GetOperand(Op.Token);

		if (VObject* Object = ObjectOperand.DynamicCast<VObject>())
		{
			const VEmergentType* EmergentType = Object->GetEmergentType();
			VShape* Shape = EmergentType->Shape.Get();
			int32 FieldIndex = Shape->GetFieldIndex(FieldName);
			const VShape::VEntry& Field = Shape->GetField(FieldIndex);
			switch (Field.Type)
			{
				case EFieldType::Offset:
				{
					checkSlow(Object->IsA<VValueObject>());
					VRef& Var = VRef::New(Context, ValueDomainOperand);
					Var.SetNonTransactionally(Context, ValueOperand);
					UNIFY_NON_TRAILED(Object->GetFieldData(*EmergentType->CppClassInfo)[Field.Index], Var);
					break;
				}

				case EFieldType::FVerseProperty:
				{
					checkSlow(Wrapper && Object->IsA<VNativeStruct>());
					VRef& Var = VRef::New(Context, ValueDomainOperand);
					Var.SetNonTransactionally(Context, ValueOperand);

					VRestValue& Slot = *Field.UProperty->ContainerPtrToValuePtr<VRestValue>(Object->GetData(*EmergentType->CppClassInfo));
					if (GUObjectLeniency)
					{
						UNIFY_NON_TRAILED(Slot, Var);
					}
					else
					{
						Slot.SetTransactionally(Context, Var);
					}

					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, Var);
					}
					break;
				}

				case EFieldType::Constant:
				{
					VAccessor& Accessor = Field.Value.Get().StaticCast<VAccessor>();
					VAccessorRef& Ref = VAccessorRef::New(Context, Self, Accessor);
					if (GUObjectLeniency)
					{
						FOpResult Result = CallSetter(Op, Ref, ValueOperand, NextPC, IncomingEffectToken);
						OP_RESULT_HELPER(Result);
					}
					else
					{
						VAccessorSuspension& Setter = VAccessorSuspension::New(Context, Ref, ValueOperand);
						if (TokenOperand == VValue::CreateFieldMarker())
						{
							TokenOperand = Setter;
						}
						else
						{
							TokenOperand.StaticCast<VAccessorSuspension>().Append(Context, Setter);
						}
					}
					if (Wrapper)
					{
						if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
						{
							UNIFY(Placeholder, Ref);
						}
					}
					break;
				}

				case EFieldType::FProperty:
				case EFieldType::FPropertyVar:
					V_DIE("Field %ls has an unsupported type; cannot initialize!", *FieldName.AsString());
					break;
			}
		}
		else if (UObject* NativeObject = ObjectOperand.ExtractUObject())
		{
			UVerseClass* Class = CastChecked<UVerseClass>(NativeObject->GetClass());
			VShape& Shape = Class->Shape.Get(Context).StaticCast<VShape>();
			int32 FieldIndex = Shape.GetFieldIndex(FieldName);
			const VShape::VEntry& Field = Shape.GetField(FieldIndex);
			switch (Field.Type)
			{
				case EFieldType::FPropertyVar:
				{
					FOpResult Result = GUObjectLeniency
										 ? VNativeRef::Set<EWriteMode::NonTransactional>(Context, nullptr, nullptr, NativeObject, Field.UProperty, ValueOperand)
										 : VNativeRef::Set<EWriteMode::Transactional>(Context, NativeObject, Field.UProperty, NativeObject, Field.UProperty, ValueOperand);
					OP_RESULT_HELPER(Result);
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, VNativeRef::New(Context, NativeObject, Field.UProperty, Field.bPredicts));
					}
					break;
				}

				case EFieldType::FVerseProperty:
				{
					VRef& Var = VRef::New(Context, ValueDomainOperand);
					Var.SetNonTransactionally(Context, ValueOperand);
					VRestValue& Slot = *Field.UProperty->ContainerPtrToValuePtr<VRestValue>(NativeObject);
					if (LIKELY(Slot.CanDefQuickly()) && GUObjectArray.IsDisregardForGC(NativeObject))
					{
						Var.AddRef(Context);

						if (GUObjectLeniency)
						{
							Slot.Set(Context, Var);
						}
						else
						{
							Slot.SetTransactionally(Context, Var);
						}
					}
					else
					{
						if (GUObjectLeniency)
						{
							UNIFY_NON_TRAILED(Slot, Var);
						}
						else
						{
							V_DIE_UNLESS(Slot.CanDefQuickly());
							Slot.SetTransactionally(Context, Var);
						}
					}
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, Var);
					}
					break;
				}

				case EFieldType::Constant:
				{
					VAccessor& Accessor = Field.Value.Get().StaticCast<VAccessor>();
					VAccessorRef& Ref = VAccessorRef::New(Context, Self, Accessor);
					if (GUObjectLeniency)
					{
						FOpResult Result = CallSetter(Op, Ref, ValueOperand, NextPC, IncomingEffectToken);
						OP_RESULT_HELPER(Result);
					}
					else
					{
						VAccessorSuspension& Setter = VAccessorSuspension::New(Context, Ref, ValueOperand);
						if (TokenOperand == VValue::CreateFieldMarker())
						{
							TokenOperand = Setter;
						}
						else
						{
							TokenOperand.StaticCast<VAccessorSuspension>().Append(Context, Setter);
						}
					}
					if (VValue Placeholder = Wrapper->UnifyField(Context, FieldIndex))
					{
						UNIFY(Placeholder, Ref);
					}
					break;
				}

				case EFieldType::Offset:
				case EFieldType::FProperty:
					V_DIE("Field %ls has an unsupported type; cannot initialize!", *FieldName.AsString());
					break;
			}
		}
		else
		{
			V_DIE("Unsupported object operand to InitializeVar");
		}

		// TODO(SOL-8560): CallSetter() does not call the setter function
		// immediately. Instead, the frame is setup for the call and the PC is
		// set to the setter function. If the setter suspends, then we will
		// define Op.Dest too early, allowing instructions that should wait on
		// Op.TokenDest to run before the setter has complete. We need only define
		// Op.TokenDest once the setter has complete.
		DEF(TokenDestValue, TokenOperand);
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult SetFieldImpl(
		OpType& Op,
		FOp*& NextPC,
		VValue& IncomingEffectToken)
	{
		VValue CurrentLiveTask = GetLiveTask(Op);
		VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);
		VValue Value = GetOperand(Op.Value);
		VUniqueString& FieldName = *Op.Name.Get();

		// This is only used for setting into a deeply mutable struct.
		// However, this code should just work for setting fields var
		// fields in a class when we stop boxing those fields in a VRef.
		if (VObject* Object = ObjectOperand.DynamicCast<VObject>())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);

			const VEmergentType* EmergentType = Object->GetEmergentType();
			VShape* Shape = EmergentType->Shape.Get();
			const VShape::VEntry* Field = Shape->GetField(FieldName);
			if (Field->Type == EFieldType::Offset)
			{
				VRestValue& FieldValue = Object->GetFieldData(*EmergentType->CppClassInfo)[Field->Index];
				if (VRef* Ref = FieldValue.GetRaw().ExtractTransparentRef())
				{
					return RefSetImpl(*Ref, Value, IncomingEffectToken, CurrentLiveTask);
				}
				FieldValue.SetTransactionally(Context, Value);
				return FOpResult{FOpResult::Return};
			}
			VNativeStruct& NativeStruct = ObjectOperand.StaticCast<VNativeStruct>();
			if (Field->Type == EFieldType::FProperty)
			{
				FOpResult Result = VNativeRef::Set<EWriteMode::Transactional>(Context, &NativeStruct, Field->UProperty, NativeStruct.GetData(*EmergentType->CppClassInfo), Field->UProperty, Value);
				OP_RESULT_HELPER(Result);
			}
			else if (Field->Type == EFieldType::FVerseProperty)
			{
				VRestValue* FieldValue = Field->UProperty->ContainerPtrToValuePtr<VRestValue>(Object->GetData(*EmergentType->CppClassInfo));
				if (VRef* Ref = FieldValue->GetRaw().ExtractTransparentRef())
				{
					return RefSetImpl(*Ref, Value, IncomingEffectToken, CurrentLiveTask);
				}
				FieldValue->SetTransactionally(Context, Value);
			}
			else
			{
				V_DIE("Field %ls has an unsupported type; cannot set!", *FieldName.AsString());
			}
			return FOpResult{FOpResult::Return};
		}
		if (ObjectOperand.IsUObject())
		{
			REQUIRE_CONCRETE(IncomingEffectToken);

			// TODO: Implement this when we stop boxing fields in VRefs.
			VERSE_UNREACHABLE();
		}
		if (VAccessorRef* AccessorRef = ObjectOperand.DynamicCast<VAccessorRef>())
		{
			// for accessors which are expecting a 'string', ie:
			//   SetAS(:accessor, J:int, Member:string, K:int, Value:int)<transacts><decides>:void
			//   set T.AS[0].I = 666 <-- we are grabbing `accessor, 0, '<verse_path_to>I'`
			// we must trim the verse-path from our field names
			VUniqueString& Field = VUniqueString::New(Context, Verse::Names::RemoveQualifier(FieldName.AsStringView()));
			VAccessorRef& NewAccessorRef = VAccessorRef::New(Context, *AccessorRef, Field);
			return CallSetter(Op, NewAccessorRef, Value, NextPC, IncomingEffectToken);
		}
		if (VNativeRef* NativeRef = ObjectOperand.DynamicCast<VNativeRef>())
		{
			VValue FieldValue = NativeRef->LoadField(Context, FieldName);
			if (UNLIKELY(FieldValue.IsUninitialized()))
			{
				RAISE_RUNTIME_ERROR_CODE(Context, ERuntimeDiagnostic::ErrRuntime_InvalidRef);
				return {FOpResult::Error};
			}
			return FieldValue.StaticCast<VNativeRef>().Set(Context, Value);
		}
		V_DIE("Unsupported operand to a `SetField` operation!");
	}

	template <typename OpType>
	FOpResult CreateFieldImpl(
		OpType& Op,
		FOp*& NextPC,
		const VValue& IncomingEffectToken)
	{
		if (!IsSuspensionOp<OpType>() && !GUObjectLeniency)
		{
			BumpEffectEpoch();
			if (UNLIKELY(IncomingEffectToken.IsPlaceholder()))
			{
				return SuspendOnLeniencyIndicator(Op, IncomingEffectToken);
			}
		}

		VValue TokenOperand = GetOperand(Op.Token);
		if (UNLIKELY(TokenOperand.IsPlaceholder()))
		{
			return SuspendOnLeniencyIndicator(Op, TokenOperand);
		}
		VValue ObjectOperand = GetOperand(Op.Object);
		if (UNLIKELY(ObjectOperand.IsPlaceholder()))
		{
			return SuspendOnLeniencyIndicator(Op, ObjectOperand);
		}

		auto DoImpl = [&] {
			V_DIE_UNLESS_MSG(ObjectOperand.IsCell(), "Unsupported object operand to a `CreateField` operation!")
			VCell& Cell = ObjectOperand.AsCell();
			uint32 InEmergentType = Cell.EmergentTypeOffset;
			FCreateFieldCacheCase CachedCase;
			if constexpr (IsInlineCacheOp<OpType>())
			{
				// Load one entry and read everything through the local: the address dependency orders the reads; no fence.
				// Its type keeps it alive while the guard can match.
				const VCreateFieldCacheEntry* Entry = Op.Cache;
				TSAN_AFTER(&Op.Cache);

				// A stale opcode is harmless: the handler picks the representation from the cell's class
				// and CreateFieldCached switches on the entry's kind.
				if (Entry && Entry->SourceEmergentTypeOffset == InEmergentType)
				{
					CachedCase = Entry->Case;
				}
			}

			// The result of CreateField indicates whether the field has already been created, either
			// by a previous initializer or as a constant entry in the object's shape.
			//
			// For VValueObjects, this state is currently tracked in the fields themselves, using the
			// uninitialized `VValue()`. Native types don't have sentinel values like this, so they are
			// wrapped in VNativeConstructorWrapper which uses a separate map.
			//
			// Constructors and class bodies use JumpIfInitialized on this result to skip overridden
			// initializers, so the uninitialized `VValue()` indicates that the field is new.
			if constexpr (std::is_same_v<OpType, FOpCreateFieldICValueObjectConstant> || std::is_same_v<OpType, FOpCreateFieldICValueObjectField>)
			{
				if (VValueObject* Object = Cell.DynamicCast<VValueObject>();
					Object && CachedCase)
				{
					if (!Object->CreateFieldCached(Context, CachedCase))
					{
						NextPC = Op.OnFailure.GetLabeledPC();
						if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
						{
							LeniencyIndicator.StaticCast<VFastFailureContext>().bFailed = true;
						}
					}
					return FOpResult{FOpResult::Return};
				}

				VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::Changed);
			}

			if constexpr (std::is_same_v<OpType, FOpCreateFieldICNativeStruct> || std::is_same_v<OpType, FOpCreateFieldICUObject>)
			{
				if (VNativeConstructorWrapper* WrappedObject = Cell.DynamicCast<VNativeConstructorWrapper>();
					WrappedObject && CachedCase)
				{
					if (!WrappedObject->CreateFieldCached(Context, CachedCase))
					{
						NextPC = Op.OnFailure.GetLabeledPC();
						if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
						{
							LeniencyIndicator.StaticCast<VFastFailureContext>().bFailed = true;
						}
					}
					return FOpResult{FOpResult::Return};
				}

				VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::Changed);
			}

			VUniqueString& FieldName = *Op.Name.Get();
			FCreateFieldCacheCase CacheCase;
			if (VNativeConstructorWrapper* WrappedObject = Cell.DynamicCast<VNativeConstructorWrapper>())
			{
				if (!WrappedObject->CreateField(Context, FieldName, &CacheCase))
				{
					NextPC = Op.OnFailure.GetLabeledPC();
					if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
					{
						LeniencyIndicator.StaticCast<VFastFailureContext>().bFailed = true;
					}
				}
			}
			else if (VValueObject* Object = Cell.DynamicCast<VValueObject>())
			{
				if (!Object->CreateField(Context, FieldName, &CacheCase))
				{
					NextPC = Op.OnFailure.GetLabeledPC();
					if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
					{
						LeniencyIndicator.StaticCast<VFastFailureContext>().bFailed = true;
					}
				}
			}
			else
			{
				V_DIE("Unsupported object operand to a `CreateField` operation!");
			}

			if constexpr (IsCreateFieldOp<OpType>())
			{
				EOpcode NewOpcode;
				switch (CacheCase.Kind)
				{
					case FCreateFieldCacheCase::EKind::ValueObjectConstant:
						NewOpcode = EOpcode::CreateFieldICValueObjectConstant;
						break;
					case FCreateFieldCacheCase::EKind::ValueObjectField:
						NewOpcode = EOpcode::CreateFieldICValueObjectField;
						break;
					case FCreateFieldCacheCase::EKind::NativeStruct:
						NewOpcode = EOpcode::CreateFieldICNativeStruct;
						break;
					case FCreateFieldCacheCase::EKind::UObject:
						NewOpcode = EOpcode::CreateFieldICUObject;
						break;
					case FCreateFieldCacheCase::EKind::Invalid:
						return FOpResult{FOpResult::Return};
				}

				if constexpr (std::is_same_v<OpType, FOpCreateField>)
				{
					VVM_PROFILE_OP_IC_MISS(EInterpreterICMiss::FirstFill);
				}

				// Share the source type's entry and publish it before the opcode.
				// Readers use the entry's kind, not the opcode, so the opcode store needs no ordering.
				VCreateFieldCacheEntry& Entry = FHeap::EmergentTypeOffsetToPtr(InEmergentType)->GetOrCreateCreateFieldCacheEntry(Context, FieldName, CacheCase);
				TSAN_BEFORE(&Op.Cache);
				StoreStoreFence();
				Op.Cache = &Entry;
				Op.Opcode = NewOpcode;
			}

			return FOpResult{FOpResult::Return};
		};

		FOpResult Result = DoImpl();

		if (Result.IsReturn() && !IsSuspensionOp<OpType>() && !GUObjectLeniency)
		{
			UNIFY_NON_TRAILED(EffectToken, IncomingEffectToken);
		}
		return Result;
	}

	template <typename OpType>
	FOpResult CreateFieldSuspensionImpl(OpType& Op, FOp*& NextPC, const VValue& IncomingEffectToken)
	{
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) {
			return CreateFieldImpl(Op, NextPC, IncomingEffectToken);
		});
	}

	template <typename OpType>
	FOpResult UnifyNativeObjectImpl(OpType& Op, FOp*& NextPC, VValue& IncomingEffectToken)
	{
		VValue TokenOperand = GetOperand(Op.Token);
		REQUIRE_CONCRETE(TokenOperand);

		VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);

		if (VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>())
		{
			for (int32 FieldIndex = 0; FieldIndex < Wrapper->NumFields; ++FieldIndex)
			{
				REQUIRE_CONCRETE(Wrapper->Fields[FieldIndex].Get(Context));
			}
			UNIFY(Wrapper->SelfPlaceholder, Wrapper->WrappedObject());
		}

		if (!GUObjectLeniency)
		{
			// Pass nullptr for NextPC so these always use nested interpreter instances.
			FOp* NullNextPC = nullptr;

			// Call postponed setters.
			if (VAccessorSuspension* Setters = TokenOperand.DynamicCast<VAccessorSuspension>())
			{
				VAccessorSuspension* Setter = Setters;
				do
				{
					FOpResult Result = CallSetter(Op, *Setter->Ref, Setter->Value.Get(), NullNextPC, IncomingEffectToken);
					OP_RESULT_HELPER(Result);

					Setter = Setter->Next.Get();
				}
				while (Setter != Setters);
			}

			// Call postponed blocks.
			VClass* Class = nullptr;
			if (VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>())
			{
				ObjectOperand = Wrapper->WrappedObject();
			}
			if (VObject* Object = ObjectOperand.DynamicCast<VObject>())
			{
				Class = &Object->GetEmergentType()->Type->StaticCast<VClass>();
			}
			else if (UObject* NativeObject = ObjectOperand.ExtractUObject())
			{
				UClass* NativeClass = NativeObject->GetClass();
				if (UVerseClass* VerseClass = Cast<UVerseClass>(NativeClass))
				{
					Class = VerseClass->Class.Get();
				}
				else
				{
					Class = &GlobalProgram->LookupImport(Context, NativeClass)->StaticCast<VClass>();
				}
			}
			if (Class->Kind == VClass::EKind::Class)
			{
				VRestValue* Dest = nullptr;
				TArrayView<FValueOperand> Arguments;
				TArrayView<TWriteBarrier<VUniqueString>> NamedArguments;
				TArrayView<FValueOperand> NamedArgumentValues;
				FOpResult Result = CallFunction(
					Op,
					Class->GetBlocks(),
					ObjectOperand,
					Arguments,
					NamedArguments,
					NamedArgumentValues,
					Dest,
					NullNextPC,
					IncomingEffectToken);
				OP_RESULT_HELPER(Result)
			}
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult UnwrapNativeConstructorWrapperImpl(OpType& Op)
	{
		// Unwrap the native object and return it, while throwing away the wrapper object.
		const VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);

		if (VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>())
		{
			DEF(Op.Dest, Wrapper->SelfPlaceholder.Get(Context));
		}
		else if (VObject* VerseObject = ObjectOperand.DynamicCast<VObject>())
		{
			DEF(Op.Dest, *VerseObject);
		}
		else if (UObject* UEObject = ObjectOperand.ExtractUObject())
		{
			DEF(Op.Dest, UEObject);
		}
		else
		{
			auto Got = ObjectOperand.ToString(Context, EValueStringFormat::VerseSyntax);
			V_DIE("The `UnwrapNativeConstructorWrapper` opcode only wrapped/unwrapped objects; unrecognized operand type (%s) indicates a problem in the codegen!", ToCStr(Got));
		}
		// The wrapper object should naturally get GC'ed after this in the next cycle, since it's only referenced when
		// we first create the native object.
		return FOpResult{FOpResult::Return};
	}

	template <typename OpType>
	FOpResult InitializerSelfImpl(OpType& Op)
	{
		// Unlike UnwrapNativeConstructorWrapper, produce the wrapped object itself rather than SelfPlaceholder, which
		// only resolves once construction completes. Field initializers that need the object being constructed (e.g.
		// to store a back pointer in a subobject) cannot wait for that.
		const VValue ObjectOperand = GetOperand(Op.Object);
		REQUIRE_CONCRETE(ObjectOperand);

		VValue Object;
		if (VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>())
		{
			Object = Wrapper->WrappedObject();
		}
		else if (ObjectOperand.IsCellOfType<VObject>() || ObjectOperand.IsUObject())
		{
			Object = ObjectOperand;
		}
		else
		{
			RAISE_RUNTIME_ERROR_FORMAT(Context, ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("`InitializerSelf` was called outside of an object's field initializers."));
			return {FOpResult::Error};
		}

		// Best effort, since this op cannot see the field that receives the result: UE copies a CDO or archetype instead
		// of running this initializer, so refuse one whose class has dynamic subobject instancing off.
		UObject* UEObject = Object.ExtractUObject();
		if (UEObject
			&& UEObject->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
			&& !UEObject->GetClass()->ShouldUseDynamicSubobjectInstancing())
		{
			RAISE_RUNTIME_ERROR_FORMAT(Context, ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("`InitializerSelf` needs dynamic subobject instancing, which is off for %s."), *UEObject->GetClass()->GetName());
			return {FOpResult::Error};
		}

		DEF(Op.Dest, Object);
		return FOpResult{FOpResult::Return};
	}

	template <typename OpType>
	FOpResult BeginProfileBlockImpl(OpType& Op)
	{
		DEF(Op.Dest, VInt(Context, BitCast<int64>(FPlatformTime::Cycles64())));

		FVerseProfilingDelegates::RaiseBeginProfilingEvent();

		return FOpResult{FOpResult::Return};
	}

	template <typename OpType>
	FOpResult EndProfileBlockImpl(OpType& Op)
	{
		const uint64_t WallTimeEnd = FPlatformTime::Cycles64();

		const uint64_t WallTimeStart = BitCast<uint64_t>(GetOperand(Op.WallTimeStart).AsInt().AsInt64());
		const double WallTimeTotal = FPlatformTime::ToMilliseconds64(WallTimeEnd - WallTimeStart);

		// Build the locus
		const VUniqueString* SnippetPath = Op.SnippetPath.Get();
		TOptional<FUtf8String> SnippetPathStr = SnippetPath->AsOptionalUtf8String();

		const FProfileLocus Locus = {
			.BeginRow = GetOperand(Op.BeginRow).AsUint32(),
			.BeginColumn = GetOperand(Op.BeginColumn).AsUint32(),
			.EndRow = GetOperand(Op.EndRow).AsUint32(),
			.EndColumn = GetOperand(Op.EndColumn).AsUint32(),
			.SnippetPath = SnippetPathStr ? SnippetPathStr.GetValue() : "",
		};

		const VValue UserTag = GetOperand(Op.UserTag);
		const VCell& UserTagCell = UserTag.AsCell();
		const FUtf8StringView UserTagStr = UserTag.AsCell().StaticCast<VArray>().AsStringView();

		FVerseProfilingDelegates::RaiseEndProfilingEvent(UserTagStr.Len() ? reinterpret_cast<const char*>(UserTagStr.GetData()) : "", WallTimeTotal, Locus);

		return FOpResult{FOpResult::Return};
	}

	template <typename OpType>
	FOpResult BeginAwaitImpl(OpType& Op, FOp*& NextPC, VValue IncomingEffectToken)
	{
		V_DIE_IF(Task->bAwaitInitializing);
		V_DIE_IF(Task->AwaitPC);
		Task->bAwaitInitializing = true;
		Task->BumpAwaitArmingEpoch(Context);
		Task->AwaitPC = NextPC;
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult AwaitSuccessImpl(OpType& Op, FOp*& NextPC, VValue IncomingEffectToken)
	{
		if (Op.bArmAndFail && Task->bAwaitInitializing)
		{
			FAIL();
		}
		else
		{
			// Leaving the await ages out the awaiter entries its passes registered, so the collector prunes them.
			Task->bAwaitInitializing = false;
			Task->BumpAwaitArmingEpoch(Context);
			Task->AwaitPC = nullptr;
		}
		return {FOpResult::Return};
	}

	template <typename OpType>
	FOpResult EndAwaitImpl(OpType& Op, FOp*& NextPC, VValue IncomingEffectToken)
	{
		V_DIE_UNLESS(Task->AwaitPC);
		Task->bAwaitInitializing = false;
		Task->AwaitPC = nullptr;
		return {FOpResult::Return};
	}

	bool EqFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		ECompares Cmp = VValue::Equal(Context, Lhs, Rhs, [](VValue Left, VValue Right) {});
		return Cmp == ECompares::Eq;
	}

	bool NeqFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		ECompares Cmp = VValue::Equal(Context, Lhs, Rhs, [](VValue Left, VValue Right) {});
		return Cmp == ECompares::Neq;
	}

	bool LtFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		if (Lhs.IsInt() && Rhs.IsInt())
		{
			if (!VInt::Lt(Context, Lhs.AsInt(), Rhs.AsInt()))
			{
				return false;
			}
		}
		else if (Lhs.IsFloat() && Rhs.IsFloat())
		{
			if (!(Lhs.AsFloat() < Rhs.AsFloat()))
			{
				return false;
			}
		}
		else if (Lhs.IsCellOfType<VRational>() || Rhs.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(Lhs);
			VRational& RightRational = PrepareRationalSourceHelper(Rhs);
			if (!VRational::Lt(Context, LeftRational, RightRational))
			{
				return false;
			}
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Lt` operation!");
		}

		return true;
	}

	bool LteFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		if (Lhs.IsInt() && Rhs.IsInt())
		{
			if (!VInt::Lte(Context, Lhs.AsInt(), Rhs.AsInt()))
			{
				return false;
			}
		}
		else if (Lhs.IsFloat() && Rhs.IsFloat())
		{
			if (!(Lhs.AsFloat() <= Rhs.AsFloat()))
			{
				return false;
			}
		}
		else if (Lhs.IsCellOfType<VRational>() || Rhs.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(Lhs);
			VRational& RightRational = PrepareRationalSourceHelper(Rhs);
			if (!VRational::Lte(Context, LeftRational, RightRational))
			{
				return false;
			}
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Lte` operation!");
		}

		return true;
	}

	bool GtFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		if (Lhs.IsInt() && Rhs.IsInt())
		{
			if (!VInt::Gt(Context, Lhs.AsInt(), Rhs.AsInt()))
			{
				return false;
			}
		}
		else if (Lhs.IsFloat() && Rhs.IsFloat())
		{
			if (!(Lhs.AsFloat() > Rhs.AsFloat()))
			{
				return false;
			}
		}
		else if (Lhs.IsCellOfType<VRational>() || Rhs.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(Lhs);
			VRational& RightRational = PrepareRationalSourceHelper(Rhs);
			if (!VRational::Gt(Context, LeftRational, RightRational))
			{
				return false;
			}
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Gt` operation!");
		}

		return true;
	}

	bool GteFastFailImplHelper(VValue Lhs, VValue Rhs)
	{
		if (Lhs.IsInt() && Rhs.IsInt())
		{
			if (!VInt::Gte(Context, Lhs.AsInt(), Rhs.AsInt()))
			{
				return false;
			}
		}
		else if (Lhs.IsFloat() && Rhs.IsFloat())
		{
			if (!(Lhs.AsFloat() >= Rhs.AsFloat()))
			{
				return false;
			}
		}
		else if (Lhs.IsCellOfType<VRational>() || Rhs.IsCellOfType<VRational>())
		{
			VRational& LeftRational = PrepareRationalSourceHelper(Lhs);
			VRational& RightRational = PrepareRationalSourceHelper(Rhs);
			if (!VRational::Gte(Context, LeftRational, RightRational))
			{
				return false;
			}
		}
		else
		{
			V_DIE("Unsupported operands were passed to a `Gte` operation!");
		}

		return true;
	}

	FOpResult NeqImplHelper(VValue LeftSource, VValue RightSource)
	{
		VValue ToSuspendOn;
		// This returns true for placeholders, so if we see any placeholders,
		// we're not yet done checking for inequality because we need to
		// check the concrete values.
		ECompares Cmp = VValue::Equal(Context, LeftSource, RightSource, [&](VValue Left, VValue Right) {
			checkSlow(Left.IsPlaceholder() || Right.IsPlaceholder());
			if (!ToSuspendOn)
			{
				ToSuspendOn = Left.IsPlaceholder() ? Left : Right;
			}
		});

		if (Cmp == ECompares::Neq)
		{
			return {FOpResult::Return};
		}
		REQUIRE_CONCRETE(ToSuspendOn);
		FAIL();
	}

	FOpResult LtImplHelper(VValue LeftSource, VValue RightSource)
	{
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);
		if (!LtFastFailImplHelper(LeftSource, RightSource))
		{
			FAIL();
		}
		return {FOpResult::Return};
	}

	FOpResult LteImplHelper(VValue LeftSource, VValue RightSource)
	{
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);
		if (!LteFastFailImplHelper(LeftSource, RightSource))
		{
			FAIL();
		}
		return {FOpResult::Return};
	}

	FOpResult GtImplHelper(VValue LeftSource, VValue RightSource)
	{
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);
		if (!GtFastFailImplHelper(LeftSource, RightSource))
		{
			FAIL();
		}
		return {FOpResult::Return};
	}

	FOpResult GteImplHelper(VValue LeftSource, VValue RightSource)
	{
		REQUIRE_CONCRETE(LeftSource);
		REQUIRE_CONCRETE(RightSource);
		if (!GteFastFailImplHelper(LeftSource, RightSource))
		{
			FAIL();
		}
		return {FOpResult::Return};
	}

	V_PGO_COLD FORCENOINLINE void HandleHandshakeSlowpath()
	{
		if (Context.IsRuntimeErrorRequested())
		{
			const ERuntimeDiagnostic Diagnostic = Context.GetRequestedRuntimeError();
			Context.ClearRuntimeErrorRequest();

			// Guards against the unlikely-but-not-impossible case of getting two watchdog timeouts back-to-back.
			if (State.PC != &ThrowRuntimeErrorSentry)
			{
				RAISE_RUNTIME_ERROR_CODE(Context, Diagnostic);
				State.PC = &ThrowRuntimeErrorSentry;
			}
			return;
		}

		if (FDebugger* Debugger = GetDebugger(); Debugger && State.PC != &StopInterpreterSentry)
		{
			Debugger->Notify(Context, *State.PC, *State.Frame, *Task);
		}

		if (FSamplingProfiler* Sampler = GetRunningSamplingProfiler())
		{
			if (const uint32 SleepCycles = Sampler->SampleRequestSleepCycles.exchange(0, std::memory_order_relaxed))
			{
				Sampler->Sample(Context, SleepCycles);
			}
		}
	}

	template <typename OpType>
	FOpResult ArrayIndexFastFailImpl(OpType& Op, FOp*& NextPC)
	{
		return FastFailHelper(Op, NextPC, Op.Array, Op.Index, [&](VValue Callee, VValue Argument) {
			if (VArray* Array = Callee.DynamicCast<VArray>())
			{
				// Bounds check since this index access in Verse is fallible.
				if (!Argument.IsUint32() || !Array->IsInBounds(Argument.AsUint32()))
				{
					FAIL();
				}
				return FOpResult{FOpResult::Return, Array->GetValue(Argument.AsUint32())};
			}
			if (VMutableArray* MutableArray = Callee.DynamicCast<VMutableArray>())
			{
				// Bounds check since this index access in Verse is fallible.
				if (!Argument.IsUint32())
				{
					FAIL();
				}
				uint32 Index = Argument.AsUint32();
				if (!MutableArray->IsInBounds(Index))
				{
					FAIL();
				}
				VValue Element = UnwrapTransparentRef(Context, MutableArray->GetValue(Index), Task, [&](VValue Element) {
					AUTORTFM_SANITIZER_DISABLE_SCOPE();
					MutableArray->SetValue(Context, Index, Element);
				});
				return FOpResult{FOpResult::Return, Element};
			}
			if (Callee.IsFalse())
			{
				FAIL();
			}
			V_DIE("Got non-array for `FOpArrayIndexFastFail`");
		});
	}

	template <typename OpType>
	FOpResult ArrayIndexFastFailSuspensionImpl(OpType& Op)
	{
		return FastFailSuspensionHelper(
			Op,
			[&](auto& Op, auto NextPC) {
				return ArrayIndexFastFailImpl(Op, NextPC);
			});
	}

	template <typename OpType>
	FOpResult QueryFastFailImpl(OpType& Op, FOp*& NextPC)
	{
		return FastFailHelper(Op, NextPC, Op.Source, FValueOperand(), [&](VValue Source, VValue Dummy) {
			return QueryImplHelper(Source);
		});
	}

	template <typename OpType>
	FOpResult QueryFastFailSuspensionImpl(OpType& Op)
	{
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) { return QueryFastFailImpl(Op, NextPC); });
	}

	template <typename OpType>
	FOpResult CanFastAppendToArrayFastFailImpl(OpType& Op, FOp*& NextPC)
	{
		return FastFailHelper(Op, NextPC, Op.Ref, Op.MaybeMutableArray, [&](VValue Ref, VValue MaybeMutableArray) {
			return CanFastAppendToArrayFastFailImplHelper(Ref, MaybeMutableArray);
		});
	}

	template <typename OpType>
	FOpResult CanFastAppendToArrayFastFailSuspensionImpl(OpType& Op)
	{
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) { return CanFastAppendToArrayFastFailImpl(Op, NextPC); });
	}

	template <typename OpType>
	FOpResult TypeCastFastFailImpl(OpType& Op, FOp*& NextPC)
	{
		return FastFailHelper(Op, NextPC, Op.Type, Op.Value, [&](VValue Type, VValue Value) {
			if (VType* Ty = Type.DynamicCast<VType>())
			{
				if (Ty->Subsumes(Context, Value))
				{
					return FOpResult{FOpResult::Return, Value};
				}
				else
				{
					return FOpResult{FOpResult::Fail};
				}
			}
			else
			{
				V_DIE("Got non-type for `FOpTypeCastFastFail`");
			}
		});
	}

	template <typename OpType>
	FOpResult TypeCastFastFailSuspensionImpl(OpType& Op)
	{
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) { return TypeCastFastFailImpl(Op, NextPC); });
	}

	template <typename OpType>
	FOpResult EqFastFailImpl(OpType& Op, FOp*& NextPC)
	{
		return FastFailHelper(Op, NextPC, Op.Lhs, Op.Rhs, [&](VValue Lhs, VValue Rhs) {
			return FOpResult{EqFastFailImplHelper(Lhs, Rhs) ? FOpResult::Return : FOpResult::Fail, Lhs};
		});
	}

	template <typename OpType>
	FOpResult EqFastFailSuspensionImpl(OpType& Op)
	{
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) { return EqFastFailImpl(Op, NextPC); });
	}

#define DECLARE_COMPARISON_OP_IMPL(OpName)                                                                            \
	template <typename OpType>                                                                                        \
	FOpResult OpName##Impl(OpType& Op)                                                                                \
	{                                                                                                                 \
		VValue LeftSource = GetOperand(Op.LeftSource);                                                                \
		VValue RightSource = GetOperand(Op.RightSource);                                                              \
		FOpResult Result = OpName##ImplHelper(LeftSource, RightSource);                                               \
		if (Result.IsReturn())                                                                                        \
		{                                                                                                             \
			/* success returns the left - value */                                                                    \
			Def(_FailureContext->Trail, Op.Dest, LeftSource);                                                         \
		}                                                                                                             \
		return Result;                                                                                                \
	}                                                                                                                 \
                                                                                                                      \
	template <typename OpType>                                                                                        \
	FOpResult OpName##FastFailImpl(OpType& Op, FOp*& NextPC)                                                          \
	{                                                                                                                 \
		return FastFailHelper(Op, NextPC, Op.Lhs, Op.Rhs, [&](VValue Lhs, VValue Rhs) {                               \
			return FOpResult{OpName##FastFailImplHelper(Lhs, Rhs) ? FOpResult::Return : FOpResult::Fail, Lhs};        \
		});                                                                                                           \
	}                                                                                                                 \
                                                                                                                      \
	template <typename OpType>                                                                                        \
	FOpResult OpName##FastFailSuspensionImpl(OpType& Op)                                                              \
	{                                                                                                                 \
		return FastFailSuspensionHelper(Op, [&](auto& Op, auto NextPC) { return OpName##FastFailImpl(Op, NextPC); }); \
	}

	DECLARE_COMPARISON_OP_IMPL(Neq)
	DECLARE_COMPARISON_OP_IMPL(Lt)
	DECLARE_COMPARISON_OP_IMPL(Lte)
	DECLARE_COMPARISON_OP_IMPL(Gt)
	DECLARE_COMPARISON_OP_IMPL(Gte)

	// TODO SOL-4461: Return should work with lenient execution of failure contexts.
	// We can't just logically execute the first Return we encounter during lenient
	// execution if the then/else when executed would've returned.
	//
	// We also need to figure out how to properly pop a frame off if the
	// failure context we're leniently executing returns. We could continue
	// to execute the current frame and just not thread through the effect
	// token, so no effects could happen. But that's inefficient.
	template <bool bTrailed, typename OpType>
	V_FORCEINLINE ECompares ReturnImpl(OpType& Op, FOp*& NextPC)
	{
		FTrail& Trail = _FailureContext->Trail;
		VValue IncomingEffectToken = EffectToken.Get(Context);

		{
			ECompares Result;
			if constexpr (bTrailed)
			{
				Result = Unify(Trail, State.Frame->ReturnSlot.EffectToken, IncomingEffectToken);
			}
			else
			{
				Result = UnifyNonTrailed(Trail, State.Frame->ReturnSlot.EffectToken, IncomingEffectToken);
			}
			checkSlow(Result == ECompares::Eq);
		}

		VValue Value = GetOperand(Op.Value);
		VFrame* Frame = State.Frame;

		// Snapshot before potentially popping a VStackFrame.
		VFrame* CallerFrame = Frame->CallerFrame;
		FOp* CallerPC = Frame->CallerPC;
		FReturnSlot& ReturnSlotRef = Frame->ReturnSlot;

		// Write the return slot before popping: it may point into Frame.
		// TODO: Add a test where this unification fails at the top level with no return continuation.
		ECompares Result;
		if constexpr (bTrailed)
		{
			Result = DefReturnSlotTrailed(Trail, ReturnSlotRef, Value);
		}
		else
		{
			Result = DefReturnSlot(Trail, ReturnSlotRef, Value);
		}

		if (Frame->IsStackFrame())
		{
			Context.PopStackFramesTo(Frame);
		}

		if (CallerFrame)
		{
			NextPC = CallerPC;
			State = FExecutionState(NextPC, CallerFrame);
		}
		else
		{
			NextPC = &StopInterpreterSentry;
		}

		return Result;
	}

#undef ENQUEUE_SUSPENSION
#undef FAIL
#undef YIELD
#undef RUNTIME_ERROR

	using FDispatchFn = V_PRESERVE_NONE FOpResult::EKind (*)(FInterpreter&);

	using FDispatchArray = TStaticArray<FDispatchFn, static_cast<FOpcodeInt>(EOpcode::OpcodeCount)>;
	inline static FDispatchArray TraceDispatchArray = {};
	inline static FDispatchArray NoTraceDispatchArray = {};

	struct FDispatchInstaller
	{
		FDispatchInstaller(FDispatchArray& DispatchArray, EOpcode Opcode, FDispatchFn Handler)
		{
			DispatchArray[static_cast<FOpcodeInt>(Opcode)] = Handler;
		}
	};

	template <bool bPrintTrace>
	static V_FORCEINLINE FDispatchFn GetDispatchFn(FOp* PC)
	{
		EOpcode Opcode{PC->Opcode};
		checkSlow(Opcode < EOpcode::OpcodeCount);

		FOpcodeInt OpInt{static_cast<FOpcodeInt>(Opcode)};
		FDispatchFn Fn;
		if constexpr (bPrintTrace)
		{
			Fn = TraceDispatchArray[OpInt];
		}
		else
		{
			Fn = NoTraceDispatchArray[OpInt];
		}

		checkSlow(Fn);
		return Fn;
	}

	template <bool bPrintTrace>
	static V_COLD V_NOSTACKPROT V_PRESERVE_NONE FORCENOINLINE
		FOpResult::EKind
		DispatchSlow(FInterpreter& Interpreter)
	{
		Interpreter.Context.CheckForHandshake([&Interpreter] {
			Interpreter.HandleHandshakeSlowpath();
		});

		if (V_PGO_UNLIKELY(Interpreter.UnblockedSuspensionQueue))
		{
			[[clang::musttail]] return DispatchSuspension<bPrintTrace>(Interpreter);
		}

		FDispatchFn Fn{GetDispatchFn<bPrintTrace>(Interpreter.State.PC)};
		[[clang::musttail]] return Fn(Interpreter);
	}

	template <bool bPrintTrace>
	static V_PRESERVE_NONE V_FORCEINLINE FOpResult::EKind Dispatch(FInterpreter& Interpreter)
	{
		FOp* PC = Interpreter.State.PC;
#if DO_GUARD_SLOW
		V_DIE_IF(Interpreter.OutermostEndPC
			&& Interpreter.Task == Interpreter.OutermostTask
			&& !Interpreter.State.Frame->CallerFrame
			&& PC != &StopInterpreterSentry
			&& PC != &ThrowRuntimeErrorSentry
			&& PC >= Interpreter.OutermostEndPC);
#endif

		if (UNLIKELY(Interpreter.Context.NeedsHandshake()))
		{
			[[clang::musttail]] return DispatchSlow<bPrintTrace>(Interpreter);
		}

		if (V_PGO_UNLIKELY(Interpreter.UnblockedSuspensionQueue))
		{
			[[clang::musttail]] return DispatchSuspension<bPrintTrace>(Interpreter);
		}

		FDispatchFn Fn{GetDispatchFn<bPrintTrace>(PC)};
		[[clang::musttail]] return Fn(Interpreter);
	}

	// Macros to be used in both the interpreter loops.
	// Parameterized over the implementation of BEGIN/END_OP_CASE as well as ENQUEUE_SUSPENSION, FAIL, YIELD, and RUNTIME_ERROR

#define OP_IMPL_HELPER(OpImpl, ...)                                 \
	FOpResult Result{FOpResult::Error};                             \
	V_INLINE_UNLESS_DEBUG_BUILD Result = OpImpl(Op, ##__VA_ARGS__); \
	OP_RESULT_HELPER(Result)

// Define an opcode implementation that may suspend as part of execution.
#define OP(OpName, ...) OP_WITH_IMPL(OpName, OpName##Impl, ##__VA_ARGS__)
#define OP_WITH_IMPL(OpName, OpImpl, ...) \
	BEGIN_OP_CASE(OpName)                 \
	OP_IMPL_HELPER(OpImpl, ##__VA_ARGS__) \
	END_OP_CASE(OpName)

// Macro definitions to be used in the main interpreter loop.

// We REQUIRE_CONCRETE on the effect token first because it obviates the need to capture
// the incoming effect token. If the incoming effect token is a placeholder, we will
// suspend, and we'll only resume after it becomes concrete.
#define OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(OpName, ...) OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(OpName, OpName##Impl, ##__VA_ARGS__)
#define OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(OpName, OpImpl, ...)                            \
	BEGIN_OP_CASE(OpName)                                                                              \
	{                                                                                                  \
		VValue IncomingEffectToken = EffectToken.Get(Context);                                         \
		BumpEffectEpoch();                                                                             \
		REQUIRE_CONCRETE(IncomingEffectToken);                                                         \
		OP_IMPL_HELPER(OpImpl, NextPC, static_cast<const VValue&>(IncomingEffectToken), ##__VA_ARGS__) \
		UNIFY_NON_TRAILED(EffectToken, IncomingEffectToken);                                           \
	}                                                                                                  \
	END_OP_CASE(OpName)

#define OP_IMPL_CAPTURES_EFFECT_TOKENS(OpName, ...) OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(OpName, OpName##Impl, ##__VA_ARGS__)
#define OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(OpName, OpImpl, ...)                                \
	BEGIN_OP_CASE(OpName)                                                                            \
	{                                                                                                \
		VValue IncomingEffectToken = EffectToken.Get(Context);                                       \
		FOpResult Result{FOpResult::Error};                                                          \
		V_INLINE_UNLESS_DEBUG_BUILD Result = OpImpl(Op, NextPC, IncomingEffectToken, ##__VA_ARGS__); \
		EffectToken.Set(Context, IncomingEffectToken);                                               \
		OP_RESULT_HELPER(Result);                                                                    \
	}                                                                                                \
	END_OP_CASE(OpName)

#define NEXT_OP(bSuspended, bFailed)   \
	if constexpr (bPrintTrace)         \
	{                                  \
		EndTrace(bSuspended, bFailed); \
	}                                  \
                                       \
	State.PC = NextPC;                 \
	return NullOpt;

#define BEGIN_OP_CASE(Name)                                                                          \
	template <bool bPrintTrace>                                                                      \
	V_FORCEINLINE TOptional<FOpResult::EKind> Name##InternalBody()                                   \
	{                                                                                                \
		VVM_PROFILE_OP_DISPATCH();                                                                   \
		if constexpr (bPrintTrace)                                                                   \
		{                                                                                            \
			BeginTrace();                                                                            \
		}                                                                                            \
		FOp##Name& Op = *static_cast<FOp##Name*>(State.PC);                                          \
		FOp* NextPC = BitCast<FOp*>(&Op + 1);

#define END_OP_CASE(Name)                                                                                          \
	NEXT_OP(false, false);                                                                                         \
	}                                                                                                              \
	template <bool bPrintTrace>                                                                                    \
	static V_PRESERVE_NONE V_NOSTACKPROT FOpResult::EKind Name##InternalDispatcher(                                \
		FInterpreter& Interpreter)                                                                                 \
	{                                                                                                              \
		if (const TOptional<FOpResult::EKind> Exit = Interpreter.Name##InternalBody<bPrintTrace>())                \
		{                                                                                                          \
			return *Exit;                                                                                          \
		}                                                                                                          \
		[[clang::musttail]] return Dispatch<bPrintTrace>(Interpreter);                                             \
	}                                                                                                              \
	inline static const FDispatchInstaller Name##TraceInstaller =                                                  \
		FDispatchInstaller(TraceDispatchArray, EOpcode::Name, &FInterpreter::Name##InternalDispatcher<true>);      \
	inline static const FDispatchInstaller Name##NoTraceInstaller =                                                \
		FDispatchInstaller(NoTraceDispatchArray, EOpcode::Name, &FInterpreter::Name##InternalDispatcher<false>);

#define ENQUEUE_SUSPENSION(Value)                               \
	VBytecodeSuspension& Suspension = VBytecodeSuspension::New( \
		Context,                                                \
		*FailureContext(),                                      \
		*Task,                                                  \
		BatchedRefs,                                            \
		*State.Frame->Procedure,                                \
		State.PC,                                               \
		MakeCaptures(Op));                                      \
	Value.EnqueueSuspension(Context, Suspension);               \
	++FailureContext()->SuspensionCount;                        \
	NEXT_OP(true, false)

#define FAIL()                                                                            \
	if (Fail() == FOpResult::Error)                                                       \
	{                                                                                     \
		return FOpResult::Error;                                                          \
	}                                                                                     \
	if (UnblockedSuspensionQueue)                                                         \
	{                                                                                     \
		/* Drain and unwind before Dispatch handles any handshake. */                     \
		return DispatchSuspensionBody<bPrintTrace>();                                     \
	}                                                                                     \
	if (!UnwindIfNeeded())                                                                \
	{                                                                                     \
		if constexpr (bPrintTrace)                                                        \
		{                                                                                 \
			EndTrace(false, true);                                                        \
		}                                                                                 \
		return FOpResult::Fail;                                                           \
	}                                                                                     \
	NextPC = State.PC;                                                                    \
	NEXT_OP(false, true)

#define YIELD()                         \
	AssertMayYield(Op);                 \
	Suspend(*Task, MakeReturnSlot(Op)); \
	switch (YieldIfNeeded(NextPC))      \
	{                                   \
		case FOpResult::Return:         \
			break;                      \
		case FOpResult::Yield:          \
			return FOpResult::Yield;    \
		case FOpResult::Error:          \
			return FOpResult::Error;    \
	}                                   \
	NextPC = State.PC;                  \
	NEXT_OP(false, false)

#define RUNTIME_ERROR(Value) return FOpResult::Error

#define UPDATE_EXECUTION_STATE(PC, Frame) \
	NextPC = PC;                          \
	State = FExecutionState(NextPC, Frame)

	OP(Add)
	OP(Sub)
	OP(Mul)
	OP(Div)
	OP(Mod)
	OP(Neg)

	OP(MutableAdd)

	OP(Neq)
	OP(Lt)
	OP(Lte)
	OP(Gt)
	OP(Gte)

	OP(LtFastFail, NextPC)
	OP(LteFastFail, NextPC)
	OP(GtFastFail, NextPC)
	OP(GteFastFail, NextPC)
	OP(EqFastFail, NextPC)
	OP(NeqFastFail, NextPC)
	OP(ArrayIndexFastFail, NextPC)
	OP(TypeCastFastFail, NextPC)
	OP(QueryFastFail, NextPC)

	OP(Query)

	OP(Melt)
	OP_IMPL_CAPTURES_EFFECT_TOKENS(Freeze)
	OP_IMPL_CAPTURES_EFFECT_TOKENS(FreezeIfAccessor)

	BEGIN_OP_CASE(NewRef)
	{
		if (UNLIKELY(Verse::FInstantiationScope::Get().bModuleTopLevel))
		{
			RAISE_RUNTIME_ERROR_FORMAT(Context,
				ERuntimeDiagnostic::ErrRuntime_UnimplementedGlobalVariable,
				TEXT("Can't create a var at module scope."));
			return FOpResult::Error;
		}

		DEF(Op.Dest, VRef::New(Context, GetOperand(Op.Domain)));
	}
	END_OP_CASE(NewRef)
	BEGIN_OP_CASE(NewPersistentOrSessionWeakMapRef)
	{
		DEF(Op.Dest, VRef::New(Context));
	}
	END_OP_CASE(NewPersistentOrSessionWeakMapRef)

	OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(RefGet)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(RefSet, RefSetImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(RefSetLive, RefSetImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(SetField, SetFieldImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(SetFieldLive, SetFieldImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallSet, CallSetImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallSetLive, CallSetImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallRemove, CallRemoveImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS(RefCallDomain)

	OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(FastAppendToArray)
	OP(CanFastAppendToArrayFastFail, NextPC)

	OP(NewOption)
	OP(NewUnionVariant)
	OP(GetUnionVariantPayload)
	OP(GetUnionVariantTag)
	OP(Length)
	OP_IMPL_CAPTURES_EFFECT_TOKENS(LengthWithEffects)
	OP(NewArray)
	OP(NewMutableArray)
	OP(NewMutableArrayWithCapacity)
	OP(ArrayAdd)
	OP(InPlaceMakeImmutable)
	OP(NewMap)
	OP(MapKey)
	OP(MapValue)

	OP(NewClass)
	OP(BindNativeClass)
	OP(EndModuleData)

	BEGIN_OP_CASE(ConstructNativeDefaultObject)
	{
		VValue ClassValue = GetOperand(Op.Class);
		VClass& Class = ClassValue.StaticCast<VClass>();
		UStruct* Struct = Class.GetOrCreateNativeType(Context);
		if (UVerseClass* VerseClass = Cast<UVerseClass>(Struct))
		{
			VValue IncomingEffectToken = EffectToken.Get(Context);
			FOpResult Result = Context.PushNativeFrame(FailureContext(), Task, BatchedRefs, IncomingEffectToken, /*Callee*/ nullptr, State.PC, State.Frame, [&] {
				return Class.ConstructNativeDefaultObject(Context);
			});
			if (Result.IsError())
			{
				return Result.Kind;
			}
			V_DIE_UNLESS(Result.IsReturn());
		}
	}
	END_OP_CASE(ConstructNativeDefaultObject)
	BEGIN_OP_CASE(LoadImport)
	{
		VValue ClassValue = GetOperand(Op.Class);
		VClass& Class = ClassValue.StaticCast<VClass>();

		VValue ImportPathValue = GetOperand(Op.ImportPath);
		const FTopLevelAssetPath ImportPath(ImportPathValue.StaticCast<VUniqueString>().AsStringView());

		GlobalProgram->PrepareImport(Context, ImportPath, Class);
		Context.PushImport(ImportPath);

		AssertMayYield(Op);
		Suspend(*Task, Class.NativeType.Follow());
		switch (YieldIfNeeded(NextPC))
		{
			case FOpResult::Return:
				break;
			case FOpResult::Yield:
				return FOpResult::Yield;
			case FOpResult::Error:
				return FOpResult::Error;
		}
		NextPC = State.PC;
	}
	END_OP_CASE(LoadImport)

	BEGIN_OP_CASE(JumpIfDefaultSubObject)
	{
		VValue ObjectOperand = GetOperand(Op.Object);
		V_DIE_IF(ObjectOperand.IsPlaceholder());
		if (VNativeConstructorWrapper* Wrapper = ObjectOperand.DynamicCast<VNativeConstructorWrapper>())
		{
			ObjectOperand = Wrapper->WrappedObject();
		}
		if (UObject* Object = ObjectOperand.ExtractUObject())
		{
			if (Object->HasAnyFlags(RF_DefaultSubObject))
			{
				NextPC = Op.OnDefaultSubObject.GetLabeledPC();
			}
		}
	}
	END_OP_CASE(JumpIfDefaultSubObject)

	// NOTE: These two instructions must run in the same FInterpreter as each other, because they push+pop InstantiationContext.
	BEGIN_OP_CASE(BeginModule)
	{
		VValue PackageOperand = GetOperand(Op.Package);
		VPackage& Package = PackageOperand.StaticCast<VPackage>();
		UPackage* Outer = Package.GetOrCreateUPackage(Context);
		UClass* Module = nullptr;
		{
			const FString ModuleName = FString(Op.ModuleName.Get()->AsStringView());
			V_DIE_IF(ModuleName.IsEmpty());
			Module = FindObject<UClass>(Outer, ModuleName);
			if (!Module)
			{
				Module = NewObject<UVerseModuleClass>(Outer, *ModuleName, RF_Public);
				UStruct* Super = UObject::StaticClass();
				Module->SetSuperStruct(Super);
				Module->PropertyLink = Super->PropertyLink;
				Module->Bind();
				Module->StaticLink(/* bRelinkExistingProperties = */ true);
				Module->CollectBytecodeAndPropertyReferencedObjectsRecursively();
				Module->AssembleReferenceTokenStream(/* bForce = */ true);
			}
		}
		UObject* ModuleCDO = nullptr;
		if (GUObjectLeniency)
		{
			ModuleCDO = Module->GetDefaultObject();
		}
		else
		{
			V_DIE_IF(EffectToken.Get(Context).IsPlaceholder());
			V_DIE_UNLESS(Context.NativeFrame()->IsCurrent(Context));
			FOpResult Result = Context.Close([&] {
				ModuleCDO = Module->GetDefaultObject();
			});
			if (!Result.IsReturn())
			{
				V_DIE_UNLESS(Result.IsError());
				RUNTIME_ERROR(Result.Value);
			}
		}
		V_DIE_UNLESS(ModuleCDO);

		InstantiationContext.Emplace(FInstantiationContext{.Outer = ModuleCDO, .Flags = RF_Public, .bModuleTopLevel = true});
		PackageContext.Emplace(Context.SetCurrentPackage(&Package));

		DEF(Op.Dest, Module);
	}
	END_OP_CASE(BeginModule)
	BEGIN_OP_CASE(EndModule)
	{
		PackageContext.RemoveAt(PackageContext.Num() - 1);
		InstantiationContext.RemoveAt(InstantiationContext.Num() - 1);

		VValue ModuleOperand = GetOperand(Op.Module);
		UClass* Module = CastChecked<UClass>(ModuleOperand.ExtractUObject());
		UObject* ModuleCDO = Module->GetDefaultObject();

		FOverridableManager::Get().Disable(ModuleCDO, /*bPropagateToSubObjects*/ true);
	}
	END_OP_CASE(EndModule)

	OP(LoadConstructor)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(NewObject, NewObjectImpl)
	OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(NewObjectICClass, NewObjectImpl)
	OP_WITH_IMPL(CreateField, CreateFieldImpl, NextPC, EffectToken.Get(Context))
	OP_WITH_IMPL(CreateFieldICValueObjectConstant, CreateFieldImpl, NextPC, EffectToken.Get(Context))
	OP_WITH_IMPL(CreateFieldICValueObjectField, CreateFieldImpl, NextPC, EffectToken.Get(Context))
	OP_WITH_IMPL(CreateFieldICNativeStruct, CreateFieldImpl, NextPC, EffectToken.Get(Context))
	OP_WITH_IMPL(CreateFieldICUObject, CreateFieldImpl, NextPC, EffectToken.Get(Context))
	OP_WITH_IMPL(UnifyField, UnifyFieldImpl, NextPC, EffectToken.Get(Context))
	OP_IMPL_CAPTURES_EFFECT_TOKENS(InitializeVar)
	OP_IMPL_CAPTURES_EFFECT_TOKENS(UnifyNativeObject)
	OP(UnwrapNativeConstructorWrapper)
	OP(InitializerSelf)

	OP_WITH_IMPL(LoadField, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldICOffset, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldICConstant, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldICFunction, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldICAccessor, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldForCall, LoadFieldImpl)
	OP_WITH_IMPL(LoadFieldForCallICFunction, LoadFieldImpl)
	OP(LoadFieldFromSuper)

	OP(NewScope)
	OP(NewFunction)
	OP(LoadParentScope)
	OP(LoadCapture)

	OP(BeginProfileBlock)
	OP(EndProfileBlock)

	BEGIN_OP_CASE(Err)
	{
		// If this is the stop interpreter sentry op, just return.
		if (&Op == &StopInterpreterSentry)
		{
			return FOpResult::Return;
		}
		// If this is the throw-runtime-error sentry op, then we've _already_ raised a runtime error.
		if (&Op == &ThrowRuntimeErrorSentry)
		{
			return FOpResult::Error;
		}
		// This is an actual Err opcode in the instruction stream.
		RAISE_RUNTIME_ERROR_CODE(Context, ERuntimeDiagnostic::ErrRuntime_Internal);
		return FOpResult::Error;
	}
	END_OP_CASE(Err)

	BEGIN_OP_CASE(Tracepoint)
	{
		VUniqueString& Name = *Op.Name.Get();
		UE_LOGF(LogVerseVM, Display, "Hit tracepoint: %ls", *Name.AsString());
	}
	END_OP_CASE(Tracepoint)

	BEGIN_OP_CASE(Move)
	{
		// TODO SOL-4459: This doesn't work with leniency and failure. For example,
		// if both Dest/Source are placeholders of split depth not of the current
		// context, a suspension should be enqueued on both `Dest` and `Source`.
		DEF(Op.Dest, GetOperand(Op.Source));
	}
	END_OP_CASE(Move)

	BEGIN_OP_CASE(Unify)
	{
		// TODO SOL-4459: This doesn't work with leniency and failure. For example,
		// if both Left/Right are placeholders of split depth not of the current
		// context, a suspension should be enqueued on both `Left` and `Right`.
		UNIFY(Op.Left, Op.Right);
	}
	END_OP_CASE(Unify)

	BEGIN_OP_CASE(UnifyNonComparable)
	{
		// TODO SOL-4459: This doesn't work with leniency and failure. For example,
		// if both Left/Right are placeholders of split depth not of the current
		// context, a suspension should be enqueued on both `Left` and `Right`.
		switch (Unify(_FailureContext->Trail, Op.Left, Op.Right))
		{
			case ECompares::Eq:
				break;
			case ECompares::Neq:
			case ECompares::Undecidable:
				FAIL();
			case ECompares::RuntimeError:
				RUNTIME_ERROR();
			default:
				VERSE_UNREACHABLE();
		}
	}
	END_OP_CASE(UnifyNonComparable)

	BEGIN_OP_CASE(ResetNonTrailed)
	{
		State.Frame->GetRegisters()[Op.Dest.Index].Reset(0);
	}
	END_OP_CASE(ResetNonTrailed)

	BEGIN_OP_CASE(Reset)
	{
		State.Frame->GetRegisters()[Op.Dest.Index].ResetTrailed(Context, _FailureContext->Trail, 0);
	}
	END_OP_CASE(Reset)

	BEGIN_OP_CASE(Jump)
	{
		NextPC = Op.JumpOffset.GetLabeledPC();
	}
	END_OP_CASE(Jump)

	BEGIN_OP_CASE(JumpIfInitialized)
	{
		VValue Val = GetOperand(Op.Source);
		if (!Val.IsUninitialized())
		{
			NextPC = Op.JumpOffset.GetLabeledPC();
		}
	}
	END_OP_CASE(JumpIfInitialized)

	BEGIN_OP_CASE(Switch)
	{
		VValue Which = GetOperand(Op.Which);
		TArrayView<FLabelOffset> Offsets = GetConstants(Op.JumpOffsets);
		NextPC = Offsets[Which.AsInt32()].GetLabeledPC();
	}
	END_OP_CASE(Switch)

	BEGIN_OP_CASE(BeginFailureContext)
	{
		if constexpr (DoStats)
		{
			TotalNumFailureContexts += 1.0;
		}

		VValue IncomingEffectToken = EffectToken.Get(Context);

		static_assert(std::is_trivially_destructible_v<VFailureContext>);
		void* Allocation = PopReusableFailureContext();
		if (!Allocation)
		{
			Allocation = FAllocationContext(Context).AllocateFastCell(sizeof(VFailureContext));
		}
		_FailureContext = new (Allocation) VFailureContext(
			Context,
			Task,
			_FailureContext,
			*State.Frame,
			IncomingEffectToken,
			BatchedRefs,
			Op.OnFailure.GetLabeledPC());

		if (IncomingEffectToken.IsPlaceholder())
		{
			BumpEffectEpoch();
			// This purposefully escapes the failure context.
			DoTransactionActionWhenEffectTokenIsConcrete<TransactAction::Start>(*FailureContext(), *Task, BatchedRefs, IncomingEffectToken, EffectToken.Get(Context));
		}
		else
		{
			_FailureContext->Transaction.Start(Context);
			++NumUnescapedFailureContexts;
		}
	}
	END_OP_CASE(BeginFailureContext)

	BEGIN_OP_CASE(EndFailureContext)
	{
		V_DIE_IF(_FailureContext->bFailed);   // We shouldn't have failed and still made it here.
		V_DIE_UNLESS(_FailureContext->Frame.Get()); // A null Frame indicates an artificial context from task resumption.

		if (_FailureContext->SuspensionCount)
		{
			// When we suspend inside of a failure context, we escape that failure context.
			V_DIE_UNLESS(NumUnescapedFailureContexts == 0);

			_FailureContext->bExecutedEndFailureContextOpcode = true;
			_FailureContext->ThenPC = NextPC;
			_FailureContext->DonePC = Op.Done.GetLabeledPC();

			if (_FailureContext->Parent)
			{
				++_FailureContext->Parent->SuspensionCount;
			}
			_FailureContext->BeforeThenEffectToken.Set(Context, EffectToken.Get(Context));
			EffectToken.Set(Context, _FailureContext->DoneEffectToken.Get(Context));
			NextPC = ClampToOutermostEndPC(Op.Done.GetLabeledPC());
			_FailureContext->Frame.Set(Context, &_FailureContext->Frame.Get()->CloneAsHeapFrameWithoutCallerInfo(Context));
		}
		else
		{
			_FailureContext->FinishedExecuting(Context);

			if (VValue IncomingEffectToken = EffectToken.Get(Context); IncomingEffectToken.IsPlaceholder())
			{
				// This is the case where an effect token wasn't concrete when the failure context started.
				// We shouldn't have created an unescaped failure context to begin with in this case. See
				// code in BeginFailureContext.
				checkSlow(NumUnescapedFailureContexts == 0);
				BumpEffectEpoch();
				DoTransactionActionWhenEffectTokenIsConcrete<TransactAction::Commit>(*FailureContext(), *Task, BatchedRefs, IncomingEffectToken, EffectToken.Get(Context));
			}
			else
			{
				if (NumUnescapedFailureContexts)
				{
					// We didn't escape the current failure context: we didn't suspend and the effect token is concrete.
					// Therefore, we can put it into our cache for reuse.
					PushReusableFailureContext();
				}
				_FailureContext->Transaction.Commit(Context);
			}
		}

		// TODO (Saam) (#jira SOL-8798): Should this really go here and not in FailureContext.FinishedExecuting?
		// Right now, we're committing to the parent transaction log before we know if the
		// failure context succeeds or fails if it's lenient.
		_FailureContext->Trail.Exit(Context);

		_FailureContext = _FailureContext->Parent.Get();
	}
	END_OP_CASE(EndFailureContext)

	BEGIN_OP_CASE(EndFastFailureContext)
	{
		if (VValue LeniencyIndicator = GetOperandIfConcrete(Op.LeniencyIndicator))
		{
			VFastFailureContext& FastFailureContext = LeniencyIndicator.StaticCast<VFastFailureContext>();
			if (FastFailureContext.Suspensions)
			{
				FastFailureContext.ThenPC = NextPC;
				FastFailureContext.DonePC = Op.OnDone.GetLabeledPC();
				NextPC = ClampToOutermostEndPC(FastFailureContext.DonePC);
				FastFailureContext.LenientFrame.Set(Context, State.Frame->CloneAsHeapFrameWithoutCallerInfo(Context));
				FastFailureContext.EnclosingFailureContext.Set(Context, FailureContext());

				VFastFailureContext& Parent = UpdateIndicatorForSuspend(_FailureContext->Trail, Op.OuterLeniencyIndicator, nullptr);
				FastFailureContext.Parent.Set(Context, &Parent);

				EffectToken.Set(Context, FastFailureContext.DoneEffectToken.Get(Context));
			}
		}
	}
	END_OP_CASE(EndFastFailureContext)

	BEGIN_OP_CASE(EndBranch)
	{
		NextPC = ClampToOutermostEndPC(Op.Done.GetLabeledPC());
	}
	END_OP_CASE(EndBranch)

	BEGIN_OP_CASE(SelfTask)
	{
		DEF(Op.Dest, *Task);
	}
	END_OP_CASE(SelfTask)

	BEGIN_OP_CASE(BeginTask)
	{
		VValue ParentValue = GetOperand(Op.Parent);
		VTask* Parent = ParentValue ? &ParentValue.StaticCast<VTask>() : nullptr;
		V_DIE_IF(State.Frame->IsStackFrame());
		Task = &VTask::New(Context, Op.OnYield.GetLabeledPC(), State.Frame, Task, Parent, static_cast<VHeapFrame*>(State.Frame));
		if (Op.bAddToTaskGroup)
		{
			Task->AddToTaskGroup(Context);
		}
		DEF(Op.Dest, *Task);
	}
	END_OP_CASE(BeginTask)

	BEGIN_OP_CASE(CallTask)
	{
		VValue ParentValue = GetOperand(Op.Parent);
		VTask* Parent = ParentValue ? &ParentValue.StaticCast<VTask>() : nullptr;

		VValue CalleeValue = GetOperand(Op.Callee);
		VFunction& Callee = CalleeValue.StaticCast<VFunction>();

		TArrayView<FValueOperand> Arguments = GetOperands(Op.Arguments);

		VProcedure& Procedure = Callee.Procedure.Get().StaticCast<VProcedure>();
		V_DIE_UNLESS(Procedure.bNeedsHeapFrame);
		VFrame* Frame = TryMakeFrameForCallee(
			Context, /*CallerPC*/ nullptr, /*CallerFrame*/ nullptr, /*ReturnSlot*/ VValue{}, Procedure, Callee.Self.Follow(), Callee.ParentScope.Get(),
			[&](uint32 Arg) { return GetOperand(Arguments[Arg]); });
		if (UNLIKELY(!Frame))
		{
			return RaiseStackOverflow(Context);
		}

		Task = &VTask::New(Context, NextPC, State.Frame, Task, Parent, static_cast<VHeapFrame*>(Frame));
		Task->AddToTaskGroup(Context);

		DEF(Op.Dest, *Task);

		UPDATE_EXECUTION_STATE(Procedure.GetOpsBegin(), Frame);
	}
	END_OP_CASE(CallTask)

	BEGIN_OP_CASE(EndTask)
	{
		V_DIE_UNLESS(Task->bRunning);

		if (Task->Phase == VTask::EPhase::CancelRequested)
		{
			Task->SetPhaseTransactionally(Context, VTask::EPhase::CancelStarted);
		}

		VValue Result;
		VTask* Awaiter;
		VTask* SignaledTask = nullptr;
		if (Task->Phase == VTask::EPhase::Active)
		{
			FOpResult::EKind CancelResult = Task->CancelChildren(Context);
			if (CancelResult == FOpResult::Yield)
			{
				VTask* Child = Task->LastChild.Get();
				Task->Park(Context, Child->LastCancel);
				Task->DeferOpen(Context, [Child](FAllocationContext Context, VTask* Task) {
					Task->Unpark(Context, Child->LastCancel);
				});

				NextPC = &Op;
				YIELD();
			}
			if (CancelResult == FOpResult::Error)
			{
				return FOpResult::Error;
			}

			Result = GetOperand(Op.Value);
			Task->Result.SetTransactionally(Context, Result);

			// Communicate the result to the parent task, if there is one.
			if (Op.Write.Index < FRegisterIndex::UNINITIALIZED)
			{
				if (State.Registers[Op.Write.Index].Get(Context).IsUninitialized())
				{
					State.Registers[Op.Write.Index].SetTrailed(Context, _FailureContext->Trail, Result);

					// Write the task's next jump target (for early-escape support), if there is one.
					if (Op.Switch.Index < FRegisterIndex::UNINITIALIZED)
					{
						V_DIE_UNLESS(State.Registers[Op.Switch.Index].Get(Context).IsUninitialized());
						State.Registers[Op.Switch.Index].SetTrailed(Context, _FailureContext->Trail, GetOperand(Op.Which));
					}
				}
			}
			if (Op.Signal.IsRegister())
			{
				VSemaphore& Semaphore = GetOperand(Op.Signal).StaticCast<VSemaphore>();
				if (Semaphore.IncrementCount(Context, 1) == 0)
				{
					V_DIE_UNLESS(Semaphore.Await.Get());
					SignaledTask = Semaphore.Await.Get();
					Semaphore.Await.ResetTransactionally(Context);
				}
			}

			Awaiter = Task->LastAwait.Get();
			Task->LastAwait.ResetTransactionally(Context);
		}
		else
		{
			V_DIE_UNLESS(VTask::EPhase::CancelStarted <= Task->Phase && Task->Phase < VTask::EPhase::Canceled);

			FOpResult::EKind CancelResult = Task->CancelChildren(Context);
			if (CancelResult == FOpResult::Yield)
			{
				V_DIE_UNLESS(Task->Phase == VTask::EPhase::CancelStarted);

				NextPC = &Op;
				YIELD();
			}
			if (CancelResult == FOpResult::Error)
			{
				return FOpResult::Error;
			}

			Task->SetPhaseTransactionally(Context, VTask::EPhase::Canceled);
			Result = GlobalFalse();

			Awaiter = Task->LastCancel.Get();
			Task->LastCancel.ResetTransactionally(Context);

			if (VTask* Parent = Task->Parent.Get())
			{
				// A canceling parent is implicitly awaiting its last child.
				if (Parent->Phase == VTask::EPhase::CancelStarted && Parent->LastChild.Get() == Task)
				{
					SignaledTask = Parent;
				}
			}
		}

		FOpResult::EKind AwaitsResult = Task->ExecNativeAwaits(Context);
		if (AwaitsResult == FOpResult::Error)
		{
			return FOpResult::Error;
		}
		Task->Suspend(Context);
		Task->RemoveFromTaskGroup(Context);
		Task->DetachTransactionally(Context);

		VTask* CompletedTask = Task;

		// Age out the task's awaiter entries, including those of an await it was cancelled in, so the collector
		// prunes them. A task that never armed an await has none.
		if (CompletedTask->HasArmedAwait())
		{
			CompletedTask->BumpAwaitArmingEpoch(Context);
		}
		Context.OnCommit([CompletedTask] {
			CompletedTask->bEndCommitted.store(true, std::memory_order_release);
		});

		// This task may be resumed to run unblocked suspensions, but nothing remains to run after them.
		V_DIE_IF(State.Frame->IsStackFrame());
		CompletedTask->SetResumePCTransactionally(Context, &StopInterpreterSentry);
		CompletedTask->ResumeFrame.SetTransactionally(Context, static_cast<VHeapFrame*>(State.Frame));

		// Switch back to the task that started or resumed this one.
		UPDATE_EXECUTION_STATE(CompletedTask->YieldPC, CompletedTask->YieldFrame.Get());
		Task = CompletedTask->YieldTask.Get();

		// Detach the task from the stack.
		CompletedTask->SetYieldPCTransactionally(Context, &StopInterpreterSentry);
		CompletedTask->YieldFrame.SetTransactionally(Context, VHeapFrame::GlobalEmptyFrame.Get());
		CompletedTask->YieldTask.ResetTransactionally(Context);

		auto ResumeAwaiter = [&](VTask* Awaiter) {
			Awaiter->SetYieldPCTransactionally(Context, NextPC);
			Awaiter->YieldFrame.SetTransactionally(Context, State.Frame);
			Awaiter->YieldTask.SetTransactionally(Context, Task);
			Awaiter->Resume(Context);

			UPDATE_EXECUTION_STATE(Awaiter->ResumePC, Awaiter->ResumeFrame.Get());
			if (Task == nullptr)
			{
				OutermostTask = Awaiter;
			}
			Task = Awaiter;
		};

		// Resume any awaiting (or cancelling) tasks in the order they arrived.
		// The front of the list is the most recently-awaiting task, which should run last.
		if (SignaledTask && !SignaledTask->bRunning)
		{
			ResumeAwaiter(SignaledTask);
		}
		for (VTask* PrevTask; Awaiter != nullptr; Awaiter = PrevTask)
		{
			PrevTask = Awaiter->PrevTask.Get();

			// Normal resumption of a canceling task is a no-op.
			if (Awaiter->Phase != VTask::EPhase::Active)
			{
				continue;
			}

			ResumeAwaiter(Awaiter);
			FOpResult::EKind DeferResult = Task->ExecNativeDefer(Context);
			if (DeferResult == FOpResult::Error)
			{
				return FOpResult::Error;
			}
			if (DefReturnSlotTrailed(_FailureContext->Trail, Task->ResumeSlot, Result) != ECompares::Eq)
			{
				V_DIE("Failed unifying the result of `Await` or `Cancel`");
			}
		}

		// A resumed task may already have been re-suspended or canceled.
		if (Task == nullptr)
		{
			return FOpResult::Yield;
		}
		switch (YieldIfNeeded(NextPC))
		{
			case FOpResult::Return:
				break;
			case FOpResult::Yield:
				return FOpResult::Yield;
			case FOpResult::Error:
				return FOpResult::Error;
		}
		NextPC = State.PC;
	}
	END_OP_CASE(EndTask)

	OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(BeginAwait)
	OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(AwaitSuccess)
	OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(EndAwait)

	BEGIN_OP_CASE(BeginBatch)
	{
		if (!BatchedRefs)
		{
			// This write can't be transactional.  An AutoRTFM transaction may
			// not yet be available, so a `RecordOpenWrite` would need to be
			// after requiring the effect token.  However, later `set`s may
			// need to capture the allocated value before the effect token is
			// available.
			BatchedRefs = &VBatchedRefs::New(Context);
		}
		REQUIRE_CONCRETE(EffectToken.Get(Context));
		BatchedRefs->BeginBatch(Context);
	}
	END_OP_CASE(BeginBatch)

	BEGIN_OP_CASE(EndBatch)
	{
		REQUIRE_CONCRETE(EffectToken.Get(Context));
		if (!EndBatch())
		{
			RUNTIME_ERROR();
		}
	}
	END_OP_CASE(EndBatch)

	BEGIN_OP_CASE(Yield)
	{
		NextPC = Op.ResumeOffset.GetLabeledPC();
		YIELD();
	}
	END_OP_CASE(Yield)

	BEGIN_OP_CASE(NewSemaphore)
	{
		VSemaphore& Semaphore = VSemaphore::New(Context);
		DEF(Op.Dest, Semaphore);
	}
	END_OP_CASE(NewSemaphore)

	BEGIN_OP_CASE(WaitSemaphore)
	{
		VSemaphore& Semaphore = GetOperand(Op.Source).StaticCast<VSemaphore>();
		if (Semaphore.DecrementCount(Context, Op.Count) < 0)
		{
			V_DIE_IF(Semaphore.Await.Get());
			Semaphore.Await.SetTransactionally(Context, Task);
			YIELD();
		}
	}
	END_OP_CASE(WaitSemaphore)

	// An indexed access (i.e. `B := A[10]`) is just the same as `Call(B, A, 10)`.
	BEGIN_OP_CASE(Call)
	{
		VValue Callee = GetOperand(Op.Callee);
		REQUIRE_CONCRETE(Callee);

		TArrayView<FValueOperand> Arguments = GetOperands(Op.Arguments);
		TArrayView<TWriteBarrier<VUniqueString>> NamedArguments = GetOperands(Op.NamedArguments);
		TArrayView<FValueOperand> NamedArgumentValues = GetOperands(Op.NamedArgumentValues);
		VValue IncomingEffectToken = EffectToken.Get(Context);

		if (VFunction* Function = Callee.DynamicCast<VFunction>())
		{
			FOpResult Result;
			V_PGO_CALLSITE_FORCEINLINE Result = CallFunction(
				Op,
				*Function,
				Function->Self.Follow(),
				Arguments,
				NamedArguments,
				NamedArgumentValues,
				Op.Dest,
				NextPC,
				IncomingEffectToken);
			OP_RESULT_HELPER(Result)
		}
		else
		{
			OP_IMPL_HELPER(CallImpl, Callee);
		}
	}
	END_OP_CASE(Call)

	// Out of line to keep the slow path out of CallWithSelf's handler.
	template <bool bPrintTrace>
	FORCENOINLINE TOptional<FOpResult::EKind> CallWithSelfSlow()
	{
		VVM_PROFILE_EAGER_CALL_WITH_SELF(false);

		FOpCallWithSelf& Op{*static_cast<FOpCallWithSelf*>(State.PC)};
		FOp* NextPC{BitCast<FOp*>(&Op + 1)};

		VValue Callee = GetOperand(Op.Callee);
		REQUIRE_CONCRETE(Callee);

		VValue Self = GetOperand(Op.Self);
		REQUIRE_CONCRETE(Self);

		TArrayView<FValueOperand> Arguments = GetOperands(Op.Arguments);
		TArrayView<TWriteBarrier<VUniqueString>> NamedArguments = GetOperands(Op.NamedArguments);
		TArrayView<FValueOperand> NamedArgumentValues = GetOperands(Op.NamedArgumentValues);

		VValue IncomingEffectToken = EffectToken.Get(Context);

		if (VFunction* Function = Callee.DynamicCast<VFunction>())
		{
			V_DIE_IF(Function->HasSelf());

			FOpResult Result = CallFunction(
				Op,
				*Function,
				Self,
				Arguments,
				NamedArguments,
				NamedArgumentValues,
				Op.Dest,
				NextPC,
				IncomingEffectToken);
			OP_RESULT_HELPER(Result)
		}
		else if (VNativeProcedure* NativeProcedure = Callee.DynamicCast<VNativeProcedure>())
		{
			// This branch is only used when invoking a native function from its wrapper procedure, if it has one.
			// This saves an extra VFunction allocation for those native functions.
			FOpResult Result = CallNativeFunction(
				Op,
				NativeProcedure,
				Self,
				Arguments,
				Op.Dest,
				NextPC,
				IncomingEffectToken);
			OP_RESULT_HELPER(Result)
		}
		else
		{
			V_DIE("Unsupported callee operand type: %ls passed to `CallWithSelf`!", *Callee.AsCell().GetEmergentType()->Type->DebugName());
		}

		NEXT_OP(false, false);
	}

	BEGIN_OP_CASE(CallWithSelf)
	{
		VValue Self{GetOperandIfConcrete(Op.Self)};
		if (UNLIKELY(!Self))
		{
			return CallWithSelfSlow<bPrintTrace>();
		}

		VValue Callee{GetOperandIfConcrete(Op.Callee)};
		if (UNLIKELY(!Callee))
		{
			return CallWithSelfSlow<bPrintTrace>();
		}

		VFunction* Function{Callee.DynamicCast<VFunction>()};
		if (UNLIKELY(!Function))
		{
			return CallWithSelfSlow<bPrintTrace>();
		}
		V_DIE_IF(Function->HasSelf());

		VProcedure* Procedure{Function->Procedure.Get().DynamicCast<VProcedure>()};
		if (UNLIKELY(!Procedure))
		{
			return CallWithSelfSlow<bPrintTrace>();
		}

		if (UNLIKELY(Op.Arguments.Num != Procedure->NumPositionalParameters || Procedure->NumNamedParameters != 0))
		{
			return CallWithSelfSlow<bPrintTrace>();
		}

		VVM_PROFILE_EAGER_CALL_WITH_SELF(true);
		VVM_PROFILE_VERSE_CALL();

		TArrayView<FValueOperand> Arguments{GetOperands(Op.Arguments)};

		VFrame* NewFrame{TryMakeFrameForCallee(
			Context, NextPC, State.Frame, MakeOperandReturnSlot(Op.Dest), *Procedure, Self,
			Function->ParentScope.Get(),
			[this, Arguments](uint32 ArgumentIndex) V_LAMBDA_FORCEINLINE {
				return GetOperand(Arguments[ArgumentIndex]);
			})};
		if (UNLIKELY(!NewFrame))
		{
			return RaiseStackOverflow(Context);
		}
		UPDATE_EXECUTION_STATE(Procedure->GetOpsBegin(), NewFrame);
	}
	END_OP_CASE(CallWithSelf) // CallWithSelf

	BEGIN_OP_CASE(Return)
	{
		DEF_RESULT_HELPER(ReturnImpl<false>(Op, NextPC));
	}
	END_OP_CASE(Return)

	BEGIN_OP_CASE(ReturnTrailed)
	{
		DEF_RESULT_HELPER(ReturnImpl<true>(Op, NextPC));
	}
	END_OP_CASE(ReturnTrailed)

	BEGIN_OP_CASE(ResumeUnwind)
	{
		FOpResult::EKind UnwindResult = BeginUnwind(NextPC);
		if (UnwindResult == FOpResult::Error)
		{
			return FOpResult::Error;
		}
		NextPC = State.PC;
	}
	END_OP_CASE(ResumeUnwind)

#undef OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL
#undef OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL
#undef BEGIN_OP_CASE
#undef END_OP_CASE
#undef ENQUEUE_SUSPENSION
#undef FAIL
#undef YIELD

// Macro definitions to be used in the suspension interpreter loop.
#define OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(OpName, OpImpl, ...) \
	BEGIN_OP_CASE(OpName)                                                   \
	{                                                                       \
		FOp* NextPC = nullptr;                                              \
		const VValue IncomingEffectToken = VValue::EffectDoneMarker();      \
		OP_IMPL_HELPER(OpImpl, NextPC, IncomingEffectToken, ##__VA_ARGS__); \
		DEF(Op.ReturnEffectToken, IncomingEffectToken);                     \
	}                                                                       \
	END_OP_CASE()

#define OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(OpName, OpImpl, ...)                                \
	BEGIN_OP_CASE(OpName)                                                                            \
	{                                                                                                \
		FOp* NextPC = nullptr;                                                                       \
		VValue IncomingEffectToken = GetOperand(Op.IncomingEffectToken);                             \
		FOpResult Result{FOpResult::Error};                                                          \
		V_INLINE_UNLESS_DEBUG_BUILD Result = OpImpl(Op, NextPC, IncomingEffectToken, ##__VA_ARGS__); \
		Op.IncomingEffectToken.Set(Context, IncomingEffectToken);                                    \
		OP_RESULT_HELPER(Result)                                                                     \
		DEF(Op.ReturnEffectToken, IncomingEffectToken);                                              \
	}                                                                                                \
	END_OP_CASE(OpName)

#define BEGIN_OP_CASE(Name)                                                                              \
	case EOpcode::Name:                                                                                  \
	{                                                                                                    \
		F##Name##SuspensionCaptures& Op = BytecodeSuspension.GetCaptures<F##Name##SuspensionCaptures>(); \
		if constexpr (bPrintTrace)                                                                       \
		{                                                                                                \
			BeginTrace(Op, BytecodeSuspension);                                                          \
		}

#define END_OP_CASE(Name)                                           \
	_FailureContext->Trail.Exit(Context);                           \
	FinishedExecutingSuspensionIn(*_FailureContext);                \
	if constexpr (bPrintTrace)                                      \
	{                                                               \
		EndTraceWithCaptures(Op, BytecodeSuspension, false, false); \
	}                                                               \
	break;                                                          \
	}

#define ENQUEUE_SUSPENSION(Value)                                  \
	_FailureContext->Trail.Exit(Context);                          \
	Value.EnqueueSuspension(Context, *CurrentSuspension);          \
	if constexpr (bPrintTrace)                                     \
	{                                                              \
		EndTraceWithCaptures(Op, BytecodeSuspension, true, false); \
	}                                                              \
	break

#define FAIL()                                                     \
	if constexpr (bPrintTrace)                                     \
	{                                                              \
		EndTraceWithCaptures(Op, BytecodeSuspension, false, true); \
	}                                                              \
	if (Fail(*_FailureContext) == FOpResult::Error)                \
	{                                                              \
		return FOpResult::Error;                                   \
	}                                                              \
	break

#define YIELD()                                                     \
	_FailureContext->Trail.Exit(Context);                           \
	FinishedExecutingSuspensionIn(*_FailureContext);                \
	if constexpr (bPrintTrace)                                      \
	{                                                               \
		EndTraceWithCaptures(Op, BytecodeSuspension, false, false); \
	}                                                               \
	Suspend(*Task, MakeReturnSlot(Op));                             \
	break

	template <bool bPrintTrace>
	// Out of line: called from FAIL() as well as DispatchSuspension.
	FORCENOINLINE TOptional<FOpResult::EKind> DispatchSuspensionBody()
	{
		check(!!UnblockedSuspensionQueue);

		EscapeFailureContext();

		do
		{
			// Remove the suspension from the queue first- it may re-suspend onto a placeholder's queue,
			// and other suspensions may be added to the unblocked queue. These operations would corrupt
			// the queues if we tried to leave the suspension in place while running it.
			VSuspension* CurrentSuspension = UnblockedSuspensionQueue;
			UnblockedSuspensionQueue = UnblockedSuspensionQueue->Next.Get();
			CurrentSuspension->Next.Set(Context, nullptr);

			if (CurrentSuspension->FailureContext->bFailed)
			{
				continue;
			}

#if WITH_EDITORONLY_DATA
			FPackageScope PackageScope = Context.SetCurrentPackage(CurrentSuspension->CurrentPackage.Get());
#endif
			FInstantiationScope InitCtx(FInstantiationContext(CurrentSuspension->CurrentOuter.Get().ExtractUObject(), CurrentSuspension->CurrentFlags));
			TGuardValue<VFailureContext*> GuardFailureContext(_FailureContext, CurrentSuspension->FailureContext.Get());
			TGuardValue<VTask*> GuardTask(Task, CurrentSuspension->Task.Get());
			TGuardValue<VBatchedRefs*> GuardBatchedRefs(BatchedRefs, CurrentSuspension->BatchedRefs.Get());

			if (VLambdaSuspension* LambdaSuspension = CurrentSuspension->DynamicCast<VLambdaSuspension>())
			{
				LambdaSuspension->Callback(Context, *LambdaSuspension, UnblockedSuspensionQueue);
				continue;
			}

			VBytecodeSuspension& BytecodeSuspension = CurrentSuspension->StaticCast<VBytecodeSuspension>();
			VVM_PROFILE_SUSPENSION_DISPATCH(
				*BytecodeSuspension.Procedure, BytecodeSuspension.Opcode, BytecodeSuspension.BytecodeOffset);

			switch (BytecodeSuspension.Opcode)
			{
				OP(Add)
				OP(Sub)
				OP(Mul)
				OP(Div)
				OP(Mod)
				OP(Neg)

				OP(MutableAdd)

				OP(Neq)
				OP(Lt)
				OP(Lte)
				OP(Gt)
				OP(Gte)

				OP_WITH_IMPL(LtFastFail, LtFastFailSuspensionImpl)
				OP_WITH_IMPL(LteFastFail, LteFastFailSuspensionImpl)
				OP_WITH_IMPL(GtFastFail, GtFastFailSuspensionImpl)
				OP_WITH_IMPL(GteFastFail, GteFastFailSuspensionImpl)
				OP_WITH_IMPL(EqFastFail, EqFastFailSuspensionImpl)
				OP_WITH_IMPL(NeqFastFail, NeqFastFailSuspensionImpl)
				OP_WITH_IMPL(ArrayIndexFastFail, ArrayIndexFastFailSuspensionImpl)
				OP_WITH_IMPL(TypeCastFastFail, TypeCastFastFailSuspensionImpl)
				OP_WITH_IMPL(QueryFastFail, QueryFastFailSuspensionImpl)

				OP(Query)

				OP(Melt)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(Freeze)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(FreezeIfAccessor)

				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(RefGet)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(RefSet, RefSetImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(RefSetLive, RefSetImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(SetField, SetFieldImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(SetFieldLive, SetFieldImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallSet, CallSetImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallSetLive, CallSetImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(CallRemove, CallRemoveImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(RefCallDomain)

				OP_WITH_IMPL(CanFastAppendToArrayFastFail, CanFastAppendToArrayFastFailSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(FastAppendToArray)

				OP(Length)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(LengthWithEffects)
				OP(NewMutableArrayWithCapacity)
				OP(ArrayAdd)
				OP(InPlaceMakeImmutable)
				OP(NewMap)
				OP(NewUnionVariant)
				OP(GetUnionVariantPayload)
				OP(GetUnionVariantTag)
				OP(MapKey)
				OP(MapValue)

				OP(NewClass)
				OP(BindNativeClass)
				OP(EndModuleData)

				OP(LoadConstructor)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(NewObject, NewObjectImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL(NewObjectICClass, NewObjectImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(CreateField, CreateFieldSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(CreateFieldICValueObjectConstant, CreateFieldSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(CreateFieldICValueObjectField, CreateFieldSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(CreateFieldICNativeStruct, CreateFieldSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(CreateFieldICUObject, CreateFieldSuspensionImpl)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL(UnifyField, UnifyFieldImpl)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(InitializeVar)
				OP_IMPL_CAPTURES_EFFECT_TOKENS(UnifyNativeObject)
				OP(UnwrapNativeConstructorWrapper)
				OP(InitializerSelf)

				OP_WITH_IMPL(LoadField, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldICOffset, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldICConstant, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldICFunction, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldICAccessor, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldForCall, LoadFieldImpl)
				OP_WITH_IMPL(LoadFieldForCallICFunction, LoadFieldImpl)
				OP(LoadFieldFromSuper)

				OP(NewScope)
				OP(NewFunction)
				OP(LoadParentScope)
				OP(LoadCapture)

				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(BeginAwait)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(AwaitSuccess)
				OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN(EndAwait)

				// An indexed access (i.e. `B := A[10]`) is just the same as `Call(B, A, 10)`.
				BEGIN_OP_CASE(Call)
				{
					VValue Callee = GetOperand(Op.Callee);
					REQUIRE_CONCRETE(Callee);

					TArrayView<TWriteBarrier<VValue>> Arguments = GetOperands(Op.Arguments);
					TArrayView<TWriteBarrier<VUniqueString>> NamedArguments(Op.NamedArguments);
					TArrayView<TWriteBarrier<VValue>> NamedArgumentValues = GetOperands(Op.NamedArgumentValues);

					VValue IncomingEffectToken = GetOperand(Op.IncomingEffectToken);

					FOp* NextPC = nullptr;
					FOpResult Result = FOpResult::Error;
					if (VFunction* Function = Callee.DynamicCast<VFunction>())
					{
						Result = CallFunction(
							Op,
							*Function,
							Function->Self.Follow(),
							Arguments,
							NamedArguments,
							NamedArgumentValues, Op.Dest,
							NextPC,
							IncomingEffectToken);
					}
					else
					{
						Result = CallImpl(Op, Callee);
					}
					switch (Result.Kind)
					{
						case FOpResult::Return:
						case FOpResult::Yield:
							DEF(Op.ReturnEffectToken, IncomingEffectToken);
							break;

						case FOpResult::Block:
						case FOpResult::Fail:
						case FOpResult::Error:
							break;
					}
					OP_RESULT_HELPER(Result)
				}
				END_OP_CASE(Call)

				BEGIN_OP_CASE(CallWithSelf)
				{
					VValue Callee = GetOperand(Op.Callee);
					REQUIRE_CONCRETE(Callee);

					VValue Self = GetOperand(Op.Self);
					REQUIRE_CONCRETE(Self);

					TArrayView<TWriteBarrier<VValue>> Arguments = GetOperands(Op.Arguments);
					TArrayView<TWriteBarrier<VUniqueString>> NamedArguments(Op.NamedArguments);
					TArrayView<TWriteBarrier<VValue>> NamedArgumentValues = GetOperands(Op.NamedArgumentValues);

					VValue IncomingEffectToken = GetOperand(Op.IncomingEffectToken);

					FOp* NextPC = nullptr;
					FOpResult Result = FOpResult::Error;
					if (VFunction* Function = Callee.DynamicCast<VFunction>())
					{
						V_DIE_IF(Function->HasSelf());

						Result = CallFunction(
							Op,
							*Function,
							Self,
							Arguments,
							NamedArguments,
							NamedArgumentValues,
							Op.Dest,
							NextPC,
							IncomingEffectToken);
					}
					else if (VNativeProcedure* NativeProcedure = Callee.DynamicCast<VNativeProcedure>())
					{
						// This branch is only used when invoking a native function from its wrapper procedure, if it has one.
						// This saves an extra VFunction allocation for those native functions.
						Result = CallNativeFunction(
							Op,
							NativeProcedure,
							Self,
							Arguments,
							Op.Dest,
							NextPC,
							IncomingEffectToken);
					}
					else
					{
						V_DIE("Unsupported operand passed to `CallWithSelf`!");
					}
					switch (Result.Kind)
					{
						case FOpResult::Return:
						case FOpResult::Yield:
							DEF(Op.ReturnEffectToken, IncomingEffectToken);
							break;

						case FOpResult::Block:
						case FOpResult::Fail:
						case FOpResult::Error:
							break;
					}
					OP_RESULT_HELPER(Result)
				}
				END_OP_CASE(CallWithSelf) // CallWithSelf

				BEGIN_OP_CASE(BeginBatch)
				{
					V_DIE_UNLESS(BatchedRefs);
					BatchedRefs->BeginBatch(Context);
				}
				END_OP_CASE(BeginBatch)

				BEGIN_OP_CASE(EndBatch)
				{
					if (!EndBatch())
					{
						RUNTIME_ERROR();
					}
				}
				END_OP_CASE(EndBatch)

				default:
					V_DIE("Invalid opcode: %u", static_cast<FOpcodeInt>(BytecodeSuspension.Opcode));
			}
		}
		while (UnblockedSuspensionQueue);

		if (!UnwindIfNeeded())
		{
			return FOpResult::Fail;
		}
		switch (YieldIfNeeded(State.PC))
		{
			case FOpResult::Return:
				break;
			case FOpResult::Yield:
				return FOpResult::Yield;
			case FOpResult::Error:
				return FOpResult::Error;
		}

		return NullOpt;
	}

	// Don't inline to keep suspension handling from bloating the icache when not needed.
	template <bool bPrintTrace>
	static V_NOSTACKPROT V_PRESERVE_NONE FORCENOINLINE FOpResult::EKind DispatchSuspension(FInterpreter& Interpreter)
	{
		if (const TOptional<FOpResult::EKind> Exit = Interpreter.DispatchSuspensionBody<bPrintTrace>())
		{
			return *Exit;
		}
		[[clang::musttail]] return Dispatch<bPrintTrace>(Interpreter);
	}

#undef OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN
#undef OP_IMPL_CAPTURES_RETURN_EFFECT_TOKEN_WITH_IMPL
#undef OP_IMPL_CAPTURES_EFFECT_TOKENS
#undef OP_IMPL_CAPTURES_EFFECT_TOKENS_WITH_IMPL
#undef BEGIN_OP_CASE
#undef END_OP_CASE
#undef ENQUEUE_SUSPENSION
#undef FAIL
#undef YIELD
#undef RUNTIME_ERROR
#undef RAISE_RUNTIME_ERROR_CODE
#undef RAISE_RUNTIME_ERROR_FORMAT
#undef OP_RESULT_HELPER

public:
	FInterpreter(
		FRunningContext Context,
		FExecutionState State,
		VValue IncomingEffectToken,
		VFailureContext* FailureContext,
		VTask* Task,
		VBatchedRefs* BatchedRefs,
		FOp* EndPC = nullptr)
		: Context(Context)
		, State(State)
		, EffectToken(Context, IncomingEffectToken)
		, OutermostFailureContext(FailureContext)
		, OutermostTask(Task)
		, OutermostEndPC(EndPC)
		, PreviousInterpreter(Context.PushInterpreter(this))
		, Task(Task)
		, BatchedRefs(BatchedRefs)
		, _FailureContext(FailureContext)
	{
		V_DIE_UNLESS(OutermostFailureContext);
	}

	~FInterpreter()
	{
		V_DIE_IF(UnblockedSuspensionQueue);
		Context.PopInterpreter(PreviousInterpreter);
	}

	AUTORTFM_ENABLE void GetCurrentPC(FOp*& OutPC, VFrame*& OutFrame, VTask*& OutTask)
	{
		if (State.PC == &ThrowRuntimeErrorSentry)
		{
			OutPC = &StopInterpreterSentry;
		}
		else
		{
			OutPC = State.PC;
		}
		OutFrame = State.Frame;
		OutTask = Task;
	}

	// StackPointer is the stack pointer from before the caller made the frame this starts in, if it made one.
	FOpResult::EKind Execute(void* StackPointer)
	{
		V_DIE_UNLESS(Context.IsTransactional());

		FOpResult::EKind Result;
		if (CVarTrace.GetValueOnAnyThread())
		{
			Result = Dispatch<true>(*this);
		}
		else
		{
			Result = Dispatch<false>(*this);
		}

		if (Result == FOpResult::Error || Result == FOpResult::Fail)
		{
			// Abandoned exits bypass per-op stack unwinding.
			Context.PopStackFramesTo(StackPointer);
		}
		else
		{
			// Return / Yield / Block must already be balanced by natural unwinding.
			V_DIE_UNLESS_MSG(Context.GetStackPointer() == StackPointer,
				"VStackFrame region not balanced at Execute() exit (Result=%d)",
				static_cast<int>(Result));
		}
		if (FDebugger* Debugger = GetDebugger())
		{
			Debugger->NotifyExitInterpreter(Context);
		}
		return Result;
	}

	static FOpResult InvokeWithSelf(FRunningContext Context, VFunction& Function, VValue Self, const VFunction::Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs = {}, TArrayView<VValue> NamedArgVals = {}, bool bRequireConcreteEffectToken = true)
	{
		VVM_PROFILE_ENTRY_SCOPE();

		if (VNativeProcedure* NativeProcedure = Function.Procedure.Get().DynamicCast<VNativeProcedure>())
		{
			// TODO(SOL-9810): Consider avoiding this extra VFunction::Args.
			VFunction::Args Args;
			Args.AddUninitialized(NativeProcedure->NumPositionalParameters);
			CopyPositionalArguments(
				Context, NativeProcedure->NumPositionalParameters, Arguments.Num(),
				[&](uint32 Arg) { return GetOperand(Arguments[Arg]); },
				[&](uint32 Param, VValue Value) { new (Args.GetData() + Param) VValue(Value); });

			VVM_PROFILE_NATIVE_CALL(*NativeProcedure);
			return NativeProcedure->CallThunk(Context, Self, Args);
		}

		VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();
		VVM_PROFILE_VERSE_CALL();

		VRestValue ReturnSlot(0);

		// The Return instruction trails its write to ReturnSlot. If we backtrack after returning from InvokeWithSelf,
		// this will corrupt the stack. Calling Get materializes a VPlaceholder, which can be trailed safely.
		ReturnSlot.Get(Context);

		FOp* CallerPC = &StopInterpreterSentry;
		VFrame* CallerFrame = nullptr;
		void* const StackPointer = Context.GetStackPointer();
		VFrame* Frame = TryMakeFrameForCallee(
			Context, CallerPC, CallerFrame, &ReturnSlot, Procedure, Self, Function.ParentScope.Get(),
			Arguments.Num(), NamedArgs,
			[&](uint32 Arg) { return Arguments[Arg]; },
			[&](uint32 NamedArg) { return NamedArgVals[NamedArg]; });
		if (UNLIKELY(!Frame))
		{
			return RaiseStackOverflow(Context);
		}

		// Check if we're inside native C++ code that was invoked by Verse
		FNativeFrame* NativeFrame = Context.NativeFrame();
		V_DIE_UNLESS(NativeFrame);

		CheckForNativeCallHandshake(Context);
		FInterpreter Interpreter(
			Context,
			FExecutionState(Procedure.GetOpsBegin(), Frame),
			NativeFrame->EffectToken,
			NativeFrame->GetFailureContextForVMEntry(),
			NativeFrame->Task,
			NativeFrame->BatchedRefs);

		FOpResult::EKind Result = Interpreter.Execute(StackPointer);

		// Error unwinding, including an AutoRTFM retry, can abandon an unresolved effect token.
		// Otherwise C++ requires a concrete token unless it is the VM or entered with a placeholder.
		if (Result != FOpResult::Error && bRequireConcreteEffectToken && !NativeFrame->EffectToken.IsPlaceholder())
		{
			V_DIE_IF(Interpreter.EffectToken.Get(Context).IsPlaceholder());
		}
		NativeFrame->EffectToken = Interpreter.EffectToken.Get(Context);

		if (ShouldTrace())
		{
			UE_LOGF(LogVerseVM, Display, "\n");
		}

		if constexpr (DoStats)
		{
			UE_LOGF(LogVerseVM, Display, "Num Transactions: %lf", TotalNumFailureContexts);
			UE_LOGF(LogVerseVM, Display, "Num Reuses: %lf", NumReuses);
			UE_LOGF(LogVerseVM, Display, "Hit rate: %lf", NumReuses / TotalNumFailureContexts);
		}

		return {Result, Result == FOpResult::Return ? ReturnSlot.Get(Context) : VValue()};
	}

	static FOpResult Spawn(FRunningContext Context, VFunction& Function, const VFunction::Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs, TArrayView<VValue> NamedArgVals)
	{
		VVM_PROFILE_ENTRY_SCOPE();

		FNativeFrame* NativeFrame = Context.NativeFrame();
		V_DIE_UNLESS(NativeFrame);

		VTask* Task = &VTask::New(Context, &StopInterpreterSentry, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
		Task->AddToTaskGroup(Context);

		VTask::FCallerSpec CallerSpec = VTask::MakeFrameForSpawn(Context);

		FOpResult::EKind Result = FOpResult::Return;
		if (VProcedure* Procedure = Function.Procedure.Get().DynamicCast<VProcedure>())
		{
			VVM_PROFILE_VERSE_CALL();

			void* const StackPointer = Context.GetStackPointer();
			VFrame* Frame = TryMakeFrameForCallee(
				Context, CallerSpec.PC, CallerSpec.Frame, CallerSpec.ReturnSlot, *Procedure, Function.Self.Get(), Function.ParentScope.Get(),
				Arguments.Num(), NamedArgs,
				[&](uint32 Arg) { return Arguments[Arg]; },
				[&](uint32 NamedArg) { return NamedArgVals[NamedArg]; });
			if (UNLIKELY(!Frame))
			{
				return {RaiseStackOverflow(Context), *Task};
			}

			CheckForNativeCallHandshake(Context);
			FInterpreter Interpreter(
				Context,
				FExecutionState(Procedure->GetOpsBegin(), Frame),
				NativeFrame->EffectToken,
				NativeFrame->GetFailureContextForVMEntry(),
				Task,
				NativeFrame->BatchedRefs);

			Result = Interpreter.Execute(StackPointer);

			// Error unwinding can abandon an unresolved effect token.
			// Normal execution cannot introduce one.
			if (Result != FOpResult::Error && !NativeFrame->EffectToken.IsPlaceholder())
			{
				V_DIE_IF(Interpreter.EffectToken.Get(Context).IsPlaceholder());
			}
			NativeFrame->EffectToken = Interpreter.EffectToken.Get(Context);
		}
		else if (VNativeProcedure* NativeCallee = Function.Procedure.Get().DynamicCast<VNativeProcedure>())
		{
			V_DIE_IF(!NamedArgs.IsEmpty());

			Task->Suspend(Context); // So that Call.Return invokes Task->Resume()
			Task->SetResumePCTransactionally(Context, CallerSpec.PC);
			Task->ResumeFrame.SetTransactionally(Context, CallerSpec.Frame);
			Task->ResumeSlot.SetTransactionally(Context, CallerSpec.ReturnSlot);

			// TODO(SOL-9810): Consider avoiding this extra VFunction::Args.
			VFunction::Args Args;
			Args.AddUninitialized(NativeCallee->NumPositionalParameters);
			CopyPositionalArguments(
				Context, NativeCallee->NumPositionalParameters, Arguments.Num(),
				[&](uint32 Arg) { return GetOperand(Arguments[Arg]); },
				[&](uint32 Param, VValue Value) { new (Args.GetData() + Param) VValue(Value); });

			VVM_PROFILE_NATIVE_CALL(*NativeCallee);
			Context.PushNativeFrame(
				NativeFrame->GetFailureContextForVMEntry(),
				Task,
				NativeFrame->BatchedRefs,
				NativeFrame->EffectToken,
				NativeCallee,
				CallerSpec.PC,
				CallerSpec.Frame,
				[&] {
					Result = NativeCallee->CallThunk(Context, Function.Self.Get(), Args).Kind;
					CheckForNativeCallHandshake(Context);
				});
		}

		if (ShouldTrace())
		{
			UE_LOGF(LogVerseVM, Display, "\n");
		}

		// TODO: `spawn->native function` calls are not filling in the 'native return value' which causes failure to be returned from the VNI glue.
		//		 This should be fixed then we can enable this check again for soundness. For now we just return the task regardless.
		//
		// We expect Result here to be either Return (the callee completed), Yield (the callee suspended), or Error (a runtime error occurred)
		// V_DIE_IF(Result == FOpResult::Fail || Result == FOpResult::Block);

		return {Result, *Task};
	}

	static FOpResult::EKind Resume(FRunningContext Context, VValue ResumeArgument, VTask& Task, FOp* AwaitPC = nullptr)
	{
		VVM_PROFILE_ENTRY_SCOPE();

		FNativeFrame* NativeFrame = Context.NativeFrame();
		V_DIE_UNLESS(NativeFrame);

		if (Task.Phase != VTask::EPhase::Active)
		{
			return FOpResult::Return;
		}

		if (ShouldTrace())
		{
			UE_LOGF(LogVerseVM, Display, "");
			UE_LOGF(LogVerseVM, Display, "Resuming:");
		}

		checkSlow(Task.YieldFrame.Get() == VHeapFrame::GlobalEmptyFrame.Get());
		checkSlow(Task.YieldTask == nullptr);
		Task.Resume(Context);
		if (AwaitPC)
		{
			Task.BumpAwaitArmingEpoch(Context);
			Task.AwaitPC = AwaitPC;
		}

		CheckForNativeCallHandshake(Context);
		FInterpreter Interpreter(
			Context,
			FExecutionState{Task.ResumePC, Task.ResumeFrame.Get()},
			NativeFrame->EffectToken,
			NativeFrame->GetFailureContextForVMEntry(),
			&Task,
			NativeFrame->BatchedRefs);

		FOpResult::EKind DeferResult = Task.ExecNativeDefer(Context);
		if (DeferResult == FOpResult::Error)
		{
			return FOpResult::Error;
		}

		bool bExecute = true;
		switch (Interpreter.DefReturnSlotTrailed(Interpreter.FailureContext()->Trail, Task.ResumeSlot, ResumeArgument))
		{
			case ECompares::Eq:
				break;
			case ECompares::Neq:
				Interpreter.Fail(*Interpreter.FailureContext());
				bExecute = Interpreter.UnwindIfNeeded();
				break;
			case ECompares::Undecidable:
				V_DIE("Undecidable unification");
			case ECompares::RuntimeError:
				return FOpResult::Error;
			default:
				VERSE_UNREACHABLE();
		}

		FOpResult::EKind Result = FOpResult::Return;
		if (bExecute)
		{
			Result = Interpreter.Execute(Context.GetStackPointer());
		}

		// Error unwinding can abandon an unresolved effect token.
		// Normal execution cannot introduce one.
		if (Result != FOpResult::Error && !NativeFrame->EffectToken.IsPlaceholder())
		{
			V_DIE_IF(Interpreter.EffectToken.Get(Context).IsPlaceholder());
		}
		NativeFrame->EffectToken = Interpreter.EffectToken.Get(Context);

		V_DIE_IF(Result == FOpResult::Fail);
		return Result;
	}

	static FOpResult::EKind Unwind(FRunningContext Context, VTask& Task)
	{
		VVM_PROFILE_ENTRY_SCOPE();

		FNativeFrame* NativeFrame = Context.NativeFrame();
		V_DIE_UNLESS(NativeFrame);

		V_DIE_UNLESS(Task.Phase == VTask::EPhase::CancelStarted && !Task.LastChild);

		if (ShouldTrace())
		{
			UE_LOGF(LogVerseVM, Display, "");
			UE_LOGF(LogVerseVM, Display, "Unwinding:");
		}

		Task.Resume(Context);

		CheckForNativeCallHandshake(Context);
		FInterpreter Interpreter(
			Context,
			FExecutionState(Task.ResumePC, Task.ResumeFrame.Get()),
			NativeFrame->EffectToken,
			NativeFrame->GetFailureContextForVMEntry(),
			&Task,
			NativeFrame->BatchedRefs);

		FOpResult::EKind UnwindResult = Interpreter.BeginUnwind(Interpreter.State.PC);
		if (UnwindResult == FOpResult::Error)
		{
			return FOpResult::Error;
		}
		FOpResult::EKind Result = Interpreter.Execute(Context.GetStackPointer());

		NativeFrame->EffectToken = Interpreter.EffectToken.Get(Context);

		V_DIE_IF(Result == FOpResult::Fail);
		return Result;
	}
};

FOpResult VFunction::InvokeWithSelf(FRunningContext Context, VValue InSelf, const Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs, TArrayView<VValue> NamedArgVals, bool bRequireConcreteEffectToken)
{
	return FInterpreter::InvokeWithSelf(Context, *this, InSelf, Arguments, NamedArgs, NamedArgVals, bRequireConcreteEffectToken);
}

FOpResult VFunction::InvokeWithSelf(FRunningContext Context, VValue InSelf, VValue Argument, TWriteBarrier<VUniqueString>* NamedArg)
{
	if (NamedArg)
	{
		TArray<TWriteBarrier<VUniqueString>> NamedArgs{*NamedArg};
		Args NamedArgVals{Argument};
		return FInterpreter::InvokeWithSelf(Context, *this, InSelf, VFunction::Args{Argument}, NamedArgs, NamedArgVals);
	}
	return FInterpreter::InvokeWithSelf(Context, *this, InSelf, VFunction::Args{Argument});
}

FOpResult VFunction::Spawn(FRunningContext Context, const Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs, TArrayView<VValue> NamedArgVals)
{
	return FInterpreter::Spawn(Context, *this, Arguments, NamedArgs, NamedArgVals);
}

FOpResult::EKind VTask::Resume(FRunningContext Context, VValue ResumeArgument)
{
	return FInterpreter::Resume(Context, ResumeArgument, *this);
}

FOpResult::EKind VTask::Unwind(FRunningContext Context)
{
	return FInterpreter::Unwind(Context, *this);
}

void FContextImpl::GetCurrentPC(FOp*& OutPC, VFrame*& OutFrame, VTask*& OutTask)
{
	if (_CurrentInterpreter)
	{
		_CurrentInterpreter->GetCurrentPC(OutPC, OutFrame, OutTask);
	}
	else
	{
		OutPC = nullptr;
		OutFrame = nullptr;
		OutTask = nullptr;
	}
}

} // namespace Verse
#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
