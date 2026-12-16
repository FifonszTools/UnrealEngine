// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "HAL/LowLevelMemTracker.h"
#include "TestHelpers.h"
#include "VerseContentScope.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMEqualInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMMarkStackVisitorInline.h"
#include "VerseVM/Inline/VVMMutableArrayInline.h"
#include "VerseVM/Inline/VVMObjectInline.h"
#include "VerseVM/Inline/VVMRefInline.h"
#include "VerseVM/Inline/VVMScopeInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/Inline/VVMValueObjectInline.h"
#include "VerseVM/VVMAbstractVisitor.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBitMap.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMCollectionCycleRequest.h"
#include "VerseVM/VVMCppClassInfo.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMFloatType.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalHeapCensusRoot.h"
#include "VerseVM/VVMGlobalHeapRoot.h"
#include "VerseVM/VVMHardHandshakeContext.h"
#include "VerseVM/VVMHeap.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMIntType.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMMarkStackVisitor.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMRational.h"
#include "VerseVM/VVMRef.h"
#include "VerseVM/VVMTask.h"
#include "VerseVM/VVMTaskGroup.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "VerseVM/VVMWeakBarrier.h"
#include "VerseVM/VVMWeakCellMap.h"
#include "VerseVM/VVMWriteBarrier.h"
#include "uLang/Common/Common.h"
#include <algorithm>
#include <atomic>

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

BEGIN_DEFINE_SPEC(FVerseVMBasicTestFixture,
	"VerseVMBasic",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMBasicTestFixture)

struct AUTORTFM_DISABLE FVerseVMTestGlobals : Verse::FGlobalHeapRoot
	, Verse::FGlobalHeapCensusRoot
{
	FVerseVMTestGlobals() = default;
	virtual ~FVerseVMTestGlobals() = default;

	void AddStrong(Verse::FAccessContext Context, Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		Context.RunWriteBarrierNonNull(Cell);
		UE::TUniqueLock Lock(Mutex);
		StrongRefs.Add(Cell);
	}

	void RemoveStrong(Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		UE::TUniqueLock Lock(Mutex);
		StrongRefs.Remove(Cell);
	}

	bool ContainsStrong(Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		UE::TUniqueLock Lock(Mutex);
		return StrongRefs.Contains(Cell);
	}

	void AddWeak(Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		UE::TUniqueLock Lock(Mutex);
		WeakRefs.Add(Cell);
	}

	void RemoveWeak(Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		UE::TUniqueLock Lock(Mutex);
		WeakRefs.Remove(Cell);
	}

	bool ContainsWeak(Verse::FAccessContext Context, Verse::VCell* Cell)
	{
		V_DIE_UNLESS(Cell);
		UE::TUniqueLock Lock(Mutex);
		return WeakRefs.Contains(Cell) && Context.RunWeakReadBarrier(Cell);
	}

	void Visit(Verse::FMarkStackVisitor& Visitor) override { VisitImpl(Visitor); }
	void Visit(Verse::FAbstractVisitor& Visitor) override { VisitImpl(Visitor); }

	template <typename TVisitor>
	void VisitImpl(TVisitor& Visitor)
	{
		UE::TUniqueLock Lock(Mutex);
		Visitor.Visit(StrongRefs, TEXT("StrongRefs"));
	}

	void ConductCensus() override
	{
		UE::TUniqueLock Lock(Mutex);
		for (auto It = WeakRefs.CreateIterator(); It; ++It)
		{
			V_DIE_UNLESS(*It);
			if (!Verse::FHeap::IsMarked(*It))
			{
				It.RemoveCurrent();
			}
		}
	}

	void ResetAtEndOfGCTestBeforeGC()
	{
		UE::TUniqueLock Lock(Mutex);
		StrongRefs.Empty();
	}

	void ResetAtEndOfGCTestAfterGC()
	{
		check(StrongRefs.IsEmpty());
		check(WeakRefs.IsEmpty());
	}

private:
	UE::FMutex Mutex;
	TSet<Verse::VCell*> StrongRefs;
	TSet<Verse::VCell*> WeakRefs;
};

Verse::TLazyInitialized<FVerseVMTestGlobals> GVerseVMTestGlobals;

struct AUTORTFM_DISABLE FVerseVMTestFixedGlobals : Verse::FGlobalHeapRoot
	, Verse::FGlobalHeapCensusRoot
{
	FVerseVMTestFixedGlobals() = default;
	virtual ~FVerseVMTestFixedGlobals() = default;

	void Visit(Verse::FMarkStackVisitor& Visitor) override { VisitImpl(Visitor); }
	void Visit(Verse::FAbstractVisitor& Visitor) override { VisitImpl(Visitor); }

	template <typename TVisitor>
	void VisitImpl(TVisitor& Visitor)
	{
		Visitor.Visit(StrongCell, TEXT("StrongCell"));
		Visitor.Visit(StrongValue, TEXT("StrongValue"));
	}

	void ConductCensus() override
	{
		WeakCell.ClearWeakDuringCensus();
		WeakValue.ClearWeakDuringCensus();
	}

	void ResetAtEndOfGCTestBeforeGC()
	{
		StrongCell.Reset();
		StrongValue.Reset();
	}

	void ResetAtEndOfGCTestAfterGC(Verse::FAccessContext Context)
	{
		check(!WeakCell.Get(Context));
		check(!WeakValue.Get(Context));
	}

	Verse::TWriteBarrier<Verse::VCell> StrongCell;
	Verse::TWeakBarrier<Verse::VCell> WeakCell;
	Verse::TWriteBarrier<Verse::VValue> StrongValue;
	Verse::TWeakBarrier<Verse::VValue> WeakValue;
};

Verse::TLazyInitialized<FVerseVMTestFixedGlobals> GVerseVMTestFixedGlobals;

struct AUTORTFM_DISABLE VVerseVMTestCellWithDestructor : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(NO_API, Verse::VCell);

	static UE::FMutex DestructedCellSetMutex;
	static TSet<VVerseVMTestCellWithDestructor*> DestructedCellSet;

	static VVerseVMTestCellWithDestructor& New(Verse::FAllocationContext Context)
	{
		return *new (Context.Allocate(Verse::FHeap::DestructorSpace, sizeof(VVerseVMTestCellWithDestructor))) VVerseVMTestCellWithDestructor(Context);
	}

	static void ResetAtEndOfGCTestAfterGC()
	{
		UE::TUniqueLock Lock(DestructedCellSetMutex);
		DestructedCellSet.Empty();
	}

private:
	VVerseVMTestCellWithDestructor(Verse::FAllocationContext Context)
		: Verse::VCell(Context, Verse::VEmergentTypeCreator::GetOrCreate(Context, Verse::VTrivialType::Singleton.Get(), &StaticCppClassInfo))
	{
	}

	~VVerseVMTestCellWithDestructor()
	{
		UE::TUniqueLock Lock(DestructedCellSetMutex);
		check(!DestructedCellSet.Contains(this));
		DestructedCellSet.Add(this);
	}
};

DEFINE_DERIVED_VCPPCLASSINFO(VVerseVMTestCellWithDestructor);
DEFINE_TRIVIAL_VISIT_REFERENCES(VVerseVMTestCellWithDestructor);
UE::FMutex VVerseVMTestCellWithDestructor::DestructedCellSetMutex;
TSet<VVerseVMTestCellWithDestructor*> VVerseVMTestCellWithDestructor::DestructedCellSet;

struct AUTORTFM_DISABLE VVerseVMTestCellWithCensus : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(NO_API, Verse::VCell);

	static UE::FMutex CensusedCellSetMutex;
	static TSet<VVerseVMTestCellWithCensus*> CensusedCellSet;

	static VVerseVMTestCellWithCensus& New(Verse::FAllocationContext Context)
	{
		return *new (Context.Allocate(Verse::FHeap::CensusSpace, sizeof(VVerseVMTestCellWithCensus))) VVerseVMTestCellWithCensus(Context);
	}

	void ConductCensusImpl()
	{
		UE::TUniqueLock Lock(CensusedCellSetMutex);
		CensusedCellSet.Add(this);
	}

	static void ResetAtEndOfGCTestAfterGC()
	{
		UE::TUniqueLock Lock(CensusedCellSetMutex);
		CensusedCellSet.Empty();
	}

private:
	VVerseVMTestCellWithCensus(Verse::FAllocationContext Context)
		: Verse::VCell(Context, Verse::VEmergentTypeCreator::GetOrCreate(Context, Verse::VTrivialType::Singleton.Get(), &StaticCppClassInfo))
	{
	}
};

DEFINE_DERIVED_VCPPCLASSINFO(VVerseVMTestCellWithCensus);
DEFINE_TRIVIAL_VISIT_REFERENCES(VVerseVMTestCellWithCensus);
UE::FMutex VVerseVMTestCellWithCensus::CensusedCellSetMutex;
TSet<VVerseVMTestCellWithCensus*> VVerseVMTestCellWithCensus::CensusedCellSet;

// If it wasn't for the fact that census is such a general concept, we'd probably have a class like this in the VM
// itself. It's just that anywhere we'd want to have a pointer to something like this, we'd really want to make the
// class that has the pointer into a census object.
struct AUTORTFM_DISABLE VVerseVMTestWeakHandle : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(NO_API, Verse::VCell);

	static VVerseVMTestWeakHandle& New(Verse::FAllocationContext Context, Verse::VValue Value)
	{
		return *new (Context.Allocate(Verse::FHeap::CensusSpace, sizeof(VVerseVMTestWeakHandle))) VVerseVMTestWeakHandle(Context, Value);
	}

	void ConductCensusImpl()
	{
		Value.ClearWeakDuringCensus();
	}

	Verse::TWeakBarrier<Verse::VValue> Value;

private:
	VVerseVMTestWeakHandle(Verse::FAllocationContext Context, Verse::VValue Value)
		: Verse::VCell(Context, Verse::VEmergentTypeCreator::GetOrCreate(Context, Verse::VTrivialType::Singleton.Get(), &StaticCppClassInfo))
		, Value(Value)
	{
	}
};

DEFINE_DERIVED_VCPPCLASSINFO(VVerseVMTestWeakHandle);
DEFINE_TRIVIAL_VISIT_REFERENCES(VVerseVMTestWeakHandle);

struct AUTORTFM_DISABLE VVerseVMTestCellWithDestructorAndCensus : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(NO_API, Verse::VCell);

	static UE::FMutex DestructedAndCensusedCellSetMutex;
	static TSet<VVerseVMTestCellWithDestructorAndCensus*> DestructedCellSet;
	static TSet<VVerseVMTestCellWithDestructorAndCensus*> CensusedCellSet;

	static VVerseVMTestCellWithDestructorAndCensus& New(Verse::FAllocationContext Context)
	{
		return *new (Context.Allocate(Verse::FHeap::DestructorAndCensusSpace, sizeof(VVerseVMTestCellWithDestructorAndCensus))) VVerseVMTestCellWithDestructorAndCensus(Context);
	}

	void ConductCensusImpl()
	{
		UE::TUniqueLock Lock(DestructedAndCensusedCellSetMutex);
		CensusedCellSet.Add(this);
	}

	static void ResetAtEndOfGCTestAfterGC()
	{
		UE::TUniqueLock Lock(DestructedAndCensusedCellSetMutex);
		DestructedCellSet.Empty();
		CensusedCellSet.Empty();
	}

private:
	VVerseVMTestCellWithDestructorAndCensus(Verse::FAllocationContext Context)
		: Verse::VCell(Context, Verse::VEmergentTypeCreator::GetOrCreate(Context, Verse::VTrivialType::Singleton.Get(), &StaticCppClassInfo))
	{
	}

	~VVerseVMTestCellWithDestructorAndCensus()
	{
		UE::TUniqueLock Lock(DestructedAndCensusedCellSetMutex);
		check(!DestructedCellSet.Contains(this));
		DestructedCellSet.Add(this);
	}
};

DEFINE_DERIVED_VCPPCLASSINFO(VVerseVMTestCellWithDestructorAndCensus);
DEFINE_TRIVIAL_VISIT_REFERENCES(VVerseVMTestCellWithDestructorAndCensus);
UE::FMutex VVerseVMTestCellWithDestructorAndCensus::DestructedAndCensusedCellSetMutex;
TSet<VVerseVMTestCellWithDestructorAndCensus*> VVerseVMTestCellWithDestructorAndCensus::DestructedCellSet;
TSet<VVerseVMTestCellWithDestructorAndCensus*> VVerseVMTestCellWithDestructorAndCensus::CensusedCellSet;

AUTORTFM_DISABLE void ResetVerseVMTestGlobalsAtEndOfGCTest()
{
	Verse::FRunningContext::Create([](Verse::FRunningContext Context) {
		// NOTE: This doubles as a test of weak references being cleared. Oh well.
		GVerseVMTestGlobals->ResetAtEndOfGCTestBeforeGC();
		GVerseVMTestFixedGlobals->ResetAtEndOfGCTestBeforeGC();
	});
	Verse::FIOContext::Create([](Verse::FIOContext Context) {
		Verse::FHeap::RequestFreshCollectionCycle().Wait(Context);
	});
	Verse::FRunningContext::Create([](Verse::FRunningContext Context) {
		GVerseVMTestGlobals->ResetAtEndOfGCTestAfterGC();
		GVerseVMTestFixedGlobals->ResetAtEndOfGCTestAfterGC(Context);
		VVerseVMTestCellWithDestructor::ResetAtEndOfGCTestAfterGC();
		VVerseVMTestCellWithCensus::ResetAtEndOfGCTestAfterGC();
		VVerseVMTestCellWithDestructorAndCensus::ResetAtEndOfGCTestAfterGC();
	});
}

struct AUTORTFM_DISABLE WTObject
{
	WTObject();
	virtual ~WTObject();

	virtual void MarkReferencedObjects();
};

static UE::FMutex WTMutex;
static Verse::FMarkStack WTVMarkStack;
static Verse::FMarkStackVisitor WTVMarkStackVisitor(WTVMarkStack);
static TSet<WTObject*> WTMarked;
static TArray<WTObject*> WTMarkStack;
static TSet<WTObject*> WTAll;

static void WTMark(WTObject* Object)
{
	check(Object);
	UE::TUniqueLock Lock(WTMutex);
	if (!WTMarked.Contains(Object))
	{
		WTMarked.Add(Object);
		WTMarkStack.Push(Object);
	}
}

AUTORTFM_DISABLE static bool WTCanTerminate()
{
	UE::TUniqueLock Lock(WTMutex);
	return WTMarkStack.IsEmpty() && WTVMarkStack.IsEmpty();
}

static WTObject* WTPop()
{
	UE::TUniqueLock Lock(WTMutex);
	if (WTMarkStack.IsEmpty())
	{
		return nullptr;
	}
	else
	{
		return WTMarkStack.Pop();
	}
}

AUTORTFM_DISABLE static void WTDonateToVerse()
{
	UE::TUniqueLock Lock(WTMutex);
	Verse::FHeap::AddExternalMarkStack(MoveTemp(WTVMarkStack));
}

WTObject::WTObject()
{
	UE::TUniqueLock Lock(WTMutex);
	WTAll.Add(this);
}

WTObject::~WTObject()
{
}

void WTObject::MarkReferencedObjects()
{
}

struct AUTORTFM_DISABLE WTArray : WTObject
{
	void MarkReferencedObjects() override
	{
		for (WTObject* Thing : Stuff)
		{
			WTMark(Thing);
		}
	}

	TArray<WTObject*> Stuff;
};

struct AUTORTFM_DISABLE WTVBox : WTObject
{
	WTVBox(Verse::VValue Value)
		: Value(Verse::FAccessContextPromise(), Value)
	{
	}

	void MarkReferencedObjects() override
	{
		UE::TUniqueLock Lock(WTMutex);
		WTVMarkStackVisitor.Visit(Value, TEXT("Value"));
	};

	Verse::TWriteBarrier<Verse::VValue> Value;
};

struct AUTORTFM_DISABLE VVerseVMTestWBox : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(NO_API, Verse::VCell);
	static Verse::TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	WTObject* Thing;

	static VVerseVMTestWBox& New(Verse::FAllocationContext Context, WTObject* Thing)
	{
		check(Thing);
		return *new (Context.AllocateFastCell(sizeof(VVerseVMTestWBox))) VVerseVMTestWBox(Context, Thing);
	}

private:
	VVerseVMTestWBox(Verse::FAllocationContext Context, WTObject* Thing)
		: Verse::VCell(Context, &GlobalTrivialEmergentType.Get(Context))
		, Thing(Thing)
	{
		check(Thing);
	}
};

template <typename TVisitor>
void VVerseVMTestWBox::VisitReferencesImpl(TVisitor& Visitor)
{
}

template <>
void VVerseVMTestWBox::VisitReferencesImpl<Verse::FMarkStackVisitor>(Verse::FMarkStackVisitor& Visitor)
{
	WTMark(Thing);
}

DEFINE_DERIVED_VCPPCLASSINFO(VVerseVMTestWBox);
Verse::TGlobalTrivialEmergentTypePtr<&VVerseVMTestWBox::StaticCppClassInfo> VVerseVMTestWBox::GlobalTrivialEmergentType;

namespace ErrorUnwindTest
{
using namespace Verse;

// The thunk is a plain function pointer, so its state is file-static. Every It resets it.
int32 NumConcreteCalls = 0;
bool bDoRetry = true;

AUTORTFM_DISABLE void Reset()
{
	NumConcreteCalls = 0;
	bDoRetry = true;
}

// Blocks on a placeholder argument, then retries the transaction the first time it runs with a concrete one.
// NumConcreteCalls counts the runs with a concrete argument.
// The NumConcreteCalls == 2 assertions rely on the default retry mode: under RetryNestedToo the thunk does not retry.
AUTORTFM_DISABLE FNativeCallResult RetryOnceBlockThunk(FRunningContext Context, VValue Self, VNativeProcedure::Args Arguments)
{
	V_REQUIRE_CONCRETE(Arguments[0]);
	++NumConcreteCalls;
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

AUTORTFM_DISABLE VFunction& NewRetryOnceBlockFunction(FRunningContext Context)
{
	VNativeProcedure& Procedure = VNativeProcedure::New(Context, 1, RetryOnceBlockThunk, VUniqueString::New(Context, "RetryOnceBlock"));
	return VFunction::New(Context, Procedure, GlobalFalse());
}
} // namespace ErrorUnwindTest

namespace RefAwaiterTest
{
using namespace Verse;

// Runs a cell's VisitReferencesImpl without a GC cycle or recursing into what it visits, and records the tasks it
// visits, which for VRefRareData are the awaiters the visit kept.
struct AUTORTFM_DISABLE FNonRecursiveVisitor final : public FAbstractVisitor
{
	TArray<VCell*> VisitedTasks;

	virtual void VisitNonNull(VCell* InCell, const TCHAR* ElementName) override
	{
		if (InCell->IsA<VTask>())
		{
			VisitedTasks.Add(InCell);
		}
	}
	virtual void VisitNonNull(UObject* InObject, const TCHAR* ElementName) override {}
	virtual void VisitAuxNonNull(void* InAux, const TCHAR* ElementName) override {}
	virtual bool IsMarked(VCell* InCell, const TCHAR* ElementName) override { return true; }
	virtual void ReportNativeBytes(size_t Bytes) override {}
	virtual void MarkNativeStructAsReachable(VNativeStruct* NativeStruct) override {}
};

// Only the address matters: ContainsAwaitTask compares a task's ResumePC with its AwaitPC, and nothing executes or
// decodes this op, so a bare FOp header stands in for a real instruction. Tasks keep pointing at it after a test
// ends, so it has to outlive every test.
AUTORTFM_DISABLE FOp& GetAwaitPC()
{
	static FOp AwaitPC{EOpcode::Reset};
	return AwaitPC;
}

AUTORTFM_DISABLE VTask& NewSuspendedTask(FRunningContext Context, FOp& AwaitPC)
{
	VTask& Task = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
	Task.bRunning = false;
	Task.AwaitPC = &AwaitPC;
	Task.ResumePC = &AwaitPC;
	return Task;
}

AUTORTFM_DISABLE TArray<VTask*> CollectAwaiters(VRefRareData& RareData)
{
	TArray<VTask*> Awaiters;
	RareData.ForEachAwaitTask([&Awaiters](VTask& Task) {
		Awaiters.Add(&Task);
	});
	return Awaiters;
}

// Checks that the visit kept exactly the expected awaiters. The walk cannot show this: it skips stale entries
// whether or not they were removed.
AUTORTFM_DISABLE void TestKeptAwaiters(FAutomationTestBase& Test, const FNonRecursiveVisitor& Visitor, TConstArrayView<VTask*> Expected)
{
	Test.TestEqual(TEXT("Awaiters kept by the visit"), Visitor.VisitedTasks.Num(), Expected.Num());
	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		Test.TestTrue(*FString::Printf(TEXT("The visit kept expected awaiter %d"), Index), Visitor.VisitedTasks.Contains(Expected[Index]));
	}
}

// Reports each awaiter by its position in Expected (INDEX_NONE when it is not expected at all), and each expected
// awaiter the walk never reached, so a failure shows which part of the list is wrong.
AUTORTFM_DISABLE void TestAwaiterOrder(FAutomationTestBase& Test, VRefRareData& RareData, TConstArrayView<VTask*> Expected)
{
	const TArray<VTask*> Awaiters = CollectAwaiters(RareData);
	Test.TestEqual(TEXT("Awaiter count"), Awaiters.Num(), Expected.Num());

	for (int32 Index = 0; Index < Awaiters.Num(); ++Index)
	{
		Test.TestEqual(*FString::Printf(TEXT("Expected position of awaiter %d"), Index), Expected.Find(Awaiters[Index]), Index);
	}

	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		Test.TestTrue(*FString::Printf(TEXT("Expected awaiter %d is in the list"), Index), Awaiters.Contains(Expected[Index]));
	}
}
} // namespace RefAwaiterTest

