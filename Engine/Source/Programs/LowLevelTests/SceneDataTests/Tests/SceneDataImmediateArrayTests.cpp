// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestHarness.h"
#include "SceneDataTestFixture.h"

// Pins down the element lifetime of EMapping::Immediate arrays, as documented on EMapping::Immediate.

TEST_CASE("SceneData::Immediate::ElementLivesFromFirstWriteToFree", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<FLifetimeCounter> Counters(Manager);
	const int32 NumAliveBefore = FLifetimeCounter::NumAlive;

	const FTestId Id = Manager.Allocate(0);
	CHECK_FALSE(Counters.Contains(Id));
	Counters.GetWriteReference(Id).Value = 7;
	CHECK(Counters.Contains(Id));
	CHECK(Counters[Id].Value == 7);
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore + 1);

	RunUpdate(Manager);
	CHECK(Counters.Contains(Id));
	CHECK(Counters[Id].Value == 7);

	Manager.Free(Id);
	CHECK_FALSE(Counters.Contains(Id));
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore + 1);

	RunUpdate(Manager);
	CHECK_FALSE(Counters.Contains(Id));
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore);

	// The returned index comes back without the old element.
	const FTestId ReusedId = Manager.Allocate(0);
	REQUIRE(ReusedId == Id);
	CHECK_FALSE(Counters.Contains(ReusedId));
	CHECK(Counters.GetWriteReference(ReusedId).Value == 0);
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore + 1);
}

TEST_CASE("SceneData::Immediate::HoleElementIsDestructedAtTheCommit", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<FLifetimeCounter> Counters(Manager);
	const int32 NumAliveBefore = FLifetimeCounter::NumAlive;

	const FTestId Id = Manager.Allocate(0);
	Counters.GetWriteReference(Id).Value = 1;
	Manager.Free(Id);
	CHECK_FALSE(Counters.Contains(Id));
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore + 1);

	RunUpdate(Manager);
	CHECK(FLifetimeCounter::NumAlive == NumAliveBefore);
	CHECK_FALSE(Manager.IsValidIndex(Id));
}

TEST_CASE("SceneData::Immediate::IterationSkipsFreedIds", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);

	const FTestId FirstId = Manager.Allocate(0);
	const FTestId SecondId = Manager.Allocate(0);
	const FTestId ThirdId = Manager.Allocate(0);
	Values.Set(FirstId, 1);
	Values.Set(SecondId, 2);
	Values.Set(ThirdId, 4);
	Manager.Free(SecondId);

	auto SumOfArray = [&Values]()
	{
		int32 Sum = 0;
		for (const int32 Value : Values)
		{
			Sum += Value;
		}
		return Sum;
	};
	auto SumOfReadView = [&Values]()
	{
		int32 Sum = 0;
		const auto View = Values.GetReadView();
		for (const int32 Value : View)
		{
			Sum += Value;
		}
		return Sum;
	};

	CHECK(SumOfArray() == 5);
	CHECK(SumOfReadView() == 5);

	RunUpdate(Manager);
	CHECK(SumOfArray() == 5);
	CHECK(SumOfReadView() == 5);

	Manager.Free(FirstId);
	CHECK(SumOfArray() == 4);
	CHECK(SumOfReadView() == 4);
	RunUpdate(Manager);
	CHECK(SumOfArray() == 4);
	CHECK(SumOfReadView() == 4);
}

TEST_CASE("SceneData::Immediate::ContainsOnlyLiveWrittenIds", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);

	CHECK_FALSE(Values.Contains(FTestId()));
	CHECK_FALSE(Values.Contains(FTestId(5)));

	const FTestId Id = Manager.Allocate(0);
	CHECK_FALSE(Values.Contains(Id));
	Values.Set(Id, 3);
	CHECK(Values.Contains(Id));
	CHECK_FALSE(Values.Contains(FTestId(Id.GetIndex() + 1)));
}

