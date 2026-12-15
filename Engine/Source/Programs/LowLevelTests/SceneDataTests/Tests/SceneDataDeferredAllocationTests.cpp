// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestHarness.h"
#include "SceneDataTestFixture.h"

// Pins down when deferred-mode Allocate and Free take effect, as documented on EAllocationMode::Deferred.

TEST_CASE("SceneData::Deferred::AllocateTakesEffectAtTheCommit", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	CHECK_FALSE(Manager.HasDeferredAllocations());

	const FTestId Id = Manager.Allocate(0);
	REQUIRE(Id.IsValid());
	CHECK(Manager.IsLiveIndex(Id));
	CHECK_FALSE(Manager.IsValidIndex(Id));
	CHECK(Manager.Num() == 0);
	CHECK(Manager.HasDeferredAllocations());

	BeginUpdate(Manager);
	CHECK(Manager.IsValidIndex(Id));
	CHECK(Manager.IsLiveIndex(Id));
	CHECK(Manager.Num() == 1);
	CHECK(Manager.DirtyState.IsAdded(Id));
	CHECK_FALSE(Manager.HasDeferredAllocations());
	{
		int32 NumAdded = 0;
		for (const FTestId AddedId : Manager.GetIdView(Manager.MakeFilter().IncludeAdded()))
		{
			CHECK(AddedId == Id);
			++NumAdded;
		}
		CHECK(NumAdded == 1);
	}
	Manager.EndUpdate();

	CHECK(Manager.IsValidIndex(Id));
	CHECK_FALSE(Manager.DirtyState.IsAdded(Id));
}

TEST_CASE("SceneData::Deferred::FreeIsDeletedThenReturned", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	const FTestId Id = Manager.Allocate(0);
	RunUpdate(Manager);

	Manager.Free(Id);
	CHECK_FALSE(Manager.IsLiveIndex(Id));
	CHECK(Manager.IsValidIndex(Id));
	CHECK(Manager.Num() == 1);
	CHECK(Manager.HasDeferredAllocations());

	Manager.BeginPreUpdate();
	CHECK(Manager.DirtyState.IsDeleted(Id));
	CHECK(Manager.IsValidIndex(Id));
	{
		int32 NumDeleted = 0;
		for (const FTestId DeletedId : Manager.GetIdView(Manager.MakeFilter().OnlyDeleted()))
		{
			CHECK(DeletedId == Id);
			++NumDeleted;
		}
		CHECK(NumDeleted == 1);
	}
	Manager.EndPreUpdate();
	Manager.UnlockAllocations();
	Manager.LockAllocations();
	CHECK_FALSE(Manager.IsValidIndex(Id));
	CHECK_FALSE(Manager.IsLiveIndex(Id));
	CHECK(Manager.Num() == 0);
	CHECK_FALSE(Manager.HasDeferredAllocations());
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Deferred::FreeAfterBeginPreUpdateWaitsForTheNextUpdate", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	const FTestId Id = Manager.Allocate(0);
	RunUpdate(Manager);

	Manager.BeginPreUpdate();
	Manager.Free(Id);
	CHECK_FALSE(Manager.DirtyState.IsDeleted(Id));
	Manager.EndPreUpdate();
	Manager.UnlockAllocations();
	Manager.LockAllocations();
	CHECK(Manager.IsValidIndex(Id));
	CHECK_FALSE(Manager.IsLiveIndex(Id));
	CHECK(Manager.HasDeferredAllocations());
	Manager.EndUpdate();

	Manager.BeginPreUpdate();
	CHECK(Manager.DirtyState.IsDeleted(Id));
	Manager.EndPreUpdate();
	Manager.UnlockAllocations();
	Manager.LockAllocations();
	CHECK_FALSE(Manager.IsValidIndex(Id));
	CHECK_FALSE(Manager.HasDeferredAllocations());
	Manager.EndUpdate();
}