void FVerseVMBasicTestFixture::Define()
{
	using namespace Verse;
	using namespace UE;

	Describe("Stack frames", [this]() {
		It("only restores and promotes trailed registers of frames that are still on the stack", [this]() {
			FRunningContext::Create([](FRunningContext Context) {
				VProcedure& Procedure = VProcedure::NewUninitialized(Context, 0, 0, 0, 0, 0, 0, 0, 0);
				Procedure.NumRegisters = 1;
				VStackFrame* Frame = VStackFrame::TryNew(Context, nullptr, nullptr, nullptr, Procedure);
				check(Frame && Frame->IsStackFrame());
				check(!VHeapFrame::GlobalEmptyFrame.Get()->IsStackFrame());

				FTrail Parent(nullptr);
				FTrail Child(&Parent);
				Frame->Registers[0].Set(Context, VValue(VInt(42)));
				Frame->Registers[0].ResetTrailed(Context, Child, 0);
				Child.Log.Backtrack(Context);
				check(Frame->Registers[0].Get(Context).AsInt32() == 42);

				Frame->Registers[0].Set(Context, VValue(VInt(99)));
				Context.PopStackFramesTo(Frame);
				Child.Log.Backtrack(Context);
				check(Frame->Registers[0].Get(Context).AsInt32() == 99);
				Child.Exit(Context);
				check(Parent.Log.IsEmpty());

				VStackFrame* Reused = VStackFrame::TryNew(Context, nullptr, nullptr, nullptr, Procedure);
				check(Reused == Frame);
				Reused->Registers[0].ResetTrailed(Context, Child, 0);
				Child.Exit(Context);
				check(!Parent.Log.IsEmpty());
				Context.PopStackFramesTo(Reused);
			});
		});
	});

	Describe("The VerseVM plugin", [this]() {
		It("should initialize uLang", [this]() {
			check(uLang::IsInitialized());
		});

		It("create some basic type info", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VEmergentType* TypeInt = VEmergentTypeCreator::GetOrCreate(Context, VTrivialType::Singleton.Get(), &VHeapInt::StaticCppClassInfo);
				check(TypeInt->Type->IsA<VTrivialType>());
				check(TypeInt->CppClassInfo == &VHeapInt::StaticCppClassInfo);
			});
		});
	});

	Describe("VInt sanity", [this]() {
		It("all checks should pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				{ // constructor representation tightness
					check(VValue(VInt(int32(0))).IsInt32());
					check(VValue(VInt(int32(INT32_MIN))).IsInt32());
					check(VValue(VInt(int32(INT32_MAX))).IsInt32());
					check(!VValue(VInt(Context, int64(INT64_MAX))).IsInt32());
					check(VInt(Context, int64(INT64_MAX)).IsInt64());
				}

				{ // arithmetic result representation tightness
					const VInt A = VInt::Add(Context, VInt(int32(INT32_MAX)), VInt(Context, int64(INT64_MAX)));
					check(!VValue(A).IsInt32());
					check(VValue(VInt::Sub(Context, A, VInt(Context, int64(INT64_MAX)))).IsInt32());
				}

				{ // arithmetic int64 boundary
					const VInt A = VInt::Add(Context, VInt(Context, int64(INT64_MAX)), VInt(1));
					check(!A.IsInt64());
					check(VInt::Gt(Context, A, VInt(Context, int64(INT64_MAX))));

					const VInt B = VInt::Sub(Context, VInt(Context, int64(INT64_MIN)), VInt(1));
					check(!B.IsInt64());
					check(VInt::Lt(Context, B, VInt(Context, int64(INT64_MIN))));
				}

				{ // positive int64 conversion
					const int64 N = int64(INT32_MAX) * 3;
					check(VInt(Context, N).IsInt64());
					check(VInt(Context, N).AsInt64() == N);
				}

				{ // negative int64 conversion
					const int64 N = int64(INT32_MAX) * -3;
					const VInt R = VInt(Context, N);
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // addition
					const int64 N = int64(INT32_MAX) * 3;
					const VInt R =
						VInt::Add(Context,
							VInt::Add(Context, VInt(int32(INT32_MAX)), VInt(int32(INT32_MAX))),
							VInt(int32(INT32_MAX)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // subtraction
					const int64 N = int64(INT32_MAX) * 3;
					const VInt R = VInt::Sub(Context, VInt(Context, int64(N)), VInt(int32(INT32_MAX)));
					check(R.IsInt64());
					check(R.AsInt64() == N - INT32_MAX);
				}

				{ // multiplication
					const int64 N = int64(INT32_MAX) * 3;
					const VInt R = VInt::Mul(Context, VInt(int32(INT32_MAX)), VInt(int32(3)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // division
					const int32 N = int32(INT32_MAX) / 3;
					const VInt R = VInt::Div(Context, VInt(int32(INT32_MAX)), VInt(int32(3)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // division (with INT32_MIN / -1)
					const int64 N = int64(INT32_MIN) / -1;
					const VInt R = VInt::Div(Context, VInt(int32(INT32_MIN)), VInt(int32(-1)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // modulus
					const int32 N = int32(INT32_MAX) % 3;
					const VInt R = VInt::Mod(Context, VInt(int32(INT32_MAX)), VInt(int32(3)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // modulus (with INT32_MIN % -1)
					const int64 N = int64(INT32_MIN) % -1;
					const VInt R = VInt::Mod(Context, VInt(int32(INT32_MIN)), VInt(int32(-1)));
					check(R.IsInt64());
					check(R.AsInt64() == N);
				}

				{ // int64 positive equality
					const VInt A = VInt(Context, int64(INT64_MAX));
					const VInt B = VInt(Context, int64(INT64_MAX));
					check(A.IsInt64() && B.IsInt64());
					check(VInt::Eq(Context, A, B));
				}

				{ // int32 unary negation "overflow"
					const VInt A = VInt::Neg(Context, VInt(int(INT32_MIN)));
					check(VInt::Eq(Context, A, VInt(Context, -int64(INT32_MIN))));
					check(A.AsInt64() == -int64(INT32_MIN));
				}

				{ // abs
					const VInt A = VInt::Abs(Context, VInt(42));
					check(VInt::Eq(Context, A, VInt(42)));
					check(A.AsInt64() == 42);

					const VInt B = VInt::Abs(Context, VInt(-4711));
					check(VInt::Eq(Context, B, VInt(4711)));
					check(B.AsInt64() == 4711);

					const VInt C = VInt::Abs(Context, VInt(INT32_MAX));
					check(VInt::Eq(Context, C, VInt(INT32_MAX)));
					check(C.AsInt64() == INT32_MAX);

					const VInt D = VInt::Abs(Context, VInt(INT32_MIN));
					check(VInt::Eq(Context, D, VInt(Context, -int64(INT32_MIN))));
					check(D.AsInt64() == -int64(INT32_MIN));

					const VInt E = VInt::Abs(Context, VInt(Context, int64(INT32_MIN) * 2));
					check(VInt::Eq(Context, E, VInt(Context, -int64(INT32_MIN) * 2)));
					check(E.AsInt64() == -int64(INT32_MIN) * 2);
				}

				{ // bigint comparisons
					const VInt A = VInt::Sub(Context, VInt(Context, int64(INT64_MIN)), VInt(2));
					const VInt B = VInt::Add(Context, VInt(Context, int64(INT64_MAX)), VInt(2));
					check(!VInt::Eq(Context, A, B));
					check(VInt::Lt(Context, A, B));
					check(VInt::Lte(Context, A, B));
					check(VInt::Gt(Context, B, A));
					check(VInt::Gte(Context, B, A));
					check(VInt::Gte(Context, A, A));
					check(VInt::Lte(Context, A, A));
				}

				{ // VInt to double conversion
					check(VInt(0).ConvertToFloat().AsDouble() == BitCast<double>(0ull));
					check(VInt(1).ConvertToFloat().AsDouble() == 1.0);
					check(VInt(-1).ConvertToFloat().AsDouble() == -1.0);
					check(VInt(42).ConvertToFloat().AsDouble() == 42.0);
					check(VInt(-42).ConvertToFloat().AsDouble() == -42.0);
					check(VInt(Context, INT32_MAX).ConvertToFloat().AsDouble() == double(INT32_MAX));
					check(VInt(Context, INT32_MIN).ConvertToFloat().AsDouble() == double(INT32_MIN));
					check(VInt(Context, int64(INT32_MAX) * 2).ConvertToFloat().AsDouble() == double(int64(INT32_MAX) * 2));
					check(VInt(Context, int64(INT32_MIN) * 2).ConvertToFloat().AsDouble() == double(int64(INT32_MIN) * 2));
					check(VInt(Context, (1ull << 55) - 0).ConvertToFloat().AsDouble() == BitCast<double>(0x4360000000000000ull)); // Exactly 2^55
					check(VInt(Context, (1ull << 55) - 1).ConvertToFloat().AsDouble() == BitCast<double>(0x4360000000000000ull)); // Rounds up towards 2^55
					check(VInt(Context, (1ull << 55) - 2).ConvertToFloat().AsDouble() == BitCast<double>(0x4360000000000000ull)); // Rounds up towards 2^55 (ties to even)
					check(VInt(Context, (1ull << 55) - 3).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFFull)); // Rounds down towards 2^55 - 4
					check(VInt(Context, (1ull << 55) - 4).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFFull)); // Exactly 2^55 - 4
					check(VInt(Context, (1ull << 55) - 5).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFFull)); // Rounds up towards 2^55 - 4
					check(VInt(Context, (1ull << 55) - 6).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFEull)); // Rounds down towards 2^55 - 8 (ties to even)
					check(VInt(Context, (1ull << 55) - 7).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFEull)); // Rounds down towards 2^55 - 8
					check(VInt(Context, (1ull << 55) - 8).ConvertToFloat().AsDouble() == BitCast<double>(0x435FFFFFFFFFFFFEull)); // Exactly 2^55 - 8

					// Handy factors
					VInt Two16(Context, 0x10000);                      // 2^16
					VInt Two32 = VInt::Mul(Context, Two16, Two16);     // 2^32
					VInt Two64 = VInt::Mul(Context, Two32, Two32);     // 2^64
					VInt Two128 = VInt::Mul(Context, Two64, Two64);    // 2^128
					VInt Two256 = VInt::Mul(Context, Two128, Two128);  // 2^256
					VInt Two512 = VInt::Mul(Context, Two256, Two256);  // 2^512
					VInt Two1024 = VInt::Mul(Context, Two512, Two512); // 2^1024

					// Check a few of those
					check(Two64.ConvertToFloat().AsDouble() == BitCast<double>(0x43F0000000000000ull));
					check(Two128.ConvertToFloat().AsDouble() == BitCast<double>(0x47F0000000000000ull));
					check(Two256.ConvertToFloat().AsDouble() == BitCast<double>(0x4FF0000000000000ull));
					check(VInt::Sub(Context, Two64, VInt(1 << 10)).ConvertToFloat().AsDouble() == BitCast<double>(0x43F0000000000000ull)); // Rounds up (ties to even)
					check(VInt::Sub(Context, Two64, VInt(2 << 10)).ConvertToFloat().AsDouble() == BitCast<double>(0x43EFFFFFFFFFFFFFull)); // Exactly 2^64-0x800
					check(VInt::Sub(Context, Two64, VInt(3 << 10)).ConvertToFloat().AsDouble() == BitCast<double>(0x43EFFFFFFFFFFFFEull)); // Rounds down (ties to even)
					check(VInt::Sub(Context, Two64, VInt(4 << 10)).ConvertToFloat().AsDouble() == BitCast<double>(0x43EFFFFFFFFFFFFEull)); // Exactly 2^64-0x1000

					// Check that 2^1024 overflows to infinity
					check(Two1024.ConvertToFloat().AsDouble() == std::numeric_limits<double>::infinity());

					// Check that -2^1024 overflows to -infinity
					VInt NegTwo1024 = VInt::Mul(Context, VInt(-1), Two1024);
					check(NegTwo1024.ConvertToFloat().AsDouble() == -std::numeric_limits<double>::infinity());

					// Construct smallest integer that overflows to inf
					VInt SmallestInf(Context, (1ull << 54) - 1); // Equivalent of mantissa with all 1s plus an extra 1
					SmallestInf = VInt::Mul(Context, SmallestInf, Two512);
					SmallestInf = VInt::Mul(Context, SmallestInf, Two256);
					SmallestInf = VInt::Mul(Context, SmallestInf, Two128);
					SmallestInf = VInt::Mul(Context, SmallestInf, Two64);
					SmallestInf = VInt::Mul(Context, SmallestInf, VInt(1 << 10)); // 54 + 10 + 64 + 128 + 256 + 512 = 1024
					check(SmallestInf.ConvertToFloat().AsDouble() == std::numeric_limits<double>::infinity());
					// Construct largest integer that converts to DBL_MAX
					VInt LargestDouble = VInt::Sub(Context, SmallestInf, VInt(1));
					check(LargestDouble.ConvertToFloat().AsDouble() == DBL_MAX);

					// Same for negative
					VInt NegSmallestInf = VInt::Mul(Context, VInt(-1), SmallestInf);
					check(NegSmallestInf.ConvertToFloat().AsDouble() == -std::numeric_limits<double>::infinity());
					VInt NegLargestDouble = VInt::Mul(Context, VInt(-1), LargestDouble);
					check(NegLargestDouble.ConvertToFloat().AsDouble() == -DBL_MAX);
				}
			});
		});
	});

	Describe("VRational sanity", [this]() {
		It("all checks should pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				{ // VHeapValue::IsZero (needed for `denomintor != 0` checks)
					const VInt R = VInt(0);
					check(R.IsZero());
				}

				{
					// addition (same denominators, small numbers)
					//  1     2     1
					// ─── + ─── = ───
					//  9     9     3
					VRational& X = VRational::New(Context, VInt(1), VInt(9));
					VRational& Y = VRational::New(Context, VInt(2), VInt(9));
					VRational& R = VRational::Add(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 1);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 3);
				}

				{
					// addition (same denominators, large numbers)
					//  N     N
					// ─── + ─── = 2
					//  N     N
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& R = VRational::Add(Context, X, X);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 2);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 1);
				}

				{
					// addition (different denominators, small numbers)
					//  1     3     5
					// ─── + ─── = ───
					//  2     4     4
					VRational& X = VRational::New(Context, VInt(1), VInt(2));
					VRational& Y = VRational::New(Context, VInt(3), VInt(4));
					VRational& R = VRational::Add(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 5);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 4);
				}

				{
					// addition (different denominators, large numbers)
					//  N     N    N + M
					// ─── + ─── = ─────
					//  M     N      M
					const int64 N = INT32_MAX;
					const int64 M = INT32_MAX / 2; // Note: 2M not equal to N as N is odd.
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, M));
					VRational& Y = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& R = VRational::Add(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == N + M);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == M);
				}

				{
					// subtraction (same denominators, small numbers)
					//  1     2    -1
					// ─── - ─── = ───
					//  9     9     9
					VRational& X = VRational::New(Context, VInt(1), VInt(9));
					VRational& Y = VRational::New(Context, VInt(2), VInt(9));
					VRational& R = VRational::Sub(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == -1);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 9);
				}

				{
					// subtraction (same denominators, large numbers)
					// 2×N    N
					// ─── - ─── = 1
					//  N     N
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(Context, N * 2), VInt(Context, N));
					VRational& Y = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& R = VRational::Sub(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 1);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 1);
				}

				{
					// subtraction (different denominators, small numbers)
					//  1     3    -1
					// ─── - ─── = ───
					//  2     4     4
					VRational& X = VRational::New(Context, VInt(1), VInt(2));
					VRational& Y = VRational::New(Context, VInt(3), VInt(4));
					VRational& R = VRational::Sub(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == -1);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 4);
				}

				{
					// subtraction (different denominators, large numbers)
					// 2×N    N    2×N - M
					// ─── - ─── = ───────
					//  M     N       M
					const int64 N = INT32_MAX;
					const int64 M = INT32_MAX / 2; // Note: 2M not equal to N as N is odd.
					VRational& X = VRational::New(Context, VInt(Context, N * 2), VInt(Context, M));
					VRational& Y = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& R = VRational::Sub(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 2 * N - M);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == M);
				}

				{
					// multiplication
					//  N     N
					// ─── × ─── = 1
					//  N     N
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& R = VRational::Mul(Context, X, X);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == 1);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == 1);
				}

				{
					// division
					//  N     M     N
					// ─── ÷ ─── = ───
					//  N     N     M
					const int64 N = INT32_MAX;
					const int64 M = INT32_MAX / 2; // Note: 2M not equal to N as N is odd.
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, N));
					VRational& Y = VRational::New(Context, VInt(Context, M), VInt(Context, N));
					VRational& R = VRational::Div(Context, X, Y);
					check(R.Numerator.Get().IsInt64());
					check(R.Numerator.Get().AsInt64() == N);
					check(R.Denominator.Get().IsInt64());
					check(R.Denominator.Get().AsInt64() == M);
				}

				{
					// reduction
					//  N     1
					// ─── = ───
					// 3×N    3
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, N * 3));
					check(X.Numerator.Get().IsInt64());
					check(X.Numerator.Get().AsInt64() == 1);
					check(X.Denominator.Get().IsInt64());
					check(X.Denominator.Get().AsInt64() == 3);
				}

				{
					// normalize
					//  50   -50
					// ─── = ───
					// -47    47
					VRational& X = VRational::New(Context, VInt(50), VInt(-47));
					check(X.Numerator.Get().IsInt64());
					check(X.Numerator.Get().AsInt64() == -50);
					check(X.Denominator.Get().IsInt64());
					check(X.Denominator.Get().AsInt64() == 47);
				}

				{
					// negative reduction with sign normalization
					//   N     -1
					// ───── = ───
					// -3×N     3
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(Context, N), VInt(Context, N * -3));
					check(X.Numerator.Get().IsInt64());
					check(X.Numerator.Get().AsInt64() == -1);
					check(X.Denominator.Get().IsInt64());
					check(X.Denominator.Get().AsInt64() == 3);
				}

				{
					// reduction with Numerator=0
					//  0      0
					// ─── =  ───
					//  N      1
					const int64 N = INT32_MAX;
					VRational& X = VRational::New(Context, VInt(0), VInt(Context, N));
					check(X.Numerator.Get().IsInt64());
					check(X.Numerator.Get().AsInt64() == 0);
					check(X.Denominator.Get().IsInt64());
					check(X.Denominator.Get().AsInt64() == 1);
				}

				{ // positive equality
					VRational& X = VRational::New(Context, VInt(Context, int64(INT64_MAX)), VInt(INT32_MAX));
					VRational& Y = VRational::New(Context, VInt(Context, int64(INT64_MAX)), VInt(Context, int64(INT64_MAX)));
					check(VRational::Eq(Context, X, X));
					check(!VRational::Eq(Context, X, Y));
				}

				{ // int32 unary negation "overflow"
					VRational& X = VRational::New(Context, VInt(int(INT32_MIN)), VInt(INT32_MAX));
					VRational& Y = VRational::Neg(Context, X);
					VRational& Z = VRational::New(Context, VInt(Context, -int64(INT32_MIN)), VInt(INT32_MAX));
					check(VRational::Eq(Context, Y, Z));
				}

				{ // negative/positive comparisons
					VRational& X = VRational::New(Context, VInt(51), VInt(-7));
					VRational& Y = VRational::New(Context, VInt(51), VInt(7));
					check(!VRational::Eq(Context, X, Y));
					check(VRational::Lt(Context, X, Y));
					check(VRational::Lte(Context, X, Y));
					check(VRational::Gt(Context, Y, X));
					check(VRational::Gte(Context, Y, X));
					check(VRational::Gte(Context, X, X));
					check(VRational::Lte(Context, X, X));

					VRational& Z = VRational::New(Context, VInt(-51), VInt(7));
					check(VRational::Eq(Context, X, Z));
				}

				{ // bigint comparisons
					const VInt BigInt = VInt::Add(Context, VInt(Context, int64(INT64_MAX)), VInt(2));
					VRational& X = VRational::New(Context, BigInt, VInt(Context, int64(INT64_MAX)));
					VRational& Y = VRational::New(Context, BigInt, VInt(INT32_MAX));
					check(!VRational::Eq(Context, X, Y));
					check(VRational::Lt(Context, X, Y));
					check(VRational::Lte(Context, X, Y));
					check(VRational::Gt(Context, Y, X));
					check(VRational::Gte(Context, Y, X));
					check(VRational::Gte(Context, X, X));
					check(VRational::Lte(Context, X, X));
				}
			});
		});
	});

	Describe("VFalse sanity", [this]() {
		It("all checks should pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				{ // True and False getters
					check(GlobalTruePtr.Get() == &GlobalTrue());
					check(GlobalFalsePtr.Get() == &GlobalFalse());
				}

				{ // True = VValue{False}
					VValue FalseVal(GlobalFalse());
					check(GlobalTrue().GetValue() == FalseVal);
				}

				{ // IsLogic and AsBool for TrueFalse Val's
					VValue TrueVal(GlobalTrue());
					check(TrueVal.IsLogic());
					check(TrueVal.AsBool());
					VValue FalseVal(GlobalFalse());
					check(FalseVal.IsLogic());
					check(!FalseVal.AsBool());
				}

				{ // IsLogic with non-VLogics
					VValue SmallIntVal(VInt(0));
					check(!SmallIntVal.IsLogic());

					VValue BigIntVal(VInt::Add(Context, VInt(Context, int64(INT64_MAX)), VInt(2)));
					check(!BigIntVal.IsLogic());

					VValue RationalVal(VRational::New(Context, VInt(INT32_MAX), VInt(INT32_MAX)));
					check(!RationalVal.IsLogic());

					VValue ArrayVal(VArray::New(Context, {GlobalTrue(), GlobalFalse()}));
					check(!ArrayVal.IsLogic());
				}
			});
		});
	});

	Describe("Handshakes", [this]() {
		It("should be possible to pair handshake yourself", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				bool bDidRun = false;
				Context.RelinquishAccess([this, &bDidRun, &Context](FIOContext OtherContext) {
					OtherContext.PairHandshake(Context, [this, &bDidRun, &Context](FHandshakeContext OtherOtherContext) {
						check(OtherOtherContext == Context);
						bDidRun = true;
					});
				});
				check(bDidRun);
			});
		});

		It("should be possible to soft handshake with one total thread", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				bool bDidRun = false;
				Context.RelinquishAccess([this, &bDidRun, &Context](FIOContext OtherContext) {
					OtherContext.SoftHandshake([this, &bDidRun, &Context](FHandshakeContext OtherOtherContext) {
						if (OtherOtherContext.GetHeapRole() == EContextHeapRole::Mutator)
						{
							check(OtherOtherContext == Context);
							bDidRun = true;
						}
					});
				});
				check(bDidRun);
			});
		});

		It("should be possible to hard handshake with one total thread", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				bool bDidRun = false;
				Context.RelinquishAccess([this, &bDidRun, &Context](FIOContext OtherContext) {
					OtherContext.HardHandshake([this, &bDidRun, &Context](FHardHandshakeContext OtherOtherContext) {
						check(OtherOtherContext == Context);
						for (FAccessContext OtherOtherOtherContext : OtherOtherContext.GetStoppedContexts())
						{
							check(OtherOtherOtherContext.GetHeapRole() == EContextHeapRole::Collector);
						}
						bDidRun = true;
					});
				});
				check(bDidRun);
			});
		});

		It("should be possible to stop the world with one total thread", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				bool bDidRun = false;
				Context.RelinquishAccess([this, &bDidRun](FIOContext Context) {
					FStoppedWorld StoppedWorld = Context.StopTheWorld();
					for (FAccessContext OtherContext : StoppedWorld.GetContexts())
					{
						check(OtherContext.GetHeapRole() == EContextHeapRole::Collector);
					}
					StoppedWorld.CancelStop();
					bDidRun = true;
				});
				check(bDidRun);
			});
		});

		if (FPlatformProcess::SupportsMultithreading())
		{
			constexpr unsigned NumRepeats = 20;

			It("should be possible to pair handshake another thread that is running", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						FContext TestThreadContext;
						std::atomic<bool> bKeepRunning = true;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									TestThreadContext = Context;
									ConditionVariable.NotifyAll();
								}
								while (bKeepRunning)
								{
									Context.CheckForHandshake();
								}
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &TestThreadContext](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!TestThreadContext)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						bool bDidRun = false;
						Context.RelinquishAccess([this, TestThreadContext, &bDidRun](FIOContext Context) {
							Context.PairHandshake(TestThreadContext, [this, TestThreadContext, &bDidRun](FHandshakeContext Context) {
								check(Context == TestThreadContext);
								bDidRun = true;
							});
						});
						check(bDidRun);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});

			It("should be possible to pair handshake another thread that is in IO", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						FContext TestThreadContext;
						std::atomic<bool> bKeepRunning = true;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									TestThreadContext = Context;
									ConditionVariable.NotifyAll();
								}
								Context.RelinquishAccess([&bKeepRunning](FIOContext Context) {
									while (bKeepRunning)
									{
										std::atomic_signal_fence(std::memory_order_seq_cst);
									}
								});
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &TestThreadContext](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!TestThreadContext)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						bool bDidRun = false;
						Context.RelinquishAccess([this, TestThreadContext, &bDidRun](FIOContext Context) {
							Context.PairHandshake(TestThreadContext, [this, TestThreadContext, &bDidRun](FHandshakeContext Context) {
								check(Context == TestThreadContext);
								bDidRun = true;
							});
						});
						check(bDidRun);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});

			It("should be possible to soft handshake another thread that is running", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						bool bIsRunning = false;
						std::atomic<bool> bKeepRunning = true;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &bIsRunning, &bKeepRunning]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &bIsRunning, &bKeepRunning](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									bIsRunning = true;
									ConditionVariable.NotifyAll();
								}
								while (bKeepRunning)
								{
									Context.CheckForHandshake();
								}
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &bIsRunning](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!bIsRunning)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						std::atomic<unsigned> RunCount = 0;
						Context.RelinquishAccess([&RunCount](FIOContext Context) {
							Context.SoftHandshake([&RunCount](FHandshakeContext Context) {
								if (Context.GetHeapRole() == EContextHeapRole::Mutator)
								{
									RunCount++;
								}
							});
						});
						check(RunCount == 2);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});

			It("should be possible to soft handshake another thread that is in IO", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						bool bIsRunning = false;
						std::atomic<bool> bKeepRunning = true;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &bIsRunning, &bKeepRunning]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &bIsRunning, &bKeepRunning](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									bIsRunning = true;
									ConditionVariable.NotifyAll();
								}
								Context.RelinquishAccess([&bKeepRunning](FIOContext Context) {
									while (bKeepRunning)
									{
										std::atomic_signal_fence(std::memory_order_seq_cst);
									}
								});
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &bIsRunning](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!bIsRunning)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						std::atomic<unsigned> RunCount = 0;
						Context.RelinquishAccess([&RunCount](FIOContext Context) {
							Context.SoftHandshake([&RunCount](FHandshakeContext Context) {
								if (Context.GetHeapRole() == EContextHeapRole::Mutator)
								{
									RunCount++;
								}
							});
						});
						check(RunCount == 2);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});

			It("should be possible to hard handshake another thread that is running", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						FContext TestThreadContext;
						std::atomic<bool> bKeepRunning = true;
						std::atomic<uint64> HandshakeCount = 0;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning, &HandshakeCount]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning, &HandshakeCount](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									TestThreadContext = Context;
									ConditionVariable.NotifyAll();
								}
								while (bKeepRunning)
								{
									HandshakeCount++;
									Context.CheckForHandshake();
								}
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &TestThreadContext](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!TestThreadContext)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						bool bDidRun = false;
						Context.RelinquishAccess([this, TestThreadContext, &bDidRun, &HandshakeCount](FIOContext Context) {
							Context.HardHandshake([this, TestThreadContext, &bDidRun, &HandshakeCount](FHardHandshakeContext Context) {
								uint64 HandshakeCountBefore = HandshakeCount;
								bool bFoundTestThreadContext = false;
								for (FAccessContext OtherContext : Context.GetStoppedContexts())
								{
									if (OtherContext.GetHeapRole() == EContextHeapRole::Mutator)
									{
										check(!bFoundTestThreadContext);
										check(OtherContext == TestThreadContext);
										bFoundTestThreadContext = true;
									}
								}
								for (unsigned YieldCount = 100; YieldCount--;)
								{
									FPlatformProcess::YieldThread();
								}
								check(HandshakeCount == HandshakeCountBefore);
								bDidRun = true;
							});
						});
						check(bDidRun);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});

			It("should be possible to hard handshake another thread that is in IO", [this, NumRepeats]() {
				for (unsigned RepeatIndex = NumRepeats; RepeatIndex--;)
				{
					FRunningContext::Create([this](FRunningContext Context) {
						FMutex Mutex;
						FConditionVariable ConditionVariable;
						FContext TestThreadContext;
						std::atomic<bool> bKeepRunning = true;

						FThread Thread(TEXT("Test thread"), [&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning]() {
							FRunningContext::Create([&Mutex, &ConditionVariable, &TestThreadContext, &bKeepRunning](FRunningContext Context) {
								{
									TUniqueLock Lock(Mutex);
									TestThreadContext = Context;
									ConditionVariable.NotifyAll();
								}
								Context.RelinquishAccess([&bKeepRunning](FIOContext Context) {
									while (bKeepRunning)
									{
										std::atomic_signal_fence(std::memory_order_seq_cst);
									}
								});
							});
						});

						Context.RelinquishAccess([&Mutex, &ConditionVariable, &TestThreadContext](FIOContext Context) {
							TUniqueLock Lock(Mutex);
							while (!TestThreadContext)
							{
								ConditionVariable.Wait(Mutex);
							}
						});

						bool bDidRun = false;
						Context.RelinquishAccess([this, TestThreadContext, &bDidRun](FIOContext Context) {
							Context.HardHandshake([this, TestThreadContext, &bDidRun](FHardHandshakeContext Context) {
								bool bFoundTestThreadContext = false;
								for (FAccessContext OtherContext : Context.GetStoppedContexts())
								{
									if (OtherContext.GetHeapRole() == EContextHeapRole::Mutator)
									{
										check(!bFoundTestThreadContext);
										check(OtherContext == TestThreadContext);
										bFoundTestThreadContext = true;
									}
								}
								bDidRun = true;
							});
						});
						check(bDidRun);

						bKeepRunning = false;
						Thread.Join();
					});
				}
			});
		}
	});

	Describe("Garbage collection basics", [this]() {
		It("Strong references survive", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddStrong(Context, MyInt);
				GVerseVMTestGlobals->AddWeak(MyInt);
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			check(GVerseVMTestGlobals->ContainsStrong(MyInt));
			FRunningContext::Create([this, MyInt](FRunningContext Context) {
				check(GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Weak references die", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this, MyInt](FRunningContext Context) {
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Lots of strong references survive", [this]() {
			TArray<VHeapInt*> MyInts;

			FRunningContext::Create([this, &MyInts](FRunningContext Context) {
				for (unsigned Count = 1000000; Count--;)
				{
					VHeapInt* MyInt = &VHeapInt::FromInt64(Context, 42);
					GVerseVMTestGlobals->AddStrong(Context, MyInt);
					GVerseVMTestGlobals->AddWeak(MyInt);
					MyInts.Push(MyInt);
				}
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this, &MyInts](FRunningContext Context) {
				for (VHeapInt* MyInt : MyInts)
				{
					check(GVerseVMTestGlobals->ContainsStrong(MyInt));
					check(GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				}
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Lots of weak references die", [this]() {
			TArray<VHeapInt*> MyInts;

			FRunningContext::Create([this, &MyInts](FRunningContext Context) {
				for (unsigned Count = 1000000; Count--;)
				{
					VHeapInt* MyInt = &VHeapInt::FromInt64(Context, 42);
					GVerseVMTestGlobals->AddWeak(MyInt);
					MyInts.Push(MyInt);
				}
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this, &MyInts](FRunningContext Context) {
				for (VHeapInt* MyInt : MyInts)
				{
					check(!GVerseVMTestGlobals->ContainsStrong(MyInt));
					check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				}
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Fixed strong cell references survive", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestFixedGlobals->StrongCell.Set(Context, MyInt);
				GVerseVMTestFixedGlobals->WeakCell = MyInt;
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this, MyInt](FRunningContext Context) {
				check(GVerseVMTestFixedGlobals->StrongCell.Get() == MyInt);
				check(GVerseVMTestFixedGlobals->WeakCell.Get(Context) == MyInt);
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Fixed weak cell references die", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestFixedGlobals->WeakCell.Set(MyInt);
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this](FRunningContext Context) {
				check(!GVerseVMTestFixedGlobals->StrongCell);
				check(!GVerseVMTestFixedGlobals->WeakCell.Get(Context));
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Fixed strong value references survive", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestFixedGlobals->StrongValue.Set(Context, *MyInt);
				GVerseVMTestFixedGlobals->WeakValue.Set(*MyInt);
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this, MyInt](FRunningContext Context) {
				check(GVerseVMTestFixedGlobals->StrongValue.Get() == *MyInt);
				check(GVerseVMTestFixedGlobals->WeakValue.Get(Context) == *MyInt);
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Fixed weak value references die", [this]() {
			VHeapInt* MyInt = nullptr;

			FRunningContext::Create([this, &MyInt](FRunningContext Context) {
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestFixedGlobals->WeakValue.Set(*MyInt);
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([this](FRunningContext Context) {
				check(!GVerseVMTestFixedGlobals->StrongValue);
				check(!GVerseVMTestFixedGlobals->WeakValue.Get(Context));
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Conservative references survive", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VHeapInt* MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
				Context.RelinquishAccess([this](FIOContext Context) {
					FHeap::RequestFreshCollectionCycle().Wait(Context);
				});
				check(GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Destructors get called", [this]() {
			VVerseVMTestCellWithDestructor* MyCell = nullptr;
			FRunningContext::Create([this, &MyCell](FRunningContext Context) {
				MyCell = &VVerseVMTestCellWithDestructor::New(Context);
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				check(VVerseVMTestCellWithDestructor::DestructedCellSet.Contains(MyCell));
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Lots of destructors get called", [this]() {
			TArray<VVerseVMTestCellWithDestructor*> MyCells;
			FRunningContext::Create([this, &MyCells](FAllocationContext Context) {
				// We strongly rely on the fact that there are no handshakes in this loop. That's guaranteed since we only have an allocation context!
				for (unsigned Count = 1000000; Count--;)
				{
					MyCells.Add(&VVerseVMTestCellWithDestructor::New(Context));
				}
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				check(VVerseVMTestCellWithDestructor::DestructedCellSet.Num() == MyCells.Num());
				for (VVerseVMTestCellWithDestructor* MyCell : MyCells)
				{
					check(VVerseVMTestCellWithDestructor::DestructedCellSet.Contains(MyCell));
				}
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Destructors don't get called on live objects", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				GVerseVMTestGlobals->AddStrong(Context, &VVerseVMTestCellWithDestructor::New(Context));
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				check(VVerseVMTestCellWithDestructor::DestructedCellSet.IsEmpty());
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Lots of destructors don't get called on live objects", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				for (unsigned Count = 1000000; Count--;)
				{
					GVerseVMTestGlobals->AddStrong(Context, &VVerseVMTestCellWithDestructor::New(Context));
				}
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				check(VVerseVMTestCellWithDestructor::DestructedCellSet.IsEmpty());
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Live objects with census get to census", [this]() {
			VVerseVMTestCellWithCensus* MyCell;
			FRunningContext::Create([this, &MyCell](FRunningContext Context) {
				MyCell = &VVerseVMTestCellWithCensus::New(Context);
				GVerseVMTestGlobals->AddStrong(Context, MyCell);
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				check(VVerseVMTestCellWithCensus::CensusedCellSet.Contains(MyCell));
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Lots of live objects with census get to census", [this]() {
			TArray<VVerseVMTestCellWithCensus*> MyCells;
			FRunningContext::Create([this, &MyCells](FRunningContext Context) {
				for (unsigned Count = 1000000; Count--;)
				{
					VVerseVMTestCellWithCensus* MyCell = &VVerseVMTestCellWithCensus::New(Context);
					MyCells.Add(MyCell);
					GVerseVMTestGlobals->AddStrong(Context, MyCell);
				}
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructor::DestructedCellSetMutex);
				for (VVerseVMTestCellWithCensus* MyCell : MyCells)
				{
					check(VVerseVMTestCellWithCensus::CensusedCellSet.Contains(MyCell));
				}
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Weak handles get cleared", [this]() {
			VVerseVMTestWeakHandle* Handle;
			FRunningContext::Create([this, &Handle](FRunningContext Context) {
				Handle = &VVerseVMTestWeakHandle::New(Context, VHeapInt::FromInt64(Context, 666));
				GVerseVMTestGlobals->AddStrong(Context, Handle);
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([&Handle](FRunningContext Context) {
				check(!Handle->Value.Get(Context));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Weak handles that point to live objects don't get cleared", [this]() {
			VVerseVMTestWeakHandle* Handle;
			VHeapInt* MyCell;
			FRunningContext::Create([this, &Handle, &MyCell](FRunningContext Context) {
				MyCell = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddStrong(Context, MyCell);
				Handle = &VVerseVMTestWeakHandle::New(Context, *MyCell);
				GVerseVMTestGlobals->AddStrong(Context, Handle);
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, Handle, MyCell](FRunningContext Context) {
				check(Handle->Value.Get(Context) == *MyCell);
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Destructors and census get called on objects that have both", [this]() {
			VVerseVMTestCellWithDestructorAndCensus* MyCell = nullptr;
			FRunningContext::Create([this, &MyCell](FRunningContext Context) {
				MyCell = &VVerseVMTestCellWithDestructorAndCensus::New(Context);
				GVerseVMTestGlobals->AddStrong(Context, MyCell);
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructorAndCensus::DestructedAndCensusedCellSetMutex);
				check(VVerseVMTestCellWithDestructorAndCensus::CensusedCellSet.Contains(MyCell));
				check(VVerseVMTestCellWithDestructorAndCensus::DestructedCellSet.IsEmpty());
			}
			GVerseVMTestGlobals->RemoveStrong(MyCell);
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			{
				TUniqueLock Lock(VVerseVMTestCellWithDestructorAndCensus::DestructedAndCensusedCellSetMutex);
				check(VVerseVMTestCellWithDestructorAndCensus::DestructedCellSet.Contains(MyCell));
			}
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Manual stack scanning", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				check(!Context.UsesManualStackScanning());
				check(!Context.ManualStackScanRequested());
				check(!Context.IsInManuallyEmptyStack());
				Context.EnableManualStackScanning();
				VHeapInt& Cell = VHeapInt::FromInt64(Context, 100);
				GVerseVMTestFixedGlobals->WeakCell.Set(&Cell);
				FCollectionCycleRequest CollectionCycleRequest = FHeap::RequestFreshCollectionCycle();
				if (FPlatformProcess::SupportsMultithreading())
				{
					while (!Context.ManualStackScanRequested())
					{
						Context.CheckForHandshake();
					}
					check(!CollectionCycleRequest.IsDone());
					check(GVerseVMTestFixedGlobals->WeakCell.Get(Context) == &Cell);
					while (!CollectionCycleRequest.IsDone())
					{
						Context.CheckForHandshake();
						Context.ClearManualStackScanRequest();
					}

					// `VHeapInt& Cell` is marked during GVerseVMTestFixedGlobals->WeakCell.Get() so
					// we require a second collection cycle to ensure it has been swept.
					FCollectionCycleRequest CollectionCycleRequest2 = FHeap::RequestFreshCollectionCycle();
					while (!CollectionCycleRequest2.IsDone())
					{
						Context.CheckForHandshake();
						Context.ClearManualStackScanRequest();
					}
				}
				else
				{
					Context.RelinquishAccess([CollectionCycleRequest](FIOContext Context) {
						CollectionCycleRequest.Wait(Context);
					});

					// Second collection cycle to clear marked weak cell (See above comment)
					FCollectionCycleRequest CollectionCycleRequest2 = FHeap::RequestFreshCollectionCycle();
					Context.RelinquishAccess([CollectionCycleRequest2](FIOContext Context) {
						CollectionCycleRequest2.Wait(Context);
					});
				}

				check(!GVerseVMTestFixedGlobals->WeakCell.Get(Context));
			});

			// Now check that a fresh context won't have the manual stack scanning behavior.
			FRunningContext::Create([this](FRunningContext Context) {
				check(!Context.UsesManualStackScanning());
				check(!Context.ManualStackScanRequested());
				check(!Context.IsInManuallyEmptyStack());
				VHeapInt& Cell = VHeapInt::FromInt64(Context, 100);
				GVerseVMTestFixedGlobals->WeakCell.Set(&Cell);
				FCollectionCycleRequest CollectionCycleRequest = FHeap::RequestFreshCollectionCycle();
				if (FPlatformProcess::SupportsMultithreading())
				{
					while (!CollectionCycleRequest.IsDone())
					{
						Context.CheckForHandshake();
						check(!Context.ManualStackScanRequested());
					}
				}
				else
				{
					Context.RelinquishAccess([CollectionCycleRequest](FIOContext Context) {
						CollectionCycleRequest.Wait(Context);
					});
				}
				check(GVerseVMTestFixedGlobals->WeakCell.Get(Context) == &Cell);
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Manual stack scanning with setting empty stack", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				check(!Context.UsesManualStackScanning());
				check(!Context.ManualStackScanRequested());
				check(!Context.IsInManuallyEmptyStack());
				Context.EnableManualStackScanning();
				VHeapInt& Cell = VHeapInt::FromInt64(Context, 999999);
				GVerseVMTestFixedGlobals->WeakCell.Set(&Cell);
				FCollectionCycleRequest CollectionCycleRequest = FHeap::RequestFreshCollectionCycle();
				if (FPlatformProcess::SupportsMultithreading())
				{
					while (!Context.ManualStackScanRequested())
					{
						Context.CheckForHandshake();
					}
					check(!CollectionCycleRequest.IsDone());
					check(GVerseVMTestFixedGlobals->WeakCell.Get(Context) == &Cell);
					Context.SetIsInManuallyEmptyStack(true);
					while (!CollectionCycleRequest.IsDone())
					{
						Context.CheckForHandshake();
					}

					// Because the `Get()` call above causes the cell to be marked, we need to request a new
					// GC cycle to get it unmarked and swept appropriately.
					FCollectionCycleRequest CollectionCycleRequest2 = FHeap::RequestFreshCollectionCycle();
					while (!CollectionCycleRequest2.IsDone())
					{
						Context.CheckForHandshake();
					}
				}
				else
				{
					Context.RelinquishAccess([CollectionCycleRequest](FIOContext Context) {
						CollectionCycleRequest.Wait(Context);
					});
				}
				check(!GVerseVMTestFixedGlobals->WeakCell.Get(Context));
			});

			// Now check that a fresh context won't have the manual stack scanning behavior.
			FRunningContext::Create([this](FRunningContext Context) {
				check(!Context.UsesManualStackScanning());
				check(!Context.ManualStackScanRequested());
				check(!Context.IsInManuallyEmptyStack());
				VHeapInt& Cell = VHeapInt::FromInt64(Context, 100);
				GVerseVMTestFixedGlobals->WeakCell.Set(&Cell);
				FCollectionCycleRequest CollectionCycleRequest = FHeap::RequestFreshCollectionCycle();
				if (FPlatformProcess::SupportsMultithreading())
				{
					while (!CollectionCycleRequest.IsDone())
					{
						Context.CheckForHandshake();
						check(!Context.ManualStackScanRequested());
					}
				}
				else
				{
					Context.RelinquishAccess([CollectionCycleRequest](FIOContext Context) {
						CollectionCycleRequest.Wait(Context);
					});
				}
				check(GVerseVMTestFixedGlobals->WeakCell.Get(Context) == &Cell);
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("External control", [this]() {
			FIOContext::Create([this](FIOContext Context) {
				FHeap::EnableExternalControl(Context);
			});

			// Check that the GC won't run unless we let it.
			FRunningContext::Create([this](FRunningContext Context) {
				uint64 ExpectedCycle = FHeap::GetSnapshot().CompletedCycleVersion;
				check(FHeap::IsExternallyControlled());
				GVerseVMTestFixedGlobals->WeakValue.Set(VHeapInt::FromInt64(Context, 666));
				for (unsigned Count = 10000000; Count--;)
				{
					VHeapInt::FromInt64(Context, Count);
					Context.CheckForHandshake();
				}
				check(FHeap::GetSnapshot().CompletedCycleVersion == ExpectedCycle);
				check(GVerseVMTestFixedGlobals->WeakValue.Get(Context));
			});

			// Check that the GC will run if we tell it to.
			FIOContext::Create([this](FIOContext Context) {
				// Run the GC twice to make sure that we clear the weak reference. Running it only once won't reliably clear it, since the GC could have enabled
				// marking before we WeakValue.Set() above. It could do that even before we ExternallySynchronouslyStartGC().
				for (unsigned Count = 2; Count--;)
				{
					FHeap::ExternallySynchronouslyStartGC(Context);

					// This lets us wait until the whole cycle is done, while the external control API only lets us wait until end of marking.
					FCollectionCycleRequest CycleRequest = FHeap::StartCollectingIfNotCollecting();

					while (!FHeap::IsGCTerminationPendingExternalSignal(Context))
						;
					FHeap::ExternallySynchronouslyTerminateGC(Context);

					CycleRequest.Wait(Context);
				}
			});

			FRunningContext::Create([this](FRunningContext Context) {
				check(!GVerseVMTestFixedGlobals->WeakValue.Get(Context));
			});

			// Check that it's possible to start the GC externally even if there's no other reason to do so.
			FIOContext::Create([this](FIOContext Context) {
				for (unsigned Count = 10; Count--;)
				{
					FHeap::ExternallySynchronouslyStartGC(Context);
					while (!FHeap::IsGCTerminationPendingExternalSignal(Context))
						;
					FHeap::ExternallySynchronouslyTerminateGC(Context);
				}
			});

			FHeap::DisableExternalControl();

			// Check that the GC now will run just fine.
			FRunningContext::Create([this](FRunningContext Context) {
				GVerseVMTestFixedGlobals->WeakValue.Set(VHeapInt::FromInt64(Context, 42));
			});
			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this](FRunningContext Context) {
				check(!GVerseVMTestFixedGlobals->WeakValue.Get(Context));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		if (FPlatformProcess::SupportsMultithreading())
		{
			It("GC quiescence", [this]() {
				FIOContext::Create([this](FIOContext Context) {
					// Force a GC to start. The possibilities should be:
					//
					// - The GC doesn't start because we somehow had a higher trigger than the amount of memory being allocated.
					//   Unlikely, but if true, then the loop below (the while (verse_heap_blah_blah...) loop) should fall through
					//   immediately, so the test passes.
					//
					// - The GC starts, finishes, and quiesces before we get to the loop below. Even more unlikely, but if so, the
					//   test will pass.
					//
					// - The GC starts, maybe even runs a few cycles, but does not finish. It'll keep running when we get to the
					//   loop below. Then the test is actually testing something.
					Context.AcquireAccess([this](FRunningContext Context) {
						for (unsigned Count = 1000000; Count--;)
						{
							VHeapInt::FromInt64(Context, Count);
							Context.CheckForHandshake();
						}
					});

					// Check for bugs where after a GC finishes, it either:
					//
					// - Quiesces while the new trigger is below new live, or
					// - Never quiesces.
					//
					// Since nobody is allocating anymore, we know it should quiesce after at most two cycles, and that once it
					// does, the trigger should be above live.
					//
					// Every decision below must be made on one mutually consistent set of values, so read them via
					// FHeap::GetSnapshot(). The final check uses the live-bytes value the GC quiesced with, not the
					// current counter, which concurrent allocators update lock-free.
					FHeap::FSnapshot Snapshot = FHeap::GetSnapshot();
					uint64 Cycle = Snapshot.CompletedCycleVersion;
					while (!Snapshot.IsGCQuiesced())
					{
						Snapshot = FHeap::GetSnapshot();
						check(Snapshot.CompletedCycleVersion <= Cycle + 2);
					}
					check(Snapshot.CompletedCycleVersion == 0
						  || Snapshot.LiveBytesAtLastQuiescence < Snapshot.LiveBytesTriggerThreshold);
				});
			});
		}

		auto ExternalControlWithANontrivialExternalHeapImpl = [this](bool bSetEmptyStack) {
			FRunningContext::Create([this, bSetEmptyStack](FRunningContext Context) {
				Context.RelinquishAccess([](FIOContext Context) {
					FHeap::EnableExternalControl(Context);
				});
				Context.EnableManualStackScanning();

				TMap<VCell*, const char*> CellsExpectedLive;
				TMap<VCell*, const char*> CellsExpectedDead;
				TSet<WTObject*> ObjectsExpectedLive;
				TSet<WTObject*> ObjectsExpectedDead;
				bool bExpectLive = true;

				auto AddCell = [&CellsExpectedLive, &CellsExpectedDead, &bExpectLive](auto* Cell, const char* Description) {
					if (bExpectLive)
					{
						CellsExpectedLive.Add(Cell, Description);
					}
					else
					{
						CellsExpectedDead.Add(Cell, Description);
					}
					GVerseVMTestGlobals->AddWeak(Cell);
					return Cell;
				};
				auto AddObject = [&ObjectsExpectedLive, &ObjectsExpectedDead, &bExpectLive](auto* Object) {
					if (bExpectLive)
					{
						ObjectsExpectedLive.Add(Object);
					}
					else
					{
						ObjectsExpectedDead.Add(Object);
					}
					return Object;
				};

				VMutableArray* MutableArray = AddCell(&VMutableArray::New(Context, 42, 42, EArrayType::VValue), "root Array");
				for (uint32 Index = MutableArray->Num(); Index--;)
				{
					WTArray* Array = AddObject(new WTArray());
					for (uint32 InnerIndex = 666; InnerIndex--;)
					{
						bExpectLive = (InnerIndex & 1) != 0;
						VMutableArray* InnerMutableArray = AddCell(&VMutableArray::New(Context, 10, 10, EArrayType::VValue), "inner Array");
						for (uint32 InnestIndex = InnerMutableArray->Num(); InnestIndex--;)
						{
							InnerMutableArray->SetValue(
								Context, InnestIndex, *AddCell(&VVerseVMTestWBox::New(Context, AddObject(new WTVBox(*AddCell(&VHeapInt::FromInt64(Context, Index + InnerIndex + InnestIndex), "heap int")))), "vbox wbox"));
						}
						if (bExpectLive)
						{
							Array->Stuff.Push(AddObject(new WTVBox(*InnerMutableArray)));
						}
					}
					bExpectLive = true;
					MutableArray->SetValue(Context, Index, *AddCell(&VVerseVMTestWBox::New(Context, Array), "array wbox"));
				}

				// Nothing should have been deleted yet.
				unsigned ErrorCount = 0;
				constexpr unsigned MaxErrorCountForReporting = 100;
				auto ReportError = [&ErrorCount, MaxErrorCountForReporting](const char* Prefix, const void* Ptr, const char* ErrorMessage) {
					ErrorCount++;
					if (ErrorCount <= MaxErrorCountForReporting)
					{
						ULANG_LOGF(Display, "%s: %p, %s\n", Prefix, Ptr, ErrorMessage);
					}
				};
				auto EndErrors = [&ErrorCount, MaxErrorCountForReporting]() {
					if (ErrorCount > MaxErrorCountForReporting)
					{
						ULANG_LOGF(Display, "%u additional errors\n", ErrorCount - MaxErrorCountForReporting);
					}
					check(!ErrorCount);
				};
				for (const auto& Entry : CellsExpectedLive)
				{
					if (!GVerseVMTestGlobals->ContainsWeak(Context, Entry.Key))
					{
						ReportError("Expected live but dead (before GC)", Entry.Key, Entry.Value);
					}
				}
				for (const auto& Entry : CellsExpectedDead)
				{
					if (!GVerseVMTestGlobals->ContainsWeak(Context, Entry.Key))
					{
						ReportError("Expected live but dead (in dead set, before GC)", Entry.Key, Entry.Value);
					}
				}
				EndErrors();

				// Note that in this test, we only run one collection cycle, and we don't wait for it to completely finish.
				//
				// This checks two properties of the Verse GC:
				//
				// - When under external control, the GC won't enable the barrier or really do anything until we call
				//   FHeap::ExternallySynchronouslyStartGC(). Therefore, we know we're getting a fresh collection
				//   cycle whenever we do that. So, no chance that the barrier caught any of the objects we will be expecting
				//   to see dead. Therefore, we can assert them to be dead after this one collection cycle.
				//
				// - When under external control, the GC will synchronously terminate when we call
				//   ExternallySynchronouslyTerminateGC(). The only way for that to not be the case is if there was any concurrent
				//   mutation activity that would have triggered the barrier, and this function will assert that this didn't
				//   happen. (Note that this means that the logic of these tests will have to change to use the TryTo variant,
				//   if the VM ever starts threads even in these BasicTests and those threads do mutation.) Therefore, weak
				//   pointers to objects we expect to be dead should report themselves as cleared after this the termination.
				//   The weak barrier ensures that this will be the case even if census hadn't finished.
				Context.RelinquishAccess([this, MutableArray, bSetEmptyStack](FIOContext Context) {
					if (bSetEmptyStack)
					{
						Context.SetIsInManuallyEmptyStack(true);
					}

					FHeap::ExternallySynchronouslyStartGC(Context);

					FMarkStack TmpMarkStack;
					TmpMarkStack.MarkNonNull(MutableArray);
					FHeap::AddExternalMarkStack(MoveTemp(TmpMarkStack));

					while (!FHeap::IsGCTerminationPendingExternalSignal(Context) || !WTCanTerminate())
					{
						if (!bSetEmptyStack)
						{
							Context.ClearManualStackScanRequest();
						}

						while (WTObject* Object = WTPop())
						{
							Object->MarkReferencedObjects();
						}

						WTDonateToVerse();
					}

					FHeap::ExternallySynchronouslyTerminateGC(Context);

					if (bSetEmptyStack)
					{
						Context.SetIsInManuallyEmptyStack(false);
					}
				});

				ErrorCount = 0;
				for (const auto& Entry : CellsExpectedLive)
				{
					if (!GVerseVMTestGlobals->ContainsWeak(Context, Entry.Key))
					{
						ReportError("Expected live but dead (after GC)", Entry.Key, Entry.Value);
					}
				}
				for (const auto& Entry : CellsExpectedDead)
				{
					if (GVerseVMTestGlobals->ContainsWeak(Context, Entry.Key))
					{
						ReportError("Expected dead but live (after GC)", Entry.Key, Entry.Value);
					}
				}
				EndErrors();
				for (WTObject* Object : ObjectsExpectedLive)
				{
					check(WTMarked.Contains(Object));
				}
				for (WTObject* Object : ObjectsExpectedDead)
				{
					check(!WTMarked.Contains(Object));
				}

				check(WTVMarkStack.IsEmpty());
				WTMarked.Empty();
				check(WTMarkStack.IsEmpty());
				for (WTObject* Object : WTAll)
				{
					delete Object;
				}
				WTAll.Empty();
			});

			FHeap::DisableExternalControl();
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		};

		It("External control with a nontrivial external heap", [this, &ExternalControlWithANontrivialExternalHeapImpl]() {
			ExternalControlWithANontrivialExternalHeapImpl(false);
		});

		It("External control with a nontrivial external heap and setting empty stack", [this, &ExternalControlWithANontrivialExternalHeapImpl]() {
			ExternalControlWithANontrivialExternalHeapImpl(true);
		});

		It("External control with incremental marking", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				Context.RelinquishAccess([this](FIOContext Context) {
					FHeap::EnableExternalControl(Context);
				});
				Context.EnableManualStackScanning();

				VMutableArray& InternalCell = VMutableArray::New(Context);
				GVerseVMTestGlobals->AddWeak(&InternalCell);

				VHeapInt& ExternalInt = VHeapInt::FromInt64(Context, 3);
				GVerseVMTestGlobals->AddWeak(&ExternalInt);
				VArray& ExternalCell = VArray::New(Context, {ExternalInt});
				GVerseVMTestGlobals->AddWeak(&ExternalCell);
				WTVBox* ExternalObject = new WTVBox(ExternalCell);

				check(GVerseVMTestGlobals->ContainsWeak(Context, &InternalCell));
				check(GVerseVMTestGlobals->ContainsWeak(Context, &ExternalInt));
				check(GVerseVMTestGlobals->ContainsWeak(Context, &ExternalCell));

				// Start a cycle and let the Verse GC finish marking everything visible to it.
				Context.RelinquishAccess([this, &InternalCell](FIOContext Context) {
					Context.SetIsInManuallyEmptyStack(true);

					FHeap::ExternallySynchronouslyStartGC(Context);

					FMarkStack TmpMarkStack;
					TmpMarkStack.MarkNonNull(&InternalCell);
					FHeap::AddExternalMarkStack(MoveTemp(TmpMarkStack));

					while (!FHeap::IsGCTerminationPendingExternalSignal(Context))
					{
					}

					Context.SetIsInManuallyEmptyStack(false);
				});

				// Grab an unmarked VCell via a not-yet-marked part of the external heap and write it into the internal heap.
				// The write barrier marks this value, so it will not make it into the external mark stack later.
				InternalCell.AddValue(Context, ExternalObject->Value.Get());

				// Resume incremental marking and terminate the cycle.
				FHeap::ResumeIncrementalExternalMarking();
				Context.RelinquishAccess([this, ExternalObject](FIOContext Context) {
					Context.SetIsInManuallyEmptyStack(true);

					WTMark(ExternalObject);

					while (!FHeap::IsGCTerminationPendingExternalSignal(Context) || !WTCanTerminate())
					{
						while (WTObject* Object = WTPop())
						{
							Object->MarkReferencedObjects();
						}

						WTDonateToVerse();
					}

					FHeap::ExternallySynchronouslyTerminateGC(Context);

					Context.SetIsInManuallyEmptyStack(false);
				});

				check(GVerseVMTestGlobals->ContainsWeak(Context, &InternalCell));

				// Cells originally only reachable via the external heap must survive.
				check(GVerseVMTestGlobals->ContainsWeak(Context, &ExternalInt));
				check(GVerseVMTestGlobals->ContainsWeak(Context, &ExternalCell));

				WTMarked.Empty();
				for (WTObject* Object : WTAll)
				{
					delete Object;
				}
				WTAll.Empty();
			});

			FHeap::DisableExternalControl();
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});
	});

	Describe("Low level memory tracking", [this]() {
		It("Heap allocations are tracked by the low level memory tracker", [this]() {
			auto GetLibpasAllocatedBytes = [this]() -> int64 {
				// Do a garbage-collection pass to ensure that we aren't counting garbage in our allocation sizes.
				FIOContext::Create([this](FIOContext Context) {
					FHeap::RequestFreshCollectionCycle().Wait(Context);
				});

				// Update the libpas statistics in LLM.
				FLowLevelMemTracker::Get().Tick();

				// Query the newly-updated LLM stats.
				return FLowLevelMemTracker::Get().GetTagAmountForTracker(ELLMTracker::Default, LLM_TAG_NAME(Libpas), ELLMTagSet::None, UE::LLM::ESizeParams::ReportCurrent);
			};

			const int64 BaselineBytes = GetLibpasAllocatedBytes();

			// Allocate a bunch of ints onto the heap.
			VArray* MyInts = nullptr;
			static constexpr int NumAllocations = 100'000;
			FRunningContext::Create([this, &MyInts](FRunningContext Context) {
				MyInts = &VArray::New(Context, NumAllocations, [&Context](int32 Value) -> VValue {
					return VHeapInt::FromInt64(Context, Value);
				});
				GVerseVMTestGlobals->AddStrong(Context, MyInts);
			});

			// Each VHeapInt should have consumed 32 bytes. However, allocations are made in big blocks, so allow for a bit of slack.
			const int64 PostAllocationBytes = GetLibpasAllocatedBytes();
			const int64 ExpectedBytes = (BaselineBytes + (32 * NumAllocations * 95 / 100));
			check(PostAllocationBytes >= ExpectedBytes);

			// Free our integer array.
			GVerseVMTestGlobals->RemoveStrong(MyInts);
			MyInts = nullptr;

			// The allocated space should be gone. Again, allow for some wiggle room, although in practice it does seem to clear out.
			int64 PostResetBytes = GetLibpasAllocatedBytes();
			check(PostResetBytes <= (BaselineBytes + 10'000));
		});
	});

	Describe("FHeap::OwnsAddress", [this]() {
		It("Make sure it works", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VRef& Var = VRef::New(Context);
				check(FHeap::OwnsAddress(&Var));
				int Local = 42;
				check(!FHeap::OwnsAddress(&Local));
			});
		});

		It("Make sure it works within a transaction", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VRef& Var = VRef::New(Context);
				AutoRTFM::Transact([&Var] {
					check(FHeap::OwnsAddress(&Var));
					int Local = 42;
					check(!FHeap::OwnsAddress(&Local));
				});
			});
		});
	});

	Describe("Basic unique string tests", [this]() {
		It("The string pool should vend unique strings", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				static constexpr int32 NumRepeats = 1000;
				const TArray<FUtf8StringView> Strings{"StringA", "StringB", "StringC", "StringD"};
				for (FUtf8StringView CurrentString : Strings)
				{
					VUniqueString::New(Context, CurrentString);
				}

				static constexpr char TestStringText[] = "A test string.";
				const VUniqueString& TestString = VUniqueString::New(Context, TestStringText);
				for (int32 Count = 0; Count < NumRepeats; ++Count)
				{
					VUniqueString::New(Context, TestStringText);
				}
				const VUniqueString& TestStringLookup = VUniqueString::New(Context, TestStringText);
				TestTrue("The interned string contents actually match", TestStringLookup.Equals(TestStringText));
				TestTrue("An interned string returned", &TestString == &TestStringLookup);
			});
		});

		It("Vending an empty unique string should succeed", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				static constexpr int32 NumRepeats = 1000;
				static constexpr char TestStringText[] = "";
				const VUniqueString& TestString = VUniqueString::New(Context, TestStringText);
				for (int32 Count = 0; Count < NumRepeats; ++Count)
				{
					const VUniqueString& TmpString = VUniqueString::New(Context, TestStringText);
					TestTrue("Check that vending empty strings just returns the same one", &TmpString == &TestString);
				}
				const VUniqueString& TestStringLookup = VUniqueString::New(Context, TestStringText);
				TestTrue("Check that the empty string matches", TestStringLookup.Equals(TestStringText));
				TestTrue("Check that we aren't creating duplicate empty unique strings", &TestString == &TestStringLookup);
			});
		});

		It("Vending sets of unique strings should work", [this]() FORCENOINLINE {
			FRunningContext::Create([this](FRunningContext Context) FORCENOINLINE {
				static constexpr int32 NumRepeats = 1000;
				const TArray<FUtf8StringView> Strings{"StringA", "StringB", "StringC", "StringD"};
				TArray<VUniqueString*> UniqueStrings;
				for (const FUtf8StringView& String : Strings)
				{
					UniqueStrings.Add(&VUniqueString::New(Context, String));
				}

				// This should still yield the same set even though the strings are in a different order.
				TArray<VUniqueString*> ReorderedUniqueStrings;
				ReorderedUniqueStrings.Add(&VUniqueString::New(Context, "StringB"));
				ReorderedUniqueStrings.Add(&VUniqueString::New(Context, "StringA"));
				ReorderedUniqueStrings.Add(&VUniqueString::New(Context, "StringD"));
				ReorderedUniqueStrings.Add(&VUniqueString::New(Context, "StringC"));
				const VUniqueStringSet& UniqueStringSetLookup = VUniqueStringSet::New(Context, ReorderedUniqueStrings);

				for (int32 Count = 0; Count < NumRepeats; ++Count)
				{
					VUniqueStringSet& UniqueStringSet = VUniqueStringSet::New(Context, UniqueStrings);

					TArray<FUtf8StringView> TmpStrings;
					TmpStrings.Reserve(Strings.Num());
					for (const TWriteBarrier<VUniqueString>& String : UniqueStringSet.GetStrings())
					{
						TmpStrings.Add(String->AsStringView());
					}

					TestTrue("Check that the unique string sets are matched in size", TmpStrings.Num() == Strings.Num());
					for (const FUtf8StringView& String : TmpStrings)
					{
						TestTrue("Check that the unique string sets actually have the same strings", Strings.Contains(String));
					}

					TestTrue("Check that we aren't creating duplicate unique string sets", &UniqueStringSet == &UniqueStringSetLookup);
				}

				// Make sure that unique string subsets don't compare to be equal either.
				TArray<VUniqueString*> Subset;
				Subset.Add(&VUniqueString::New(Context, "StringB"));
				Subset.Add(&VUniqueString::New(Context, "StringC"));
				Subset.Add(&VUniqueString::New(Context, "StringD"));
				const VUniqueStringSet& UniqueStringSubSetLookup = VUniqueStringSet::New(Context, Subset);
				TestFalse("Check that a unique string subset isn't the same as its superset", &UniqueStringSubSetLookup == &UniqueStringSetLookup);
			});
		});
	});

	Describe("VMap Sanity (Immutable and Mutable)", [this]() {
		It("All specified types should work as keys", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				struct VMapBaseInternalKeyFuncs : TDefaultMapKeyFuncs<TWriteBarrier<VValue>, TWriteBarrier<VValue>, false>
				{
					static FORCEINLINE bool Matches(KeyInitType A, KeyInitType B)
					{
						ECompares Cmp = VValue::Equal(FAllocationContext(FRunningContextPromise()), A.Get(), B.Get(), [](VValue Left, VValue Right) {
							checkSlow(!Left.IsPlaceholder());
							checkSlow(!Right.IsPlaceholder());
						});
						return Cmp == ECompares::Eq;
					}

					static FORCEINLINE bool Matches(KeyInitType A, VValue B)
					{
						ECompares Cmp = VValue::Equal(FAllocationContext(FRunningContextPromise()), A.Get(), B, [](VValue Left, VValue Right) {
							checkSlow(!Left.IsPlaceholder());
							checkSlow(!Right.IsPlaceholder());
						});
						return Cmp == ECompares::Eq;
					}

					COREUOBJECT_API static uint32 GetKeyHash(KeyInitType Key) { return GetTypeHash(Key); }
					COREUOBJECT_API static uint32 GetKeyHash(VValue Key) { return GetTypeHash(Key); }
				};

				using VMapBaseInternal = TMap<TWriteBarrier<VValue>, TWriteBarrier<VValue>, FDefaultSetAllocator, VMapBaseInternalKeyFuncs>;
				VMapBaseInternal Expected;

				// The following types can be used as keys:
				// logic
				TWriteBarrier<VValue> Logic;
				Logic.Set(Context, VValue(GlobalFalse()));
				Expected.Add(Logic, Logic);

				// int
				TWriteBarrier<VValue> Int32;
				Int32.Set(Context, VValue(VInt(int32(INT32_MAX))));
				Expected.Add(Int32, Int32);

				TWriteBarrier<VValue> Int64;
				Int64.Set(Context, VValue(VInt(Context, int64(INT64_MAX))));
				Expected.Add(Int64, Int64);

				// float
				TWriteBarrier<VValue> Float;
				Float.Set(Context, VValue(VFloat(double(100.00))));
				Expected.Add(Float, Float);

				// rational
				TWriteBarrier<VValue> Rational;
				Rational.Set(Context, VRational::New(Context, VInt(INT32_MAX), VInt(INT32_MAX)));
				Expected.Add(Rational, Rational);

				// TODO: char
				// string
				TWriteBarrier<VValue> String;
				String.Set(Context, VValue(VArray::New(Context, FUtf8StringView("TestString"))));
				Expected.Add(String, String);

				// TODO: enum
				// TODO: class

				// option
				TWriteBarrier<VValue> Option;
				Option.Set(Context, VValue(VOption::New(Context, VValue(VArray::New(Context, FUtf8StringView("TestString"))))));
				Expected.Add(Option, Option);

				// mutable array
				TArray<VValue> StringValues{
					VValue(VArray::New(Context, FUtf8StringView("One"))),
					VValue(VArray::New(Context, FUtf8StringView("Two"))),
					VValue(VArray::New(Context, FUtf8StringView("Three"))),
					VValue(VArray::New(Context, FUtf8StringView("Four"))),
					VValue(VArray::New(Context, FUtf8StringView("Five")))};

				VMutableArray& MutableArrayVal = VMutableArray::New(Context);
				for (int i = 0; i < StringValues.Num(); ++i)
				{
					MutableArrayVal.AddValue(Context, StringValues[i]);
				}
				TWriteBarrier<VValue> MutableArray(Context, VValue(MutableArrayVal));
				Expected.Add(MutableArray, MutableArray);

				// array
				VArray& ArrayVal = VArray::New(Context, StringValues.Num(), [](int32 Index) { return VValue(VInt(Index)); });
				TWriteBarrier<VValue> Array(Context, VValue(ArrayVal));
				Expected.Add(Array, Array);

				// mutable map
				VMapBase& MutableMapVal = VMapBase::New<VMutableMap>(Context, StringValues.Num());
				for (int i = 0; i < StringValues.Num(); ++i)
				{
					MutableMapVal.Add(Context, StringValues[i], ArrayVal.GetValue(i));
				}
				TWriteBarrier<VValue> MutableMap(Context, VValue(MutableMapVal));
				Expected.Add(MutableMap, MutableMap);

				// map
				VMapBase& MapVal = VMapBase::New<VMap>(Context, StringValues.Num(), [&StringValues, &ArrayVal](uint32 Index) {
					return TPair<VValue, VValue>(StringValues[Index], ArrayVal.GetValue(Index));
				});

				TWriteBarrier<VValue> Map(Context, VValue(MapVal));
				Expected.Add(Map, Map);

				VMapBase& TestMap = VMapBase::New<VMutableMap>(Context, 10);
				for (auto ExpectedIt = Expected.CreateIterator(); ExpectedIt; ++ExpectedIt)
				{
					TestMap.Add(Context, ExpectedIt.Key().Get(), ExpectedIt.Value().Get());
					check(TestMap.Find(Context, ExpectedIt.Key().Get()));
					check(ECompares::Eq == VValue::Equal(Context, TestMap.Find(Context, ExpectedIt.Key().Get()), ExpectedIt.Value().Get(), [](VValue Left, VValue Right) {
						check(!Left.IsPlaceholder());
						check(!Right.IsPlaceholder());
					}));
				}
				check(TestMap.Num() == Expected.Num());
			});
		});
	});

	Describe("VMap placeholders", [this]() {
		It("Find should not return a resolved placeholder", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VPlaceholder& Placeholder = VPlaceholder::New(Context, 0);
				Placeholder.SetValue(Context, VValue(VInt(42)));
				check(Placeholder.HasValue());

				VValue Key = VValue(VUniqueString::New(Context, "Key"));
				VMapBase& Map = VMapBase::New<VMutableMap>(Context, 1);
				Map.Add(Context, Key, VValue::Placeholder(Placeholder));

				VValue Found = Map.Find(Context, Key);
				TestFalse("Find returned a placeholder", Found.IsPlaceholder());
				TestTrue("Find returned the resolved value", Found.IsInt32() && Found.AsInt32() == 42);
			});
		});
	});

	Describe("VMap Construction order", [this]() {
		It("Map construction spec dictates that the 4th insertion should completely negate the second insertion on construction only.  On add, the 4th should overwrite the 2nd, but not change order.", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VValue Keys[] = {VValue(VUniqueString::New(Context, "A")),
					VValue(VUniqueString::New(Context, "B")),
					VValue(VUniqueString::New(Context, "C")),
					VValue(VUniqueString::New(Context, "B"))};
				VValue Vals[] = {VValue(VInt(1)),
					VValue(VInt(2)),
					VValue(VInt(3)),
					VValue(VInt(4))};

				VMapBase& Map0 = VMapBase::New<VMutableMap>(Context, 4, [&Context, &Keys, &Vals](int32 Index) {
					return TPair<VValue, VValue>(Keys[Index], Vals[Index]);
				});

				VMapBase& Map1 = VMapBase::New<VMutableMap>(Context, 4);

				Map1.Add(Context, Keys[0], Vals[0]);
				Map1.Add(Context, Keys[1], Vals[1]);
				Map1.Add(Context, Keys[2], Vals[2]);
				Map1.Add(Context, Keys[3], Vals[3]);

				check(Map0.Num() == 3);
				check(Map1.Num() == 3);

				VMapBase::SequenceType* Seq0 = Map0.GetSequenceTable();
				VMapBase::PairType* PT0 = Map0.GetPairTable();

				VMapBase::SequenceType* Seq1 = Map1.GetSequenceTable();
				VMapBase::PairType* PT1 = Map1.GetPairTable();

				check(PT0[Seq0[0]].Key.Get() == Keys[0]);
				check(PT0[Seq0[1]].Key.Get() == Keys[2]);
				check(PT0[Seq0[2]].Key.Get() == Keys[3]);

				check(PT0[Seq0[0]].Value.Get() == Vals[0]);
				check(PT0[Seq0[1]].Value.Get() == Vals[2]);
				check(PT0[Seq0[2]].Value.Get() == Vals[3]);

				check(PT1[Seq1[0]].Key.Get() == Keys[0]);
				check(PT1[Seq1[1]].Key.Get() == Keys[1]);
				check(PT1[Seq1[2]].Key.Get() == Keys[2]);

				check(PT1[Seq1[0]].Value.Get() == Vals[0]);
				check(PT1[Seq1[1]].Value.Get() == Vals[3]);
				check(PT1[Seq1[2]].Value.Get() == Vals[2]);
			});
		});
	});

	Describe("VMap Array Key Deep Value", [this]() {
		It("Different arrays that contain the same data VValue::Equal() should return true, and should be identical as keys in a map", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VMapBase& Map = VMapBase::New<VMutableMap>(Context, 2);

				VMutableArray& Arr0 = VMutableArray::New(Context, 3, [](int32 Index) {
					return VValue(VInt(Index));
				});

				VMutableArray& Arr1 = VMutableArray::New(Context, 3, [](int32 Index) {
					return VValue(VInt(Index));
				});

				VValue Arr0Val = VValue(Arr0);
				VValue Arr1Val = VValue(Arr1);

				check(ECompares::Eq == VValue::Equal(Context, Arr0Val, Arr1Val, [](VValue Left, VValue Right) {}));

				Map.Add(Context, Arr0Val, VValue(VInt(42)));
				VValue FindVal = Map.Find(Context, Arr1);
				check(ECompares::Eq == VValue::Equal(Context, FindVal, VValue(VInt(42)), [](VValue Left, VValue Right) {}));

				Map.Add(Context, Arr1Val, VValue(VInt(666)));
				check(Map.Num() == 1);

				VValue Res0 = Map.Find(Context, Arr0);
				VValue Res1 = Map.Find(Context, Arr1);
				check(ECompares::Eq == VValue::Equal(Context, Res0, Res1, [](VValue Left, VValue Right) {}));
				check(ECompares::Eq == VValue::Equal(Context, Res0, VValue(VInt(666)), [](VValue Left, VValue Right) {}));
			});
		});
	});

	Describe("TransparentRef", [&] {
		It("Strong references through transparent refs survive", [this]() {
			VHeapInt* HeapInt = nullptr;

			FRunningContext::Create([&](FRunningContext Context) {
				HeapInt = &VHeapInt::FromInt64(Context, 42);
				VRef& Ref = VRef::New(Context);
				Ref.SetNonTransactionally(Context, *HeapInt);
				VMutableArray& MutableArray = VMutableArray::New(Context, {VValue::TransparentRef(Ref)});
				GVerseVMTestGlobals->AddStrong(Context, &MutableArray);
				GVerseVMTestGlobals->AddWeak(HeapInt);
			});

			FIOContext::Create([&](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([&](FRunningContext Context) {
				check(GVerseVMTestGlobals->ContainsWeak(Context, HeapInt));
			});

			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});
	});

	Describe("Melt sanity", [this]() {
		It("All immutable types should succeed Melt()", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				const uint32 NumValues = 5;

				// array
				VValue Array(VArray::New(Context, NumValues, [](int32 Index) {
					return VValue(VInt(Index));
				}));
				VValue MeltedArray = VValue::Melt(Context, Array);
				check(MeltedArray.IsCellOfType<VMutableArray>());
				check(ECompares::Eq == VValue::Equal(Context, Array, MeltedArray, [](VValue Left, VValue Right) {}));

				// map
				VValue Map(VMapBase::New<VMap>(Context, NumValues, [](int32 Index) {
					return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VInt(Index * 10)));
				}));
				VValue MeltedMap = VValue::Melt(Context, Map);
				check(MeltedMap.IsCellOfType<VMutableMap>());
				check(ECompares::Eq == VValue::Equal(Context, Map, MeltedMap, [](VValue Left, VValue Right) {}));
			});
		});
	});

	Describe("Freeze sanity", [this]() {
		It("All mutable types should succeed Freeze()", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				const uint32 NumValues = 5;

				// array
				VValue MutableArray(VMutableArray::New(Context, NumValues, [](int32 Index) {
					return VValue(VInt(Index));
				}));
				FOpResult FrozenArray = VValue::Freeze(Context, MutableArray, nullptr);
				check(FrozenArray.IsReturn());
				check(FrozenArray.Value.IsCellOfType<VArray>());
				check(ECompares::Eq == VValue::Equal(Context, MutableArray, FrozenArray.Value, [](VValue Left, VValue Right) {}));

				// map
				VValue MutableMap(VMapBase::New<VMutableMap>(Context, NumValues, [](int32 Index) {
					return TPair<VValue, VValue>(VValue(VInt(Index)), VValue(VInt(Index * 10)));
				}));
				FOpResult FrozenMap = VValue::Freeze(Context, MutableMap, nullptr);
				check(FrozenMap.IsReturn());
				check(FrozenMap.Value.IsCellOfType<VMap>());
				check(ECompares::Eq == VValue::Equal(Context, MutableMap, FrozenMap.Value, [](VValue Left, VValue Right) {}));
			});
		});
	});

	Describe("emergent type should mark its shape", [this]() {
		It("should not be a UAF", [this]() {
			uint32 Num = 1000;

			TArray<VEmergentType*> EmergentTypes;

			FRunningContext::Create([&](FRunningContext Context) {
				for (uint32 I = 0; I < Num; ++I)
				{
					VShape::FieldsMap Fields;
					Fields.Reserve(I);
					for (uint32 J = 0; J < I; ++J)
					{
						auto Str = StringCast<UTF8CHAR>(*FString::Printf(TEXT("%d"), J));
						Fields.Add(TWriteBarrier<VUniqueString>(Context, VUniqueString::New(Context, Str)), VShape::VEntry::Offset());
					}

					VShape* Shape = VShape::New(Context, MoveTemp(Fields));
					EmergentTypes.Add(VEmergentType::New(Context, Shape, VTrivialType::Singleton.Get(), &VArray::StaticCppClassInfo));
					GVerseVMTestGlobals->AddStrong(Context, EmergentTypes.Last());
				}
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			// Allocate some temp things to splat over anything already allocated in a UAF.
			FRunningContext::Create([&](FRunningContext Context) {
				for (uint32 I = 0; I < Num; ++I)
				{
					VShape::FieldsMap Fields;
					for (uint32 J = 0; J < 2; ++J)
					{
						auto Str = StringCast<UTF8CHAR>(*FString::Printf(TEXT("%d"), J));
						Fields.Add(TWriteBarrier<VUniqueString>(Context, VUniqueString::New(Context, Str)), VShape::VEntry::Offset());
					}

					VShape::New(Context, MoveTemp(Fields));
				}
			});

			FIOContext::Create([this](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			FRunningContext::Create([&](FRunningContext Context) {
				for (uint32 I = 0; I < Num; ++I)
				{
					VEmergentType* EmergentType = EmergentTypes[I];
					VShape* Shape = EmergentType->Shape.Get();
					check(Shape->GetNumFields() == I);
				}
			});
		});
	});

	Describe("Objects should mark their outgoing references", [this]() FORCENOINLINE {
		It("Test to make sure that we do not have UAFs", [this]() FORCENOINLINE {
			VObject* Object = nullptr;
			static constexpr uint64 NumFields = 10000;
			FRunningContext::Create([this, &Object](FRunningContext Context) {
				VProgram& Program = VProgram::New(Context, 0);
				VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, ""), VUniqueString::New(Context, ""), 0);

				/*
				 * Test making a basic class without inheritance.
				 * Equivalent to the following Verse pseudo-code:
				 * `c1 := class {var Field_1:string, var Field_2:string, ... }`
				 * `O:c1 = c1{Field_1 := "test", ...}`
				 */
				TArray<VArchetype::VEntry> Entries;
				Entries.Reserve(NumFields);
				for (uint64 Index = 0; Index < NumFields; ++Index)
				{
					const FString FieldName = FString::Printf(TEXT("(c1:)Field_%lld"), Index);
					auto ConvField = StringCast<UTF8CHAR>(*FieldName);
					const FUtf8StringView FieldNameView{ConvField.Get()};

					Entries.Add(VArchetype::VEntry::Field(Context, VUniqueString::New(Context, FieldNameView), VValue()));
				}

				VProcedure* Constructor;
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					Constructor = &Emitter.MakeProcedure(Context);
				}

				VProcedure* Blocks = nullptr;
				if (!CVarUObjectLeniency.GetValueOnAnyThread())
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					Blocks = &Emitter.MakeProcedure(Context);
				}

				VArchetype& NewArchetype = VArchetype::New(Context, VValue(), Entries);
				VClass& NewClass = VClass::New(
					Context,
					&Package,
					&VArray::New(Context, ""),
					&VArray::New(Context, "c1"),
					nullptr,
					nullptr,
					VValue(),
					false,
					VClass::EKind::Class,
					VClass::EFlags::None,
					VClass::EExtraFlags::None,
					{},
					NewArchetype,
					*Constructor,
					Blocks);

				VObject& NewObject = NewClass.NewVObject(Context, NewClass.GetArchetype());
				for (uint64 Index = 0; Index < NumFields; ++Index)
				{
					const FString FieldName = FString::Printf(TEXT("(c1:)Field_%lld"), Index);
					auto ConvField = StringCast<UTF8CHAR>(*FieldName);
					const FUtf8StringView FieldNameView{ConvField.Get()};

					const FString StringValue = FString::Printf(TEXT("(c1:)Test_%lld"), Index);
					auto ConvString = StringCast<UTF8CHAR>(*StringValue);
					const FUtf8StringView StringValueView{ConvString.Get()};

					VRef& Var = VRef::New(Context);
					Var.SetNonTransactionally(Context, VArray::New(Context, StringValueView));
					NewObject.SetField(Context, VUniqueString::New(Context, FieldNameView), Var);
				}

				GVerseVMTestGlobals->AddStrong(Context, &NewObject);
				Object = &NewObject;
			});

			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			// Because a GC sweep just sets some bits and doesn't actually call `free` on the memory itself right away,
			// we try to force the situation by allocating a ton of new strings.
			FRunningContext::Create([this, &Object](FRunningContext Context) {
				VProgram& Program = VProgram::New(Context, 0);
				VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, ""), VUniqueString::New(Context, ""), 0);
				TArray<VArchetype::VEntry> Entries;
				Entries.Reserve(NumFields);
				for (uint64 Index = 0; Index < NumFields; ++Index)
				{
					const FString FieldName = FString::Printf(TEXT("(c1:)Field_%lld"), Index);
					auto Conv = StringCast<UTF8CHAR>(*FieldName);
					const FUtf8StringView FieldNameView{Conv.Get()};

					Entries.Add(VArchetype::VEntry::Field(Context, VUniqueString::New(Context, FieldNameView), VValue()));
				}

				VProcedure* Constructor;
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					Constructor = &Emitter.MakeProcedure(Context);
				}

				VProcedure* Blocks = nullptr;
				if (!CVarUObjectLeniency.GetValueOnAnyThread())
				{
					FEmptyLocationOpEmitter Emitter(Context, 0, 0);
					Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));

					Blocks = &Emitter.MakeProcedure(Context);
				}

				VArchetype& NewArchetype = VArchetype::New(Context, VValue(), Entries);
				VClass& NewClass = VClass::New(
					Context,
					&Package,
					&VArray::New(Context, ""),
					&VArray::New(Context, "c1"),
					nullptr,
					nullptr,
					VValue(),
					false,
					VClass::EKind::Class,
					VClass::EFlags::None,
					VClass::EExtraFlags::None,
					{},
					NewArchetype,
					*Constructor,
					Blocks);

				VObject& NewObject = NewClass.NewVObject(Context, NewClass.GetArchetype());
				for (uint64 Index = 0; Index < NumFields; ++Index)
				{
					const FString FieldName = FString::Printf(TEXT("(c1:)Field_%lld"), Index);
					auto Conv = StringCast<UTF8CHAR>(*FieldName);
					const FUtf8StringView FieldNameView{Conv.Get()};

					const FString StringValue = FString::Printf(TEXT("(c1:)TestAllocation_%lld"), Index);
					auto ConvString = StringCast<UTF8CHAR>(*StringValue);
					const FUtf8StringView StringValueView{ConvString.Get()};

					VRef& Var = VRef::New(Context);
					Var.SetNonTransactionally(Context, VArray::New(Context, StringValueView));
					NewObject.SetField(Context, VUniqueString::New(Context, FieldNameView), Var);
				}
			});

			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});

			static constexpr uint32 NumIterations = 100;
			FRunningContext::Create([this, &Object](FRunningContext Context) {
				for (uint32 I = 0; I < NumIterations; ++I)
				{
					for (uint64 Index = 0; Index < NumFields; ++Index)
					{
						const FString FieldName = FString::Printf(TEXT("(c1:)Field_%lld"), Index);
						auto ConvField = StringCast<UTF8CHAR>(*FieldName);
						const FUtf8StringView FieldNameView{ConvField.Get()};

						const FString StringValue = FString::Printf(TEXT("(c1:)Test_%lld"), Index);
						auto ConvString = StringCast<UTF8CHAR>(*StringValue);
						const FUtf8StringView StringValueView{ConvString.Get()};

						FOpResult Result = Object->LoadField(Context, VUniqueString::New(Context, FieldNameView));
						TestTrue("Mutable fields can be returned", Result.IsReturn());
						TestTrue("Mutable fields are refs", Result.Value.IsCellOfType<VRef>());
						VValue Value = Result.Value.StaticCast<VRef>().Get(Context);
						TestTrue("Loading a field should work", Value.IsCellOfType<VArray>() && Value.StaticCast<VArray>().Equals(StringValueView));
					}
				}
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});
	});

	Describe("VWeakCellMap tests", [this]() {
		It("Basic map workflow and native memory management", [this]() {
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			size_t OldLiveNativeBytes = FHeap::GetLiveNativeBytes();
			FRunningContext::Create([this, OldLiveNativeBytes](FRunningContext Context) {
				VWeakCellMap& Map = VWeakCellMap::New(Context);
				VHeapInt& MyInt = VHeapInt::FromInt64(Context, 42);
				VHeapInt& MyOtherInt = VHeapInt::FromInt64(Context, 666);
				check(!Map.Find(Context, &MyInt));
				check(!Map.Find(Context, &MyOtherInt));
				check(!Map.HasWeakMappings());
				check(!MyInt.HasWeakMappings());
				check(!MyOtherInt.HasWeakMappings());
				Map.Add(Context, &MyInt, &MyOtherInt);
				check(FHeap::GetLiveNativeBytes() > OldLiveNativeBytes);
				check(Map.Find(Context, &MyInt) == &MyOtherInt);
				check(!Map.Find(Context, &MyOtherInt));
				check(!Map.HasWeakMappings());
				check(MyInt.HasWeakMappings());
				check(!MyOtherInt.HasWeakMappings());
				Map.Remove(&MyInt);
				check(!Map.Find(Context, &MyInt));
				check(!Map.Find(Context, &MyOtherInt));
				check(!Map.HasWeakMappings());
				check(!MyInt.HasWeakMappings());
				check(!MyOtherInt.HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			check(FHeap::GetLiveNativeBytes() == OldLiveNativeBytes);
		});

		It("Map with live key keeps value alive", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddStrong(Context, Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddStrong(Context, MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddWeak(MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(!MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(GVerseVMTestGlobals->ContainsWeak(Context, MyOtherInt));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Map with dead key does not keep the value alive", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddStrong(Context, Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddWeak(MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!Map->HasWeakMappings());
				check(Map->IsEmpty());
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyOtherInt));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Dead map with live key does not linger in the weak key map or keep the value alive", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddWeak(Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddStrong(Context, MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddWeak(MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!MyInt->HasWeakMappings());
				check(!GVerseVMTestGlobals->ContainsWeak(Context, Map));
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyOtherInt));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Dead map and key with dead value works OK", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddWeak(Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddWeak(MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!GVerseVMTestGlobals->ContainsWeak(Context, Map));
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyOtherInt));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Dead map and key with live value works OK", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddWeak(Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddStrong(Context, MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!GVerseVMTestGlobals->ContainsWeak(Context, Map));
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				check(!MyOtherInt->HasWeakMappings());
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Map with dead key and live value does not keep the entry alive", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddStrong(Context, Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddWeak(MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddStrong(Context, MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!Map->HasWeakMappings());
				check(Map->IsEmpty());
				check(!GVerseVMTestGlobals->ContainsWeak(Context, MyInt));
				check(!MyOtherInt->HasWeakMappings());
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});

		It("Dead map with live key and value does not linger in the weak key map", [this]() {
			VWeakCellMap* Map = nullptr;
			VHeapInt* MyInt = nullptr;
			VHeapInt* MyOtherInt = nullptr;
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				Map = &VWeakCellMap::New(Context);
				GVerseVMTestGlobals->AddWeak(Map);
				MyInt = &VHeapInt::FromInt64(Context, 42);
				GVerseVMTestGlobals->AddStrong(Context, MyInt);
				MyOtherInt = &VHeapInt::FromInt64(Context, 666);
				GVerseVMTestGlobals->AddStrong(Context, MyOtherInt);
				check(!Map->Find(Context, MyInt));
				check(!Map->Find(Context, MyOtherInt));
				Map->Add(Context, MyInt, MyOtherInt);
				check(Map->Find(Context, MyInt) == MyOtherInt);
				check(!Map->Find(Context, MyOtherInt));
				check(!Map->HasWeakMappings());
				check(MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
			});
			FIOContext::Create([](FIOContext Context) {
				FHeap::RequestFreshCollectionCycle().Wait(Context);
			});
			FRunningContext::Create([this, &Map, &MyInt, &MyOtherInt](FRunningContext Context) {
				check(!MyInt->HasWeakMappings());
				check(!MyOtherInt->HasWeakMappings());
				check(!GVerseVMTestGlobals->ContainsWeak(Context, Map));
			});
			ResetVerseVMTestGlobalsAtEndOfGCTest();
		});
	});

	Describe("Class registry", [this]() FORCENOINLINE {
		It("Test success and failure", [this]() FORCENOINLINE {
			check(VCppClassInfoRegistry::GetCppClassInfo(TEXT("VArray")) == &VArray::StaticCppClassInfo);
			check(VCppClassInfoRegistry::GetCppClassInfo(TEXT("ShouldNotExist")) == nullptr);
		});
	});

	Describe("Unboxed Array equality", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				uint32 NumValues = 5;

				// Unboxed v Unboxed
				{
					VArray& Array = VArray::New(Context, NumValues, [](uint32 Index) { return VValue::FromInt32(Index); });
					VArray& Array2 = VArray::New(Context, NumValues * 2, [](uint32 Index) { return VValue::FromInt32(Index); });
					check(ECompares::Eq == VValue::Equal(Context, Array, Array, [](VValue Left, VValue Right) {}));
					check(ECompares::Neq == VValue::Equal(Context, Array, Array2, [](VValue Left, VValue Right) {}));
				}

				// Boxed v Unboxed
				{
					VArray& Array = VArray::New(Context, NumValues, EArrayType::VValue);
					for (uint32 Index = 0; Index < NumValues; ++Index)
					{
						Array.SetValue(Context, Index, VValue::FromInt32(Index));
					}

					VArray& Array2 = VArray::New(Context, NumValues, [](uint32 Index) { return VValue::FromInt32(Index); });
					VArray& Array3 = VArray::New(Context, NumValues * 2, [](uint32 Index) { return VValue::FromInt32(Index); });

					check(ECompares::Eq == VValue::Equal(Context, Array, Array2, [](VValue Left, VValue Right) {}));
					check(ECompares::Neq == VValue::Equal(Context, Array, Array3, [](VValue Left, VValue Right) {}));
				}
			});
		});
	});

	Describe("Array/FUt8StringView Equals", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				FUtf8StringView String("TestString");
				{
					VArray& Array = VArray::New(Context, String);
					TestTrue("Check that an unboxed array of UTF8 chars compares true with an equivalent string view", Array.Equals(String));
				}

				{
					VMutableArray& Array = VMutableArray::New(Context, String);
					TestTrue("Check that the array is unboxed", Array.GetArrayType() == EArrayType::Char8);
					Array.SetValue(Context, String.Len() - 1, VValue(VFloat(42.00)));
					TestFalse("Check the array is not equal after mutation", Array.Equals(String));
					Array.SetValue(Context, String.Len() - 1, VValue::Char('g'));
					TestTrue("Check that the array is boxed", Array.GetArrayType() == EArrayType::VValue);
					TestTrue("Check that a boxed array of UTF8 chars compares true with an equivalent string view", Array.Equals(String));
				}
			});
		});
	});

	Describe("Unboxed Array -> Boxed Array tests", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				// Mixed-Ctor conversion
				{
					VArray& Array = VArray::New(Context, {VValue::FromInt32(1),
															 VValue::FromInt32(2),
															 VValue(VRational::New(Context, VInt(1), VInt(2)))});
					check(Array.GetArrayType() == EArrayType::VValue);
				}

				// SetValue conversion
				{
					VMutableArray& Array = VMutableArray::New(Context, {VValue::FromInt32(1),
																		   VValue::FromInt32(2),
																		   VValue::FromInt32(3)});
					check(Array.GetArrayType() == EArrayType::Int32);
					Array.SetValue(Context, 2, VValue(VRational::New(Context, VInt(1), VInt(2))));
					check(Array.GetArrayType() == EArrayType::VValue);
				}

				// AddValue conversion
				{
					VMutableArray& Array = VMutableArray::New(Context, {VValue::FromInt32(1),
																		   VValue::FromInt32(2),
																		   VValue::FromInt32(3)});
					check(Array.GetArrayType() == EArrayType::Int32);
					Array.AddValue(Context, VValue(VRational::New(Context, VInt(1), VInt(2))));
					check(Array.GetArrayType() == EArrayType::VValue);
				}
			});
		});
	});

	Describe("VArray Concatenation", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				uint32 NumValues = 5;
				{
					VArray& ArrayA = VArray::New(Context, NumValues, [](uint32 Index) { return VValue::FromInt32(Index); });
					VMutableArray& ArrayB = VMutableArray::New(Context, NumValues, [Context](int32 Index) { return VValue(VRational::New(Context, VInt(Index), VInt(Index + 1))); });

					VArray& ArrayAA = VArray::Concat(Context, ArrayA, ArrayA);
					check(ArrayAA.Num() == NumValues * 2);
					check(ArrayAA.GetArrayType() == EArrayType::Int32);

					VArray& ArrayBB = VArray::Concat(Context, ArrayB, ArrayB);
					check(ArrayBB.Num() == NumValues * 2);
					check(ArrayBB.GetArrayType() == EArrayType::VValue);

					VArray& ArrayAB = VArray::Concat(Context, ArrayA, ArrayB);
					check(ArrayAB.Num() == NumValues * 2);
					check(ArrayAB.GetArrayType() == EArrayType::VValue);

					VArray& ArrayBA = VArray::Concat(Context, ArrayB, ArrayA);
					check(ArrayBA.Num() == NumValues * 2);
					check(ArrayBA.GetArrayType() == EArrayType::VValue);

					VMutableArray& MArrayAA = VMutableArray::Concat(Context, ArrayA, ArrayA);
					check(ArrayAA.Num() == NumValues * 2);
					check(ArrayAA.GetArrayType() == EArrayType::Int32);

					VMutableArray& MArrayBB = VMutableArray::Concat(Context, ArrayB, ArrayB);
					check(ArrayBB.Num() == NumValues * 2);
					check(ArrayBB.GetArrayType() == EArrayType::VValue);

					VMutableArray& MArrayAB = VMutableArray::Concat(Context, ArrayA, ArrayB);
					check(ArrayAB.Num() == NumValues * 2);
					check(ArrayAB.GetArrayType() == EArrayType::VValue);

					VMutableArray& MArrayBA = VMutableArray::Concat(Context, ArrayB, ArrayA);
					check(ArrayBA.Num() == NumValues * 2);
					check(ArrayBA.GetArrayType() == EArrayType::VValue);
				}
			});
		});
	});

	Describe("VMutableArray Append", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				uint32 NumValues = 5;
				{
					VMutableArray& ArrayA = VMutableArray::New(Context, NumValues, [Context](int32 Index) { return VValue(VRational::New(Context, VInt(Index), VInt(Index + 1))); });
					VMutableArray& ArrayB = VMutableArray::New(Context, NumValues, [](int32 Index) { return VValue::FromInt32(Index); });
					VArray& ArrayC = VArray::New(Context, NumValues, [](int32 Index) { return VValue::FromInt32(Index); });

					ArrayA.Append(Context, ArrayA);
					check(ArrayA.Num() == NumValues * 2);
					check(ArrayA.GetArrayType() == EArrayType::VValue);

					ArrayB.Append(Context, ArrayB);
					check(ArrayB.Num() == NumValues * 2);
					check(ArrayB.GetArrayType() == EArrayType::Int32);

					ArrayA.Append(Context, ArrayC);
					check(ArrayA.Num() == NumValues * 3);
					check(ArrayA.GetArrayType() == EArrayType::VValue);

					ArrayB.Append(Context, ArrayC);
					check(ArrayB.Num() == NumValues * 3);
					check(ArrayB.GetArrayType() == EArrayType::Int32);

					ArrayA.Append(Context, ArrayB);
					check(ArrayA.Num() == NumValues * 6);
					check(ArrayA.GetArrayType() == EArrayType::VValue);

					ArrayB.Append(Context, ArrayA);
					check(ArrayB.Num() == NumValues * 9);
					check(ArrayB.GetArrayType() == EArrayType::VValue);
				}
			});
		});
	});

	Describe("VMutableArray with 0 values & EArrayType::None", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				{
					VMutableArray& Array = VMutableArray::New(Context);
					check(Array.GetArrayType() == EArrayType::None);
					check(Array.ByteLength() == 0);
					check(Array.GetTypeHashImpl() == 0);

					uint32 Count = 0;
					for (const VValue Value : Array)
					{
						Count++;
					}
					check(Count == 0);

					VMutableArray& Array2 = VMutableArray::New(Context);
					check(ECompares::Eq == VValue::Equal(Context, Array, Array2, [](VValue Left, VValue Right) {}));

					Array.Append(Context, Array);
					check(Array.Num() == 0);
					check(Array.GetArrayType() == EArrayType::None);

					VMutableArray& Copy = VMutableArray::Concat(Context, Array, Array);
					check(Copy.Num() == 0);
					check(Copy.GetArrayType() == EArrayType::None);

					VArray& ImmutableCopy = VArray::Concat(Context, Array, Array);
					check(ImmutableCopy.Num() == 0);
					check(ImmutableCopy.GetArrayType() == EArrayType::None);
				}

				{
					VMutableArray& Array = VMutableArray::New(Context);
					Array.AddValue(Context, VValue::FromInt32(1));
					check(Array.Num() == 1);
					check(Array.GetArrayType() == EArrayType::Int32);
				}

				{
					VMutableArray& Array = VMutableArray::New(Context);
					VArray& Array2 = VArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.Append(Context, Array2);
					check(Array.Num() == 5);
					check(Array.GetArrayType() == EArrayType::Int32);
				}

				{ // Remove integers from the middle
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.RemoveRange(Context, 2, 2);
					check(Array.Num() == 3);
					check(Array.GetArrayType() == EArrayType::Int32);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 1);
					check(Array.GetValue(2).AsInt32() == 4);
				}

				{ // Remove integers from the end
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.RemoveRange(Context, 2, 3);
					check(Array.Num() == 2);
					check(Array.GetArrayType() == EArrayType::Int32);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 1);
				}

				{ // Remove VValues from the middle
					VMutableArray& Array = VMutableArray::New(Context, 5, [Context](int32 Index) { return VValue(VInt(Context, INT64_MAX - Index)); });

					Array.RemoveRange(Context, 1, 2);
					check(Array.Num() == 3);
					check(Array.GetArrayType() == EArrayType::VValue);
					check(VInt(Array.GetValue(0)).AsInt64() == INT64_MAX - 0);
					check(VInt(Array.GetValue(1)).AsInt64() == INT64_MAX - 3);
					check(VInt(Array.GetValue(2)).AsInt64() == INT64_MAX - 4);
				}

				{ // Remove VValues from the end
					VMutableArray& Array = VMutableArray::New(Context, 5, [Context](int32 Index) { return VValue(VInt(Context, INT64_MAX - Index)); });

					Array.RemoveRange(Context, 4, 1);
					check(Array.Num() == 4);
					check(Array.GetArrayType() == EArrayType::VValue);
					check(VInt(Array.GetValue(0)).AsInt64() == INT64_MAX - 0);
					check(VInt(Array.GetValue(1)).AsInt64() == INT64_MAX - 1);
					check(VInt(Array.GetValue(2)).AsInt64() == INT64_MAX - 2);
					check(VInt(Array.GetValue(3)).AsInt64() == INT64_MAX - 3);
				}

				{ // Remove-and-swap one integer from the beginning
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.RemoveSwap(Context, 0);
					check(Array.Num() == 4);
					check(Array.GetArrayType() == EArrayType::Int32);
					check(Array.GetValue(0).AsInt32() == 4);
					check(Array.GetValue(1).AsInt32() == 1);
					check(Array.GetValue(2).AsInt32() == 2);
					check(Array.GetValue(3).AsInt32() == 3);
				}

				{ // Remove-and-swap one integer from the middle
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.RemoveSwap(Context, 2);
					check(Array.Num() == 4);
					check(Array.GetArrayType() == EArrayType::Int32);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 1);
					check(Array.GetValue(2).AsInt32() == 4);
					check(Array.GetValue(3).AsInt32() == 3);
				}

				{ // Remove-and-swap one integer from the end
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });

					Array.RemoveSwap(Context, 4);
					check(Array.Num() == 4);
					check(Array.GetArrayType() == EArrayType::Int32);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 1);
					check(Array.GetValue(2).AsInt32() == 2);
					check(Array.GetValue(3).AsInt32() == 3);
				}

				{ // Remove-and-swap repeatedly until the array is empty
					VMutableArray& Array = VMutableArray::New(Context, 5, [](int32 Index) { return VValue::FromInt32(Index); });
					check(Array.GetArrayType() == EArrayType::Int32);

					Array.RemoveSwap(Context, 1);
					check(Array.Num() == 4);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 4);
					check(Array.GetValue(2).AsInt32() == 2);
					check(Array.GetValue(3).AsInt32() == 3);

					Array.RemoveSwap(Context, 3);
					check(Array.Num() == 3);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 4);
					check(Array.GetValue(2).AsInt32() == 2);

					Array.RemoveSwap(Context, 1);
					check(Array.Num() == 2);
					check(Array.GetValue(0).AsInt32() == 0);
					check(Array.GetValue(1).AsInt32() == 2);

					Array.RemoveSwap(Context, 0);
					check(Array.Num() == 1);
					check(Array.GetValue(0).AsInt32() == 2);

					Array.RemoveSwap(Context, 0);
					check(Array.Num() == 0);
				}
			});
		});
	});

	Describe("VIntType sanity", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VInt Min = VInt(Context, INT64_MIN);
				VInt Max = VInt(Context, INT64_MAX);

				VInt BigIntMin = VInt::Add(Context, Min, VInt(-1));
				VInt BigIntMax = VInt::Add(Context, Max, VInt(1));

				// unconstrained int type
				{
					VIntType& IntType = VIntType::New(Context, VInt(), VInt());

					check(!IntType.Subsumes(Context, VValue()));
					check(IntType.Subsumes(Context, Min));
					check(IntType.Subsumes(Context, BigIntMin));
					check(IntType.Subsumes(Context, Max));
					check(IntType.Subsumes(Context, BigIntMax));
					check(!IntType.Subsumes(Context, VRational::New(Context, VInt(1), VInt(2))));
				}

				// max/min int64 int type
				{
					VIntType& IntType = VIntType::New(Context, Min, Max);

					check(!IntType.Subsumes(Context, VValue()));

					check(IntType.Subsumes(Context, VInt(Context, INT64_MIN + 1)));
					check(IntType.Subsumes(Context, Min));
					check(!IntType.Subsumes(Context, BigIntMin));

					check(IntType.Subsumes(Context, VInt(Context, INT64_MAX - 1)));
					check(IntType.Subsumes(Context, Max));
					check(!IntType.Subsumes(Context, BigIntMax));

					check(!IntType.Subsumes(Context, VRational::New(Context, VInt(1), VInt(2))));
				}
			});
		});
	});

	Describe("VFloatType sanity", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				VFloat Infinity = VFloat::Infinity();
				VFloat NegInfinity = -Infinity;

				VFloat Min = VFloat(DBL_MIN);
				VFloat Max = VFloat(DBL_MAX);

				// unconstrained float type (NaN not included)
				{
					VFloatType& FloatType = VFloatType::New(Context, NegInfinity, Infinity);

					check(VFloatType::Equals(FloatType, NegInfinity, Infinity));
					check(!VFloatType::Equals(FloatType, NegInfinity, VFloat::NaN()));
					check(!VFloatType::Equals(FloatType, VFloat(0.0), VFloat(100.00)));

					check(FloatType.Subsumes(Context, NegInfinity));
					check(FloatType.Subsumes(Context, Min));
					check(FloatType.Subsumes(Context, VFloat(100.00)));
					check(FloatType.Subsumes(Context, Max));
					check(FloatType.Subsumes(Context, Infinity));

					check(!FloatType.Subsumes(Context, VFloat::NaN()));
					check(!FloatType.Subsumes(Context, VRational::New(Context, VInt(1), VInt(2))));
				}

				// max/min double type
				{
					VFloatType& FloatType = VFloatType::New(Context, Min, Max);

					check(VFloatType::Equals(FloatType, Min, Max));
					check(!VFloatType::Equals(FloatType, NegInfinity, Infinity));
					check(!VFloatType::Equals(FloatType, VFloat::NaN(), Max));
					check(!VFloatType::Equals(FloatType, VFloat(0.0), VFloat(100.00)));

					check(!FloatType.Subsumes(Context, NegInfinity));
					check(FloatType.Subsumes(Context, Min));
					check(FloatType.Subsumes(Context, VFloat(100.00)));
					check(FloatType.Subsumes(Context, Max));
					check(!FloatType.Subsumes(Context, Infinity));

					check(!FloatType.Subsumes(Context, VFloat::NaN()));
					check(!FloatType.Subsumes(Context, VRational::New(Context, VInt(1), VInt(2))));
				}
			});
		});
	});

	Describe("VBitMap sanity", [this]() {
		It("Checks should all pass", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				// Init
				{
					VBitMap BitMap;
					BitMap.Init(Context, 0);
					check(BitMap.Storage.Get().IsInt32());
					BitMap.Init(Context, 31);
					check(BitMap.Storage.Get().IsInt32());
					BitMap.Init(Context, 32);
					check(BitMap.Storage.Get().IsCellOfType<VHeapInt>());
					BitMap.Init(Context, VHeapInt::MaxLength);
					check(BitMap.Storage.Get().IsCellOfType<VHeapInt>());

					VBitMap SetBitMap;
					SetBitMap.Init(Context, 0, true);
					check(SetBitMap.IsZero());
					SetBitMap.Init(Context, 16, true);
					check(SetBitMap.Storage.Get().AsInt32() == (1 << 16) - 1);
					SetBitMap.Init(Context, 31, true);
					check(SetBitMap.Storage.Get().AsInt32() == INT32_MAX);
					SetBitMap.Init(Context, 33, true);
					check(SetBitMap.Storage.Get().AsInt64() == ((int64)1 << 33) - 1);
					SetBitMap.Init(Context, VHeapInt::MaxLength, true);

					// check copy ctor does not convert VHeapInt into VValue
					VBitMap MapA;
					MapA.Init(Context, VHeapInt::MaxLength);
					VBitMap MapB(Context, MapA);
					check(SetBitMap.Storage.Get().IsCellOfType<VHeapInt>());
				}

				// Copy ctor
				{
					VBitMap A;
					A.Init(Context, 31);
					VBitMap B = VBitMap(Context, A);
					check(A.Equals(Context, B));
					B.SetBit(Context, 1);
					check(!A.Equals(Context, B));

					A.Init(Context, VHeapInt::MaxLength);
					B = VBitMap(Context, A);
					check(A.Equals(Context, B));
					B.SetBit(Context, 1);
					check(!A.Equals(Context, B));
				}

				// Equality
				{
					VBitMap A;
					VBitMap B;
					check(A.Equals(Context, B));
					A.Init(Context, 0);
					check(!A.Equals(Context, B));
					B.Init(Context, 0);
					check(A.Equals(Context, B));
					B.Init(Context, 31, true);
					check(!A.Equals(Context, B));
					B.Init(Context, VHeapInt::MaxLength, true);
					check(!A.Equals(Context, B));
					A.Init(Context, VHeapInt::MaxLength, true);
					check(A.Equals(Context, B));
					A.UnsetBit(Context, 1);
					check(!A.Equals(Context, B));
					A.SetBit(Context, 1);
					check(A.Equals(Context, B));
				}

				// Bit Operations
				{
					VBitMap BitMap;
					BitMap.Init(Context, 0);
					check(BitMap.Storage.Get().AsInt32() == 0);
					BitMap.SetBit(Context, 0);
					check(BitMap.CheckBit(0));
					check(BitMap.Storage.Get().AsInt32() == 1);
					BitMap.SetBit(Context, 2);
					check(BitMap.CheckBit(2));
					check(BitMap.Storage.Get().AsInt32() == 5);
					BitMap.UnsetBit(Context, 2);
					check(!BitMap.CheckBit(2));
					check(BitMap.Storage.Get().AsInt32() == 1);
					BitMap.Clear(Context);
					check(BitMap.Storage.Get().AsInt32() == 0);

					BitMap.Init(Context, 35);
					check(BitMap.Storage.Get().IsCellOfType<VHeapInt>());
					check(BitMap.Storage.Get().AsInt64() == 0);
					BitMap.SetBit(Context, 0);
					check(BitMap.CheckBit(0));
					check(BitMap.Storage.Get().AsInt64() & 1);
					BitMap.SetBit(Context, 2);
					check(BitMap.CheckBit(2));
					check(BitMap.Storage.Get().AsInt64() & 5);
					BitMap.UnsetBit(Context, 2);
					check(!BitMap.CheckBit(2));
					check(BitMap.Storage.Get().AsInt64() & 1);
					BitMap.Clear(Context);
					check(BitMap.Storage.Get().AsInt64() == 0);

					BitMap.SetBit(Context, 35);
					check(BitMap.Storage.Get().AsInt64() & ((int64)1 << 35));
					BitMap.UnsetBit(Context, 35);
					check(BitMap.Storage.Get().AsInt64() == 0);

					BitMap.SetBit(Context, 63);
					check(BitMap.CheckBit(63));
					BitMap.UnsetBit(Context, 63);
					check(BitMap.Storage.Get().AsInt64() == 0);

					BitMap.Clear(Context);
					BitMap.Init(Context, 32, true);
					check(BitMap.Storage.Get().AsInt64() == UINT32_MAX);
				}
			});
		});
	});

	Describe("VRefRareData drops stale awaiters while visiting references", [this]() {
		// The awaiter list links entries by set element id, so removing a stale entry must not move the survivors. The
		// first four cases lay out the list so that a set which fills a freed slot with its last element (TCompactSet)
		// would move a surviving awaiter. A task goes stale when it starts a new arming pass, which bumps its epoch.
		// Each case checks both which entries the visit kept and the order the walk then sees.
		It("keeps the remaining awaiters linked in order", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& StaleTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& LastTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, FirstTask);
				RareData.AddAwaitTask(Context, StaleTask);
				RareData.AddAwaitTask(Context, LastTask);

				StaleTask.BumpAwaitArmingEpoch(Context);
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&FirstTask, &LastTask});

				// Appending through the header's tail link must reach the end of the list.
				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&FirstTask, &LastTask, &AppendedTask});
			});
		});

		// A relocating set would move C into B's slot, making C the list head with A as its successor.
		It("keeps the list intact when the awaiter after the removed one is the head", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& TaskA = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& TaskB = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& TaskC = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				// Re-adding A moves it to the tail: the list is B, C, A while the set slots hold A, B, C.
				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, TaskA);
				RareData.AddAwaitTask(Context, TaskB);
				RareData.AddAwaitTask(Context, TaskC);
				RareData.AddAwaitTask(Context, TaskA);

				TaskB.BumpAwaitArmingEpoch(Context);
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&TaskA, &TaskC});

				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				// Re-adding A detaches it through its Prev link, which must still name C.
				RareData.AddAwaitTask(Context, TaskA);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&TaskC, &AppendedTask, &TaskA});
			});
		});

		// A relocating set would move C into X's slot, in the middle of the list with awaiters on both sides.
		It("keeps the list intact when the last slot holds an awaiter with neighbours on both sides", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& TaskX = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& TaskB = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& TaskD = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& TaskC = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				// Re-adding D moves it to the tail: the list is X, B, C, D while the set slots hold X, B, D, C.
				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, TaskX);
				RareData.AddAwaitTask(Context, TaskB);
				RareData.AddAwaitTask(Context, TaskD);
				RareData.AddAwaitTask(Context, TaskC);
				RareData.AddAwaitTask(Context, TaskD);

				TaskX.BumpAwaitArmingEpoch(Context);
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&TaskB, &TaskC, &TaskD});

				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				// Re-adding D detaches it through its Prev link, which must still name C.
				RareData.AddAwaitTask(Context, TaskD);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&TaskB, &TaskC, &AppendedTask, &TaskD});
			});
		});

		// A relocating set would move the last awaiter into the first slot, meet it again there, and find it stale too.
		It("keeps the list intact across chained removals in one visit", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				// The visit drops the stale tasks from the awaiter set. A collection cannot finish while the test runs,
				// so these pointers stay valid.
				TArray<VTask*, TInlineAllocator<5>> Tasks;

				for (int32 Index = 0; Index < 5; ++Index)
				{
					VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
					RareData.AddAwaitTask(Context, Task);
					Tasks.Add(&Task);
				}

				Tasks[0]->BumpAwaitArmingEpoch(Context);
				Tasks[4]->BumpAwaitArmingEpoch(Context);
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {Tasks[1], Tasks[2], Tasks[3]});

				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {Tasks[1], Tasks[2], Tasks[3], &AppendedTask});
			});
		});

		// The stale awaiter is the list tail, so the header's tail link must move back to the awaiter before it.
		It("keeps the list intact when the last slot is removed", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& SecondTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& StaleTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, FirstTask);
				RareData.AddAwaitTask(Context, SecondTask);
				RareData.AddAwaitTask(Context, StaleTask);

				StaleTask.BumpAwaitArmingEpoch(Context);
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&FirstTask, &SecondTask});

				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&FirstTask, &SecondTask, &AppendedTask});
			});
		});

		// Removing every awaiter must leave AwaiterHeader linking to nothing, so the list accepts new awaiters again.
		It("empties the list when every awaiter is stale", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				TArray<VTask*, TInlineAllocator<3>> Tasks;

				// A predicts field makes HasOnlyPredictsField report whether the awaiter set is empty. The visit and the
				// list walk both skip stale entries, so only this shows that the visit removed them.
				static const FAnsiString PredictsFieldName("RefAwaiterTestField");
				RareData.SetPredictsField(Context, VValue{}, PredictsFieldName);

				for (int32 Index = 0; Index < 3; ++Index)
				{
					VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
					RareData.AddAwaitTask(Context, Task);
					Task.BumpAwaitArmingEpoch(Context);
					Tasks.Add(&Task);
				}

				TestFalse(TEXT("The stale awaiters are in the set before the visit"), RareData.HasOnlyPredictsField());

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {});
				TestTrue(TEXT("The visit removed every stale awaiter from the set"), RareData.HasOnlyPredictsField());

				VTask& AppendedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				RareData.AddAwaitTask(Context, AppendedTask);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&AppendedTask});
			});
		});

		// While a task is being armed it is running and not parked at its await, so it cannot be signalled yet. Its
		// entry is still current and must survive, or the task never wakes for this ref.
		It("keeps an awaiter armed in the current pass while its task cannot be signalled", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& ArmingTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, ArmingTask);

				ArmingTask.bRunning = true;
				ArmingTask.ResumePC = nullptr;
				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&ArmingTask});

				ArmingTask.bRunning = false;
				ArmingTask.ResumePC = &AwaitPC;

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&ArmingTask});
			});
		});

		// Registering again in a new arming pass must restamp the existing entry, so the visit keeps it.
		It("keeps an awaiter that registered again after its task started a new arming pass", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& RearmedTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, RearmedTask);
				RareData.AddAwaitTask(Context, FirstTask);

				RearmedTask.BumpAwaitArmingEpoch(Context);
				RareData.AddAwaitTask(Context, RearmedTask);

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&FirstTask, &RearmedTask});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&FirstTask, &RearmedTask});
			});
		});

		// A resumed task registers on the same ref again, which moves its entry to the list tail during the walk. The
		// walk must still reach every awaiter once.
		It("lets a ForEachAwaitTask callback register its task on the same ref again", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& SecondTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& ThirdTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, FirstTask);
				RareData.AddAwaitTask(Context, SecondTask);
				RareData.AddAwaitTask(Context, ThirdTask);

				TArray<VTask*, TInlineAllocator<3>> Visited;
				RareData.ForEachAwaitTask([Context, &RareData, &Visited](VTask& Task) {
					Visited.Add(&Task);
					RareData.AddAwaitTask(Context, Task);
				});

				TestEqual(TEXT("Awaiters visited"), Visited.Num(), 3);
				TestTrue(TEXT("Visited in registration order"), Visited.Num() == 3 && Visited[0] == &FirstTask && Visited[1] == &SecondTask && Visited[2] == &ThirdTask);
				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&FirstTask, &SecondTask, &ThirdTask});
			});
		});

		// Signalling one awaiter can wake another through a nested write in a failure context that then fails. The woken
		// task registered again before the rollback parked it at the same await, and the registration outlives the
		// rollback, but the task never saw the write being signalled, so the walk must still wake it.
		It("visits an awaiter whose nested resume during the walk was rolled back", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& SecondTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, FirstTask);
				RareData.AddAwaitTask(Context, SecondTask);

				TArray<VTask*, TInlineAllocator<2>> Visited;
				RareData.ForEachAwaitTask([Context, &RareData, &SecondTask, &Visited](VTask& Task) {
					Visited.Add(&Task);
					if (&Task != &SecondTask)
					{
						AutoRTFM::TransactThenOpen([Context, &RareData, &SecondTask] {
							FTransaction Transaction;
							Transaction.Start(Context);
							SecondTask.BumpAwaitArmingEpoch(Context);
							RareData.AddAwaitTask(Context, SecondTask);
							Transaction.Abort(Context);
						});
					}
				});

				TestEqual(TEXT("Awaiters visited"), Visited.Num(), 2);
				TestTrue(TEXT("Both awaiters were visited in order"), Visited.Num() == 2 && Visited[0] == &FirstTask && Visited[1] == &SecondTask);
				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&FirstTask, &SecondTask});
			});
		});

		// A transaction that resumes a task starts a new arming pass, and its rollback parks the task at the same await
		// again. The entries from before must survive a visit during that transaction, while the task is running, or the
		// task never wakes for them.
		It("keeps the awaiters of a task whose new arming pass is rolled back", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, Task);

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				const AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([Context, &Task, &RareData, &Visitor] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Task.BumpAwaitArmingEpoch(Context);
					Task.Resume(Context);
					Task.SetResumePCTransactionally(Context, nullptr);
					RareData.VisitReferences(Visitor);
					Transaction.Abort(Context);
				});
				TestEqual(TEXT("Transaction result"), Result, AutoRTFM::ETransactionResult::Committed);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&Task});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&Task});
			});
		});

		// An await guard registers inside a failure context, which fails when the await is first armed and whenever the
		// guard fails. The registration must outlive that rollback, or the task never wakes for what the guard read.
		It("keeps an awaiter whose registering failure context is rolled back", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& OtherTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, OtherTask);

				const AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([Context, &Task, &RareData] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Task.BumpAwaitArmingEpoch(Context);
					{
						FTransaction GuardTransaction;
						GuardTransaction.Start(Context);
						RareData.AddAwaitTask(Context, Task);
						GuardTransaction.Abort(Context);
					}
					Transaction.Commit(Context);
				});
				TestEqual(TEXT("Transaction result"), Result, AutoRTFM::ETransactionResult::Committed);

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&OtherTask, &Task});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&OtherTask, &Task});
			});
		});

		// A bump inside a transaction takes effect for the collector when the transaction commits.
		It("drops the awaiters of an earlier pass once the transaction starting the next one commits", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& OtherTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, Task);
				RareData.AddAwaitTask(Context, OtherTask);

				const AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([Context, &Task] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Task.BumpAwaitArmingEpoch(Context);
					Transaction.Commit(Context);
				});
				TestEqual(TEXT("Transaction result"), Result, AutoRTFM::ETransactionResult::Committed);

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&OtherTask});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&OtherTask});
			});
		});

		// A task created by a transaction that rolls back never runs again, so its registrations, which outlive the
		// rollback, must not keep it alive.
		It("drops the awaiters of a task whose creation is rolled back", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& OtherTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, OtherTask);

				// The lambda runs in the open, so the abort does not reset Task.
				VTask* Task = nullptr;
				const AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([Context, &AwaitPC, &RareData, &Task] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Task = &RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
					Task->BumpAwaitArmingEpoch(Context);
					RareData.AddAwaitTask(Context, *Task);
					Transaction.Abort(Context);
				});
				TestEqual(TEXT("Transaction result"), Result, AutoRTFM::ETransactionResult::Committed);
				TestTrue(TEXT("The rolled-back task ended"), Task && Task->bEndCommitted.load());

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {&OtherTask});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&OtherTask});
			});
		});

		// Only the rollback of the transaction that created a task ends it: once that commits, a later transaction that
		// rolls back must leave the task's awaiters alone.
		It("keeps the awaiters of a task whose creation committed when a later transaction rolls back", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VRefRareData& RareData = VRefRareData::New(Context, VValue{});

				// The lambdas run in the open, so the abort does not reset Task.
				VTask* Task = nullptr;
				const AutoRTFM::ETransactionResult CreateResult = AutoRTFM::TransactThenOpen([Context, &AwaitPC, &RareData, &Task] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Task = &RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
					Task->BumpAwaitArmingEpoch(Context);
					RareData.AddAwaitTask(Context, *Task);
					Transaction.Commit(Context);
				});
				TestEqual(TEXT("Creating transaction result"), CreateResult, AutoRTFM::ETransactionResult::Committed);

				const AutoRTFM::ETransactionResult LaterResult = AutoRTFM::TransactThenOpen([Context] {
					FTransaction Transaction;
					Transaction.Start(Context);
					Transaction.Abort(Context);
				});
				TestEqual(TEXT("Later transaction result"), LaterResult, AutoRTFM::ETransactionResult::Committed);
				TestFalse(TEXT("The task did not end"), Task && Task->bEndCommitted.load());

				RefAwaiterTest::FNonRecursiveVisitor Visitor;
				RareData.VisitReferences(Visitor);
				RefAwaiterTest::TestKeptAwaiters(*this, Visitor, {Task});

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {Task});
			});
		});

		// Signalling one awaiter can move another past its await before the walk reaches it, and the walk must not
		// resume that one at an await it has left.
		It("skips an awaiter that left its await after the walk copied it", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& FirstTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& SecondTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, FirstTask);
				RareData.AddAwaitTask(Context, SecondTask);

				TArray<VTask*, TInlineAllocator<2>> Visited;
				RareData.ForEachAwaitTask([&SecondTask, &Visited](VTask& Task) {
					Visited.Add(&Task);
					SecondTask.ResumePC = nullptr;
				});

				TestEqual(TEXT("Awaiters visited"), Visited.Num(), 1);
				TestTrue(TEXT("Only the first awaiter was visited"), Visited.Num() == 1 && Visited[0] == &FirstTask);
			});
		});

		// Until the collector prunes them, the walk itself must skip the entries of a pass the task has since left.
		It("skips the awaiters of an earlier pass before they are pruned", [this]() {
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				FOp& AwaitPC = RefAwaiterTest::GetAwaitPC();
				VTask& Task = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);
				VTask& OtherTask = RefAwaiterTest::NewSuspendedTask(Context, AwaitPC);

				VRefRareData& RareData = VRefRareData::New(Context, VValue{});
				RareData.AddAwaitTask(Context, Task);
				RareData.AddAwaitTask(Context, OtherTask);
				Task.BumpAwaitArmingEpoch(Context);

				RefAwaiterTest::TestAwaiterOrder(*this, RareData, {&OtherTask});
			});
		});
	});

