// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_VERSE_VM
#include "Async/ManualResetEvent.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Thread.h"
#include "TestHelpers.h"
#include "UObject/Package.h"
#include "VerseRuntimeTests.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMMutableArrayInline.h"
#include "VerseVM/Inline/VVMValueObjectInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecodesAndCaptures.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMContextImpl.h"
#include "VerseVM/VVMGlobalHeapPtr.h"
#include "VerseVM/VVMLoadFieldInlineCache.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMStrongCellRegistry.h"
#include "VerseVM/VVMVerseHangDetection.h"
#include "VerseVM/VVMWeakCellMap.h"

#include <atomic>

// Named rather than anonymous so the using-directive cannot leak into other files in a unity build.
namespace VerseVMThreadingTests
{
using namespace Verse;
constexpr int32 NumCacheWorkers = 16;

// NewObject caches one emergent type pointer instead of a class pointer and a type offset.
static_assert(sizeof(FOpNewObject) == 24);

// Cached forms name their base opcode. Other instructions and every captures struct have none.
static_assert(UncachedOpcodeOf<FOpNewObject>() == EOpcode::NewObject);
static_assert(UncachedOpcodeOf<FOpNewObjectICClass>() == EOpcode::NewObject);
static_assert(UncachedOpcodeOf<FOpLoadFieldICOffset>() == EOpcode::LoadField);
static_assert(UncachedOpcodeOf<FOpLoadFieldForCallICFunction>() == EOpcode::LoadFieldForCall);
static_assert(UncachedOpcodeOf<FOpCreateFieldICUObject>() == EOpcode::CreateField);
static_assert(!UncachedOpcodeOf<FOpReturn>().IsSet());
static_assert(!UncachedOpcodeOf<FNewObjectICClassSuspensionCaptures>().IsSet());
static_assert(!UncachedOpcodeOf<FLoadFieldICOffsetSuspensionCaptures>().IsSet());
template <typename OpType>
concept CHasUncachedOpcode = requires { OpType::UncachedOpcode; };
static_assert(CHasUncachedOpcode<FOpLoadFieldICOffset> && CHasUncachedOpcode<FOpNewObject> && !CHasUncachedOpcode<FOpReturn>);
static_assert(!CHasUncachedOpcode<FLoadFieldICOffsetSuspensionCaptures>);

static_assert(IsNewObjectOp<FOpNewObjectICClass>() && !IsNewObjectOp<FOpLoadField>());
static_assert(IsLoadFieldOp<FOpLoadFieldICOffset>() && !IsLoadFieldOp<FOpLoadFieldForCallICFunction>() && !IsLoadFieldOp<FOpReturn>());
static_assert(IsLoadFieldForCallOp<FOpLoadFieldForCallICFunction>() && !IsLoadFieldForCallOp<FOpLoadFieldICOffset>());
static_assert(IsCreateFieldOp<FOpCreateFieldICUObject>() && !IsCreateFieldOp<FOpNewObject>());

// IsInlineCacheOp guards the hit paths, so a wrong answer would silently drop one while the tests still pass.
static_assert(IsInlineCacheOp<FOpNewObjectICClass>() && !IsInlineCacheOp<FOpNewObject>() && !IsInlineCacheOp<FNewObjectICClassSuspensionCaptures>()
			  && !IsInlineCacheOp<FNewObjectSuspensionCaptures>());
static_assert(IsInlineCacheOp<FOpLoadFieldICOffset>() && IsInlineCacheOp<FOpLoadFieldICConstant>() && IsInlineCacheOp<FOpLoadFieldICFunction>()
			  && IsInlineCacheOp<FOpLoadFieldICAccessor>() && !IsInlineCacheOp<FOpLoadField>());
static_assert(!IsInlineCacheOp<FLoadFieldSuspensionCaptures>() && !IsInlineCacheOp<FLoadFieldICOffsetSuspensionCaptures>()
			  && !IsInlineCacheOp<FLoadFieldICConstantSuspensionCaptures>() && !IsInlineCacheOp<FLoadFieldICFunctionSuspensionCaptures>()
			  && !IsInlineCacheOp<FLoadFieldICAccessorSuspensionCaptures>());
static_assert(IsInlineCacheOp<FOpLoadFieldForCallICFunction>() && !IsInlineCacheOp<FOpLoadFieldForCall>()
			  && !IsInlineCacheOp<FLoadFieldForCallICFunctionSuspensionCaptures>() && !IsInlineCacheOp<FLoadFieldForCallSuspensionCaptures>());
static_assert(IsInlineCacheOp<FOpCreateFieldICValueObjectConstant>() && IsInlineCacheOp<FOpCreateFieldICValueObjectField>()
			  && IsInlineCacheOp<FOpCreateFieldICNativeStruct>() && IsInlineCacheOp<FOpCreateFieldICUObject>() && !IsInlineCacheOp<FOpCreateField>());
static_assert(!IsInlineCacheOp<FCreateFieldSuspensionCaptures>() && !IsInlineCacheOp<FCreateFieldICValueObjectConstantSuspensionCaptures>()
			  && !IsInlineCacheOp<FCreateFieldICValueObjectFieldSuspensionCaptures>()
			  && !IsInlineCacheOp<FCreateFieldICNativeStructSuspensionCaptures>()
			  && !IsInlineCacheOp<FCreateFieldICUObjectSuspensionCaptures>());
static_assert(!IsInlineCacheOp<FOpReturn>());

// Set by a test that wants the next call of RunHookThunk to run a hook between the instructions of a function.
TFunction<void()> GRunHook;

// Runs GRunHook. The native call does not need the effect token, so it runs while earlier instructions are still suspended.
AUTORTFM_DISABLE FNativeCallResult RunHookThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	if (GRunHook)
	{
		GRunHook();
	}
	V_RETURN(VValue());
}

// The time after which WatchdogLoopThunk gives up and raises a different runtime error.
std::atomic<double> GWatchdogLoopDeadline = 0.0;

// Does nothing until GWatchdogLoopDeadline passes. Then it raises NativeInternal, so that a test of the computation watchdog
// fails with the wrong runtime error instead of hanging when the watchdog does not run.
AUTORTFM_DISABLE FNativeCallResult WatchdogLoopThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	if (FPlatformTime::Seconds() > GWatchdogLoopDeadline.load())
	{
		Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_NativeInternal, FText::FromString(TEXT("The watchdog did not fire.")));
		return {FOpResult::Error};
	}
	V_RETURN(VValue());
}

// Runs a function that returns at once. This starts the computation watchdog of the context.
AUTORTFM_DISABLE bool RunTrivialFunction(FRunningContext Context)
{
	FEmptyLocationOpEmitter Emitter(Context, 0, 0);
	Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
	return TransactThenInvoke(Context, MakeFunction(Context, Emitter), VFunction::Args{}).IsReturn();
}

// Runs an endless loop under a 0.1 s hang threshold. Only the computation watchdog of the context can end it, with a computation
// limit error. Returns whether the loop ended with an error. Clears the thread's hang detection override.
AUTORTFM_DISABLE bool RunHangingLoop(FRunningContext Context)
{
	VNativeProcedure& LoopProcedure = VNativeProcedure::New(Context, 0, WatchdogLoopThunk, VUniqueString::New(Context, "WatchdogLoop"));
	VFunction& LoopFunction = VFunction::New(Context, LoopProcedure, GlobalFalse());
	FEmptyLocationOpEmitter Emitter(Context, 0, 0);
	const FRegisterIndex CallResult = Emitter.AllocateRegister();
	const FConstantIndex LoopConstant = Emitter.AllocateConstant(LoopFunction);
	const FOpEmitter::FLabel Top = Emitter.AllocateAndBindLabel();
	Emitter.Reset(CallResult);
	Emitter.Call(
		CallResult, LoopConstant, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bCalleeYields*/ false);
	Emitter.Jump(Top);
	Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
	VFunction& Function = MakeFunction(Context, Emitter);

	GWatchdogLoopDeadline = FPlatformTime::Seconds() + 30.0;
	VerseHangDetection::SetThreadOverride(VerseHangDetection::FHangDetectionSettings{0.1f, true});
	const bool bError = TransactThenInvoke(Context, Function, VFunction::Args{}).IsError();
	VerseHangDetection::SetThreadOverride({});
	return bError;
}

// The global registry is private to VCell and has no count accessor, so the tests drive a registry of their own through its return values.
// Roots register with the heap forever, so this one is created once and never destroyed. Every test leaves it empty.
FStrongCellRegistry& GetTestStrongCellRegistry()
{
	static FStrongCellRegistry* Registry = new FStrongCellRegistry;
	return *Registry;
}
} // namespace VerseVMThreadingTests

BEGIN_DEFINE_SPEC(FVerseVMThreadingTestFixture, "VerseVMThreading",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMThreadingTestFixture)

