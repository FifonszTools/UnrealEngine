// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "HAL/IConsoleManager.h"
#include "StructUtils/SharedStruct.h"
#include "UObject/Class.h"
#include "Mass/Commands.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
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

		/** The part of the storage's report of a call made during a ForEachElement visit that the tests expecting one match on. */
		static constexpr const TCHAR* VisitRefusalText = TEXT("called while a ForEachElement visit of this storage is in progress");

		/** The default chunk size and one other, which changes how an entity index is put together from a chunk index. */
		static constexpr int32 MultiWordChunkSizes[] = { 128, 32 };

		/** What a visit of the elements AddMultiWordChunkElements stored has to report, in the order it has to report it. */
		struct FMultiWordChunkElements
		{
			TArray<int32> ExpectedIndices;
			TArray<int32> ExpectedValues;
			/** The chunk size FTypeConfig::SetElementsPerChunk settled on for the requested one. */
			int32 ElementsPerChunkUsed = 0;
		};

		/**
		 * Configures Storage's pool of FTestFragment_SparseInt for ElementsPerChunk and fills it with elements on both sides of every 32-index
		 * boundary up to 128, one at 255 and one in chunk 40, so that the chunk indices between hold no chunk.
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

	/**
	 * The storage methods that add or remove elements, configure a type or drop pools report and refuse a call made from a ForEachElement callable,
	 * and accept an add and a removal once the visit has returned.
	 * The visit making those calls goes through the mutable typed overload; the const and the runtime-typed overload are each shown refusing one add.
	 * BatchAddElementToEntities and BatchRemoveElementFromEntities are left out: MassCore does not export them.
	 * BulkVisitMutationIsRefusedInBatchCalls covers their array view overloads where WITH_MASSENTITY_DEBUG is enabled.
	 * Each call targets its own entity index or type, so that one going through shows up in what the storage holds afterwards.
	 * Deinitialize is the exception: one going through destroys the pool being walked,
	 * so a regression of its refusal can crash before being reported.
	 * It is the last call the callable makes, so that the refusals before it are still observed.
	 */
	struct FSparseElements_Storage_BulkVisitMutationIsRefused : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();
			const UScriptStruct* FloatType = FTestFragment_SparseFloat::StaticStruct();
			FMassElementBitSet IntTypeBits;
			IntTypeBits.Add(IntType);

			// the indices of the elements the callable tries to remove, one per removing method, and to add, one per adding method
			constexpr int32 StoredIndices[] = { 1, 4 };
			// 20 and 21 are the adds tried from the const and from the runtime-typed visit
			constexpr int32 RefusedIndices[] = { 10, 13, 14, 15, 20, 21 };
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

			int32 NumCalls = 0;
			{
				// 9 from the calls this visit's callable makes, and one each from the const and the runtime-typed visit further down
				// the total is declared here since declaring the same text again replaces the earlier count
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 11);

				Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Storage, &NumCalls, &IntTypeBits, IntType, FloatType](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumCalls;
					if (NumCalls > 1)
					{
						return;
					}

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
				});
			}
			AITEST_EQUAL(TEXT("The walk went on to the second element after the refused calls"), NumCalls, NumVisitedElements);
			AITEST_EQUAL(TEXT("The refused deinitialization left the visited elements stored")
				, static_cast<int32>(Storage.GetNumElementsOfType(VisitedType)), NumVisitedElements);

			const FSparseElementsStorage& ConstStorage = Storage;

			// the const and the runtime-typed overload each construct their own FScopedElementVisit, so each is shown refusing one add of its own
			int32 NumConstVisitCalls = 0;
			{
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				ConstStorage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Storage, &NumConstVisitCalls, IntType](const FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumConstVisitCalls;
					if (NumConstVisitCalls == 1)
					{
						(void)Storage.AddElementToEntity(MakeIndexHandle(20), IntType);
					}
				});
			}
			AITEST_EQUAL(TEXT("The const visit called once per visited element"), NumConstVisitCalls, NumVisitedElements);

			int32 NumRuntimeTypedVisitCalls = 0;
			{
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				Storage.ForEachElement(VisitedType, [&Storage, &NumRuntimeTypedVisitCalls, IntType](FStructView, int32)
				{
					++NumRuntimeTypedVisitCalls;
					if (NumRuntimeTypedVisitCalls == 1)
					{
						(void)Storage.AddElementToEntity(MakeIndexHandle(21), IntType);
					}
				});
			}
			AITEST_EQUAL(TEXT("The runtime-typed visit called once per visited element"), NumRuntimeTypedVisitCalls, NumVisitedElements);

			for (const int32 Index : StoredIndices)
			{
				AITEST_TRUE(TEXT("An element the callable tried to remove, or to destroy along with its pool, is still stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
			}
			for (const int32 Index : RefusedIndices)
			{
				AITEST_FALSE(TEXT("An element the callable tried to add is not stored")
					, ConstStorage.GetElementDataForEntity(MakeIndexHandle(Index), IntType).IsValid());
			}
			AITEST_EQUAL(TEXT("The refused calls left the element count alone")
				, static_cast<int32>(Storage.GetNumElementsOfType(IntType)), static_cast<int32>(UE_ARRAY_COUNT(StoredIndices)));

#if WITH_MASSENTITY_DEBUG
			// index 40 is in the first chunk at the default chunk size and in the second at the size the callable tried to configure
			(void)Storage.AddElementToEntity(MakeIndexHandle(40), FloatType);
			AITEST_EQUAL(TEXT("The configuration made from the callable was refused, so the type's pool has the default chunk size")
				, Storage.DebugGetPoolLayout(FloatType).NumChunks, 1);
#endif // WITH_MASSENTITY_DEBUG

			bool bAddAcceptedAfterVisit = false;
			bool bRemovalAcceptedAfterVisit = false;
			{
				// a call still refused is then a logged error past the count expected above, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				bAddAcceptedAfterVisit = Storage.AddElementToEntity(MakeIndexHandle(RefusedIndices[0]), IntType).IsValid();
				bRemovalAcceptedAfterVisit = Storage.RemoveElementFromEntity(MakeIndexHandle(StoredIndices[0]), IntType);
			}
			AITEST_TRUE(TEXT("An add made once the visit has returned is accepted"), bAddAcceptedAfterVisit);
			AITEST_TRUE(TEXT("A removal made once the visit has returned is accepted"), bRemovalAcceptedAfterVisit);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitMutationIsRefused, "System.Mass.Sparse.Storage.BulkVisitMutationIsRefused");

#if WITH_MASSENTITY_DEBUG
	/**
	 * The batch counterpart of BulkVisitMutationIsRefused, for the array view overloads of the storage's batch add and batch removal.
	 * MassCore does not export them, so the callable makes the calls through the entity manager and the storage visited is the manager's.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitMutationIsRefusedInBatchCalls : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* VisitedType = FTestFragment_SparseIntNonZeroDefault::StaticStruct();
			const UScriptStruct* IntType = FTestFragment_SparseInt::StaticStruct();

			// the first entity hosts the visited element, the second the element the callable tries to remove, the third the one it tries to add
			TArray<FMassEntityHandle> Entities;
			EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);
			EntityManager->BatchAddElementToEntities(MakeArrayView(Entities).Left(1), VisitedType);
			EntityManager->BatchAddElementToEntities(MakeArrayView(Entities).Mid(1, 1), IntType);
			FMassEntityManager& Manager = *EntityManager;
			FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();

			int32 NumCalls = 0;
			{
				// the batch removal and the batch add made from the callable
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 2);
				Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Manager, &Entities, &NumCalls, IntType](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumCalls;
					Manager.BatchRemoveElementFromEntities(MakeArrayView(Entities).Mid(1, 1), IntType);
					Manager.BatchAddElementToEntities(MakeArrayView(Entities).Mid(2, 1), IntType);
				});
			}
			const bool bRemovedElementStored = Storage.GetElementDataForEntity(Entities[1], IntType).IsValid();
			const bool bAddedElementStored = Storage.GetElementDataForEntity(Entities[2], IntType).IsValid();
			// the manager took the element off the second entity and recorded it on the third before its storage refused the calls,
			// so the storage's element of the second entity and the manager's record on the third are dropped separately
			bool bLeftoverRemoved = false;
			{
				// a call still refused is then a logged error past the count expected above, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				bLeftoverRemoved = Storage.RemoveElementFromEntity(Entities[1], IntType);
				Manager.RemoveElementFromEntity(Entities[2], IntType);
			}

			AITEST_EQUAL(TEXT("The visit called once"), NumCalls, 1);
			AITEST_TRUE(TEXT("The element the callable tried to batch-remove is still stored"), bRemovedElementStored);
			AITEST_FALSE(TEXT("The element the callable tried to batch-add is not stored"), bAddedElementStored);
			AITEST_TRUE(TEXT("A removal made once the visit has returned is accepted"), bLeftoverRemoved);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitMutationIsRefusedInBatchCalls
		, "System.Mass.Sparse.Storage.BulkVisitMutationIsRefusedInBatchCalls");

	/**
	 * A visit made through the const or the runtime-typed FMassEntityManager::ForEachSparseElement refuses an add to the manager's storage.
	 * BulkVisitMutationIsRefusedInBatchCalls covers the mutable typed overload.
	 * The callable makes the add on the storage itself, so that a refused one leaves the manager with nothing to take back.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitMutationIsRefusedThroughEntityManager : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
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

			int32 NumConstVisitCalls = 0;
			int32 NumRuntimeTypedVisitCalls = 0;
			{
				// one add from each visit's callable
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 2);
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
			}
			const bool bConstVisitAddStored = Storage.GetElementDataForEntity(Entities[1], IntType).IsValid();
			const bool bRuntimeTypedVisitAddStored = Storage.GetElementDataForEntity(Entities[2], IntType).IsValid();
			// an add that went through left the storage an element the manager has no record of, dropped here before anything can return early
			{
				// a call still refused is then a logged error past the count expected above, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				Storage.RemoveElementFromEntity(Entities[1], IntType);
				Storage.RemoveElementFromEntity(Entities[2], IntType);
			}

			AITEST_EQUAL(TEXT("The const visit called once"), NumConstVisitCalls, 1);
			AITEST_FALSE(TEXT("The element the const visit's callable tried to add is not stored"), bConstVisitAddStored);
			AITEST_EQUAL(TEXT("The runtime-typed visit called once"), NumRuntimeTypedVisitCalls, 1);
			AITEST_FALSE(TEXT("The element the runtime-typed visit's callable tried to add is not stored"), bRuntimeTypedVisitAddStored);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitMutationIsRefusedThroughEntityManager
		, "System.Mass.Sparse.Storage.BulkVisitMutationIsRefusedThroughEntityManager");

	/**
	 * Destroying an entity from a FMassEntityManager::ForEachSparseElement callable is reported only if the entity holds a sparse fragment,
	 * which the storage then refuses to remove; the manager destroys the entity either way.
	 * The entities are created in one batch of one archetype, so that they share a chunk with the entities that hold sparse elements,
	 * which is what makes the destruction of each of them reach the storage.
	 * An entity that holds no sparse element and one that holds a sparse tag only are destroyed without a report:
	 * one made for either of them is an error the test does not expect.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitEntityDestruction : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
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
			AITEST_TRUE(TEXT("One chunk of the archetype takes every entity of the test")
				, Manager.DebugGetArchetypeEntitiesCountPerChunk(IntsArchetype) >= NumSlots);
			Manager.AddElementToEntity(Entities[VisitedSlot], VisitedType);
			Manager.AddElementToEntity(Entities[TagOnlySlot], FTestTag_SparseA::StaticStruct());
			Manager.AddElementToEntity(Entities[FragmentHolderSlot], IntType);
			FSparseElementsStorage& Storage = Manager.DebugGetSparseElementsStorage();

			int32 NumAcceptingVisitCalls = 0;
			{
				// a destruction refused here is a logged error the test does not expect, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Manager, &Entities, &NumAcceptingVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumAcceptingVisitCalls;
					Manager.DestroyEntity(Entities[PlainSlot]);
					Manager.DestroyEntity(Entities[TagOnlySlot]);
				});
			}
			AITEST_EQUAL(TEXT("The visit destroying entities that hold no sparse fragment called once"), NumAcceptingVisitCalls, 1);
			for (int32 Slot = PlainSlot; Slot < FragmentHolderSlot; ++Slot)
			{
				AITEST_FALSE(TEXT("An entity that holds no sparse fragment is destroyed from the callable"), Manager.IsEntityValid(Entities[Slot]));
			}
			AITEST_TRUE(TEXT("The sparse fragment of the entity not destroyed yet is still stored")
				, Storage.GetElementDataForEntity(Entities[FragmentHolderSlot], IntType).IsValid());

			int32 NumRefusingVisitCalls = 0;
			{
				// the storage's removal of the destroyed entity's sparse fragment
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 1);
				Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Manager, &Entities, &NumRefusingVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumRefusingVisitCalls;
					Manager.DestroyEntity(Entities[FragmentHolderSlot]);
				});
			}
			const bool bFragmentStillStored = Storage.GetElementDataForEntity(Entities[FragmentHolderSlot], IntType).IsValid();
			// the manager destroyed the entity all the same, so the fragment its storage refused to remove is dropped here
			bool bLeftoverRemoved = false;
			{
				// a call still refused is then a logged error past the count expected above, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				bLeftoverRemoved = Storage.RemoveElementFromEntity(Entities[FragmentHolderSlot], IntType);
			}

			AITEST_EQUAL(TEXT("The visit destroying the entity that holds a sparse fragment called once"), NumRefusingVisitCalls, 1);
			AITEST_FALSE(TEXT("The entity that holds a sparse fragment is destroyed from the callable all the same")
				, Manager.IsEntityValid(Entities[FragmentHolderSlot]));
			AITEST_TRUE(TEXT("The storage refused to remove the sparse fragment of the entity destroyed from the callable"), bFragmentStillStored);
			AITEST_TRUE(TEXT("A removal made once the visit has returned is accepted"), bLeftoverRemoved);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitEntityDestruction, "System.Mass.Sparse.Storage.BulkVisitEntityDestruction");

	/**
	 * BatchDestroyEntities called from a FMassEntityManager::ForEachSparseElement callable flushes the manager's deferred commands
	 * when a destroy observer runs, so a sparse fragment removal the callable deferred runs inside the visit,
	 * where the storage reports and refuses it.
	 * DestroyEntity runs the same observer and leaves the command deferred until the flush made once the visit has returned.
	 * Neither destroyed entity holds a sparse fragment, so the destructions themselves are not reported:
	 * a report made for the DestroyEntity visit is an error the test does not expect.
	 * Reaching the manager's storage takes DebugGetSparseElementsStorage, so the test exists only where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitBatchDestructionFlushesCommands : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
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
			UMassTestProcessorBase* DestroyObserver = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
			DestroyObserver->EntityQuery.AddRequirement<FTestFragment_Float>(EMassFragmentAccess::ReadOnly);
			DestroyObserver->ForEachEntityChunkExecutionFunction = [&NumObserverRuns](FMassExecutionContext&)
			{
				++NumObserverRuns;
			};
			Manager.GetObserverManager().AddObserverInstance(FTestFragment_Float::StaticStruct(), EMassObservedOperationFlags::Remove
				, DestroyObserver);

			auto DeferFragmentRemoval = [&Manager, FragmentHolder, IntType]()
			{
				Manager.Defer().PushCommand<FMassDeferredRemoveCommand>([FragmentHolder, IntType](FMassEntityManager& InManager)
				{
					InManager.RemoveElementFromEntity(FragmentHolder, IntType);
				});
			};

			bool bCommandLeftDeferred = false;
			{
				// a removal refused here is a logged error the test does not expect, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Manager, &Entities, &DeferFragmentRemoval](FTestFragment_SparseIntNonZeroDefault&)
				{
					DeferFragmentRemoval();
					Manager.DestroyEntity(Entities[SingleDestroySlot]);
				});
				bCommandLeftDeferred = Manager.Defer().HasPendingCommands();
				Manager.FlushCommands();
			}
			const int32 NumObserverRunsOfSingleDestroy = NumObserverRuns;

			AITEST_EQUAL(TEXT("The destroy observer ran for the entity destroyed through DestroyEntity"), NumObserverRunsOfSingleDestroy, 1);
			AITEST_TRUE(TEXT("DestroyEntity called from the callable leaves the deferred removal deferred"), bCommandLeftDeferred);
			AITEST_FALSE(TEXT("The deferred removal runs at the flush made once the visit has returned")
				, Storage.GetElementDataForEntity(FragmentHolder, IntType).IsValid());

			Manager.AddElementToEntity(FragmentHolder, IntType);
			bool bCommandFlushed = false;
			{
				// the deferred removal, flushed inside the visit
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 1);
				Manager.ForEachSparseElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Manager, &Entities, &DeferFragmentRemoval](FTestFragment_SparseIntNonZeroDefault&)
				{
					DeferFragmentRemoval();
					Manager.BatchDestroyEntities(MakeArrayView(Entities).Mid(BatchDestroySlot, 1));
				});
				bCommandFlushed = Manager.Defer().HasPendingCommands() == false;
			}
			const bool bFragmentStillStored = Storage.GetElementDataForEntity(FragmentHolder, IntType).IsValid();
			// the archetype cleared the entity's record of the fragment though the storage refused the removal,
			// so the storage's element is dropped here
			bool bLeftoverRemoved = false;
			{
				// a call still refused is then a logged error past the count expected above, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				bLeftoverRemoved = Storage.RemoveElementFromEntity(FragmentHolder, IntType);
			}

			AITEST_EQUAL(TEXT("The destroy observer ran for the entity destroyed through BatchDestroyEntities")
				, NumObserverRuns, NumObserverRunsOfSingleDestroy + 1);
			AITEST_TRUE(TEXT("BatchDestroyEntities called from the callable flushes the deferred removal"), bCommandFlushed);
			AITEST_TRUE(TEXT("The storage refused the removal flushed inside the visit"), bFragmentStillStored);
			AITEST_TRUE(TEXT("A removal made once the visit has returned is accepted"), bLeftoverRemoved);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitBatchDestructionFlushesCommands
		, "System.Mass.Sparse.Storage.BulkVisitBatchDestructionFlushesCommands");
#endif // WITH_MASSENTITY_DEBUG

	/**
	 * RemoveEntity called from a ForEachElement callable is reported only if the entity holds an element of a type the call names:
	 * a pool of that type that holds other entities' elements is not enough.
	 * A removal from an entity that holds no such element removes nothing either way, so the report is what tells the outcomes apart:
	 * one made for that entity is an error the test does not expect.
	 */
	struct FSparseElements_Storage_BulkVisitRemoveEntityOfNonHolder : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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

			int32 NumNonHolderVisitCalls = 0;
			{
				// a removal reported here is a logged error the test does not expect, rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Storage, &IntTypeBits, &NumNonHolderVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumNonHolderVisitCalls;
					Storage.RemoveEntity(MakeIndexHandle(NonHolderIndex), IntTypeBits);
				});
			}
			AITEST_EQUAL(TEXT("The visit removing the entity that holds no element called once"), NumNonHolderVisitCalls, 1);

			int32 NumHolderVisitCalls = 0;
			{
				// the removal of the entity that holds an element of the named type
				MASS_SCOPED_ENSURE_TEST(VisitRefusalText, 1);
				Storage.ForEachElement<FTestFragment_SparseIntNonZeroDefault>(
					[&Storage, &IntTypeBits, &NumHolderVisitCalls](FTestFragment_SparseIntNonZeroDefault&)
				{
					++NumHolderVisitCalls;
					Storage.RemoveEntity(MakeIndexHandle(HolderIndex), IntTypeBits);
				});
			}
			AITEST_EQUAL(TEXT("The visit removing the entity that holds an element called once"), NumHolderVisitCalls, 1);
			AITEST_TRUE(TEXT("The element of the entity RemoveEntity was refused for is still stored")
				, Storage.GetElementDataForEntity(MakeIndexHandle(HolderIndex), IntType).IsValid());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitRemoveEntityOfNonHolder
		, "System.Mass.Sparse.Storage.BulkVisitRemoveEntityOfNonHolder");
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

	/**
	 * ForEachElement visits every element once, in entity index order, and reports each one's entity index.
	 * Covers elements on both sides of each word boundary of the first chunk and of its end, a chunk far past chunk indices the pool does not hold,
	 * and a chunk size other than the default, which changes how an entity index is put together from a chunk index.
	 * The elements are added in descending order, so that the order of the visit is not the order of the adds.
	 */
	struct FSparseElements_Storage_BulkVisitScansMultiWordChunks : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			for (const int32 ElementsPerChunk : MultiWordChunkSizes)
			{
				FSparseElementsStorage Storage;
				const FMultiWordChunkElements Stored = AddMultiWordChunkElements(Storage, ElementsPerChunk);
				AITEST_EQUAL(TEXT("Requested chunk size is used verbatim"), Stored.ElementsPerChunkUsed, ElementsPerChunk);

				TArray<int32> VisitedIndices;
				TArray<int32> VisitedValues;
				Storage.ForEachElement<FTestFragment_SparseInt>(
					[&VisitedIndices, &VisitedValues](FTestFragment_SparseInt& Element, const int32 EntityIndex)
				{
					VisitedIndices.Add(EntityIndex);
					VisitedValues.Add(Element.Value);
				});
				AITEST_TRUE(TEXT("The visit reports exactly the entity indices that have an element, in ascending order")
					, VisitedIndices == Stored.ExpectedIndices);
				AITEST_TRUE(TEXT("The visit hands out each entity index's own element"), VisitedValues == Stored.ExpectedValues);

				TArray<int32> ValuesSeenWithoutIndex;
				Storage.ForEachElement<FTestFragment_SparseInt>([&ValuesSeenWithoutIndex](FTestFragment_SparseInt& Element)
				{
					ValuesSeenWithoutIndex.Add(Element.Value);
				});
				AITEST_TRUE(TEXT("A callable that takes no entity index is given the same elements in the same order")
					, ValuesSeenWithoutIndex == Stored.ExpectedValues);
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitScansMultiWordChunks, "System.Mass.Sparse.Storage.BulkVisitScansMultiWordChunks");

	/**
	 * ForEachElement does not call the callable for a type the storage has no pool for, for a pool that never held an element
	 * and for a pool whose elements were all removed.
	 */
	struct FSparseElements_Storage_BulkVisitOfEmptyOrMissingPool : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
			AITEST_EQUAL(TEXT("Visiting a type the storage has no pool for calls nothing"), NumCalls, 0);

			FSparseElementsStorage::FTypeConfig Config(IntType);
			Storage.ConfigureType(IntType, Config);
			Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
			ConstStorage.ForEachElement<FTestFragment_SparseInt>(CountInt);
			AITEST_EQUAL(TEXT("Visiting a pool that never held an element calls nothing"), NumCalls, 0);

			// in two chunks at the default chunk size
			constexpr int32 Indices[] = { 3, 40, 200 };
			for (const int32 Index : Indices)
			{
				(void)Storage.AddElementToEntity(MakeIndexHandle(Index), IntType);
			}
			Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
			AITEST_EQUAL(TEXT("The callable used is called once per element of a populated pool")
				, NumCalls, static_cast<int32>(UE_ARRAY_COUNT(Indices)));
			NumCalls = 0;
			for (const int32 Index : Indices)
			{
				AITEST_TRUE(TEXT("Removing an added element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(Index), IntType));
			}
			Storage.ForEachElement<FTestFragment_SparseInt>(CountInt);
			ConstStorage.ForEachElement<FTestFragment_SparseInt>(CountInt);
			AITEST_EQUAL(TEXT("Visiting a pool whose elements were all removed calls nothing"), NumCalls, 0);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitOfEmptyOrMissingPool, "System.Mass.Sparse.Storage.BulkVisitOfEmptyOrMissingPool");

	/**
	 * ForEachElement skips the entity indices of released chunks, and a chunk built on a parked allocation shows only the elements added since.
	 * With the limit forced to one spare chunk, one of the two emptied chunks is parked with the memory of 32 destroyed elements in it,
	 * which the test asserts where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitAfterChunkRelease : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const FScopedSpareChunkLimit SpareChunkLimit(1);
			AITEST_TRUE(TEXT("The spare chunk limit takes the forced value"), SpareChunkLimit.IsInEffect(1));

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
				AITEST_TRUE(TEXT("Removing an added element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(Index), ElementType));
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
			AITEST_TRUE(TEXT("With two chunks released the visit reports the entity indices of the surviving chunk only")
				, VisitedIndices == ExpectedIndices);
			AITEST_TRUE(TEXT("With two chunks released the visit hands out the surviving chunk's elements"), VisitedValues == ExpectedValues);
#if WITH_MASSENTITY_DEBUG
			AITEST_EQUAL(TEXT("One released allocation is parked for reuse"), Storage.DebugGetPoolLayout(ElementType).NumSpareChunks, 1);
#endif // WITH_MASSENTITY_DEBUG

			// one element in each chunk created again, so that every other slot of a reused allocation would show as a stale element
			constexpr int32 ReAddedIndices[] = { 1, ElementsPerChunk + 8 };
			for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(ReAddedIndices); ++Slot)
			{
				Storage.AddElementToEntity<FTestFragment_SparseInt>(MakeIndexHandle(ReAddedIndices[Slot])).Value
					= ReAddedIndices[Slot] + ReAddedValueOffset;
				ExpectedIndices.Insert(ReAddedIndices[Slot], Slot);
				ExpectedValues.Insert(ReAddedIndices[Slot] + ReAddedValueOffset, Slot);
			}
#if WITH_MASSENTITY_DEBUG
			AITEST_EQUAL(TEXT("A chunk created again took the parked allocation"), Storage.DebugGetPoolLayout(ElementType).NumSpareChunks, 0);
#endif // WITH_MASSENTITY_DEBUG

			VisitedIndices.Reset();
			VisitedValues.Reset();
			Storage.ForEachElement<FTestFragment_SparseInt>(Collect);
			AITEST_TRUE(TEXT("With the released chunks created again the visit reports the re-added entity indices and no other of those chunks")
				, VisitedIndices == ExpectedIndices);
			AITEST_TRUE(TEXT("With the released chunks created again the visit hands out the re-added values"), VisitedValues == ExpectedValues);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitAfterChunkRelease, "System.Mass.Sparse.Storage.BulkVisitAfterChunkRelease");

	/**
	 * The reference ForEachElement hands out is the stored element: a write through it is read back by the getters.
	 * The const overload hands out the same elements as const references.
	 */
	struct FSparseElements_Storage_BulkVisitWritesThrough : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
				AITEST_TRUE(TEXT("A visited element is still stored"), View.IsValid());
				AITEST_EQUAL(TEXT("The getter reads the value written through the visit's reference")
					, View.Get<const FTestFragment_SparseInt>().Value, Index + Increment);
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
			AITEST_EQUAL(TEXT("The const overload visits every element"), NumVisited, static_cast<int32>(UE_ARRAY_COUNT(Indices)));
			AITEST_EQUAL(TEXT("The const overload hands out the address the getter reports for the entity index"), NumAtStoredAddress, NumVisited);
			AITEST_EQUAL(TEXT("The const overload reads the values written through the mutable one"), NumWithWrittenValue, NumVisited);
			AITEST_EQUAL(TEXT("The const overload hands out const references"), NumConstReferences, NumVisited);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitWritesThrough, "System.Mass.Sparse.Storage.BulkVisitWritesThrough");

	/**
	 * Nested ForEachElement calls, of the visited type and of another, run to completion, and the storage accepts changes once the outer one returns.
	 * A visit made from an element's destructor, during a removal and while the type's pool is dropped, sees the type's other element only.
	 * Where the refusal is observable, an add made from that destructor after its visit is still refused as a call from a destructor.
	 */
	struct FSparseElements_Storage_BulkVisitNestedAndFromDestructor : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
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
			Storage.ForEachElement<FTestFragment_SparseInt>(
				[&Storage, &NumOuterCalls, &NumNestedIntCalls, &NumNestedFloatCalls](FTestFragment_SparseInt&)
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
			AITEST_EQUAL(TEXT("The outer visit calls once per element"), NumOuterCalls, NumInts);
			AITEST_EQUAL(TEXT("Every nested visit of the visited type calls once per element"), NumNestedIntCalls, NumInts * NumInts);
			AITEST_EQUAL(TEXT("Every nested visit of another type calls once per element of that type"), NumNestedFloatCalls, NumInts * NumFloats);
			bool bAddAcceptedAfterVisits = false;
			{
				// a call still refused is then a logged error and an invalid view rather than a fatal one
				const UE::Mass::Test::FInProgressTestScope RecoverableCheckScope;
				bAddAcceptedAfterVisits = Storage.AddElementToEntity(MakeIndexHandle(NumInts), IntType).IsValid();
			}
			AITEST_TRUE(TEXT("An add made once the nested visits have returned is accepted"), bAddAcceptedAfterVisits);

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
			AITEST_TRUE(TEXT("Removing the element succeeds"), Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType));
			AITEST_TRUE(TEXT("The destructor ran during the removal"), bHookRan);
			AITEST_TRUE(TEXT("A visit made from the destructor during the removal sees the other element only")
				, VisitedIndices == TArray<int32>({ 1 }));
			AITEST_EQUAL(TEXT("A visit of another type made from the destructor during the removal sees all its elements")
				, NumIntsVisited, NumInts + 1);

			// the pool's destructor destroys elements in entity index order, so the hook runs for index 0 while index 1 is still stored
			ArmHook();
			Storage.DropTypePools(HookTypeBits);
			AITEST_TRUE(TEXT("The destructor ran during the pool drop"), bHookRan);
			AITEST_TRUE(TEXT("A visit made from the destructor during the pool drop sees the other element only")
				, VisitedIndices == TArray<int32>({ 1 }));
			AITEST_EQUAL(TEXT("A visit of another type made from the destructor during the pool drop sees all its elements")
				, NumIntsVisited, NumInts + 1);

