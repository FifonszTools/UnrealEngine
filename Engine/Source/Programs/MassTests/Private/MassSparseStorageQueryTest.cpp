// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"
#include "HAL/IConsoleManager.h"
#include "Mass/Commands.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "Mass/EntityManager.h"
#include "Mass/SparseElementsStorage.h"
#include "Mass/TestableEnsures.h"
#include "StructUtils/SharedStruct.h"
#include "StructUtils/StructArrayView.h"
#include "UObject/Class.h"

#include "TestHarness.h"

#include <atomic>

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

namespace SparseStorage
{
	/** Transient sparse fragment type, guaranteed to have no element type index minted for it yet, rooted for the scope. */
	struct FScopedSparseFragmentType
	{
		FScopedSparseFragmentType()
		{
			UObject* Outer = GetTransientPackageAsObject();
			const FName TypeName = MakeUniqueObjectName(Outer, UScriptStruct::StaticClass(), TEXT("SparseStorageTestFragment"));
			Type = NewObject<UScriptStruct>(Outer, TypeName);
			check(Type);
			Type->SetSuperStruct(FMassSparseFragment::StaticStruct());
			Type->Bind();
			Type->PrepareCppStructOps();
			Type->StaticLink(/*bRelinkExistingProperties=*/true);
			Type->AddToRoot();
		}

		~FScopedSparseFragmentType()
		{
			Type->RemoveFromRoot();
		}

		FScopedSparseFragmentType(const FScopedSparseFragmentType&) = delete;
		FScopedSparseFragmentType& operator=(const FScopedSparseFragmentType&) = delete;

		UScriptStruct* Type = nullptr;
	};

	/**
	 * The storage only ever reads FMassEntityHandle::Index, and these tests need to place elements at chosen
	 * chunk-relative indices, which entities created through the entity manager cannot guarantee.
	 */
	static FMassEntityHandle MakeIndexHandle(const int32 Index)
	{
		return FMassEntityHandle(Index, /*InSerialNumber=*/1);
	}

	/** Forces mass.sparse.MaxSpareChunksPerPool for the scope and restores the previous value. */
	struct FScopedSpareChunkLimit
	{
		explicit FScopedSpareChunkLimit(const int32 Limit)
			: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("mass.sparse.MaxSpareChunksPerPool")))
		{
			// REQUIRE: the lines below and the destructor dereference the CVar
			REQUIRE(Variable);
			Previous = Variable->GetInt();
			Variable->Set(Limit, ECVF_SetByCode);
		}

		~FScopedSpareChunkLimit()
		{
			Variable->Set(Previous, ECVF_SetByCode);
		}

		FScopedSpareChunkLimit(const FScopedSpareChunkLimit&) = delete;
		FScopedSpareChunkLimit& operator=(const FScopedSpareChunkLimit&) = delete;

		bool IsInEffect(const int32 Limit) const
		{
			return Variable->GetInt() == Limit;
		}

		IConsoleVariable* Variable = nullptr;
		int32 Previous = 0;
	};

	/** The default chunk size and one other, which changes how an entity index is put together from a chunk index. */
	constexpr int32 MultiWordChunkSizes[] = { 128, 32 };

	/** What a visit of the elements AddMultiWordChunkElements stored has to report, in the order it has to report it. */
	struct FMultiWordChunkElements
	{
		TArray<int32> ExpectedIndices;
		TArray<int32> ExpectedValues;
		/** The chunk size FTypeConfig::SetElementsPerChunk settled on for the requested one. */
		int32 ElementsPerChunkUsed = 0;
	};

	/**
	 * Configures Storage's pool of FTestFragment_SparseInt for ElementsPerChunk and fills it with elements on both sides of every 32-index boundary
	 * up to 128, one at 255 and one in chunk 40, so that the chunk indices between hold no chunk.
	 * The elements are added in descending entity index order, so that the order of a visit is not the order of the adds.
	 * @param Storage a storage with no pool of FTestFragment_SparseInt yet
	 * @return the entity indices and values stored, in ascending entity index order
	 */
	static FMultiWordChunkElements AddMultiWordChunkElements(FSparseElementsStorage& Storage, const int32 ElementsPerChunk)
	{
		constexpr int32 ValueOffset = 1000;
		constexpr int32 IndexOfFarChunk = 40;
		const int32 Indices[] = { 0, 31, 32, 63, 64, 95, 96, 127, 128, 255, IndexOfFarChunk * ElementsPerChunk + 3 };
		const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

		FMultiWordChunkElements Elements;
		Elements.ExpectedIndices.Append(Indices, UE_ARRAY_COUNT(Indices));
		for (const int32 Index : Indices)
		{
			Elements.ExpectedValues.Add(Index + ValueOffset);
		}

		FSparseElementsStorage::FTypeConfig Config(ElementType);
		Elements.ElementsPerChunkUsed = static_cast<int32>(Config.SetElementsPerChunk(ElementsPerChunk));
		Storage.ConfigureType(ElementType, Config);
		for (int32 Slot = UE_ARRAY_COUNT(Indices) - 1; Slot >= 0; --Slot)
		{
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Indices[Slot])).Value = Indices[Slot] + ValueOffset;
		}
		return Elements;
	}

// the counter below serves cases that observe FInProgressTestScope's recovery, which exists outside Shipping and Test builds only
#if DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	/** What the storage's report of a call made during a ForEachElement visit of it says, less the name of the method called. */
	constexpr const TCHAR* VisitRefusalText = TEXT("called while a ForEachElement visit of this storage is in progress");
	/** What the storage's report of a call made from the destructor of an element it is destroying says, less the name of the method called. */
	constexpr const TCHAR* DestructorRefusalText = TEXT("called from the destructor of a sparse element this storage is destroying");

	/**
	 * Counts, while alive, the storage's reports of a refused call that contain a given text.
	 * FInProgressTestScope turns such a report into a logged error, which MassTests does not turn into a failure on its own.
	 */
	struct FRefusalCounter : public FOutputDevice
	{
		/** @param InReportText the text a counted report contains, a string that outlives the counter */
		explicit FRefusalCounter(const TCHAR* InReportText)
			: ReportText(InReportText)
			, PreviousVerbosity(LogMassTestableEnsures.GetVerbosity())
		{
			// MassTests runs with the category clamped to Fatal, which drops the reports before they reach an output device
			LogMassTestableEnsures.SetVerbosity(ELogVerbosity::Error);
			// drains the lines an earlier case left queued, which the first GetCount flush would otherwise deliver here
			GLog->FlushThreadedLogs();
			GLog->AddOutputDevice(this);
		}

		virtual ~FRefusalCounter() override
		{
			GLog->RemoveOutputDevice(this);
			LogMassTestableEnsures.SetVerbosity(PreviousVerbosity);
		}

		FRefusalCounter(const FRefusalCounter&) = delete;
		FRefusalCounter& operator=(const FRefusalCounter&) = delete;

		virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (FCString::Strstr(Message, ReportText) != nullptr)
			{
				++Count;
			}
		}

		/** GLog buffers game-thread lines until a flush, so the count is only current after one. */
		int32 GetCount()
		{
			GLog->FlushThreadedLogs();
			return Count.load();
		}

	private:
		const TCHAR* ReportText = nullptr;
		std::atomic<int32> Count = 0;
		ELogVerbosity::Type PreviousVerbosity;
	};
#endif // DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
} // namespace SparseStorage