void FVerseVMThreadingTestFixture::Define()
{
	using namespace Verse;
	using namespace VerseVMThreadingTests;

	BeforeEach([] {
		VerseRuntimeTestsCpp::EnterFrankenGCContext();
		VerseRuntimeTestsCpp::ExitVMContext();
	});
	AfterEach([] {
		VerseRuntimeTestsCpp::EnterVMContext();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		VerseRuntimeTestsCpp::ResetGlobalProgramAndExitFrankenGCContext();
	});

	for (int32 Mode = 0; Mode < 3; ++Mode)
	{
		const TCHAR* Names[] = {TEXT("NewObject cold fills do not acquire the procedure mutex"), TEXT("NewObject cache hits do not acquire the procedure mutex"), TEXT("NewObject cache replacements do not acquire the procedure mutex")};
		It(Names[Mode], [this, Mode] {
			FRunningContext::Create([&](FRunningContext Context) {
				VClass& Class = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "(cache_test:)Field"), VValue())});
				VArchetype& Archetype = VArchetype::New(Context, VValue(), {});
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				Emitter.NewObject(ResultRegister, Emitter.AllocateConstant(Archetype), Emitter.Argument(0));
				Emitter.Return(ResultRegister);
				VFunction& Function = MakeFunction(Context, Emitter);
				if (Mode != 0)
				{
					VClass& WarmClass = Mode == 1 ? Class : MakeTestClass(Context, {});
					TestTrue(TEXT("Warm the cache"), TransactThenInvoke(Context, Function, VValue(WarmClass)).IsReturn());
				}
				VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();
				std::atomic<bool> bReady = false;
				std::atomic<bool> bStart = false;
				std::atomic<bool> bDone = false;
				bool bCorrect = false;
				FThread Worker(TEXT("VerseNewObjectCache"), [&] {
					FRunningContext::Create([&](FRunningContext WorkerContext) {
						WorkerContext.RelinquishAccess([&](FIOContext) {
							bReady = true;
							VerseRuntimeTestsCpp::SpinUntil([&] { return bStart.load(); }, TEXT("the game thread to lock the procedure"));
						});
						const FOpResult Result = TransactThenInvoke(WorkerContext, Function, VValue(Class));
						bCorrect = Result.IsReturn() && Result.Value.IsCellOfType<VValueObject>()
								&& Result.Value.AsCell().GetEmergentType()->Type.Get() == &Class
								&& Result.Value.AsCell().GetEmergentType()->Shape->NumIndexedFields == 1;
						bDone = true;
					});
				});
				bool bCompletedWhileLocked = false;
				Context.RelinquishAccess([&](FIOContext) {
					VerseRuntimeTestsCpp::SpinUntil([&] { return bReady.load(); }, TEXT("the worker to start"));
					{
						FCellUniqueLock Lock(Procedure.Mutex);
						bStart = true;
						// Fail softly on timeout, so the lock is released and the worker can finish.
						const double Deadline = FPlatformTime::Seconds() + 30.0;
						while (!bDone.load() && FPlatformTime::Seconds() < Deadline)
						{
							FPlatformProcess::YieldThread();
						}
						bCompletedWhileLocked = bDone.load();
					}
					Worker.Join();
				});
				TestTrue(TEXT("Allocation completes while another thread holds the procedure mutex"), bCompletedWhileLocked);
				TestTrue(TEXT("The allocation uses the requested class and layout"), bCorrect);
			});
		});
	}

	It("LoadField fill takes the procedure lock and a fill that lost the race does not publish", [this] {
		FRunningContext::Create([&](FRunningContext Context) {
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			// Use the same field name for an object field and a shape constant.
			VClass& OffsetClass = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			VClass& ConstantClass = MakeTestClass(Context, {VArchetype::VEntry::Constant(Context, Field, VValue(), VInt(4242))});
			VValueObject& OffsetObject = OffsetClass.NewVObject(Context, OffsetClass.GetArchetype());
			OffsetObject.CreateField(Context, Field, nullptr);
			OffsetObject.SetField(Context, Field, VInt(1111));
			VValueObject& ConstantObject = ConstantClass.NewVObject(Context, ConstantClass.GetArchetype());

			auto EmitLoadField = [&](int32& OutOffset) -> VFunction& {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				OutOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
				Emitter.Return(ResultRegister);
				return MakeFunction(Context, Emitter);
			};
			auto GetOp = [](VFunction& Function, int32 Offset) -> FOpLoadField& {
				return *BitCast<FOpLoadField*>(Function.Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(Offset));
			};
			auto Loads = [](FRunningContext InContext, VFunction& Function, VValueObject& Object, int32 Expected) {
				const FOpResult Result = TransactThenInvoke(InContext, Function, VFunction::Args{VValue(Object)});
				return Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == Expected;
			};

			// Entries are shared per type, so these fills create the entries that the function under test gets.
			int32 OffsetControlOffset = 0;
			int32 ConstantControlOffset = 0;
			VFunction& OffsetControl = EmitLoadField(OffsetControlOffset);
			VFunction& ConstantControl = EmitLoadField(ConstantControlOffset);
			TestTrue(TEXT("Fill the offset control"), Loads(Context, OffsetControl, OffsetObject, 1111));
			TestTrue(TEXT("Fill the constant control"), Loads(Context, ConstantControl, ConstantObject, 4242));
			const FOpLoadField& OffsetControlOp = GetOp(OffsetControl, OffsetControlOffset);
			const FOpLoadField& ConstantControlOp = GetOp(ConstantControl, ConstantControlOffset);
			TestTrue(TEXT("The offset case is cached"), OffsetControlOp.Opcode == EOpcode::LoadFieldICOffset);
			TestTrue(TEXT("The constant case is cached"), ConstantControlOp.Opcode == EOpcode::LoadFieldICConstant);
			const VLoadFieldCacheEntry* OffsetEntry = OffsetControlOp.Cache;
			const VLoadFieldCacheEntry* ConstantEntry = ConstantControlOp.Cache;

			int32 LoadFieldOffset = 0;
			VFunction& Function = EmitLoadField(LoadFieldOffset);
			VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();
			FOpLoadField& Op = GetOp(Function, LoadFieldOffset);
			std::atomic<bool> bReady = false;
			std::atomic<bool> bStart = false;
			std::atomic<bool> bDone = false;
			bool bCorrect = false;
			FThread Worker(TEXT("VerseLoadFieldFill"), [&] {
				FRunningContext::Create([&](FRunningContext WorkerContext) {
					WorkerContext.RelinquishAccess([&](FIOContext) {
						bReady = true;
						VerseRuntimeTestsCpp::SpinUntil([&] { return bStart.load(); }, TEXT("the game thread to lock the procedure"));
					});
					bCorrect = Loads(WorkerContext, Function, ConstantObject, 4242);
					bDone = true;
				});
			});
			bool bParked = false;
			Context.RelinquishAccess([&](FIOContext) {
				VerseRuntimeTestsCpp::SpinUntil([&] { return bReady.load(); }, TEXT("the worker to start"));
				{
					FCellUniqueLock Lock(Procedure.Mutex);
					bStart = true;
					// Wait for the worker's fill to park on the lock.
					// Fail softly on timeout, so the lock is released and the worker can finish.
					auto IsParked = [&] { return (Procedure.Mutex.load() & Verse::Private::VCellMutexParams::MayHaveWaitingLockFlag) != 0; };
					const double Deadline = FPlatformTime::Seconds() + 30.0;
					while (!IsParked() && !bDone.load() && FPlatformTime::Seconds() < Deadline)
					{
						FPlatformProcess::YieldThread();
					}
					bParked = IsParked();
					// Win the race: publish the offset fill while the worker waits.
					Op.Cache = OffsetEntry;
					Op.Opcode = EOpcode::LoadFieldICOffset;
				}
				Worker.Join();
			});
			TestTrue(TEXT("The fill waits for the procedure lock"), bParked);
			TestTrue(TEXT("The fill that lost the race returns the field's real value"), bCorrect);
			TestTrue(TEXT("The fill that lost the race does not publish its entry"), Op.Cache != ConstantEntry);
			TestTrue(TEXT("The winning fill's opcode and entry stay paired"), Op.Opcode == EOpcode::LoadFieldICOffset && Op.Cache == OffsetEntry);
			TestTrue(TEXT("The winning fill hits"), Loads(Context, Function, OffsetObject, 1111));
			TestTrue(TEXT("The other type misses and returns its value"), Loads(Context, Function, ConstantObject, 4242));
		});
	});

	for (int32 Mode = 0; Mode < 4; ++Mode)
	{
		const bool bKeepClassAlive = (Mode & 1) != 0;
		const bool bResetOpcode = (Mode & 2) != 0;
		const TCHAR* Names[] = {TEXT("NewObject cache clears dead types and refills after GC"), TEXT("NewObject cache survives GC with a live class"), TEXT("NewObject base opcode clears dead types after a racing reset"), TEXT("NewObject base opcode retains a live type after a racing reset")};
		It(Names[Mode], [this, bKeepClassAlive, bResetOpcode] {
			TGlobalHeapPtr<VFunction> Function;
			TGlobalHeapPtr<VClass> ClassRoot;
			TGlobalHeapPtr<VWeakCellMap> Witness;
			int32 NewObjectOffset = 0;
			for (int32 Round = 0; Round < 8; ++Round)
			{
				FRunningContext::Create([&](FRunningContext Context) {
					Witness.Set(Context, &VWeakCellMap::New(Context));
					VClass& Class = MakeTestClass(Context, {});
					ClassRoot.Set(Context, bKeepClassAlive ? &Class : nullptr);
					VArchetype& Archetype = VArchetype::New(Context, VValue(), {});
					FEmptyLocationOpEmitter Emitter(Context, 1, 0);
					const auto ResultRegister = Emitter.AllocateRegister();
					NewObjectOffset = Emitter.NewObject(ResultRegister, Emitter.AllocateConstant(Archetype), Emitter.Argument(0));
					Emitter.Return(ResultRegister);
					Function.Set(Context, &MakeFunction(Context, Emitter));
					const FOpResult Result = TransactThenInvoke(Context, *Function, VValue(Class));
					TestTrue(TEXT("Populate the cache"), Result.IsReturn());
					if (Result.IsReturn())
					{
						VEmergentType* Type = Result.Value.AsCell().GetEmergentType();
						Witness->Add(Context, Type, Type);
					}
					if (bResetOpcode)
					{
						// Simulate a fill racing census: a base opcode with a non-null cache pointer.
						Function->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(NewObjectOffset)->Opcode = EOpcode::NewObject;
					}
				});
				// The setup stack has left the VM.
				// Only the optional class root retains the cached type.
				VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
				FRunningContext::Create([&](FRunningContext Context) {
					TestEqual(TEXT("The cache itself does not retain its type"), Witness->IsEmpty(), !bKeepClassAlive);
					VProcedure& Procedure = Function->Procedure.Get().StaticCast<VProcedure>();
					auto& Op = *BitCast<FOpNewObjectICClass*>(Procedure.GetPCForOffset(NewObjectOffset));
					TestEqual(TEXT("Census retains only a live entry"), Op.CachedEmergentType != nullptr, bKeepClassAlive);
					TestTrue(TEXT("Census resets dead entries to the uncached opcode"), Op.Opcode == (bKeepClassAlive && !bResetOpcode ? EOpcode::NewObjectICClass : EOpcode::NewObject));
					if (!bKeepClassAlive)
					{
						// Simulate dispatch before invalidation.
						// Clear the pointer so a failed assertion cannot cause a dead type to be dereferenced.
						Op.CachedEmergentType = nullptr;
						Op.Opcode = EOpcode::NewObjectICClass;
					}
					VClass& Class = bKeepClassAlive ? *ClassRoot : MakeTestClass(Context, {VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "(cache_test:)AfterGC"), VValue())});
					std::atomic<int32> Mismatches = 0;
					RunWorkers(Context, NumCacheWorkers, [&](FRunningContext Worker, int32) {
						for (int32 Iteration = 0; Iteration < 64; ++Iteration)
						{
							const FOpResult Result = TransactThenInvoke(Worker, *Function, VValue(Class));
							const VValueObject* Object = Result.IsReturn() ? Result.Value.DynamicCast<VValueObject>() : nullptr;
							Mismatches += !Object || Object->GetEmergentType()->Type.Get() != &Class
									   || Object->GetEmergentType()->Shape->NumIndexedFields != (bKeepClassAlive ? 0u : 1u);
						}
					});
					TestEqual(TEXT("Concurrent hits and refills use the correct class and layout after GC"), Mismatches.load(), 0);
					ClassRoot.Set(Context, nullptr);
				});
			}
		});
	}

	It("LoadField cache rejects an entry the dispatched handler cannot interpret", [this] {
		FRunningContext::Create([&](FRunningContext Context) {
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			// Use the same field name for an object field and a shape constant.
			VClass& OffsetClass = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			VClass& ConstantClass = MakeTestClass(Context, {VArchetype::VEntry::Constant(Context, Field, VValue(), VInt(4242))});
			VValueObject& OffsetObject = OffsetClass.NewVObject(Context, OffsetClass.GetArchetype());
			OffsetObject.CreateField(Context, Field, nullptr);
			OffsetObject.SetField(Context, Field, VInt(1111));
			VValueObject& ConstantObject = ConstantClass.NewVObject(Context, ConstantClass.GetArchetype());

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const auto ResultRegister = Emitter.AllocateRegister();
			const int32 LoadFieldOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
			Emitter.Return(ResultRegister);
			VFunction& Function = MakeFunction(Context, Emitter);
			VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();
			auto& Op = *BitCast<FOpLoadFieldICOffset*>(Procedure.GetPCForOffset(LoadFieldOffset));

			TestTrue(TEXT("Populate the cache with the object-offset case"), TransactThenInvoke(Context, Function, VFunction::Args{VValue(OffsetObject)}).IsReturn());
			TestTrue(TEXT("The offset case is cached"), Op.Opcode == EOpcode::LoadFieldICOffset);

			// Simulate a handler that dispatched before census reset the instruction and then loads the entry of a later refill:
			// the offset opcode with a constant entry.
			// The type guard matches, so the kind check must reject this payload.
			VEmergentType& ConstantType = *ConstantObject.GetEmergentType();
			const uint32 ConstantFieldIndex = ConstantType.Shape->GetFieldIndex(Field);
			VLoadFieldCacheEntry& ConstantEntry = ConstantType.GetOrCreateLoadFieldCacheEntry(
				Context, ConstantFieldIndex, FLoadFieldCacheCase::Constant(&ConstantType, VInt(4242)));
			Op.Cache = &ConstantEntry;

			const FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue(ConstantObject)});
			TestTrue(TEXT("A mismatched entry kind misses instead of reinterpreting the payload"), Result.IsReturn());
			TestTrue(TEXT("The miss returns the field's real value"), Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 4242);
		});
	});

	// The handler has no kind check: the guard, the entry's kind and the object's representation already select a safe transition.
	// This checks that a mismatched opcode stays harmless.
	It("CreateField cache tolerates an entry the dispatched handler cannot interpret", [this] {
		FRunningContext::Create([&](FRunningContext Context) {
			constexpr int32 FallthroughValue = 1;
			constexpr int32 FailureValue = 2;
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			// Use the same field name for a new object field and an existing shape constant.
			VClass& FieldClass = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			VClass& ConstantClass = MakeTestClass(Context, {VArchetype::VEntry::Constant(Context, Field, VValue(), VInt(4242))});

			// The fallthrough and OnFailure paths return different values, so the result tells which one ran.
			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const auto Leniency = Emitter.AllocateRegister();
			const auto Failure = Emitter.AllocateLabel();
			const int32 CreateFieldOffset =
				Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(0), Field, Failure);
			Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, Failure);
			Emitter.Return(Emitter.AllocateConstant(VInt(FallthroughValue)));
			Emitter.BindLabel(Failure);
			Emitter.Return(Emitter.AllocateConstant(VInt(FailureValue)));
			VFunction& Function = MakeFunction(Context, Emitter);
			VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();
			auto& Op = *BitCast<FOpCreateFieldICValueObjectField*>(Procedure.GetPCForOffset(CreateFieldOffset));

			VEmergentType& FieldType = *FieldClass.NewVObject(Context, FieldClass.GetArchetype()).GetEmergentType();
			VValueObject& FilledObject = FieldClass.NewVObjectOfEmergentType(Context, FieldType);
			const FOpResult FillResult = TransactThenInvoke(Context, Function, VFunction::Args{VValue(FilledObject)});
			TestTrue(TEXT("Populate the cache with the object-field case"),
				FillResult.IsReturn() && FillResult.Value.IsInt32() && FillResult.Value.AsInt32() == FallthroughValue);
			TestTrue(TEXT("The object-field case is cached"), Op.Opcode == EOpcode::CreateFieldICValueObjectField);
			VEmergentType* const TransitionedType = FilledObject.GetEmergentType();
			TestTrue(TEXT("The fill transitions the object"), TransitionedType != &FieldType);
			const VCreateFieldCacheEntry* const FieldEntry = Op.Cache;

			// Simulate racing fills: pair a field-creation opcode with a constant entry.
			// The type guard matches, but the entry creates no field and has no transition.
			VValueObject& ConstantObject = ConstantClass.NewVObject(Context, ConstantClass.GetArchetype());
			VEmergentType& ConstantType = *ConstantObject.GetEmergentType();
			FCreateFieldCacheCase ConstantCase;
			ConstantCase.Kind = FCreateFieldCacheCase::EKind::ValueObjectConstant;
			VCreateFieldCacheEntry& ConstantEntry = ConstantType.GetOrCreateCreateFieldCacheEntry(Context, Field, ConstantCase);
			Op.Cache = &ConstantEntry;

			// The shape constant already exists, so CreateField fails like it does on the miss path.
			const FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue(ConstantObject)});
			TestTrue(TEXT("A mismatched entry kind takes the failure label like the miss path"),
				Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == FailureValue);
			TestTrue(TEXT("The object keeps its emergent type"), ConstantObject.GetEmergentType() == &ConstantType);
			const FOpResult FieldValue = ConstantObject.LoadField(Context, Field, ConstantObject);
			TestTrue(TEXT("The shape constant is still readable"), FieldValue.IsReturn() && FieldValue.Value.IsInt32() && FieldValue.Value.AsInt32() == 4242);

			// The reverse pairing: a constant opcode with an object-field entry whose source type matches.
			// The entry's kind selects the transition, so it is applied as on the miss path.
			Op.Opcode = EOpcode::CreateFieldICValueObjectConstant;
			Op.Cache = FieldEntry;
			VValueObject& ReverseObject = FieldClass.NewVObjectOfEmergentType(Context, FieldType);
			const FOpResult ReverseResult = TransactThenInvoke(Context, Function, VFunction::Args{VValue(ReverseObject)});
			TestTrue(TEXT("A mismatched opcode with a matching entry falls through like the miss path"),
				ReverseResult.IsReturn() && ReverseResult.Value.IsInt32() && ReverseResult.Value.AsInt32() == FallthroughValue);
			TestTrue(TEXT("The entry's transition is applied"), ReverseObject.GetEmergentType() == TransitionedType);
		});
	});

	for (const int32 WorkerCount : {1, NumCacheWorkers})
	{
		const FString Prefix = WorkerCount == 1 ? TEXT("Serial control: ") : TEXT("Concurrent: ");
		It(Prefix + TEXT("shared cold emergent type cache preserves every layout"), [this, WorkerCount] {
			FRunningContext::Create([&](FRunningContext Context) {
				constexpr int32 NumLayouts = 128;
				VClass& Class = MakeTestClass(Context, {});
				TArray<VArchetype*> Archetypes;
				TArray<VUniqueString*> Names;
				for (int32 Index = 0; Index < NumLayouts; ++Index)
				{
					Names.Add(&VUniqueString::New(Context, FUtf8String::Printf("(cache_test:)Field%d", Index)));
					Archetypes.Add(&VArchetype::New(Context, VValue(), {VArchetype::VEntry::Field(Context, *Names.Last(), VValue())}));
				}
				std::atomic<int32> Mismatches = 0;
				RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32 Index) {
					for (int32 Iteration = 0; Iteration < NumLayouts * 4; ++Iteration)
					{
						const int32 Layout = (Iteration + Index * 7) % NumLayouts;
						VValueObject& Object = Class.NewVObject(Worker, *Archetypes[Layout]);
						const VShape& Shape = *Object.GetEmergentType()->Shape;
						Mismatches += Shape.NumIndexedFields != 1 || Shape.GetField(*Names[Layout]) == nullptr;
					}
				});
				TestEqual(TEXT("Every object has its requested field layout"), Mismatches.load(), 0);
			});
		});

		for (int32 CacheKind = 0; CacheKind < 3; ++CacheKind)
		{
			const TCHAR* CacheNames[] = {
				TEXT("shared cold value-object class cache publishes one type"),
				TEXT("shared cold native-struct class cache publishes one type"),
				TEXT("shared cold constructor-wrapper class cache publishes one type")};
			It(Prefix + CacheNames[CacheKind], [this, WorkerCount, CacheKind] {
				FRunningContext::Create([&](FRunningContext Context) {
					constexpr int32 NumRounds = 32;
					VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
					VShape::FieldsMap Fields;
					Fields.Add({Context, Field}, VShape::VEntry::Offset());
					VShape* Shape = VShape::New(Context, MoveTemp(Fields));
					// Resolve metadata on the game thread without warming any VClass cache.
					UVerseStruct* NativeStruct = CacheKind ? NewObject<UVerseStruct>(GetTransientPackage(), NAME_None, RF_Transient) : nullptr;
					if (NativeStruct)
					{
						NativeStruct->Shape.Set(Context, *Shape);
					}
					TArray<VClass*> Classes;
					for (int32 Round = 0; Round < NumRounds; ++Round)
					{
						Classes.Add(&MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())}, NativeStruct));
					}
					TArray<VEmergentType*> FirstTypes;
					FirstTypes.SetNumZeroed(NumRounds * WorkerCount);
					FWorkerBarrier RoundBarrier(WorkerCount);
					std::atomic<int32> Mismatches = 0;
					auto GetType = [&](FRunningContext Worker, VClass& Class) -> VEmergentType* {
						if (CacheKind == 0)
						{
							return Class.NewVObject(Worker, Class.GetArchetype()).GetEmergentType();
						}
						if (CacheKind == 1)
						{
							return &Class.GetOrCreateEmergentTypeForNativeStruct(Worker);
						}
						return &Class.GetOrCreateEmergentTypeForNativeConstructorWrapper(Worker, Shape);
					};
					RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32 Index) {
						for (int32 Round = 0; Round < NumRounds; ++Round)
						{
							RoundBarrier.ArriveAndWait(Worker);
							VClass& Class = *Classes[Round];
							VEmergentType* Type = GetType(Worker, Class);
							FirstTypes[Round * WorkerCount + Index] = Type;
							if (CacheKind < 2)
							{
								Mismatches += Type->Type.Get() != &Class || Type->Shape->NumIndexedFields != 1 || !Type->Shape->GetField(Field);
							}
							else
							{
								Mismatches += Type->IsFieldCreated(0);
							}
							for (int32 Hit = 0; Hit < 8; ++Hit)
							{
								Mismatches += GetType(Worker, Class) != Type;
							}
						}
					});
					int32 DifferentTypes = 0;
					for (int32 Round = 0; Round < NumRounds; ++Round)
					{
						VEmergentType* PublishedType = GetType(Context, *Classes[Round]);
						for (int32 Index = 0; Index < WorkerCount; ++Index)
						{
							DifferentTypes += FirstTypes[Round * WorkerCount + Index] != PublishedType;
						}
					}
					TestEqual(TEXT("Cold contenders receive the same published type"), DifferentTypes, 0);
					TestEqual(TEXT("Hot lookups preserve identity and the requested layout"), Mismatches.load(), 0);
				});
			});
		}

		It(Prefix + TEXT("shared cold field transition cache preserves created fields"), [this, WorkerCount] {
			FRunningContext::Create([&](FRunningContext Context) {
				TArray<VArchetype::VEntry> Fields;
				for (int32 Index = 0; Index < NumCacheWorkers; ++Index)
				{
					Fields.Add(VArchetype::VEntry::Field(Context, VUniqueString::New(Context, FUtf8String::Printf("(cache_test:)Field%d", Index)), VValue()));
				}
				VClass& Class = MakeTestClass(Context, Fields);
				VEmergentType& Base = *Class.NewVObject(Context, Class.GetArchetype()).GetEmergentType();
				constexpr int32 NumRounds = 32;
				TArray<VEmergentType*> Bases;
				for (int32 Round = 0; Round < NumRounds; ++Round)
				{
					Bases.Add(VEmergentType::New(Context, Base.Shape.Get(), &Class, &VValueObject::StaticCppClassInfo));
				}
				FWorkerBarrier RoundBarrier(WorkerCount);
				std::atomic<int32> Mismatches = 0;
				RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32 Index) {
					for (int32 Round = 0; Round < NumRounds; ++Round)
					{
						RoundBarrier.ArriveAndWait(Worker);
						const uint32 Field = Index;
						VEmergentType* Transition = Bases[Round]->MarkFieldAsCreated(Worker, Field);
						for (uint32 Other = 0; Other < NumCacheWorkers; ++Other)
						{
							Mismatches += Transition->IsFieldCreated(Other) != (Other == Field);
						}
					}
				});
				TestEqual(TEXT("Transitions mark only the requested field"), Mismatches.load(), 0);
				int32 LostEntries = 0;
				for (VEmergentType* RoundBase : Bases)
				{
					// Do not call MarkFieldAsCreated again: a repeat would repair a lost publication.
					for (int32 Field = 0; Field < WorkerCount; ++Field)
					{
						LostEntries += !RoundBase->CachedFieldTransitions || !RoundBase->CachedFieldTransitions->Find(Context, VInt(Field)).DynamicCast<VEmergentType>();
					}
				}
				TestEqual(TEXT("Every concurrent cache insertion remains published"), LostEntries, 0);
			});
		});

		for (const bool bSharedBytecode : {true, false})
		{
			for (int32 Operation = 0; Operation < 4; ++Operation)
			{
				if (!bSharedBytecode && WorkerCount == 1)
				{
					continue;
				}
				const TCHAR* Names[] = {TEXT("Shared NewObject inline cache keeps class and layout paired"), TEXT("Shared LoadField inline cache returns the correct field"), TEXT("Shared CreateField inline cache keeps transitions paired"), TEXT("Shared CreateField inline cache keeps constant and field cases paired")};
				It((bSharedBytecode ? Prefix : FString(TEXT("Per-worker bytecode control: "))) + Names[Operation], [this, Operation, WorkerCount, bSharedBytecode] {
					FRunningContext::Create([&](FRunningContext Context) {
						VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
						// Each cold round uses fresh classes, so it allocates and publishes new cache entries.
						const int32 NumColdProcedures = (Operation == 1 || Operation == 3) ? 64 : 1;
						TArray<VClass*> Classes;
						TArray<VEmergentType*> Types;
						TArray<VValueObject*> Objects;
						for (int32 Round = 0; Round < NumColdProcedures; ++Round)
						{
							for (int32 Index = 0; Index < NumCacheWorkers; ++Index)
							{
								TArray<VArchetype::VEntry> Fields;
								for (int32 Padding = 0; Padding < Index; ++Padding)
								{
									Fields.Add(VArchetype::VEntry::Field(Context, VUniqueString::New(Context, FUtf8String::Printf("(cache_test:)Pad%d", Padding)), VValue()));
								}
								const bool bConstantField = (Operation == 1 || Operation == 3) && (Index % 2 != 0);
								Fields.Add(bConstantField ? VArchetype::VEntry::Constant(Context, Field, VValue(), VInt(1000 + Index))
														  : VArchetype::VEntry::Field(Context, Field, VValue()));
								VClass& Class = MakeTestClass(Context, Fields);
								Classes.Add(&Class);
								VValueObject& Object = Class.NewVObject(Context, Class.GetArchetype());
								Types.Add(Object.GetEmergentType());
								// Warm the per-type transition cache serially to isolate bytecode patching.
								if (!bConstantField)
								{
									Object.CreateField(Context, Field, nullptr);
									Object.SetField(Context, Field, VInt(1000 + Index));
								}
								Objects.Add(&Object);
							}
						}
						VArchetype& EmptyArchetype = VArchetype::New(Context, VValue(), {});
						TArray<int32> CachedOpOffsets;
						auto EmitFunction = [&]() -> VFunction& {
							FEmptyLocationOpEmitter Emitter(Context, 2, 0);
							const auto ResultRegister = Emitter.AllocateRegister();
							int32 CachedOpOffset = 0;
							if (Operation == 0)
							{
								CachedOpOffset = Emitter.NewObject(ResultRegister, Emitter.AllocateConstant(EmptyArchetype), Emitter.Argument(0));
							}
							else
							{
								if (Operation >= 2)
								{
									const auto After = Emitter.AllocateLabel();
									const auto Leniency = Emitter.AllocateRegister();
									CachedOpOffset = Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(0), Field, After);
									Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, After);
									Emitter.UnifyField(Context, Emitter.Argument(0), Field, Emitter.Argument(1));
									Emitter.BindLabel(After);
								}
								if (Operation == 1)
								{
									CachedOpOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
								}
								else
								{
									// Inspect directly after execution, keeping this independent of the LoadField IC.
									Emitter.Move(ResultRegister, Emitter.Argument(0));
								}
							}
							Emitter.Return(ResultRegister);
							CachedOpOffsets.Add(CachedOpOffset);
							return MakeFunction(Context, Emitter);
						};
						TArray<VFunction*> Functions;
						for (int32 Index = 0; Index < NumColdProcedures * (bSharedBytecode ? 1 : WorkerCount); ++Index)
						{
							Functions.Add(&EmitFunction());
						}
						std::atomic<int32> Mismatches = 0;
						FWorkerBarrier RoundBarrier(WorkerCount);
						RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32 Index) {
							for (int32 Iteration = 0; Iteration < 2048; ++Iteration)
							{
								const int32 ProcedureIndex = NumColdProcedures > 1 ? Iteration / 32 : 0;
								if (NumColdProcedures > 1 && Iteration % 32 == 0)
								{
									RoundBarrier.ArriveAndWait(Worker);
								}
								const int32 Layout = (Index + Iteration) % NumCacheWorkers;
								const int32 TypeIndex = ProcedureIndex * NumCacheWorkers + Layout;
								VValue Input = Operation == 0 ? VValue(*Classes[TypeIndex]) : VValue(*Objects[TypeIndex]);
								if (Operation >= 2)
								{
									Input = Classes[TypeIndex]->NewVObjectOfEmergentType(Worker, *Types[TypeIndex]);
								}
								const FOpResult Result = TransactThenInvoke(Worker, *Functions[ProcedureIndex + (bSharedBytecode ? 0 : Index * NumColdProcedures)], VFunction::Args{Input, VInt(1000 + Layout)});
								bool bCorrect = Result.IsReturn();
								if (bCorrect && Operation == 0)
								{
									const VValueObject* Object = Result.Value.DynamicCast<VValueObject>();
									bCorrect = Object && Object->GetEmergentType()->Type.Get() == Classes[TypeIndex]
											&& Object->GetEmergentType()->Shape->NumIndexedFields == uint64(Layout + 1);
								}
								else if (bCorrect && Operation >= 2)
								{
									VValueObject* Object = Result.Value.DynamicCast<VValueObject>();
									bCorrect = Object && Object->GetEmergentType()->Type.Get() == Classes[TypeIndex];
									if (bCorrect)
									{
										const FOpResult FieldValue = Object->LoadField(Worker, Field, *Object);
										bCorrect = FieldValue.IsReturn() && FieldValue.Value.IsInt32() && FieldValue.Value.AsInt32() == 1000 + Layout;
									}
								}
								else if (bCorrect)
								{
									bCorrect = Result.Value.IsInt32() && Result.Value.AsInt32() == 1000 + Layout;
								}
								Mismatches += !bCorrect;
							}
						});
						TestEqual(TEXT("Shared bytecode produces the requested class, layout and value"), Mismatches.load(), 0);
						const EOpcode UncachedOpcode = Operation == 0 ? EOpcode::NewObject : Operation == 1 ? EOpcode::LoadField
																											: EOpcode::CreateField;
						int32 UnfilledCaches = 0;
						int32 MismatchedKinds = 0;
						for (int32 Index = 0; Index < Functions.Num(); ++Index)
						{
							VProcedure& Procedure = Functions[Index]->Procedure.Get().StaticCast<VProcedure>();
							FOp* Op = Procedure.GetPCForOffset(CachedOpOffsets[Index]);
							UnfilledCaches += Op->Opcode == UncachedOpcode;
							if (Operation == 1)
							{
								// A fill that lost the race does not publish, so a cached opcode agrees with its entry's kind.
								// A base opcode with an entry, or a cached opcode with none, is legal.
								const VLoadFieldCacheEntry* Entry = BitCast<FOpLoadField*>(Op)->Cache;
								auto IsMismatched = [&](EOpcode Opcode, FLoadFieldCacheCase::EKind Kind) {
									return Op->Opcode == Opcode && Entry && Entry->Kind != Kind;
								};
								MismatchedKinds += IsMismatched(EOpcode::LoadFieldICOffset, FOpLoadFieldICOffset::CacheKind)
												|| IsMismatched(EOpcode::LoadFieldICConstant, FOpLoadFieldICConstant::CacheKind)
												|| IsMismatched(EOpcode::LoadFieldICFunction, FOpLoadFieldICFunction::CacheKind)
												|| IsMismatched(EOpcode::LoadFieldICAccessor, FOpLoadFieldICAccessor::CacheKind);
							}
						}
						TestEqual(TEXT("Every instruction under test was specialized"), UnfilledCaches, 0);
						if (Operation == 1)
						{
							TestEqual(TEXT("Every cached LoadField opcode matches its entry's kind"), MismatchedKinds, 0);
						}
					});
				});
			}
		}
	}

	for (int32 Mode = 0; Mode < 7; ++Mode)
	{
		const bool bCreateField = Mode == 2 || Mode == 3;
		const bool bForCall = Mode == 4 || Mode == 5;
		const bool bKeepClassAlive = (Mode & 1) != 0;
		const bool bResetOpcode = Mode == 6;
		const TCHAR* Names[] = {
			TEXT("LoadField cache clears entries whose guard type died"),
			TEXT("LoadField cache survives GC with a live guard type"),
			TEXT("CreateField cache clears entries whose transition types died"),
			TEXT("CreateField cache survives GC with live transition types"),
			TEXT("LoadFieldForCall cache clears entries whose guard type died"),
			TEXT("LoadFieldForCall cache survives GC with a live guard type"),
			TEXT("LoadField base opcode clears entries whose guard type died after a racing reset")};
		It(Names[Mode], [this, bCreateField, bForCall, bKeepClassAlive, bResetOpcode] {
			const EOpcode UncachedOpcode = bCreateField ? EOpcode::CreateField : bForCall ? EOpcode::LoadFieldForCall : EOpcode::LoadField;
			TGlobalHeapPtr<VFunction> Function;
			TGlobalHeapPtr<VClass> ClassRoot;
			TGlobalHeapPtr<VWeakCellMap> Witness;
			int32 CachedOpOffset = 0;
			auto GetCache = [&]() -> const void* {
				FOp* Op = Function->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(CachedOpOffset);
				if (bCreateField)
				{
					return static_cast<const void*>(BitCast<FOpCreateField*>(Op)->Cache);
				}
				return bForCall ? static_cast<const void*>(BitCast<FOpLoadFieldForCall*>(Op)->Cache)
								: static_cast<const void*>(BitCast<FOpLoadField*>(Op)->Cache);
			};
			auto GetOpcode = [&] {
				return Function->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(CachedOpOffset)->Opcode;
			};
			// LoadFieldForCall caches a method, so its class has the field as a method constant.
			auto MakeCacheClass = [&](FRunningContext Context, VUniqueString& Field) -> VClass& {
				if (bForCall)
				{
					FEmptyLocationOpEmitter MethodEmitter(Context, 0, 0);
					MethodEmitter.Return(MethodEmitter.AllocateConstant(VInt(4242)));
					VProcedure& MethodProcedure = MethodEmitter.MakeProcedure(Context);
					return MakeTestClass(Context, {VArchetype::VEntry::Constant(Context, Field, VValue(), MethodProcedure)});
				}
				return MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			};
			// Make an object of the class, with the field created unless CreateField or LoadFieldForCall is under test.
			auto MakeInput = [&](FRunningContext Context, VClass& Class, VUniqueString& Field, int32 Value) -> VValueObject& {
				VValueObject& Object = Class.NewVObject(Context, Class.GetArchetype());
				if (!bCreateField && !bForCall)
				{
					Object.CreateField(Context, Field, nullptr);
					Object.SetField(Context, Field, VInt(Value));
				}
				return Object;
			};
			FRunningContext::Create([&](FRunningContext Context) {
				VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
				VClass& Class = MakeCacheClass(Context, Field);
				ClassRoot.Set(Context, bKeepClassAlive ? &Class : nullptr);
				VValueObject& Object = MakeInput(Context, Class, Field, 1234);
				// The witness tracks the entry's guard type: the field's type for LoadField, the source type for CreateField.
				Witness.Set(Context, &VWeakCellMap::New(Context));
				Witness->Add(Context, Object.GetEmergentType(), Object.GetEmergentType());

				FEmptyLocationOpEmitter Emitter(Context, 2, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				if (bCreateField)
				{
					const auto After = Emitter.AllocateLabel();
					const auto Leniency = Emitter.AllocateRegister();
					CachedOpOffset = Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(0), Field, After);
					Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, After);
					Emitter.UnifyField(Context, Emitter.Argument(0), Field, Emitter.Argument(1));
					Emitter.BindLabel(After);
					Emitter.Move(ResultRegister, Emitter.Argument(0));
				}
				else if (bForCall)
				{
					CachedOpOffset = Emitter.LoadFieldForCall(Context, ResultRegister, Emitter.Argument(0), Field);
				}
				else
				{
					CachedOpOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
				}
				Emitter.Return(ResultRegister);
				Function.Set(Context, &MakeFunction(Context, Emitter));
				TestTrue(TEXT("Populate the cache"), TransactThenInvoke(Context, *Function, VFunction::Args{VValue(Object), VInt(1234)}).IsReturn());
				TestTrue(TEXT("The instruction is specialized"), GetOpcode() != UncachedOpcode && GetCache() != nullptr);
				if (bResetOpcode)
				{
					// Simulate a fill racing census: a base opcode with a non-null cache pointer.
					Function->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(CachedOpOffset)->Opcode = EOpcode::LoadField;
				}
			});

			// The setup stack has left the VM.
			// Only the optional class root retains the entry's types.
			VerseRuntimeTestsCpp::CollectGarbageOutsideVM();

			FRunningContext::Create([&](FRunningContext Context) {
				TestEqual(TEXT("The cache itself does not retain its guard type"), Witness->IsEmpty(), !bKeepClassAlive);
				TestEqual(TEXT("Census retains only a live entry"), GetCache() != nullptr, bKeepClassAlive);
				TestEqual(TEXT("Census resets dead entries to the uncached opcode"), GetOpcode() == UncachedOpcode, !bKeepClassAlive);

				VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
				VClass& Class = bKeepClassAlive ? *ClassRoot : MakeCacheClass(Context, Field);
				VValueObject& Object = MakeInput(Context, Class, Field, 5678);
				const FOpResult Result = TransactThenInvoke(Context, *Function, VFunction::Args{VValue(Object), VInt(5678)});
				if (bForCall)
				{
					const VFunction* Unbound = Result.IsReturn() ? Result.Value.DynamicCast<VFunction>() : nullptr;
					TestTrue(TEXT("The instruction hits or refills with the unbound method"), Unbound && !Unbound->HasSelf());
				}
				else
				{
					const FOpResult FieldValue = Object.LoadField(Context, Field, Object);
					TestTrue(TEXT("The instruction hits or refills with the correct value"),
						Result.IsReturn() && FieldValue.IsReturn() && FieldValue.Value.IsInt32() && FieldValue.Value.AsInt32() == 5678);
				}
				TestTrue(TEXT("The instruction is specialized again"), GetOpcode() != UncachedOpcode && GetCache() != nullptr);
				ClassRoot.Set(Context, nullptr);
			});
		});
	}

	It("Census handles a non-base opcode with a null cache", [this] {
		// A cached opcode with a null pointer. LoadField and LoadFieldForCall only fill from the base opcode, so census resets their opcode,
		// and only the opcode. NewObject and CreateField refill from their IC handlers, so census leaves them.
		struct FCase
		{
			EOpcode Base;
			EOpcode Specialized;
		};
		const FCase Cases[] = {
			{EOpcode::NewObject, EOpcode::NewObjectICClass},
			{EOpcode::LoadField, EOpcode::LoadFieldICOffset},
			{EOpcode::LoadFieldForCall, EOpcode::LoadFieldForCallICFunction},
			{EOpcode::CreateField, EOpcode::CreateFieldICValueObjectField}};
		TGlobalHeapPtr<VFunction> Functions[4];
		int32 Offsets[4] = {};
		auto GetOp = [&](int32 Index) {
			return Functions[Index]->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(Offsets[Index]);
		};
		FRunningContext::Create([&](FRunningContext Context) {
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			VArchetype& Archetype = VArchetype::New(Context, VValue(), {});
			for (int32 Index = 0; Index < 4; ++Index)
			{
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				switch (Index)
				{
					case 0:
						Offsets[Index] = Emitter.NewObject(ResultRegister, Emitter.AllocateConstant(Archetype), Emitter.Argument(0));
						Emitter.Return(ResultRegister);
						break;
					case 1:
						Offsets[Index] = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
						Emitter.Return(ResultRegister);
						break;
					case 2:
						Offsets[Index] = Emitter.LoadFieldForCall(Context, ResultRegister, Emitter.Argument(0), Field);
						Emitter.Return(ResultRegister);
						break;
					default:
					{
						const auto Leniency = Emitter.AllocateRegister();
						const auto After = Emitter.AllocateLabel();
						Offsets[Index] = Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(0), Field, After);
						Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, After);
						Emitter.BindLabel(After);
						Emitter.Return(Emitter.Argument(0));
						break;
					}
				}
				Functions[Index].Set(Context, &MakeFunction(Context, Emitter));
				TestTrue(TEXT("The instruction starts with its base opcode"), GetOp(Index)->Opcode == Cases[Index].Base);
				// The cache is still null.
				GetOp(Index)->Opcode = Cases[Index].Specialized;
			}
		});
		VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
		FRunningContext::Create([&](FRunningContext Context) {
			for (int32 Index = 0; Index < 4; ++Index)
			{
				const bool bOnlyFillsFromBase = Index == 1 || Index == 2;
				TestTrue(*FString::Printf(TEXT("Census resets only the LoadField and LoadFieldForCall opcodes, case %d"), Index),
					GetOp(Index)->Opcode == (bOnlyFillsFromBase ? Cases[Index].Base : Cases[Index].Specialized));
			}
			TestTrue(TEXT("NewObject cache stays null"), BitCast<FOpNewObjectICClass*>(GetOp(0))->CachedEmergentType == nullptr);
			TestTrue(TEXT("LoadField cache stays null"), BitCast<FOpLoadField*>(GetOp(1))->Cache == nullptr);
			TestTrue(TEXT("LoadFieldForCall cache stays null"), BitCast<FOpLoadFieldForCall*>(GetOp(2))->Cache == nullptr);
			TestTrue(TEXT("CreateField cache stays null"), BitCast<FOpCreateField*>(GetOp(3))->Cache == nullptr);

			// NewObject and CreateField treat the null entry as a miss, and LoadField and LoadFieldForCall run their base opcode:
			// each function still returns the right value.
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			VClass& Class = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			VValueObject& Object = Class.NewVObject(Context, Class.GetArchetype());
			Object.CreateField(Context, Field, nullptr);
			Object.SetField(Context, Field, VInt(77));
			const FOpResult NewObjectResult = TransactThenInvoke(Context, *Functions[0], VFunction::Args{VValue(Class)});
			TestTrue(TEXT("NewObject returns an object of the class"), NewObjectResult.IsReturn() && NewObjectResult.Value.IsCellOfType<VValueObject>());
			const FOpResult LoadFieldResult = TransactThenInvoke(Context, *Functions[1], VFunction::Args{VValue(Object)});
			TestTrue(TEXT("LoadField returns the field value"), LoadFieldResult.IsReturn() && LoadFieldResult.Value.IsInt32() && LoadFieldResult.Value.AsInt32() == 77);
			const FOpResult LoadFieldForCallResult = TransactThenInvoke(Context, *Functions[2], VFunction::Args{VValue(Object)});
			TestTrue(TEXT("LoadFieldForCall returns the field value"), LoadFieldForCallResult.IsReturn() && LoadFieldForCallResult.Value.IsInt32() && LoadFieldForCallResult.Value.AsInt32() == 77);
			VValueObject& FreshObject = Class.NewVObject(Context, Class.GetArchetype());
			const FOpResult CreateFieldResult = TransactThenInvoke(Context, *Functions[3], VFunction::Args{VValue(FreshObject)});
			TestTrue(TEXT("CreateField returns its object"), CreateFieldResult.IsReturn());
			TestTrue(TEXT("NewObject refills from its IC handler"),
				GetOp(0)->Opcode == EOpcode::NewObjectICClass && BitCast<FOpNewObjectICClass*>(GetOp(0))->CachedEmergentType != nullptr);
			TestTrue(TEXT("LoadField refills from its base opcode"),
				GetOp(1)->Opcode == EOpcode::LoadFieldICOffset && BitCast<FOpLoadField*>(GetOp(1))->Cache != nullptr);
			TestTrue(TEXT("CreateField refills from its IC handler"),
				GetOp(3)->Opcode == EOpcode::CreateFieldICValueObjectField && BitCast<FOpCreateField*>(GetOp(3))->Cache != nullptr);
		});
	});

	It("LoadField and LoadFieldForCall on the same method keep separate cache entries", [this] {
		FRunningContext::Create([&](FRunningContext Context) {
			VUniqueString& MethodName = VUniqueString::New(Context, "(cache_test:)Method");
			FEmptyLocationOpEmitter MethodEmitter(Context, 0, 0);
			MethodEmitter.Return(MethodEmitter.AllocateConstant(VInt(4242)));
			// The class wraps a procedure entry in an unbound method, which has no self until LoadField binds it.
			VProcedure& MethodProcedure = MethodEmitter.MakeProcedure(Context);
			VClass& Class = MakeTestClass(Context, {VArchetype::VEntry::Constant(Context, MethodName, VValue(), MethodProcedure)});
			VValueObject& Object = Class.NewVObject(Context, Class.GetArchetype());

			auto EmitLoad = [&](bool bForCall, int32& OutOffset) -> VFunction& {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				OutOffset = bForCall ? Emitter.LoadFieldForCall(Context, ResultRegister, Emitter.Argument(0), MethodName)
									 : Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), MethodName);
				Emitter.Return(ResultRegister);
				return MakeFunction(Context, Emitter);
			};
			int32 LoadOffset = 0;
			int32 ForCallOffset = 0;
			VFunction& Load = EmitLoad(false, LoadOffset);
			VFunction& ForCall = EmitLoad(true, ForCallOffset);
			FOpLoadField& LoadOp = *BitCast<FOpLoadField*>(Load.Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(LoadOffset));
			FOpLoadFieldForCall& ForCallOp = *BitCast<FOpLoadFieldForCall*>(ForCall.Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(ForCallOffset));

			int32 WrongResults = 0;
			auto CallBoth = [&] {
				const FOpResult LoadResult = TransactThenInvoke(Context, Load, VFunction::Args{VValue(Object)});
				const VFunction* Bound = LoadResult.IsReturn() ? LoadResult.Value.DynamicCast<VFunction>() : nullptr;
				WrongResults += !Bound || !Bound->HasSelf() || Bound->Procedure.Get() != VValue(MethodProcedure);
				const FOpResult ForCallResult = TransactThenInvoke(Context, ForCall, VFunction::Args{VValue(Object)});
				const VFunction* Unbound = ForCallResult.IsReturn() ? ForCallResult.Value.DynamicCast<VFunction>() : nullptr;
				WrongResults += !Unbound || Unbound->HasSelf() || Unbound->Procedure.Get() != VValue(MethodProcedure);
			};

			CallBoth();
			TestTrue(TEXT("LoadField caches the method as a function to bind"), LoadOp.Opcode == EOpcode::LoadFieldICFunction);
			TestTrue(TEXT("LoadFieldForCall caches the unbound method"), ForCallOp.Opcode == EOpcode::LoadFieldForCallICFunction);
			const VLoadFieldCacheEntry* LoadEntry = LoadOp.Cache;
			const VLoadFieldCacheEntry* ForCallEntry = ForCallOp.Cache;
			TestTrue(TEXT("The instructions use separate entries"), LoadEntry && ForCallEntry && LoadEntry != ForCallEntry);
			TestTrue(TEXT("The entries have the expected kinds"), LoadEntry && ForCallEntry
																	  && LoadEntry->Kind == FLoadFieldCacheCase::EKind::ConstantFunction && ForCallEntry->Kind == FLoadFieldCacheCase::EKind::Method);

			for (int32 Iteration = 0; Iteration < 100; ++Iteration)
			{
				CallBoth();
			}
			TestEqual(TEXT("Calls return a bound function and the unbound method"), WrongResults, 0);
			TestTrue(TEXT("Alternating calls never refill either entry"), LoadOp.Cache == LoadEntry && ForCallOp.Cache == ForCallEntry);
		});
	});

	// Suspension captures copy the instruction's cache slot, but never read it and never refill from it.
	// Fill the cache, suspend the instruction on a placeholder, reset it the way census does, and resume it with another type.
	// Garbage collection cannot run in between: the effect token of a suspended NewObject or CreateField must be resolved before the VM is left,
	// and collection requires that no transaction is in flight. A native call between the suspension and the resume resets the instruction instead.
	for (int32 Case = 0; Case < 3; ++Case)
	{
		const TCHAR* CaseNames[] = {TEXT("NewObjectICClass"), TEXT("LoadFieldICOffset"), TEXT("CreateFieldICValueObjectField")};
		It(FString::Printf(TEXT("A suspended cached instruction resumes through the miss path (%s)"), CaseNames[Case]), [this, Case] {
			const EOpcode UncachedOpcode = Case == 0 ? EOpcode::NewObject : Case == 1 ? EOpcode::LoadField : EOpcode::CreateField;
			const EOpcode CachedOpcode =
				Case == 0 ? EOpcode::NewObjectICClass : Case == 1 ? EOpcode::LoadFieldICOffset : EOpcode::CreateFieldICValueObjectField;
			FRunningContext::Create([&](FRunningContext Context) {
				VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
				VUniqueString& Other = VUniqueString::New(Context, "(cache_test:)Other");
				// The resume class puts the field at another offset than the fill class.
				VClass& FillClass = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
				VClass& ResumeClass =
					MakeTestClass(Context,
						{VArchetype::VEntry::Field(Context, Other, VValue()), VArchetype::VEntry::Field(Context, Field, VValue())});
				VArchetype& EmptyArchetype = VArchetype::New(Context, VValue(), {});
				VFunction& HookFunction =
					VFunction::New(Context, VNativeProcedure::New(Context, 0, RunHookThunk, VUniqueString::New(Context, "RunHook")),
						GlobalFalse());

				// Argument 0 is the operand of the cached instruction, and argument 1 is bound to it after the hook ran.
				// When the operand is concrete, argument 1 is the same value, so the move succeeds.
				FEmptyLocationOpEmitter Emitter(Context, 2, 0);
				const auto ResultRegister = Emitter.AllocateRegister();
				const auto HookResult = Emitter.AllocateRegister();
				const auto HookConstant = Emitter.AllocateConstant(HookFunction);
				auto EmitHookAndBind = [&] {
					Emitter.Call(
						HookResult,
						HookConstant,
						TArray<FValueOperand>{},
						TArray<TWriteBarrier<VUniqueString>>{},
						TArray<FValueOperand>{},
						/*bCalleeYields*/ false);
					Emitter.Unify(Emitter.Argument(0), Emitter.Argument(1));
				};
				int32 CachedOpOffset = 0;
				if (Case == 0)
				{
					CachedOpOffset = Emitter.NewObject(ResultRegister, Emitter.AllocateConstant(EmptyArchetype), Emitter.Argument(0));
					EmitHookAndBind();
					Emitter.Return(ResultRegister);
				}
				else if (Case == 1)
				{
					CachedOpOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
					EmitHookAndBind();
					Emitter.Return(ResultRegister);
				}
				else
				{
					const auto Leniency = Emitter.AllocateRegister();
					const auto After = Emitter.AllocateLabel();
					CachedOpOffset = Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(0), Field, After);
					EmitHookAndBind();
					Emitter.BindLabel(After);
					Emitter.Return(Emitter.Argument(0));
				}
				VFunction& Function = MakeFunction(Context, Emitter);
				FOp* const Op = Function.Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(CachedOpOffset);
				auto GetCache = [&]() -> const void* {
					return Case == 0 ? static_cast<const void*>(BitCast<FOpNewObjectICClass*>(Op)->CachedEmergentType)
									 : Case == 1 ? static_cast<const void*>(BitCast<FOpLoadFieldICOffset*>(Op)->Cache)
												 : static_cast<const void*>(BitCast<FOpCreateFieldICValueObjectField*>(Op)->Cache);
				};

				VValue FillArgument;
				if (Case == 0)
				{
					FillArgument = VValue(FillClass);
				}
				else
				{
					VValueObject& FillObject = FillClass.NewVObject(Context, FillClass.GetArchetype());
					if (Case == 1)
					{
						FillObject.CreateField(Context, Field, nullptr);
						FillObject.SetField(Context, Field, VInt(111));
					}
					FillArgument = VValue(FillObject);
				}
				TestTrue(TEXT("Populate the cache"), TransactThenInvoke(Context, Function, VFunction::Args{FillArgument, FillArgument}).IsReturn());
				TestTrue(TEXT("The instruction is specialized"), Op->Opcode == CachedOpcode && GetCache() != nullptr);

				VValue ResumeArgument;
				if (Case == 0)
				{
					ResumeArgument = VValue(ResumeClass);
				}
				else
				{
					VValueObject& ResumeObject = ResumeClass.NewVObject(Context, ResumeClass.GetArchetype());
					if (Case == 1)
					{
						ResumeObject.CreateField(Context, Field, nullptr);
						ResumeObject.SetField(Context, Field, VInt(222));
					}
					ResumeArgument = VValue(ResumeObject);
				}

				// The cached instruction suspends on the gate, and its captures copy the cache slot.
				// The hook then resets the instruction as census does, and the move binds the gate and resumes it.
				bool bHookSawSpecializedOpcode = false;
				GRunHook = [&] {
					bHookSawSpecializedOpcode = Op->Opcode == CachedOpcode;
					switch (Case)
					{
						case 0:
							BitCast<FOpNewObjectICClass*>(Op)->CachedEmergentType = nullptr;
							break;
						case 1:
							BitCast<FOpLoadFieldICOffset*>(Op)->Cache = nullptr;
							break;
						default:
							BitCast<FOpCreateFieldICValueObjectField*>(Op)->Cache = nullptr;
							break;
					}
					Op->Opcode = UncachedOpcode;
				};
				VPlaceholder& Gate = VPlaceholder::New(Context, 0);
				const FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue::Placeholder(Gate), ResumeArgument});
				GRunHook = nullptr;

				TestTrue(TEXT("The instruction was specialized when it suspended"), bHookSawSpecializedOpcode);
				if (Case == 1)
				{
					TestTrue(TEXT("LoadField reads the field of the resumed object"),
						Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 222);
				}
				else
				{
					VValueObject* Object = Result.IsReturn() ? Result.Value.DynamicCast<VValueObject>() : nullptr;
					TestTrue(TEXT("The resumed instruction produced an object of the resume class"),
						Object && Object->GetEmergentType()->Type.Get() == &ResumeClass);
					if (Case == 2 && Object)
					{
						const int32 FieldIndex = Object->GetEmergentType()->Shape->GetFieldIndex(Field);
						TestTrue(TEXT("CreateField created the field"), FieldIndex >= 0 && Object->GetEmergentType()->IsFieldCreated(FieldIndex));
					}
				}
				TestTrue(TEXT("A resumed instruction does not refill the stream's cache"), Op->Opcode == UncachedOpcode && GetCache() == nullptr);
			});
		});
	}

	// The real-collection variant, for LoadField only: it has no effect token, so the VM can be left while the instruction is suspended.
	// The fill class has no root, so after the collection its type is dead, census has reset the instruction,
	// and the captured copy of the cache slot points at a reclaimed entry that the resume must not read.
	It("A suspended cached instruction resumes through the miss path after a real collection (LoadField)", [this] {
		TGlobalHeapPtr<VFunction> Function;
		TGlobalHeapPtr<VFunction> Bind;
		TGlobalHeapPtr<VPlaceholder> Gate;
		TGlobalHeapPtr<VPlaceholder> ResultPlaceholder;
		TGlobalHeapPtr<VClass> ResumeClass;
		TGlobalHeapPtr<VWeakCellMap> Witness;
		int32 CachedOpOffset = 0;
		auto GetOp = [&] {
			return BitCast<FOpLoadFieldICOffset*>(Function->Procedure.Get().StaticCast<VProcedure>().GetPCForOffset(CachedOpOffset));
		};
		FRunningContext::Create([&](FRunningContext Context) {
			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			VUniqueString& Other = VUniqueString::New(Context, "(cache_test:)Other");
			VClass& FillClass = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue())});
			ResumeClass.Set(Context,
				&MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Other, VValue()), VArchetype::VEntry::Field(Context, Field, VValue())}));

			FEmptyLocationOpEmitter Emitter(Context, 1, 0);
			const auto ResultRegister = Emitter.AllocateRegister();
			CachedOpOffset = Emitter.LoadField(Context, ResultRegister, Emitter.Argument(0), Field);
			Emitter.Return(ResultRegister);
			Function.Set(Context, &MakeFunction(Context, Emitter));

			// Binds the placeholder that the first function is suspended on.
			FEmptyLocationOpEmitter BindEmitter(Context, 2, 0);
			BindEmitter.Unify(BindEmitter.Argument(0), BindEmitter.Argument(1));
			BindEmitter.Return(BindEmitter.AllocateConstant(GlobalFalse()));
			Bind.Set(Context, &MakeFunction(Context, BindEmitter));

			VValueObject& FillObject = FillClass.NewVObject(Context, FillClass.GetArchetype());
			FillObject.CreateField(Context, Field, nullptr);
			FillObject.SetField(Context, Field, VInt(111));
			Witness.Set(Context, &VWeakCellMap::New(Context));
			Witness->Add(Context, FillObject.GetEmergentType(), FillObject.GetEmergentType());
			TestTrue(TEXT("Populate the cache"), TransactThenInvoke(Context, *Function, VFunction::Args{VValue(FillObject)}).IsReturn());
			TestTrue(TEXT("The instruction is specialized"), GetOp()->Opcode == EOpcode::LoadFieldICOffset && GetOp()->Cache != nullptr);

			// The specialized instruction suspends on the gate, and its captures copy the cache slot.
			// Its result is a placeholder, which stays reachable only through the suspension on the gate.
			Gate.Set(Context, &VPlaceholder::New(Context, 0));
			const FOpResult Suspended = TransactThenInvoke(Context, *Function, VFunction::Args{VValue::Placeholder(*Gate)});
			TestTrue(TEXT("The instruction suspends"), Suspended.IsReturn() && Suspended.Value.IsPlaceholder());
			if (Suspended.IsReturn() && Suspended.Value.IsPlaceholder())
			{
				ResultPlaceholder.Set(Context, &Suspended.Value.AsPlaceholder());
			}
		});

		// The setup stack has left the VM: the fill type dies, and census resets the suspended instruction.
		VerseRuntimeTestsCpp::CollectGarbageOutsideVM();

		FRunningContext::Create([&](FRunningContext Context) {
			TestTrue(TEXT("The fill type died"), Witness->IsEmpty());
			TestTrue(TEXT("Census reset the instruction while it was suspended"), GetOp()->Opcode == EOpcode::LoadField && GetOp()->Cache == nullptr);

			VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
			VValueObject& ResumeObject = ResumeClass->NewVObject(Context, ResumeClass->GetArchetype());
			ResumeObject.CreateField(Context, Field, nullptr);
			ResumeObject.SetField(Context, Field, VInt(222));
			TestTrue(TEXT("Binding the gate resumes the instruction"),
				TransactThenInvoke(Context, *Bind, VFunction::Args{VValue::Placeholder(*Gate), VValue(ResumeObject)}).IsReturn());
			const VValue Final = ResultPlaceholder.Get() ? ResultPlaceholder->Follow() : VValue();
			TestTrue(TEXT("LoadField reads the field of the resumed object"), Final.IsInt32() && Final.AsInt32() == 222);
			TestTrue(TEXT("The resumed instruction does not refill the stream's cache"),
				GetOp()->Opcode == EOpcode::LoadField && GetOp()->Cache == nullptr);
		});
	});

	It("A released worker context stops its watchdog", [this] {
		bool bReturned = false;
		FThread Worker(TEXT("VerseWatchdogRelease"), [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				// Enter the VM so that this claim starts a computation watchdog.
				FEmptyLocationOpEmitter Emitter(Context, 0, 0);
				Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
				bReturned = TransactThenInvoke(Context, MakeFunction(Context, Emitter), VFunction::Args{}).IsReturn();
			});
			// Exit without StopComputationWatchdog: releasing the claim must already have joined the watchdog.
			// Joining it from TLS destructors would deadlock on the loader lock.
		});
		Worker.Join();
		TestTrue(TEXT("The worker ran Verse"), bReturned);
	});

	// The next two specs need the computation limit to fire, which takes 3 to 6 s (the watchdog polls every 3 s).
	// If the watchdog does not run, the loop raises a different runtime error after 30 s. The recorder then fails its checkf on
	// destruction, which aborts the process: a regression crashes the test run instead of failing a TestTrue.
	It("A reclaimed worker context still has a working watchdog", [this] {
		FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_ComputationLimitExceeded};
		FContext FirstClaim;
		bool bFirstReturned = false;
		bool bSameContext = false;
		bool bLoopFailed = false;
		FThread Worker(TEXT("VerseWatchdogReclaim"), [&] {
			// The first claim has no override. Releasing it stops its watchdog.
			FRunningContext::Create([&](FRunningContext Context) {
				FirstClaim = Context;
				bFirstReturned = RunTrivialFunction(Context);
			});
			// The same thread gets its context back and must start a new watchdog.
			FRunningContext::Create([&](FRunningContext Context) {
				bSameContext = FirstClaim == Context;
				bLoopFailed = RunHangingLoop(Context);
			});
		});
		Worker.Join();
		TestTrue(TEXT("The first claim ran Verse"), bFirstReturned);
		TestTrue(TEXT("The thread reclaimed its context"), bSameContext);
		TestTrue(TEXT("The loop ended with a runtime error"), bLoopFailed);
	});

	It("A pooled worker context still has a working watchdog", [this] {
		FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_ComputationLimitExceeded};
		FContext FirstClaim;
		bool bFirstReturned = false;
		bool bSameContext = false;
		bool bLoopFailed = false;
		// The thread exits, so its context stops its watchdog again and goes to the pool of free contexts.
		FThread First(TEXT("VerseWatchdogPoolFirst"), [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FirstClaim = Context;
				bFirstReturned = RunTrivialFunction(Context);
			});
		});
		First.Join();
		// Another thread pops that context from the pool.
		FThread Second(TEXT("VerseWatchdogPoolSecond"), [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				bSameContext = FirstClaim == Context;
				bLoopFailed = RunHangingLoop(Context);
			});
		});
		Second.Join();
		TestTrue(TEXT("The first thread ran Verse"), bFirstReturned);
		TestTrue(TEXT("The second thread got the pooled context"), bSameContext);
		TestTrue(TEXT("The loop ended with a runtime error"), bLoopFailed);
	});

	for (const int32 WorkerCount : {1, NumCacheWorkers})
	{
		const FString Prefix = WorkerCount == 1 ? TEXT("Serial control: ") : TEXT("Concurrent: ");
		It(Prefix + TEXT("Shared cold melt transition publishes one type"), [this, WorkerCount] {
			FRunningContext::Create([&](FRunningContext Context) {
				constexpr int32 NumRounds = 32;
				VClass& Class = MakeTestClass(Context, {});
				// A constant is not an indexed field, so every type of this shape needs a new type to melt to.
				VShape::FieldsMap Fields;
				Fields.Add({Context, VUniqueString::New(Context, "(cache_test:)Constant")}, VShape::VEntry::Constant(Context, VInt(1)));
				VShape* Shape = VShape::New(Context, MoveTemp(Fields));
				TestTrue(TEXT("The shape needs melting"), Shape->NumIndexedFields != Shape->GetNumFields());
				TArray<VEmergentType*> Types;
				for (int32 Round = 0; Round < NumRounds; ++Round)
				{
					Types.Add(VEmergentType::New(Context, Shape, &Class, &VValueObject::StaticCppClassInfo));
				}
				TArray<VEmergentType*> FirstTransitions;
				FirstTransitions.SetNumZeroed(NumRounds * WorkerCount);
				FWorkerBarrier RoundBarrier(WorkerCount);
				std::atomic<int32> Mismatches = 0;
				RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32 Index) {
					for (int32 Round = 0; Round < NumRounds; ++Round)
					{
						RoundBarrier.ArriveAndWait(Worker);
						VEmergentType& Type = *Types[Round];
						VEmergentType* Transition = &Type.GetOrCreateMeltTransition(Worker);
						FirstTransitions[Round * WorkerCount + Index] = Transition;
						Mismatches += Transition == &Type || Transition->Type.Get() != &Class || Transition->Shape->NumIndexedFields != Transition->Shape->GetNumFields();
						for (int32 Hit = 0; Hit < 8; ++Hit)
						{
							Mismatches += &Type.GetOrCreateMeltTransition(Worker) != Transition;
						}
					}
				});
				int32 DifferentTypes = 0;
				int32 NotItself = 0;
				for (int32 Round = 0; Round < NumRounds; ++Round)
				{
					VEmergentType& Published = Types[Round]->GetOrCreateMeltTransition(Context);
					NotItself += &Published.GetOrCreateMeltTransition(Context) != &Published;
					for (int32 Index = 0; Index < WorkerCount; ++Index)
					{
						DifferentTypes += FirstTransitions[Round * WorkerCount + Index] != &Published;
					}
				}
				TestEqual(TEXT("Cold contenders receive the same transition"), DifferentTypes, 0);
				TestEqual(TEXT("The melt transition of a transition is itself"), NotItself, 0);
				TestEqual(TEXT("Hot lookups preserve identity and the melted layout"), Mismatches.load(), 0);
			});
		});
	}

	for (const int32 WorkerCount : {1, NumCacheWorkers})
	{
		const FString Prefix = WorkerCount == 1 ? TEXT("Serial control: ") : TEXT("Concurrent: ");
		It(Prefix + TEXT("strong cell registry keeps every reference count"), [this, WorkerCount] {
			FRunningContext::Create([&](FRunningContext Context) {
				constexpr int32 BatchSize = 256;
				constexpr int32 NumRounds = 40;
				constexpr int32 NumPairsPerRound = 256;
				FStrongCellRegistry& Registry = GetTestStrongCellRegistry();
				VCell* Shared = &VMutableArray::New(Context, 0, 0, EArrayType::VValue);
				// The base reference keeps the shared entry alive, so the workers' pairs never reach zero on it.
				TestEqual(TEXT("The base reference is the first"), Registry.Add(Context, Shared), 1u);
				std::atomic<int32> WrongShared = 0;
				std::atomic<int32> WrongFresh = 0;
				RunWorkers(Context, WorkerCount, [&](FRunningContext Worker, int32) {
					for (int32 Round = 0; Round < NumRounds; ++Round)
					{
						// New cells every round: the array is malloc memory the GC does not scan, so cells must not wait in it across rounds.
						// The registry keeps them alive while they are added, and a cell is never added again after reaching zero.
						TArray<VCell*> Batch;
						for (int32 Index = 0; Index < BatchSize; ++Index)
						{
							Batch.Add(&VMutableArray::New(Worker, 0, 0, EArrayType::VValue));
						}
						// Holding a whole batch at once makes the map grow and rehash while the other workers use it.
						for (VCell* Cell : Batch)
						{
							WrongFresh += Registry.Add(Worker, Cell) != 1;
						}
						for (int32 Pair = 0; Pair < NumPairsPerRound; ++Pair)
						{
							WrongShared += Registry.Add(Worker, Shared) < 2;
							WrongShared += Registry.Remove(Shared) < 1;
						}
						for (VCell* Cell : Batch)
						{
							WrongFresh += Registry.Remove(Cell) != 0;
						}
					}
				});
				TestEqual(TEXT("Adds and removes on the shared cell never lose the base reference"), WrongShared.load(), 0);
				TestEqual(TEXT("Fresh cells start at one and end at zero"), WrongFresh.load(), 0);
				TestEqual(TEXT("Releasing the base reference reaches zero"), Registry.Remove(Shared), 0u);
			});
		});
	}

	It("Melt transition of an already melted type is itself", [this] {
		FRunningContext::Create([&](FRunningContext Context) {
			VClass& Class = MakeTestClass(Context, {});
			VShape::FieldsMap Fields;
			Fields.Add({Context, VUniqueString::New(Context, "(cache_test:)Offset")}, VShape::VEntry::Offset());
			VShape* Shape = VShape::New(Context, MoveTemp(Fields));
			TestTrue(TEXT("The shape is melted"), Shape->NumIndexedFields == Shape->GetNumFields());
			VEmergentType& Type = *VEmergentType::New(Context, Shape, &Class, &VValueObject::StaticCppClassInfo);
			TestTrue(TEXT("A melted type melts to itself"), &Type.GetOrCreateMeltTransition(Context) == &Type);
			TestTrue(TEXT("The answer is stable"), &Type.GetOrCreateMeltTransition(Context) == &Type);
		});
	});

	It("Cell-lock slow paths complete under concurrent GC", [this] {
		constexpr int32 NumWorkers = 4;
		constexpr int32 NumIterations = 3000;
		UVerseStruct* NativeStruct = nullptr;
		FRunningContext::Create([&](FRunningContext Context) {
			VShape::FieldsMap Fields;
			Fields.Add({Context, VUniqueString::New(Context, "(cache_test:)Value")}, VShape::VEntry::Offset());
			VShape* Shape = VShape::New(Context, MoveTemp(Fields));
			NativeStruct = NewObject<UVerseStruct>(GetTransientPackage(), NAME_None, RF_Transient);
			NativeStruct->Shape.Set(Context, *Shape);
			NativeStruct->AddToRoot();
		});
		std::atomic<int32> Done = 0;
		std::atomic<int32> Mismatches = 0;
		UE::FManualResetEvent WorkersMayExit;
		TArray<TUniquePtr<FThread>> Workers;
		for (int32 Index = 0; Index < NumWorkers; ++Index)
		{
			Workers.Add(MakeUnique<FThread>(TEXT("VerseSlowPathGCTest"), [&] {
				FRunningContext::Create([&](FRunningContext Worker) {
					for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
					{
						VClass& StructClass = MakeTestClass(Worker, {}, NativeStruct);
						VEmergentType& StructType = StructClass.GetOrCreateEmergentTypeForNativeStruct(Worker);
						Mismatches += &StructClass.GetOrCreateEmergentTypeForNativeStruct(Worker) != &StructType || StructType.Type.Get() != &StructClass;

						VShape::FieldsMap Fields;
						Fields.Add({Worker, VUniqueString::New(Worker, "(cache_test:)Constant")}, VShape::VEntry::Constant(Worker, VInt(1)));
						VShape* Shape = VShape::New(Worker, MoveTemp(Fields));
						VClass& Class = MakeTestClass(Worker, {});
						VEmergentType& WrapperType = Class.GetOrCreateEmergentTypeForNativeConstructorWrapper(Worker, Shape);
						Mismatches += &Class.GetOrCreateEmergentTypeForNativeConstructorWrapper(Worker, Shape) != &WrapperType;

						VEmergentType& Type = *VEmergentType::New(Worker, Shape, &Class, &VValueObject::StaticCppClassInfo);
						VEmergentType& Melted = Type.GetOrCreateMeltTransition(Worker);
						Mismatches += &Type.GetOrCreateMeltTransition(Worker) != &Melted || &Melted.GetOrCreateMeltTransition(Worker) != &Melted;
					}
				});
				++Done;
				WorkersMayExit.Wait();
			}));
		}
		// Collect from the game thread while the workers run the cold paths. Fail rather than hang if a worker stops making progress.
		const double Deadline = FPlatformTime::Seconds() + 120.0;
		int32 NumCollections = 0;
		while (Done.load() < NumWorkers)
		{
			checkf(FPlatformTime::Seconds() < Deadline, TEXT("Timed out waiting for slow-path workers under GC"));
			VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
			++NumCollections;
		}
		// A thread that dies mid-GC pools its context with its mark stack undrained.
		// No handshake visits a pooled context, so those entries reach a later cycle that may visit swept cells.
		// Until FreeContextDueToThreadDeath drains the stack, keep the workers alive without heap access.
		// The collection below then drains their mark stacks through a termination handshake.
		VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
		WorkersMayExit.Notify();
		for (const auto& Worker : Workers)
		{
			Worker->Join();
		}
		NativeStruct->RemoveFromRoot();
		TestTrue(TEXT("At least one collection ran"), NumCollections > 0);
		TestEqual(TEXT("Slow paths preserve identity under GC"), Mismatches.load(), 0);
	});

	It("MutableArray append races GC marking", [this] {
		// The worker pauses after a fixed number of appends until the first collection starts, then stops a fixed number of
		// appends later. It cannot finish before a collection starts, and the total stays small even when a collection is slow (TSan).
		constexpr int32 NumAppendsBeforeFirstCollection = 1000;
		constexpr int32 NumAppendsAfterFirstCollectionStarts = 10000;
		constexpr double TimeoutSeconds = 120.0;
		// Element Index is a heap int outside the int32 range, so every element is a fresh cell the GC must keep alive.
		constexpr int64 ElementBase = int64(1) << 40;
		TGlobalHeapPtr<VMutableArray> Array;
		FRunningContext::Create([&](FRunningContext Context) {
			Array.Set(Context, &VMutableArray::New(Context, 0, 4, EArrayType::VValue));
		});
		std::atomic<bool> bStop = false;
		std::atomic<bool> bDone = false;
		std::atomic<int32> NumAppended = 0;
		std::atomic<int32> NumAppendedAtFirstCollection = -1;
		UE::FManualResetEvent WorkerMayExit;
		FThread Worker(TEXT("VerseArrayAppendTest"), [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				int32 Index = 0;
				auto AppendUntil = [&](int32 End) {
					for (; !bStop.load() && Index < End; ++Index)
					{
						Array->AddValue(Context, VInt(Context, ElementBase + Index));
						NumAppended.store(Index + 1);
					}
				};
				AppendUntil(NumAppendsBeforeFirstCollection);
				// Wait without heap access, so the collection's handshakes do not wait for this thread.
				// The game thread sets bStop at its deadline, so this wait is bounded.
				Context.RelinquishAccess([&](FIOContext) {
					VerseRuntimeTestsCpp::SpinUntil(
						[&] { return bStop.load() || NumAppendedAtFirstCollection.load() >= 0; },
						TEXT("the first collection to start"),
						2 * TimeoutSeconds);
				});
				// Keep appending, and growing the buffer, while the first collection runs.
				AppendUntil(Index + NumAppendsAfterFirstCollectionStarts);
			});
			bDone = true;
			WorkerMayExit.Wait();
		});

		// All waits are bounded, and the worker is always stopped and joined below, so a timeout fails the test instead of hanging.
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		bool bTimedOut = false;
		auto CheckDeadline = [&] {
			bTimedOut = bTimedOut || FPlatformTime::Seconds() > Deadline;
			return bTimedOut;
		};

		// Start collecting only once the worker is appending, so the collections overlap the appends.
		while (!bDone.load() && NumAppended.load() < NumAppendsBeforeFirstCollection && !CheckDeadline())
		{
			FPlatformProcess::SleepNoStats(0.0f);
		}

		int32 NumCollections = 0;
		bool bAppendedDuringCollection = false;
		while (!bDone.load() && !bAppendedDuringCollection && !CheckDeadline())
		{
			const int32 NumAppendedAtStart = NumAppended.load();
			if (NumCollections == 0)
			{
				NumAppendedAtFirstCollection.store(NumAppendedAtStart);
			}
			VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
			bAppendedDuringCollection |= NumAppended.load() > NumAppendedAtStart;
			++NumCollections;
		}
		bStop = true;
		VerseRuntimeTestsCpp::SpinUntil([&] { return bDone.load(); }, TEXT("the worker to stop appending"));

		TestFalse(TEXT("The worker made progress before the deadline"), bTimedOut);
		TestTrue(TEXT("Collections ran"), NumCollections > 0);
		TestTrue(TEXT("Appends were in flight during at least one collection"), bAppendedDuringCollection);

		const int32 NumExpected = NumAppended.load();
		auto VerifyElements = [&](const TCHAR* Phase) {
			FRunningContext::Create([&](FRunningContext) {
				TestEqual(*FString::Printf(TEXT("Every append is present %s"), Phase), Array->Num(), static_cast<uint32>(NumExpected));
				int32 NumWrong = 0;
				for (int32 Index = 0; Index < NumExpected && Index < static_cast<int32>(Array->Num()); ++Index)
				{
					VValue Element = Array->GetValue(Index);
					NumWrong += !Element.IsInt() || !VInt(Element).IsInt64() || VInt(Element).AsInt64() != ElementBase + Index;
				}
				TestEqual(*FString::Printf(TEXT("Elements are intact %s"), Phase), NumWrong, 0);
			});
		};
		VerifyElements(TEXT("after the appends"));
		// Keep the worker alive until the final collection drains its mark stack (see the Cell-lock test).
		VerseRuntimeTestsCpp::CollectGarbageOutsideVM();
		WorkerMayExit.Notify();
		Worker.Join();
		VerifyElements(TEXT("after a final collection"));
	});
}
#endif // WITH_VERSE_VM
