// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_VERSE_VM
#include "Async/ManualResetEvent.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "Misc/MonotonicTime.h"
#include "TestHelpers.h"
#include "VerseRuntimeTests.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/VerseValueProperty.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMCollectionCycleRequest.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMGlobalHeapCensusRoot.h"
#include "VerseVM/VVMGlobalHeapPtr.h"
#include "VerseVM/VVMGlobalHeapRoot.h"
#include "VerseVM/VVMHeap.h"
#include "VerseVM/VVMNativeStruct.h"
#include "VerseVM/VVMShape.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMNativeStructInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/VVMWeakCellMap.h"

#include <atomic>

// Named rather than anonymous so the using-directive cannot leak into other files in a unity build.
namespace VerseVMConcurrentPostMarkingTests
{
using namespace Verse;

// A gate that holds the Verse collector thread, while armed, wherever a root calls BlockIfArmed.
struct FBlockingGate
{
	std::atomic<bool> bArmed{false};
	std::atomic<int32> NumBlocked{0};
	UE::FManualResetEvent Release;

	void Arm()
	{
		Release.Reset();
		NumBlocked = 0;
		bArmed = true;
	}

	void Disarm()
	{
		bArmed = false;
		Release.Notify();
	}

	void BlockIfArmed()
	{
		if (bArmed)
		{
			++NumBlocked;
			// Bounded, so that a collection that wrongly waits for this fails the test rather than hanging it.
			Release.WaitFor(UE::FMonotonicTimeSpan::FromSeconds(30.0));
			// Close the gate again before the cycle can proceed, so a later armed visit blocks too.
			Release.Reset();
		}
	}
};

// Holds the Verse collector thread in census while armed, which keeps a post-marking outstanding for as long as a test
// wants. Roots cannot be unregistered, so it is created once and then left permanently registered and disarmed.
struct AUTORTFM_DISABLE FBlockingCensusRoot final : FGlobalHeapCensusRoot, FBlockingGate
{
	void ConductCensus() override { BlockIfArmed(); }
};

// Holds the Verse collector thread in root marking while armed, which keeps Verse from terminating, so that
// reachability analysis stays pending across time slices until the test releases it. The collector blocks after the
// heap has handed out external marking, so StartVerseGC does not wait for it.
struct AUTORTFM_DISABLE FBlockingMarkRoot final : FGlobalHeapRoot, FBlockingGate
{
	void Visit(FMarkStackVisitor&) override { BlockIfArmed(); }
	void Visit(FAbstractVisitor&) override {}
};

bool bSavedConcurrentPostMarking = false;

// A string property that observes where and when the engine destroys a native struct that contains it.
class FObservedStrProperty final : public FStrProperty
{
public:
	FObservedStrProperty(FFieldVariant InOwner, const FName& InName)
		: FStrProperty(InOwner, InName)
	{
	}

	static inline std::atomic<int32> NumDestroyed{0};
	static inline std::atomic<int32> NumDestroyedOffGameThread{0};
	static inline std::atomic<int32> NumDestroyedWithBeginDestroyedOwner{0};

protected:
	virtual void DestroyValueInternal(void* Dest) const override
	{
		++NumDestroyed;
		NumDestroyedOffGameThread += !IsInGameThread();
		// The struct must still be intact: it is only destroyed after the collection has destroyed its instances.
		NumDestroyedWithBeginDestroyedOwner += GetOwnerStruct()->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed);
		FStrProperty::DestroyValueInternal(Dest);
	}
};

