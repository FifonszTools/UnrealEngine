// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "HAL/IConsoleManager.h"
#include "StructUtils/SharedStruct.h"
#include "UObject/Class.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/SparseElementsStorage.h"
#include "MassEntityTestTypes.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test::SparseStorage
{
	struct FSparseStorageTestBase : FEntityTestBase
	{
		/** Creates a transient sparse fragment type, guaranteed to have no element type index minted for it yet. */
		UScriptStruct& CreateSparseFragmentType()
		{
			const FName TypeName = MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("SparseStorageTestFragment"));
			UScriptStruct* NewType = NewObject<UScriptStruct>(GetTransientPackage(), TypeName);
			check(NewType);
			NewType->SetSuperStruct(FMassSparseFragment::StaticStruct());
			NewType->Bind();
			NewType->PrepareCppStructOps();
			NewType->StaticLink(/*bRelinkExistingProperties=*/true);
			AddAutoDestroyObject(*NewType);
			return *NewType;
		}

		/**
		 * The storage only ever reads FMassEntityHandle::Index, and these tests need to place elements at chosen
		 * chunk-relative indices, which entities created through the entity manager cannot guarantee.
		 */
		static FMassEntityHandle MakeIndexHandle(const int32 Index)
		{
			return FMassEntityHandle(Index, /*InSerialNumber=*/1);
		}
	};

	/** Forces mass.sparse.MaxSpareChunksPerPool for the scope and restores the previous value. */
	struct FScopedSpareChunkLimit
	{
		explicit FScopedSpareChunkLimit(const int32 Limit)
			: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("mass.sparse.MaxSpareChunksPerPool")))
		{
			check(Variable);
			Previous = Variable->GetInt();
			Variable->Set(Limit, ECVF_SetByCode);
		}

		~FScopedSpareChunkLimit()
		{
			Variable->Set(Previous, ECVF_SetByCode);
		}

		bool IsInEffect(const int32 Limit) const
		{
			return Variable->GetInt() == Limit;
		}

		IConsoleVariable* Variable = nullptr;
		int32 Previous = 0;
	};

	struct FSparseElements_Storage_QueriesDontRegisterType : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			FSparseElementsStorage Storage;
			const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(IntsArchetype);
			UScriptStruct& NewType = CreateSparseFragmentType();

			const int32 RegisteredTypesCount = FMassElementBitSet::GetMaxNum();

			const FSparseElementsStorage& ConstStorage = Storage;
			AITEST_EQUAL(TEXT("Never-added type has no instances"), static_cast<int32>(ConstStorage.GetNumElementsOfType(&NewType)), 0);
			AITEST_FALSE(TEXT("Never-added type has no instances at all"), ConstStorage.HasAnyElementsOfType(&NewType));
			AITEST_FALSE(TEXT("Fetching a never-added type's data results in an invalid view")
				, ConstStorage.GetElementDataForEntity(EntityHandle, &NewType).IsValid());
			AITEST_FALSE(TEXT("Fetching a never-added type's mutable data results in an invalid view")
				, Storage.GetMutableElementDataForEntity(EntityHandle, &NewType).IsValid());
			AITEST_FALSE(TEXT("Removing a never-added type's element fails"), Storage.RemoveElementFromEntity(EntityHandle, &NewType));

			AITEST_EQUAL(TEXT("Read-only queries do not mint an element type index for the queried type")
				, FMassElementBitSet::GetMaxNum(), RegisteredTypesCount);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_QueriesDontRegisterType, "System.Mass.Sparse.Storage.QueriesDontRegisterType");

	/**
	 * A type with no element type index gets no pool, and every add path has to survive that.
	 * The element bitset reports INDEX_NONE for FNeutralizedStructSentinel in every config.
	 * With WITH_STRUCTUTILS_DEBUG on it does so without reporting an error itself, which isolates the storage's own guard.
	 */
	struct FSparseElements_Storage_TypeWithoutIndex : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			// tolerated rather than expected: the sentinel short-circuits to INDEX_NONE without reporting only while
			// WITH_STRUCTUTILS_DEBUG is on, and the tracker's own report is a once-per-site one either way
			GetTestRunner().AddExpectedErrorPlain(TEXT("fails the validation test"), EAutomationExpectedErrorFlags::Contains, /*Occurrences=*/-1);

			const UScriptStruct* IndexlessType = FNeutralizedStructSentinel::StaticStruct();
			AITEST_EQUAL(TEXT("The type used has no element type index"), FMassElementBitSet::GetTypeIndex(IndexlessType), INDEX_NONE);

			FSparseElementsStorage Storage;
			const FMassEntityHandle EntityHandle = MakeIndexHandle(0);

			{
				MASS_SCOPED_ENSURE_TEST(TEXT("cannot host sparse elements"), 2);

				AITEST_FALSE(TEXT("Adding an element of an indexless type produces an invalid view")
					, Storage.AddElementToEntity(EntityHandle, IndexlessType).IsValid());

				FSparseElementsStorage::FTypeConfig Config(IndexlessType);
				Storage.ConfigureType(IndexlessType, Config);
			}

			AITEST_EQUAL(TEXT("Nothing got stored for the indexless type"), static_cast<int32>(Storage.GetNumElementsOfType(IndexlessType)), 0);
			AITEST_FALSE(TEXT("Iterating an indexless type yields nothing"), bool(Storage.CreateElementIterator(IndexlessType)));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_TypeWithoutIndex, "System.Mass.Sparse.Storage.TypeWithoutIndex");

	/**
	 * Emptying a chunk releases it from the pool, leaving its slot in the chunk array free.
	 * Queries against entity indices in that chunk report no element, and the chunk comes back correctly when populated again.
	 * With the limit forced to one spare chunk the first released allocation is parked for reuse and the second is freed.
	 */
	struct FSparseElements_Storage_EmptiedChunkStaysQueryable : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const FScopedSpareChunkLimit SpareChunkLimit(1);
			AITEST_TRUE(TEXT("The spare chunk limit takes the forced value"), SpareChunkLimit.IsInEffect(1));

			// the smallest chunk size FTypeConfig accepts, so that whole chunks are cheap to fill
			constexpr int32 ElementsPerChunk = 32;
			const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

			FSparseElementsStorage Storage;
			FSparseElementsStorage::FTypeConfig Config(ElementType);
			AITEST_EQUAL(TEXT("Requested chunk size is used verbatim")
				, static_cast<int32>(Config.SetElementsPerChunk(ElementsPerChunk)), ElementsPerChunk);
			Storage.ConfigureType(ElementType, Config);

			// three chunks: emptying chunk 0 then chunk 1 releases both, chunk 2 stays populated
			constexpr int32 SurvivingIndex = 2 * ElementsPerChunk;
			for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
			{
				Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index;
			}
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(SurvivingIndex)).Value = SurvivingIndex;

			AITEST_EQUAL(TEXT("All added elements are accounted for")
				, static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), 2 * ElementsPerChunk + 1);

			for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
			{
				AITEST_TRUE(TEXT("Removing an added element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
			}
			AITEST_EQUAL(TEXT("Only the surviving chunk's element is left"), static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), 1);
#if WITH_MASSENTITY_DEBUG
			{
				const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("The chunk array keeps a slot for every chunk index it has hosted"), Layout.NumChunks, 3);
				AITEST_EQUAL(TEXT("Only the populated chunk keeps an allocation"), Layout.NumAllocatedChunks, 1);
				AITEST_EQUAL(TEXT("One released allocation is parked for reuse"), Layout.NumSpareChunks, 1);
			}
