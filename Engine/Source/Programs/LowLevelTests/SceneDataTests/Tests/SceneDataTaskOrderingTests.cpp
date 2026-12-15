// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestHarness.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "Misc/Timespan.h"
#include "SceneDataTestFixture.h"
#include "Tasks/Task.h"

#include <atomic>

// The first task of each test waits on a gate that opens only after the later tasks are launched, so a missing dependency lets a later task run first.
// Failed access validation is an ensure, which fails the test.
// Task bodies only record into atomics: Catch2 assertions are checked on the test thread.

TEST_CASE("SceneData::Tasks::ReadAllocationsOrdersAfterAllocations", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<int32> AllocatedIndex { INDEX_NONE };
	std::atomic<bool> bReaderSawLiveId { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto WriterParams = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(WriterParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager, &AllocatedIndex]()
			{
				AllocatedIndex = Manager.Allocate(0).GetIndex();
			});

		auto ReaderParams = Manager.MakeParameters().ReadAllocations(Manager);
		AddProcessingTask(ReaderParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.ReadAllocations") },
			[&Manager, &AllocatedIndex, &bReaderSawLiveId]()
			{
				const int32 Index = AllocatedIndex.load();
				bReaderSawLiveId = Index != INDEX_NONE && Manager.IsLiveIndex(FTestId(Index)) && !Manager.IsValidIndex(FTestId(Index));
			});

		Gate.Trigger();
	}
	CHECK(bReaderSawLiveId.load());

	RunUpdate(Manager);
	CHECK(Manager.IsValidIndex(FTestId(AllocatedIndex.load())));
}

TEST_CASE("SceneData::Tasks::AllocationsOrdersAfterReadAllocations", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<bool> bReaderSawLiveId { true };
	std::atomic<bool> bReaderDone { false };
	std::atomic<bool> bWriterSawReaderDone { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto ReaderParams = Manager.MakeParameters().ReadAllocations(Manager);
		AddProcessingTask(ReaderParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.ReadAllocations") },
			[&Manager, &bReaderSawLiveId, &bReaderDone]()
			{
				bReaderSawLiveId = Manager.IsLiveIndex(FTestId(0));
				bReaderDone = true;
			});

		auto WriterParams = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(WriterParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager, &bReaderDone, &bWriterSawReaderDone]()
			{
				bWriterSawReaderDone = bReaderDone.load();
				Manager.Allocate(0);
			});

		Gate.Trigger();
	}
	CHECK(bWriterSawReaderDone.load());
	CHECK_FALSE(bReaderSawLiveId.load());

	RunUpdate(Manager);
	CHECK(Manager.Num() == 1);
}

TEST_CASE("SceneData::Tasks::ImmediateArrayAccessOrdersAfterAllocations", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<int32> AllocatedIndex { INDEX_NONE };
	std::atomic<bool> bWrote { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto AllocateParams = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(AllocateParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager, &AllocatedIndex]()
			{
				AllocatedIndex = Manager.Allocate(0).GetIndex();
			});

		// Declaring the array alone covers its liveness checks: no ReadAllocations.
		auto WriteParams = Manager.MakeParameters().Write(Values);
		AddProcessingTask(WriteParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.WriteImmediate") },
			[&Values, &AllocatedIndex, &bWrote]()
			{
				const FTestId Id(AllocatedIndex.load());
				if (Id.IsValid() && !Values.Contains(Id))
				{
					Values.Set(Id, 9);
					bWrote = Values.Contains(Id);
				}
			});

		Gate.Trigger();
	}
	REQUIRE(bWrote.load());

	RunUpdate(Manager);
	const FTestId Id(AllocatedIndex.load());
	CHECK(Manager.IsValidIndex(Id));
	CHECK(Values[Id] == 9);
}

TEST_CASE("SceneData::Tasks::ArrayAccessCoversItsIdQueries", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayDirect<int32> Values(Manager);
	FTestManager::TDataArrayDirect<bool> Flags(Manager);

	const FTestId Id = Manager.Allocate(0);
	BeginUpdate(Manager);
	Values.Set(Id, 1);

	std::atomic<bool> bValid { false };
	std::atomic<bool> bDirty { false };
	std::atomic<bool> bContained { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		// Declaring the arrays alone covers the queries asked through them, as it covers their elements: no ReadAllocations.
		auto ReadParams = Manager.MakeParameters().Read(Values).Read(Flags);
		AddProcessingTask(ReadParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.QueryIds") },
			[&Values, &Flags, &bValid, &bDirty, &bContained, Id]()
			{
				bValid = Values.IsValidId(Id);
				bDirty = Values.IsDirty(Id);
				bContained = Flags.Contains(Id);
			});

		Manager.EndUpdate();
	}
	CHECK(bValid.load());
	CHECK(bDirty.load());
	CHECK(bContained.load());
}

