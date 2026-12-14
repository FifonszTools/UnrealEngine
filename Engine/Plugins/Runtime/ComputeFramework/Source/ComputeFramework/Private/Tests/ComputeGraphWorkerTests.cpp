// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComputeFramework/ComputeDataProvider.h"
#include "ComputeFramework/ComputeGraphRenderProxy.h"
#include "ComputeFramework/ComputeGraphWorker.h"
#include "ComputeFramework/ShaderParameterMetadataAllocation.h"
#include "ComputeWorkerInterface.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "UObject/Package.h"

namespace UE::ComputeFramework::Tests
{
	class FCountingProviderProxy : public FComputeDataProviderRenderProxy
	{
	public:
		explicit FCountingProviderProxy(int32& InNumAllocations)
			: NumAllocations(InNumAllocations)
		{
		}

		virtual void AllocateResources(FRDGBuilder& GraphBuilder, FAllocationData const& InAllocationData) override
		{
			++NumAllocations;
		}

	private:
		int32& NumAllocations;
	};

	struct FInvocationCounts
	{
		int32 NumAllocations = 0;
		int32 NumFallbacks = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComputeGraphWorkerSupersedeTest, "System.Plugins.ComputeFramework.Worker.NewerInvocationSupersedesPending",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FComputeGraphWorkerSupersedeTest::RunTest(const FString& Parameters)
{
	using namespace UE::ComputeFramework::Tests;

	// Graphs without kernels are valid, so every invocation that runs allocates its one provider.
	FComputeGraphRenderProxy GraphA;
	FComputeGraphRenderProxy GraphB;
	const UObject* OwnerA = GetTransientPackage();
	const UObject* OwnerB = UObject::StaticClass();
	const UObject* NoOwner = nullptr;

	struct FInvocation
	{
		const TCHAR* Description;
		const UObject* Owner;
		const FComputeGraphRenderProxy* Graph;
		bool bExpectsRun;
	};

	const FInvocation Invocations[] =
	{
		{ TEXT("An owner's older invocation of a graph"), OwnerA, &GraphA, false },
		{ TEXT("The same owner's invocation of another graph"), OwnerA, &GraphB, true },
		{ TEXT("Another owner's invocation of the graph"), OwnerB, &GraphA, true },
		{ TEXT("An ownerless invocation"), NoOwner, &GraphA, true },
		{ TEXT("A second ownerless invocation of the same graph"), NoOwner, &GraphA, true },
		{ TEXT("The owner's newest invocation of the graph"), OwnerA, &GraphA, true },
	};

	TArray<FInvocationCounts> Counts;
	Counts.SetNum(UE_ARRAY_COUNT(Invocations));
	int32 NumAllocationsAfterSubmit = 0;

	ENQUEUE_RENDER_COMMAND(ComputeGraphWorkerSupersedeTest)([&Invocations, &Counts, &NumAllocationsAfterSubmit](FRHICommandListImmediate& RHICmdList)
	{
		const FName ExecutionGroupName(TEXT("ComputeGraphWorkerSupersedeTest"));
		FComputeGraphTaskWorker Worker;

		const auto Enqueue = [&Worker, ExecutionGroupName](const UObject* Owner, const FComputeGraphRenderProxy* Graph, FInvocationCounts& InvocationCounts)
		{
			TArray<FComputeDataProviderRenderProxy*> Providers = { new FCountingProviderProxy(InvocationCounts.NumAllocations) };
			const FSimpleDelegate Fallback = FSimpleDelegate::CreateLambda([&InvocationCounts] { ++InvocationCounts.NumFallbacks; });
			const bool bEnableRenderCaptures = false;
			Worker.Enqueue(ExecutionGroupName, NAME_None, 0, Graph, MoveTemp(Providers), Fallback, bEnableRenderCaptures,
#if HAS_GPU_STATS
				{},
#endif
				Owner);
		};

		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Invocations); ++Index)
		{
			Enqueue(Invocations[Index].Owner, Invocations[Index].Graph, Counts[Index]);
		}

		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FComputeContext Context{ .GraphBuilder = GraphBuilder, .ExecutionGroupName = ExecutionGroupName };
			Worker.SubmitWork(Context);
			GraphBuilder.Execute();
		}