#if UE_AUTORTFM
	Describe("VTaskGroup can add and remove VTasks and supports rollback", [this]() {
		It("Checks should all pass", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this] AUTORTFM_DISABLE(FRunningContext Context) {
				VTask& Task1 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
				VTask& Task2 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
				VTask& Task3 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
				VTask& Task4 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
				VTask& ChildOfTask1 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ &Task1);

				VTaskGroup& TaskGroup = VTaskGroup::New(Context);

				check(TaskGroup.GetNumActive() == 0);
				check(!TaskGroup.HasActiveTasks());
				check(!TaskGroup.RemoveTask(Context, Task1));
				check(!TaskGroup.RemoveTask(Context, Task2));
				check(!TaskGroup.RemoveTask(Context, Task3));
				check(!TaskGroup.RemoveTask(Context, Task4));

				AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([&] {
					TaskGroup.AddTaskTransactionally(Context, Task2);
					TaskGroup.AddTaskTransactionally(Context, Task3);

					check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}
					check(TaskGroup.HasActiveTasks());

					TaskGroup.AddTaskTransactionally(Context, Task1);
					check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}: child tasks are implicitly included when their parent is added

					TaskGroup.AddTaskTransactionally(Context, ChildOfTask1);
					check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}: child tasks aren't added to task groups directly

					check(!TaskGroup.RemoveTaskTransactionally(Context, ChildOfTask1));
					check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}: child tasks aren't removed from task groups directly

					check(TaskGroup.RemoveTaskTransactionally(Context, Task1));
					check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}: child groups are implicitly taken away when their parent is removed

					check(!TaskGroup.RemoveTaskTransactionally(Context, Task1));
					check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}

					AutoRTFM::AbortTransaction();
				});
				check(Result == AutoRTFM::ETransactionResult::AbortedByRequest);
				check(TaskGroup.GetNumActive() == 0); // {}
				check(!TaskGroup.HasActiveTasks());

				TaskGroup.AddTask(Context, Task2);
				TaskGroup.AddTask(Context, Task3);
				check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}

				Result = AutoRTFM::TransactThenOpen([&] {
					check(TaskGroup.RemoveTaskTransactionally(Context, Task3));
					check(TaskGroup.GetNumActive() == 1); // {Task2}

					check(!TaskGroup.RemoveTaskTransactionally(Context, Task1));
					check(!TaskGroup.RemoveTaskTransactionally(Context, Task3));
					check(TaskGroup.GetNumActive() == 1); // {Task2}

					TaskGroup.AddTaskTransactionally(Context, Task4);
					check(TaskGroup.GetNumActive() == 2); // {Task2, Task4}

					check(TaskGroup.RemoveTaskTransactionally(Context, Task2));
					check(TaskGroup.GetNumActive() == 1); // {Task4}

					check(TaskGroup.RemoveTaskTransactionally(Context, Task4));
					check(TaskGroup.GetNumActive() == 0); // {}
				});
				check(Result == AutoRTFM::ETransactionResult::Committed);
				check(TaskGroup.GetNumActive() == 0); // {}
			});
		});
	});