// Creates a native struct with a property-based destructor, its UVerseStruct and the cells that bind them, and drops
// every reference to them. They can only be collected together, in the next full collection.
AUTORTFM_DISABLE TWeakObjectPtr<UVerseStruct> CreateUnreachableNativeStruct()
{
	FRunningContext Context = FRunningContextPromise{};
	VShape::FieldsMap Fields;
	Fields.Add({Context, VUniqueString::New(Context, "(cache_test:)Value")}, VShape::VEntry::Offset());
	VShape* Shape = VShape::New(Context, MoveTemp(Fields));
	UVerseStruct* Struct = NewObject<UVerseStruct>(GetTransientPackage(), NAME_None, RF_Transient);
	Struct->Shape.Set(Context, *Shape);
	FObservedStrProperty* Property = new FObservedStrProperty(Struct, FName(TEXT("Str")));
	Struct->AddCppProperty(Property);
	Struct->Bind();
	Struct->StaticLink(true);

	VClass& Class = MakeTestClass(Context, {}, Struct);
	VNativeStruct& NativeStruct = VNativeStruct::NewUninitialized(Context, Class.GetOrCreateEmergentTypeForNativeStruct(Context));
	*Property->ContainerPtrToValuePtr<FString>(NativeStruct.GetStruct()) = TEXT("a string long enough to need a heap allocation");
	return Struct;
}

// True while a cycle that has been requested has not completed, which with the blocker armed is the outstanding post-marking.
AUTORTFM_DISABLE bool IsCycleOutstanding()
{
	const FHeap::FSnapshot Snapshot = FHeap::GetSnapshot();
	return Snapshot.CompletedCycleVersion < Snapshot.RequestedCycleVersion;
}

TLazyInitialized<FBlockingCensusRoot> GBlockingCensusRoot;
TLazyInitialized<FBlockingMarkRoot> GBlockingMarkRoot;

// Allocates census cells and does weak reads of them, as a mutator running during marking or post-marking would.
AUTORTFM_DISABLE void MutateWeakMap(FRunningContext Context, VWeakCellMap& Map, int32 Count = 256)
{
	for (int32 Index = 0; Index < Count; ++Index)
	{
		VWeakCellMap& Key = VWeakCellMap::New(Context);
		Map.Add(Context, &Key, &GlobalFalse());
		(void)Map.Find(Context, &Key);
	}
}

// Starts a collection that is not a full purge whose Verse mark is held in root marking, so that its reachability
// analysis is pending after CollectGarbage and spans at least ReleaseAtSlice slices. BetweenSlices (mutator work) runs
// before each slice. Returns the number of slices.
template <typename BetweenSlicesType>
AUTORTFM_DISABLE int32 CollectGarbageInSlices(int32 ReleaseAtSlice, BetweenSlicesType&& BetweenSlices)
{
	FBlockingMarkRoot& MarkRoot = *GBlockingMarkRoot;
	MarkRoot.Arm();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
	int32 SliceIndex = 0;
	const int32 NumSlices = VerseRuntimeTestsCpp::ContinueIncrementalCollection([&] {
		BetweenSlices();
		if (++SliceIndex == ReleaseAtSlice)
		{
			MarkRoot.Disarm();
		}
	});
	MarkRoot.Disarm();
	return NumSlices;
}
} // namespace VerseVMConcurrentPostMarkingTests

BEGIN_DEFINE_SPEC(FVerseVMConcurrentPostMarkingTestFixture, "VerseVMConcurrentPostMarking",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMConcurrentPostMarkingTestFixture)

