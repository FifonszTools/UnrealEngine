// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHelpers.h"
#include "Tests/VVMValuePrintingTestObject.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollectionSchema.h"
#include "UObject/ReachabilityAnalysis.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/VerseValueProperty.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerseRuntimeTests.h"
#include "VerseVM/Inline/VVMAbstractVisitorInline.h"
#include "VerseVM/Inline/VVMMarkStackVisitorInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/Inline/VVMVerseClassInline.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMNativeRef.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMRestValue.h"
#include "VerseVM/VVMShape.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMWriteBarrier.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

// These tests use a test-local intrinsic UClass, which isn't supported in constinit-UObject builds.
#if (WITH_VERSE_VM && !UE_WITH_CONSTINIT_UOBJECT) || defined(__INTELLISENSE__)

BEGIN_DEFINE_SPEC(FVerseVMUObjectTestFixture,
	"VerseVMUObjectTests",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMUObjectTestFixture)

class UObjectTestsClass : public UObject
{
	DECLARE_CLASS_INTRINSIC_NO_CTOR(UObjectTestsClass,
		UObject,
		CLASS_Transient,
		TEXT("/Script/CoreUObject"));

public:
	UObjectTestsClass(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get())
	{
		// This can be invoked prior to ulang being initialized.
		if (bRunningTests)
		{
			Index = CreatedCount;
			CreatedCount++;
			// ULANG_LOGF(Display, "Created object %d", Index);
		}
	}

	UObjectTestsClass(FVTableHelper& Helper)
	{
		// This can be invoked prior to ulang being initialized.
		if (bRunningTests)
		{
			Index = CreatedCount;
			CreatedCount++;
			// ULANG_LOGF(Display, "Created object %d", Index);
		}
	}

	~UObjectTestsClass()
	{
		if (bRunningTests)
		{
			// ULANG_LOGF(Display, "Destroyed object %d", Index);
			DestroyedCount++;
		}
	}

	int32 Index;
	Verse::TWriteBarrier<Verse::VValue> Value;
	TArray<Verse::TWriteBarrier<Verse::VValue>> ValueArray;
	Verse::VRestValue RestValue{Verse::VRestValue::UnreachableIfClosed, 0};
	TObjectPtr<UObject> ObjectPtr;

	static std::atomic<int32> CreatedCount;
	static std::atomic<int32> DestroyedCount;
	static std::atomic<bool> bRunningTests;

	static void ResetCounts()
	{
		CreatedCount = 0;
		DestroyedCount = 0;
	}
};

std::atomic<int32> UObjectTestsClass::CreatedCount = 0;
std::atomic<int32> UObjectTestsClass::DestroyedCount = 0;
std::atomic<bool> UObjectTestsClass::bRunningTests = false;

IMPLEMENT_INTRINSIC_CLASS(UObjectTestsClass, NO_API, UObject, COREUOBJECT_API, TEXT("/Script/CoreUObject"),
	{
		Class->CppClassStaticFunctions = UOBJECT_CPPCLASS_STATICFUNCTIONS_FORCLASS(UObjectTestsClass);
		UE::GC::DeclareIntrinsicMembers(Class, {UE_GC_MEMBER(UObjectTestsClass, RestValue), UE_GC_MEMBER(UObjectTestsClass, Value), UE_GC_MEMBER(UObjectTestsClass, ValueArray), UE_GC_MEMBER(UObjectTestsClass, ObjectPtr)});
	});

struct AUTORTFM_DISABLE VVerseUObjectTestsCell : Verse::VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(, Verse::VCell);
	static Verse::TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	Verse::TWriteBarrier<Verse::VValue> Thing;
	Verse::TWriteBarrier<Verse::TAux<int32>> AuxThing;

	static VVerseUObjectTestsCell& New(Verse::FAllocationContext Context, UObject* Thing)
	{
		check(Thing);
		return *new (Context.Allocate(Verse::FHeap::DestructorSpace, sizeof(VVerseUObjectTestsCell))) VVerseUObjectTestsCell(Context, Thing);
	}

	static std::atomic<int32> CreatedCount;
	static std::atomic<int32> DestroyedCount;

	static void ResetCounts()
	{
		CreatedCount = 0;
		DestroyedCount = 0;
	}

private:
	VVerseUObjectTestsCell(Verse::FAllocationContext Context, UObject* Thing)
		: Verse::VCell(Context, &GlobalTrivialEmergentType.Get(Context))
		, Thing(Context, Verse::VValue(Thing))
		, AuxThing(Context, new(Context.AllocateAuxCell(sizeof(int32))) int32(42))
	{
		CreatedCount++;
		check(Thing);
	}

	~VVerseUObjectTestsCell()
	{
		DestroyedCount++;
	}
};

template <typename TVisitor>
void VVerseUObjectTestsCell::VisitReferencesImpl(TVisitor& Visitor)
{
	Visitor.Visit(Thing, TEXT("Thing"));
	Visitor.VisitAux(AuxThing.Get().GetPtr(), TEXT("AuxThing"));
}

std::atomic<int32> VVerseUObjectTestsCell::CreatedCount = 0;
std::atomic<int32> VVerseUObjectTestsCell::DestroyedCount = 0;