// the refused add is observed through the recovery MASS_SCOPED_ENSURE_TEST enables, which exists outside Shipping and Test builds only
#if DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
			constexpr int32 RefusedIndex = 20;
			bool bAddRefused = false;
			ArmHook();
			FTestFragment_SparseDestructorHook::OnDestroyed
				= [&Storage, &bAddRefused, InnerHook = FTestFragment_SparseDestructorHook::OnDestroyed, IntType]()
			{
				InnerHook();
				bAddRefused = Storage.AddElementToEntity(MakeIndexHandle(RefusedIndex), IntType).IsValid() == false;
			};
			bool bRemoved = false;
			{
				// the add made from the destructor
				MASS_SCOPED_ENSURE_TEST(TEXT("called from the destructor of a sparse element this storage is destroying"), 1);
				bRemoved = Storage.RemoveElementFromEntity(MakeIndexHandle(0), HookType);
			}
			AITEST_TRUE(TEXT("Removing the element whose destructor visits and then adds succeeds"), bRemoved);
			AITEST_TRUE(TEXT("The destructor's visit ran before its add"), VisitedIndices == TArray<int32>({ 1 }));
			AITEST_TRUE(TEXT("The add made from the destructor after its visit is refused"), bAddRefused);
			AITEST_FALSE(TEXT("The element the destructor tried to add is not stored")
				, Storage.GetMutableElementDataForEntity(MakeIndexHandle(RefusedIndex), IntType).IsValid());