void FVerseVMConcurrentPostMarkingTestFixture::Define()
{
	using namespace Verse;
	using namespace VerseVMConcurrentPostMarkingTests;

	BeforeEach([] {
		// The suite may run with the CVar on. It picks a native struct's space when it is allocated,
		// so no native struct may stay alive across a change: each test collects what it allocates before changing it back.
		bSavedConcurrentPostMarking = GConcurrentPostMarking;
		VerseRuntimeTestsCpp::EnterFrankenGCContext();
		VerseRuntimeTestsCpp::ExitVMContext();
	});
	AfterEach([] {
		GBlockingMarkRoot->Disarm();
		GBlockingCensusRoot->Disarm();
		VerseRuntimeTestsCpp::EnterVMContext();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		// The full purge above completed any outstanding Verse cycle, which leaving FrankenGC mode does not wait for.
		VerseRuntimeTestsCpp::ResetGlobalProgramAndExitFrankenGCContext();
		CVarConcurrentPostMarking->Set(bSavedConcurrentPostMarking);
	});

	// A collection that is not a full purge finishes its reachability analysis in later time slices, or in
	// FinalizeIncrementalReachabilityAnalysis. Either way it leaves its post-marking outstanding.
	for (const bool bFinalize : {false, true})
	It(bFinalize ? "Finalized collections return before post-marking finishes, and the next collection waits for it" : "Time-sliced collections return before post-marking finishes, and the next collection waits for it", [this, bFinalize] {
		if (!FPlatformProcess::SupportsMultithreading())
		{
			// Without a collector thread termination runs post-marking inline, so the blockers would block this thread.
			AddInfo(TEXT("Needs a Verse collector thread"));
			return;
		}
		if (!TestTrue(TEXT("Incremental reachability is enabled"), GetIncrementalReachabilityAnalysisEnabled()))
		{
			return;
		}

		CVarConcurrentPostMarking->Set(true);
		FBlockingCensusRoot& Root = *GBlockingCensusRoot;
		FBlockingMarkRoot& MarkRoot = *GBlockingMarkRoot;
		Root.Arm();
		MarkRoot.Arm();

		VerseRuntimeTestsCpp::EnterVMContext();
		TGlobalHeapPtr<VWeakCellMap> Map;
		{
			FRunningContext Context = FRunningContextPromise{};
			Map.Set(Context, &VWeakCellMap::New(Context));
			MutateWeakMap(Context, *Map);
		}
		auto MutateBetweenSlices = [&] {
			FRunningContext Context = FRunningContextPromise{};
			MutateWeakMap(Context, *Map, 4);
		};

		// The Verse mark cannot terminate, so reachability analysis is pending when CollectGarbage returns, and
		// the cycle that is being marked does not ask for another collection.
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
		TestTrue(TEXT("Reachability analysis is time-sliced"), IsIncrementalReachabilityAnalysisPending());
		TestFalse(TEXT("A cycle that is still being marked does not ask for another collection"), UE::GC::ShouldFrankenGCRun());
		TestTrue(TEXT("Its Verse cycle is outstanding"), IsCycleOutstanding());
		TestEqual(TEXT("Census has not started"), Root.NumBlocked.load(), 0);

		// The Verse mark terminates in a later slice (or in Finalize). The census is blocked, so that returns only if
		// StopVerseGC does not wait for post-marking: only collections that are not full purges skip the wait,
		// including the slices of one.
		if (bFinalize)
		{
			MutateBetweenSlices();
			FThread Releaser(TEXT("VerseMarkReleaser"), [&] {
				VerseRuntimeTestsCpp::SpinUntil([&] { return MarkRoot.NumBlocked.load() == 1; }, TEXT("the collector thread to reach root marking"));
				MarkRoot.Disarm();
			});
			FinalizeIncrementalReachabilityAnalysis();
			Releaser.Join();
		}
		else
		{
			int32 SliceIndex = 0;
			const int32 NumSlices = VerseRuntimeTestsCpp::ContinueIncrementalCollection([&] {
				MutateBetweenSlices();
				if (++SliceIndex == 3)
				{
					MarkRoot.Disarm();
				}
			});
			TestTrue(TEXT("Termination was reached in a later slice"), NumSlices >= 3);
		}
		TestFalse(TEXT("Reachability analysis is done"), IsIncrementalReachabilityAnalysisPending());
		TestTrue(TEXT("Post-marking is outstanding after the last slice"), IsCycleOutstanding());
		VerseRuntimeTestsCpp::SpinUntil([&] { return Root.NumBlocked.load() == 1; }, TEXT("the collector thread to reach census"));

		// The outstanding cycle is not a request for a new one: Requested == Completed + 1.
		const FHeap::FSnapshot Snapshot = FHeap::GetSnapshot();
		const uint64 OutstandingVersion = Snapshot.RequestedCycleVersion;
		TestEqual(TEXT("Only the outstanding cycle is requested"), OutstandingVersion, Snapshot.CompletedCycleVersion + 1);
		TestFalse(TEXT("An outstanding post-marking does not ask for another collection"), UE::GC::ShouldFrankenGCRun());

		// The mutator keeps running, allocating and doing weak reads, while the collector is in post-marking.
		{
			FRunningContext Context = FRunningContextPromise{};
			MutateWeakMap(Context, *Map);
		}
		TestTrue(TEXT("Post-marking is still outstanding"), IsCycleOutstanding());

		// A request newer than the outstanding cycle does ask for a collection.
		const FCollectionCycleRequest Fresh = FHeap::RequestFreshCollectionCycle();
		TestTrue(TEXT("A fresh request during post-marking asks for another collection"), UE::GC::ShouldFrankenGCRun());

		// Release the outstanding census, then a new collection waits for its cycle to complete. The blocker stays armed,
		// so the fresh cycle that collection runs is held in census (the root re-closes its gate after each release).
		Root.Release.Notify();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
		TestEqual(TEXT("The next collection waited for the outstanding cycle"), FHeap::GetSnapshot().CompletedCycleVersion, OutstandingVersion);
		VerseRuntimeTestsCpp::ContinueIncrementalCollection(MutateBetweenSlices);
		TestTrue(TEXT("That collection's post-marking is outstanding"), IsCycleOutstanding());
		VerseRuntimeTestsCpp::SpinUntil([&] { return Root.NumBlocked.load() == 2; }, TEXT("the collector thread to reach the second census"));
		TestFalse(TEXT("The fresh cycle is not done"), Fresh.IsDone());

		// Release it. While the test thread holds heap access, the tail's census, destructor and sweep handshakes cannot
		// progress, so relinquish access as the engine does while idle in its frame-pacing wait.
		Root.bArmed = false;
		Root.Release.Notify();
		{
			FRunningContext Context = FRunningContextPromise{};
			FIOContext IOContext = Context.RelinquishAccessForManualStackScanning();
			VerseRuntimeTestsCpp::SpinUntil([&] { return Fresh.IsDone(); }, TEXT("the tail to finish while the game thread is idle"));
			IOContext.AcquireAccessForManualStackScanning();
		}

		// With the CVar off, a collection completes its own cycle.
		CVarConcurrentPostMarking->Set(false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		TestTrue(TEXT("The fresh request is done"), Fresh.IsDone());
		VerseRuntimeTestsCpp::ExitVMContext();
	});

	It("Repeated collections with the CVar on complete while a mutator allocates and does weak reads", [this] {
		CVarConcurrentPostMarking->Set(true);
		VerseRuntimeTestsCpp::EnterVMContext();
		TGlobalHeapPtr<VWeakCellMap> Map;
		{
			FRunningContext Context = FRunningContextPromise{};
			Map.Set(Context, &VWeakCellMap::New(Context));
		}
		auto MutateBetweenSlices = [&] {
			FRunningContext Context = FRunningContextPromise{};
			MutateWeakMap(Context, *Map, 4);
		};
		for (int32 Iteration = 0; Iteration < 20; ++Iteration)
		{
			MutateBetweenSlices();
			if (FPlatformProcess::SupportsMultithreading() && GetIncrementalReachabilityAnalysisEnabled() && Iteration % 2)
			{
				// Every other iteration is forced to span several slices.
				TestTrue(TEXT("The collection spans slices"), CollectGarbageInSlices(2, MutateBetweenSlices) >= 2);
			}
			else
			{
				VerseRuntimeTestsCpp::CollectGarbageIncrementally(MutateBetweenSlices);
			}
			UE::GC::ShouldFrankenGCRun();
		}
		CVarConcurrentPostMarking->Set(false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		VerseRuntimeTestsCpp::ExitVMContext();
	});

	It("A full purge waits for the Verse cycle even with the CVar on", [this] {
		if (!FPlatformProcess::SupportsMultithreading())
		{
			AddInfo(TEXT("Needs a Verse collector thread"));
			return;
		}
		CVarConcurrentPostMarking->Set(true);
		FBlockingCensusRoot& Root = *GBlockingCensusRoot;
		Root.Arm();
		VerseRuntimeTestsCpp::EnterVMContext();
		// The full purge cannot return until the census is released.
		FThread Releaser(TEXT("VerseCensusReleaser"), [&] {
			VerseRuntimeTestsCpp::SpinUntil([&] { return Root.NumBlocked.load() == 1; }, TEXT("the collector thread to reach census"));
			Root.Release.Notify();
		});
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		Releaser.Join();
		TestFalse(TEXT("Reachability analysis is done"), IsIncrementalReachabilityAnalysisPending());
		TestFalse(TEXT("The full purge completed the Verse cycle"), IsCycleOutstanding());
		Root.bArmed = false;
		VerseRuntimeTestsCpp::ExitVMContext();
	});

	// The new collection is a full purge or not. Either way the pending cycle is flushed as a full purge, which waits for
	// its Verse cycle; a full purge then also waits for the cycle it runs itself.
	for (const bool bFullPurge : {false, true})
	It(bFullPurge ? "A full purge that flushes a pending incremental collection waits for both Verse cycles" : "A collection started while reachability analysis is pending flushes it as a full purge, which waits for its Verse cycle", [this, bFullPurge] {
		if (!FPlatformProcess::SupportsMultithreading())
		{
			AddInfo(TEXT("Needs a Verse collector thread"));
			return;
		}
		if (!TestTrue(TEXT("Incremental reachability is enabled"), GetIncrementalReachabilityAnalysisEnabled()))
		{
			return;
		}
		CVarConcurrentPostMarking->Set(true);
		FBlockingCensusRoot& Root = *GBlockingCensusRoot;
		FBlockingMarkRoot& MarkRoot = *GBlockingMarkRoot;
		Root.Arm();
		MarkRoot.Arm();
		VerseRuntimeTestsCpp::EnterVMContext();

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
		TestTrue(TEXT("Reachability analysis is time-sliced"), IsIncrementalReachabilityAnalysisPending());
		const uint64 PendingVersion = FHeap::GetSnapshot().RequestedCycleVersion;

		// The flush is a full purge: it finishes the pending cycle, which needs its Verse mark and then its census
		// released. A full purge then waits for its own cycle's census too. Only the releaser does that.
		FThread Releaser(TEXT("VerseReleaser"), [&] {
			VerseRuntimeTestsCpp::SpinUntil([&] { return MarkRoot.NumBlocked.load() == 1; }, TEXT("the collector thread to reach root marking"));
			MarkRoot.Disarm();
			VerseRuntimeTestsCpp::SpinUntil([&] { return Root.NumBlocked.load() == 1; }, TEXT("the collector thread to reach census"));
			if (bFullPurge)
			{
				Root.Release.Notify();
				VerseRuntimeTestsCpp::SpinUntil([&] { return Root.NumBlocked.load() == 2; }, TEXT("the collector thread to reach the second census"));
			}
			Root.Disarm();
		});
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, bFullPurge);
		Releaser.Join();
		TestTrue(TEXT("The flushed cycle completed before the requested one started"), FHeap::GetSnapshot().CompletedCycleVersion >= PendingVersion);
		if (bFullPurge)
		{
			TestFalse(TEXT("Reachability analysis is finished"), IsIncrementalReachabilityAnalysisPending());
			TestEqual(TEXT("Both cycles reached census"), Root.NumBlocked.load(), 2);
			TestFalse(TEXT("The full purge completed both Verse cycles"), IsCycleOutstanding());
		}
		else
		{
			TestEqual(TEXT("The flushed cycle was held in census"), Root.NumBlocked.load(), 1);

			// The requested collection then runs like any other.
			VerseRuntimeTestsCpp::ContinueIncrementalCollection([] {});
		}
		VerseRuntimeTestsCpp::ExitVMContext();
	});

	It("Without a collector thread a collection with the CVar on returns with its cycle complete", [this] {
		if (FPlatformProcess::SupportsMultithreading())
		{
			AddInfo(TEXT("Needs a process without threads"));
			return;
		}
		CVarConcurrentPostMarking->Set(true);
		VerseRuntimeTestsCpp::EnterVMContext();
		// Not a full purge, which would wait regardless of the CVar.
		VerseRuntimeTestsCpp::CollectGarbageIncrementally();
		TestTrue(TEXT("The cycle completed inline"), !IsCycleOutstanding());
		VerseRuntimeTestsCpp::ExitVMContext();
	});

	It("Write barrier properties need no destructor and are not zero-constructed", [this] {
		// A struct whose members are all write barriers is therefore STRUCT_NoDestructor, so its cells need no destructor.
		// Not CPF_ZeroConstructor, so that ClearValue never takes the Memzero path, which would skip the write barrier.
		FVCellProperty* Property = new FVCellProperty(FFieldVariant(static_cast<UObject*>(GetTransientPackage())), FName(TEXT("Property")));
		FArchive Ar;
		Property->Link(Ar);
		TestTrue(TEXT("No destructor"), Property->HasAnyPropertyFlags(CPF_NoDestructor));
		TestFalse(TEXT("Not zero-constructed"), Property->HasAnyPropertyFlags(CPF_ZeroConstructor));
		delete Property;
	});

	It("A native struct and its UScriptStruct collected together are destroyed once with the struct intact, and on the game thread with the CVar on", [this] {
		const bool bSavedCVar = GConcurrentPostMarking;
		for (const bool bConcurrentPostMarking : {false, true})
		for (const bool bTimeSliced : {false, true})
		{
			if (bTimeSliced && (!FPlatformProcess::SupportsMultithreading() || !GetIncrementalReachabilityAnalysisEnabled()))
			{
				continue;
			}
			CVarConcurrentPostMarking->Set(bConcurrentPostMarking);
			FObservedStrProperty::NumDestroyed = 0;
			FObservedStrProperty::NumDestroyedOffGameThread = 0;
			FObservedStrProperty::NumDestroyedWithBeginDestroyedOwner = 0;
			VerseRuntimeTestsCpp::EnterVMContext();
			TWeakObjectPtr<UVerseStruct> Struct = CreateUnreachableNativeStruct();
			TestTrue(TEXT("The cell has a destructor to run"), Struct->StructFlags & STRUCT_NoDestructor ? false : true);
			if (bTimeSliced)
			{
				// It is destroyed when the Verse mark terminates in a later slice, before the UScriptStruct can be purged.
				TestTrue(TEXT("The collection spans slices"), CollectGarbageInSlices(2, [] {}) >= 2);
				TestEqual(TEXT("The destructor ran once by then"), FObservedStrProperty::NumDestroyed.load(), 1);
			}
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
			TestFalse(TEXT("The struct type was collected too"), Struct.IsValid());
			TestEqual(TEXT("The destructor ran once"), FObservedStrProperty::NumDestroyed.load(), 1);
			if (bConcurrentPostMarking)
			{
				TestEqual(TEXT("On the game thread"), FObservedStrProperty::NumDestroyedOffGameThread.load(), 0);
			}
			TestEqual(TEXT("While the struct was intact"), FObservedStrProperty::NumDestroyedWithBeginDestroyedOwner.load(), 0);
			VerseRuntimeTestsCpp::ExitVMContext();
		}
		CVarConcurrentPostMarking->Set(bSavedCVar);
	});
}
#endif // WITH_VERSE_VM