TEST_CASE("SceneData::Deferred::ReservationFreedBeforeTheCommitIsAHole", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	const FTestId HoleId = Manager.Allocate(0);
	const FTestId KeptId = Manager.Allocate(0);
	Manager.Free(HoleId);
	CHECK_FALSE(Manager.IsLiveIndex(HoleId));
	CHECK(Manager.IsLiveIndex(KeptId));
	CHECK(Manager.HasDeferredAllocations());

	// Reusing the hole before the commit would hand the new owner what the freed reservation left behind.
	const FTestId LaterId = Manager.Allocate(0);
	CHECK(LaterId != HoleId);
	CHECK(LaterId != KeptId);

	BeginUpdate(Manager);
	CHECK_FALSE(Manager.IsValidIndex(HoleId));
	CHECK_FALSE(Manager.IsLiveIndex(HoleId));
	CHECK_FALSE(Manager.DirtyState.IsAdded(HoleId));
	CHECK_FALSE(Manager.DirtyState.IsDeleted(HoleId));
	CHECK(Manager.IsValidIndex(KeptId));
	CHECK(Manager.IsValidIndex(LaterId));
	CHECK(Manager.DirtyState.IsAdded(KeptId));
	CHECK(Manager.DirtyState.IsAdded(LaterId));
	CHECK(Manager.Num() == 2);
	CHECK_FALSE(Manager.HasDeferredAllocations());
	Manager.EndUpdate();

	// Released by the commit: the lowest free index of the chunk is taken first.
	const FTestId ReusedId = Manager.Allocate(0);
	CHECK(ReusedId == HoleId);
	RunUpdate(Manager);
	CHECK(Manager.IsValidIndex(ReusedId));
	CHECK(Manager.Num() == 3);
}

TEST_CASE("SceneData::Deferred::HoleKeepsOnlyItsOwnIndexOutOfReuse", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	constexpr int32 ChunkSize = FIdAllocator::ChunkSize;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	const FTestId HoleId = Manager.Allocate(0);
	const FTestId KeptId = Manager.Allocate(0);
	REQUIRE(HoleId.GetIndex() / ChunkSize == KeptId.GetIndex() / ChunkSize);
	Manager.Free(HoleId);

	const FTestId LaterId = Manager.Allocate(0);
	CHECK(LaterId != HoleId);
	CHECK(LaterId != KeptId);
	CHECK(LaterId.GetIndex() / ChunkSize == HoleId.GetIndex() / ChunkSize);

	// The same in a chunk that holds committed ids.
	RunUpdate(Manager);
	const FTestId CommittedHoleId = Manager.Allocate(0);
	Manager.Free(CommittedHoleId);
	const FTestId AfterHoleId = Manager.Allocate(0);
	CHECK(AfterHoleId != CommittedHoleId);
	CHECK(AfterHoleId.GetIndex() / ChunkSize == HoleId.GetIndex() / ChunkSize);

	RunUpdate(Manager);
	CHECK_FALSE(Manager.IsValidIndex(CommittedHoleId));
	CHECK(Manager.IsValidIndex(KeptId));
	CHECK(Manager.IsValidIndex(LaterId));
	CHECK(Manager.IsValidIndex(AfterHoleId));
	CHECK(Manager.Num() == 3);
}

TEST_CASE("SceneData::Deferred::FreedIndexIsReusedOnlyAfterItIsReturned", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	const FTestId FreedId = Manager.Allocate(0);
	const FTestId KeptId = Manager.Allocate(0);
	RunUpdate(Manager);

	Manager.Free(FreedId);
	const FTestId BeforeReturnId = Manager.Allocate(0);
	CHECK(BeforeReturnId != FreedId);
	CHECK(BeforeReturnId != KeptId);

	RunUpdate(Manager);
	CHECK_FALSE(Manager.IsValidIndex(FreedId));
	CHECK(Manager.IsValidIndex(BeforeReturnId));

	const FTestId AfterReturnId = Manager.Allocate(0);
	CHECK(AfterReturnId == FreedId);
	CHECK(Manager.IsLiveIndex(AfterReturnId));
	CHECK_FALSE(Manager.IsValidIndex(AfterReturnId));
	RunUpdate(Manager);
	CHECK(Manager.IsValidIndex(AfterReturnId));
}