DEFINE_DERIVED_VCPPCLASSINFO(VVerseUObjectTestsCell);
Verse::TGlobalTrivialEmergentTypePtr<&VVerseUObjectTestsCell::StaticCppClassInfo> VVerseUObjectTestsCell::GlobalTrivialEmergentType;

namespace UE::GC::Test
{
	// Internal GC function that can only be used for GC testing purposes
	COREUOBJECT_API bool IsMaybeUnreachable(const UObject* Object);
}

namespace VerseVMUObjectTests
{
	/** Enables incremental reachability analysis with a time limit short enough to make it take more than one iteration */
	struct FScopedIncrementalReachability
	{
		const bool bWasEnabled;
		const float PreviousTimeLimit;

		FScopedIncrementalReachability()
			: bWasEnabled(GetIncrementalReachabilityAnalysisEnabled())
			, PreviousTimeLimit(GetReachabilityAnalysisTimeLimit())
		{
			SetIncrementalReachabilityAnalysisEnabled(true);
			SetReachabilityAnalysisTimeLimit(0.0001f);
		}
		~FScopedIncrementalReachability()
		{
			SetReachabilityAnalysisTimeLimit(PreviousTimeLimit);
			SetIncrementalReachabilityAnalysisEnabled(bWasEnabled);
		}
	};

