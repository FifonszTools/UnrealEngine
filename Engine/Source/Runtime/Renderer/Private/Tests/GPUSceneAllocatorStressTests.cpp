// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "GpuTlsfSpanAllocatorAdapter.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "Logging/LogMacros.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/AutomationTest.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SpanAllocator.h"

#include <type_traits>

DEFINE_LOG_CATEGORY_STATIC(LogGPUSceneAllocatorStress, Log, All);

static TAutoConsoleVariable<int32> CVarGPUSceneAllocatorStressNumPrimitives(
	TEXT("r.GPUScene.AllocatorStress.NumPrimitives"),
	400000,
	TEXT("Primitives in the simulated world of the GPUScene allocator stress tests. About 85% are resident at a time, with about 26 instances per primitive on average."));

static TAutoConsoleVariable<int32> CVarGPUSceneAllocatorStressNumStreamingFrames(
	TEXT("r.GPUScene.AllocatorStress.NumStreamingFrames"),
	600,
	TEXT("Frames of steady-state streaming replayed by the GPUScene allocator stress tests. Raise it for longer profiler captures."));

static TAutoConsoleVariable<int32> CVarGPUSceneAllocatorStressSeed(
	TEXT("r.GPUScene.AllocatorStress.Seed"),
	0x5CE2E,
	TEXT("Random seed of the GPUScene allocator stress workload. The same seed and sizes always produce the same allocator calls."));

/**
 * Replays the allocator calls GPUScene makes for a large streaming world, identically against FSpanAllocator and the TLSF adapter.
 *
 * The whole call sequence is generated up front from a seed, so the replay loop that a profiler sees contains allocator calls
 * and little else, and two runs (or two allocator types) receive exactly the same calls. A frame follows the order of a scene
 * update: frees of removed primitives, Consolidate, allocations of added primitives, the size queries of FGPUScene::Update,
 * then the dynamic primitives of the frame, which are released when it ends.
 */
namespace GPUSceneAllocatorStress
{
	enum class EBuffer : uint8
	{
		InstanceSceneData,
		InstancePayloadData,
		LightmapData,
		Num
	};

	constexpr int32 NumBuffers = int32(EBuffer::Num);

	const TCHAR* const BufferNames[NumBuffers] = { TEXT("InstanceSceneData"), TEXT("InstancePayloadData"), TEXT("LightmapData") };

	enum class EOp : uint8
	{
		Allocate,
		Free,
		Consolidate,
		Query,
		Num
	};

	constexpr int32 NumOpKinds = int32(EOp::Num);

	struct FOp
	{
		int32 Slot = INDEX_NONE;
		int32 NumInstances = 0;
		uint16 PayloadStride = 0;
		uint8 NumLightmapEntries = 0;
		EOp Kind = EOp::Query;
	};

	struct FSpan
	{
		int32 Offset = INDEX_NONE;
		int32 Num = 0;
	};

	struct FSlotAllocation
	{
		FSpan Spans[NumBuffers];
	};

	// Both are hashed as raw memory, which is only deterministic without padding.
	static_assert(std::has_unique_object_representations_v<FOp>);
	static_assert(std::has_unique_object_representations_v<FSlotAllocation>);

	struct FPrimitiveDesc
	{
		int32 NumInstances = 0;
		uint16 PayloadStride = 0;
		uint8 NumLightmapEntries = 0;

		int32 GetNumElements(int32 BufferIndex) const
		{
			switch (EBuffer(BufferIndex))
			{
			case EBuffer::InstanceSceneData:
				return NumInstances;
			case EBuffer::InstancePayloadData:
				return NumInstances * PayloadStride;
			default:
				return NumLightmapEntries;
			}
		}
	};

	struct FCell
	{
		int32 FirstPrimitive = 0;
		int32 NumPrimitives = 0;
	};

	struct FPhase
	{
		const TCHAR* Name = nullptr;
		int32 FirstOp = 0;
		int32 NumOps = 0;
		int32 NumFrames = 0;