TEST_CASE("SceneData::Immediate::WritesBeforeTheCommitAreDirtyInTheUpdate", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	FTestManager::TDataArrayImmediate<int32> Untouched(Manager);

	// Written before the manager's first LockAllocations, at an id beyond the committed range, so marked by the commit.
	const FTestId Id = Manager.Allocate(0);
	Values.Set(Id, 3);

	BeginUpdate(Manager);
	int32 NumDirty = 0;
	for (const FTestId DirtyId : Manager.GetIdView(Manager.MakeFilter().Dirty(Values)))
	{
		CHECK(DirtyId == Id);
		++NumDirty;
	}
	CHECK(NumDirty == 1);
	CHECK_FALSE(Manager.GetIdView(Manager.MakeFilter().Dirty(Untouched)).AreAnyValid());
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Immediate::CommitClearsDirtyMarksOfReturnedIds", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);

	const FTestId ReturnedId = Manager.Allocate(0);
	Values.Set(ReturnedId, 1);
	BeginUpdate(Manager);
	Manager.EndUpdate();

	// A freed id keeps its element until the commit, so MarkAllDirty marks it; after LockAndAccumulate the mark is carried past the commit that returns the id.
	Manager.Free(ReturnedId);
	Values.LockDirty(EDirtyLockMode::LockAndAccumulate);
	Values.MarkAllDirty();
	BeginUpdate(Manager);
	REQUIRE(Manager.DirtyState.IsDeleted(ReturnedId));
	Manager.EndUpdate();

	BeginUpdate(Manager);
	CHECK_FALSE(Values.AreAnyDirty());
	Manager.EndUpdate();

	// A kept id keeps its mark.
	const FTestId KeptId = Manager.Allocate(0);
	Values.Set(KeptId, 3);
	BeginUpdate(Manager);
	CHECK(Values.AreAnyDirty());
	CHECK(Values.IsDirty(KeptId));
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Immediate::IdReservedAfterTheCommitIsDirtyAtItsCommit", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	FTestManager::TDataArrayImmediate<int32> Locked(Manager);

	BeginUpdate(Manager);
	// No consumer of this update can see the id, so a lock on the array does not apply to it.
	Locked.LockDirty(EDirtyLockMode::LockForUpdate);
	FTestId Id;
	auto Params = Manager.MakeParameters().Allocations(Manager);
	AddProcessingTask(Params, [&Manager, &Values, &Locked, &Id]()
	{
		Id = Manager.Allocate(0);
		Values.Set(Id, 1);
		Locked.Set(Id, 2);
	});
	Manager.EndUpdate();
	REQUIRE(Id.IsValid());

	BeginUpdate(Manager);
	REQUIRE(Manager.DirtyState.IsAdded(Id));
	int32 NumDirty = 0;
	for (const FTestId DirtyId : Manager.GetIdView(Manager.MakeFilter().Dirty(Values)))
	{
		CHECK(DirtyId == Id);
		++NumDirty;
	}
	CHECK(NumDirty == 1);
	CHECK(Locked.IsDirty(Id));
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Immediate::CommitMarksOfALockedArrayGoToTheNextUpdate", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	for (const EDirtyLockMode LockMode : { EDirtyLockMode::LockForUpdate, EDirtyLockMode::LockAndAccumulate })
	{
		FTestDomain Domain;
		FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
		FTestManager::TDataArrayImmediate<int32> Values(Manager);

		const FTestId Id = Manager.Allocate(0);
		Values.Set(Id, 1);
		Values.LockDirty(LockMode);

		BeginUpdate(Manager);
		REQUIRE(Manager.DirtyState.IsAdded(Id));
		CHECK_FALSE(Values.IsDirty(Id));
		Manager.EndUpdate();

		BeginUpdate(Manager);
		CHECK(Values.IsDirty(Id));
		Manager.EndUpdate();
	}
}

TEST_CASE("SceneData::Immediate::AnyAndAllYieldOnlyIdsWithAnElement", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	const FTestId WrittenId = Manager.Allocate(0);
	const FTestId UnwrittenId = Manager.Allocate(0);
	Values.Set(WrittenId, 1);

	BeginUpdate(Manager);
	REQUIRE(Manager.IsValidIndex(UnwrittenId));
	int32 NumInAny = 0;
	for (const FTestId Id : Manager.GetIdView(Manager.MakeFilter().Any(Values)))
	{
		CHECK(Id == WrittenId);
		++NumInAny;
	}
	CHECK(NumInAny == 1);
	int32 NumInAll = 0;
	for (const FTestId Id : Manager.GetIdView(Manager.MakeFilter().All(Values)))
	{
		CHECK(Id == WrittenId);
		++NumInAll;
	}
	CHECK(NumInAll == 1);
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Immediate::MarkAllDirtyMarksOnlyIdsWithAnElement", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	FTestManager::TDataArraySparse<int32> SparseValues(Manager);
	const FTestId WrittenId = Manager.Allocate(0);
	const FTestId UnwrittenId = Manager.Allocate(0);
	Values.Set(WrittenId, 1);
	RunUpdate(Manager);
	SparseValues.Set(WrittenId, 1);
	RunUpdate(Manager);

	BeginUpdate(Manager);
	REQUIRE_FALSE(Values.AreAnyDirty());
	REQUIRE_FALSE(SparseValues.AreAnyDirty());
	Values.MarkAllDirty();
	SparseValues.MarkAllDirty();
	CHECK(Values.IsDirty(WrittenId));
	CHECK_FALSE(Values.IsDirty(UnwrittenId));
	CHECK(SparseValues.IsDirty(WrittenId));
	CHECK_FALSE(SparseValues.IsDirty(UnwrittenId));
	int32 NumDirty = 0;
	for (const FTestId DirtyId : Manager.GetIdView(Manager.MakeFilter().Dirty(Values)))
	{
		CHECK(DirtyId == WrittenId);
		++NumDirty;
	}
	CHECK(NumDirty == 1);
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Immediate::IdViewsYieldFreedIdsUntilTheyAreReturned", "[SceneData][Immediate]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	const FTestId Id = Manager.Allocate(0);
	Values.Set(Id, 1);
	RunUpdate(Manager);

	BeginUpdate(Manager);
	Manager.Free(Id);
	int32 NumInView = 0;
	int32 NumContained = 0;
	for (const FTestId ViewId : Manager.GetIdView())
	{
		++NumInView;
		NumContained += Values.Contains(ViewId) ? 1 : 0;
	}
	CHECK(NumInView == 1);
	CHECK(NumContained == 0);
	Manager.EndUpdate();

	RunUpdate(Manager);
	CHECK_FALSE(Manager.GetIdView().AreAnyValid());
}
