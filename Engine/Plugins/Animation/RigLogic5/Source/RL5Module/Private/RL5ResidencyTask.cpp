// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5ResidencyTask.h"

#include "DNA3ImageBulkData.h"
#include "DNA3Module.h"
#include "DNA3RigLODs.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RL5Configuration.h"
#include "RL5MeshMapping.h"
#include "RL5MeshNames.h"
#include "RL5Module.h"
#include "RL5RigLogic.h"
#include "RL5StepSeconds.h"
#include "Stats/Stats.h"
#include "Templates/ValueOrError.h"

#include <dna3/DNA.h>
#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <dna3/views/Compositions.h>
#include <dna3/views/Descriptor.h>
#include <n2io/Image.h>
#include <n2io/Streaming.h>
#include <riglogic5/riglogic/RigLogic.h>

DECLARE_CYCLE_STAT(TEXT("Residency Task Time"), STAT_RigLogic5_ResidencyTaskTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Residency Unload Time"), STAT_RigLogic5_ResidencyUnloadTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Residency Arrival Gate Time"), STAT_RigLogic5_ResidencyArrivalGateTime, STATGROUP_RigLogic5);

namespace UE::RL5Module::Private
{
	// Whether the members of Composition are paired by its LOD map: a fragment of the image holds it. The table is a
	// Required unit, resident and gated from the asset's load on.
	static bool IsCompositionHeld(const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
	{
		if (Composition == n2io::PersistentId())
		{
			return true;
		}
		const dna3::Fragment* Composing = Locked.GetDNA().find(Composition.assetId(), Composition.fragmentId());
		return Composing != nullptr && Composing->compositions().ids().slot(Composition) != n2io::kInvalidSlot;
	}

	// The first own LOD of Fragment the rig's LODs [RigLOD, NumLODs) evaluate it at, by the minimum and not the pairing
	// at RigLOD, as a LOD map need not rise. 0, the whole fragment, where the rig has no LOD from RigLOD and where the
	// fragment is evaluated at no LOD; MAX_uint32 for a member while !bHeld: no LOD of it is known.
	static uint32 OwnFirstLODOf(const dna3::DNA& DNA, n2io::PersistentId Composition, bool bHeld, const dna3::Fragment& Fragment, FRL5RigLOD RigLOD, uint32 NumLODs)
	{
		if (RigLOD.Value >= NumLODs)
		{
			return 0u;
		}
		if (!bHeld && !UE::DNA3Module::IsOnTheRigsAxis(Composition, Fragment))
		{
			return MAX_uint32;
		}
		uint32 First = MAX_uint32;
		for (uint32 LOD = RigLOD.Value; LOD < NumLODs; ++LOD)
		{
			const uint32 Paired = FRL5RigLogic::PairedLODOf(DNA, Composition, Fragment, LOD);
			if (Paired == MAX_uint32)
			{
				return 0u;
			}
			First = FMath::Min(First, Paired);
		}
		return First;
	}

	// The last own LOD of Fragment the rig's LODs [0, NumLODs) evaluate it at, by the maximum, as a LOD map need not rise.
	// MAX_uint32, the fragment to its last, where the rig has no LOD, where the fragment is evaluated at no LOD, and for a
	// member while !bHeld.
	uint32 OwnLastLODOf(const dna3::DNA& DNA, n2io::PersistentId Composition, bool bHeld, const dna3::Fragment& Fragment, uint32 NumLODs)
	{
		if (NumLODs == 0u || (!bHeld && !UE::DNA3Module::IsOnTheRigsAxis(Composition, Fragment)))
		{
			return MAX_uint32;
		}
		uint32 Last = 0u;
		for (uint32 LOD = 0; LOD < NumLODs; ++LOD)
		{
			const uint32 Paired = FRL5RigLogic::PairedLODOf(DNA, Composition, Fragment, LOD);
			if (Paired == MAX_uint32)
			{
				return MAX_uint32;
			}
			Last = FMath::Max(Last, Paired);
		}
		return Last;
	}

	// Over the rig LODs LODLimit, held to the rig, evaluates: those to its coarsest.
	static TArray<FRL5SharedRig::FFragmentLODs> FragmentLODsOf(const FDNA3LockedImage& Locked, n2io::PersistentId Composition, const FDNA3LODLimit& LODLimit)
	{
		const dna3::DNA& DNA = Locked.GetDNA();
		const bool bCompositionHeld = IsCompositionHeld(Locked, Composition);
		const uint32 NumLODs = FMath::Min(UE::DNA3Module::NumRigLODsOf(DNA, Composition), LODLimit.Max + 1u);
		TArray<FRL5SharedRig::FFragmentLODs> FragmentLODs;
		for (const dna3::Fragment* Fragment : DNA.fragments())
		{
			FRL5SharedRig::FFragmentLODs& Each = FragmentLODs.AddDefaulted_GetRef();
			Each.AssetId = Fragment->assetId();
			Each.FragmentId = Fragment->fragmentId();
			for (uint32 RigLOD = 0; RigLOD < NumLODs; ++RigLOD)
			{
				Each.OwnFirstLODs.Add(OwnFirstLODOf(DNA, Composition, bCompositionHeld, *Fragment, FRL5RigLOD{RigLOD}, NumLODs));
			}
			Each.OwnLastLOD = OwnLastLODOf(DNA, Composition, bCompositionHeld, *Fragment, NumLODs);
		}
		return FragmentLODs;
	}

	// Of what a window keeps, what an arrival into a rig holding the window Held keeps fetches: the Partitioned units Held
	// does not keep and the units the names are read from where bReadsNames, which FRL5Arrival::ReadNames reads anew over
	// every LOD; no Singleton. A reserve reads none, and a compile reads one only where no unit the rig published keeps
	// what it needs of it: the library keeps what a compile reads of the Singletons in the unit of the chunk stating every
	// declared LOD, which its create compiles at the first use whatever the window lists there, so a fragment stating no
	// such chunk answers NotResident here, as does one edited behind what the rig kept, and that arrival is refused
	// (FRL5Residency::GiveUpArrival). A range is answered "may be needed": what Held keeps is told unit by unit.
	struct FArrivingUnits final : public n2io::ImageFilter
	{
		FArrivingUnits(TUniquePtr<const n2io::ImageFilter>&& InHeld, bool bInReadsNames)
			: Held(MoveTemp(InHeld))
			, RigNames(RigNamesUnitTypes, UE_ARRAY_COUNT(RigNamesUnitTypes))
			, bReadsNames(bInReadsNames)
		{
		}

		virtual bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override
		{
			const bool bPartitioned = (unit.flags & n2io::flags::Partitioned) != 0u;
			return (bReadsNames && RigNames.holdsType(unit.type)) || (bPartitioned && !Held->isUnitNeeded(unit, context));
		}

		virtual bool isUnitRangeNeeded(const n2io::UnitRangeQuery&, const n2io::FilterContext*) const override
		{
			return true;
		}

		const TUniquePtr<const n2io::ImageFilter> Held;
		const n2io::UnitTypeFilter RigNames;
		const bool bReadsNames;
	};

	// The units a rig and its names are made from at its LODs from RigLOD to the coarsest its LOD limit evaluates:
	// fragment by fragment, the library's rig units filter over the fragment's own LODs from its first to its last, of
	// the units the rig is made from in Representation and, where bReadsNames, the one unit type FRL5RigNames::Read reads
	// beside them, the MeshChannels pairs'. The library's filter alone decides what a rig reads, an id table at a chunk whose set holds no
	// LOD among them; the window only narrows the LODs. HeldLOD, set for an arrival into a rig whose first LOD it is:
	// of those, the FArrivingUnits of the same window from HeldLOD.
	// bReadsNames: the rig reads its names from the image (FRL5SharedRig::GetNames), or the task reads them.
	// The residency fetches and gates these and no other. One filter, so one fetch brings them. Made through a locked image, on its Scratch; a fragment FragmentLODs does not
	// name is asked whole. InExtension: the image extension whose unit types are a rig's, handed by the game thread.
	struct FRigUnits final : public n2io::ImageFilter
	{
		FRigUnits(const IDNA3ImageExtension* InExtension, const FDNA3LockedImage& Locked, const FRL5Configuration& Configuration, const TArray<FRL5SharedRig::FFragmentLODs>& FragmentLODs, FRL5RigLOD RigLOD, rl5::UnitRepresentation Representation, TOptional<FRL5RigLOD> HeldLOD, bool bInReadsNames)
			: Arriving(HeldLOD.IsSet() ? MakeUnique<FArrivingUnits>(MakeUnique<FRigUnits>(InExtension, Locked, Configuration, FragmentLODs, HeldLOD.GetValue(), Representation, TOptional<FRL5RigLOD>(), bInReadsNames), bInReadsNames) : nullptr)
			, RigTypes(InExtension)
			, bReadsNames(bInReadsNames)
		{
			for (const dna3::Fragment* Fragment : Locked.GetDNA().fragments())
			{
				const FRL5SharedRig::FFragmentLODs* Named = FragmentLODs.FindByPredicate([Fragment](const FRL5SharedRig::FFragmentLODs& Each)
				{
					return Each.AssetId == Fragment->assetId() && Each.FragmentId == Fragment->fragmentId();
				});
				const dna3::LODRange Span = Named != nullptr ? dna3::LODRange{OwnFirstLODAt(*Named, RigLOD), Named->OwnLastLOD} : dna3::LODRange{0u, MAX_uint32};
				int32 Window = Spans.IndexOfByPredicate([Span](const dna3::LODRange& Each) { return Each.first == Span.first && Each.last == Span.last; });
				if (Window == INDEX_NONE)
				{
					Spans.Add(Span);
					Window = Windows.Add(MakeUnique<rl5::RigUnitsFilter>(FRL5RigLogic::MakeUnitsFilter(Locked, Configuration, Span, Representation, Arriving.Get())));
				}
				Fragments.Add(FFragmentWindow{Fragment->assetId(), Fragment->fragmentId(), Window});
			}
		}

		// Asked through a DNA3 call, which hands the context of the fragment asked about: the windows keep by its LOD
		// statement.
		virtual bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override
		{
			return Keeps(unit, context);
		}

		virtual bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override
		{
			return Keeps(range, context);
		}

	private:
		static bool Ask(const n2io::ImageFilter& Filter, const n2io::UnitQuery& Unit, const n2io::FilterContext* Context)
		{
			return Filter.isUnitNeeded(Unit, Context);
		}

		static bool Ask(const n2io::ImageFilter& Filter, const n2io::UnitRangeQuery& Range, const n2io::FilterContext* Context)
		{
			return Filter.isUnitRangeNeeded(Range, Context);
		}

		template <typename TQuery>
		bool Keeps(const TQuery& Query, const n2io::FilterContext* Context) const
		{
			const FFragmentWindow* Window = Fragments.FindByPredicate([&Query](const FFragmentWindow& Each)
			{
				return Each.AssetId == Query.assetId && Each.FragmentId == Query.fragmentId;
			});
			// The library's filter keeps every unit of a type no module reads - the geometry and a converter's units among
			// them - for its caller to narrow to the rig unit types, the cook's own rule: a type the cook left with no bytes
			// is never asked. No unit of a fragment the image did not hold is kept, as the library's.
			return Window != nullptr && RigTypes.Holds(Query.type) && (bReadsNames || Query.type != UE::DNA3Module::MeshChannelsUnitType) && Ask(*Windows[Window->Window], Query, Context);
		}

		struct FFragmentWindow
		{
			n2io::AssetId AssetId;
			n2io::FragmentId FragmentId;
			int32 Window;
		};

		// Declared ahead of the windows, which ask it: they end first.
		TUniquePtr<FArrivingUnits> Arriving;
		// Parallel: one library filter per distinct first and last own LOD.
		TArray<dna3::LODRange, TInlineAllocator<4>> Spans;
		TArray<TUniquePtr<rl5::RigUnitsFilter>, TInlineAllocator<4>> Windows;
		TArray<FFragmentWindow, TInlineAllocator<4>> Fragments;
		const UE::DNA3Module::FRigUnitTypes RigTypes;
		const bool bReadsNames;
	};

	// What an unload drops: every unit but the ones a streaming load holds inline, the compiled-metadata unit among them.
	struct FUnloadedUnits final : public n2io::ImageFilter
	{
		virtual bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override
		{
			return !Inline.isUnitNeeded(unit, context);
		}

		virtual bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override
		{
			return !Inline.isUnitRangeNeeded(range, context);
		}

		const rl5::InlineUnitsFilter Inline;
	};

	// Fetches what Filter keeps into Issued's locked image, the units and bytes its source was asked for recorded.
	void FetchCounted(FRL5ResidencyTask::FTaskResult& Issued, const n2io::ImageFilter& Filter, UE::Tasks::FTaskEvent&& OnFetched)
	{
		const FDNA3IssuedReads Reads = Issued.Locked.Fetch(&Filter, MoveTemp(OnFetched));
		Issued.ForTestRecord([Reads](FRL5ResidencyTask::FTaskRecord& Record)
		{
			Record.NumUnitsFetched = Reads.NumUnits;
			Record.NumBytesFetched = Reads.NumBytes;
		});
	}

	// Each claimed mesh's cooked record parsed under the image's key, and whether the rig reads its names: where the image
	// holds their units, unless a mesh was claimed and every claimed mesh's record was accepted. Ahead of the first use's
	// filter, which leaves the pairs out where the names are not read. The key is taken here only where a claimed mesh
	// carries a record: the issue runs on the game thread outside a cooked game.
	void ReadRecords(FRL5ResidencyTask::FFirstUse& FirstUse, const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
	{
		if (FirstUse.Meshes.ContainsByPredicate([](const FRL5ResidencyTask::FClaimedMesh& Each) { return Each.Capture->CookedNames.IsValid(); }))
		{
			FirstUse.RecordKey = RecordKeyOf(Locked, Composition);
		}
		FirstUse.Records.Reset(FirstUse.Meshes.Num());
		bool bEveryRecord = FirstUse.Meshes.Num() > 0;
		for (const FRL5ResidencyTask::FClaimedMesh& Each : FirstUse.Meshes)
		{
			bEveryRecord &= FirstUse.Records.Add_GetRef(RecordOf(*Each.Capture, FirstUse.RecordKey)).HasValue();
		}
		FirstUse.bReadsNames = FirstUse.bImageHoldsNames && !bEveryRecord;
	}
}

TUniquePtr<const n2io::ImageFilter> FRL5ResidencyTask::MakeRigUnits(const IDNA3ImageExtension* Extension, const FDNA3LockedImage& Locked, const FRL5Configuration& Configuration, rl5::UnitRepresentation Representation, bool bReadsNames)
{
	return MakeUnique<UE::RL5Module::Private::FRigUnits>(Extension, Locked, Configuration, TArray<FRL5SharedRig::FFragmentLODs>(), FRL5RigLOD{0}, Representation, TOptional<FRL5RigLOD>(), bReadsNames);
}

FRL5ResidencyTask::FRL5ResidencyTask(EIssue InIssue)
	: Issue(InIssue)
{
}

uint64 FRL5ResidencyTask::ResidentSizeOf(const FDNA3LockedImage& Locked)
{
	uint64 Size = 0;
	for (const dna3::Fragment* Fragment : Locked.GetDNA().fragments())
	{
		Size += Fragment->residentSize();
	}
	return Size;
}

void FRL5ResidencyTask::Launch(FDNA3FetchLock&& Locked, EFetch Fetched, TOptional<FFirstUse>&& FirstUse, TOptional<FRL5Arrival>&& Arrival, const FRL5Configuration& Configuration)
{
	check(IsInGameThread() && !IsInFlight());
	TaskInFlight = Arrival.IsSet() ? ETask::Arrival : FirstUse.IsSet() ? ETask::FirstUse : ETask::Unload;
	FTaskResult Handed;
	Handed.Locked = MoveTemp(Locked);
	Handed.Extension = FDNA3Module::Get().GetImageExtension();
	Handed.FirstUse = MoveTemp(FirstUse);
	Handed.Arrival = MoveTemp(Arrival);
	bBehindAFetch = Fetched != EFetch::None;
	LaunchCycles = FPlatformTime::Cycles64();
	TOptional<UE::Tasks::FTaskEvent> Held;
	ForTestRecord([&Held](FRecord& Record)
	{
		Held = MoveTemp(Record.LaunchHeld);
		Record.LaunchHeld.Reset();
	});
	if (Fetched == EFetch::None)
	{
		auto Body = [TaskHanded = MoveTemp(Handed), Configuration]() mutable
		{
			return Run(MoveTemp(TaskHanded), Configuration);
		};
		// Background: the frame's parallel animation runs on the foreground workers.
		Task = Held.IsSet()
			? UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Body), UE::Tasks::Prerequisites(Held.GetValue()), UE::Tasks::ETaskPriority::BackgroundNormal)
			: UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Body), UE::Tasks::ETaskPriority::BackgroundNormal);
		return;
	}
	// Triggered by the fetch's landing: on the dispatcher's thread, or inside the issue.
	UE::Tasks::FTaskEvent OnFetched(UE_SOURCE_LOCATION);
	Handed.Locked.ExpectFetch(OnFetched);
	auto IssueBody = [TaskHanded = MoveTemp(Handed), Configuration, OnFetched]() mutable
	{
		return IssueFetch(MoveTemp(TaskHanded), Configuration, MoveTemp(OnFetched));
	};
	const UE::Tasks::EExtendedTaskPriority IssuedOn = Issue == EIssue::OnAWorker ? UE::Tasks::EExtendedTaskPriority::None : UE::Tasks::EExtendedTaskPriority::Inline;
	UE::Tasks::TTask<FTaskResult> Issued = Held.IsSet()
		? UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(IssueBody), UE::Tasks::Prerequisites(Held.GetValue()), UE::Tasks::ETaskPriority::Normal, IssuedOn)
		: UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(IssueBody), UE::Tasks::ETaskPriority::Normal, IssuedOn);
	ForTestRecord([&Issued](FRecord& Record) { Record.LastIssue = Issued; });
	Task = UE::Tasks::Launch(UE_SOURCE_LOCATION, [TaskIssued = Issued, Configuration]() mutable
	{
		// A prerequisite, so its result is read with no wait: a task waiting here would hold a worker, or, with none, wait
		// on the thread that is to run the issue.
		if (!ensureMsgf(TaskIssued.IsCompleted(), TEXT("a residency's task ran ahead of the issue of its fetch")))
		{
			TaskIssued.Wait();
		}
		return Run(MoveTemp(TaskIssued.GetResult()), Configuration);
	}, UE::Tasks::Prerequisites(OnFetched, Issued), UE::Tasks::ETaskPriority::BackgroundNormal);
}