		// State the allocators must be in when the phase ends, from the generator's own bookkeeping.
		int32 ExpectedLivePrimitives = 0;
		int64 ExpectedLiveElements[NumBuffers] = {};
	};

	struct FWorkloadParams
	{
		int32 NumPrimitives = 0;
		int32 NumStreamingFrames = 0;
		int32 Seed = 0;
	};

	struct FWorkload
	{
		FWorkloadParams Params;
		TArray<FOp> Ops;
		TArray<FPhase> Phases;
		int32 NumSlots = 0;
		uint64 ScriptHash = 0;
	};

	// Streaming cells are runs of primitives that load and unload together, like the actors of a World Partition cell.
	constexpr int32 MinPrimitivesPerCell = 64;
	constexpr int32 MaxPrimitivesPerCell = 1024;
	constexpr float ResidentCellFraction = 0.85f;
	constexpr int32 NumCellsPerLoadFrame = 8;
	constexpr float StreamingEventChance = 0.5f;
	constexpr int32 MaxCellsPerStreamingEvent = 2;
	constexpr int32 NumReallocatedPrimitivesPerFrame = 64;
	constexpr int32 NumDynamicPrimitivesPerFrame = 256;
	constexpr int32 MaxInstancesPerPrimitive = 16384;

	// Most primitives are a single mesh; the instance count comes from a long tail of instanced primitives.
	int32 SampleNumInstances(const FRandomStream& Rng)
	{
		const float Roll = Rng.GetFraction();
		if (Roll < 0.75f)
		{
			return 1;
		}
		if (Roll < 0.93f)
		{
			return Rng.RandRange(2, 16);
		}
		if (Roll < 0.99f)
		{
			return Rng.RandRange(17, 256);
		}
		if (Roll < 0.9995f)
		{
			return Rng.RandRange(257, 2048);
		}
		return Rng.RandRange(2049, MaxInstancesPerPrimitive);
	}

	FPrimitiveDesc SamplePrimitiveDesc(const FRandomStream& Rng)
	{
		FPrimitiveDesc Desc;
		Desc.NumInstances = SampleNumInstances(Rng);

		const float PayloadChance = Desc.NumInstances > 1 ? 0.7f : 0.2f;
		if (Rng.GetFraction() < PayloadChance)
		{
			Desc.PayloadStride = uint16(Rng.RandRange(1, 4));
		}
		if (Rng.GetFraction() < 0.05f)
		{
			Desc.NumLightmapEntries = uint8(Rng.RandRange(1, 4));
		}
		return Desc;
	}

	FPrimitiveDesc SampleDynamicPrimitiveDesc(const FRandomStream& Rng)
	{
		FPrimitiveDesc Desc;
		Desc.NumInstances = Rng.GetFraction() < 0.9f ? 1 : Rng.RandRange(2, 64);
		Desc.PayloadStride = Rng.GetFraction() < 0.25f ? 1 : 0;
		return Desc;
	}

	/** Appends ops to a workload and tracks what is allocated, so every phase records the state the allocators must reach. */
	class FWorkloadBuilder
	{
	public:
		explicit FWorkloadBuilder(FWorkload& InWorkload)
			: Workload(InWorkload)
		{
			AllocatedDescs.SetNum(Workload.NumSlots);
		}

		void BeginPhase(const TCHAR* Name)
		{
			FPhase& Phase = Workload.Phases.AddDefaulted_GetRef();
			Phase.Name = Name;
			Phase.FirstOp = Workload.Ops.Num();
		}

		void EndPhase()
		{
			FPhase& Phase = Workload.Phases.Last();
			Phase.NumOps = Workload.Ops.Num() - Phase.FirstOp;
			Phase.ExpectedLivePrimitives = NumLivePrimitives;
			for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
			{
				Phase.ExpectedLiveElements[BufferIndex] = NumLiveElements[BufferIndex];
			}
		}

		void EndFrame()
		{
			++Workload.Phases.Last().NumFrames;
		}

