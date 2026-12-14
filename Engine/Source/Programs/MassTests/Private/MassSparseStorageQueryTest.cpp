// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityElementTypes.h"
#include "Misc/ScopeExit.h"
#include "Mass/EntityManager.h"
#include "Mass/SparseElementsStorage.h"
#include "StructUtils/SharedStruct.h"
#include "StructUtils/StructArrayView.h"
#include "UObject/Class.h"

#include "TestHarness.h"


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
 * The logged error itself is not observed: MassTests does not count log lines.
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