#endif // WITH_MASSENTITY_DEBUG

			const FSparseElementsStorage& ConstStorage = Storage;
			for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
			{
				AITEST_FALSE(TEXT("Querying an emptied chunk's entity index yields an invalid view")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
				AITEST_FALSE(TEXT("Querying an emptied chunk's entity index yields an invalid mutable view")
					, Storage.GetMutableElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
			}

			int32 IteratedCount = 0;
			for (FSparseElementIterator It = Storage.CreateElementIterator(ElementType); It; ++It)
			{
				AITEST_EQUAL(TEXT("Iteration only visits the surviving element"), It.GetEntityIndex(), SurvivingIndex);
				++IteratedCount;
			}
			AITEST_EQUAL(TEXT("Iteration visits exactly the surviving element"), IteratedCount, 1);

			// repopulating the released chunks has to produce correct values, so re-Init after a release is exercised too
			for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
			{
				Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Index)).Value = Index + 1000;
			}
			for (int32 Index = 0; Index < 2 * ElementsPerChunk; ++Index)
			{
				const FConstStructView View = ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType);
				AITEST_TRUE(TEXT("Re-added element is readable"), View.IsValid());
				AITEST_EQUAL(TEXT("Re-added element holds the value it was given"), View.Get<const FTestFragment_SparseInt>().Value, Index + 1000);
			}
			AITEST_EQUAL(TEXT("Re-added elements are accounted for")
				, static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), 2 * ElementsPerChunk + 1);
#if WITH_MASSENTITY_DEBUG
			{
				const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("Every repopulated chunk holds an allocation again"), Layout.NumAllocatedChunks, 3);
				AITEST_EQUAL(TEXT("Repopulating consumed the parked allocation"), Layout.NumSpareChunks, 0);
			}