TEST_CASE("SceneData::Tasks::RenderThreadAllocateWaitsForImmediateArrayReaders", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	const FTestId Id = Manager.Allocate(0);
	Values.Set(Id, 1);
	RunUpdate(Manager);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<bool> bReaderSawElement { false };
	std::atomic<bool> bReaderDone { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto ReadParams = Manager.MakeParameters().Read(Values);
		AddProcessingTask(ReadParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.ReadImmediate") },
			[&Values, &bReaderSawElement, &bReaderDone, Id]()
			{
				bReaderSawElement = Values.Contains(Id) && Values[Id] == 1;
				bReaderDone = true;
			});

		UE::Tasks::FTask OpenGate = TriggerGateLater(Gate);
		// Allocate writes the pending state, which the Immediate arrays read, so on the render thread it waits for their readers.
		const FTestId LaterId = Manager.Allocate(0);
		CHECK(bReaderDone.load());
		CHECK(Manager.IsLiveIndex(LaterId));
		OpenGate.Wait();
	}
	CHECK(bReaderSawElement.load());
}

TEST_CASE("SceneData::Tasks::RenderThreadAllocatorReadSyncsWithAllocations", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	bool bSawReservation = false;
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto Params = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(Params, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager]()
			{
				Manager.Allocate(0);
			});

		UE::Tasks::FTask OpenGate = TriggerGateLater(Gate);
		bSawReservation = Manager.HasDeferredAllocations();
		OpenGate.Wait();
	}
	CHECK(bSawReservation);
}

TEST_CASE("SceneData::Tasks::RenderThreadAllocatorReadWaitsForTheWriterBehindAReader", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	bool bSawReservation = false;
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto WriterParams = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(WriterParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager]()
			{
				Manager.Allocate(0);
			});

		// Ordered after the writer, and leaves the allocation resource in the Read state while the writer is held back.
		auto ReaderParams = Manager.MakeParameters().ReadAllocations(Manager);
		AddProcessingTask(ReaderParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.ReadAllocations") },
			[&Manager]()
			{
				(void)Manager.HasDeferredAllocations();
			});

		UE::Tasks::FTask OpenGate = TriggerGateLater(Gate);
		bSawReservation = Manager.HasDeferredAllocations();
		OpenGate.Wait();
	}
	CHECK(bSawReservation);
}

TEST_CASE("SceneData::Tasks::RenderThreadReadViewWaitsForTheWriterBehindAReader", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);
	const FTestId Id = Manager.Allocate(0);
	Values.Set(Id, 1);
	RunUpdate(Manager);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	int32 SumInView = 0;
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto WriteParams = Manager.MakeParameters().Write(Values);
		AddProcessingTask(WriteParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.WriteImmediate") },
			[&Values, Id]()
			{
				Values.Set(Id, 2);
			});

		auto ReadParams = Manager.MakeParameters().Read(Values);
		AddProcessingTask(ReadParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.ReadImmediate") },
			[&Values, Id]()
			{
				(void)Values.Contains(Id);
			});

		UE::Tasks::FTask OpenGate = TriggerGateLater(Gate);
		{
			const auto View = Values.GetReadView();
			for (const int32 Value : View)
			{
				SumInView += Value;
			}
		}
		OpenGate.Wait();
	}
	CHECK(SumInView == 2);
}

TEST_CASE("SceneData::Tasks::RenderThreadIsLiveIndexSyncsWithAllocations", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<int32> AllocatedIndex { INDEX_NONE };
	bool bLive = false;
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto Params = Manager.MakeParameters().Allocations(Manager);
		AddProcessingTask(Params, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Allocate") },
			[&Manager, &AllocatedIndex]()
			{
				AllocatedIndex = Manager.Allocate(0).GetIndex();
			});

		// The first reservation of an empty manager is id 0.
		UE::Tasks::FTask OpenGate = TriggerGateLater(Gate);
		bLive = Manager.IsLiveIndex(FTestId(0));
		OpenGate.Wait();
	}
	CHECK(bLive);
	CHECK(AllocatedIndex.load() == 0);
}