bool FRL5ResidencyTask::IsInFlight() const
{
	return Task.IsValid();
}

bool FRL5ResidencyTask::IsComplete() const
{
	return Task.IsValid() && Task.IsCompleted();
}

FRL5ResidencyTask::ETask FRL5ResidencyTask::GetTaskInFlight() const
{
	return TaskInFlight;
}

const FRL5ResidencyTask::FTaskResult& FRL5ResidencyTask::GetResult()
{
	check(IsComplete());
	return Task.GetResult();
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::Take()
{
	check(IsComplete());
	FTaskResult Taken = MoveTemp(Task.GetResult());
	Task = UE::Tasks::TTask<FTaskResult>();
	return Taken;
}

UE::Tasks::TTask<FRL5ResidencyTask::FTaskResult> FRL5ResidencyTask::HandOff()
{
	UE::Tasks::TTask<FTaskResult> InFlight = MoveTemp(Task);
	Task = UE::Tasks::TTask<FTaskResult>();
	return InFlight;
}

void FRL5ResidencyTask::Wait()
{
	if (IsInFlight())
	{
		const bool bOnTheGameThread = IsInGameThread();
		ForTestRecord([bOnTheGameThread](FRecord& Record) { Record.NumTaskWaitsOnTheGameThread += bOnTheGameThread ? 1u : 0u; });
		Task.Wait();
	}
}

uint64 FRL5ResidencyTask::GetLaunchCycles() const
{
	return LaunchCycles;
}

bool FRL5ResidencyTask::IsBehindAFetch() const
{
	return bBehindAFetch;
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::IssueFetch(FTaskResult&& Handed, const FRL5Configuration& Configuration, UE::Tasks::FTaskEvent OnFetched)
{
	using namespace UE::RL5Module::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5ResidencyTask::IssueFetch);
	FTaskResult Issued = MoveTemp(Handed);
	// Timed to the return by hand: a scope's end would land behind the move of the result out.
	const uint64 StartCycles = FPlatformTime::Cycles64();
	double FilterSeconds = 0.0;
	if (Issued.Arrival.IsSet())
	{
		// A rig was made from a paired window: its fragments' LODs pair every member. What the rig holds from its first LOD
		// on is not fetched again.
		const uint64 FilterCycles = FPlatformTime::Cycles64();
		const FRigUnits RigUnits(Issued.Extension, Issued.Locked, Configuration, Issued.Arrival->Rig->GetFragmentLODs(), Issued.Arrival->FirstLOD, Issued.Arrival->Representation, Issued.Arrival->EndLOD, Issued.Arrival->bReadsNames);
		FilterSeconds = SecondsSince(FilterCycles);
		FetchCounted(Issued, RigUnits, MoveTemp(OnFetched));
	}
	else
	{
		FFirstUse& FirstUse = Issued.FirstUse.GetValue();
		const uint64 FilterCycles = FPlatformTime::Cycles64();
		FirstUse.FragmentLODs = FragmentLODsOf(Issued.Locked, Configuration.Composition, FirstUse.LODLimit);
		Issued.ForTestRecord([](FTaskRecord& Record) { ++Record.NumFragmentLODsMade; });
		ReadRecords(FirstUse, Issued.Locked, Configuration.Composition);
		const FRigUnits RigUnits(Issued.Extension, Issued.Locked, Configuration, FirstUse.FragmentLODs, FirstUse.FirstLOD, FirstUse.Representation, TOptional<FRL5RigLOD>(), FirstUse.bReadsNames);
		FilterSeconds = SecondsSince(FilterCycles);
		FetchCounted(Issued, RigUnits, MoveTemp(OnFetched));
	}
	const bool bOffTheGameThread = !IsInGameThread();
	Issued.ForTestRecord([StartCycles, FilterSeconds, bOffTheGameThread](FTaskRecord& Record)
	{
		Record.IssueSeconds = SecondsSince(StartCycles);
		Record.FilterSeconds = FilterSeconds;
		Record.bIssuedOffTheGameThread = bOffTheGameThread;
	});
	return Issued;
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::Run(FTaskResult&& Handed, const FRL5Configuration& Configuration)
{
	using namespace UE::RL5Module::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5ResidencyTask::Run);
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyTaskTime);
	FTaskResult Result = MoveTemp(Handed);
	// Timed to the return by hand: a scope's end would land behind the move of the result out.
	Result.StartCycles = FPlatformTime::Cycles64();
	TOptional<FFirstUse> FirstUse = MoveTemp(Result.FirstUse);
	TOptional<FRL5Arrival> Arrival = MoveTemp(Result.Arrival);
	Result.FirstUse.Reset();
	Result.Arrival.Reset();
	// The fetch this task was launched behind has landed: its answers come here, on the thread owning the image now.
	{
		TOptional<FStepSeconds> Timed;
		Result.ForTestRecord([&Timed](FTaskRecord& Record) { Timed.Emplace(Record.CommitSeconds); });
		Result.Fetched = Result.Locked.Commit();
	}
	if (Result.Fetched != n2io::ReadResult::Status::Done)
	{
		Result.FirstUse = MoveTemp(FirstUse);
		Result.Arrival = MoveTemp(Arrival);
	}
	else if (Arrival.IsSet())
	{
		Result = RunArrival(MoveTemp(Result), MoveTemp(Arrival.GetValue()), Configuration);
	}
	else if (FirstUse.IsSet())
	{
		Result = RunFirstUse(MoveTemp(Result), MoveTemp(FirstUse.GetValue()), Configuration);
	}
	else
	{
		Result = RunUnload(MoveTemp(Result));
	}
	const uint64 StartCycles = Result.StartCycles;
	Result.ForTestRecord([StartCycles](FTaskRecord& Record) { Record.TaskSeconds = SecondsSince(StartCycles); });
	return Result;
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::RunArrival(FTaskResult&& Result, FRL5Arrival&& Arrival, const FRL5Configuration& Configuration)
{
	using namespace UE::RL5Module::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5ResidencyTask::RunArrival);
	FTaskResult Ran = MoveTemp(Result);
	switch (Arrival.Pass)
	{
	case FRL5Arrival::EPass::Gate:
	{
		SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyArrivalGateTime);
		const FRigUnits RigUnits(Ran.Extension, Ran.Locked, Configuration, Arrival.Rig->GetFragmentLODs(), Arrival.FirstLOD, Arrival.Representation, Arrival.EndLOD, Arrival.bReadsNames);
		Ran.ImageResult = Ran.Locked.Validate(dna3::ValidationTier::UnitLayout, &RigUnits);
		if (Ran.ImageResult)
		{
			Arrival.NameUnits(Ran.Locked);
		}
		break;
	}
	case FRL5Arrival::EPass::Compile:
		Arrival.Compile(Ran.Locked);
		ReadArrivalNames(Ran, Arrival, Configuration);
		Arrival.Link();
		break;
	case FRL5Arrival::EPass::Link:
		Arrival.Link();
		break;
	case FRL5Arrival::EPass::Map:
		// Where bReadsNames (FRL5Residency::LaunchMapPass), behind a fetch of a streamed image's names' units of the rig's
		// window, gated as pass Gate gates an arrival's: the names read ahead of the map.
		if (Arrival.bReadsNames && Ran.Locked.IsStreamed())
		{
			const FRigUnits RigUnits(Ran.Extension, Ran.Locked, Configuration, Arrival.Rig->GetFragmentLODs(), Arrival.FirstLOD, Arrival.Representation, Arrival.EndLOD, true);
			Ran.ImageResult = Ran.Locked.Validate(dna3::ValidationTier::UnitLayout, &RigUnits);
		}
		if (!Ran.ImageResult)
		{
			break;
		}
		ReadArrivalNames(Ran, Arrival, Configuration);
		Arrival.Map();
		break;
	}
	Ran.Arrival = MoveTemp(Arrival);
	return Ran;
}