#endif // WITH_MASSENTITY_DEBUG

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_EmptiedChunkStaysQueryable, "System.Mass.Sparse.Storage.EmptiedChunkStaysQueryable");

	/**
	 * A sparse element's destructor that adds or removes sparse elements is reported, once per pool add, pool remove, or populated pool destroyed.
	 * The elements it adds and removes belong to another storage:
	 * the same calls on the storage destroying the element are fatal outside Shipping builds where DO_CHECK is enabled.
	 */
	struct FSparseElements_Storage_DestructorReentryIsReported : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

			FSparseElementsStorage Storage;
			(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);
			FSparseElementsStorage OtherStorage;
			// two elements, so removing one leaves their chunk occupied
			(void)OtherStorage.AddElementToEntity(MakeIndexHandle(1), IntType);
			(void)OtherStorage.AddElementToEntity(MakeIndexHandle(2), IntType);

			ON_SCOPE_EXIT
			{
				FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
			};
			FTestFragment_SparseDestructorHook::OnDestroyed = [&OtherStorage, IntType]()
			{
				OtherStorage.RemoveElementFromEntity(MakeIndexHandle(1), IntType);
				(void)OtherStorage.AddElementToEntity(MakeIndexHandle(3), IntType);
			};

			{
				// the removal and the add made from the destructor
				MASS_SCOPED_ENSURE_TEST(TEXT("called from a sparse element's destructor, which must not add or remove sparse elements"), 2);

				AITEST_TRUE(TEXT("Removing the element whose destructor calls into the other storage succeeds")
					, Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));

				// the same calls made once the destructor has returned are not reported
				(void)OtherStorage.AddElementToEntity(MakeIndexHandle(1), IntType);
				OtherStorage.RemoveElementFromEntity(MakeIndexHandle(1), IntType);
			}

			// dropping the hook type's pool runs the destructor from the pool's own destructor
			(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);
			FMassElementBitSet HookTypeBits;
			HookTypeBits.Add(HookType);
			FMassElementBitSet IntTypeBits;
			IntTypeBits.Add(IntType);
			FTestFragment_SparseDestructorHook::OnDestroyed = [&OtherStorage, &IntTypeBits]()
			{
				OtherStorage.DropTypePools(IntTypeBits);
			};
			// the drop made from the destructor, then the populated pool it destroys
			MASS_SCOPED_ENSURE_TEST(TEXT("which must not destroy sparse element pools"), 1);
			MASS_SCOPED_ENSURE_TEST(TEXT("populated pool destroyed from a sparse element's destructor"), 1);
			Storage.DropTypePools(HookTypeBits);
			AITEST_FALSE(TEXT("The destructor ran while the hook type's pool was dropped"), bool(FTestFragment_SparseDestructorHook::OnDestroyed));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_DestructorReentryIsReported, "System.Mass.Sparse.Storage.DestructorReentryIsReported");

	/**
	 * A sparse element's destructor that drops pools is reported even when the dropped pools hold no element.
	 * The destructor is that of its pool's last element, and the pools it drops belong to another storage:
	 * dropping the pool of the element being removed frees the chunk that the removal is still writing to.
	 */
	struct FSparseElements_Storage_PoolDropFromDestructorIsReported : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

			FSparseElementsStorage Storage;
			(void)Storage.AddElementToEntity(MakeIndexHandle(0), HookType);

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

			// the drop and the deinitialization made from the destructor
			MASS_SCOPED_ENSURE_TEST(TEXT("which must not destroy sparse element pools"), 2);

			AITEST_TRUE(TEXT("Removing the pool's last element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
			AITEST_EQUAL(TEXT("The pool's last element is gone"), static_cast<int32>(Storage.GetNumElementsOfType(HookType)), 0);

			// the same calls made once the destructor has returned are not reported
			OtherStorage.DropTypePools(IntTypeBits);
			OtherStorage.Deinitialize();

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_PoolDropFromDestructorIsReported
		, "System.Mass.Sparse.Storage.PoolDropFromDestructorIsReported");

	/**
	 * The storage stops reporting an element before it runs the element's destructor.
	 * The destructor looks its own element up, counts its type's elements and iterates them, during a removal and while the type's pool is dropped.
	 */
	struct FSparseElements_Storage_ElementHiddenDuringItsDestructor : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
			AITEST_TRUE(TEXT("Removing the element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
			AITEST_TRUE(TEXT("The destructor ran during the removal"), bHookRan);
			AITEST_FALSE(TEXT("A lookup made from the destructor during the removal does not find the element"), bFoundByLookup);
			AITEST_FALSE(TEXT("A mutable lookup made from the destructor during the removal does not find the element"), bFoundByMutableLookup);
			AITEST_EQUAL(TEXT("The count taken from the destructor during the removal leaves the element out"), NumCounted, 1);
			AITEST_EQUAL(TEXT("Iteration from the destructor during the removal visits one element"), IteratedIndices.Num(), 1);
			AITEST_EQUAL(TEXT("Iteration from the destructor during the removal visits the other element"), IteratedIndices[0], 1);

			// the pool's destructor destroys elements in entity index order, so the hook runs for index 0 while index 1 is still stored
			ArmHook();
			Storage.DropTypePools(HookTypeBits);
			AITEST_TRUE(TEXT("The destructor ran during the pool drop"), bHookRan);
			AITEST_FALSE(TEXT("A lookup made from the destructor during the pool drop does not find the element"), bFoundByLookup);
			AITEST_FALSE(TEXT("A mutable lookup made from the destructor during the pool drop does not find the element"), bFoundByMutableLookup);
			AITEST_EQUAL(TEXT("The count taken from the destructor during the pool drop leaves the element out"), NumCounted, 1);
			AITEST_EQUAL(TEXT("Iteration from the destructor during the pool drop visits one element"), IteratedIndices.Num(), 1);
			AITEST_EQUAL(TEXT("Iteration from the destructor during the pool drop visits the other element"), IteratedIndices[0], 1);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_ElementHiddenDuringItsDestructor
		, "System.Mass.Sparse.Storage.ElementHiddenDuringItsDestructor");

// the tests below observe a fatal failure through the recovery MASS_SCOPED_ENSURE_TEST enables, which exists outside Shipping and Test builds only
#if DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	/**
	 * Adding or removing elements in a storage from the destructor of an element that storage is destroying is fatal outside Shipping builds where DO_CHECK is enabled.
	 * Inside a test scope the failure is a logged error and an early return, so the test observes both the report and the call being refused,
	 * on every storage path that runs element destructors but the batch removal,
	 * which DestructorReentryIsRefusedInBatchRemoval covers where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_DestructorReentryIsRefused : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
			FMassElementBitSet HookTypeBits;
			HookTypeBits.Add(HookType);

			ON_SCOPE_EXIT
			{
				FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
			};
			// five destructor runs, each making one removal and one add
			MASS_SCOPED_ENSURE_TEST(TEXT("called from the destructor of a sparse element this storage is destroying"), 10);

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
				AITEST_TRUE(TEXT("Removing the element whose destructor calls back into the storage succeeds")
					, Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
				AITEST_EQUAL(TEXT("The destructor ran during the single removal"), NumHookRuns, 1);
				AITEST_EQUAL(TEXT("The removal made from the destructor during the single removal is refused"), NumRefusedRemovals, 1);
				AITEST_EQUAL(TEXT("The add made from the destructor during the single removal is refused"), NumRefusedAdds, 1);

				ArmHook(Storage);
				Storage.RemoveEntity(MakeIndexHandle(0), HookTypeBits);
				AITEST_EQUAL(TEXT("The destructor ran during the entity removal"), NumHookRuns, 2);
				AITEST_EQUAL(TEXT("The removal made from the destructor during the entity removal is refused"), NumRefusedRemovals, 2);
				AITEST_EQUAL(TEXT("The add made from the destructor during the entity removal is refused"), NumRefusedAdds, 2);

				ArmHook(Storage);
				Storage.DropTypePools(HookTypeBits);
				AITEST_EQUAL(TEXT("The destructor ran during the pool drop"), NumHookRuns, 3);
				AITEST_EQUAL(TEXT("The removal made from the destructor during the pool drop is refused"), NumRefusedRemovals, 3);
				AITEST_EQUAL(TEXT("The add made from the destructor during the pool drop is refused"), NumRefusedAdds, 3);

				AITEST_TRUE(TEXT("The element the destructor tried to remove is still stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(1), IntType).IsValid());
				AITEST_FALSE(TEXT("The element the destructor tried to add is not stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(3), IntType).IsValid());
				AITEST_EQUAL(TEXT("The refused calls left the element count alone"), static_cast<int32>(Storage.GetNumElementsOfType(IntType)), 2);

				// the removal's result is not asserted from here on: it also fails once the deinitialization has destroyed the element's pool
				ArmHook(Storage);
				Storage.Deinitialize();
				AITEST_EQUAL(TEXT("The destructor ran during the deinitialization"), NumHookRuns, 4);
				AITEST_EQUAL(TEXT("The add made from the destructor during the deinitialization is refused"), NumRefusedAdds, 4);

				(void)Storage.AddElementToEntity(MakeIndexHandle(1), IntType);
				ArmHook(Storage);
			}
			AITEST_EQUAL(TEXT("The destructor ran while the storage was destroyed"), NumHookRuns, 5);
			AITEST_EQUAL(TEXT("The add made from the destructor while the storage was destroyed is refused"), NumRefusedAdds, 5);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_DestructorReentryIsRefused, "System.Mass.Sparse.Storage.DestructorReentryIsRefused");

#if WITH_MASSENTITY_DEBUG
	/**
	 * The batch removal's counterpart of DestructorReentryIsRefused.
	 * MassCore does not export the storage's batch removal, so the removal goes through the entity manager and the storage is the manager's.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_DestructorReentryIsRefusedInBatchRemoval : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

			// the first entity hosts the hook element, the second the element its destructor tries to remove, the third the one it tries to add
			TArray<FMassEntityHandle> Entities;
			EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);
			const TConstArrayView<FMassEntityHandle> HookEntities = MakeArrayView(Entities).Left(1);
			EntityManager->BatchAddElementToEntities(HookEntities, HookType);
			EntityManager->BatchAddElementToEntities(MakeArrayView(Entities).Mid(1, 1), IntType);
			FSparseElementsStorage& Storage = EntityManager->DebugGetSparseElementsStorage();

			ON_SCOPE_EXIT
			{
				FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
			};
			bool bHookRan = false;
			bool bRemovalRefused = false;
			bool bAddRefused = false;
			FTestFragment_SparseDestructorHook::OnDestroyed = [&Storage, &Entities, &bHookRan, &bRemovalRefused, &bAddRefused, IntType]()
			{
				bHookRan = true;
				bRemovalRefused = Storage.RemoveElementFromEntity(Entities[1], IntType) == false;
				bAddRefused = Storage.AddElementToEntity(Entities[2], IntType).IsValid() == false;
			};

			{
				// the removal and the add made from the destructor
				MASS_SCOPED_ENSURE_TEST(TEXT("called from the destructor of a sparse element this storage is destroying"), 2);
				EntityManager->BatchRemoveElementFromEntities(HookEntities, HookType);
			}

			AITEST_TRUE(TEXT("The destructor ran during the batch removal"), bHookRan);
			AITEST_TRUE(TEXT("The removal made from the destructor during the batch removal is refused"), bRemovalRefused);
			AITEST_TRUE(TEXT("The add made from the destructor during the batch removal is refused"), bAddRefused);
			AITEST_TRUE(TEXT("The element the destructor tried to remove is still stored"), Storage.GetElementDataForEntity(Entities[1], IntType).IsValid());
			AITEST_FALSE(TEXT("The element the destructor tried to add is not stored"), Storage.GetElementDataForEntity(Entities[2], IntType).IsValid());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_DestructorReentryIsRefusedInBatchRemoval
		, "System.Mass.Sparse.Storage.DestructorReentryIsRefusedInBatchRemoval");

	/**
	 * The batch add's counterpart of DestructorReentryRefusedByEveryMutator.
	 * MassCore does not export the storage's batch add, so the destructor makes the add through the entity manager and the storage is the manager's.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_DestructorReentryIsRefusedInBatchAdd : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

			// the entities are in different archetypes, since the batch add made from the destructor
			// takes write access to its entity's archetype while the removal holds it on the hook entity's
			const FMassEntityHandle HookEntity = EntityManager->CreateEntity(IntsArchetype);
			const FMassEntityHandle TargetEntity = EntityManager->CreateEntity(FloatsArchetype);
			EntityManager->AddElementToEntity(HookEntity, HookType);
			FMassEntityManager& Manager = *EntityManager;
			FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();

			ON_SCOPE_EXIT
			{
				FTestFragment_SparseDestructorHook::OnDestroyed = nullptr;
			};
			bool bHookRan = false;
			FTestFragment_SparseDestructorHook::OnDestroyed = [&Manager, &bHookRan, TargetEntity, IntType]()
			{
				bHookRan = true;
				Manager.BatchAddElementToEntities(MakeArrayView(&TargetEntity, 1), IntType);
			};

			{
				// the batch add made from the destructor
				MASS_SCOPED_ENSURE_TEST(TEXT("called from the destructor of a sparse element this storage is destroying"), 1);
				Manager.RemoveElementFromEntity(HookEntity, HookType);
			}
			const bool bElementStored = Storage.GetElementDataForEntity(TargetEntity, IntType).IsValid();
			// the manager recorded the element on the entity before its storage refused the add
			Manager.RemoveElementFromEntity(TargetEntity, IntType);

			AITEST_TRUE(TEXT("The destructor ran during the removal"), bHookRan);
			AITEST_FALSE(TEXT("The element the destructor tried to batch-add is not stored"), bElementStored);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_DestructorReentryIsRefusedInBatchAdd
		, "System.Mass.Sparse.Storage.DestructorReentryIsRefusedInBatchAdd");
#endif // WITH_MASSENTITY_DEBUG

	/**
	 * The storage methods that add or remove elements, configure a type or drop pools report and refuse a call made from the destructor
	 * of an element the storage is destroying.
	 * BatchAddElementToEntities and BatchRemoveElementFromEntities are left out: MassCore does not export them.
	 * DestructorReentryIsRefusedInBatchAdd and DestructorReentryIsRefusedInBatchRemoval cover them where WITH_MASSENTITY_DEBUG is enabled.
	 * Each call targets its own entity index or type, so that one going through shows up in what the storage holds afterwards.
	 */
	struct FSparseElements_Storage_DestructorReentryRefusedByEveryMutator : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* HookType = FTestFragment_SparseDestructorHook::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
			const UScriptStruct* FloatType = FTestFragment_SparseFloat::StaticStruct();
			FMassElementBitSet IntTypeBits;
			IntTypeBits.Add(IntType);

			// the indices of the elements the destructor tries to remove, one per removing method, and to add, one per adding method
			constexpr int32 StoredIndices[] = { 1, 4 };
			constexpr int32 RefusedIndices[] = { 10, 13, 14, 15 };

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

			bool bHookRan = false;
			FTestFragment_SparseDestructorHook::OnDestroyed = [&Storage, &bHookRan, &IntTypeBits, IntType, FloatType]()
			{
				bHookRan = true;

				Storage.RemoveElementFromEntity(MakeIndexHandle(1), IntType);
				Storage.RemoveEntity(MakeIndexHandle(4), IntTypeBits);

				(void)Storage.AddElementToEntity(MakeIndexHandle(10), IntType);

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

			{
				// one per call the destructor makes
				MASS_SCOPED_ENSURE_TEST(TEXT("called from the destructor of a sparse element this storage is destroying"), 9);

				AITEST_TRUE(TEXT("Removing the element whose destructor calls back into the storage succeeds")
					, Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
			}
			AITEST_TRUE(TEXT("The destructor ran during the removal"), bHookRan);

			const FSparseElementsStorage& ConstStorage = Storage;
			for (const int32 Index : StoredIndices)
			{
				AITEST_TRUE(TEXT("An element the destructor tried to remove, or to destroy along with its pool, is still stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
			}
			for (const int32 Index : RefusedIndices)
			{
				AITEST_FALSE(TEXT("An element the destructor tried to add is not stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
			}
			AITEST_EQUAL(TEXT("The refused calls left the element count alone")
				, static_cast<int32>(Storage.GetNumElementsOfType(IntType)), static_cast<int32>(UE_ARRAY_COUNT(StoredIndices)));

#if WITH_MASSENTITY_DEBUG
			// index 40 is in the first chunk at the default chunk size and in the second at the size the destructor tried to configure
			(void)Storage.AddElementToEntity(MakeIndexHandle(40), FloatType);
			AITEST_EQUAL(TEXT("The configuration made from the destructor was refused, so the type's pool has the default chunk size")
				, Storage.DebugGetPoolLayout(FloatType).NumChunks, 1);
#endif // WITH_MASSENTITY_DEBUG

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_DestructorReentryRefusedByEveryMutator
		, "System.Mass.Sparse.Storage.DestructorReentryRefusedByEveryMutator");
#endif // DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST

	/**
	 * Adding at a high entity index grows the chunk array over the whole range, leaving every slot below the target chunk free.
	 */
	struct FSparseElements_Storage_GapChunksAreQueryable : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
				AITEST_EQUAL(TEXT("The chunk array spans the target chunk's index"), Layout.NumChunks, 4);
				AITEST_EQUAL(TEXT("Only the target chunk is in the pool"), Layout.NumAllocatedChunks, 1);
			}
#endif // WITH_MASSENTITY_DEBUG

			const FSparseElementsStorage& ConstStorage = Storage;
			for (int32 Index = 0; Index < OccupiedIndex; ++Index)
			{
				AITEST_FALSE(TEXT("Querying a gap chunk's entity index yields an invalid view")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
				AITEST_FALSE(TEXT("Querying a gap chunk's entity index yields an invalid mutable view")
					, Storage.GetMutableElementDataForEntity(MakeIndexHandle(Index), ElementType).IsValid());
			}
			AITEST_TRUE(TEXT("The occupied index is still readable")
				, ConstStorage.GetElementDataForEntity(MakeIndexHandle(OccupiedIndex), ElementType).IsValid());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_GapChunksAreQueryable, "System.Mass.Sparse.Storage.GapChunksAreQueryable");

	/**
	 * Emptying the whole pool releases every chunk and parks the last released allocation,
	 * and refilling adopts that allocation and stores correct values.
	 */
	struct FSparseElements_Storage_EmptyPoolRefills : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const FScopedSpareChunkLimit SpareChunkLimit(1);
			AITEST_TRUE(TEXT("The spare chunk limit takes the forced value"), SpareChunkLimit.IsInEffect(1));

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
				AITEST_EQUAL(TEXT("Every element of the cycle is present")
					, static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), NumElements);
#if WITH_MASSENTITY_DEBUG
				{
					const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
					AITEST_EQUAL(TEXT("The cycle's elements share one allocated chunk"), Layout.NumAllocatedChunks, 1);
					AITEST_EQUAL(TEXT("A refill adopts the parked allocation rather than leaving it idle"), Layout.NumSpareChunks, 0);
				}
#endif // WITH_MASSENTITY_DEBUG

				for (int32 Index = 0; Index < NumElements; ++Index)
				{
					const FConstStructView View = ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), ElementType);
					AITEST_TRUE(TEXT("Element of the cycle is readable"), View.IsValid());
					AITEST_EQUAL(TEXT("Element of the cycle holds the value it was given")
						, View.Get<const FTestFragment_SparseInt>().Value, Cycle * NumElements + Index);
				}

				for (int32 Index = 0; Index < NumElements; ++Index)
				{
					AITEST_TRUE(TEXT("Removing an added element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
				}
				AITEST_EQUAL(TEXT("The pool is empty at the end of the cycle")
					, static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), 0);
				AITEST_FALSE(TEXT("Iterating an emptied pool yields nothing"), bool(Storage.CreateElementIterator(ElementType)));
#if WITH_MASSENTITY_DEBUG
				{
					const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
					AITEST_EQUAL(TEXT("An emptied pool hosts no chunk"), Layout.NumAllocatedChunks, 0);
					AITEST_EQUAL(TEXT("An emptied pool parks the released allocation"), Layout.NumSpareChunks, 1);
				}
#endif // WITH_MASSENTITY_DEBUG
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_EmptyPoolRefills, "System.Mass.Sparse.Storage.EmptyPoolRefills");

#if WITH_MASSENTITY_DEBUG
	/**
	 * Emptying one chunk and then filling a different one has to move the one released allocation between chunk indices,
	 * so churn across chunks never allocates a chunk while a released allocation sits idle.
	 */
	struct FSparseElements_Storage_CrossChunkChurnReusesSpare : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const FScopedSpareChunkLimit SpareChunkLimit(1);
			AITEST_TRUE(TEXT("The spare chunk limit takes the forced value"), SpareChunkLimit.IsInEffect(1));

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

				AITEST_TRUE(TEXT("Removing the chunk's only element succeeds")
					, Storage.RemoveElementFromEntity(MakeIndexHandle(FromIndex), ElementType));
				FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("The emptied chunk's allocation is parked"), Layout.NumSpareChunks, 1);
				AITEST_EQUAL(TEXT("Only the anchor's chunk keeps an allocation"), Layout.NumAllocatedChunks, 1);
				AITEST_EQUAL(TEXT("The chunk array keeps its slots whichever chunk empties"), Layout.NumChunks, 3);

				Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ToIndex)).Value = ToIndex + Toggle;
				Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("Filling a different chunk leaves no allocation parked"), Layout.NumSpareChunks, 0);
				AITEST_EQUAL(TEXT("The anchor's chunk and the filled chunk hold an allocation"), Layout.NumAllocatedChunks, 2);

				const FConstStructView View = Storage.GetElementDataForEntity(MakeIndexHandle(ToIndex), ElementType);
				AITEST_TRUE(TEXT("The added element is readable"), View.IsValid());
				AITEST_EQUAL(TEXT("The added element holds the value it was given")
					, View.Get<const FTestFragment_SparseInt>().Value, ToIndex + Toggle);
			}

			// the highest chunk is the one whose slot a shrinking array would give up
			AITEST_TRUE(TEXT("Removing the anchor, the highest chunk's only element, succeeds")
				, Storage.RemoveElementFromEntity(MakeIndexHandle(AnchorIndex), ElementType));
			const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
			AITEST_EQUAL(TEXT("The chunk array keeps the highest chunk's slot once that chunk is released"), Layout.NumChunks, 3);
			AITEST_EQUAL(TEXT("Only the mover's chunk keeps an allocation once the highest chunk is released"), Layout.NumAllocatedChunks, 1);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_CrossChunkChurnReusesSpare, "System.Mass.Sparse.Storage.CrossChunkChurnReusesSpare");