		void Allocate(int32 Slot, const FPrimitiveDesc& Desc)
		{
			check(Desc.NumInstances > 0 && AllocatedDescs[Slot].NumInstances == 0);
			AllocatedDescs[Slot] = Desc;
			AddToLiveCounts(Slot, Desc, 1);

			FOp& Op = Workload.Ops.AddDefaulted_GetRef();
			Op.Kind = EOp::Allocate;
			Op.Slot = Slot;
			Op.NumInstances = Desc.NumInstances;
			Op.PayloadStride = Desc.PayloadStride;
			Op.NumLightmapEntries = Desc.NumLightmapEntries;
		}

		void Free(int32 Slot)
		{
			check(AllocatedDescs[Slot].NumInstances > 0);
			AddToLiveCounts(Slot, AllocatedDescs[Slot], -1);
			AllocatedDescs[Slot] = FPrimitiveDesc();

			FOp& Op = Workload.Ops.AddDefaulted_GetRef();
			Op.Kind = EOp::Free;
			Op.Slot = Slot;
		}

		void Consolidate()
		{
			Workload.Ops.AddDefaulted_GetRef().Kind = EOp::Consolidate;
		}

		void Query()
		{
			Workload.Ops.AddDefaulted_GetRef().Kind = EOp::Query;
		}

		void AllocateCell(const FCell& Cell, TConstArrayView<FPrimitiveDesc> PrimitiveDescs)
		{
			for (int32 Index = 0; Index < Cell.NumPrimitives; ++Index)
			{
				const int32 Primitive = Cell.FirstPrimitive + Index;
				Allocate(Primitive, PrimitiveDescs[Primitive]);
			}
		}

		void FreeCell(const FCell& Cell)
		{
			for (int32 Index = 0; Index < Cell.NumPrimitives; ++Index)
			{
				Free(Cell.FirstPrimitive + Index);
			}
		}

		// Dynamic primitives are allocated while the frame renders and released when it ends, so their frees stay pending
		// until the Consolidate of the next update.
		void AllocateAndFreeDynamicPrimitives(const FRandomStream& Rng)
		{
			const int32 FirstDynamicSlot = Workload.Params.NumPrimitives;
			for (int32 Index = 0; Index < NumDynamicPrimitivesPerFrame; ++Index)
			{
				Allocate(FirstDynamicSlot + Index, SampleDynamicPrimitiveDesc(Rng));
			}
			for (int32 Index = 0; Index < NumDynamicPrimitivesPerFrame; ++Index)
			{
				Free(FirstDynamicSlot + Index);
			}
		}

	private:
		void AddToLiveCounts(int32 Slot, const FPrimitiveDesc& Desc, int32 Sign)
		{
			if (Slot < Workload.Params.NumPrimitives)
			{
				NumLivePrimitives += Sign;
			}
			for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
			{
				NumLiveElements[BufferIndex] += int64(Sign) * Desc.GetNumElements(BufferIndex);
			}
		}

		FWorkload& Workload;
		TArray<FPrimitiveDesc> AllocatedDescs;
		int32 NumLivePrimitives = 0;
		int64 NumLiveElements[NumBuffers] = {};
	};