#endif // DO_CHECK && !UE_BUILD_SHIPPING && !UE_BUILD_TEST

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitNestedAndFromDestructor
		, "System.Mass.Sparse.Storage.BulkVisitNestedAndFromDestructor");

	/**
	 * The runtime-typed ForEachElement visits the same elements in the same order as the typed one, each as a view of the element type.
	 * Visiting a type that has no element type index does not mint one.
	 */
	struct FSparseElements_Storage_BulkVisitRuntimeTyped : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
		{
			const UScriptStruct* ElementType = FTestFragment_SparseInt::StaticStruct();

			for (const int32 ElementsPerChunk : MultiWordChunkSizes)
			{
				FSparseElementsStorage Storage;
				const FMultiWordChunkElements Stored = AddMultiWordChunkElements(Storage, ElementsPerChunk);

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
				AITEST_EQUAL(TEXT("Every view the runtime-typed visit hands out is of the visited type"), NumViewsOfOtherType, 0);
				AITEST_TRUE(TEXT("The runtime-typed visit reports exactly the entity indices that have an element, in ascending order")
					, VisitedIndices == Stored.ExpectedIndices);
				AITEST_TRUE(TEXT("The runtime-typed visit hands out each entity index's own element"), VisitedValues == Stored.ExpectedValues);
			}

			FSparseElementsStorage Storage;
			UScriptStruct& NewType = CreateSparseFragmentType();
			const int32 RegisteredTypesCount = FMassElementBitSet::GetMaxNum();
			int32 NumCalls = 0;
			Storage.ForEachElement(&NewType, [&NumCalls](FStructView, int32)
			{
				++NumCalls;
			});
			AITEST_EQUAL(TEXT("Visiting a never-added type calls nothing"), NumCalls, 0);
			AITEST_EQUAL(TEXT("Visiting a never-added type does not mint an element type index for it")
				, FMassElementBitSet::GetMaxNum(), RegisteredTypesCount);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitRuntimeTyped, "System.Mass.Sparse.Storage.BulkVisitRuntimeTyped");

	/**
	 * FMassEntityManager::ForEachSparseElement visits the manager's sparse fragments, and the entity index it reports is the owning entity's.
	 * The runtime-typed overload visits nothing for a type that is not a sparse fragment.
	 * Observing that takes an element of such a type in the manager's storage,
	 * put there through DebugGetSparseElementsStorage where WITH_MASSENTITY_DEBUG is enabled.
	 */
	struct FSparseElements_Storage_BulkVisitThroughEntityManager : FSparseStorageTestBase
	{
		virtual bool InstantTest() override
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
			AITEST_EQUAL(TEXT("The typed visit calls once per sparse fragment"), NumCalls, static_cast<int32>(UE_ARRAY_COUNT(Values)));
			AITEST_TRUE(TEXT("The typed visit hands out each entity's own sparse fragment")
				, VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

			VisitedValues.Reset();
			NumCalls = 0;
			ConstManager.ForEachSparseElement<FTestFragment_SparseInt>(
				[&ConstManager, &VisitedValues, &NumCalls](const FTestFragment_SparseInt& Element, const int32 EntityIndex)
			{
				++NumCalls;
				VisitedValues.Add(ConstManager.CreateEntityIndexHandle(EntityIndex), Element.Value);
			});
			AITEST_EQUAL(TEXT("The const visit calls once per sparse fragment"), NumCalls, static_cast<int32>(UE_ARRAY_COUNT(Values)));
			AITEST_TRUE(TEXT("The const visit hands out each entity's own sparse fragment")
				, VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

			VisitedValues.Reset();
			NumCalls = 0;
			Manager.ForEachSparseElement(FTestFragment_SparseInt::StaticStruct()
				, [&Manager, &VisitedValues, &NumCalls](const FStructView Element, const int32 EntityIndex)
			{
				++NumCalls;
				VisitedValues.Add(Manager.CreateEntityIndexHandle(EntityIndex), Element.Get<FTestFragment_SparseInt>().Value);
			});
			AITEST_EQUAL(TEXT("The runtime-typed visit calls once per sparse fragment"), NumCalls, static_cast<int32>(UE_ARRAY_COUNT(Values)));
			AITEST_TRUE(TEXT("The runtime-typed visit hands out each entity's own sparse fragment")
				, VisitedValues.OrderIndependentCompareEqual(ExpectedValues));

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
			const bool bNonSparseElementRemoved = Storage.RemoveElementFromEntity(Entities[0], NonSparseType);
			AITEST_EQUAL(TEXT("The storage visits the element of the type that is not sparse"), NumStorageCalls, 1);
			AITEST_EQUAL(TEXT("The manager visits nothing for a type that is not a sparse fragment"), NumManagerCalls, 0);
			AITEST_TRUE(TEXT("The element of the type that is not sparse is removed again"), bNonSparseElementRemoved);
#endif // WITH_MASSENTITY_DEBUG

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSparseElements_Storage_BulkVisitThroughEntityManager, "System.Mass.Sparse.Storage.BulkVisitThroughEntityManager");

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