#endif // WITH_MASSENTITY_DEBUG

#if WITH_MASSENTITY_DEBUG
	/** mass.sparse.MaxSpareChunksPerPool bounds how many emptied chunks a pool parks, and zero parks none. */
	struct FSparseElements_Storage_SpareChunkLimit : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			constexpr int32 ElementsPerChunk = 32;
			constexpr int32 NumEmptiedChunks = 4;
			const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

			for (const int32 Limit : { 0, 3, NumEmptiedChunks + 2 })
			{
				const FScopedSpareChunkLimit SpareChunkLimit(Limit);
				AITEST_TRUE(TEXT("The spare chunk limit takes the forced value"), SpareChunkLimit.IsInEffect(Limit));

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
					AITEST_TRUE(TEXT("Removing the chunk's only element succeeds")
						, Storage.RemoveElementFromEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk), ElementType));
				}

				const int32 ExpectedSpareChunks = FMath::Min(Limit, NumEmptiedChunks);
				FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("Emptied chunks are parked up to the limit"), Layout.NumSpareChunks, ExpectedSpareChunks);
				AITEST_EQUAL(TEXT("Only the populated chunk keeps an allocation"), Layout.NumAllocatedChunks, 1);

				for (int32 ChunkIndex = 0; ChunkIndex < NumEmptiedChunks; ++ChunkIndex)
				{
					Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ChunkIndex * ElementsPerChunk)).Value = ChunkIndex + 1000;
				}
				Layout = Storage.DebugGetPoolLayout(ElementType);
				AITEST_EQUAL(TEXT("Refilling consumes every parked chunk"), Layout.NumSpareChunks, 0);
				AITEST_EQUAL(TEXT("Every chunk holds an allocation again"), Layout.NumAllocatedChunks, NumEmptiedChunks + 1);
				for (int32 ChunkIndex = 0; ChunkIndex < NumEmptiedChunks; ++ChunkIndex)
				{
					const FConstStructView View = Storage.GetElementDataForEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk), ElementType);
					AITEST_TRUE(TEXT("The refilled element is readable"), View.IsValid());
					AITEST_EQUAL(TEXT("The refilled element holds the value it was given")
						, View.Get<const FTestFragment_SparseInt>().Value, ChunkIndex + 1000);
				}
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_SpareChunkLimit, "System.Mass.Sparse.Storage.SpareChunkLimit");
#endif // WITH_MASSENTITY_DEBUG

	/** The instance batch adds store nothing for a payload that is not a sparse fragment type. */
	struct FSparseElements_Storage_BatchAddRejectsNonSparsePayload : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* NonSparseType = FTestFragment_Int::StaticStruct();
			const FMassEntityHandle EntityHandles[] = { MakeIndexHandle(0), MakeIndexHandle(1) };
			TArray<FTestFragment_Int> Payload;
			Payload.AddDefaulted(UE_ARRAY_COUNT(EntityHandles));
			const FTestFragment_Int Instance;

			FSparseElementsStorage Storage;
			{
				MASS_SCOPED_ENSURE_TEST(TEXT("is not a sparse fragment type"), 3);

				const FStructArrayView PayloadView(Payload);
				Storage.BatchAddElementInstancesToEntities(EntityHandles, PayloadView);
				Storage.BatchAddElementInstancesToEntities(EntityHandles, FStructArrayView(Payload));
				Storage.BatchAddElementInstancesToEntities(EntityHandles, FConstStructView::Make(Instance));
			}

			AITEST_EQUAL(TEXT("Nothing got stored for the non-sparse type"), static_cast<int32>(Storage.GetNumElementsOfType(NonSparseType)), 0);
			AITEST_FALSE(TEXT("No element is reported for the first entity")
				, Storage.GetElementDataForEntity(EntityHandles[0], NonSparseType).IsValid());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BatchAddRejectsNonSparsePayload, "System.Mass.Sparse.Storage.BatchAddRejectsNonSparsePayload");

	/**
	 * An iterator whose element was removed hands out an invalid view.
	 * Covers an element removed from a chunk that stays in the pool, and a chunk released from the pool.
	 */
	struct FSparseElements_Storage_IteratorInvalidAfterRemoval : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
			AITEST_TRUE(TEXT("The iterator starts on an element"), bool(LowIt));
			AITEST_EQUAL(TEXT("The iterator starts on the lowest element's entity index"), LowIt.GetEntityIndex(), LowIndex);

			AITEST_TRUE(TEXT("Removing the lower element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(LowIndex), ElementType));
			AITEST_TRUE(TEXT("A chunk that keeps another element keeps the iterator valid"), bool(LowIt));
			{
				MASS_SCOPED_ENSURE_TEST(TEXT("no element at the iterator's position"), 1);
				AITEST_FALSE(TEXT("The view of a removed element is invalid"), LowIt.GetElementView().IsValid());
			}
			FSparseElementIterator NextIt = LowIt;
			++NextIt;
			AITEST_TRUE(TEXT("An iterator incremented past its removed element finds an element"), bool(NextIt));
			AITEST_EQUAL(TEXT("The incremented iterator is on the neighbor's entity index"), NextIt.GetEntityIndex(), NeighborIndex);

			FSparseElementIterator HighIt = Storage.CreateElementIterator(ElementType);
			++HighIt;
			AITEST_TRUE(TEXT("A new iterator advanced past the neighbor finds the highest element"), bool(HighIt));
			AITEST_EQUAL(TEXT("The advanced iterator is on the highest element's entity index"), HighIt.GetEntityIndex(), HighIndex);

			AITEST_TRUE(TEXT("Removing the highest element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(HighIndex), ElementType));
			AITEST_FALSE(TEXT("The iterator is invalid once its chunk is released"), bool(HighIt));
			{
				MASS_SCOPED_ENSURE_TEST(TEXT("the iterator's chunk is not in the pool"), 1);
				AITEST_FALSE(TEXT("The view through an iterator whose chunk was released is invalid"), HighIt.GetElementView().IsValid());
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_IteratorInvalidAfterRemoval, "System.Mass.Sparse.Storage.IteratorInvalidAfterRemoval");

	/**
	 * An iterator created before ConfigureType rebuilt its emptied pool with another chunk size is rejected, however it is used next.
	 * Covers IsValid and GetElementView as the first calls after the rebuild, in a pool rebuilt smaller and one rebuilt larger,
	 * and an increment first, which exhausts the iterator instead of scanning chunks of the other size.
	 */
	struct FSparseElements_Storage_IteratorViewAfterPoolRebuilt : FSparseStorageTestBase
	{
		struct FCase
		{
			uint32 OldElementsPerChunk;
			uint32 NewElementsPerChunk;
			int32 IteratorIndex;
		};

		/** Runs one rebuild scenario and reports one ensure, which the caller's scope counts. */
		bool RunCase(const FCase& Case, const bool bIncrementFirst)
		{
			const FString Label = FString::Printf(TEXT("Chunk size %u -> %u, iterator at %d, %s")
				, Case.OldElementsPerChunk, Case.NewElementsPerChunk, Case.IteratorIndex
				, bIncrementFirst ? TEXT("incremented first") : TEXT("used first"));
			const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

			FSparseElementsStorage Storage;
			FSparseElementsStorage::FTypeConfig OldConfig(ElementType);
			OldConfig.SetElementsPerChunk(Case.OldElementsPerChunk);
			Storage.ConfigureType(ElementType, OldConfig);
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(Case.IteratorIndex)).Value = Case.IteratorIndex;

			FSparseElementIterator It = Storage.CreateElementIterator(ElementType);
			AITEST_EQUAL(Label + TEXT(": the iterator starts on the element"), It.GetEntityIndex(), Case.IteratorIndex);
			AITEST_TRUE(Label + TEXT(": removing the pool's only element succeeds")
				, Storage.RemoveElementFromEntity(MakeIndexHandle(Case.IteratorIndex), ElementType));

			FSparseElementsStorage::FTypeConfig NewConfig(ElementType);
			NewConfig.SetElementsPerChunk(Case.NewElementsPerChunk);
			Storage.ConfigureType(ElementType, NewConfig);
			// 5 is in chunk 0 at either chunk size, 40 is in chunk 0 of 128 and in chunk 1 of 32
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(5)).Value = 5;
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(40)).Value = 40;

			if (bIncrementFirst)
			{
				++It;
			}
			AITEST_FALSE(Label + TEXT(": the iterator of the pool before it was rebuilt is invalid"), bool(It));
			AITEST_FALSE(Label + TEXT(": the view through it is invalid"), It.GetElementView().IsValid());
			return true;
		}

		virtual bool InstantTest() override
		{
			const FCase ViewFirstCases[] = { { 128, 32, 5 }, { 32, 128, 5 } };
			{
				MASS_SCOPED_ENSURE_TEST(TEXT("no element at the iterator's position"), static_cast<int32>(UE_ARRAY_COUNT(ViewFirstCases)));
				for (const FCase& Case : ViewFirstCases)
				{
					AITEST_TRUE(TEXT("A rebuilt pool's iterator used first is rejected"), RunCase(Case, /*bIncrementFirst=*/false));
				}
			}
			{
				// the iterator's position is inside the old chunk size and past the new one
				MASS_SCOPED_ENSURE_TEST(TEXT("the iterator has no element position"), 1);
				AITEST_TRUE(TEXT("A rebuilt pool's iterator incremented first is exhausted"), RunCase({ 128, 32, 100 }, /*bIncrementFirst=*/true));
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_IteratorViewAfterPoolRebuilt, "System.Mass.Sparse.Storage.IteratorViewAfterPoolRebuilt");

	/**
	 * An iterator can be incremented after the chunk it stands on was released.
	 * Covers removing every element from under the iterator, an exhausted iterator after the pool grew, and a chunk released and created again.
	 */
	struct FSparseElements_Storage_IteratorSteppedPastReleasedChunk : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
				AITEST_TRUE(TEXT("The iterator visits no more elements than were added"), NumVisited < static_cast<int32>(UE_ARRAY_COUNT(Indices)));
				AITEST_EQUAL(TEXT("Elements are visited in entity index order"), It.GetEntityIndex(), Indices[NumVisited]);
				++NumVisited;
				AITEST_TRUE(TEXT("Removing the element under the iterator succeeds")
					, Storage.RemoveElementFromEntity(MakeIndexHandle(It.GetEntityIndex()), ElementType));
			}
			AITEST_EQUAL(TEXT("Every element was visited although each visit released the iterator's chunk")
				, NumVisited, static_cast<int32>(UE_ARRAY_COUNT(Indices)));
			AITEST_EQUAL(TEXT("Every visited element was removed"), static_cast<int32>(Storage.GetNumElementsOfType(ElementType)), 0);

			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(80 * ElementsPerChunk + 3));
			++It;
			AITEST_FALSE(TEXT("An exhausted iterator stays exhausted after the pool grew"), bool(It));

			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3));
			const FSparseElementIterator StaleIt = Storage.CreateElementIterator(ElementType);
			AITEST_TRUE(TEXT("A new iterator starts on an element"), bool(StaleIt));
			AITEST_EQUAL(TEXT("A new iterator starts on the lowest element"), StaleIt.GetEntityIndex(), 3);
			AITEST_TRUE(TEXT("Removing the chunk's only element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(3), ElementType));
			AITEST_FALSE(TEXT("The iterator is invalid once its chunk is released"), bool(StaleIt));
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(5));
			AITEST_TRUE(TEXT("The iterator is valid again once its chunk is created again"), bool(StaleIt));
			{
				MASS_SCOPED_ENSURE_TEST(TEXT("no element at the iterator's position"), 1);
				AITEST_FALSE(TEXT("The view of an element that is not in the chunk created again is invalid"), StaleIt.GetElementView().IsValid());
			}

			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3)).Value = 3;
			const FStructView ReAddedView = StaleIt.GetElementView();
			AITEST_TRUE(TEXT("The view is valid once the element is added again to the chunk created again"), ReAddedView.IsValid());
			AITEST_EQUAL(TEXT("The view reads the element added again"), ReAddedView.Get<FTestFragment_SparseInt>().Value, 3);

			FSparseElementIterator NextIt = StaleIt;
			++NextIt;
			AITEST_TRUE(TEXT("An iterator incremented in a chunk created again finds the chunk's next element"), bool(NextIt));
			AITEST_EQUAL(TEXT("The incremented iterator is on the next element's entity index"), NextIt.GetEntityIndex(), 5);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_IteratorSteppedPastReleasedChunk
		, "System.Mass.Sparse.Storage.IteratorSteppedPastReleasedChunk");

	/**
	 * The iterator finds every element of chunks whose occupation mask spans several words.
	 * Covers elements on both sides of each word boundary and of the chunk boundary, and elements removed ahead of the iterator.
	 */
	struct FSparseElements_Storage_IteratorScansMultiWordChunks : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
				AITEST_TRUE(TEXT("The iterator visits no more elements than were added"), NumVisited < static_cast<int32>(UE_ARRAY_COUNT(Indices)));
				AITEST_EQUAL(TEXT("Elements are visited in entity index order"), It.GetEntityIndex(), Indices[NumVisited]);
				++NumVisited;
			}
			AITEST_EQUAL(TEXT("Every element was visited"), NumVisited, static_cast<int32>(UE_ARRAY_COUNT(Indices)));

			FSparseElementIterator It = Storage.CreateElementIterator(ElementType);
			AITEST_TRUE(TEXT("Removing the last element of the first word succeeds")
				, Storage.RemoveElementFromEntity(MakeIndexHandle(31), ElementType));
			AITEST_TRUE(TEXT("Removing the first element of the second word succeeds")
				, Storage.RemoveElementFromEntity(MakeIndexHandle(32), ElementType));
			++It;
			AITEST_TRUE(TEXT("The iterator finds an element past the removed ones"), bool(It));
			AITEST_EQUAL(TEXT("The iterator skips the removed elements"), It.GetEntityIndex(), 63);

			// 10 is behind the iterator's position, 100 in the iterator's chunk, the last one in a chunk the pool does not hold yet
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(10));
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(100));
			Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(3 * ElementsPerChunk + 5));
			const int32 Remaining[] = { 64, 100, 127, 128, 255, 3 * ElementsPerChunk + 5 };
			int32 NumRemainingVisited = 0;
			for (++It; It; ++It)
			{
				AITEST_TRUE(TEXT("The iterator visits no more elements than lie past its position")
					, NumRemainingVisited < static_cast<int32>(UE_ARRAY_COUNT(Remaining)));
				AITEST_EQUAL(TEXT("Elements past the iterator's position are visited in entity index order, the ones added during iteration included")
					, It.GetEntityIndex(), Remaining[NumRemainingVisited]);
				++NumRemainingVisited;
			}
			AITEST_EQUAL(TEXT("Every element past the iterator's position was visited")
				, NumRemainingVisited, static_cast<int32>(UE_ARRAY_COUNT(Remaining)));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_IteratorScansMultiWordChunks, "System.Mass.Sparse.Storage.IteratorScansMultiWordChunks");

