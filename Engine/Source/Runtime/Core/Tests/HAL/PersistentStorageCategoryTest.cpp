// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/Event.h"
#include "HAL/IPlatformFileManagedStorageWrapper.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "Templates/Function.h"
#include "Tests/TestHarnessAdapter.h"

#include <atomic>

#if WITH_TESTS

namespace UE::PersistentStorageCategoryTest
{
	using EFlags = EPersistentStorageManagerFileSizeFlags;

	constexpr int64 TestQuota = 100;

	const TCHAR* const CategoryDir = TEXT("/Root/Cache");
	const TCHAR* const FileA = TEXT("/Root/Cache/A.bin");
	const TCHAR* const FileB = TEXT("/Root/Cache/B.bin");

	/** Returns INDEX_NONE if the file is not tracked. */
	int64 GetTrackedSize(const FPersistentStorageCategory& Category, const TCHAR* Filename)
	{
		const FPersistentStorageCategory::CategoryStat Stat = Category.GetStat();
		if (const int64* Size = Stat.FileSizes.Find(Filename))
		{
			return *Size;
		}
		return INDEX_NONE;
	}

	/**
	 * Runs Work for every index in [0, Num) on dedicated threads, so it is concurrent even where ParallelFor would run serially.
	 * The threads block on an event until all of them exist rather than spinning: FPlatformProcess::Yield() is only a CPU hint,
	 * and on platforms that don't time-slice equal-priority threads (e.g. Switch) spinners can keep the creating thread off
	 * every core forever.
	 */
	void RunConcurrently(const int32 Num, TFunctionRef<void(int32)> Work)
	{
		if (!FPlatformProcess::SupportsMultithreading())
		{
			for (int32 Index = 0; Index < Num; ++Index)
			{
				Work(Index);
			}
			return;
		}

		constexpr int32 NumThreads = 4;
		FEventRef StartEvent(EEventMode::ManualReset);
		std::atomic<int32> NextIndex{ 0 };

		TArray<FThread> Threads;
		for (int32 ThreadIndex = 0; ThreadIndex < NumThreads; ++ThreadIndex)
		{
			Threads.Emplace(TEXT("PersistentStorageCategoryTest"), [&StartEvent, &NextIndex, Num, Work]()
			{
				StartEvent->Wait();

				for (int32 Index = NextIndex++; Index < Num; Index = NextIndex++)
				{
					Work(Index);
				}
			});
		}

		StartEvent->Trigger();
		for (FThread& Thread : Threads)
		{
			Thread.Join();
		}
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryAddRemoveTest, "System::Core::HAL::PersistentStorageCategory::AddRemove", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	SECTION("Adding files accumulates their sizes")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		CHECK(Category.GetUsedSize() == 0);
		CHECK(Category.GetAvailableSize() == TestQuota);
		CHECK_FALSE(Category.IsCategoryFull());

		CHECK(Category.AddOrUpdateFile(FileA, 30, EFlags::None) == EFlags::None);
		CHECK(Category.AddOrUpdateFile(FileB, 20, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 50);
		CHECK(Category.GetAvailableSize() == 50);
	}

	SECTION("Growing an existing file only adds the difference")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 30, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 20, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 45, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 65);
		CHECK(GetTrackedSize(Category, FileA) == 45);
	}

	SECTION("Shrinking an existing file releases the difference")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 30, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 20, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 10, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 30);
		CHECK(GetTrackedSize(Category, FileA) == 10);
	}

	SECTION("Removing a file releases its size")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 30, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 20, EFlags::None) == EFlags::None);

		CHECK(Category.RemoveFile(FileA));
		CHECK(Category.GetUsedSize() == 20);
		CHECK(GetTrackedSize(Category, FileA) == INDEX_NONE);
		CHECK_FALSE(Category.RemoveFile(FileA));
		CHECK(Category.GetUsedSize() == 20);
	}

	SECTION("Unflagged updates are not limited by the quota")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 30, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 20, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 200, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 220);
		CHECK(Category.IsCategoryFull());
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryQuotaTest, "System::Core::HAL::PersistentStorageCategory::RespectQuota", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	SECTION("Growth past the quota is refused and leaves tracking unchanged")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::RespectQuota) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileB, 41, EFlags::RespectQuota) == EFlags::RespectQuota);
		CHECK(Category.GetUsedSize() == 60);
		CHECK(GetTrackedSize(Category, FileB) == INDEX_NONE);

		CHECK(Category.AddOrUpdateFile(FileA, 101, EFlags::RespectQuota) == EFlags::RespectQuota);
		CHECK(GetTrackedSize(Category, FileA) == 60);
	}

	SECTION("Growth up to exactly the quota is allowed")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::RespectQuota) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileB, 40, EFlags::RespectQuota) == EFlags::None);
		CHECK(Category.GetUsedSize() == TestQuota);
		CHECK(Category.IsCategoryFull());
	}

	SECTION("Shrinking is always allowed, even over quota")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::RespectQuota) == EFlags::None);

		Category.SetCategoryQuota(50);
		CHECK(Category.AddOrUpdateFile(FileA, 55, EFlags::RespectQuota) == EFlags::None);
		CHECK(Category.GetUsedSize() == 55);
	}

	SECTION("A negative quota is unlimited")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::RespectQuota) == EFlags::None);

		Category.SetCategoryQuota(-1);
		CHECK_FALSE(Category.IsCategoryFull());
		CHECK(Category.AddOrUpdateFile(FileB, 10000, EFlags::RespectQuota) == EFlags::None);
		CHECK(Category.GetUsedSize() == 10060);
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryOnlyUpdateIfMoreTest, "System::Core::HAL::PersistentStorageCategory::OnlyUpdateIfMore", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	const EFlags ReserveFlags = EFlags::OnlyUpdateIfMore | EFlags::RespectQuota;

	SECTION("Growth is reserved against the quota")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileB, 30, ReserveFlags) == EFlags::None);
		CHECK(Category.GetUsedSize() == 90);
		CHECK(GetTrackedSize(Category, FileB) == 30);

		// The commit after the operation succeeds must not count the reservation twice
		CHECK(Category.AddOrUpdateFile(FileB, 30, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 90);
	}

	SECTION("Growth past the quota is refused")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileB, 41, ReserveFlags) == EFlags::RespectQuota);
		CHECK(Category.GetUsedSize() == 60);
		CHECK(GetTrackedSize(Category, FileB) == INDEX_NONE);
	}

	SECTION("A shrink is deferred until an unflagged update")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 10, ReserveFlags) == EFlags::OnlyUpdateIfMore);
		CHECK(Category.GetUsedSize() == 60);
		CHECK(GetTrackedSize(Category, FileA) == 60);

		CHECK(Category.AddOrUpdateFile(FileA, 10, EFlags::None) == EFlags::None);
		CHECK(Category.GetUsedSize() == 10);
		CHECK(GetTrackedSize(Category, FileA) == 10);
	}

	SECTION("A deferred shrink does not free space for other writes")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 0, ReserveFlags) == EFlags::OnlyUpdateIfMore);
		CHECK(Category.AddOrUpdateFile(FileB, 41, EFlags::RespectQuota) == EFlags::RespectQuota);
	}

	SECTION("An unchanged size changes nothing")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);

		CHECK(Category.AddOrUpdateFile(FileA, 60, ReserveFlags) == EFlags::OnlyUpdateIfMore);
		CHECK(Category.GetUsedSize() == 60);
		CHECK(GetTrackedSize(Category, FileA) == 60);
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryMoveFileTest, "System::Core::HAL::PersistentStorageCategory::MoveFile", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	SECTION("Moving to a new file transfers the size")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 40, EFlags::None) == EFlags::None);

		Category.MoveFile(FileA, FileB, 40);
		CHECK(Category.GetUsedSize() == 40);
		CHECK(GetTrackedSize(Category, FileA) == INDEX_NONE);
		CHECK(GetTrackedSize(Category, FileB) == 40);
	}

	SECTION("Moving over an existing file releases the overwritten size")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 40, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 25, EFlags::None) == EFlags::None);

		Category.MoveFile(FileA, FileB, 40);
		CHECK(Category.GetUsedSize() == 40);
		CHECK(GetTrackedSize(Category, FileA) == INDEX_NONE);
		CHECK(GetTrackedSize(Category, FileB) == 40);
	}

	SECTION("A move is not limited by the quota")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, TestQuota, EFlags::None) == EFlags::None);
		REQUIRE(Category.IsCategoryFull());

		Category.MoveFile(FileA, FileB, TestQuota);
		CHECK(Category.GetUsedSize() == TestQuota);
		CHECK(GetTrackedSize(Category, FileB) == TestQuota);
	}

	SECTION("An untracked source is counted at its measured size")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);

		// e.g. the async startup scan has not reached the source yet
		Category.MoveFile(FileA, FileB, 40);
		CHECK(Category.GetUsedSize() == 40);
		CHECK(GetTrackedSize(Category, FileB) == 40);
	}

	SECTION("A stale source size is corrected to the measured size")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 15, EFlags::None) == EFlags::None);

		Category.MoveFile(FileA, FileB, 40);
		CHECK(Category.GetUsedSize() == 40);
		CHECK(GetTrackedSize(Category, FileB) == 40);
	}

	SECTION("Moving a file onto itself changes nothing")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 40, EFlags::None) == EFlags::None);

		Category.MoveFile(FileA, FileA, 40);
		CHECK(Category.GetUsedSize() == 40);
		CHECK(GetTrackedSize(Category, FileA) == 40);
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryFullExcludingFileTest, "System::Core::HAL::PersistentStorageCategory::IsCategoryFullExcludingFile", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	SECTION("A full category is not full once the file's own size is excluded")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 60, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 40, EFlags::None) == EFlags::None);
		REQUIRE(Category.IsCategoryFull());

		CHECK_FALSE(Category.IsCategoryFullExcludingFile(FileA));
		CHECK_FALSE(Category.IsCategoryFullExcludingFile(FileB));
	}

	SECTION("A category filled by other files is still full")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, TestQuota, EFlags::None) == EFlags::None);

		CHECK(Category.IsCategoryFullExcludingFile(FileB));
	}

	SECTION("A category over quota without the file is still full")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 20, EFlags::None) == EFlags::None);
		REQUIRE(Category.AddOrUpdateFile(FileB, 120, EFlags::None) == EFlags::None);

		CHECK(Category.IsCategoryFullExcludingFile(FileA));
	}

	SECTION("An unlimited category is never full")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, -1, 0);
		REQUIRE(Category.AddOrUpdateFile(FileA, 10000, EFlags::None) == EFlags::None);

		CHECK_FALSE(Category.IsCategoryFullExcludingFile(FileB));
	}
}