TEST_CASE("SceneData::Deferred::IdsOfOneTypeShareChunks", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	constexpr int32 ChunkSize = FIdAllocator::ChunkSize;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	TArray<FTestId> Ids;
	for (int32 Count = 0; Count < ChunkSize + 1; ++Count)
	{
		Ids.Add(Manager.Allocate(0));
	}
	const int32 FirstChunk = Ids[0].GetIndex() / ChunkSize;
	for (int32 Index = 0; Index < ChunkSize; ++Index)
	{
		CHECK(Ids[Index].GetIndex() / ChunkSize == FirstChunk);
	}
	const int32 SecondChunk = Ids[ChunkSize].GetIndex() / ChunkSize;
	CHECK(SecondChunk != FirstChunk);

	const FTestId OtherTypeId = Manager.Allocate(1);
	const int32 OtherTypeChunk = OtherTypeId.GetIndex() / ChunkSize;
	CHECK(OtherTypeChunk != FirstChunk);
	CHECK(OtherTypeChunk != SecondChunk);

	RunUpdate(Manager);
	CHECK(Manager.Num() == ChunkSize + 2);
	for (const FTestId Id : Ids)
	{
		CHECK(Manager.IsValidIndex(Id));
	}
	CHECK(Manager.IsValidIndex(OtherTypeId));
}

TEST_CASE("SceneData::Deferred::EmptiedChunkIsReclaimed", "[SceneData][Deferred]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	constexpr int32 ChunkSize = FIdAllocator::ChunkSize;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	// A chunk emptied by returned frees goes back to the allocator, for any type.
	const FTestId FirstId = Manager.Allocate(0);
	RunUpdate(Manager);
	Manager.Free(FirstId);
	RunUpdate(Manager);
	CHECK(Manager.Num() == 0);
	const FTestId OtherTypeId = Manager.Allocate(1);
	CHECK(OtherTypeId.GetIndex() / ChunkSize == FirstId.GetIndex() / ChunkSize);

	// A chunk claimed by a reservation that only left a hole goes back at the commit.
	const FTestId HoleId = Manager.Allocate(2);
	CHECK(HoleId.GetIndex() / ChunkSize != OtherTypeId.GetIndex() / ChunkSize);
	Manager.Free(HoleId);
	RunUpdate(Manager);
	CHECK(Manager.Num() == 1);
	const FTestId ThirdTypeId = Manager.Allocate(3);
	CHECK(ThirdTypeId.GetIndex() / ChunkSize == HoleId.GetIndex() / ChunkSize);
	RunUpdate(Manager);
	CHECK(Manager.IsValidIndex(OtherTypeId));
	CHECK(Manager.IsValidIndex(ThirdTypeId));
}

TEST_CASE("SceneData::Windowed::AllocateAndFreeTakeEffectAtOnce", "[SceneData][Windowed]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain);
	CHECK(Manager.GetAllocationMode() == EAllocationMode::Windowed);

	Manager.BeginPreUpdate();
	Manager.EndPreUpdate();
	Manager.UnlockAllocations();
	const FTestId Id = Manager.Allocate(0);
	CHECK(Manager.IsValidIndex(Id));
	Manager.LockAllocations();
	CHECK(Manager.DirtyState.IsAdded(Id));
	Manager.EndUpdate();

	Manager.BeginPreUpdate();
	Manager.DirtyState.MarkDeleted(Id);
	Manager.EndPreUpdate();
	Manager.UnlockAllocations();
	Manager.Free(Id);
	CHECK_FALSE(Manager.IsValidIndex(Id));
	Manager.LockAllocations();
	Manager.EndUpdate();
	CHECK(Manager.Num() == 0);
}