	FWorkload BuildWorkload(const FWorkloadParams& Params)
	{
		FWorkload Workload;
		Workload.Params = Params;
		Workload.NumSlots = Params.NumPrimitives + NumDynamicPrimitivesPerFrame;

		const FRandomStream Rng(Params.Seed);

		TArray<FPrimitiveDesc> PrimitiveDescs;
		PrimitiveDescs.Reserve(Params.NumPrimitives);
		for (int32 Primitive = 0; Primitive < Params.NumPrimitives; ++Primitive)
		{
			PrimitiveDescs.Add(SamplePrimitiveDesc(Rng));
		}

		TArray<FCell> ResidentCells;
		for (int32 FirstPrimitive = 0; FirstPrimitive < Params.NumPrimitives;)
		{
			FCell& Cell = ResidentCells.AddDefaulted_GetRef();
			Cell.FirstPrimitive = FirstPrimitive;
			Cell.NumPrimitives = FMath::Min(Rng.RandRange(MinPrimitivesPerCell, MaxPrimitivesPerCell), Params.NumPrimitives - FirstPrimitive);
			FirstPrimitive += Cell.NumPrimitives;
		}
		for (int32 Index = ResidentCells.Num() - 1; Index > 0; --Index)
		{
			ResidentCells.Swap(Index, Rng.RandRange(0, Index));
		}

		const int32 NumResidentCells = FMath::Max(1, int32(float(ResidentCells.Num()) * ResidentCellFraction));
		TArray<FCell> UnloadedCells(ResidentCells.GetData() + NumResidentCells, ResidentCells.Num() - NumResidentCells);
		ResidentCells.SetNum(NumResidentCells);

		FWorkloadBuilder Builder(Workload);

		Builder.BeginPhase(TEXT("Load"));
		for (int32 FirstCell = 0; FirstCell < ResidentCells.Num(); FirstCell += NumCellsPerLoadFrame)
		{
			Builder.Consolidate();
			const int32 EndCell = FMath::Min(FirstCell + NumCellsPerLoadFrame, ResidentCells.Num());
			for (int32 CellIndex = FirstCell; CellIndex < EndCell; ++CellIndex)
			{
				Builder.AllocateCell(ResidentCells[CellIndex], PrimitiveDescs);
			}
			Builder.Query();
			Builder.AllocateAndFreeDynamicPrimitives(Rng);
			Builder.EndFrame();
		}
		Builder.EndPhase();

		Builder.BeginPhase(TEXT("Streaming"));
		TArray<FCell> CellsToLoad;
		TArray<int32> ReallocatedPrimitives;
		for (int32 Frame = 0; Frame < Params.NumStreamingFrames; ++Frame)
		{
			// Cells to load are taken out first, so a cell unloaded this frame cannot come straight back.
			int32 NumCellsToSwap = Rng.GetFraction() < StreamingEventChance ? Rng.RandRange(1, MaxCellsPerStreamingEvent) : 0;
			NumCellsToSwap = FMath::Min3(NumCellsToSwap, UnloadedCells.Num(), ResidentCells.Num() - 1);

			CellsToLoad.Reset();
			for (int32 Index = 0; Index < NumCellsToSwap; ++Index)
			{
				const int32 CellIndex = Rng.RandRange(0, UnloadedCells.Num() - 1);
				CellsToLoad.Add(UnloadedCells[CellIndex]);
				UnloadedCells.RemoveAtSwap(CellIndex);
			}
			for (int32 Index = 0; Index < NumCellsToSwap; ++Index)
			{
				const int32 CellIndex = Rng.RandRange(0, ResidentCells.Num() - 1);
				Builder.FreeCell(ResidentCells[CellIndex]);
				UnloadedCells.Add(ResidentCells[CellIndex]);
				ResidentCells.RemoveAtSwap(CellIndex);
			}

			// A primitive whose instance count changes is freed and allocated again in the same update.
			ReallocatedPrimitives.Reset();
			for (int32 Index = 0; Index < NumReallocatedPrimitivesPerFrame; ++Index)
			{
				const FCell& Cell = ResidentCells[Rng.RandRange(0, ResidentCells.Num() - 1)];
				const int32 Primitive = Cell.FirstPrimitive + Rng.RandRange(0, Cell.NumPrimitives - 1);
				if (!ReallocatedPrimitives.Contains(Primitive))
				{
					ReallocatedPrimitives.Add(Primitive);
					Builder.Free(Primitive);
				}
			}

			Builder.Consolidate();

			for (const FCell& Cell : CellsToLoad)
			{
				Builder.AllocateCell(Cell, PrimitiveDescs);
				ResidentCells.Add(Cell);
			}
			for (int32 Primitive : ReallocatedPrimitives)
			{
				FPrimitiveDesc& Desc = PrimitiveDescs[Primitive];
				if (Desc.NumInstances > 1)
				{
					const int32 NumInstances = FMath::RoundToInt32(float(Desc.NumInstances) * float(Rng.FRandRange(0.5, 1.5)));
					Desc.NumInstances = FMath::Clamp(NumInstances, 2, MaxInstancesPerPrimitive);
				}
				Builder.Allocate(Primitive, Desc);
			}

			Builder.Query();
			Builder.AllocateAndFreeDynamicPrimitives(Rng);
			Builder.EndFrame();
		}
		Builder.EndPhase();

		Builder.BeginPhase(TEXT("Unload"));
		for (int32 FirstCell = 0; FirstCell < ResidentCells.Num(); FirstCell += NumCellsPerLoadFrame)
		{
			const int32 EndCell = FMath::Min(FirstCell + NumCellsPerLoadFrame, ResidentCells.Num());
			for (int32 CellIndex = FirstCell; CellIndex < EndCell; ++CellIndex)
			{
				Builder.FreeCell(ResidentCells[CellIndex]);
			}
			Builder.Consolidate();
			Builder.Query();
			Builder.EndFrame();
		}
		Builder.EndPhase();

		Workload.ScriptHash = CityHash64(Workload.Ops.GetData(), SIZE_T(Workload.Ops.Num()) * sizeof(FOp));
		return Workload;
	}