TEST_CASE("SceneData::Tasks::WriteAllAndReadAllCoverTheAllocatorState", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);
	FTestManager::TDataArrayImmediate<int32> Values(Manager);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<int32> AllocatedIndex { INDEX_NONE };
	std::atomic<bool> bReaderSawValue { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto WriteParams = Manager.MakeParameters().WriteAll(Manager);
		AddProcessingTask(WriteParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.WriteAll") },
			[&Manager, &Values, &AllocatedIndex]()
			{
				const FTestId Id = Manager.Allocate(0);
				Values.Set(Id, 2);
				AllocatedIndex = Id.GetIndex();
			});

		auto ReadParams = Manager.MakeParameters().ReadAll(Manager);
		AddProcessingTask(ReadParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.ReadAll") },
			[&Manager, &Values, &AllocatedIndex, &bReaderSawValue]()
			{
				const FTestId Id(AllocatedIndex.load());
				bReaderSawValue = Id.IsValid() && Manager.IsLiveIndex(Id) && !Manager.IsValidIndex(Id) && Values.Contains(Id) && Values[Id] == 2;
			});

		Gate.Trigger();
	}
	CHECK(bReaderSawValue.load());
}

TEST_CASE("SceneData::Tasks::WriterAfterInlineReadWaitsForPendingReaders", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!CanRunTasksAsync())
	{
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<bool> bReaderDone { false };
	std::atomic<bool> bWriterSawReaderDone { false };
	bool bWriterFinishedBeforeGate = false;
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		auto ReaderParams = Manager.MakeParameters().ReadAllocations(Manager);
		AddProcessingTask(ReaderParams, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.PendingReader") },
			[&Manager, &bReaderDone]()
			{
				(void)Manager.IsLiveIndex(FTestId(0));
				bReaderDone = true;
			});

		// An inline reader: only orders after writers, and must not forget the pending reader above.
		Wait(Manager.MakeParameters().ReadAllocations(Manager));

		auto WriterParams = Manager.MakeParameters().Allocations(Manager);
		UE::Tasks::FTask WriterTask = AddProcessingTask(WriterParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.Writer") },
			[&Manager, &bReaderDone, &bWriterSawReaderDone]()
			{
				bWriterSawReaderDone = bReaderDone.load();
				Manager.Allocate(0);
			});

		// Correctly ordered, the writer cannot finish while the gate holds the reader back, and the wait times out.
		bWriterFinishedBeforeGate = WriterTask.Wait(FTimespan::FromSeconds(5.0));
		Gate.Trigger();
	}
	CHECK_FALSE(bWriterFinishedBeforeGate);
	CHECK(bWriterSawReaderDone.load());
}

TEST_CASE("SceneData::Tasks::TasksRunInlineWithoutParallelRendererTasks", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	// The test program has no threaded renderer, so without the override tasks run on the launching thread before the launch returns.
	REQUIRE_FALSE(FDependencyManager::bForceParallelTasks);
	const uint32 LaunchingThreadId = FPlatformTLS::GetCurrentThreadId();
	bool bRan = false;
	bool bRanOnLaunchingThread = false;
	auto Params = Manager.MakeParameters().Allocations(Manager);
	AddProcessingTask(Params, [&Manager, &bRan, &bRanOnLaunchingThread, LaunchingThreadId]()
	{
		Manager.Allocate(0);
		bRan = true;
		bRanOnLaunchingThread = FPlatformTLS::GetCurrentThreadId() == LaunchingThreadId;
	});
	CHECK(bRan);
	CHECK(bRanOnLaunchingThread);
	CHECK(Manager.HasDeferredAllocations());
}

// Run the program with --extra-args -nothreading to cover the inline path; otherwise this checks that the override does launch async.
TEST_CASE("SceneData::Tasks::TasksRunInlineWithoutMultithreading", "[SceneData][Tasks]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FTestManager Manager(Domain.LifetimeDomain, EAllocationMode::Deferred);

	std::atomic<bool> bRan { false };
	{
		FSyncScope SyncScope(Domain.DependencyManager);
		auto Params = Manager.MakeParameters().ReadAllocations(Manager);
		if (FPlatformProcess::SupportsMultithreading())
		{
			UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
			AddProcessingTask(Params, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.Async") },
				[&bRan]()
				{
					bRan = true;
				});
			CHECK_FALSE(bRan.load());
			Gate.Trigger();
		}
		else
		{
			AddProcessingTask(Params, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.Inline") },
				[&bRan]()
				{
					bRan = true;
				});
			CHECK(bRan.load());
		}
	}
	CHECK(bRan.load());
}