#endif

	// This is analogous to the test suite above, but adds and removes tasks to the group via the VTask API, and uses Verse::FTransaction.
	Describe("VTask can add itself to the native frame's VTaskGroup", [this]() {
		It("Checks should all pass", [this]() {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([&] {
					FTransaction Transaction;
					Transaction.Start(Context);

					VTask& Task1 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
					VTask& Task2 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
					VTask& Task3 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
					VTask& Task4 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ nullptr);
					VTask& ChildOfTask1 = VTask::New(Context, /*YieldPC*/ nullptr, VHeapFrame::GlobalEmptyFrame.Get(), /*YieldTask*/ nullptr, /*Parent*/ &Task1);

					VTaskGroup& TaskGroup = VTaskGroup::New(Context);
					VTaskGroup* PreviousTaskGroup = Context.CurrentTaskGroup();
					Context.SetCurrentTaskGroup(&TaskGroup);
					ON_SCOPE_EXIT
					{
						Context.SetCurrentTaskGroup(PreviousTaskGroup);
					};

					check(TaskGroup.GetNumActive() == 0);
					check(!TaskGroup.HasActiveTasks());
					check(!Task1.RemoveFromTaskGroup(Context));
					check(!Task2.RemoveFromTaskGroup(Context));
					check(!Task3.RemoveFromTaskGroup(Context));
					check(!Task4.RemoveFromTaskGroup(Context));

					Task2.AddToTaskGroup(Context);
					check(TaskGroup.GetNumActive() == 1); // {Task2}

					{
						FTransaction InnerTransaction;
						InnerTransaction.Start(Context);

						Task1.AddToTaskGroup(Context);
						check(TaskGroup.GetNumActive() == 3); // {Task1, ChildOfTask1, Task2}: child tasks are implicitly included when their parent is added

						Task3.AddToTaskGroup(Context);
						check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}
						check(TaskGroup.HasActiveTasks());

						ChildOfTask1.AddToTaskGroup(Context);
						check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}: child tasks aren't added to task groups directly

						check(!ChildOfTask1.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 4); // {Task1, ChildOfTask1, Task2, Task3}: child tasks aren't removed from task groups directly

						check(Task1.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}: child groups are implicitly taken away when their parent is removed

						check(!Task1.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}

						InnerTransaction.Abort(Context);
					}
					check(TaskGroup.GetNumActive() == 1); // {Task2}

					Task3.AddToTaskGroup(Context);
					check(TaskGroup.GetNumActive() == 2); // {Task2, Task3}

					{
						FTransaction InnerTransaction;
						InnerTransaction.Start(Context);

						check(Task3.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 1); // {Task2}

						check(!Task1.RemoveFromTaskGroup(Context));
						check(!Task3.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 1); // {Task2}

						Task4.AddToTaskGroup(Context);
						check(TaskGroup.GetNumActive() == 2); // {Task2, Task4}

						check(Task2.RemoveFromTaskGroup(Context));
						check(TaskGroup.GetNumActive() == 1); // {Task4}

						InnerTransaction.Commit(Context);
					}
					check(TaskGroup.GetNumActive() == 1); // {Task4}

					check(Task4.RemoveFromTaskGroup(Context));
					check(TaskGroup.GetNumActive() == 0); // {}
					check(!TaskGroup.HasActiveTasks());

					Transaction.Commit(Context);
				});
				check(Result == AutoRTFM::ETransactionResult::Committed);
			});
		});
	});

	// Unit tests for rollback of TWriteBarrier<T>::Set().
	Describe("TWriteBarrier SetTransactionally and Abort", [this]() {
		auto Run = [](uint32 InitialWriteLogBytes, auto&& MakeValue, auto&& ValuesAreEqual) {
			using ValueType = decltype(MakeValue(std::declval<FRunningContext>(), 0));
			using BarrierType = TWriteBarrier<std::remove_pointer_t<ValueType>>;

			WithRunningContextAndFrankenGC([&](FRunningContext Context) {
				constexpr int32 Count = 100000; // Enough to spill transaction records
				TArray<ValueType> OldValues;
				TArray<ValueType> NewValues;
				TArray<BarrierType> WriteBarriers;
				OldValues.Reserve(Count);
				NewValues.Reserve(Count);
				WriteBarriers.Reserve(Count);
				for (int32 I = 0; I < Count; I++)
				{
					OldValues.Emplace(MakeValue(Context, I));
					NewValues.Emplace(MakeValue(Context, I + Count));
					WriteBarriers.Emplace(BarrierType(Context, OldValues[I]));
				}

				auto CheckValues = [&](const TArray<ValueType>& ExpectedValues) {
					for (int32 I = 0; I < Count; I++)
					{
						ValueType Expected = ExpectedValues[I];
						ValueType Got = WriteBarriers[I].Get();
						check(ValuesAreEqual(Expected, Got));
					}
				};

				char InitialWritesMemoryLocation[8];

				AutoRTFM::ETransactionResult Result = AutoRTFM::TransactThenOpen([&] { // Transaction A
					FTransaction TransactionB;
					TransactionB.Start(Context); // Transaction B

					// Write an initial InitialWriteLogBytes bytes to the AutoRTFM write log to
					// cause the write log offsets and splitting to vary once Transaction C
					// commits into Transaction B.
					// This exercises the partial write logic in RollbackAutoRTFMWrite().
					check(InitialWriteLogBytes <= sizeof(InitialWritesMemoryLocation));
					AutoRTFM::RecordOpenWrite(InitialWritesMemoryLocation, InitialWriteLogBytes);

					{
						FTransaction TransactionC;
						TransactionC.Start(Context); // Transaction C

						CheckValues(OldValues);

						for (int32 I = 0; I < Count; I++)
						{
							WriteBarriers[I].SetTransactionally(Context, NewValues[I]);
						}

						TransactionC.Commit(Context);

						CheckValues(NewValues);
					}

					TransactionB.Abort(Context);

					CheckValues(OldValues);
				});

				// Note: Inner transaction aborted, outer committed
				check(Result == AutoRTFM::ETransactionResult::Committed);
				CheckValues(OldValues);
			});
		};
		{
			auto MakeValue = [](FRunningContext Context, int32) -> VCell* {
				return &VSemaphore::New(Context);
			};
			It("TWriteBarrier<VCell>: WriteLog initially empty", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 0, MakeValue, std::equal_to<VCell*>{});
			});
			It("TWriteBarrier<VCell>: WriteLog initially holds 1 byte", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 1, MakeValue, std::equal_to<VCell*>{});
			});
			It("TWriteBarrier<VCell>: WriteLog initially holds 3 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 3, MakeValue, std::equal_to<VCell*>{});
			});
			It("TWriteBarrier<VCell>: WriteLog initially holds 7 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 7, MakeValue, std::equal_to<VCell*>{});
			});
			It("TWriteBarrier<VCell>: WriteLog initially holds 8 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 8, MakeValue, std::equal_to<VCell*>{});
			});
		}
		{
			auto MakeValue = [](FRunningContext Context, int32 Value) {
				return VValue::FromInt32(Value);
			};
			It("TWriteBarrier<VValue>: WriteLog initially empty", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 0, MakeValue, std::equal_to<VValue>{});
			});
			It("TWriteBarrier<VValue>: WriteLog initially holds 1 byte", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 1, MakeValue, std::equal_to<VValue>{});
			});
			It("TWriteBarrier<VValue>: WriteLog initially holds 3 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 3, MakeValue, std::equal_to<VValue>{});
			});
			It("TWriteBarrier<VValue>: WriteLog initially holds 7 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 7, MakeValue, std::equal_to<VValue>{});
			});
			It("TWriteBarrier<VValue>: WriteLog initially holds 8 bytes", [Run, MakeValue] {
				Run(/* InitialWriteLogBytes */ 8, MakeValue, std::equal_to<VValue>{});
			});
		}
		{
			auto MakeValue = [](FAllocationContext Context, int32 Value) {
				return TAux<void>(new (Context.AllocateAuxCell(sizeof(int32))) int32(Value));
			};
			auto ValuesAreEqual = [](TAux<void> LHS, TAux<void> RHS) {
				return LHS.GetPtr() == RHS.GetPtr();
			};
			It("TWriteBarrier<TAux<void>>: WriteLog initially empty", [Run, MakeValue, ValuesAreEqual] {
				Run(/* InitialWriteLogBytes */ 0, MakeValue, ValuesAreEqual);
			});
			It("TWriteBarrier<TAux<void>>: WriteLog initially holds 1 byte", [Run, MakeValue, ValuesAreEqual] {
				Run(/* InitialWriteLogBytes */ 1, MakeValue, ValuesAreEqual);
			});
			It("TWriteBarrier<TAux<void>>: WriteLog initially holds 3 bytes", [Run, MakeValue, ValuesAreEqual] {
				Run(/* InitialWriteLogBytes */ 3, MakeValue, ValuesAreEqual);
			});
			It("TWriteBarrier<TAux<void>>: WriteLog initially holds 7 bytes", [Run, MakeValue, ValuesAreEqual] {
				Run(/* InitialWriteLogBytes */ 7, MakeValue, ValuesAreEqual);
			});
			It("TWriteBarrier<TAux<void>>: WriteLog initially holds 8 bytes", [Run, MakeValue, ValuesAreEqual] {
				Run(/* InitialWriteLogBytes */ 8, MakeValue, ValuesAreEqual);
			});
		}
	});

	Describe("VMutableArray::Append out of bounds", [this]() {
		It("should not crash", [this]() {
			FRunningContext::Create([this](FRunningContext Context) {
				for (uint32 I = 0; I < 100; ++I)
				{
					uint32 Capacity = 100000;
					VMutableArray& Array1 = VMutableArray::New(Context, 0, Capacity, EArrayType::Int32);
					for (int32 J = 0; J < Capacity; ++J)
					{
						Array1.AddValue(Context, VValue::FromInt32(J));
					}
					Array1.Append(Context, Array1);
					for (uint32 J = 0; J < Capacity * 2; ++J)
					{
						check(Array1.GetValue(J).AsInt32() == J % Capacity);
					}
				}
			});
		});
	});

	Describe("Error unwinding with an unresolved effect token", [this]() {
		// The native function suspends on an unbound argument, so it runs from the Move that binds it, leniently and outside
		// any failure context. Retrying the transaction from there unwinds the interpreter with an error while its effect
		// token is still unresolved.
		It("should produce the expected value when a native retries its transaction from a lenient suspension", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ErrorUnwindTest::Reset();
				VFunction& RetryOnceBlockFunction = ErrorUnwindTest::NewRetryOnceBlockFunction(Context);

				VRef& Ref = VRef::New(Context);
				Ref.SetNonTransactionally(Context, VInt(0));

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FRegisterIndex PlaceholderRegister = Emitter.AllocateRegister();
				const FRegisterIndex ScratchRegister = Emitter.AllocateRegister();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FRegisterIndex OldRegister = Emitter.AllocateRegister();
				const FRegisterIndex NewRegister = Emitter.AllocateRegister();
				const FConstantIndex RefConstant = Emitter.AllocateConstant(Ref);
				const FConstantIndex RetryOnceBlockConstant = Emitter.AllocateConstant(RetryOnceBlockFunction);
				const FConstantIndex FiveConstant = Emitter.AllocateConstant(VInt(5));

				// An effect before the call, so that the effect token the call returns to is not the entry token.
				Emitter.RefGet(OldRegister, RefConstant);
				Emitter.Add(NewRegister, OldRegister, FiveConstant);
				Emitter.RefSet(RefConstant, NewRegister);
				Emitter.Call(
					ScratchRegister, RetryOnceBlockConstant, TArray<FValueOperand>{PlaceholderRegister},
					TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bCalleeYields*/ false);
				Emitter.Unify(PlaceholderRegister, ArgumentRegister);
				Emitter.Add(ResultRegister, ArgumentRegister, FiveConstant);
				Emitter.Return(ResultRegister);
				VFunction& Function = MakeFunction(Context, Emitter);

				FOpResult Result = TransactThenInvoke(Context, Function, VInt(3));
				TestTrue("The function returned 8", Result.IsReturn() && Result.Value.IsInt32() && Result.Value.AsInt32() == 8);
				TestEqual("The native function ran again after the retry", ErrorUnwindTest::NumConcreteCalls, 2);
				TestTrue(
					"The retry rolled back the write before the call, leaving exactly one",
					Ref.Get(Context).IsInt32() && Ref.Get(Context).AsInt32() == 5);
			});
		});

		It("should produce the expected value when a spawned function's native retries its transaction from a lenient suspension", [this]() {
			if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				return;
			}
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				ErrorUnwindTest::Reset();
				VFunction& RetryOnceBlockFunction = ErrorUnwindTest::NewRetryOnceBlockFunction(Context);

				VRef& Ref = VRef::New(Context);
				Ref.SetNonTransactionally(Context, VInt(0));

				FEmptyLocationOpEmitter Emitter(Context, 0, 0);
				const FRegisterIndex PlaceholderRegister = Emitter.AllocateRegister();
				const FRegisterIndex ScratchRegister = Emitter.AllocateRegister();
				const FRegisterIndex OldRegister = Emitter.AllocateRegister();
				const FRegisterIndex NewRegister = Emitter.AllocateRegister();
				const FConstantIndex RefConstant = Emitter.AllocateConstant(Ref);
				const FConstantIndex RetryOnceBlockConstant = Emitter.AllocateConstant(RetryOnceBlockFunction);
				const FConstantIndex FiveConstant = Emitter.AllocateConstant(VInt(5));

				// An effect before the call, so that the effect token the call returns to is not the entry token.
				Emitter.RefGet(OldRegister, RefConstant);
				Emitter.Add(NewRegister, OldRegister, FiveConstant);
				Emitter.RefSet(RefConstant, NewRegister);
				Emitter.Call(
					ScratchRegister, RetryOnceBlockConstant, TArray<FValueOperand>{PlaceholderRegister},
					TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bCalleeYields*/ false);
				Emitter.Unify(PlaceholderRegister, FiveConstant);
				Emitter.Return(FiveConstant);
				VFunction& Function = MakeFunction(Context, Emitter);

				auto Scope = verse::MakeContentScope(nullptr);
				verse::FContentScopeGuard ScopeGuard(Scope);
				FOpResult Result{FOpResult::Error};
				Context.TransactThenEnterVM([&] {
					Result = Function.Spawn(Context, VFunction::Args{});
				});
				TestFalse("The spawn did not end with an error", Result.IsError());
				TestEqual("The native function ran again after the retry", ErrorUnwindTest::NumConcreteCalls, 2);
				TestTrue(
					"The retry rolled back the write before the call, leaving exactly one",
					Ref.Get(Context).IsInt32() && Ref.Get(Context).AsInt32() == 5);
			});
		});
	});
}
#endif