	struct FReplayStats
	{
		uint64 Cycles[NumOpKinds] = {};
		int64 NumOps[NumOpKinds] = {};

		// Sum of everything the queries return, so the compiler cannot drop them.
		int64 QueryChecksum = 0;

		// Average frame cost over every FramesPerSample frames, to show how the cost develops over a phase.
		int32 FramesPerSample = 0;
		int32 NumFramesInSample = 0;
		uint64 SampleStartCycles = 0;
		TArray<double> MsPerFrameSamples;

		uint64 GetTotalCycles() const
		{
			uint64 Total = 0;
			for (uint64 KindCycles : Cycles)
			{
				Total += KindCycles;
			}
			return Total;
		}

		double GetNanosecondsPerOp(EOp Kind) const
		{
			const int64 Num = NumOps[int32(Kind)];
			return Num > 0 ? FPlatformTime::ToSeconds64(Cycles[int32(Kind)]) * 1.0e9 / double(Num) : 0.0;
		}
	};

	// Not inlined so that a sampling profiler shows one frame per allocator type to filter by.
	template <typename AllocatorType>
	FORCENOINLINE void ReplayOps(TArrayView<AllocatorType> Allocators, TConstArrayView<FOp> Ops, TArrayView<FSlotAllocation> Slots, FReplayStats& Stats)
	{
		if (Ops.IsEmpty())
		{
			return;
		}

		// Ops of one kind come in runs, so the clock is read once per run and not around every allocator call.
		EOp RunKind = Ops[0].Kind;
		uint64 RunStartCycles = FPlatformTime::Cycles64();
		Stats.SampleStartCycles = RunStartCycles;

		for (const FOp& Op : Ops)
		{
			if (Op.Kind != RunKind)
			{
				const uint64 Now = FPlatformTime::Cycles64();
				Stats.Cycles[int32(RunKind)] += Now - RunStartCycles;
				RunStartCycles = Now;
				RunKind = Op.Kind;
			}
			++Stats.NumOps[int32(Op.Kind)];

			switch (Op.Kind)
			{
			case EOp::Allocate:
			{
				const int32 NumElements[NumBuffers] = { Op.NumInstances, Op.NumInstances * Op.PayloadStride, Op.NumLightmapEntries };
				FSlotAllocation& Slot = Slots[Op.Slot];
				for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
				{
					if (NumElements[BufferIndex] > 0)
					{
						Slot.Spans[BufferIndex].Offset = Allocators[BufferIndex].Allocate(NumElements[BufferIndex]);
						Slot.Spans[BufferIndex].Num = NumElements[BufferIndex];
					}
				}
				break;
			}
			case EOp::Free:
			{
				FSlotAllocation& Slot = Slots[Op.Slot];
				for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
				{
					FSpan& Span = Slot.Spans[BufferIndex];
					if (Span.Num > 0)
					{
						Allocators[BufferIndex].Free(Span.Offset, Span.Num);
						Span = FSpan();
					}
				}
				break;
			}
			case EOp::Consolidate:
			{
				for (AllocatorType& Allocator : Allocators)
				{
					Allocator.Consolidate();
				}
				break;
			}
			case EOp::Query:
			{
				for (const AllocatorType& Allocator : Allocators)
				{
					Stats.QueryChecksum += Allocator.GetMaxSize();
					Stats.QueryChecksum += Allocator.GetSparselyAllocatedSize();
				}

				// There is one query per frame.
				if (++Stats.NumFramesInSample == Stats.FramesPerSample)
				{
					const uint64 Now = FPlatformTime::Cycles64();
					Stats.MsPerFrameSamples.Add(FPlatformTime::ToMilliseconds64(Now - Stats.SampleStartCycles) / double(Stats.FramesPerSample));
					Stats.SampleStartCycles = Now;
					Stats.NumFramesInSample = 0;
				}
				break;
			}
			default:
				checkNoEntry();
				break;
			}
		}

		Stats.Cycles[int32(RunKind)] += FPlatformTime::Cycles64() - RunStartCycles;
	}