		// The submit releases its invocations, so a later invocation of a superseding owner and graph runs.
		FInvocationCounts AfterSubmit;
		Enqueue(Invocations[0].Owner, Invocations[0].Graph, AfterSubmit);
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FComputeContext Context{ .GraphBuilder = GraphBuilder, .ExecutionGroupName = ExecutionGroupName };
			Worker.SubmitWork(Context);
			GraphBuilder.Execute();
		}

		NumAllocationsAfterSubmit = AfterSubmit.NumAllocations;
	});
	FlushRenderingCommands();

	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Invocations); ++Index)
	{
		const FInvocation& Invocation = Invocations[Index];
		TestEqual(FString::Printf(TEXT("%s: runs"), Invocation.Description), Counts[Index].NumAllocations, Invocation.bExpectsRun ? 1 : 0);
		TestEqual(FString::Printf(TEXT("%s: never falls back"), Invocation.Description), Counts[Index].NumFallbacks, 0);
	}

	TestEqual(TEXT("An invocation enqueued after the submit runs"), NumAllocationsAfterSubmit, 1);
	return true;
}

namespace UE::ComputeFramework::Tests
{
	class FOrderRecordingProviderProxy : public FComputeDataProviderRenderProxy
	{
	public:
		FOrderRecordingProviderProxy(TArray<int32>& InEvents, int32 InAllocateEvent, int32 InPostAllocateEvent)
			: Events(InEvents)
			, AllocateEvent(InAllocateEvent)
			, PostAllocateEvent(InPostAllocateEvent)
		{
		}

		virtual void AllocateResources(FRDGBuilder& GraphBuilder, FAllocationData const& InAllocationData) override
		{
			Events.Add(AllocateEvent);
		}

		virtual void PostAllocateResources(FRDGBuilder& GraphBuilder, FAllocationData const& InAllocationData) override
		{
			Events.Add(PostAllocateEvent);
		}

	private:
		TArray<int32>& Events;
		int32 AllocateEvent;
		int32 PostAllocateEvent;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComputeGraphWorkerPostAllocateOrderTest, "System.Plugins.ComputeFramework.Worker.PostAllocateRunsAfterAllAllocates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FComputeGraphWorkerPostAllocateOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::ComputeFramework::Tests;

	// Two graphs, each with a reader before a writer: every AllocateResources must complete before any PostAllocateResources.
	FComputeGraphRenderProxy GraphA;
	FComputeGraphRenderProxy GraphB;
	TArray<int32> Events;

	ENQUEUE_RENDER_COMMAND(ComputeGraphWorkerPostAllocateOrderTest)([&GraphA, &GraphB, &Events](FRHICommandListImmediate& RHICmdList)
	{
		const FName ExecutionGroupName(TEXT("ComputeGraphWorkerPostAllocateOrderTest"));
		FComputeGraphTaskWorker Worker;
		const FSimpleDelegate Fallback;
		const bool bEnableRenderCaptures = false;

		TArray<FComputeDataProviderRenderProxy*> GraphAProviders =
		{
			new FOrderRecordingProviderProxy(Events, 1, 101),
			new FOrderRecordingProviderProxy(Events, 2, 102),
		};
		TArray<FComputeDataProviderRenderProxy*> GraphBProviders =
		{
			new FOrderRecordingProviderProxy(Events, 3, 103),
			new FOrderRecordingProviderProxy(Events, 4, 104),
		};

		Worker.Enqueue(ExecutionGroupName, NAME_None, 0, &GraphA, MoveTemp(GraphAProviders), Fallback, bEnableRenderCaptures
#if HAS_GPU_STATS
			, {}
#endif
		);
		Worker.Enqueue(ExecutionGroupName, NAME_None, 0, &GraphB, MoveTemp(GraphBProviders), Fallback, bEnableRenderCaptures
#if HAS_GPU_STATS
			, {}
#endif
		);

		FRDGBuilder GraphBuilder(RHICmdList);
		FComputeContext Context{ .GraphBuilder = GraphBuilder, .ExecutionGroupName = ExecutionGroupName };
		Worker.SubmitWork(Context);
		GraphBuilder.Execute();
	});
	FlushRenderingCommands();

	const TArray<int32> Expected = { 1, 2, 3, 4, 101, 102, 103, 104 };
	TestEqual(TEXT("All AllocateResources run across every graph before any PostAllocateResources"), Events, Expected);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
