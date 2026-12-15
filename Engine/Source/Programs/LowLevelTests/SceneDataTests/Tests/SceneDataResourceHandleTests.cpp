// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestHarness.h"
#include "HAL/PlatformProcess.h"
#include "SceneDataTestFixture.h"
#include "Tasks/Task.h"
#include "Templates/UniquePtr.h"

#include <atomic>

// A TResource bound to an FResourceHandle shares its id, frees none, and on destruction waits for the tasks that declared it.

TEST_CASE("SceneData::ResourceHandle::BoundResourcesShareTheHandleId", "[SceneData][ResourceHandle]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	FTestDomain Domain;
	FResourceHandle Handle(Domain.LifetimeDomain, TEXT("SceneDataTests"), TEXT("int32"));
	{
		TResource<int32> Resource(Handle, 3);
		CHECK(Resource.GetResourceId() == Handle.GetResourceId());
		CHECK(Resource.GetReadView().Get() == 3);
		Resource.GetWriteView().Get() = 4;
		CHECK(*Resource.GetReadView() == 4);

		TResource<int32> Unbound(Domain.LifetimeDomain, 5);
		CHECK(Unbound.GetResourceId() != Handle.GetResourceId());
	}

	// Destroying the first freed no id: the next binding gets the same one.
	TResource<int32> Rebound(Handle, 6);
	CHECK(Rebound.GetResourceId() == Handle.GetResourceId());
	CHECK(*Rebound.GetReadView() == 6);
}

TEST_CASE("SceneData::ResourceHandle::DestroyingABoundResourceWaitsForItsTasks", "[SceneData][ResourceHandle]")
{
	using namespace SceneData;
	using namespace SceneData::Tests;

	if (!FPlatformProcess::SupportsMultithreading())
	{
		WARN("Skipped: needs asynchronous tasks.");
		return;
	}
	FForceParallelTasksScope ForceParallelTasks;
	FTestDomain Domain;
	FResourceHandle Handle(Domain.LifetimeDomain, TEXT("SceneDataTests"), TEXT("int32"));

	UE::Tasks::FTaskEvent Gate(TEXT("SceneDataTests.Gate"));
	std::atomic<int32> WrittenValue { 0 };
	{
		FSyncScope SyncScope(Domain.DependencyManager);

		TUniquePtr<TResource<int32>> Resource = MakeUnique<TResource<int32>>(Handle, 0);
		TResource<int32>* ResourcePtr = Resource.Get();
		FParameters Params(Domain.DependencyManager);
		Params.Write(*Resource);
		AddProcessingTask(Params, FOptionalTaskArgs { .Prerequisites = { MakeGatedTask(Gate) }, .DebugName = TEXT("SceneDataTests.WriteResource") },
			[ResourcePtr, &WrittenValue]()
			{
				int32& Value = ResourcePtr->GetWriteView().Get();
				Value = 5;
				WrittenValue = Value;
			});

		Gate.Trigger();
		Resource.Reset();
		CHECK(WrittenValue.load() == 5);

		// A new binding inside the same scope is ordered after the tasks of the previous one.
		TResource<int32> Rebound(Handle, 7);
		FParameters ReadParams(Domain.DependencyManager);
		ReadParams.Read(Rebound);
		std::atomic<int32> ReadValue { 0 };
		AddProcessingTask(ReadParams, FOptionalTaskArgs { .DebugName = TEXT("SceneDataTests.ReadResource") },
			[&Rebound, &ReadValue]()
			{
				ReadValue = *Rebound.GetReadView();
			});
		Wait(FParameters(Domain.DependencyManager).Write(Rebound));
		CHECK(ReadValue.load() == 7);
	}
}