void FRL5ResidencyTask::ReadArrivalNames(FTaskResult& Ran, FRL5Arrival& Arrival, const FRL5Configuration& Configuration)
{
	if (!Arrival.bReadsNames)
	{
		return;
	}
	TOptional<UE::RL5Module::Private::FStepSeconds> Timed;
	Ran.ForTestRecord([&Timed](FTaskRecord& Record) { Timed.Emplace(Record.NamesSeconds); });
	const bool bNamesRead = Arrival.ReadNames(Ran.Locked, Configuration.Composition);
	Ran.ForTestRecord([bNamesRead](FTaskRecord& Record) { Record.NumNamesReads += bNamesRead ? 1u : 0u; });
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::RunFirstUse(FTaskResult&& Result, FFirstUse&& FirstUse, const FRL5Configuration& Configuration)
{
	using namespace UE::RL5Module::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5ResidencyTask::RunFirstUse);
	FTaskResult Ran = MoveTemp(Result);
	// A whole image passed the gate where its asset handed it out.
	if (Ran.Locked.IsStreamed())
	{
		TOptional<FStepSeconds> Timed;
		Ran.ForTestRecord([&Timed](FTaskRecord& Record) { Timed.Emplace(Record.UnitLayoutSeconds); });
		const FRigUnits RigUnits(Ran.Extension, Ran.Locked, Configuration, FirstUse.FragmentLODs, FirstUse.FirstLOD, FirstUse.Representation, TOptional<FRL5RigLOD>(), FirstUse.bReadsNames);
		Ran.ImageResult = Ran.Locked.Validate(dna3::ValidationTier::UnitLayout, &RigUnits);
	}
	else
	{
		// A whole image is fetched by none: its records are read here.
		ReadRecords(FirstUse, Ran.Locked, Configuration.Composition);
	}
	if (Ran.ImageResult)
	{
		// The key a holder added later is parsed under, on the task.
		if (!FirstUse.RecordKey.IsSet())
		{
			FirstUse.RecordKey = RecordKeyOf(Ran.Locked, Configuration.Composition);
		}
		TFunction<void(double, double)> OnTimed;
		Ran.ForTestRecord([&OnTimed](FTaskRecord& Record)
		{
			OnTimed = [&Record](double CreateSeconds, double NamesSeconds)
			{
				Record.CreateSeconds += CreateSeconds;
				Record.NamesSeconds += NamesSeconds;
			};
		});
		TValueOrError<TSharedRef<FRL5SharedRig>, rl5::Result> Made = FRL5SharedRig::Create(Ran.Locked, Configuration, FirstUse.FirstLOD, MoveTemp(FirstUse.FragmentLODs), &FirstUse.LODLimit, MoveTemp(OnTimed), FirstUse.bReadsNames, FirstUse.RecordKey);
		Ran.ForTestRecord([&Made](FTaskRecord& Record) { Record.NumNamesReads += Made.HasValue() && Made.GetValue()->GetNames() != nullptr ? 1u : 0u; });
		if (Made.HasValue())
		{
			Ran.Rig = Made.StealValue();
		}
		else
		{
			Ran.RigResult = Made.StealError();
		}
	}
	if (Ran.Rig.IsValid())
	{
		TOptional<FStepSeconds> Timed;
		Ran.ForTestRecord([&Timed](FTaskRecord& Record) { Timed.Emplace(Record.MappingsSeconds); });
		const FRL5RigLogic& RigLogic = Ran.Rig->GetRigLogic();
		const FRL5RigNames* RigNames = Ran.Rig->GetNames();
		// A mesh with no record under a rig that read no names is mapped by none.
		for (int32 Index = 0; Index < FirstUse.Meshes.Num(); ++Index)
		{
			const FRL5MeshCapture& Capture = *FirstUse.Meshes[Index].Capture;
			const FRL5RecordVerdict& Record = FirstUse.Records[Index];
			FirstUse.Mappings.Add(Record.HasValue() ? FRL5MeshMapping::Create(RigLogic, *RigLogic.GetLibraryRig().plan(), *Record.GetValue(), Capture, Ran.Rig->GetFirstLOD()).ToSharedPtr()
				: RigNames != nullptr ? FRL5MeshMapping::Create(RigLogic, *RigLogic.GetLibraryRig().plan(), FRL5MeshNames::Resolve(*RigNames, Capture), Capture, Ran.Rig->GetFirstLOD()).ToSharedPtr()
				: TSharedPtr<const FRL5MeshMapping>());
		}
	}
	Ran.FirstUse = MoveTemp(FirstUse);
	return Ran;
}

FRL5ResidencyTask::FTaskResult FRL5ResidencyTask::RunUnload(FTaskResult&& Result)
{
	using namespace UE::RL5Module::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5ResidencyTask::RunUnload);
	// The locked image moved into this task, so the thread it runs on is the one owner of the streaming fragments DNA3
	// lets evict.
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyUnloadTime);
	FTaskResult Ran = MoveTemp(Result);
	const FUnloadedUnits UnloadedUnits{};
	uint64 ResidentAhead = 0;
	Ran.ForTestRecord([&Ran, &ResidentAhead](FTaskRecord&) { ResidentAhead = ResidentSizeOf(Ran.Locked); });
	Ran.Locked.Unload(&UnloadedUnits);
	Ran.bUnloaded = true;
	// The locked image is held from the first count to the second, so the unload alone changes the resident bytes.
	Ran.ForTestRecord([&Ran, ResidentAhead](FTaskRecord& Record) { Record.NumBytesUnloaded = ResidentAhead - ResidentSizeOf(Ran.Locked); });
	return Ran;
}