#if WITH_MASSENTITY_DEBUG
	/**
	 * Chunk memory has to honour the element type's alignment, not FMemory::Malloc's default.
	 * The alignment check on the returned memory is best-effort: allocators often align a block past what was asked.
	 * The assertion that decides is on the alignment the chunk records when it allocates, which exists only with WITH_MASSENTITY_DEBUG.
	 */
	struct FSparseElements_Storage_ChunkAlignment : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			constexpr int32 ElementsPerChunk = 32;
			constexpr int32 NumChunks = 8;
			const UScriptStruct* ElementType = FTestFragment_SparseOverAligned::StaticStruct();
			const int32 ElementAlignment = ElementType->GetMinAlignment();
			AITEST_TRUE(TEXT("The test type's alignment exceeds what a default-aligned allocation guarantees"), ElementAlignment >= 32);
			AITEST_EQUAL(TEXT("The test type's size keeps the chunk size off a power of two")
				, ElementType->GetStructureSize() * ElementsPerChunk, 3072);

			FSparseElementsStorage Storage;
			FSparseElementsStorage::FTypeConfig Config(ElementType);
			AITEST_EQUAL(TEXT("Requested chunk size is used verbatim")
				, static_cast<int32>(Config.SetElementsPerChunk(ElementsPerChunk)), ElementsPerChunk);
			Storage.ConfigureType(ElementType, Config);

			// one allocation per chunk, so several allocations get sampled
			// element 0 sits on a chunk's base pointer, element 1 one stride along, so both catch a misaligned base
			for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
			{
				for (int32 ElementIndex = 0; ElementIndex < 2; ++ElementIndex)
				{
					const FStructView View = Storage.AddElementToEntity(MakeIndexHandle(ChunkIndex * ElementsPerChunk + ElementIndex), ElementType);
					AITEST_TRUE(TEXT("View of added over-aligned element is valid"), View.IsValid());
					AITEST_TRUE(TEXT("Over-aligned element's memory honours the type's alignment"), IsAligned(View.GetMemory(), ElementAlignment));
				}
			}
			const FSparseElementsStorage::FDebugPoolLayout Layout = Storage.DebugGetPoolLayout(ElementType);
			AITEST_EQUAL(TEXT("Every sampled chunk got its own allocation"), Layout.NumAllocatedChunks, NumChunks);
			AITEST_EQUAL(TEXT("Every chunk allocation requested the element type's alignment"), Layout.ChunkMallocAlignment, ElementAlignment);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_ChunkAlignment, "System.Mass.Sparse.Storage.ChunkAlignment");
#endif // WITH_MASSENTITY_DEBUG

} // namespace UE::Mass::Test::SparseStorage

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