	/** Checks one allocator against the spans the replay holds: the element count, that no two spans overlap, and the high-water. */
	template <typename AllocatorType>
	bool ValidateBuffer(
		FAutomationTestBase& Test,
		const AllocatorType& Allocator,
		TConstArrayView<FSlotAllocation> Slots,
		int32 BufferIndex,
		int64 ExpectedLiveElements,
		const FString& Context)
	{
		TArray<FSpan> LiveSpans;
		int64 NumLiveElements = 0;
		for (const FSlotAllocation& Slot : Slots)
		{
			const FSpan& Span = Slot.Spans[BufferIndex];
			if (Span.Num > 0)
			{
				LiveSpans.Add(Span);
				NumLiveElements += Span.Num;
			}
		}

		bool bValid = true;
		if (NumLiveElements != ExpectedLiveElements || int64(Allocator.GetSparselyAllocatedSize()) != ExpectedLiveElements)
		{
			Test.AddError(FString::Printf(TEXT("%s: expected %lld live elements, the replay holds %lld and the allocator reports %d."),
				*Context, ExpectedLiveElements, NumLiveElements, Allocator.GetSparselyAllocatedSize()));
			bValid = false;
		}

		Algo::SortBy(LiveSpans, &FSpan::Offset);

		int32 PreviousEnd = 0;
		for (const FSpan& Span : LiveSpans)
		{
			if (Span.Offset < PreviousEnd)
			{
				Test.AddError(FString::Printf(TEXT("%s: span [%d, %d) starts before offset %d, where the span below it ends."),
					*Context, Span.Offset, Span.Offset + Span.Num, PreviousEnd));
				bValid = false;
				break;
			}
			PreviousEnd = Span.Offset + Span.Num;
		}

		if (bValid && Allocator.GetMaxSize() < PreviousEnd)
		{
			Test.AddError(FString::Printf(TEXT("%s: GetMaxSize() is %d, below the end of the highest live span at %d."),
				*Context, Allocator.GetMaxSize(), PreviousEnd));
			bValid = false;
		}
		return bValid;
	}

	struct FRunResult
	{
		// Hash of where every allocation landed at the end of each phase.
		uint64 LayoutHash = 0;
		bool bValid = true;
	};