//-----------------------------------------------------------------------------
// FSparseElements_Storage_QueriesDontRegisterType
//-----------------------------------------------------------------------------
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::QueriesDontRegisterType", "[Mass][SparseElements]")
{
	FSparseElementsStorage Storage;
	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(IntsArchetype);
	const SparseStorage::FScopedSparseFragmentType ScopedType;
	const UScriptStruct* NewType = ScopedType.Type;

	const int32 RegisteredTypesCount = FMassElementBitSet::GetMaxNum();

	const FSparseElementsStorage& ConstStorage = Storage;
	INFO("Never-added type has no instances");
	CHECK(static_cast<int32>(ConstStorage.GetNumElementsOfType(NewType)) == 0);
	INFO("Never-added type has no instances at all");
	CHECK_FALSE(ConstStorage.HasAnyElementsOfType(NewType));
	INFO("Fetching a never-added type's data results in an invalid view");
	CHECK_FALSE(ConstStorage.GetElementDataForEntity(EntityHandle, NewType).IsValid());
	INFO("Fetching a never-added type's mutable data results in an invalid view");
	CHECK_FALSE(Storage.GetMutableElementDataForEntity(EntityHandle, NewType).IsValid());
	INFO("Removing a never-added type's element fails");
	CHECK_FALSE(Storage.RemoveElementFromEntity(EntityHandle, NewType));

	INFO("Read-only queries do not mint an element type index for the queried type");
	CHECK(FMassElementBitSet::GetMaxNum() == RegisteredTypesCount);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_TypeWithoutIndex
//-----------------------------------------------------------------------------
/**
 * A type with no element type index gets no pool, and every add path has to survive that.
 * The element bitset reports INDEX_NONE for FNeutralizedStructSentinel in every config.
 * With WITH_STRUCTUTILS_DEBUG on it does so without reporting an error itself, which isolates the storage's own guard.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::TypeWithoutIndex", "[Mass][SparseElements]")
{
	static const TCHAR* const CannotHostEnsureText = TEXT("cannot host sparse elements");
	// tolerated rather than expected: the sentinel short-circuits to INDEX_NONE without reporting only while
	// WITH_STRUCTUTILS_DEBUG is on, so the tracker's own report is absorbed and its count is not asserted
	static const TCHAR* const TrackerRejectionEnsureText = TEXT("fails the validation test");

	const UScriptStruct* IndexlessType = FNeutralizedStructSentinel::StaticStruct();

	FSparseElementsStorage Storage;
	const FMassEntityHandle EntityHandle = SparseStorage::MakeIndexHandle(0);

	FEnsureTally Rejections({ CannotHostEnsureText, TrackerRejectionEnsureText });
	{
		FReArmedEnsureScope EnsureScope(Rejections.MakeFilter());

		INFO("The type used has no element type index");
		CHECK(FMassElementBitSet::GetTypeIndex(IndexlessType) == INDEX_NONE);

		INFO("Adding an element of an indexless type produces an invalid view");
		CHECK_FALSE(Storage.AddElementToEntity(EntityHandle, IndexlessType).IsValid());

		FSparseElementsStorage::FTypeConfig Config(IndexlessType);
		Storage.ConfigureType(IndexlessType, Config);

		INFO("Nothing got stored for the indexless type");
		CHECK(static_cast<int32>(Storage.GetNumElementsOfType(IndexlessType)) == 0);
		INFO("Iterating an indexless type yields nothing");
		CHECK_FALSE(bool(Storage.CreateElementIterator(IndexlessType)));
	}
	INFO("The add and the configuration are each expected to report the indexless type once");
	CHECK(Rejections.GetCount(CannotHostEnsureText) == 2);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_EmptiedChunkStaysQueryable
//-----------------------------------------------------------------------------
/**
 * Emptying a chunk releases it from the pool, leaving its slot in the chunk array free.
 * Queries against entity indices in that chunk report no element, and the chunk comes back correctly when populated again.
 * With the limit forced to one spare chunk the first released allocation is parked for reuse and the second is freed.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::EmptiedChunkStaysQueryable", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const SparseStorage::FScopedSpareChunkLimit SpareChunkLimit(1);
	INFO("The spare chunk limit takes the forced value");
	CHECK(SpareChunkLimit.IsInEffect(1));

	// the smallest chunk size FTypeConfig accepts, so that whole chunks are cheap to fill
	constexpr int32 ElementsPerChunk = 32;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	INFO("Requested chunk size is used verbatim");
	CHECK(static_cast<int32>(Config.SetElementsPerChunk(ElementsPerChunk)) == ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);

	// three chunks: emptying chunk 0 then chunk 1 releases both, chunk 2 stays populated
	constexpr int32 SurvivingIndex = 2 * ElementsPerChunk;
	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
	}
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(SurvivingIndex)).Value = SurvivingIndex;

	INFO("All added elements are accounted for");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == 2 * ElementsPerChunk + 1);

	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		INFO("Removing an added element succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
	}
	INFO("Only the surviving chunk's element is left");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == 1);
#if WITH_MASSENTITY_DEBUG
	{
		const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("The chunk array keeps a slot for every chunk index it has hosted");
		CHECK(Layout.NumChunks == 3);
		INFO("Only the populated chunk keeps an allocation");
		CHECK(Layout.NumAllocatedChunks == 1);
		INFO("One released allocation is parked for reuse");
		CHECK(Layout.NumSpareChunks == 1);
	}
#endif // WITH_MASSENTITY_DEBUG

	const FSparseElementsStorage& ConstStorage = Storage;
	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		INFO("Querying an emptied chunk's entity index yields an invalid view");
		CHECK_FALSE(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
		INFO("Querying an emptied chunk's entity index yields an invalid mutable view");
		CHECK_FALSE(Storage.GetMutableElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
	}

	int32 IteratedCount = 0;
	for (FSparseElementIterator It = Storage.CreateElementIterator(ElementType); It; ++It)
	{
		INFO("Iteration only visits the surviving element");
		CHECK(It.GetEntityIndex() == SurvivingIndex);
		++IteratedCount;
	}
	INFO("Iteration visits exactly the surviving element");
	CHECK(IteratedCount == 1);

	// repopulating the released chunks has to produce correct values, so re-Init after a release is exercised too
	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index + 1000;
	}
	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		const FConstStructView View = ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType);
		INFO("Re-added element is readable");
		// REQUIRE: the line below dereferences the view
		REQUIRE(View.IsValid());
		INFO("Re-added element holds the value it was given");
		CHECK(View.Get<const FTestFragment_SparseInt>().Value == Index + 1000);
	}
	INFO("Re-added elements are accounted for");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == 2 * ElementsPerChunk + 1);
#if WITH_MASSENTITY_DEBUG
	{
		const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("Every repopulated chunk holds an allocation again");
		CHECK(Layout.NumAllocatedChunks == 3);
		INFO("Repopulating consumed the parked allocation");
		CHECK(Layout.NumSpareChunks == 0);
	}
#endif // WITH_MASSENTITY_DEBUG
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_DestructorReentryIsReported
//-----------------------------------------------------------------------------
/**
 * A sparse element's destructor that adds or removes sparse elements is reported, once per pool add, pool remove, or populated pool destroyed.
 * The elements it adds and removes belong to another storage:
 * the same calls on the storage destroying the element are fatal outside Shipping builds where DO_CHECK is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::DestructorReentryIsReported", "[Mass][SparseElements]")
{
	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	(void)Storage.AddElementToEntity(SparseStorage::MakeIndexHandle(0), HookType);
	FSparseElementsStorage OtherStorage;
	// two elements, so removing one leaves their chunk occupied
	(void)OtherStorage.AddElementToEntity(SparseStorage::MakeIndexHandle(1), IntType);
	(void)OtherStorage.AddElementToEntity(SparseStorage::MakeIndexHandle(2), IntType);

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};
	FTestFragment_SparseDestructorHook::OnDestroyed = [&OtherStorage, IntType]()
	{
		OtherStorage.RemoveElementFromEntity(SparseStorage::MakeIndexHandle(1), IntType);
		(void)OtherStorage.AddElementToEntity(SparseStorage::MakeIndexHandle(3), IntType);
	};

	static const TCHAR* const ReentryEnsureText = TEXT("from a sparse element's destructor");
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(ReentryEnsureText));
		INFO("Removing the element whose destructor calls into the other storage succeeds");
		CHECK(Storage.RemoveElementFromEntity(SparseStorage::MakeIndexHandle(0), HookType));

		// the same calls made once the destructor has returned are not reported
		(void)OtherStorage.AddElementToEntity(SparseStorage::MakeIndexHandle(1), IntType);
		OtherStorage.RemoveElementFromEntity(SparseStorage::MakeIndexHandle(1), IntType);

		INFO("The removal and the add made from the destructor are each reported");
		CHECK(EnsureScope.GetCount() == 2);
	}

	// dropping the hook type's pool runs the destructor from the pool's own destructor
	(void)Storage.AddElementToEntity(SparseStorage::MakeIndexHandle(0), HookType);
	FMassElementBitSet HookTypeBits;
	HookTypeBits.Add(HookType);
	FMassElementBitSet IntTypeBits;
	IntTypeBits.Add(IntType);
	FTestFragment_SparseDestructorHook::OnDestroyed = [&OtherStorage, &IntTypeBits]()
	{
		OtherStorage.DropTypePools(IntTypeBits);
	};
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(ReentryEnsureText));
		Storage.DropTypePools(HookTypeBits);
		INFO("The drop made from the destructor and the populated pool it destroys are each reported");
		CHECK(EnsureScope.GetCount() == 2);
	}
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_PoolDropFromDestructorIsReported
//-----------------------------------------------------------------------------
/**
 * A sparse element's destructor that drops pools is reported even when the dropped pools hold no element.
 * The destructor is that of its pool's last element, and the pools it drops belong to another storage:
 * dropping the pool of the element being removed frees the chunk that the removal is still writing to.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::PoolDropFromDestructorIsReported", "[Mass][SparseElements]")
{
	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	(void)Storage.AddElementToEntity(SparseStorage::MakeIndexHandle(0), HookType);

	// a pool without elements, so that destroying it reports nothing by itself
	FSparseElementsStorage OtherStorage;
	FSparseElementsStorage::FTypeConfig Config(IntType);
	OtherStorage.ConfigureType(IntType, Config);
	FMassElementBitSet IntTypeBits;
	IntTypeBits.Add(IntType);

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};
	FTestFragment_SparseDestructorHook::OnDestroyed = [&OtherStorage, &IntTypeBits]()
	{
		OtherStorage.DropTypePools(IntTypeBits);
		OtherStorage.Deinitialize();
	};

	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("which must not destroy sparse element pools")));
		INFO("Removing the pool's last element succeeds");
		CHECK(Storage.RemoveElementFromEntity(SparseStorage::MakeIndexHandle(0), HookType));
		INFO("The pool's last element is gone");
		CHECK(static_cast<int32>(Storage.GetNumElementsOfType(HookType)) == 0);

		// the same calls made once the destructor has returned are not reported
		OtherStorage.DropTypePools(IntTypeBits);
		OtherStorage.Deinitialize();

		INFO("The drop and the deinitialization made from the destructor are each reported");
		CHECK(EnsureScope.GetCount() == 2);
	}
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_ElementHiddenDuringItsDestructor
//-----------------------------------------------------------------------------
/**
 * The storage stops reporting an element before it runs the element's destructor.
 * The destructor looks its own element up, counts its type's elements and iterates them, during a removal and while the type's pool is dropped.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::ElementHiddenDuringItsDestructor", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	FMassElementBitSet HookTypeBits;
	HookTypeBits.Add(HookType);

	FSparseElementsStorage Storage;
	const FSparseElementsStorage& ConstStorage = Storage;

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};

	bool bHookRan = false;
	bool bFoundByLookup = false;
	bool bFoundByMutableLookup = false;
	int32 NumCounted = INDEX_NONE;
	TArray<int32> IteratedIndices;
	// index 0 hosts the element whose destructor runs the hook, index 1 an element that is still stored while it runs
	auto ArmHook = [&Storage, &ConstStorage, &bHookRan, &bFoundByLookup, &bFoundByMutableLookup, &NumCounted, &IteratedIndices, HookType]()
	{
		bHookRan = false;
		IteratedIndices.Reset();
		(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);
		(void)Storage.AddElementToEntity(MakeIndexHandle(1), HookType);
		FTestFragment_SparseDestructorHook::OnDestroyed
			= [&Storage, &ConstStorage, &bHookRan, &bFoundByLookup, &bFoundByMutableLookup, &NumCounted, &IteratedIndices, HookType]()
		{
			bHookRan = true;
			bFoundByLookup = ConstStorage.GetElementDataForEntity(MakeIndexHandle(0), HookType).IsValid();
			bFoundByMutableLookup = Storage.GetMutableElementDataForEntity(MakeIndexHandle(0), HookType).IsValid();
			NumCounted = static_cast<int32>(ConstStorage.GetNumElementsOfType(HookType));
			for (FSparseElementIterator It = Storage.CreateElementIterator(HookType); It; ++It)
			{
				IteratedIndices.Add(It.GetEntityIndex());
			}
		};
	};

	ArmHook();
	INFO("Removing the element succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
	INFO("The destructor ran during the removal");
	CHECK(bHookRan);
	INFO("A lookup made from the destructor during the removal does not find the element");
	CHECK_FALSE(bFoundByLookup);
	INFO("A mutable lookup made from the destructor during the removal does not find the element");
	CHECK_FALSE(bFoundByMutableLookup);
	INFO("The count taken from the destructor during the removal leaves the element out");
	CHECK(NumCounted == 1);
	INFO("Iteration from the destructor during the removal visits the other element only");
	CHECK(IteratedIndices == TArray<int32>({ 1 }));

	// the pool's destructor destroys elements in entity index order, so the hook runs for index 0 while index 1 is still stored
	ArmHook();
	Storage.DropTypePools(HookTypeBits);
	INFO("The destructor ran during the pool drop");
	CHECK(bHookRan);
	INFO("A lookup made from the destructor during the pool drop does not find the element");
	CHECK_FALSE(bFoundByLookup);
	INFO("A mutable lookup made from the destructor during the pool drop does not find the element");
	CHECK_FALSE(bFoundByMutableLookup);
	INFO("The count taken from the destructor during the pool drop leaves the element out");
	CHECK(NumCounted == 1);
	INFO("Iteration from the destructor during the pool drop visits the other element only");
	CHECK(IteratedIndices == TArray<int32>({ 1 }));
}

// the cases below observe a fatal failure through FInProgressTestScope's recovery, which exists outside Shipping and Test builds only
#if DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
//-----------------------------------------------------------------------------
// FSparseElements_Storage_DestructorReentryIsRefused
//-----------------------------------------------------------------------------
/**
 * Adding or removing elements in a storage from the destructor of an element that storage is destroying is fatal outside Shipping builds where DO_CHECK is enabled.
 * FInProgressTestScope turns the failure into a logged error and an early return, so what the case observes is the call being refused,
 * on every storage path that runs element destructors.
 * The logged error itself is not observed: the MassTests harness does not count log lines, and the case does not count them itself.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::DestructorReentryIsRefused", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
	FMassElementBitSet HookTypeBits;
	HookTypeBits.Add(HookType);

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};
	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;

	int32 NumHookRuns = 0;
	int32 NumRefusedRemovals = 0;
	int32 NumRefusedAdds = 0;
	// adds the hook element at index 0 and arms its destructor to remove one element from TargetStorage and add another to it,
	// both in a pool and a chunk that exist already
	auto ArmHook = [&NumHookRuns, &NumRefusedRemovals, &NumRefusedAdds, HookType, IntType](FSparseElementsStorage& TargetStorage)
	{
		(void)TargetStorage.AddElementToEntity(MakeIndexHandle(0), HookType);
		FTestFragment_SparseDestructorHook::OnDestroyed = [&NumHookRuns, &NumRefusedRemovals, &NumRefusedAdds, &TargetStorage, IntType]()
		{
			++NumHookRuns;
			NumRefusedRemovals += TargetStorage.RemoveElementFromEntity(MakeIndexHandle(1), IntType) ? 0 : 1;
			NumRefusedAdds += TargetStorage.AddElementToEntity(MakeIndexHandle(3), IntType).IsValid() ? 0 : 1;
		};
	};

	{
		FSparseElementsStorage Storage;
		(void)Storage.AddElementToEntity(MakeIndexHandle(1), IntType);
		(void)Storage.AddElementToEntity(MakeIndexHandle(2), IntType);
		const FSparseElementsStorage& ConstStorage = Storage;

		ArmHook(Storage);
		INFO("Removing the element whose destructor calls back into the storage succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
		INFO("The destructor ran during the single removal");
		CHECK(NumHookRuns == 1);
		INFO("The removal made from the destructor during the single removal is refused");
		CHECK(NumRefusedRemovals == 1);
		INFO("The add made from the destructor during the single removal is refused");
		CHECK(NumRefusedAdds == 1);

		ArmHook(Storage);
		Storage.RemoveEntity(MakeIndexHandle(0), HookTypeBits);
		INFO("The destructor ran during the entity removal");
		CHECK(NumHookRuns == 2);
		INFO("The removal made from the destructor during the entity removal is refused");
		CHECK(NumRefusedRemovals == 2);
		INFO("The add made from the destructor during the entity removal is refused");
		CHECK(NumRefusedAdds == 2);

		ArmHook(Storage);
		const FMassEntityHandle HookEntityHandles[] = { MakeIndexHandle(0) };
		INFO("Batch-removing the element whose destructor calls back into the storage removes it");
		CHECK(Storage.BatchRemoveElementFromEntities(MakeArrayView(HookEntityHandles), HookType) == 1);
		INFO("The destructor ran during the batch removal");
		CHECK(NumHookRuns == 3);
		INFO("The removal made from the destructor during the batch removal is refused");
		CHECK(NumRefusedRemovals == 3);
		INFO("The add made from the destructor during the batch removal is refused");
		CHECK(NumRefusedAdds == 3);

		ArmHook(Storage);
		Storage.DropTypePools(HookTypeBits);
		INFO("The destructor ran during the pool drop");
		CHECK(NumHookRuns == 4);
		INFO("The removal made from the destructor during the pool drop is refused");
		CHECK(NumRefusedRemovals == 4);
		INFO("The add made from the destructor during the pool drop is refused");
		CHECK(NumRefusedAdds == 4);

		INFO("The element the destructor tried to remove is still stored");
		CHECK(ConstStorage.GetElementDataForEntity(MakeIndexHandle(1), IntType).IsValid());
		INFO("The element the destructor tried to add is not stored");
		CHECK_FALSE(ConstStorage.GetElementDataForEntity(MakeIndexHandle(3), IntType).IsValid());
		INFO("The refused calls left the element count alone");
		CHECK(static_cast<int32>(Storage.GetNumElementsOfType(IntType)) == 2);

		// the removal is not asserted from here on: it also fails once the deinitialization has destroyed the element's pool
		ArmHook(Storage);
		Storage.Deinitialize();
		INFO("The destructor ran during the deinitialization");
		CHECK(NumHookRuns == 5);
		INFO("The add made from the destructor during the deinitialization is refused");
		CHECK(NumRefusedAdds == 5);

		(void)Storage.AddElementToEntity(MakeIndexHandle(1), IntType);
		ArmHook(Storage);
	}
	INFO("The destructor ran while the storage was destroyed");
	CHECK(NumHookRuns == 6);
	INFO("The add made from the destructor while the storage was destroyed is refused");
	CHECK(NumRefusedAdds == 6);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_DestructorReentryRefusedByEveryMutator
//-----------------------------------------------------------------------------
/**
 * Every storage method that adds or removes elements, configures a type or drops pools refuses a call made from the destructor of an element
 * the storage is destroying, observed the same way as in DestructorReentryIsRefused.
 * Each call targets its own entity index or type, so that one going through shows up in what the storage holds afterwards.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::DestructorReentryRefusedByEveryMutator", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
	const UScriptStruct* FloatType = FTestFragment_SparseFloat::StaticStruct();
	FMassElementBitSet IntTypeBits;
	IntTypeBits.Add(IntType);

	// the indices of the elements the destructor tries to remove, one per removing method, and to add, one per adding method
	constexpr int32 StoredIndices[] = { 1, 2, 3, 4 };
	constexpr int32 RefusedIndices[] = { 10, 11, 12, 13, 14, 15 };

	FSparseElementsStorage Storage;
	(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);
	for (const int32 Index : StoredIndices)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), IntType);
	}

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};
	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;

	bool bHookRan = false;
	FTestFragment_SparseDestructorHook::OnDestroyed = [&Storage, &bHookRan, &IntTypeBits, IntType, FloatType]()
	{
		bHookRan = true;

		Storage.RemoveElementFromEntity(MakeIndexHandle(1), IntType);
		TArray<FMassEntityHandle> RemovedHandles = { MakeIndexHandle(2) };
		Storage.BatchRemoveElementFromEntities(RemovedHandles, IntType);
		const FMassEntityHandle RemovedHandle = MakeIndexHandle(3);
		Storage.BatchRemoveElementFromEntities(MakeArrayView(&RemovedHandle, 1), IntType);
		Storage.RemoveEntity(MakeIndexHandle(4), IntTypeBits);

		(void)Storage.AddElementToEntity(MakeIndexHandle(10), IntType);
		TArray<FMassEntityHandle> AddedHandles = { MakeIndexHandle(11) };
		Storage.BatchAddElementToEntities(AddedHandles, IntType);
		const FMassEntityHandle AddedHandle = MakeIndexHandle(12);
		Storage.BatchAddElementToEntities(MakeArrayView(&AddedHandle, 1), IntType);

		TArray<FTestFragment_SparseInt> Payload;
		Payload.AddDefaulted(1);
		const FStructArrayView PayloadView(Payload);
		const FMassEntityHandle CopiedHandle = MakeIndexHandle(13);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&CopiedHandle, 1), PayloadView);
		const FMassEntityHandle MovedHandle = MakeIndexHandle(14);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&MovedHandle, 1), FStructArrayView(Payload));
		const FMassEntityHandle InstancedHandle = MakeIndexHandle(15);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&InstancedHandle, 1), FConstStructView::Make(Payload[0]));

		// the smallest chunk size FTypeConfig accepts, which the float added below would show by landing in the pool's second chunk
		FSparseElementsStorage::FTypeConfig Config(FloatType);
		Config.SetElementsPerChunk(32);
		Storage.ConfigureType(FloatType, Config);

		Storage.DropTypePools(IntTypeBits);
		Storage.Deinitialize();
	};

	INFO("Removing the element whose destructor calls back into the storage succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
	INFO("The destructor ran during the removal");
	CHECK(bHookRan);

	const FSparseElementsStorage& ConstStorage = Storage;
	for (const int32 Index : StoredIndices)
	{
		INFO("An element the destructor tried to remove, or to destroy along with its pool, is still stored");
		CHECK(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
	}
	for (const int32 Index : RefusedIndices)
	{
		INFO("An element the destructor tried to add is not stored");
		CHECK_FALSE(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
	}
	INFO("The refused calls left the element count alone");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(IntType)) == static_cast<int32>(UE_ARRAY_COUNT(StoredIndices)));

#if WITH_MASSENTITY_DEBUG
	// index 40 is in the first chunk at the default chunk size and in the second at the size the destructor tried to configure
	(void)Storage.AddElementToEntity(MakeIndexHandle(40), FloatType);
	INFO("The configuration made from the destructor was refused, so the type's pool has the default chunk size");
	CHECK(Storage.DebugGetPoolLayout(FloatType).NumChunks == 1);
#endif // WITH_MASSENTITY_DEBUG
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitMutationIsRefused
//-----------------------------------------------------------------------------
/**
 * Every storage method that adds or removes elements, configures a type or drops pools refuses a call made from a ForEachElement callable,
 * observed the same way as in DestructorReentryIsRefused, and the storage accepts an add and a removal once the visit has returned.
 * Each call targets its own entity index or type, so that one going through shows up in what the storage holds afterwards.
 * Deinitialize is the exception: one going through destroys the pool being walked, so a regression of its refusal can crash before being reported.
 * It is the last call the callable makes, so that the refusals before it are still observed.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitMutationIsRefused", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
	const UScriptStruct* FloatType = FTestFragment_SparseFloat::StaticStruct();
	FMassElementBitSet IntTypeBits;
	IntTypeBits.Add(IntType);

	// the indices of the elements the callable tries to remove, one per removing method, and to add, one per adding method
	constexpr int32 StoredIndices[] = { 1, 2, 3, 4 };
	// 20 and 21 are the adds tried from the const and from the runtime-typed visit
	constexpr int32 RefusedIndices[] = { 10, 11, 12, 13, 14, 15, 20, 21 };
	// two elements, so that the second call shows the walk going on after the refused calls of the first
	constexpr int32 NumVisitedElements = 2;

	FSparseElementsStorage Storage;
	for (int32 Index = 0; Index < NumVisitedElements; ++Index)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), VisitedType);
	}
	for (const int32 Index : StoredIndices)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), IntType);
	}
	// an empty pool of the type the callable tries to configure: a configuration that went through would then rebuild that pool in place,
	// where creating one could relocate the pool being walked
	FSparseElementsStorage::FTypeConfig DefaultFloatConfig(FloatType);
	Storage.ConfigureType(FloatType, DefaultFloatConfig);

	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;

	int32 NumCalls = 0;
	Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Storage, &NumCalls, &IntTypeBits, IntType, FloatType](FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumCalls;
		if (NumCalls > 1)
		{
			return;
		}

		Storage.RemoveElementFromEntity(MakeIndexHandle(1), IntType);
		TArray<FMassEntityHandle> RemovedHandles = { MakeIndexHandle(2) };
		Storage.BatchRemoveElementFromEntities(RemovedHandles, IntType);
		const FMassEntityHandle RemovedHandle = MakeIndexHandle(3);
		Storage.BatchRemoveElementFromEntities(MakeArrayView(&RemovedHandle, 1), IntType);
		Storage.RemoveEntity(MakeIndexHandle(4), IntTypeBits);

		(void)Storage.AddElementToEntity(MakeIndexHandle(10), IntType);
		TArray<FMassEntityHandle> AddedHandles = { MakeIndexHandle(11) };
		Storage.BatchAddElementToEntities(AddedHandles, IntType);
		const FMassEntityHandle AddedHandle = MakeIndexHandle(12);
		Storage.BatchAddElementToEntities(MakeArrayView(&AddedHandle, 1), IntType);

		TArray<FTestFragment_SparseInt> Payload;
		Payload.AddDefaulted(1);
		const FStructArrayView PayloadView(Payload);
		const FMassEntityHandle CopiedHandle = MakeIndexHandle(13);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&CopiedHandle, 1), PayloadView);
		const FMassEntityHandle MovedHandle = MakeIndexHandle(14);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&MovedHandle, 1), FStructArrayView(Payload));
		const FMassEntityHandle InstancedHandle = MakeIndexHandle(15);
		Storage.BatchAddElementInstancesToEntities(MakeArrayView(&InstancedHandle, 1), FConstStructView::Make(Payload[0]));

		// the smallest chunk size FTypeConfig accepts, which the float added below would show by landing in the pool's second chunk
		FSparseElementsStorage::FTypeConfig Config(FloatType);
		Config.SetElementsPerChunk(32);
		Storage.ConfigureType(FloatType, Config);

		Storage.DropTypePools(IntTypeBits);
		Storage.Deinitialize();
	});
	INFO("The walk went on to the second element after the refused calls");
	CHECK(NumCalls == NumVisitedElements);
	INFO("The refused deinitialization left the visited elements stored");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(VisitedType)) == NumVisitedElements);

	const FSparseElementsStorage& ConstStorage = Storage;

	// the const and the runtime-typed overload each construct their own FScopedElementVisit, so each is shown refusing one add of its own
	int32 NumConstVisitCalls = 0;
	ConstStorage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Storage, &NumConstVisitCalls, IntType](const FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumConstVisitCalls;
		if (NumConstVisitCalls == 1)
		{
			(void)Storage.AddElementToEntity(MakeIndexHandle(20), IntType);
		}
	});
	INFO("The const visit called once per visited element");
	CHECK(NumConstVisitCalls == NumVisitedElements);

	int32 NumRuntimeTypedVisitCalls = 0;
	Storage.ForEachElement(VisitedType, [&Storage, &NumRuntimeTypedVisitCalls, IntType](FStructView, int32)
	{
		++NumRuntimeTypedVisitCalls;
		if (NumRuntimeTypedVisitCalls == 1)
		{
			(void)Storage.AddElementToEntity(MakeIndexHandle(21), IntType);
		}
	});
	INFO("The runtime-typed visit called once per visited element");
	CHECK(NumRuntimeTypedVisitCalls == NumVisitedElements);

	for (const int32 Index : StoredIndices)
	{
		INFO("An element the callable tried to remove, or to destroy along with its pool, is still stored");
		CHECK(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
	}
	for (const int32 Index : RefusedIndices)
	{
		INFO("An element the callable tried to add is not stored");
		CHECK_FALSE(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
	}
	INFO("The refused calls left the element count alone");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(IntType)) == static_cast<int32>(UE_ARRAY_COUNT(StoredIndices)));

#if WITH_MASSENTITY_DEBUG
	// index 40 is in the first chunk at the default chunk size and in the second at the size the callable tried to configure
	(void)Storage.AddElementToEntity(MakeIndexHandle(40), FloatType);
	INFO("The configuration made from the callable was refused, so the type's pool has the default chunk size");
	CHECK(Storage.DebugGetPoolLayout(FloatType).NumChunks == 1);
#endif // WITH_MASSENTITY_DEBUG

	INFO("An add made once the visit has returned is accepted");
	CHECK(Storage.AddElementToEntity(MakeIndexHandle(RefusedIndices[0]), IntType).IsValid());
	INFO("A removal made once the visit has returned is accepted");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(StoredIndices[0]), IntType));
}

#if WITH_MASSENTITY_DEBUG
//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitMutationIsRefusedThroughEntityManager
//-----------------------------------------------------------------------------
/**
 * A visit made through the const or the runtime-typed FMassEntityManager::ForEachSparseElement refuses an add to the manager's storage,
 * observed the same way as in DestructorReentryIsRefused.
 * The callable makes the add on the storage itself, so that a refused one leaves the manager with nothing to take back.
 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the case exists only where WITH_MASSENTITY_DEBUG is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitMutationIsRefusedThroughEntityManager"
	, "[Mass][SparseElements]")
{
	const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	// the first entity hosts the visited element, the second and the third the adds tried from the const and the runtime-typed visit
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);
	EntityManager->BatchAddElementToEntities(MakeArrayView(Entities).Left(1), VisitedType);
	// an existing pool of the added type keeps an add that goes through from relocating the pool being walked
	EntityManager->BatchAddElementToEntities(MakeArrayView(Entities).Left(1), IntType);
	FMassEntityManager& Manager = *EntityManager;
	const FMassEntityManager& ConstManager = Manager;
	FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();

	// kept up over the removals below too, so that one still refused is a logged error rather than a fatal one
	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;

	int32 NumConstVisitCalls = 0;
	int32 NumRuntimeTypedVisitCalls = 0;
	ConstManager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Storage, &Entities, &NumConstVisitCalls, IntType](const FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumConstVisitCalls;
		(void)Storage.AddElementToEntity(Entities[1], IntType);
	});
	Manager.ForEachSparseElement(VisitedType, [&Storage, &Entities, &NumRuntimeTypedVisitCalls, IntType](FStructView, int32)
	{
		++NumRuntimeTypedVisitCalls;
		(void)Storage.AddElementToEntity(Entities[2], IntType);
	});
	const bool bConstVisitAddStored = Storage.GetElementDataForEntity(Entities[1], IntType).IsValid();
	const bool bRuntimeTypedVisitAddStored = Storage.GetElementDataForEntity(Entities[2], IntType).IsValid();
	// an add that went through left the storage an element the manager has no record of, dropped here whatever the checks below find
	Storage.RemoveElementFromEntity(Entities[1], IntType);
	Storage.RemoveElementFromEntity(Entities[2], IntType);

	INFO("The const visit called once");
	CHECK(NumConstVisitCalls == 1);
	INFO("The element the const visit's callable tried to add is not stored");
	CHECK_FALSE(bConstVisitAddStored);
	INFO("The runtime-typed visit called once");
	CHECK(NumRuntimeTypedVisitCalls == 1);
	INFO("The element the runtime-typed visit's callable tried to add is not stored");
	CHECK_FALSE(bRuntimeTypedVisitAddStored);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitEntityDestruction
//-----------------------------------------------------------------------------
/**
 * Destroying an entity from a FMassEntityManager::ForEachSparseElement callable is reported only if the entity holds a sparse fragment,
 * which the storage then refuses to remove; the manager destroys the entity either way.
 * The entities are created in one batch of one archetype, so that they share a chunk with the entities that hold sparse elements,
 * which is what makes the destruction of each of them reach the storage.
 * An entity that holds no sparse element and one that holds a sparse tag only are destroyed without a report.
 * The reports are counted off the log, since FInProgressTestScope turns them into logged errors that MassTests does not fail on.
 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the case exists only where WITH_MASSENTITY_DEBUG is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitEntityDestruction", "[Mass][SparseElements]")
{
	const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	// the slots of Entities: the entity that hosts the visited element, the ones destroyed without a report,
	// and the one that holds a sparse fragment when it is destroyed
	constexpr int32 VisitedSlot = 0;
	constexpr int32 PlainSlot = 1;
	constexpr int32 TagOnlySlot = 2;
	constexpr int32 FragmentHolderSlot = 3;
	constexpr int32 NumSlots = FragmentHolderSlot + 1;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumSlots, Entities);
	FMassEntityManager& Manager = *EntityManager;
	INFO("One chunk of the archetype takes every entity of the test");
	CHECK(Manager.DebugGetArchetypeEntitiesCountPerChunk(IntsArchetype) >= NumSlots);
	Manager.AddElementToEntity(Entities[VisitedSlot], VisitedType);
	Manager.AddElementToEntity(Entities[TagOnlySlot], FTestTag_SparseA::StaticStruct());
	Manager.AddElementToEntity(Entities[FragmentHolderSlot], IntType);
	FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();

	// kept up over the removal at the end too, so that one still refused is a logged error rather than a fatal one
	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
	SparseStorage::FRefusalCounter RefusalCounter(SparseStorage::VisitRefusalText);

	int32 NumAcceptingVisitCalls = 0;
	Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Manager, &Entities, &NumAcceptingVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumAcceptingVisitCalls;
		Manager.DestroyEntity(Entities[PlainSlot]);
		Manager.DestroyEntity(Entities[TagOnlySlot]);
	});
	INFO("The visit destroying entities that hold no sparse fragment called once");
	CHECK(NumAcceptingVisitCalls == 1);
	INFO("Destroying entities that hold no sparse fragment from the callable is not reported");
	CHECK(RefusalCounter.GetCount() == 0);
	for (int32 Slot = PlainSlot; Slot < FragmentHolderSlot; ++Slot)
	{
		INFO("An entity that holds no sparse fragment is destroyed from the callable");
		CHECK_FALSE(Manager.IsEntityValid(Entities[Slot]));
	}
	INFO("The sparse fragment of the entity not destroyed yet is still stored");
	CHECK(Storage.GetElementDataForEntity(Entities[FragmentHolderSlot], IntType).IsValid());

	int32 NumRefusingVisitCalls = 0;
	Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Manager, &Entities, &NumRefusingVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumRefusingVisitCalls;
		Manager.DestroyEntity(Entities[FragmentHolderSlot]);
	});
	const int32 NumRefusals = RefusalCounter.GetCount();
	const bool bFragmentStillStored = Storage.GetElementDataForEntity(Entities[FragmentHolderSlot], IntType).IsValid();
	// the manager destroyed the entity all the same, so the fragment its storage refused to remove is dropped here
	const bool bLeftoverRemoved = Storage.RemoveElementFromEntity(Entities[FragmentHolderSlot], IntType);

	INFO("The visit destroying the entity that holds a sparse fragment called once");
	CHECK(NumRefusingVisitCalls == 1);
	INFO("Destroying the entity that holds a sparse fragment from the callable is reported once");
	CHECK(NumRefusals == 1);
	INFO("The entity that holds a sparse fragment is destroyed from the callable all the same");
	CHECK_FALSE(Manager.IsEntityValid(Entities[FragmentHolderSlot]));
	INFO("The storage refused to remove the sparse fragment of the entity destroyed from the callable");
	CHECK(bFragmentStillStored);
	INFO("A removal made once the visit has returned is accepted");
	CHECK(bLeftoverRemoved);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitBatchDestructionFlushesCommands
//-----------------------------------------------------------------------------
/**
 * BatchDestroyEntities called from a FMassEntityManager::ForEachSparseElement callable flushes the manager's deferred commands
 * when a destroy observer runs, so a sparse fragment removal the callable deferred runs inside the visit, where the storage reports and refuses it.
 * DestroyEntity runs the same observer and leaves the command deferred until the flush made once the visit has returned.
 * Neither destroyed entity holds a sparse fragment, so the destructions themselves are not reported.
 * The reports are counted off the log, since FInProgressTestScope turns them into logged errors that MassTests does not fail on.
 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the case exists only where WITH_MASSENTITY_DEBUG is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitBatchDestructionFlushesCommands", "[Mass][SparseElements]")
{
	const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	// the slots of Entities: the entity that hosts the visited element, the one whose sparse fragment the deferred command removes,
	// and the ones destroyed through DestroyEntity and through BatchDestroyEntities
	constexpr int32 VisitedSlot = 0;
	constexpr int32 FragmentHolderSlot = 1;
	constexpr int32 SingleDestroySlot = 2;
	constexpr int32 BatchDestroySlot = 3;
	constexpr int32 NumSlots = 4;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, NumSlots, Entities);
	FMassEntityManager& Manager = *EntityManager;
	Manager.AddElementToEntity(Entities[VisitedSlot], VisitedType);
	Manager.AddElementToEntity(Entities[FragmentHolderSlot], IntType);
	FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();
	const FMassEntityHandle FragmentHolder = Entities[FragmentHolderSlot];

	int32 NumObserverRuns = 0;
	UMassLLTProcessorBase* DestroyObserver = NewTestProcessor<UMassLLTProcessorBase>(EntityManager);
	DestroyObserver->EntityQuery.AddRequirement<FTestFragment_Float>(EMassFragmentAccess::ReadOnly);
	DestroyObserver->ForEachEntityChunkExecutionFunction = [&NumObserverRuns](FMassExecutionContext&)
	{
		++NumObserverRuns;
	};
	Manager.GetObserverManager().AddObserverInstance(FTestFragment_Float::StaticStruct(), EMassObservedOperationFlags::Remove, DestroyObserver);

	auto DeferFragmentRemoval = [&Manager, FragmentHolder, IntType]()
	{
		Manager.Defer().PushCommand<FMassDeferredRemoveCommand>([FragmentHolder, IntType](FMassEntityManager& InManager)
		{
			InManager.RemoveElementFromEntity(FragmentHolder, IntType);
		});
	};

	// kept up over the removal at the end too, so that one still refused is a logged error rather than a fatal one
	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
	SparseStorage::FRefusalCounter RefusalCounter(SparseStorage::VisitRefusalText);

	Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Manager, &Entities, &DeferFragmentRemoval](FTestFragment_SparseIntNonZeroDefault&)
	{
		DeferFragmentRemoval();
		Manager.DestroyEntity(Entities[SingleDestroySlot]);
	});
	const int32 NumObserverRunsOfSingleDestroy = NumObserverRuns;
	const int32 NumRefusalsOfSingleDestroy = RefusalCounter.GetCount();
	const bool bCommandLeftDeferred = Manager.Defer().HasPendingCommands();
	Manager.FlushCommands();

	INFO("The destroy observer ran for the entity destroyed through DestroyEntity");
	CHECK(NumObserverRunsOfSingleDestroy == 1);
	INFO("DestroyEntity called from the callable leaves the deferred removal deferred");
	CHECK(bCommandLeftDeferred);
	INFO("Nothing is reported for the visit whose callable defers a removal and calls DestroyEntity");
	CHECK(NumRefusalsOfSingleDestroy == 0);
	INFO("The deferred removal runs at the flush made once the visit has returned");
	CHECK_FALSE(Storage.GetElementDataForEntity(FragmentHolder, IntType).IsValid());

	Manager.AddElementToEntity(FragmentHolder, IntType);
	Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Manager, &Entities, &DeferFragmentRemoval](FTestFragment_SparseIntNonZeroDefault&)
	{
		DeferFragmentRemoval();
		Manager.BatchDestroyEntities(MakeArrayView(Entities).Mid(BatchDestroySlot, 1));
	});
	const int32 NumRefusalsOfBatchDestroy = RefusalCounter.GetCount() - NumRefusalsOfSingleDestroy;
	const bool bCommandFlushed = Manager.Defer().HasPendingCommands() == false;
	const bool bFragmentStillStored = Storage.GetElementDataForEntity(FragmentHolder, IntType).IsValid();
	// the archetype cleared the entity's record of the fragment though the storage refused the removal, so the storage's element is dropped here
	const bool bLeftoverRemoved = Storage.RemoveElementFromEntity(FragmentHolder, IntType);

	INFO("The destroy observer ran for the entity destroyed through BatchDestroyEntities");
	CHECK(NumObserverRuns == NumObserverRunsOfSingleDestroy + 1);
	INFO("BatchDestroyEntities called from the callable flushes the deferred removal");
	CHECK(bCommandFlushed);
	INFO("The removal flushed inside the visit is reported once");
	CHECK(NumRefusalsOfBatchDestroy == 1);
	INFO("The storage refused the removal flushed inside the visit");
	CHECK(bFragmentStillStored);
	INFO("A removal made once the visit has returned is accepted");
	CHECK(bLeftoverRemoved);
}
#endif // WITH_MASSENTITY_DEBUG

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitRemoveEntityOfNonHolder
//-----------------------------------------------------------------------------
/**
 * RemoveEntity called from a ForEachElement callable is reported only if the entity holds an element of a type the call names:
 * a pool of that type that holds other entities' elements is not enough.
 * A removal from an entity that holds no such element removes nothing either way, so the report is what tells the outcomes apart.
 * The reports are counted off the log, since FInProgressTestScope turns them into logged errors that MassTests does not fail on.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitRemoveEntityOfNonHolder", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
	FMassElementBitSet IntTypeBits;
	IntTypeBits.Add(IntType);

	constexpr int32 VisitedIndex = 0;
	constexpr int32 HolderIndex = 1;
	constexpr int32 NonHolderIndex = 2;

	FSparseElementsStorage Storage;
	(void)Storage.AddElementToEntity(MakeIndexHandle(VisitedIndex), VisitedType);
	(void)Storage.AddElementToEntity(MakeIndexHandle(HolderIndex), IntType);

	const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
	SparseStorage::FRefusalCounter RefusalCounter(SparseStorage::VisitRefusalText);

	int32 NumNonHolderVisitCalls = 0;
	Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Storage, &IntTypeBits, &NumNonHolderVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumNonHolderVisitCalls;
		Storage.RemoveEntity(MakeIndexHandle(NonHolderIndex), IntTypeBits);
	});
	const int32 NumRefusalsForNonHolder = RefusalCounter.GetCount();
	INFO("The visit removing the entity that holds no element called once");
	CHECK(NumNonHolderVisitCalls == 1);
	INFO("RemoveEntity for an entity that holds no element of the named type is not reported, though the type has a pool");
	CHECK(NumRefusalsForNonHolder == 0);

	int32 NumHolderVisitCalls = 0;
	Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
		[&Storage, &IntTypeBits, &NumHolderVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
	{
		++NumHolderVisitCalls;
		Storage.RemoveEntity(MakeIndexHandle(HolderIndex), IntTypeBits);
	});
	INFO("The visit removing the entity that holds an element called once");
	CHECK(NumHolderVisitCalls == 1);
	INFO("RemoveEntity for the entity that holds an element of the named type is reported once");
	CHECK(RefusalCounter.GetCount() - NumRefusalsForNonHolder == 1);
	INFO("The element of the entity RemoveEntity was refused for is still stored");
	CHECK(Storage.GetElementDataForEntity(MakeIndexHandle(HolderIndex), IntType).IsValid());
}
#endif // DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST

//-----------------------------------------------------------------------------
// FSparseElements_Storage_GapChunksAreQueryable
//-----------------------------------------------------------------------------
/**
 * Adding at a high entity index grows the chunk array over the whole range, leaving every slot below the target chunk free.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::GapChunksAreQueryable", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 OccupiedIndex = 3 * ElementsPerChunk;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);

	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(OccupiedIndex)).Value = OccupiedIndex;
#if WITH_MASSENTITY_DEBUG
	{
		const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("The chunk array spans the target chunk's index");
		CHECK(Layout.NumChunks == 4);
		INFO("Only the target chunk is in the pool");
		CHECK(Layout.NumAllocatedChunks == 1);
	}
#endif // WITH_MASSENTITY_DEBUG

	const FSparseElementsStorage& ConstStorage = Storage;
	for (int32 Index = 0; Index < OccupiedIndex; ++Index)
	{
		INFO("Querying a gap chunk's entity index yields an invalid view");
		CHECK_FALSE(ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
		INFO("Querying a gap chunk's entity index yields an invalid mutable view");
		CHECK_FALSE(Storage.GetMutableElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
	}
	INFO("The occupied index is still readable");
	CHECK(ConstStorage.GetElementDataForEntity(MakeIndexHandle(OccupiedIndex), ElementType).IsValid());
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_EmptyPoolRefills
//-----------------------------------------------------------------------------
/**
 * Emptying the whole pool releases every chunk and parks the last released allocation,
 * and refilling adopts that allocation and stores correct values.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::EmptyPoolRefills", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const SparseStorage::FScopedSpareChunkLimit SpareChunkLimit(1);
	INFO("The spare chunk limit takes the forced value");
	CHECK(SpareChunkLimit.IsInEffect(1));

	constexpr int32 NumElements = 8;
	constexpr int32 NumCycles = 3;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	const FSparseElementsStorage& ConstStorage = Storage;

	for (int32 Cycle = 0; Cycle < NumCycles; ++Cycle)
	{
		for (int32 Index = 0; Index < NumElements; ++Index)
		{
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Cycle * NumElements + Index;
		}
		INFO("Every element of the cycle is present");
		CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == NumElements);
#if WITH_MASSENTITY_DEBUG
		{
			const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
			INFO("The cycle's elements share one allocated chunk");
			CHECK(Layout.NumAllocatedChunks == 1);
			INFO("A refill adopts the parked allocation rather than leaving it idle");
			CHECK(Layout.NumSpareChunks == 0);
		}
#endif // WITH_MASSENTITY_DEBUG

		for (int32 Index = 0; Index < NumElements; ++Index)
		{
			const FConstStructView View = ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType);
			INFO("Element of the cycle is readable");
			// REQUIRE: the line below dereferences the view
			REQUIRE(View.IsValid());
			INFO("Element of the cycle holds the value it was given");
			CHECK(View.Get<const FTestFragment_SparseInt>().Value == Cycle * NumElements + Index);
		}

		for (int32 Index = 0; Index < NumElements; ++Index)
		{
			INFO("Removing an added element succeeds");
			CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
		}
		INFO("The pool is empty at the end of the cycle");
		CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == 0);
		INFO("Iterating an emptied pool yields nothing");
		CHECK_FALSE(bool(Storage.CreateElementIterator(ElementType)));
#if WITH_MASSENTITY_DEBUG
		{
			const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
			INFO("An emptied pool hosts no chunk");
			CHECK(Layout.NumAllocatedChunks == 0);
			INFO("An emptied pool parks the released allocation");
			CHECK(Layout.NumSpareChunks == 1);
		}
#endif // WITH_MASSENTITY_DEBUG
	}
}

#if WITH_MASSENTITY_DEBUG
//-----------------------------------------------------------------------------
// FSparseElements_Storage_CrossChunkChurnReusesSpare
//-----------------------------------------------------------------------------
/**
 * Emptying one chunk and then filling a different one has to move the one released allocation between chunk indices,
 * so churn across chunks never allocates a chunk while a released allocation sits idle.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::CrossChunkChurnReusesSpare", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const SparseStorage::FScopedSpareChunkLimit SpareChunkLimit(1);
	INFO("The spare chunk limit takes the forced value");
	CHECK(SpareChunkLimit.IsInEffect(1));

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 NumToggles = 4;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);

	// the anchor keeps chunk 2 populated, and the mover alternates between chunk 0 and chunk 1
	constexpr int32 AnchorIndex = 2 * ElementsPerChunk + 1;
	constexpr int32 MoverIndices[] = { 1, ElementsPerChunk + 1 };
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(AnchorIndex)).Value = AnchorIndex;
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(MoverIndices[0])).Value = MoverIndices[0];

	for (int32 Toggle = 0; Toggle < NumToggles; ++Toggle)
	{
		const int32 FromIndex = MoverIndices[Toggle % 2];
		const int32 ToIndex = MoverIndices[(Toggle + 1) % 2];

		INFO("Removing the chunk's only element succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(FromIndex), ElementType));
		FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("The emptied chunk's allocation is parked");
		CHECK(Layout.NumSpareChunks == 1);
		INFO("Only the anchor's chunk keeps an allocation");
		CHECK(Layout.NumAllocatedChunks == 1);
		INFO("The chunk array keeps its slots whichever chunk empties");
		CHECK(Layout.NumChunks == 3);

		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ToIndex)).Value = ToIndex + Toggle;
		Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("Filling a different chunk leaves no allocation parked");
		CHECK(Layout.NumSpareChunks == 0);
		INFO("The anchor's chunk and the filled chunk hold an allocation");
		CHECK(Layout.NumAllocatedChunks == 2);

		const FConstStructView View = Storage.GetElementDataForEntity(MakeIndexHandle(ToIndex), ElementType);
		INFO("The added element is readable");
		// REQUIRE: the line below dereferences the view
		REQUIRE(View.IsValid());
		INFO("The added element holds the value it was given");
		CHECK(View.Get<const FTestFragment_SparseInt>().Value == ToIndex + Toggle);
	}

	// the highest chunk is the one whose slot a shrinking array would give up
	INFO("Removing the anchor, the highest chunk's only element, succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(AnchorIndex), ElementType));
	const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
	INFO("The chunk array keeps the highest chunk's slot once that chunk is released");
	CHECK(Layout.NumChunks == 3);
	INFO("Only the mover's chunk keeps an allocation once the highest chunk is released");
	CHECK(Layout.NumAllocatedChunks == 1);
}
#endif // WITH_MASSENTITY_DEBUG

#if WITH_MASSENTITY_DEBUG
//-----------------------------------------------------------------------------
// FSparseElements_Storage_SpareChunkLimit
//-----------------------------------------------------------------------------
/** mass.sparse.MaxSpareChunksPerPool bounds how many emptied chunks a pool parks, and zero parks none. */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::SpareChunkLimit", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 NumEmptiedChunks = 4;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	for (const int32 Limit : { 0, 3, NumEmptiedChunks + 2 })
	{
		const SparseStorage::FScopedSpareChunkLimit SpareChunkLimit(Limit);
		INFO("The spare chunk limit takes the forced value");
		CHECK(SpareChunkLimit.IsInEffect(Limit));

		FSparseElementsStorage Storage;
		FSparseElementsStorage::FTypeConfig Config(ElementType);
		Config.SetElementsPerChunk(ElementsPerChunk);
		Storage.ConfigureType(ElementType, Config);

		// one element per chunk, the highest chunk staying populated
		for (int32 ChunkIndex = 0; ChunkIndex <= NumEmptiedChunks; ++ChunkIndex)
		{
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ChunkIndex * ElementsPerChunk)).Value = ChunkIndex;
		}
		for (int32 ChunkIndex = 0; ChunkIndex < NumEmptiedChunks; ++ChunkIndex)
		{
			INFO("Removing the chunk's only element succeeds");
			CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk), ElementType));
		}

		const int32 ExpectedSpareChunks = FMath::Min(Limit, NumEmptiedChunks);
		FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("Emptied chunks are parked up to the limit");
		CHECK(Layout.NumSpareChunks == ExpectedSpareChunks);
		INFO("Only the populated chunk keeps an allocation");
		CHECK(Layout.NumAllocatedChunks == 1);

		for (int32 ChunkIndex = 0; ChunkIndex < NumEmptiedChunks; ++ChunkIndex)
		{
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ChunkIndex * ElementsPerChunk)).Value = ChunkIndex + 1000;
		}
		Layout = Storage.DebugGetPoolLayout(ElementType);
		INFO("Refilling consumes every parked chunk");
		CHECK(Layout.NumSpareChunks == 0);
		INFO("Every chunk holds an allocation again");
		CHECK(Layout.NumAllocatedChunks == NumEmptiedChunks + 1);
		for (int32 ChunkIndex = 0; ChunkIndex < NumEmptiedChunks; ++ChunkIndex)
		{
			const FConstStructView View = Storage.GetElementDataForEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk), ElementType);
			INFO("The refilled element is readable");
			// REQUIRE: the line below dereferences the view
			REQUIRE(View.IsValid());
			INFO("The refilled element holds the value it was given");
			CHECK(View.Get<const FTestFragment_SparseInt>().Value == ChunkIndex + 1000);
		}
	}
}
#endif // WITH_MASSENTITY_DEBUG

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BatchAddRejectsNonSparsePayload
//-----------------------------------------------------------------------------
/** The instance batch adds store nothing for a payload that is not a sparse fragment type. */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BatchAddRejectsNonSparsePayload", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* NonSparseType = FTestFragment_Int::StaticStruct();
	const FMassEntityHandle EntityHandles[] = { MakeIndexHandle(0), MakeIndexHandle(1) };
	TArray<FTestFragment_Int> Payload;
	Payload.AddDefaulted(UE_ARRAY_COUNT(EntityHandles));
	const FTestFragment_Int Instance;

	FSparseElementsStorage Storage;
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("is not a sparse fragment type")));

		const FStructArrayView PayloadView(Payload);
		Storage.BatchAddElementInstancesToEntities(EntityHandles, PayloadView);
		Storage.BatchAddElementInstancesToEntities(EntityHandles, FStructArrayView(Payload));
		Storage.BatchAddElementInstancesToEntities(EntityHandles, FConstStructView::Make(Instance));

		INFO("Each of the three instance batch adds is expected to report the non-sparse payload once");
		CHECK(EnsureScope.GetCount() == 3);
	}

	INFO("Nothing got stored for the non-sparse type");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(NonSparseType)) == 0);
	INFO("No element is reported for the first entity");
	CHECK_FALSE(Storage.GetElementDataForEntity(EntityHandles[0], NonSparseType).IsValid());
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_IteratorInvalidAfterRemoval
//-----------------------------------------------------------------------------
/**
 * An iterator whose element was removed hands out an invalid view.
 * Covers an element removed from a chunk that stays in the pool, and a chunk released from the pool.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::IteratorInvalidAfterRemoval", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 LowIndex = 3;
	// shares LowIndex's chunk, so that chunk outlives LowIndex's removal
	constexpr int32 NeighborIndex = 5;
	constexpr int32 HighIndex = 2 * ElementsPerChunk + 3;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(LowIndex)).Value = LowIndex;
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(NeighborIndex)).Value = NeighborIndex;
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(HighIndex)).Value = HighIndex;

	const FSparseElementIterator LowIt = Storage.CreateElementIterator(ElementType);
	INFO("The iterator starts on an element");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(LowIt));
	INFO("The iterator starts on the lowest element's entity index");
	CHECK(LowIt.GetEntityIndex() == LowIndex);

	INFO("Removing the lower element succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(LowIndex), ElementType));
	INFO("A chunk that keeps another element keeps the iterator valid");
	CHECK(bool(LowIt));
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("no element at the iterator's position")));
		INFO("The view of a removed element is invalid");
		CHECK_FALSE(LowIt.GetElementView().IsValid());
		INFO("The removed element is reported once");
		CHECK(EnsureScope.GetCount() == 1);
	}
	FSparseElementIterator NextIt = LowIt;
	++NextIt;
	INFO("An iterator incremented past its removed element finds an element");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(NextIt));
	INFO("The incremented iterator is on the neighbor's entity index");
	CHECK(NextIt.GetEntityIndex() == NeighborIndex);

	FSparseElementIterator HighIt = Storage.CreateElementIterator(ElementType);
	++HighIt;
	INFO("A new iterator advanced past the neighbor finds the highest element");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(HighIt));
	INFO("The advanced iterator is on the highest element's entity index");
	CHECK(HighIt.GetEntityIndex() == HighIndex);

	INFO("Removing the highest element succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(HighIndex), ElementType));
	INFO("The iterator is invalid once its chunk is released");
	CHECK_FALSE(bool(HighIt));
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("the iterator's chunk is not in the pool")));
		INFO("The view through an iterator whose chunk was released is invalid");
		CHECK_FALSE(HighIt.GetElementView().IsValid());
		INFO("The released chunk is reported once");
		CHECK(EnsureScope.GetCount() == 1);
	}
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_IteratorViewAfterPoolRebuilt
//-----------------------------------------------------------------------------
/**
 * An iterator created before ConfigureType rebuilt its emptied pool with another chunk size is rejected, however it is used next.
 * Covers IsValid and GetElementView as the first calls after the rebuild, in a pool rebuilt smaller and one rebuilt larger,
 * and an increment first, which exhausts the iterator instead of scanning chunks of the other size.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::IteratorViewAfterPoolRebuilt", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	struct FCase
	{
		uint32 OldElementsPerChunk;
		uint32 NewElementsPerChunk;
		int32 IteratorIndex;
		bool bIncrementFirst;
	};
	// the last case's position is inside the old chunk size and past the new one
	const FCase Cases[] = { { 128, 32, 5, false }, { 32, 128, 5, false }, { 128, 32, 100, true } };
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.OldElementsPerChunk, Case.NewElementsPerChunk, Case.IteratorIndex, Case.bIncrementFirst);
		FSparseElementsStorage Storage;
		FSparseElementsStorage::FTypeConfig OldConfig(ElementType);
		OldConfig.SetElementsPerChunk(Case.OldElementsPerChunk);
		Storage.ConfigureType(ElementType, OldConfig);
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Case.IteratorIndex)).Value = Case.IteratorIndex;

		FSparseElementIterator It = Storage.CreateElementIterator(ElementType);
		INFO("The iterator starts on the element");
		CHECK(It.GetEntityIndex() == Case.IteratorIndex);
		INFO("Removing the pool's only element succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(Case.IteratorIndex), ElementType));

		FSparseElementsStorage::FTypeConfig NewConfig(ElementType);
		NewConfig.SetElementsPerChunk(Case.NewElementsPerChunk);
		Storage.ConfigureType(ElementType, NewConfig);
		// 5 is in chunk 0 at either chunk size, 40 is in chunk 0 of 128 and in chunk 1 of 32
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(5)).Value = 5;
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(40)).Value = 40;

		if (Case.bIncrementFirst)
		{
			++It;
		}
		INFO("The iterator of the pool before it was rebuilt is invalid");
		CHECK_FALSE(bool(It));
		{
			FReArmedEnsureScope EnsureScope(EnsureMessageContains(
				Case.bIncrementFirst ? TEXT("the iterator has no element position") : TEXT("no element at the iterator's position")));
			INFO("The view through the iterator of the pool before it was rebuilt is invalid");
			CHECK_FALSE(It.GetElementView().IsValid());
			INFO("The rejection is reported once");
			CHECK(EnsureScope.GetCount() == 1);
		}
	}
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_IteratorSteppedPastReleasedChunk
//-----------------------------------------------------------------------------
/**
 * An iterator can be incremented after the chunk it stands on was released.
 * Covers removing every element from under the iterator, an exhausted iterator after the pool grew, and a chunk released and created again.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::IteratorSteppedPastReleasedChunk", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 32;
	// one element per chunk, the last one past a run of chunk indices the pool holds no chunk at
	const int32 Indices[] = { 3, ElementsPerChunk + 3, 40 * ElementsPerChunk + 3 };
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);
	for (const int32 Index : Indices)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
	}

	int32 NumVisited = 0;
	FSparseElementIterator It = Storage.CreateElementIterator(ElementType);
	for (; It; ++It)
	{
		INFO("The iterator visits no more elements than were added");
		// REQUIRE: the line below indexes Indices
		REQUIRE(NumVisited < static_cast<int32>(UE_ARRAY_COUNT(Indices)));
		INFO("Elements are visited in entity index order");
		CHECK(It.GetEntityIndex() == Indices[NumVisited]);
		++NumVisited;
		INFO("Removing the element under the iterator succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(It.GetEntityIndex()), ElementType));
	}
	INFO("Every element was visited although each visit released the iterator's chunk");
	CHECK(NumVisited == static_cast<int32>(UE_ARRAY_COUNT(Indices)));
	INFO("Every visited element was removed");
	CHECK(static_cast<int32>(Storage.GetNumElementsOfType(ElementType)) == 0);

	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(80 * ElementsPerChunk + 3));
	++It;
	INFO("An exhausted iterator stays exhausted after the pool grew");
	CHECK_FALSE(bool(It));

	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3));
	const FSparseElementIterator StaleIt = Storage.CreateElementIterator(ElementType);
	INFO("A new iterator starts on an element");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(StaleIt));
	INFO("A new iterator starts on the lowest element");
	CHECK(StaleIt.GetEntityIndex() == 3);
	INFO("Removing the chunk's only element succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(3), ElementType));
	INFO("The iterator is invalid once its chunk is released");
	CHECK_FALSE(bool(StaleIt));
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(5));
	INFO("The iterator is valid again once its chunk is created again");
	CHECK(bool(StaleIt));
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("no element at the iterator's position")));
		INFO("The view of an element that is not in the chunk created again is invalid");
		CHECK_FALSE(StaleIt.GetElementView().IsValid());
		INFO("The missing element is reported once");
		CHECK(EnsureScope.GetCount() == 1);
	}

	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3)).Value = 3;
	const FStructView ReAddedView = StaleIt.GetElementView();
	INFO("The view is valid once the element is added again to the chunk created again");
	// REQUIRE: the line below reads through the view
	REQUIRE(ReAddedView.IsValid());
	INFO("The view reads the element added again");
	CHECK(ReAddedView.Get<FTestFragment_SparseInt>().Value == 3);

	FSparseElementIterator NextIt = StaleIt;
	++NextIt;
	INFO("An iterator incremented in a chunk created again finds the chunk's next element");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(NextIt));
	INFO("The incremented iterator is on the next element's entity index");
	CHECK(NextIt.GetEntityIndex() == 5);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_IteratorScansMultiWordChunks
//-----------------------------------------------------------------------------
/**
 * The iterator finds every element of chunks whose occupation mask spans several words.
 * Covers elements on both sides of each word boundary and of the chunk boundary, and elements removed ahead of the iterator.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::IteratorScansMultiWordChunks", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 128;
	const int32 Indices[] = { 0, 31, 32, 63, 64, 127, 128, 255 };
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);
	for (const int32 Index : Indices)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
	}

	int32 NumVisited = 0;
	for (FSparseElementIterator It = Storage.CreateElementIterator(ElementType); It; ++It)
	{
		INFO("The iterator visits no more elements than were added");
		// REQUIRE: the line below indexes Indices
		REQUIRE(NumVisited < static_cast<int32>(UE_ARRAY_COUNT(Indices)));
		INFO("Elements are visited in entity index order");
		CHECK(It.GetEntityIndex() == Indices[NumVisited]);
		++NumVisited;
	}
	INFO("Every element was visited");
	CHECK(NumVisited == static_cast<int32>(UE_ARRAY_COUNT(Indices)));

	FSparseElementIterator It = Storage.CreateElementIterator(ElementType);
	INFO("Removing the last element of the first word succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(31), ElementType));
	INFO("Removing the first element of the second word succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(32), ElementType));
	++It;
	INFO("The iterator finds an element past the removed ones");
	// REQUIRE: the line below reads the iterator's position
	REQUIRE(bool(It));
	INFO("The iterator skips the removed elements");
	CHECK(It.GetEntityIndex() == 63);

	// 10 is behind the iterator's position, 100 in the iterator's chunk, the last one in a chunk the pool does not hold yet
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(10));
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(100));
	Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3 * ElementsPerChunk + 5));
	const int32 Remaining[] = { 64, 100, 127, 128, 255, 3 * ElementsPerChunk + 5 };
	int32 NumRemainingVisited = 0;
	for (++It; It; ++It)
	{
		INFO("The iterator visits no more elements than lie past its position");
		// REQUIRE: the line below indexes Remaining
		REQUIRE(NumRemainingVisited < static_cast<int32>(UE_ARRAY_COUNT(Remaining)));
		INFO("Elements past the iterator's position are visited in entity index order, the ones added during iteration included");
		CHECK(It.GetEntityIndex() == Remaining[NumRemainingVisited]);
		++NumRemainingVisited;
	}
	INFO("Every element past the iterator's position was visited");
	CHECK(NumRemainingVisited == static_cast<int32>(UE_ARRAY_COUNT(Remaining)));
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitScansMultiWordChunks
//-----------------------------------------------------------------------------
/**
 * ForEachElement visits every element once, in entity index order, and reports each one's entity index.
 * Covers elements on both sides of each word boundary of the first chunk and of its end, a chunk far past chunk indices the pool does not hold,
 * and a chunk size other than the default, which changes how an entity index is put together from a chunk index.
 * The elements are added in descending order, so that the order of the visit is not the order of the adds.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitScansMultiWordChunks", "[Mass][SparseElements]")
{
	for (const int32 ElementsPerChunk : SparseStorage::MultiWordChunkSizes)
	{
		FSparseElementsStorage Storage;
		const SparseStorage::FMultiWordChunkElements Stored = SparseStorage::AddMultiWordChunkElements(Storage, ElementsPerChunk);
		INFO("Requested chunk size is used verbatim");
		CHECK(Stored.ElementsPerChunkUsed == ElementsPerChunk);

		TArray<int32> VisitedIndices;
		TArray<int32> VisitedValues;
		Storage.ForEachElement<FTestFragment_SparseInt>([&VisitedIndices, &VisitedValues](FTestFragment_SparseInt& Element, const int32 EntityIndex)
		{
			VisitedIndices.Add(EntityIndex);
			VisitedValues.Add(Element.Value);
		});
		INFO("The visit reports exactly the entity indices that have an element, in ascending order");
		CHECK(VisitedIndices == Stored.ExpectedIndices);
		INFO("The visit hands out each entity index's own element");
		CHECK(VisitedValues == Stored.ExpectedValues);

		TArray<int32> ValuesSeenWithoutIndex;
		Storage.ForEachElement<FTestFragment_SparseInt>([&ValuesSeenWithoutIndex](FTestFragment_SparseInt& Element)
		{
			ValuesSeenWithoutIndex.Add(Element.Value);
		});
		INFO("A callable that takes no entity index is given the same elements in the same order");
		CHECK(ValuesSeenWithoutIndex == Stored.ExpectedValues);
	}
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitOfEmptyOrMissingPool
//-----------------------------------------------------------------------------
/**
 * ForEachElement does not call the callable for a type the storage has no pool for, for a pool that never held an element
 * and for a pool whose elements were all removed.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitOfEmptyOrMissingPool", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	const FSparseElementsStorage& ConstStorage = Storage;

	int32 NumCalls = 0;
	auto CountInt = [&NumCalls](const FTestFragment_SparseInt&)
	{
		++NumCalls;
	};

	Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	ConstStorage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	INFO("Visiting a type the storage has no pool for calls nothing");
	CHECK(NumCalls == 0);

	FSparseElementsStorage::FTypeConfig Config(IntType);
	Storage.ConfigureType(IntType, Config);
	Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	ConstStorage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	INFO("Visiting a pool that never held an element calls nothing");
	CHECK(NumCalls == 0);

	// in two chunks at the default chunk size
	constexpr int32 Indices[] = { 3, 40, 200 };
	for (const int32 Index : Indices)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), IntType);
	}
	Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	INFO("The callable used is called once per element of a populated pool");
	CHECK(NumCalls == static_cast<int32>(UE_ARRAY_COUNT(Indices)));
	NumCalls = 0;
	for (const int32 Index : Indices)
	{
		INFO("Removing an added element succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(Index), IntType));
	}
	Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	ConstStorage.ForEachElement<FTestFragment_SparseInt>(CountInt);
	INFO("Visiting a pool whose elements were all removed calls nothing");
	CHECK(NumCalls == 0);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitAfterChunkRelease
//-----------------------------------------------------------------------------
/**
 * ForEachElement skips the entity indices of released chunks, and a chunk built on a parked allocation shows only the elements added since.
 * With the limit forced to one spare chunk, one of the two emptied chunks is parked with the memory of 32 destroyed elements in it,
 * which the case asserts where WITH_MASSENTITY_DEBUG is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitAfterChunkRelease", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const SparseStorage::FScopedSpareChunkLimit SpareChunkLimit(1);
	INFO("The spare chunk limit takes the forced value");
	CHECK(SpareChunkLimit.IsInEffect(1));

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 ReAddedValueOffset = 1000;
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	Config.SetElementsPerChunk(ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);

	for (int32 Index = 0; Index < 3 * ElementsPerChunk; ++Index)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
	}
	for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
	{
		INFO("Removing an added element succeeds");
		CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
	}

	TArray<int32> ExpectedIndices;
	TArray<int32> ExpectedValues;
	for (int32 Index = 2 * ElementsPerChunk; Index < 3 * ElementsPerChunk; ++Index)
	{
		ExpectedIndices.Add(Index);
		ExpectedValues.Add(Index);
	}

	TArray<int32> VisitedIndices;
	TArray<int32> VisitedValues;
	auto Collect = [&VisitedIndices, &VisitedValues](const FTestFragment_SparseInt& Element, const int32 EntityIndex)
	{
		VisitedIndices.Add(EntityIndex);
		VisitedValues.Add(Element.Value);
	};
	Storage.ForEachElement<FTestFragment_SparseInt>(Collect);
	INFO("With two chunks released the visit reports the entity indices of the surviving chunk only");
	CHECK(VisitedIndices == ExpectedIndices);
	INFO("With two chunks released the visit hands out the surviving chunk's elements");
	CHECK(VisitedValues == ExpectedValues);
#if WITH_MASSENTITY_DEBUG
	INFO("One released allocation is parked for reuse");
	CHECK(Storage.DebugGetPoolLayout(ElementType).NumSpareChunks == 1);
#endif // WITH_MASSENTITY_DEBUG

	// one element in each chunk created again, so that every other slot of a reused allocation would show as a stale element
	constexpr int32 ReAddedIndices[] = { 1, ElementsPerChunk + 8 };
	for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(ReAddedIndices); ++Slot)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ReAddedIndices[Slot])).Value = ReAddedIndices[Slot] + ReAddedValueOffset;
		ExpectedIndices.Insert(ReAddedIndices[Slot], Slot);
		ExpectedValues.Insert(ReAddedIndices[Slot] + ReAddedValueOffset, Slot);
	}
#if WITH_MASSENTITY_DEBUG
	INFO("A chunk created again took the parked allocation");
	CHECK(Storage.DebugGetPoolLayout(ElementType).NumSpareChunks == 0);
#endif // WITH_MASSENTITY_DEBUG

	VisitedIndices.Reset();
	VisitedValues.Reset();
	Storage.ForEachElement<FTestFragment_SparseInt>(Collect);
	INFO("With the released chunks created again the visit reports the re-added entity indices and no other of those chunks");
	CHECK(VisitedIndices == ExpectedIndices);
	INFO("With the released chunks created again the visit hands out the re-added values");
	CHECK(VisitedValues == ExpectedValues);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitWritesThrough
//-----------------------------------------------------------------------------
/**
 * The reference ForEachElement hands out is the stored element: a write through it is read back by the getters.
 * The const overload hands out the same elements as const references.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitWritesThrough", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();
	constexpr int32 Indices[] = { 2, 70, 300 };
	constexpr int32 Increment = 100;

	FSparseElementsStorage Storage;
	const FSparseElementsStorage& ConstStorage = Storage;
	for (const int32 Index : Indices)
	{
		Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
	}

	Storage.ForEachElement<FTestFragment_SparseInt>([Increment](FTestFragment_SparseInt& Element)
	{
		Element.Value += Increment;
	});
	for (const int32 Index : Indices)
	{
		const FConstStructView View = ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType);
		INFO("A visited element is still stored");
		// REQUIRE: the line below dereferences the view
		REQUIRE(View.IsValid());
		INFO("The getter reads the value written through the visit's reference");
		CHECK(View.Get<const FTestFragment_SparseInt>().Value == Index + Increment);
	}

	int32 NumVisited = 0;
	int32 NumAtStoredAddress = 0;
	int32 NumWithWrittenValue = 0;
	int32 NumConstReferences = 0;
	ConstStorage.ForEachElement<FTestFragment_SparseInt>(
		[&ConstStorage, &NumVisited, &NumAtStoredAddress, &NumWithWrittenValue, &NumConstReferences, ElementType, Increment]
		(auto& Element, const int32 EntityIndex)
	{
		// checked at runtime: the mutable overload's constraint check also instantiates this body with a mutable element
		if (std::is_same_v<decltype(Element), const FTestFragment_SparseInt&>)
		{
			++NumConstReferences;
		}
		++NumVisited;
		const uint8* const StoredMemory = ConstStorage.GetElementDataForEntity(MakeIndexHandle(EntityIndex), ElementType).GetMemory();
		if (StoredMemory == reinterpret_cast<const uint8*>(&Element))
		{
			++NumAtStoredAddress;
		}
		if (Element.Value == EntityIndex + Increment)
		{
			++NumWithWrittenValue;
		}
	});
	INFO("The const overload visits every element");
	CHECK(NumVisited == static_cast<int32>(UE_ARRAY_COUNT(Indices)));
	INFO("The const overload hands out the address the getter reports for the entity index");
	CHECK(NumAtStoredAddress == NumVisited);
	INFO("The const overload reads the values written through the mutable one");
	CHECK(NumWithWrittenValue == NumVisited);
	INFO("The const overload hands out const references");
	CHECK(NumConstReferences == NumVisited);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitNestedAndFromDestructor
//-----------------------------------------------------------------------------
/**
 * Nested ForEachElement calls, of the visited type and of another, run to completion, and the storage accepts changes once the outer one returns.
 * A visit made from an element's destructor, during a removal and while the type's pool is dropped, sees the type's other element only.
 * Where the refusal is observable, an add made from that destructor after its visit is still refused as a call from a destructor,
 * whose report the case counts off the log.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitNestedAndFromDestructor", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
	const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
	FMassElementBitSet HookTypeBits;
	HookTypeBits.Add(HookType);

	FSparseElementsStorage Storage;
	constexpr int32 NumInts = 3;
	constexpr int32 NumFloats = 2;
	for (int32 Index = 0; Index < NumInts; ++Index)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), IntType);
	}
	for (int32 Index = 0; Index < NumFloats; ++Index)
	{
		(void)Storage.AddElementToEntity(MakeIndexHandle(Index), FTestFragment_SparseFloat::StaticStruct());
	}

	int32 NumOuterCalls = 0;
	int32 NumNestedIntCalls = 0;
	int32 NumNestedFloatCalls = 0;
	Storage.ForEachElement<FTestFragment_SparseInt>([&Storage, &NumOuterCalls, &NumNestedIntCalls, &NumNestedFloatCalls](FTestFragment_SparseInt&)
	{
		++NumOuterCalls;
		Storage.ForEachElement<FTestFragment_SparseInt>([&NumNestedIntCalls](FTestFragment_SparseInt&)
		{
			++NumNestedIntCalls;
		});
		Storage.ForEachElement<FTestFragment_SparseFloat>([&NumNestedFloatCalls](FTestFragment_SparseFloat&)
		{
			++NumNestedFloatCalls;
		});
	});
	INFO("The outer visit calls once per element");
	CHECK(NumOuterCalls == NumInts);
	INFO("Every nested visit of the visited type calls once per element");
	CHECK(NumNestedIntCalls == NumInts * NumInts);
	INFO("Every nested visit of another type calls once per element of that type");
	CHECK(NumNestedFloatCalls == NumInts * NumFloats);
	bool bAddAcceptedAfterVisits = false;
	{
		// a call still refused is then an invalid view rather than a fatal failure
		const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
		bAddAcceptedAfterVisits = Storage.AddElementToEntity(MakeIndexHandle(NumInts), IntType).IsValid();
	}
	INFO("An add made once the nested visits have returned is accepted");
	CHECK(bAddAcceptedAfterVisits);

	ON_SCOPE_EXIT
	{
		FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
	};

	bool bHookRan = false;
	TArray<int32> VisitedIndices;
	int32 NumIntsVisited = 0;
	// index 0 hosts the element whose destructor runs the hook, index 1 an element that is still stored while it runs
	// the hook type is visited through the runtime-typed overload: its destructor keeps it out of CFragment, which the typed one requires
	auto ArmHook = [&Storage, &bHookRan, &VisitedIndices, &NumIntsVisited, HookType]()
	{
		bHookRan = false;
		VisitedIndices.Reset();
		NumIntsVisited = 0;
		(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);
		(void)Storage.AddElementToEntity(MakeIndexHandle(1), HookType);
		FTestFragment_SparseDestructorHook::OnDestroyed = [&Storage, &bHookRan, &VisitedIndices, &NumIntsVisited, HookType]()
		{
			bHookRan = true;
			Storage.ForEachElement(HookType, [&VisitedIndices](FStructView, const int32 EntityIndex)
			{
				VisitedIndices.Add(EntityIndex);
			});
			Storage.ForEachElement<FTestFragment_SparseInt>([&NumIntsVisited](FTestFragment_SparseInt&)
			{
				++NumIntsVisited;
			});
		};
	};

	ArmHook();
	INFO("Removing the element succeeds");
	CHECK(Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
	INFO("The destructor ran during the removal");
	CHECK(bHookRan);
	INFO("A visit made from the destructor during the removal sees the other element only");
	CHECK(VisitedIndices == TArray<int32>({ 1 }));
	INFO("A visit of another type made from the destructor during the removal sees all its elements");
	CHECK(NumIntsVisited == NumInts + 1);

	// the pool's destructor destroys elements in entity index order, so the hook runs for index 0 while index 1 is still stored
	ArmHook();
	Storage.DropTypePools(HookTypeBits);
	INFO("The destructor ran during the pool drop");
	CHECK(bHookRan);
	INFO("A visit made from the destructor during the pool drop sees the other element only");
	CHECK(VisitedIndices == TArray<int32>({ 1 }));
	INFO("A visit of another type made from the destructor during the pool drop sees all its elements");
	CHECK(NumIntsVisited == NumInts + 1);

// the refused add is observed through FInProgressTestScope's recovery, which exists outside Shipping and Test builds only
#if DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	constexpr int32 RefusedIndex = 20;
	bool bAddRefused = false;
	ArmHook();
	FTestFragment_SparseDestructorHook::OnDestroyed = [&Storage, &bAddRefused, InnerHook = FTestFragment_SparseDestructorHook::OnDestroyed, IntType]()
	{
		InnerHook();
		bAddRefused = Storage.AddElementToEntity(MakeIndexHandle(RefusedIndex), IntType).IsValid() == false;
	};
	bool bRemoved = false;
	int32 NumDestructorRefusals = 0;
	{
		const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
		SparseStorage::FRefusalCounter DestructorRefusalCounter(SparseStorage::DestructorRefusalText);
		bRemoved = Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType);
		NumDestructorRefusals = DestructorRefusalCounter.GetCount();
	}
	INFO("Removing the element whose destructor visits and then adds succeeds");
	CHECK(bRemoved);
	INFO("The add made from the destructor is reported once as a call from a destructor");
	CHECK(NumDestructorRefusals == 1);
	INFO("The destructor's visit ran before its add");
	CHECK(VisitedIndices == TArray<int32>({ 1 }));
	INFO("The add made from the destructor after its visit is refused");
	CHECK(bAddRefused);
	INFO("The element the destructor tried to add is not stored");
	CHECK_FALSE(Storage.GetMutableElementDataForEntity(MakeIndexHandle(RefusedIndex), IntType).IsValid());
#endif // DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitRuntimeTyped
//-----------------------------------------------------------------------------
/**
 * The runtime-typed ForEachElement visits the same elements in the same order as the typed one, each as a view of the element type.
 * Visiting a type that has no element type index does not mint one.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitRuntimeTyped", "[Mass][SparseElements]")
{
	const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

	for (const int32 ElementsPerChunk : SparseStorage::MultiWordChunkSizes)
	{
		FSparseElementsStorage Storage;
		const SparseStorage::FMultiWordChunkElements Stored = SparseStorage::AddMultiWordChunkElements(Storage, ElementsPerChunk);

		TArray<int32> VisitedIndices;
		TArray<int32> VisitedValues;
		int32 NumViewsOfOtherType = 0;
		Storage.ForEachElement(ElementType
			, [&VisitedIndices, &VisitedValues, &NumViewsOfOtherType, ElementType](const FStructView Element, const int32 EntityIndex)
		{
			if (Element.GetScriptStruct() != ElementType)
			{
				++NumViewsOfOtherType;
				return;
			}
			VisitedIndices.Add(EntityIndex);
			VisitedValues.Add(Element.Get<FTestFragment_SparseInt>().Value);
		});
		INFO("Every view the runtime-typed visit hands out is of the visited type");
		CHECK(NumViewsOfOtherType == 0);
		INFO("The runtime-typed visit reports exactly the entity indices that have an element, in ascending order");
		CHECK(VisitedIndices == Stored.ExpectedIndices);
		INFO("The runtime-typed visit hands out each entity index's own element");
		CHECK(VisitedValues == Stored.ExpectedValues);
	}

	FSparseElementsStorage Storage;
	const SparseStorage::FScopedSparseFragmentType ScopedType;
	const int32 RegisteredTypesCount = FMassElementBitSet::GetMaxNum();
	int32 NumCalls = 0;
	Storage.ForEachElement(ScopedType.Type, [&NumCalls](FStructView, int32)
	{
		++NumCalls;
	});
	INFO("Visiting a never-added type calls nothing");
	CHECK(NumCalls == 0);
	INFO("Visiting a never-added type does not mint an element type index for it");
	CHECK(FMassElementBitSet::GetMaxNum() == RegisteredTypesCount);
}

//-----------------------------------------------------------------------------
// FSparseElements_Storage_BulkVisitThroughEntityManager
//-----------------------------------------------------------------------------
/**
 * FMassEntityManager::ForEachSparseElement visits the manager's sparse fragments, and the entity index it reports is the owning entity's.
 * The runtime-typed overload visits nothing for a type that is not a sparse fragment.
 * Observing that takes an element of such a type in the manager's storage,
 * put there through DebugGetSparseElementsStorage where WITH_MASSENTITY_DEBUG is enabled.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::BulkVisitThroughEntityManager", "[Mass][SparseElements]")
{
	constexpr int32 Values[] = { 11, 22, 33 };
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, UE_ARRAY_COUNT(Values), Entities);
	for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(Values); ++Slot)
	{
		EntityManager->AddSparseElementToEntity<FTestFragment_SparseInt>(Entities[Slot]).Value = Values[Slot];
	}

	// by entity, since the order of the visit is that of the entity indices the manager happened to hand out
	TMap<FMassEntityHandle, int32> ExpectedValues;
	for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(Values); ++Slot)
	{
		ExpectedValues.Add(Entities[Slot], Values[Slot]);
	}

	FMassEntityManager& Manager = *EntityManager;
	const FMassEntityManager& ConstManager = Manager;

	TMap<FMassEntityHandle, int32> VisitedValues;
	int32 NumCalls = 0;
	Manager.ForEachSparseElement<FTestFragment_SparseInt>(
		[&Manager, &VisitedValues, &NumCalls](FTestFragment_SparseInt& Element, const int32 EntityIndex)
	{
		++NumCalls;
		VisitedValues.Add(Manager.CreateEntityIndexHandle(EntityIndex), Element.Value);
	});
	INFO("The typed visit calls once per sparse fragment");
	CHECK(NumCalls == static_cast<int32>(UE_ARRAY_COUNT(Values)));
	INFO("The typed visit hands out each entity's own sparse fragment");
	CHECK(VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

	VisitedValues.Reset();
	NumCalls = 0;
	ConstManager.ForEachSparseElement<FTestFragment_SparseInt>(
		[&ConstManager, &VisitedValues, &NumCalls](const FTestFragment_SparseInt& Element, const int32 EntityIndex)
	{
		++NumCalls;
		VisitedValues.Add(ConstManager.CreateEntityIndexHandle(EntityIndex), Element.Value);
	});
	INFO("The const visit calls once per sparse fragment");
	CHECK(NumCalls == static_cast<int32>(UE_ARRAY_COUNT(Values)));
	INFO("The const visit hands out each entity's own sparse fragment");
	CHECK(VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

	VisitedValues.Reset();
	NumCalls = 0;
	Manager.ForEachSparseElement(FTestFragment_SparseInt::StaticStruct()
		, [&Manager, &VisitedValues, &NumCalls](const FStructView Element, const int32 EntityIndex)
	{
		++NumCalls;
		VisitedValues.Add(Manager.CreateEntityIndexHandle(EntityIndex), Element.Get<FTestFragment_SparseInt>().Value);
	});
	INFO("The runtime-typed visit calls once per sparse fragment");
	CHECK(NumCalls == static_cast<int32>(UE_ARRAY_COUNT(Values)));
	INFO("The runtime-typed visit hands out each entity's own sparse fragment");
	CHECK(VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

#if WITH_MASSENTITY_DEBUG
	// an element of a type that is not sparse, put into the manager's storage behind its back,
	// so that it is the manager's check of the type that keeps the visit from reaching it
	const UScriptStruct* NonSparseType = FTestFragment_Int::StaticStruct();
	FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();
	(void)Storage.AddElementToEntity(Entities[0], NonSparseType);
	int32 NumStorageCalls = 0;
	int32 NumManagerCalls = 0;
	Storage.ForEachElement(NonSparseType, [&NumStorageCalls](FStructView, int32)
	{
		++NumStorageCalls;
	});
	Manager.ForEachSparseElement(NonSparseType, [&NumManagerCalls](FStructView, int32)
	{
		++NumManagerCalls;
	});
	INFO("The storage visits the element of the type that is not sparse");
	CHECK(NumStorageCalls == 1);
	INFO("The manager visits nothing for a type that is not a sparse fragment");
	CHECK(NumManagerCalls == 0);
	INFO("The element of the type that is not sparse is removed again");
	CHECK(Storage.RemoveElementFromEntity(Entities[0], NonSparseType));
#endif // WITH_MASSENTITY_DEBUG
}

#if WITH_MASSENTITY_DEBUG
//-----------------------------------------------------------------------------
// FSparseElements_Storage_ChunkAlignment
//-----------------------------------------------------------------------------
/**
 * Chunk memory has to honour the element type's alignment, not FMemory::Malloc's default.
 * The alignment check on the returned memory is best-effort: allocators often align a block past what was asked.
 * The assertion that decides is on the alignment the chunk records when it allocates, which exists only with WITH_MASSENTITY_DEBUG.
 */
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SparseElements::Storage::ChunkAlignment", "[Mass][SparseElements]")
{
	using SparseStorage::MakeIndexHandle;

	constexpr int32 ElementsPerChunk = 32;
	constexpr int32 NumChunks = 8;
	const UScriptStruct* ElementType = FTestFragment_SparseOverAligned::StaticStruct();
	const int32 ElementAlignment = ElementType->GetMinAlignment();
	INFO("The test type's alignment exceeds what a default-aligned allocation guarantees");
	CHECK(ElementAlignment >= 32);
	INFO("The test type's size keeps the chunk size off a power of two");
	CHECK(ElementType->GetStructureSize() * ElementsPerChunk == 3072);

	FSparseElementsStorage Storage;
	FSparseElementsStorage::FTypeConfig Config(ElementType);
	INFO("Requested chunk size is used verbatim");
	CHECK(static_cast<int32>(Config.SetElementsPerChunk(ElementsPerChunk)) == ElementsPerChunk);
	Storage.ConfigureType(ElementType, Config);

	// one allocation per chunk, so several allocations get sampled
	// element 0 sits on a chunk's base pointer, element 1 one stride along, so both catch a misaligned base
	for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
	{
		for (int32 ElementIndex = 0; ElementIndex < 2; ++ElementIndex)
		{
			const FStructView View = Storage.AddElementToEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk + ElementIndex), ElementType);
			INFO("View of added over-aligned element is valid");
			CHECK(View.IsValid());
			INFO("Over-aligned element's memory honours the type's alignment");
			CHECK(IsAligned(View.GetMemory(), ElementAlignment));
		}
	}
	const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
	INFO("Every sampled chunk got its own allocation");
	CHECK(Layout.NumAllocatedChunks == NumChunks);
	INFO("Every chunk allocation requested the element type's alignment");
	CHECK(Layout.ChunkMallocAlignment == ElementAlignment);
}
#endif // WITH_MASSENTITY_DEBUG

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