	/**
	 * Creates enough objects kept alive by the returned root object to make incremental reachability analysis take more than one iteration.
	 * Returns null, without allocating anything, if the UObject array doesn't have room for them (gc.MaxObjectsInProgram is small by default).
	 */
	AUTORTFM_DISABLE UObjectTestsClass* CreateReachabilityBallast(Verse::FAllocationContext Context)
	{
		constexpr int32 NumObjectsPerLevel = 256;
		constexpr int32 NumBallastObjects = 1 + NumObjectsPerLevel + NumObjectsPerLevel * NumObjectsPerLevel;
		// Room for the objects the tests allocate besides the ballast
		constexpr int32 MinAvailableObjectsAfterBallast = 1024;
		if (GUObjectArray.GetObjectArrayEstimatedAvailable() < NumBallastObjects + MinAvailableObjectsAfterBallast)
		{
			return nullptr;
		}
		UObjectTestsClass* Ballast = NewObject<UObjectTestsClass>();
		Ballast->AddToRoot();
		for (int32 ChildIndex = 0; ChildIndex < NumObjectsPerLevel; ++ChildIndex)
		{
			UObjectTestsClass* Child = NewObject<UObjectTestsClass>();
			for (int32 GrandchildIndex = 0; GrandchildIndex < NumObjectsPerLevel; ++GrandchildIndex)
			{
				Child->ValueArray.Emplace(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
			}
			Ballast->ValueArray.Emplace(Context, Verse::VValue(Child));
		}
		return Ballast;
	}

	/** Runs incremental reachability analysis to completion and purges what it found unreachable */
	void FinishIncrementalGC()
	{
		while (IsIncrementalReachabilityAnalysisPending())
		{
			PerformIncrementalReachabilityAnalysis(GetReachabilityAnalysisTimeLimit());
		}
		if (IsIncrementalPurgePending())
		{
			IncrementalPurgeGarbage(/*bUseTimeLimit =*/ false);
		}
	}

	/** Cluster with two objects besides its root, the first of which references a Verse cell that references an object outside of the cluster */
	struct AUTORTFM_DISABLE FClusterWithCell
	{
		UObjectTestsClass* Root = nullptr;
		UObjectTestsClass* CellOwner = nullptr;
		UObjectTestsClass* OtherMember = nullptr;
		TWeakObjectPtr<UObjectTestsClass> ObjectReferencedByCell;

		/** Returns false if the cluster wasn't created as expected */
		bool Create(Verse::FAllocationContext Context)
		{
			Root = NewObject<UObjectTestsClass>();
			CellOwner = NewObject<UObjectTestsClass>();
			OtherMember = NewObject<UObjectTestsClass>();
			Root->ObjectPtr = CellOwner;
			CellOwner->ObjectPtr = OtherMember;
			ObjectReferencedByCell = NewObject<UObjectTestsClass>();
			CellOwner->Value.Set(Context, Verse::VValue(VVerseUObjectTestsCell::New(Context, ObjectReferencedByCell.Get())));

			// Relies on the default gc.CreateGCClusters and gc.MinGCClusterSize (the cluster has two objects besides its root)
			Root->CreateCluster();
			const FUObjectCluster* Cluster = GUObjectClusters.GetObjectCluster(Root);
			return Cluster && Cluster->GetObjects().Num() == 2 && Cluster->GetMutableCells().Num() == 1;
		}
	};
} // namespace VerseVMUObjectTests

void FVerseVMUObjectTestFixture::Define()
{
	constexpr uint32 ChildObjectCount = 100;
	constexpr uint32 GCCount = 20;

	Describe("verse.UObjectLeniency", [this]() {
		It("is mirrored into GUObjectLeniency when set", [this]() {
			const bool bOriginal = Verse::CVarUObjectLeniency.GetValueOnAnyThread();
			TestEqual(TEXT("The mirror starts out equal to the CVar"), Verse::GUObjectLeniency, bOriginal);
			Verse::CVarUObjectLeniency->Set(!bOriginal, ECVF_SetByCode);
			TestEqual(TEXT("Setting the CVar updates the mirror"), Verse::GUObjectLeniency, !bOriginal);
			Verse::CVarUObjectLeniency->Set(bOriginal, ECVF_SetByCode);
			TestEqual(TEXT("Restoring the CVar restores the mirror"), Verse::GUObjectLeniency, bOriginal);
		});
	});

	Describe("Franken GC/UObject Test", [this]() {
		It("Enable Franken GC", []() {
			VerseRuntimeTestsCpp::EnterFrankenGCContext();

			// Avoid counting the creation of the CDO.
			UObjectTestsClass::bRunningTests = true;
		});

		It("UObject detection in VValues", []() {
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};

			UObjectTestsClass::ResetCounts();
			VVerseUObjectTestsCell::ResetCounts();

			UObjectTestsClass* RootObject = NewObject<UObjectTestsClass>();
			RootObject->AddToRoot();
			for (uint32 Idx = 0; Idx < ChildObjectCount; ++Idx)
			{
				RootObject->ValueArray.Emplace(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
				{
					UObjectTestsClass* ChildObject = NewObject<UObjectTestsClass>();
					// This is useful to test garbage detection from VCells.  However, if left enabled, this will
					// cause warning on the build farm.
					// if (Idx == 0)
					// {
					// 	UObjectTestsClass* GarbageChildObject = NewObject<UObjectTestsClass>();
					// 	GarbageChildObject->MarkAsGarbage();
					// 	ChildObject->ObjectPtr = GarbageChildObject;
					// }
					RootObject->ValueArray.Emplace(Context, Verse::VValue(VVerseUObjectTestsCell::New(Context, ChildObject)));
				}
			}
			RootObject->Value.Set(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
			RootObject->RestValue.Set(Context, Verse::VValue(NewObject<UObjectTestsClass>()));

			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				// ULANG_LOGF(Display, "GC %d", Idx);
				check(UObjectTestsClass::DestroyedCount == 0);
				check(VVerseUObjectTestsCell::DestroyedCount == 0);
			}

			// Run a collection with garbage tracking
			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("gc.GarbageReferenceTrackingEnabled"));
			if (CVar != nullptr)
			{
				int OldValue = CVar->GetInt();
				CVar->Set(1);
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				// ULANG_LOGF(Display, "GC %d", Idx);
				check(UObjectTestsClass::DestroyedCount == 0);
				check(VVerseUObjectTestsCell::DestroyedCount == 0);
				CVar->Set(OldValue);
			}

			// Run a collection with the debug processor, which visits VCells itself rather than shipping them to the Verse GC
			// (The CVar name is confusing: it controls a variable named `GForceEnableDebugGCProcessor`.)
			CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("gc.ForceEnableGCProcessor"));
			if (CVar != nullptr)
			{
				int OldValue = CVar->GetInt();
				CVar->Set(1);
				for (uint32 Idx = 0; Idx < GCCount; ++Idx)
				{
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
					// ULANG_LOGF(Display, "GC %d", Idx);
					check(UObjectTestsClass::DestroyedCount == 0);
					check(VVerseUObjectTestsCell::DestroyedCount == 0);

					// Probabilistically check that the aux allocations haven't been freed.
					for (Verse::TWriteBarrier<Verse::VValue>& Value : RootObject->ValueArray)
					{
						if (VVerseUObjectTestsCell* ChildCell = Value.Get().DynamicCast<VVerseUObjectTestsCell>())
						{
							check(*ChildCell->AuxThing.Get() == 42);
						}
					}
				}
				CVar->Set(OldValue);
			}

			RootObject->RemoveFromRoot();

			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				// ULANG_LOGF(Display, "GC %d", Idx);
			}
			check(UObjectTestsClass::DestroyedCount == UObjectTestsClass::CreatedCount);
			check(VVerseUObjectTestsCell::DestroyedCount == VVerseUObjectTestsCell::CreatedCount);
		});

		It("Incremental Franken GC", []() {
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};

			bool bOldIncremental = GetIncrementalReachabilityAnalysisEnabled();
			SetIncrementalReachabilityAnalysisEnabled(true);

			UObjectTestsClass::ResetCounts();
			VVerseUObjectTestsCell::ResetCounts();

			uint32 GCs = 0;

			UObjectTestsClass* RootObject = NewObject<UObjectTestsClass>();
			RootObject->AddToRoot();
			while (GCs < GCCount)
			{
				if (verse::CanAllocateUObjects())
				{
					for (uint32 J = 0; J < ChildObjectCount; ++J)
					{
						RootObject->ValueArray.Emplace(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
						{
							UObjectTestsClass* ChildObject = NewObject<UObjectTestsClass>();
							RootObject->ValueArray.Emplace(Context, Verse::VValue(VVerseUObjectTestsCell::New(Context, ChildObject)));
						}
					}
					RootObject->Value.Set(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
					RootObject->RestValue.Set(Context, Verse::VValue(NewObject<UObjectTestsClass>()));
				}

				if (IsIncrementalPurgePending())
				{
					IncrementalPurgeGarbage(false);
					++GCs;
				}
				else if (IsIncrementalReachabilityAnalysisPending())
				{
					float TimeLimit = GetReachabilityAnalysisTimeLimit();
					if (UE_BUILD_DEBUG)
					{
						TimeLimit *= 4.0f;
					}
					PerformIncrementalReachabilityAnalysis(TimeLimit);
				}
				else
				{
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);
				}
			}

			RootObject->RemoveFromRoot();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			SetIncrementalReachabilityAnalysisEnabled(bOldIncremental);
		});