	template <typename AllocatorType>
	FRunResult RunWorkload(FAutomationTestBase& Test, const FWorkload& Workload, const TCHAR* AllocatorName)
	{
		// The three suballocators of FGPUScene, indexed by EBuffer.
		AllocatorType Allocators[NumBuffers];

		TArray<FSlotAllocation> Slots;
		Slots.SetNum(Workload.NumSlots);

		FRunResult Result;
		double TotalSeconds = 0.0;

		for (const FPhase& Phase : Workload.Phases)
		{
			constexpr int32 MaxSamplesPerPhase = 50;
			FReplayStats Stats;
			Stats.FramesPerSample = FMath::DivideAndRoundUp(Phase.NumFrames, MaxSamplesPerPhase);
			Stats.MsPerFrameSamples.Reserve(MaxSamplesPerPhase);
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(Phase.Name);
				ReplayOps<AllocatorType>(Allocators, MakeArrayView(Workload.Ops).Slice(Phase.FirstOp, Phase.NumOps), Slots, Stats);
			}

			const double PhaseSeconds = FPlatformTime::ToSeconds64(Stats.GetTotalCycles());
			TotalSeconds += PhaseSeconds;

			for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
			{
				const FString Context = FString::Printf(TEXT("%s %s after %s"), AllocatorName, BufferNames[BufferIndex], Phase.Name);
				Result.bValid &= ValidateBuffer(Test, Allocators[BufferIndex], Slots, BufferIndex, Phase.ExpectedLiveElements[BufferIndex], Context);
			}
			Result.LayoutHash = CityHash64WithSeed(Slots.GetData(), SIZE_T(Slots.Num()) * sizeof(FSlotAllocation), Result.LayoutHash);

			const int32 InstanceBuffer = int32(EBuffer::InstanceSceneData);
			UE_LOGF(LogGPUSceneAllocatorStress, Display,
				"%ls %ls: %d frames, %.3f ms/frame, %.1f ms total. "
				"Allocate %lld ops at %.1f ns, Free %lld ops at %.1f ns, Consolidate %lld calls at %.1f us, Query %lld calls at %.1f ns. "
				"Ends with %d primitives, %lld instances, instance high-water %d.",
				AllocatorName, Phase.Name, Phase.NumFrames, PhaseSeconds * 1000.0 / double(FMath::Max(1, Phase.NumFrames)), PhaseSeconds * 1000.0,
				Stats.NumOps[int32(EOp::Allocate)], Stats.GetNanosecondsPerOp(EOp::Allocate),
				Stats.NumOps[int32(EOp::Free)], Stats.GetNanosecondsPerOp(EOp::Free),
				Stats.NumOps[int32(EOp::Consolidate)], Stats.GetNanosecondsPerOp(EOp::Consolidate) / 1000.0,
				Stats.NumOps[int32(EOp::Query)], Stats.GetNanosecondsPerOp(EOp::Query),
				Phase.ExpectedLivePrimitives, Phase.ExpectedLiveElements[InstanceBuffer], Allocators[InstanceBuffer].GetMaxSize());

			TStringBuilder<1024> Series;
			for (double MsPerFrame : Stats.MsPerFrameSamples)
			{
				Series.Appendf(TEXT("%s%.4f"), Series.Len() > 0 ? TEXT(",") : TEXT(""), MsPerFrame);
			}
			UE_LOGF(LogGPUSceneAllocatorStress, Display, "%ls %ls series: %d frames per sample, ms per frame: %ls",
				AllocatorName, Phase.Name, Stats.FramesPerSample, *Series);
		}

		// Everything was freed and consolidated, so the allocators have to be back to empty.
		for (int32 BufferIndex = 0; BufferIndex < NumBuffers; ++BufferIndex)
		{
			if (Allocators[BufferIndex].GetMaxSize() != 0)
			{
				Test.AddError(FString::Printf(TEXT("%s %s: GetMaxSize() is %d after every allocation was freed."),
					AllocatorName, BufferNames[BufferIndex], Allocators[BufferIndex].GetMaxSize()));
				Result.bValid = false;
			}
		}