TEST_CASE_NAMED(FPersistentStorageCategoryIsInCategoryTest, "System::Core::HAL::PersistentStorageCategory::IsInCategory", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir, TEXT("/Root/Other/") }, TestQuota, 0);

	CHECK(Category.IsInCategory(FileA));
	CHECK(Category.IsInCategory(TEXT("/Root/Cache/Sub/Dir/C.bin")));
	CHECK(Category.IsInCategory(TEXT("/root/cache/a.bin")));
	CHECK(Category.IsInCategory(TEXT("/Root/Other/D.bin")));

	CHECK_FALSE(Category.IsInCategory(TEXT("/Root/CacheOther/A.bin")));
	CHECK_FALSE(Category.IsInCategory(TEXT("/Root/A.bin")));
	CHECK_FALSE(Category.IsInCategory(TEXT("/Elsewhere/Cache/A.bin")));
}

TEST_CASE_NAMED(FPersistentStorageCategoryConcurrencyTest, "System::Core::HAL::PersistentStorageCategory::Concurrency", "[ApplicationContextMask][Core]")
{
	using namespace UE::PersistentStorageCategoryTest;

	constexpr int32 NumFiles = 256;
	constexpr int64 FileSize = 10;

	TArray<FString> Filenames;
	for (int32 Index = 0; Index < NumFiles; ++Index)
	{
		Filenames.Add(FString::Printf(TEXT("/Root/Cache/File%d.bin"), Index));
	}

	SECTION("Concurrent reservations never exceed the quota")
	{
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		std::atomic<int32> NumAccepted{ 0 };

		RunConcurrently(NumFiles, [&Category, &Filenames, &NumAccepted](int32 Index)
		{
			if (Category.AddOrUpdateFile(Filenames[Index], FileSize, EFlags::OnlyUpdateIfMore | EFlags::RespectQuota) == EFlags::None)
			{
				++NumAccepted;
			}
		});

		CHECK(NumAccepted.load() == TestQuota / FileSize);
		CHECK(Category.GetUsedSize() == TestQuota);
	}

	SECTION("Moves in a full category never free space for concurrent reservations")
	{
		constexpr int32 NumMoves = TestQuota / FileSize;
		FPersistentStorageCategory Category(TEXT("Test"), { CategoryDir }, TestQuota, 0);
		for (int32 Index = 0; Index < NumMoves; ++Index)
		{
			REQUIRE(Category.AddOrUpdateFile(Filenames[Index], FileSize, EFlags::None) == EFlags::None);
		}
		REQUIRE(Category.IsCategoryFull());

		std::atomic<int32> NumAccepted{ 0 };

		// Even indices move one of the existing files to an unused name, odd indices try to reserve one byte
		RunConcurrently(NumMoves * 2, [&Category, &Filenames, &NumAccepted](int32 Index)
		{
			if (Index % 2 == 0)
			{
				const int32 MoveIndex = Index / 2;
				Category.MoveFile(Filenames[MoveIndex], Filenames[NumMoves + MoveIndex], FileSize);
			}
			else if (Category.AddOrUpdateFile(Filenames[NumFiles - 1 - Index / 2], 1, EFlags::OnlyUpdateIfMore | EFlags::RespectQuota) == EFlags::None)
			{
				++NumAccepted;
			}
		});

		CHECK(NumAccepted.load() == 0);
		CHECK(Category.GetUsedSize() == TestQuota);
	}
}

#endif // WITH_TESTS