		// Clustered objects aren't traversed so a Verse cell referenced only by a clustered object is kept alive by the cluster's list of mutable
		// cells, which can only be processed once the Verse GC has started. Each case keeps the cluster alive at the start of reachability analysis
		// in a different way.
		enum class EKeepAlive
		{
			RootedClusterRoot,
			RootedClusterMember,
			ClusterMemberWithKeepFlags
		};
		const TPair<EKeepAlive, const TCHAR*> KeepAliveCases[] = {
			{EKeepAlive::RootedClusterRoot, TEXT("rooted cluster root")},
			{EKeepAlive::RootedClusterMember, TEXT("rooted cluster member")},
			{EKeepAlive::ClusterMemberWithKeepFlags, TEXT("cluster member with keep flags")}};
		for (const TPair<EKeepAlive, const TCHAR*>& KeepAliveCase : KeepAliveCases)
		{
			const EKeepAlive KeepAlive = KeepAliveCase.Key;
			It(FString::Printf(TEXT("Verse cells referenced by a cluster kept by a %s"), KeepAliveCase.Value), [this, KeepAlive]() {
				Verse::FRunningContext Context = Verse::FRunningContextPromise{};

				UObjectTestsClass::ResetCounts();
				VVerseUObjectTestsCell::ResetCounts();

				UObjectTestsClass* ClusterRoot = NewObject<UObjectTestsClass>();
				UObjectTestsClass* CellOwner = NewObject<UObjectTestsClass>();
				UObjectTestsClass* OtherMember = NewObject<UObjectTestsClass>();
				ClusterRoot->ObjectPtr = CellOwner;
				CellOwner->ObjectPtr = OtherMember;
				TWeakObjectPtr<UObjectTestsClass> ObjectReferencedByCell = NewObject<UObjectTestsClass>();
				CellOwner->Value.Set(Context, Verse::VValue(VVerseUObjectTestsCell::New(Context, ObjectReferencedByCell.Get())));

				// Relies on the default gc.CreateGCClusters and gc.MinGCClusterSize (the cluster has two objects besides its root)
				ClusterRoot->CreateCluster();
				const FUObjectCluster* Cluster = GUObjectClusters.GetObjectCluster(ClusterRoot);
				if (!TestNotNull(TEXT("The cluster was created"), Cluster))
				{
					return;
				}
				TestEqual(TEXT("Both members are in the cluster"), Cluster->GetObjects().Num(), 2);
				TestEqual(TEXT("The cell is one of the cluster's mutable cells"), Cluster->GetMutableCells().Num(), 1);

				// The object kept alive is never the one referencing the cell
				UObject* KeptObject = (KeepAlive == EKeepAlive::RootedClusterRoot) ? ClusterRoot : OtherMember;
				EObjectFlags KeepFlags = GARBAGE_COLLECTION_KEEPFLAGS;
				if (KeepAlive == EKeepAlive::ClusterMemberWithKeepFlags)
				{
					// Explicit because the default keep flags are RF_NoFlags outside of the editor
					KeptObject->SetFlags(RF_Standalone);
					KeepFlags |= RF_Standalone;
				}
				else
				{
					KeptObject->AddToRoot();
				}

				for (uint32 Idx = 0; Idx < GCCount; ++Idx)
				{
					CollectGarbage(KeepFlags);
				}
				TestEqual(TEXT("The cell was kept by the cluster"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
				TestTrue(TEXT("The object referenced by the cell was kept by the cluster"), ObjectReferencedByCell.IsValid());
				TestEqual(TEXT("No objects were destroyed"), UObjectTestsClass::DestroyedCount.load(), 0);

				if (KeepAlive == EKeepAlive::ClusterMemberWithKeepFlags)
				{
					KeptObject->ClearFlags(RF_Standalone);
				}
				else
				{
					KeptObject->RemoveFromRoot();
				}

				for (uint32 Idx = 0; Idx < GCCount; ++Idx)
				{
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				}
				TestFalse(TEXT("The object referenced by the cell is collected with the cluster"), ObjectReferencedByCell.IsValid());
				TestEqual(TEXT("All objects were destroyed"), UObjectTestsClass::DestroyedCount.load(), UObjectTestsClass::CreatedCount.load());
				TestEqual(TEXT("The cell was destroyed"), VVerseUObjectTestsCell::DestroyedCount.load(), VVerseUObjectTestsCell::CreatedCount.load());
			});
		}

		// The barrier marks the root of an unreached cluster, which queues the cluster to have its references (including its mutable cells) processed
		It("Verse cells referenced by a cluster reached by the GC barrier during incremental reachability analysis", [this]() {
			using namespace VerseVMUObjectTests;
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			FScopedIncrementalReachability ScopedIncrementalReachability;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			VVerseUObjectTestsCell::ResetCounts();
			UObjectTestsClass* Ballast = CreateReachabilityBallast(Context);
			if (!Ballast)
			{
				AddInfo(FString::Printf(TEXT("Skipped: the UObject array doesn't have room for the reachability ballast (%d slots available)"), GUObjectArray.GetObjectArrayEstimatedAvailable()));
				return;
			}
			FClusterWithCell Cluster;
			if (TestTrue(TEXT("The cluster was created with the cell as one of its mutable cells"), Cluster.Create(Context)))
			{
				// Nothing references the cluster when GC starts
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge =*/ false);
				if (TestTrue(TEXT("Reachability analysis is still in progress after its first iteration"), IsIncrementalReachabilityAnalysisPending()))
				{
					TestTrue(TEXT("The cluster wasn't reached before the barrier marks it"), UE::GC::Test::IsMaybeUnreachable(Cluster.Root));
					Cluster.OtherMember->MarkAsReachable();
				}
				FinishIncrementalGC();
				TestEqual(TEXT("The cell was kept by the cluster"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
				TestTrue(TEXT("The object referenced by the cell was kept by the cluster"), Cluster.ObjectReferencedByCell.IsValid());
			}

			// The barrier only kept the cluster alive for the GC it marked it in
			Ballast->RemoveFromRoot();
			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
			TestFalse(TEXT("The object referenced by the cell is collected with the cluster"), Cluster.ObjectReferencedByCell.IsValid());
			TestEqual(TEXT("The cell was destroyed"), VVerseUObjectTestsCell::DestroyedCount.load(), VVerseUObjectTestsCell::CreatedCount.load());
		});

		// The added object isn't processed individually once it's in the cluster, so the cluster needs to be processed again for its new mutable cell
		It("Verse cells referenced by an object added to a kept cluster during incremental reachability analysis", [this]() {
			using namespace VerseVMUObjectTests;
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			FScopedIncrementalReachability ScopedIncrementalReachability;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			VVerseUObjectTestsCell::ResetCounts();
			UObjectTestsClass* Ballast = CreateReachabilityBallast(Context);
			if (!Ballast)
			{
				AddInfo(FString::Printf(TEXT("Skipped: the UObject array doesn't have room for the reachability ballast (%d slots available)"), GUObjectArray.GetObjectArrayEstimatedAvailable()));
				return;
			}
			UObjectTestsClass* ClusterRoot = NewObject<UObjectTestsClass>();
			UObjectTestsClass* FirstMember = NewObject<UObjectTestsClass>();
			UObjectTestsClass* SecondMember = NewObject<UObjectTestsClass>();
			ClusterRoot->ObjectPtr = FirstMember;
			FirstMember->ObjectPtr = SecondMember;
			// Relies on the default gc.CreateGCClusters and gc.MinGCClusterSize (the cluster has two objects besides its root)
			ClusterRoot->CreateCluster();
			const FUObjectCluster* Cluster = GUObjectClusters.GetObjectCluster(ClusterRoot);
			TWeakObjectPtr<UObjectTestsClass> AddedObject;
			TWeakObjectPtr<UObjectTestsClass> ObjectReferencedByCell;
			if (TestTrue(TEXT("The cluster was created"), Cluster && Cluster->GetObjects().Num() == 2))
			{
				ClusterRoot->AddToRoot();
				AddedObject = NewObject<UObjectTestsClass>();
				ObjectReferencedByCell = NewObject<UObjectTestsClass>();
				AddedObject->Value.Set(Context, Verse::VValue(VVerseUObjectTestsCell::New(Context, ObjectReferencedByCell.Get())));

				// Nothing references the object when GC starts
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge =*/ false);
				if (TestTrue(TEXT("Reachability analysis is still in progress after its first iteration"), IsIncrementalReachabilityAnalysisPending()))
				{
					TestTrue(TEXT("The object wasn't reached before it's added to the cluster"), UE::GC::Test::IsMaybeUnreachable(AddedObject.Get()));
					// The cluster keeps its objects alive so nothing needs to reference the added object. A reference assigned during GC would also mark the
					// object through the GC barrier, which would process its cell no matter what the cluster does.
					AddedObject->AddToCluster(SecondMember);
					Cluster = GUObjectClusters.GetObjectCluster(ClusterRoot);
					TestTrue(TEXT("The added object's cell is one of the cluster's mutable cells"), Cluster && Cluster->GetObjects().Num() == 3 && Cluster->GetMutableCells().Num() == 1);
				}
				FinishIncrementalGC();
				TestTrue(TEXT("The added object was kept by the cluster"), AddedObject.IsValid());
				TestEqual(TEXT("The cell was kept by the cluster"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
				// A cell that wasn't kept is still one of the cluster's mutable cells, so the cluster can't be kept for more GCs
				if (TestTrue(TEXT("The object referenced by the cell was kept by the cluster"), ObjectReferencedByCell.IsValid()))
				{
					for (uint32 Idx = 0; Idx < GCCount; ++Idx)
					{
						CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
					}
					TestEqual(TEXT("The cell keeps being kept by the cluster"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
					TestTrue(TEXT("The object referenced by the cell keeps being kept by the cluster"), ObjectReferencedByCell.IsValid());
				}
				ClusterRoot->RemoveFromRoot();
			}

			Ballast->RemoveFromRoot();
			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
			TestFalse(TEXT("The added object is collected with the cluster"), AddedObject.IsValid());
			TestFalse(TEXT("The object referenced by the cell is collected with the cluster"), ObjectReferencedByCell.IsValid());
			TestEqual(TEXT("The cell was destroyed"), VVerseUObjectTestsCell::DestroyedCount.load(), VVerseUObjectTestsCell::CreatedCount.load());
		});

		// A cluster dissolved during GC is kept alive for the rest of it, but its former objects aren't processed so its mutable cells have to be marked when it's dissolved
		It("Verse cells referenced by a cluster dissolved during incremental reachability analysis", [this]() {
			using namespace VerseVMUObjectTests;
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			FScopedIncrementalReachability ScopedIncrementalReachability;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			VVerseUObjectTestsCell::ResetCounts();
			UObjectTestsClass* Ballast = CreateReachabilityBallast(Context);
			if (!Ballast)
			{
				AddInfo(FString::Printf(TEXT("Skipped: the UObject array doesn't have room for the reachability ballast (%d slots available)"), GUObjectArray.GetObjectArrayEstimatedAvailable()));
				return;
			}
			FClusterWithCell Cluster;
			TWeakObjectPtr<UObjectTestsClass> CellOwner;
			if (TestTrue(TEXT("The cluster was created with the cell as one of its mutable cells"), Cluster.Create(Context)))
			{
				CellOwner = Cluster.CellOwner;
				// Nothing references the cluster when GC starts
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge =*/ false);
				if (TestTrue(TEXT("Reachability analysis is still in progress after its first iteration"), IsIncrementalReachabilityAnalysisPending()))
				{
					TestTrue(TEXT("The cluster wasn't reached before it's dissolved"), UE::GC::Test::IsMaybeUnreachable(Cluster.Root));
					GUObjectClusters.DissolveCluster(Cluster.Root);
					TestFalse(TEXT("The cluster was dissolved"), Cluster.Root->HasAnyInternalFlags(EInternalObjectFlags::ClusterRoot));
				}
				FinishIncrementalGC();
				TestTrue(TEXT("The object referencing the cell was kept"), CellOwner.IsValid());
				TestEqual(TEXT("The cell was kept by the dissolved cluster"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
				TestTrue(TEXT("The object referenced by the cell was kept by the dissolved cluster"), Cluster.ObjectReferencedByCell.IsValid());
			}

			// Nothing references the formerly clustered objects in the next GC
			Ballast->RemoveFromRoot();
			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
			TestFalse(TEXT("The object referencing the cell is collected"), CellOwner.IsValid());
			TestFalse(TEXT("The object referenced by the cell is collected"), Cluster.ObjectReferencedByCell.IsValid());
			TestEqual(TEXT("The cell was destroyed"), VVerseUObjectTestsCell::DestroyedCount.load(), VVerseUObjectTestsCell::CreatedCount.load());
		});

		// A cluster with a garbage root is dissolved when GC starts so a kept object that was in it has its cells processed as a regular object
		It("Verse cells referenced by a kept object of a cluster whose root is garbage", [this]() {
			using namespace VerseVMUObjectTests;
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			VVerseUObjectTestsCell::ResetCounts();
			FClusterWithCell Cluster;
			if (!TestTrue(TEXT("The cluster was created with the cell as one of its mutable cells"), Cluster.Create(Context)))
			{
				return;
			}
			TWeakObjectPtr<UObjectTestsClass> ClusterRoot = Cluster.Root;
			TWeakObjectPtr<UObjectTestsClass> OtherMember = Cluster.OtherMember;
			Cluster.CellOwner->AddToRoot();
			Cluster.Root->MarkAsGarbage();

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			// A cell that wasn't kept would be visited through its (still kept) owner in the next GC
			if (Cluster.ObjectReferencedByCell.IsValid())
			{
				for (uint32 Idx = 1; Idx < GCCount; ++Idx)
				{
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				}
			}
			TestFalse(TEXT("The garbage cluster root is collected"), ClusterRoot.IsValid(/*bEvenIfGarbage =*/ true));
			TestTrue(TEXT("The object referenced by the kept object is kept"), OtherMember.IsValid());
			TestEqual(TEXT("The cell was kept by the formerly clustered object"), VVerseUObjectTestsCell::DestroyedCount.load(), 0);
			TestTrue(TEXT("The object referenced by the cell was kept"), Cluster.ObjectReferencedByCell.IsValid());

			Cluster.CellOwner->RemoveFromRoot();
			for (uint32 Idx = 0; Idx < GCCount; ++Idx)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
			TestFalse(TEXT("The object referenced by the cell is collected"), Cluster.ObjectReferencedByCell.IsValid());
			TestEqual(TEXT("The cell was destroyed"), VVerseUObjectTestsCell::DestroyedCount.load(), VVerseUObjectTestsCell::CreatedCount.load());
		});

		It("Disable Franken GC", []() {
			VerseRuntimeTestsCpp::ResetGlobalProgramAndExitFrankenGCContext();
		});
	});

	Describe("VNativeRef::Get", [this]() {
		It("should raise when a property holds a null UObject", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				// Reusing an existing property in UVVMValuePrintingTestObject for testing.
				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				FObjectProperty* Property = CastFieldChecked<FObjectProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("OtherObject")));
				TestNull("OtherObject starts null", Property->GetObjectPropertyValue_InContainer(Object));

				{
					FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_NativeInternal};
					TestTrue("Get reports an error", VNativeRef::Get(Context, Object, Property).IsError());

					TestEqual("One message was raised", Recorder.Messages.Num(), 1);
					if (Recorder.Messages.Num() == 1)
					{
						TestEqual("The message names the field", Recorder.Messages[0],
							TEXT("Null UObject encountered reading field 'OtherObject'."));
					}
				}

				// A populated property reads back, so the error above is specific to the null rather
				// than to the property kind.
				UVVMValuePrintingTestObject* Other = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Property->SetObjectPropertyValue_InContainer(Object, Other);
				{
					FScopedRuntimeErrorRecorder Recorder{};
					const FOpResult Result = VNativeRef::Get(Context, Object, Property);
					TestTrue("Get reads a populated property back",
						Result.IsReturn() && Result.Value.ExtractUObject() == Other);
				}
			});
		});
	});

	Describe("VNativeRef::Peek", [this]() {
		It("should read a null UObject property as uninitialized VValue", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				// Reusing an existing property in UVVMValuePrintingTestObject for testing.
				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				FObjectProperty* Property = CastFieldChecked<FObjectProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("OtherObject")));
				TestNull("OtherObject starts null", Property->GetObjectPropertyValue_InContainer(Object));

				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("Peek reads the null property as uninitialized",
						VNativeRef::Peek(Context, Object, Property).IsUninitialized());
				}

				// A populated property reads back, so the result above is specific to the null rather
				// than to the property kind.
				UVVMValuePrintingTestObject* Other = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Property->SetObjectPropertyValue_InContainer(Object, Other);
				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("Peek reads a populated property back",
						VNativeRef::Peek(Context, Object, Property).ExtractUObject() == Other);
				}
			});
		});
	});

	Describe("UVerseClass::LoadField", [this]() {
		It("should raise when a native property holds a null UObject", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				// Reusing an existing property in UVVMValuePrintingTestObject for testing.
				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				FObjectProperty* Property = CastFieldChecked<FObjectProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("OtherObject")));
				TestNull("OtherObject starts null", Property->GetObjectPropertyValue_InContainer(Object));

				const VShape::VEntry Entry = VShape::VEntry::Property(Property);

				{
					FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_NativeInternal};
					TestTrue("LoadField reports an error",
						UVerseClass::LoadField(Context, Object, &Entry).IsError());

					TestEqual("One message was raised", Recorder.Messages.Num(), 1);
					if (Recorder.Messages.Num() == 1)
					{
						TestEqual("The message names the field, its type and the object", Recorder.Messages[0],
							FString::Printf(TEXT("Uninitialized value reading field 'OtherObject' of type 'TObjectPtr<UVVMValuePrintingTestObject>' on '%ls'."),
								*Object->GetPathName()));
					}
				}

				// A populated property reads back, so the error above is specific to the null rather
				// than to the property kind.
				UVVMValuePrintingTestObject* Other = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Property->SetObjectPropertyValue_InContainer(Object, Other);
				{
					FScopedRuntimeErrorRecorder Recorder{};
					const FOpResult Result = UVerseClass::LoadField(Context, Object, &Entry);
					TestTrue("LoadField reads a populated property back",
						Result.IsReturn() && Result.Value.ExtractUObject() == Other);
				}
			});
		});
	});

	Describe("UVerseClass::PeekField", [this]() {
		It("should read a null UObject property as uninitialized VValue", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				// Reusing an existing property in UVVMValuePrintingTestObject for testing.
				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				FObjectProperty* Property = CastFieldChecked<FObjectProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("OtherObject")));
				TestNull("OtherObject starts null", Property->GetObjectPropertyValue_InContainer(Object));

				const VShape::VEntry Entry = VShape::VEntry::Property(Property);

				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("PeekField reads the null property as uninitialized",
						UVerseClass::PeekField(Context, Object, &Entry).IsUninitialized());
				}

				// A populated property reads back, so the result above is specific to the null rather
				// than to the property kind.
				UVVMValuePrintingTestObject* Other = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Property->SetObjectPropertyValue_InContainer(Object, Other);
				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("PeekField reads a populated property back",
						UVerseClass::PeekField(Context, Object, &Entry).ExtractUObject() == Other);
				}
			});
		});

		It("should read an already-bound function without rebinding it", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				UObject* Object = GetTransientPackage();

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				Emitter.Return(Emitter.Argument(0));

				// A field of function type, as opposed to a method: Self is already resolved, so neither
				// reader should rebind it.
				VFunction& Bound = MakeFunction(Context, Emitter);
				const VShape::VEntry Entry = VShape::VEntry::Constant(Context, VValue(Bound));
				TestTrue("The stored function is already bound", Bound.HasSelf());

				{
					FScopedRuntimeErrorRecorder Recorder{};
					VValue Peeked = UVerseClass::PeekField(Context, Object, &Entry);
					TestTrue("PeekField returns it unchanged",
						Peeked.DynamicCast<VFunction>() == &Bound);
				}

				{
					FScopedRuntimeErrorRecorder Recorder{};
					FOpResult Loaded = UVerseClass::LoadField(Context, Object, &Entry);
					TestTrue("LoadField agrees",
						Loaded.IsReturn() && Loaded.Value.DynamicCast<VFunction>() == &Bound);
				}
			});
		});
	});

	Describe("VNativeRef::Get on an invalidated element ref", [this]() {
		It("should raise once the container has been written", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Object->Numbers.Add(42);
				FArrayProperty* Property = CastFieldChecked<FArrayProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("Numbers")));

				VNativeRef& ArrayRef = VNativeRef::New(Context, Object, Property, /*bInPredicts*/ false);
				FOpResult Element = ArrayRef.Call(Context, VValue::FromInt32(0), /*bSet*/ false);
				TestTrue("The element ref was created", Element.IsReturn());
				VNativeRef& ElementRef = Element.Value.StaticCast<VNativeRef>();

				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("Get reads a live element ref", ElementRef.Get(Context).IsReturn());
				}

				// Writing to a container can move its elements, so refs into it stop being valid.
				Context.BumpWriteEpoch();

				{
					FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_InvalidRef};
					TestTrue("Get reports an error and raises once", ElementRef.Get(Context).IsError());
				}
			});
		});
	});

	Describe("VNativeRef::LoadField", [this]() {
		It("should read a field of an invalidated ref as uninitialized without raising", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Object->Numbers.Add(42);
				FArrayProperty* Property = CastFieldChecked<FArrayProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("Numbers")));

				VNativeRef& ArrayRef = VNativeRef::New(Context, Object, Property, /*bInPredicts*/ false);
				FOpResult Element = ArrayRef.Call(Context, VValue::FromInt32(0), /*bSet*/ false);
				TestTrue("The element ref was created", Element.IsReturn());
				VNativeRef& ElementRef = Element.Value.StaticCast<VNativeRef>();

				Context.BumpWriteEpoch();

				// LoadField never reaches the shape lookup: it gives up once the container reads as null.
				VUniqueString& FieldName = VUniqueString::New(Context, "Unused");

				{
					FScopedRuntimeErrorRecorder Recorder{};
					TestTrue("LoadField reads uninitialized",
						ElementRef.LoadField(Context, FieldName).IsUninitialized());
				}
			});
		});
	});

	Describe("VNativeRef::Set", [this]() {
		It("should refresh this ref's epoch on overwrite while invalidating sibling refs", [this]() {
			Verse::WithRunningContextAndFrankenGC([this](Verse::FRunningContext Context) {
				using namespace Verse;

				UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
				Object->Optionals.Add(TOptional<int64>(42));
				FArrayProperty* Property = CastFieldChecked<FArrayProperty>(
					UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("Optionals")));

				VNativeRef& ArrayRef = VNativeRef::New(Context, Object, Property, /*bInPredicts*/ false);
				VNativeRef& ElementRef = ArrayRef.Call(Context, VValue::FromInt32(0), /*bSet*/ false).Value.StaticCast<VNativeRef>();
				VNativeRef& SiblingRef = ArrayRef.Call(Context, VValue::FromInt32(0), /*bSet*/ false).Value.StaticCast<VNativeRef>();

				// Unsetting a TOptional bumps WriteEpoch; ElementRef itself must stay valid while SiblingRef is invalidated.
				auto SetUnset = [&] {
					FTransaction Transaction;
					Transaction.Start(Context);
					TestTrue("Set to false succeeded", ElementRef.Set(Context, GlobalFalse()).IsReturn());
					Transaction.Commit(Context);
				};
				if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
				{
					AutoRTFM::ETransactionResult TxRes = AutoRTFM::Transact([&] { AutoRTFM::Open(SetUnset); });
					TestEqual("AutoRTFM tx committed", TxRes, AutoRTFM::ETransactionResult::Committed);
				}
				else
				{
					SetUnset();
				}

				{
					FScopedRuntimeErrorRecorder Recorder{};
					FOpResult GetResult = ElementRef.Get(Context);
					TestTrue("ElementRef remains valid after Set", GetResult.IsReturn());
					TestEqual("ElementRef reads back false", GetResult.Value, VValue(GlobalFalse()));
				}
				{
					FScopedRuntimeErrorRecorder Recorder{ERuntimeDiagnostic::ErrRuntime_InvalidRef};
					TestTrue("SiblingRef was invalidated by Set", SiblingRef.Get(Context).IsError());
				}
			});
		});
	});
}
#endif