		UE_LOGF(LogGPUSceneAllocatorStress, Display, "%ls: %.1f ms in allocator calls, layout hash %016llx.",
			AllocatorName, TotalSeconds * 1000.0, Result.LayoutHash);
		return Result;
	}

	FWorkload BuildWorkloadFromCVars()
	{
		FWorkloadParams Params;
		Params.NumPrimitives = FMath::Clamp(CVarGPUSceneAllocatorStressNumPrimitives.GetValueOnGameThread(), 4096, 8 * 1000 * 1000);
		Params.NumStreamingFrames = FMath::Clamp(CVarGPUSceneAllocatorStressNumStreamingFrames.GetValueOnGameThread(), 1, 100000);
		Params.Seed = CVarGPUSceneAllocatorStressSeed.GetValueOnGameThread();

		FWorkload Workload = BuildWorkload(Params);
		UE_LOGF(LogGPUSceneAllocatorStress, Display, "Workload: %d primitives, %d streaming frames, seed %d, %d ops, script hash %016llx.",
			Params.NumPrimitives, Params.NumStreamingFrames, Params.Seed, Workload.Ops.Num(), Workload.ScriptHash);
		return Workload;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneAllocatorStressSpanAllocatorTest,
	"System.Renderer.GPUSceneAllocatorStress.SpanAllocator",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::StressFilter)

bool FGPUSceneAllocatorStressSpanAllocatorTest::RunTest(const FString& Parameters)
{
	const GPUSceneAllocatorStress::FWorkload Workload = GPUSceneAllocatorStress::BuildWorkloadFromCVars();
	GPUSceneAllocatorStress::RunWorkload<FSpanAllocator>(*this, Workload, TEXT("SpanAllocator"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneAllocatorStressTlsfTest,
	"System.Renderer.GPUSceneAllocatorStress.Tlsf",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::StressFilter)

bool FGPUSceneAllocatorStressTlsfTest::RunTest(const FString& Parameters)
{
	const GPUSceneAllocatorStress::FWorkload Workload = GPUSceneAllocatorStress::BuildWorkloadFromCVars();
	GPUSceneAllocatorStress::RunWorkload<FGpuTlsfSpanAllocatorAdapter>(*this, Workload, TEXT("Tlsf"));
	return true;
}

// A small world that runs with the regular engine tests: the workload and both allocators have to be deterministic and consistent.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneAllocatorStressDeterminismTest,
	"System.Renderer.GPUSceneAllocatorStress.Determinism",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGPUSceneAllocatorStressDeterminismTest::RunTest(const FString& Parameters)
{
	using namespace GPUSceneAllocatorStress;

	FWorkloadParams Params;
	Params.NumPrimitives = 20000;
	Params.NumStreamingFrames = 120;
	Params.Seed = 0x5CE2E;

	const FWorkload Workload = BuildWorkload(Params);
	const FWorkload SecondWorkload = BuildWorkload(Params);
	TestEqual(TEXT("The same parameters generate the same allocator calls"), SecondWorkload.ScriptHash, Workload.ScriptHash);

	const FRunResult SpanResult = RunWorkload<FSpanAllocator>(*this, Workload, TEXT("SpanAllocator"));
	const FRunResult SecondSpanResult = RunWorkload<FSpanAllocator>(*this, Workload, TEXT("SpanAllocator"));
	TestTrue(TEXT("FSpanAllocator stays consistent"), SpanResult.bValid && SecondSpanResult.bValid);
	TestEqual(TEXT("FSpanAllocator places allocations deterministically"), SecondSpanResult.LayoutHash, SpanResult.LayoutHash);

	const FRunResult TlsfResult = RunWorkload<FGpuTlsfSpanAllocatorAdapter>(*this, Workload, TEXT("Tlsf"));
	const FRunResult SecondTlsfResult = RunWorkload<FGpuTlsfSpanAllocatorAdapter>(*this, Workload, TEXT("Tlsf"));
	TestTrue(TEXT("The TLSF adapter stays consistent"), TlsfResult.bValid && SecondTlsfResult.bValid);
	TestEqual(TEXT("The TLSF adapter places allocations deterministically"), SecondTlsfResult.LayoutHash, TlsfResult.LayoutHash);
	return true;
}

#endif
