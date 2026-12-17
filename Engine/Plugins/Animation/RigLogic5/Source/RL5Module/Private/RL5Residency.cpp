// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5Residency.h"

#include "Algo/Count.h"
#include "DNA3Asset.h"
#include "DNA3ImageBulkData.h"
#include "DNA3Module.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "Logging/MessageLog.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/AssertionMacros.h"
#include "Misc/UObjectToken.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RL5MeshMapping.h"
#include "RL5MeshNames.h"
#include "RL5Module.h"
#include "RL5Release.h"
#include "RL5Result.h"
#include "RL5RigLogic.h"
#include "RL5StepSeconds.h"
#include "Stats/Stats.h"
#include "UObject/SoftObjectPath.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <n2io/Filter.h>
#include <riglogic5/riglogic/RigLogic.h>

// The states and moves. Idle: nothing of the residency's in flight; a move launches one task through a locked image, or
// none while the image answers none (a fetch whose locked image ended, another residency's lock) and waits for it.
// Reading: the task in flight holds the image's one locked image until the take on the game thread: behind its fetch,
// whose reads it commits first, the unit layout gate over the units fetched, then the rig, its names unless every mesh
// told ahead of it maps by its cooked record, and the mappings; a pass of an arrival; or an unload alone. One move per Advance; a take leaves the residency Idle. A first use changes no standing
// rig, so its ended task is taken by the first KeepAlive or Advance that finds it ended, and the Bind behind that
// KeepAlive binds the rig in the same frame: one frame end from the ask to the first evaluation, the launch's; the
// unload behind the take and the pass Map of a mesh told while the task was out are the first Advance's behind it.
// A streamed image with no rig is fetched, once whatever the number of nodes, for the window the finest LOD in use is
// evaluated from: its LOD and every coarser one, each fragment from the own LOD they evaluate it at. Behind the take
// the units are unloaded - or, while a finer LOD is in use, behind its arrival's - but the Required units, which no unload
// drops. A LOD in use finer than the rig's first LOD fetches what the window from it adds to the rig's - the units at the
// LODs it adds and, where the rig reads its names, the units they are read from over the whole window -, issued at the
// KeepAlive that tells it
// where the residency is Idle, else at the frame end that finds it due, and the units arrive into the same rig: gated
// behind the fetch, reserved, compiled, amended into the arrival's plan and linked, every live holder mapped anew, then
// scheduled and published - each pass on the task, each change of the rig (reserve, schedule, retire) at a frame end:
// two frame ends from the ask to the publish, three where a compile not resident is asked again. An arrival issued
// publishes, whatever is in use at its take.
// No unload is launched while a LOD in use is finer than the rig's first LOD. The eviction delay decides the fetches, the
// unloads, the retires and the rig's eviction, never what a fetch began. The rig stands while a LOD is in use and while
// anything but the residency holds it; it is evicted the eviction delay behind the last Advance that found a LOD in use,
// once taken or no asker lives, and fetched for again as the first time. A fetch that did not bring its units leaves no
// rig, or the rig at the LODs it had, one warning for the misses in a row, and is issued again the retry delay behind
// the miss while a LOD is in use. A rig the library refused and an arrival refused outlast the eviction: one error line,
// not fetched again. A whole image's first KeepAlive launches its task, and nothing of it is unloaded. A holder no
// record maps under a rig that read no names has them read once, by a pass Map behind a fetch of the names' units of
// the rig's window, where the image holds them; else it is not driven.

DECLARE_CYCLE_STAT(TEXT("Residency Arrival Schedule Time"), STAT_RigLogic5_ResidencyArrivalScheduleTime, STATGROUP_RigLogic5);
// The last task behind a fetch taken: from its launch to its start on its worker, the fetch's reads and the wait for a worker behind them.
DECLARE_FLOAT_ACCUMULATOR_STAT(TEXT("Residency Fetch Wait Seconds"), STAT_RigLogic5_ResidencyFetchWaitSeconds, STATGROUP_RigLogic5);

namespace UE::RL5Module::Private
{
	static TAutoConsoleVariable<float> CVarResidencyEvictionDelay(
		TEXT("a.RigLogic5.ResidencyEvictionDelay"),
		2.0f,
		TEXT("Seconds a mesh LOD stays in use behind the last frame a RigLogic 5 node's update told it in: a LOD in use keeps its units and is fetched for; one out of use starts no fetch.\n")
		TEXT("In use means updated, not evaluated: a component evaluated and not updated tells nothing; one updated and not drawn keeps its LOD.\n")
		TEXT("A rig no LOD is in use for is evicted that long behind the last frame one was, once nothing holds it and a node has taken it or no component that asked for it lives.\n")
		TEXT("Under WhenUnused, the LODs finer than every LOD in use are retired at a frame's end and fetched again at the next update that tells them: a component updated less often than this, or a hitch longer than it, retires and brings back its finer LODs.\n")
		TEXT("0 or less: a LOD is in use through the frames it is told in alone; under WhenUnused a LOD is retired at a frame's end it is not told in and fetched again at the next update.\n")
		TEXT("Overrides the project setting RigLogic 5 > Residency > Residency Eviction Delay."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarResidencyRetryDelay(
		TEXT("a.RigLogic5.ResidencyRetryDelay"),
		5.0f,
		TEXT("Seconds behind a fetch that did not bring every unit it asked of a streamed DNA3 image before it is issued again, while a LOD of the rig is in use.\n")
		TEXT("0: never.\n")
		TEXT("Overrides the project setting RigLogic 5 > Residency > Residency Retry Delay."),
		ECVF_Default);

	// Of the units a rig whose names are read asks (FRL5ResidencyTask::MakeRigUnits, the cook's filter of a Compiled
	// layout), those the names are read from: a fragment the rig evaluates at no LOD asks none, and a Compiled cook keeps
	// no bytes of them.
	struct FRigNamesUnits final : public n2io::ImageFilter
	{
		explicit FRigNamesUnits(TUniquePtr<const n2io::ImageFilter>&& InRigUnits)
			: RigUnits(MoveTemp(InRigUnits))
			, RigNames(RigNamesUnitTypes, UE_ARRAY_COUNT(RigNamesUnitTypes))
		{
		}

		virtual bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override
		{
			return RigNames.holdsType(unit.type) && RigUnits->isUnitNeeded(unit, context);
		}

		virtual bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override
		{
			return RigNames.holdsType(range.type) && RigUnits->isUnitRangeNeeded(range, context);
		}

		const TUniquePtr<const n2io::ImageFilter> RigUnits;
		const n2io::UnitTypeFilter RigNames;
	};
}

TOptional<FRL5ResidencyStats> UE::RL5Module::GetResidencyStats(const UDNA3Asset& Asset)
{
	check(IsInGameThread());
	const URL5SharedRigs* Rigs = GEngine != nullptr ? GEngine->GetEngineSubsystem<URL5SharedRigs>() : nullptr;
	const FRL5Residency* Residency = Rigs != nullptr ? Rigs->FindResidency(Asset) : nullptr;
	return Residency != nullptr ? TOptional<FRL5ResidencyStats>(Residency->GetStats()) : TOptional<FRL5ResidencyStats>();
}

float FRL5Residency::GetEvictionDelaySeconds()
{
	return UE::RL5Module::Private::CVarResidencyEvictionDelay.GetValueOnGameThread();
}

TSharedRef<FRL5Residency> FRL5Residency::Create(const TSharedRef<FDNA3Image>& Image, const FRL5Configuration& Configuration, EDNA3ResidencyPolicy Policy, EDNA3EvictionPolicy Eviction, rl5::UnitRepresentation Representation, const FString& Name, const FDNA3LODLimit* LODLimit)
{
	return MakeShareable(new FRL5Residency(Image, Configuration, Policy, Eviction, Representation, Name, LODLimit != nullptr ? *LODLimit : FDNA3LODLimit()));
}

FRL5Residency::FRL5Residency(const TSharedRef<FDNA3Image>& InImage, const FRL5Configuration& InConfiguration, EDNA3ResidencyPolicy InPolicy, EDNA3EvictionPolicy InEviction, rl5::UnitRepresentation InRepresentation, const FString& InName, const FDNA3LODLimit& InLODLimit)
	: Image(InImage)
	, Configuration(InConfiguration)
	, Policy(InPolicy)
	, Eviction(InEviction)
	, Representation(InRepresentation)
	, Name(InName)
	, LODLimit(InLODLimit)
	, Task(FPlatformProperties::RequiresCookedData() ? FRL5ResidencyTask::EIssue::OnAWorker : FRL5ResidencyTask::EIssue::Inline)
{
	// Choosing Eager in the editor sets the asset's eviction to Never and the console variables bring none beside it, so
	// the pair is one stored past both: a defect, reported, and evicting Never.
	if (!ensureMsgf(InPolicy != EDNA3ResidencyPolicy::Eager || InEviction == EDNA3EvictionPolicy::Never,
		TEXT("%s: an Eager residency is asked to evict WhenUnused; it evicts Never"), *InName))
	{
		Eviction = EDNA3EvictionPolicy::Never;
	}
}

FRL5Residency::~FRL5Residency()
{
	if (Task.IsInFlight() && !Task.IsComplete())
	{
		// A game thread task, which the scheduler queues to that thread once the task completes and never runs on the
		// thread whose completion unlocks it. The rest of the result, its arrival's reservations ahead of its rig, ends
		// on the release's worker, behind the residency's own reference to the rig. URL5SharedRigs never ends a residency
		// so: it keeps one until its task is taken.
		const UE::Tasks::TTask<FTaskResult> InFlight = Task.HandOff();
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Handed = InFlight]() mutable
		{
			FTaskResult Ended = MoveTemp(Handed.GetResult());
			{
				const FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = MoveTemp(Ended.Locked);
			}
			ReleaseOnAWorker(MoveTemp(Ended));
		}, UE::Tasks::Prerequisites(InFlight), UE::Tasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	}
	// The subsystem takes a task's result ahead of the residency's end, an arrival's under a frame's end.
	ensure(!(Task.IsComplete() && Task.GetResult().Arrival.IsSet()));
	ReleaseCompletedTask(nullptr);
	if (Rig.IsValid())
	{
		ReleaseOnAWorker(MoveTemp(Rig));
	}
}

TSharedRef<const FDNA3Image> FRL5Residency::GetImage() const
{
	return Image;
}

n2io::PersistentId FRL5Residency::GetComposition() const
{
	return Configuration.Composition;
}

const FString& FRL5Residency::GetName() const
{
	return Name;
}

EDNA3ResidencyPolicy FRL5Residency::GetPolicy() const
{
	return Policy;
}

EDNA3EvictionPolicy FRL5Residency::GetEviction() const
{
	return Eviction;
}

rl5::UnitRepresentation FRL5Residency::GetRepresentation() const
{
	return Representation;
}

TOptional<FRL5MeshLOD> FRL5Residency::GetFinestMeshLODInUse() const
{
	return KeptAlive.GetFinest();
}

static_assert(static_cast<uint8>(ERL5UnitRepresentation::Compiled) == static_cast<uint8>(rl5::UnitRepresentation::Compiled));
static_assert(static_cast<uint8>(ERL5UnitRepresentation::Source) == static_cast<uint8>(rl5::UnitRepresentation::Source));

FRL5ResidencyStats FRL5Residency::GetStats() const
{
	check(IsInGameThread());
	FRL5ResidencyStats Stats;
	Stats.AssetPath = Name;
	Stats.ResidencyPolicy = Policy;
	Stats.EvictionPolicy = Eviction;
	Stats.Representation = static_cast<ERL5UnitRepresentation>(Representation);
	const TOptional<FRL5MeshLOD> Finest = KeptAlive.GetFinest();
	Stats.MinMeshLODInUse = Finest.IsSet() ? Finest->Value : INDEX_NONE;
	if (Rig.IsValid())
	{
		Stats.FirstResidentRigLOD = static_cast<int32>(Rig->GetFirstLOD().Value);
		Stats.NumRigLODs = static_cast<int32>(Rig->GetRigLogic().GetLibraryRig().lods().length());
	}
	Stats.bTaskInFlight = Task.IsInFlight();
	Stats.bFetchInFlight = Image->HasFetchInFlight();
	return Stats;
}

FRL5RigResult FRL5Residency::GetRig() const
{
	return FRL5RigResult{Rig, RigResult, Fetch.Status};
}

FRL5RigResult FRL5Residency::TakeRig()
{
	check(IsInGameThread());
	FRL5RigResult Taken = GetRig();
	bRigTaken = bRigTaken || Taken.Rig.IsValid();
	return Taken;
}

bool FRL5Residency::IsRigHeld() const
{
	return Rig.IsValid() && !Rig.IsUnique();
}

uint32 FRL5Residency::GetBindGeneration() const
{
	return BindGeneration;
}

void FRL5Residency::AdvanceBindGeneration()
{
	check(IsInGameThread());
	++BindGeneration;
}

void FRL5Residency::RefuseRig(const rl5::Result& Refused)
{
	check(IsInGameThread());
	RigResult = Refused;
	Fetch.Status = ERL5ImageFetch::Resident;
	++BindGeneration;
	UE_LOGF(LogRL5, Error, "%ls: the rig was refused: %ls", *Name, *UE::RL5Module::Private::DescribeCompiledOnlyRefusal(RigResult));
}

bool FRL5Residency::Advance(double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5Residency::Advance);
	check(IsInGameThread());
	TOptional<UE::RL5Module::Private::FStepSeconds> Timed;
	ForTestRecord([&Timed](FStepRecord& Record) { Timed.Emplace(Record.AdvanceSeconds, &Record.LongestAdvanceSeconds); });
	KeptAlive.Sample(NowSeconds, static_cast<double>(GetEvictionDelaySeconds()));
	bool bTaken = false;
	if (Task.IsInFlight())
	{
		// A task that unloads alone holds no rig: the rig itself may go meanwhile.
		if (Task.GetTaskInFlight() == ETask::Unload && !KeptAlive.GetFinest().IsSet() && EvictUnusedRig())
		{
			return true;
		}
		bTaken = TakeCompletedTask(NowSeconds, FrameEnd);
		if (!bTaken || Task.IsInFlight())
		{
			return bTaken;
		}
	}
	return AdvanceIdle(NowSeconds, FrameEnd) || bTaken;
}

bool FRL5Residency::AdvanceIdle(double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	using namespace UE::RL5Module::Private;

	const TOptional<FRL5MeshLOD> Finest = KeptAlive.GetFinest();
	const bool bExpired = !Finest.IsSet();
	// Units in flight under a fetch whose locked image ended are that fetch's to bring.
	if (Image->HasFetchInFlight())
	{
		return false;
	}
	const float RetryDelay = CVarResidencyRetryDelay.GetValueOnGameThread();
	const bool bRetryWaits = Fetch.bMissed && (RetryDelay <= 0.0f || NowSeconds - Fetch.MissedSeconds < RetryDelay);
	// The holders are listed behind an AddHolder of one with no mapping alone: a frame's end with none lists nothing.
	if (Rig.IsValid() && Rig->bHolderAddedUnmapped)
	{
		FRL5HolderListing Unmapped = ListLiveHolders(ERL5HolderFilter::Unmapped);
		if (Unmapped.HolderKeys.Num() == 0)
		{
			Rig->bHolderAddedUnmapped = false;
		}
		else if (LaunchMapPass(Image->TryLockToFetch(), Rig->GetFirstLOD(), MoveTemp(Unmapped), bRetryWaits))
		{
			// Every holder unmapped now is in the pass, whose publish maps it; one added behind sets the flag again.
			Rig->bHolderAddedUnmapped = false;
			return true;
		}
		// Not launched, the flag standing: the moves below are not held off by a pass that waits.
	}
	// Decided ahead of the unload, which it holds off: the units the names are read from, which its fetch brings over the
	// whole window, are not read again while resident, and a missed one's units are kept for the fetch behind it.
	if (Rig.IsValid() && IsArrivalDue(Finest) && !bRetryWaits)
	{
		return LaunchArrival(ToRigLOD(Finest.GetValue(), Rig->GetLODLimit()));
	}
	if (IsUnloadDue())
	{
		FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image->TryLockToFetch();
		if (!Locked.IsValid())
		{
			return false;
		}
		LaunchTask(MoveTemp(Locked), EFetch::None, TOptional<FFirstUse>(), TOptional<FRL5ResidencyUpdate>());
		return true;
	}
	if (FrameEnd != nullptr && !bExpired && EvictUnusedLODs(*FrameEnd))
	{
		return true;
	}
	// A refused layout stands: nothing is fetched for it again.
	if (!ImageResult)
	{
		return false;
	}
	if (bExpired && EvictUnusedRig())
	{
		return true;
	}
	// A whole image has nothing to fetch: its KeepAlive launches the task.
	if (!Image->IsStreamed() || bExpired || Fetch.Status == ERL5ImageFetch::Resident || bRetryWaits)
	{
		return false;
	}
	return LaunchFirstUse();
}

const FDNA3LODLimit& FRL5Residency::HoldLODLimit(const FDNA3LockedImage& Locked)
{
	if (!bLODLimitHeld)
	{
		bLODLimitHeld = true;
		const uint32 NumRigLODs = UE::DNA3Module::NumRigLODsOf(Locked.GetDNA(), Configuration.Composition);
		LODLimit = LODLimit.HeldTo(NumRigLODs);
		if (LODLimit.bHeldToTheRig)
		{
			UE_LOGF(LogRL5, Warning, "%ls: its Minimum LOD and Maximum LOD for %hs name no LODs of its rig's 0 to %u in order: LODs %u to %u are evaluated",
				*Name, FPlatformProperties::IniPlatformName(), NumRigLODs == 0u ? 0u : NumRigLODs - 1u, LODLimit.Min, LODLimit.Max);
		}
	}
	return LODLimit;
}

bool FRL5Residency::LaunchFirstUse()
{
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image->TryLockToFetch();
	if (!Locked.IsValid())
	{
		return false;
	}
	// The one rule a holder's fallback follows: an image that holds the names' units of the fragments the rig evaluates
	// reads them for a mesh no record maps. Read from the inline units and the manifest alone.
	bImageHoldsNames = Locked->HoldsBytesOf(MakeUnique<UE::RL5Module::Private::FRigNamesUnits>(FRL5ResidencyTask::MakeRigUnits(FDNA3Module::Get().GetImageExtension(), Locked, Configuration, Representation, true)).Get());
	// Units an earlier fetch brought and no unload dropped are validated with the window's: the rig reads every unit
	// resident. Eager asks the finest LOD the limit evaluates.
	const FDNA3LODLimit& Held = HoldLODLimit(Locked);
	const FRL5MeshLOD AskedLOD = Policy == EDNA3ResidencyPolicy::Eager ? FRL5MeshLOD{0} : KeptAlive.GetFinest().GetValue();
	const FRL5RigLOD Asked = ToRigLOD(AskedLOD, Held);
	Fetch.FirstLOD = Fetch.bFetched ? FRL5RigLOD{FMath::Min(Asked.Value, Fetch.FirstLOD.Value)} : Asked;
	Fetch.bFetched = true;
	FFirstUse FirstUse;
	FirstUse.FirstLOD = Fetch.FirstLOD;
	FirstUse.LODLimit = Held;
	FirstUse.Representation = Representation;
	FirstUse.bImageHoldsNames = bImageHoldsNames;
	FirstUse.Meshes = MoveTemp(ClaimedMeshes);
	LaunchTask(MoveTemp(Locked), EFetch::Window, MoveTemp(FirstUse), TOptional<FRL5ResidencyUpdate>());
	return true;
}

bool FRL5Residency::LaunchArrival(FRL5RigLOD WindowFirstLOD)
{
	check(IsInGameThread());
	if (Task.IsInFlight() || !Rig.IsValid())
	{
		return false;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image->TryLockToFetch();
	if (!Locked.IsValid())
	{
		return false;
	}
	FRL5ResidencyUpdate Arrival;
	Arrival.Rig = Rig;
	Arrival.Pass = FRL5ResidencyUpdate::EPass::Gate;
	Arrival.FirstLOD = WindowFirstLOD;
	Arrival.EndLOD = Rig->GetFirstLOD();
	Arrival.Representation = Representation;
	Arrival.bReadsNames = Rig->GetNames() != nullptr;
	Fetch.FirstLOD = WindowFirstLOD;
	Fetch.bFetched = true;
	LaunchTask(MoveTemp(Locked), EFetch::Window, TOptional<FFirstUse>(), MoveTemp(Arrival));
	return true;
}

void FRL5Residency::LaunchArrivalAt(FRL5MeshLOD MeshLOD)
{
	check(IsInGameThread());
	// Behind a miss the retry delay is the frame end's to weigh; a fetch whose locked image ended brings its units first;
	// a holder added with no mapping has Advance's pass Map ahead of any arrival. A holder the same Bind makes behind this
	// is mapped by the arrival's publish, or by the pass Map of the Advance that takes an arrival that publishes nothing.
	if (Task.IsInFlight() || !Rig.IsValid() || Fetch.bMissed || Image->HasFetchInFlight() || Rig->bHolderAddedUnmapped)
	{
		return;
	}
	if (IsArrivalDue(TOptional<FRL5MeshLOD>(MeshLOD)))
	{
		LaunchArrival(ToRigLOD(MeshLOD, Rig->GetLODLimit()));
	}
}

bool FRL5Residency::IsArrivalDue(TOptional<FRL5MeshLOD> FinestLOD) const
{
	return Rig.IsValid() && Image->IsStreamed() && !bArrivalRefused && FinestLOD.IsSet()
		&& ToRigLOD(FinestLOD.GetValue(), Rig->GetLODLimit()).Value < Rig->GetFirstLOD().Value;
}

bool FRL5Residency::IsUnloadDue() const
{
	// The units fetched since the last unload, by the last Advance's sample: the rig or a refusal stands and no arrival is
	// due - a finer LOD holds them for its arrival's compile -, or no LOD is in use; a miss keeps them until then.
	const TOptional<FRL5MeshLOD> Finest = KeptAlive.GetFinest();
	return Fetch.bFetched && ((Fetch.Status == ERL5ImageFetch::Resident && !IsArrivalDue(Finest)) || !Finest.IsSet());
}

bool FRL5Residency::EvictUnusedRig()
{
	// Drops the rig itself - its reference to the release's worker, the fetch Pending - and unloads no unit.
	if (!Rig.IsValid() || IsRigHeld() || (!bRigTaken && KeptAlive.HasLiveComponent()))
	{
		return false;
	}
	ReleaseOnAWorker(MoveTemp(Rig));
	Fetch.Status = ERL5ImageFetch::Pending;
	++BindGeneration;
	KeptAlive.EmptyComponents();
	// An arrival's miss ends with the rig.
	Fetch.bMissed = false;
	Fetch.bMissLogged = false;
	UE_LOGF(LogRL5, Log, "%ls: the rig was released: no LOD of it is in use", *Name);
	return true;
}

void FRL5Residency::KeepAlive(TOptional<FRL5MeshLOD> MeshLOD, USkeletalMeshComponent* Component, const USkeletalMesh* Mesh)
{
	check(IsInGameThread());
	// Ahead of the claim and of the tell's early return: the take hangs on no node's order in the frame.
	if (Task.IsInFlight() && Task.GetTaskInFlight() == ETask::FirstUse && Task.IsComplete())
	{
		TakeCompletedTask(FPlatformTime::Seconds(), nullptr);
	}
	// A mesh told ahead of the rig, its first use's task out included, is the take's to hold; one whose rig is made, or
	// whose task out is another's, is mapped by the pass behind its node's bind.
	if (Mesh != nullptr && !Rig.IsValid() && (!Task.IsInFlight() || Task.GetTaskInFlight() == ETask::FirstUse) && Fetch.Status != ERL5ImageFetch::Resident
		&& !ClaimedMeshes.ContainsByPredicate([Mesh](const FClaimedMesh& Each) { return Each.Mesh.Get() == Mesh; }))
	{
		ClaimedMeshes.Add(FClaimedMesh{Mesh, FRL5MeshCapture::Read(*Mesh)});
	}
	// No LOD told launches nothing: no first use, arrival or whole image's task is made for a LOD not known to be in use.
	if (!KeptAlive.Tell(MeshLOD, Component))
	{
		return;
	}
	const FRL5MeshLOD Told{FMath::Max(MeshLOD->Value, 0)};
	const TOptional<FRL5MeshLOD> Finest = KeptAlive.GetFinest();
	if (!Finest.IsSet() || Told.Value < Finest->Value)
	{
		LaunchArrivalAt(Told);
	}
	LaunchWholeImagesTask();
}

void FRL5Residency::OnEndFrame(double NowSeconds)
{
	KeptAlive.OnEndFrame(NowSeconds);
}

void FRL5Residency::WaitForTask()
{
	Task.Wait();
}

bool FRL5Residency::JoinEvaluations()
{
	return KeptAlive.JoinEvaluations([this](uint32 NumJoined) { ForTestRecord([NumJoined](FStepRecord& Record) { Record.NumComponentsJoined += NumJoined; }); });
}

bool FRL5Residency::HasTaskInFlight() const
{
	return Task.IsInFlight();
}

bool FRL5Residency::HasFirstUseInFlight() const
{
	return Task.IsInFlight() && Task.GetTaskInFlight() == ETask::FirstUse;
}

bool FRL5Residency::IsTaskComplete() const
{
	return Task.IsComplete();
}

uint64 FRL5Residency::GetResidentSize() const
{
	return Image->GetResidentSize();
}

void FRL5Residency::RecordResidentSize()
{
	check(IsInGameThread());
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> Locked = Image->TryLock();
	if (Locked.IsValid())
	{
		CountResidentSize(Locked);
	}
}

void FRL5Residency::Purge()
{
	// A holder's key is a weak pointer since a collected mesh's address may be reused: a collection that pruned no holder
	// changes nothing a Bind finds.
	if (Rig.IsValid() && Rig->Purge())
	{
		++BindGeneration;
	}
	ClaimedMeshes.RemoveAll([](const FClaimedMesh& Each) { return !Each.Mesh.IsValid(); });
	// Pruned alone: the hold of bRigTaken ends with its askers' lives, never at the collector's call.
	KeptAlive.PruneComponents();
}

void FRL5Residency::LaunchWholeImagesTask()
{
	if (!Image->IsStreamed() && !Task.IsInFlight() && Fetch.Status != ERL5ImageFetch::Resident)
	{
		FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image->TryLockToFetch();
		FFirstUse FirstUse;
		FirstUse.LODLimit = Locked.IsValid() ? HoldLODLimit(Locked) : LODLimit;
		FirstUse.Representation = Representation;
		FirstUse.Meshes = MoveTemp(ClaimedMeshes);
		LaunchTask(MoveTemp(Locked), EFetch::None, MoveTemp(FirstUse), TOptional<FRL5ResidencyUpdate>());
	}
}

void FRL5Residency::LaunchTask(FDNA3ImageLock<UE::DNA3Module::FMutableResidency>&& Locked, EFetch Fetched, TOptional<FFirstUse>&& FirstUse, TOptional<FRL5ResidencyUpdate>&& Arrival)
{
	ForTestRecord([Fetched](FStepRecord& Record) { Record.NumFetches += Fetched != EFetch::None ? 1u : 0u; });
	Task.Launch(MoveTemp(Locked), Fetched, MoveTemp(FirstUse), MoveTemp(Arrival), Configuration);
}

bool FRL5Residency::EvictUnusedLODs(const FRL5FrameEnd& FrameEnd)
{
	// Under WhenUnused, Idle with the rig standing: the rig's units of the LODs finer than the finest in use are retired
	// here and pass Link launched over an empty plan from that LOD, whose publish moves the rig's first LOD coarser. A
	// refused arrival would never bring them again; a whole image has no arrival.
	check(IsInGameThread());
	const TOptional<FRL5MeshLOD> Finest = KeptAlive.GetFinest();
	if (Eviction != EDNA3EvictionPolicy::WhenUnused || Task.IsInFlight() || !Rig.IsValid() || !Image->IsStreamed() || bArrivalRefused || !Finest.IsSet())
	{
		return false;
	}
	const FRL5RigLOD KeptRigLOD = ToRigLOD(Finest.GetValue(), Rig->GetLODLimit());
	if (KeptRigLOD.Value <= Rig->GetFirstLOD().Value)
	{
		return false;
	}
	if (JoinEvaluations())
	{
		return true;
	}
	FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = Image->TryLockToFetch();
	if (!Locked.IsValid())
	{
		return false;
	}
	FRL5ResidencyUpdate Arrival;
	Arrival.Holders = ListLiveHolders(ERL5HolderFilter::Live);
	Arrival.Rig = Rig;
	Arrival.FirstLOD = Rig->GetFirstLOD();
	Arrival.EndLOD = KeptRigLOD;
	Arrival.ListUnitIds(Locked, Configuration.Composition);
	Arrival.RetireIds(Rig->GetRigLogic(FrameEnd));
	Arrival.Reservations.Empty();
	Arrival.FirstLOD = KeptRigLOD;
	Arrival.Pass = FRL5ResidencyUpdate::EPass::Link;
	Arrival.Plan = pma::makeScoped<rl5::EvaluationPlan>(Locked->GetMemoryResources()->Get(EDNA3MemoryCategory::Rig));
	LaunchTask(MoveTemp(Locked), EFetch::None, TOptional<FFirstUse>(), MoveTemp(Arrival));
	return true;
}

bool FRL5Residency::LaunchMapPass(FDNA3ImageLock<UE::DNA3Module::FMutableResidency>&& Locked, FRL5RigLOD FirstLOD, FRL5HolderListing&& Holders, bool bRetryWaits)
{
	check(IsInGameThread());
	if (Task.IsInFlight() || !Rig.IsValid() || !Locked.IsValid())
	{
		return false;
	}
	// Once for the rig's life: the rig's names, set at this pass's publish, are read anew by every arrival behind it.
	const bool bReadsNames = Rig->GetNames() == nullptr && bImageHoldsNames && !bArrivalRefused
		&& Holders.Records.ContainsByPredicate([](const TOptional<FRL5RecordVerdict>& Record) { return Record.IsSet() && Record->HasError(); });
	// A fetch waits for a LOD in use and for the retry delay behind a miss.
	if (bReadsNames && (bRetryWaits || !KeptAlive.GetFinest().IsSet()))
	{
		return false;
	}
	FRL5ResidencyUpdate Listed;
	Listed.Holders = MoveTemp(Holders);
	Listed.Rig = Rig;
	Listed.Pass = FRL5ResidencyUpdate::EPass::Map;
	Listed.FirstLOD = FRL5RigLOD{FMath::Min(FirstLOD.Value, Rig->GetRigLogic().GetLibraryRig().lods().last)};
	Listed.bReadsNames = bReadsNames;
	// The window is the rig's own, so the fetch asks its names' units and no other.
	Listed.EndLOD = Listed.FirstLOD;
	Listed.Representation = Representation;
	const EFetch Fetched = bReadsNames && Image->IsStreamed() ? EFetch::Window : EFetch::None;
	if (Fetched == EFetch::Window)
	{
		Fetch.bFetched = true;
	}
	LaunchTask(MoveTemp(Locked), Fetched, TOptional<FFirstUse>(), MoveTemp(Listed));
	return true;
}

FRL5HolderListing FRL5Residency::ListLiveHolders(ERL5HolderFilter Filter)
{
	check(IsInGameThread() && Rig.IsValid());
	ForTestRecord([](FStepRecord& Record) { ++Record.NumListings; });
	FRL5HolderListing Listed;
	for (const TPair<TObjectKey<const USkeletalMesh>, FRL5PublishedMapping>& Each : Rig->Holders)
	{
		// A holder no names map is listed by no pass Map.
		if (Filter == ERL5HolderFilter::Live || (!Each.Value.Mapping.IsValid() && !Each.Value.bNoNames))
		{
			Listed.HolderKeys.Add(Each.Key);
			Listed.Meshes.Add(Each.Value.Mesh.ToSharedRef());
			Listed.Records.Add(Each.Value.Record);
		}
	}
	return Listed;
}

bool FRL5Residency::TakeCompletedTask(double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5Residency::TakeCompletedTask);
	check(IsInGameThread());
	if (!Task.IsComplete())
	{
		return false;
	}
	LLM_SCOPE_BYTAG(Animation_RigLogic5);
	// An arrival changes a standing rig: taken under a FrameEnd alone, refused ahead of the Take so nothing is consumed.
	// Non-null for an arrival alone.
	const FRL5FrameEnd* ArrivalFrameEnd = nullptr;
	if (Task.GetTaskInFlight() == ETask::Arrival)
	{
		if (FrameEnd == nullptr)
		{
			if (!bPublishWaitLogged)
			{
				bPublishWaitLogged = true;
				UE_LOGF(LogRL5, Log, "%ls: the rig's change waits for a frame's end outside every world's tick", *Name);
			}
			return false;
		}
		if (JoinEvaluations())
		{
			return false;
		}
		ArrivalFrameEnd = FrameEnd;
	}
	FTaskResult Result = Task.Take();
	const bool bUnloaded = Result.bUnloaded;
	if (bUnloaded)
	{
		Fetch.bFetched = false;
	}
	RecordTake(NowSeconds, Result);
	if (ArrivalFrameEnd != nullptr)
	{
		bPublishWaitLogged = false;
		OnArrivalPassCompleted(NowSeconds, *ArrivalFrameEnd, Result);
	}
	else if (!Result.FirstUse.IsSet())
	{
		CountResidentSize(Result.Locked);
	}
	else
	{
		TakeFirstUse(NowSeconds, Result);
	}
	if (bUnloaded && Rig.IsValid())
	{
		UE_LOGF(LogRL5, Log, "%ls: the rig's %u LOD(s) stand; the image's units were unloaded behind it, %llu bytes stay resident", *Name, static_cast<uint32>(Rig->GetRigLogic().GetLibraryRig().lods().length()), Image->GetResidentSize());
	}
	return true;
}

void FRL5Residency::RecordTake(double NowSeconds, FTaskResult& Result)
{
	// Both stamps on one clock: a start reads ahead of its launch by the clock's skew across cores alone.
	const uint64 LaunchCycles = Task.GetLaunchCycles();
	const double StartSeconds = Result.StartCycles > LaunchCycles ? FPlatformTime::ToSeconds64(Result.StartCycles - LaunchCycles) : 0.0;
	const bool bBehindAFetch = Task.IsBehindAFetch();
	if (bBehindAFetch)
	{
		SET_FLOAT_STAT(STAT_RigLogic5_ResidencyFetchWaitSeconds, StartSeconds);
	}
	// A task that committed its fetch and did nothing else counts as none.
	const bool bRan = Result.Fetched == n2io::ReadResult::Status::Done;
	const TOptional<FRL5ResidencyUpdate::EPass> Pass = Result.Arrival.IsSet() ? TOptional<FRL5ResidencyUpdate::EPass>(Result.Arrival->Pass) : TOptional<FRL5ResidencyUpdate::EPass>();
	const bool bFirstUse = Result.FirstUse.IsSet();
	Result.ForTestRecord([this, &Result, NowSeconds, StartSeconds, bBehindAFetch, bRan, Pass, bFirstUse](FRL5ResidencyTask::FTaskRecord& Ran)
	{
		const TSharedPtr<FRL5SharedRig>& Stood = Result.Rig.IsValid() ? Result.Rig : Rig;
		const rl5::Stats Units = Stood.IsValid() ? Stood->GetRigLogic().GetStats() : rl5::Stats{};
		ForTestRecord([&Ran, &Units, NowSeconds, StartSeconds, bBehindAFetch, bRan, Pass, bFirstUse](FStepRecord& Record)
		{
			Record.NumRestoredUnits = Units.numRestoredUnits;
			Record.NumRefusedUnits = Units.numRefusedUnits;
			Record.NumAdaptedUnits = Units.numAdaptedUnits;
			Record.FetchSeconds += bBehindAFetch ? StartSeconds : 0.0;
			Record.TaskStartSeconds += bBehindAFetch ? 0.0 : StartSeconds;
			Record.LongestTaskStartSeconds = bBehindAFetch ? Record.LongestTaskStartSeconds : FMath::Max(Record.LongestTaskStartSeconds, StartSeconds);
			Record.IssueSeconds += Ran.IssueSeconds;
			Record.FilterSeconds += Ran.FilterSeconds;
			Record.NumUnitsFetched += bRan ? Ran.NumUnitsFetched : 0u;
			Record.NumBytesFetched += bRan ? Ran.NumBytesFetched : 0u;
			Record.NumIssuesOffTheGameThread += Ran.bIssuedOffTheGameThread ? 1u : 0u;
			if (bRan && Pass.IsSet())
			{
				double* const Seconds[] = {&Record.GateSeconds, &Record.CompileSeconds, &Record.LinkSeconds, &Record.MapSeconds};
				*Seconds[static_cast<int32>(Pass.GetValue())] += Ran.TaskSeconds;
				Record.NamesSeconds += Ran.NamesSeconds;
				Record.NumNamesReads += Ran.NumNamesReads;
			}
			else if (bRan && bFirstUse)
			{
				Record.FirstUseSeconds += Ran.TaskSeconds;
				Record.CommitSeconds += Ran.CommitSeconds;
				Record.UnitLayoutSeconds += Ran.UnitLayoutSeconds;
				Record.CreateSeconds += Ran.CreateSeconds;
				Record.NamesSeconds += Ran.NamesSeconds;
				Record.NumNamesReads += Ran.NumNamesReads;
				Record.MappingsSeconds += Ran.MappingsSeconds;
				Record.FirstUseTakenSeconds = NowSeconds;
				++Record.NumFirstUses;
			}
			else if (!Pass.IsSet() && !bFirstUse)
			{
				Record.UnloadSeconds += Ran.TaskSeconds;
				Record.NumBytesUnloaded += Ran.NumBytesUnloaded;
				++Record.NumUnloads;
			}
		});
	});
}

void FRL5Residency::TakeFirstUse(double NowSeconds, FTaskResult& Result)
{
	const bool bFetchFailed = Result.Fetched != n2io::ReadResult::Status::Done;
	// A rig asked under Compiled that the library refused, for any status, leaves no refusal standing: the window is
	// fetched again, under Source. An image the layout gate refused made no rig to refuse.
	if (!bFetchFailed && (Result.Rig.IsValid() || Result.RigResult || !OnCompiledUnitRefused(Result.FirstUse->Representation,
		*(Result.RigResult.status == rl5::Status::NotResident ? FString(TEXT("a unit a first use's rig reads was not resident"))
			: TEXT("a first use's rig was refused: ") + UE::RL5Module::Private::DescribeResult(Result.RigResult)))))
	{
		OnTaskCompleted(Result);
		return;
	}
	// The next first use's task maps them, beside those told while this one was out.
	for (FClaimedMesh& Each : Result.FirstUse->Meshes)
	{
		const USkeletalMesh* Mesh = Each.Mesh.Get();
		if (!ClaimedMeshes.ContainsByPredicate([Mesh](const FClaimedMesh& Claimed) { return Claimed.Mesh.Get() == Mesh; }))
		{
			ClaimedMeshes.Add(MoveTemp(Each));
		}
	}
	// A mesh told again meanwhile keeps the claim told last: the task's holds the last reference to its capture.
	ReleaseOnAWorker(MoveTemp(Result.FirstUse));
	if (bFetchFailed)
	{
		OnUnitNotResident(NowSeconds, ERL5ImageFetch::Failed, Result.Locked, Result.Fetched == n2io::ReadResult::Status::Cancelled ? TEXT("the fetch of its units was cancelled") : TEXT("the fetch of its units failed"));
	}
	else
	{
		CountResidentSize(Result.Locked);
	}
}

void FRL5Residency::OnTaskCompleted(FTaskResult& Result)
{
	++BindGeneration;
	bRigTaken = false;
	ImageResult = Result.ImageResult;
	Rig = MoveTemp(Result.Rig);
	RigResult = Result.RigResult;
	Fetch.Status = ERL5ImageFetch::Resident;
	Fetch.bMissed = false;
	if (!ImageResult)
	{
		UE_LOGF(LogRL5, Error, "%ls: the DNA3 asset's image fails the unit layout gate behind its fetch: %hs%ls", *Name, dna3::statusName(ImageResult.status), FDNA3ImageBulkData::WhatFixesIt());
	}
	else if (!Rig.IsValid())
	{
		const FString Why = Image->HoldsEveryRigUnit() ? UE::RL5Module::Private::DescribeResult(RigResult) : UE::RL5Module::Private::DescribeCompiledOnlyRefusal(RigResult);
		UE_LOGF(LogRL5, Error, "%ls: the rig was refused: %ls", *Name, *Why);
	}
	const FFirstUse& FirstUse = Result.FirstUse.GetValue();
	// A rig asked under Compiled that stands short of its window found a unit of the window not resident: over an image
	// that holds every rig unit, the LODs it lacks arrive from source, never from the compiled units refused once already.
	// The units filter leaves out, and says nothing, the compiled units of a fragment the Metadata check refuses and of a
	// module listed at a block layout the run-time set does not lay again: no such unit is fetched; the library counts the
	// first among numRefusedUnits and the second as numBlockLayoutUnits, each by what its compile states. The one
	// Warning, over an image of compiled units only the one Error, counts every unit not restored, at the first rig made
	// under Compiled that turns nothing to Source (the turn tells its own); the library names why where the Metadata check
	// refuses alone. An adapted restore passes silent: one Log line tells it.
	const bool bShort = Rig.IsValid() && Rig->GetFirstLOD().Value > FMath::Min(FirstUse.FirstLOD.Value, Rig->GetRigLogic().GetLibraryRig().lods().last);
	const TCHAR* const ShortWhy = TEXT("a unit a first use's window reads was not resident");
	const bool bTurned = bShort && OnCompiledUnitRefused(FirstUse.Representation, ShortWhy);
	// Over an image of compiled units only, a refused restore compiles from a source the cook kept, its rig kept whole, or
	// its unit is left out where the cook dropped that source; the library's create refuses neither. A rig that stands short
	// of its window keeps the LODs it has, the finer ones refused at once as an arrival's are: the same end state whichever
	// LOD is asked first.
	if (Rig.IsValid() && !Image->HoldsEveryRigUnit() && bShort && !bArrivalRefused)
	{
		RefuseArrival(Result.Locked, FString::Printf(TEXT("%s: %s"), ShortWhy, *UE::RL5Module::Private::DescribeCompiledOnlyRefusal(rl5::Result(rl5::Status::NotResident))));
	}
	if (!bTurned && Rig.IsValid() && Result.Locked.IsValid() && FirstUse.Representation == rl5::UnitRepresentation::Compiled && !bCompiledUnitsChecked)
	{
		bCompiledUnitsChecked = true;
		const rl5::Stats Units = Rig->GetRigLogic().GetStats();
		const rl5::ActiveFeatures Active = Rig->GetRigLogic().GetLibraryRig().configuration().active();
		const uint32 NumFromSource = Units.numUnits - Units.numRestoredUnits;
		const FString RunsUnder = StaticEnum<ERL5InstructionSet>()->GetNameStringByValue(static_cast<int64>(Active.instructionSet));
		// Over an image of compiled units only every stated mismatch refused the rig ahead of its fetch: a unit not restored
		// is one whose restore refused its bytes.
		if (NumFromSource > 0u && !Image->HoldsEveryRigUnit())
		{
			LogCompiledFromSource(NumFromSource, Units.numUnits);
		}
		else if (NumFromSource > 0u)
		{
			// The create counts the units it compiled from source and names no finding of the form, nor whether the image
			// lists a compiled unit at all: the Metadata check, asked here alone, names both.
			const rl5::Result Accepted = UE::RL5Module::Private::ValidateCompiledUnits(Result.Locked, Configuration, rl5::CompiledUnitCheck::Metadata);
			if (Accepted.status != rl5::Status::Ok || Accepted.data > 0u)
			{
				// A whole image's first use fetches through no rig units filter.
				const TCHAR* const Remainder = Image->IsStreamed() ? TEXT("more the rig units filter leaves out; the library names no reason for the last")
					: TEXT("more for which the library names no reason");
				const FString Why = Accepted.status != rl5::Status::Ok ? UE::RL5Module::Private::DescribeResult(Accepted)
					: FString::Printf(TEXT("%u behind a refused restore, %u whose compiled units are laid at a block layout %s does not lay again, %u %s"),
						Units.numRefusedUnits, Units.numBlockLayoutUnits, *RunsUnder, NumFromSource - Units.numRefusedUnits - Units.numBlockLayoutUnits, Remainder);
				UE_LOGF(LogRL5, Warning, "%ls: %u of its %u units compile from source: %ls", *Name, NumFromSource, Units.numUnits, *Why);
			}
		}
		if (Units.numAdaptedUnits > 0u)
		{
			UE_LOGF(LogRL5, Log, "%ls: %u of its restored units are adapted to %ls in %ls", *Name, Units.numAdaptedUnits, *RunsUnder,
				Active.floatingPointType == rl5::FloatingPointType::Float ? TEXT("Float") : TEXT("HalfFloat"));
		}
	}
	if (Rig.IsValid())
	{
		check(FirstUse.Mappings.Num() == FirstUse.Meshes.Num() && FirstUse.Records.Num() == FirstUse.Meshes.Num());
		for (int32 Index = 0; Index < FirstUse.Meshes.Num(); ++Index)
		{
			// A mesh collected behind its telling has nothing to map.
			if (const USkeletalMesh* Mesh = FirstUse.Meshes[Index].Mesh.Get())
			{
				const TObjectKey<const USkeletalMesh> MeshKey(Mesh);
				FRL5PublishedMapping& Holder = Rig->AddHolder(*Mesh, FirstUse.Meshes[Index].Capture, FirstUse.Mappings[Index]);
				TakeSkeletonFrame(MeshKey, Holder);
				TakeRecord(MeshKey, Holder, TOptional<FRL5RecordVerdict>(FirstUse.Records[Index]));
			}
		}
		// Told while the task was out: unmapped holders, which the first Advance behind the take maps ahead of its unload.
		for (const FClaimedMesh& Each : ClaimedMeshes)
		{
			const USkeletalMesh* Mesh = Each.Mesh.Get();
			if (Mesh != nullptr && !FirstUse.Meshes.ContainsByPredicate([Mesh](const FClaimedMesh& Mapped) { return Mapped.Mesh.Get() == Mesh; }))
			{
				Rig->AddHolder(*Mesh, Each.Capture, nullptr);
			}
		}
	}
	// What no holder took holds the last references to its captures and mappings: every claim and the task's own where no
	// rig was made, a claim of a mesh collected since or that the task maps too, the task's entry of a mesh collected
	// behind its telling. The move empties the claims.
	ReleaseOnAWorker(MakeTuple(MoveTemp(ClaimedMeshes), MoveTemp(Result.FirstUse)));
	CountResidentSize(Result.Locked);
	if (Fetch.bMissLogged)
	{
		Fetch.bMissLogged = false;
		UE_LOGF(LogRL5, Log, "%ls: the DNA3 asset's image arrived on a later fetch", *Name);
	}
}

void FRL5Residency::OnArrivalPassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result)
{
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	// The residency evicts its rig with no arrival out: another rig here is a defect, and the arrival ends unapplied on
	// the release's worker, its own reference to its rig ending last.
	if (!ensureMsgf(Rig.IsValid() && Arrival.Rig == Rig, TEXT("%s: an arrival's pass ended over a rig that no longer stands"), *Name))
	{
		TOptional<FRL5ResidencyUpdate> Unapplied = MoveTemp(Result.Arrival);
		Result.Arrival.Reset();
		ReleaseOnAWorker(MoveTemp(Unapplied));
		return;
	}
	switch (Arrival.Pass)
	{
	case FRL5ResidencyUpdate::EPass::Gate:
		OnGatePassCompleted(NowSeconds, FrameEnd, Result);
		return;
	case FRL5ResidencyUpdate::EPass::Compile:
	case FRL5ResidencyUpdate::EPass::Link:
		OnLinkedPassCompleted(NowSeconds, FrameEnd, Result);
		return;
	case FRL5ResidencyUpdate::EPass::Map:
		OnMapPassCompleted(NowSeconds, Result);
		return;
	}
}

void FRL5Residency::OnMapPassCompleted(double NowSeconds, FTaskResult& Result)
{
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	// A pass that reads the names behind a fetch: a failed fetch is a miss, its holders left for the pass behind the retry
	// delay; a refused gate refuses every fetch of the rig, and the holders the names were to map are judged under it.
	if (Arrival.bReadsNames && Result.Fetched != n2io::ReadResult::Status::Done)
	{
		OnUnitNotResident(NowSeconds, ERL5ImageFetch::Resident, Result.Locked, Result.Fetched == n2io::ReadResult::Status::Cancelled ? TEXT("the fetch of the rig's names' units was cancelled") : TEXT("the fetch of the rig's names' units failed"));
		Rig->bHolderAddedUnmapped = true;
		return;
	}
	if (Arrival.bReadsNames && !Result.ImageResult)
	{
		RefuseArrival(Result.Locked, FString::Printf(TEXT("the rig's names' units fail the unit layout gate: %hs"), dna3::statusName(Result.ImageResult.status)));
		for (int32 Index = 0; Index < Arrival.Holders.HolderKeys.Num(); ++Index)
		{
			FRL5PublishedMapping* Holder = Rig->Holders.Find(Arrival.Holders.HolderKeys[Index]);
			if (Holder != nullptr && Holder->Mesh.Get() == &Arrival.Holders.Meshes[Index].Get())
			{
				TakeRecord(Arrival.Holders.HolderKeys[Index], *Holder, Arrival.Holders.Records[Index]);
			}
		}
		Rig->bHolderAddedUnmapped = true;
		return;
	}
	// A names fetch that landed ends the miss it was issued behind; a pass behind no fetch leaves a miss standing.
	if (Arrival.bReadsNames && Task.IsBehindAFetch())
	{
		Fetch.bMissed = false;
		if (Fetch.bMissLogged)
		{
			Fetch.bMissLogged = false;
			UE_LOGF(LogRL5, Log, "%ls: the rig's names' units arrived on a later fetch", *Name);
		}
	}
	Publish(NowSeconds, Result);
}

void FRL5Residency::OnGatePassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result)
{
	if (Result.Fetched != n2io::ReadResult::Status::Done)
	{
		OnUnitNotResident(NowSeconds, ERL5ImageFetch::Failed, Result.Locked, Result.Fetched == n2io::ReadResult::Status::Cancelled ? TEXT("the fetch of a finer LOD's units was cancelled") : TEXT("the fetch of a finer LOD's units failed"));
		return;
	}
	if (!Result.ImageResult)
	{
		RefuseArrival(Result.Locked, FString::Printf(TEXT("its units fail the unit layout gate: %hs"), dna3::statusName(Result.ImageResult.status)));
		return;
	}
	ReserveAndCompile(NowSeconds, FrameEnd, Result);
}

void FRL5Residency::ReserveAndCompile(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result)
{
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	bool bReserved = false;
	{
		TOptional<UE::RL5Module::Private::FStepSeconds> Timed;
		ForTestRecord([&Timed](FStepRecord& Record) { Timed.Emplace(Record.ReserveSeconds); });
		bReserved = Arrival.Reserve(Rig->GetRigLogic(FrameEnd), Result.Locked);
	}
	const uint32 NumReserved = static_cast<uint32>(Algo::CountIf(Arrival.Reservations, [](const FRL5Reserving& Each) { return Each.Reservation.get() != nullptr; }));
	ForTestRecord([NumReserved](FStepRecord& Record) { Record.NumReservations += NumReserved; });
	if (!bReserved)
	{
		GiveUpArrival(NowSeconds, FrameEnd, Result, TEXT("a unit a finer LOD's reserve reads was not resident"));
		return;
	}
	LaunchNextPass(FRL5ResidencyUpdate::EPass::Compile, Result);
}

void FRL5Residency::OnLinkedPassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result)
{
	using namespace UE::RL5Module::Private;

	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	if (!Arrival.Result)
	{
		// Pass Compile follows pass Gate alone, which a fetch that did not land never passes: every unit the window asked
		// is in. A NotResident with no compiled form refused may name an object a fragment reserved behind the compiled one
		// brought, which a reserve again shows: asked once more.
		if (Arrival.Pass == FRL5ResidencyUpdate::EPass::Compile && Arrival.Result.status == rl5::Status::NotResident && Arrival.CompiledStatus == rl5::CompilationStatus::Ok
			&& Arrival.FirstLOD.Value < Arrival.EndLOD.Value && !Arrival.bReservedAgain)
		{
			Arrival.bReservedAgain = true;
			Arrival.Result = rl5::Result();
			Arrival.RefusedBy = TEXT("");
			ReserveAndCompile(NowSeconds, FrameEnd, Result);
			return;
		}
		GiveUpArrival(NowSeconds, FrameEnd, Result, TEXT("a unit a finer LOD's compile reads was not resident"));
		return;
	}
	// Every compile over them returned; a link reads none. Closed ahead of the schedule, which answers ReservationOpen
	// for a fragment one is open for.
	EndReservations(FrameEnd, Arrival);
	FRL5RigLogic& RigLogic = Rig->GetRigLogic(FrameEnd);
	// Read over an image of compiled units only, where a unit not restored is told.
	const bool bCompiledOnly = !Image->HoldsEveryRigUnit();
	const rl5::Stats Ahead = bCompiledOnly ? RigLogic.GetStats() : rl5::Stats();
	rl5::Result Scheduled;
	{
		SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyArrivalScheduleTime);
		TOptional<FStepSeconds> Timed;
		ForTestRecord([&Timed](FStepRecord& Record) { Timed.Emplace(Record.ScheduleSeconds); });
		Scheduled = RigLogic.Schedule(Arrival.Plan.get());
	}
	// The rig moved since the link: the plan keeps its units, is linked again on the task and scheduled at a later
	// frame's end, nothing fetched or compiled again.
	if (Scheduled.status == rl5::Status::StalePlan)
	{
		LaunchNextPass(FRL5ResidencyUpdate::EPass::Link, Result);
		return;
	}
	// A plan that holds a link answers Ok or StalePlan alone.
	if (!ensureMsgf(Scheduled, TEXT("%s: the schedule of a linked plan answered %s"), *Name, *DescribeResult(Scheduled)))
	{
		Arrival.RetireIds(RigLogic);
		RefuseArrival(Result.Locked, FString::Printf(TEXT("the schedule was refused: %s"), *DescribeResult(Scheduled)));
		return;
	}
	// Over an image of compiled units only, a unit the schedule published and did not restore is one whose restore refused
	// its bytes, compiled from the source the asset holds, as at the first use: the units published before it were told
	// there or at an earlier arrival.
	if (bCompiledOnly)
	{
		const rl5::Stats Behind = RigLogic.GetStats();
		const uint32 NumNotRestored = Behind.numUnits - Behind.numRestoredUnits;
		const uint32 NumFromSource = NumNotRestored - FMath::Min(NumNotRestored, Ahead.numUnits - Ahead.numRestoredUnits);
		if (NumFromSource > 0u)
		{
			LogCompiledFromSource(NumFromSource, Behind.numUnits);
		}
	}
	// The library's answer, within the window: a LOD is the rig's once every unit active at it stands scheduled.
	uint32 FirstLOD = Arrival.EndLOD.Value;
	while (FirstLOD > Arrival.FirstLOD.Value && RigLogic.GetLibraryRig().resident(FirstLOD - 1u))
	{
		--FirstLOD;
	}
	if (FirstLOD != Arrival.FirstLOD.Value)
	{
		const TCHAR* Why = TEXT("units of a finer LOD did not all come to stand");
		// A miss over an image of compiled units only would be retried for ever: what did not stand is never fetched.
		if (!Image->HoldsEveryRigUnit())
		{
			RefuseArrival(Result.Locked, FString::Printf(TEXT("%s: %s"), Why, *UE::RL5Module::Private::DescribeCompiledOnlyRefusal(rl5::Result(rl5::Status::NotResident))));
		}
		else if (!OnCompiledUnitRefused(Arrival.Representation, Why))
		{
			OnUnitNotResident(NowSeconds, ERL5ImageFetch::Resident, Result.Locked, Why);
		}
		Arrival.FirstLOD = FRL5RigLOD{FirstLOD};
		LaunchNextPass(FRL5ResidencyUpdate::EPass::Map, Result);
		return;
	}
	// An empty window is a retire's: it brings nothing, so a miss and its retry hold-off stand behind it.
	if (Arrival.FirstLOD.Value < Arrival.EndLOD.Value)
	{
		Fetch.bMissed = false;
		if (Fetch.bMissLogged)
		{
			Fetch.bMissLogged = false;
			UE_LOGF(LogRL5, Log, "%ls: the rig's finer LODs arrived on a later fetch", *Name);
		}
	}
	Publish(NowSeconds, Result);
}

void FRL5Residency::GiveUpArrival(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result, const TCHAR* NotResidentWhy)
{
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	Arrival.RetireIds(Rig->GetRigLogic(FrameEnd));
	EndReservations(FrameEnd, Arrival);
	const bool bNotResident = Arrival.Result.status == rl5::Status::NotResident;
	const bool bCompiledFormRefused = bNotResident && Arrival.CompiledStatus != rl5::CompilationStatus::Ok;
	// Asked under Source, the window that landed held every source unit a fetch brings: a unit still waiting waits for one
	// no fetch brings.
	const bool bWaitsForSource = bCompiledFormRefused && Arrival.Representation == rl5::UnitRepresentation::Compiled;
	const FString Why = bCompiledFormRefused ? FString::Printf(TEXT("%s, its compiled form refused: %s"), NotResidentWhy, *UE::RL5Module::Private::DescribeCompilationStatus(Arrival.CompiledStatus))
		: bNotResident ? FString(NotResidentWhy) : FString::Printf(TEXT("%s was refused: %s"), Arrival.RefusedBy, *UE::RL5Module::Private::DescribeResult(Arrival.Result));
	// A unit not resident behind a fetch that landed (a window that is not a retire's) and waiting for no source, a
	// compile's behind its reserve again: a unit the arrival's filter does not ask, a Singleton, which no fetch of the
	// residency brings. The plugin fetches none at an arrival, so it is refused,
	// whatever unit it names, and nothing is fetched again.
	if (bNotResident && !bWaitsForSource && Arrival.FirstLOD.Value < Arrival.EndLOD.Value)
	{
		RefuseArrival(Result.Locked, Why);
		return;
	}
	// Under Compiled, a refusal of any other status, or a unit that waits for its module's source: the window is fetched
	// again, under Source. A unit not resident behind no fetch (a retire's link) is a miss in either representation, but
	// over an image of compiled units only: every unit its window's filter keeps holds bytes (the gate ahead of the first
	// use) and landed under the lock the passes hold, so what was not resident is a unit no retry of that filter fetches.
	const bool bCompiledRefused = !bNotResident || bWaitsForSource;
	if (!Image->HoldsEveryRigUnit())
	{
		RefuseArrival(Result.Locked, FString::Printf(TEXT("%s: %s"), *Why, *UE::RL5Module::Private::DescribeCompiledOnlyRefusal(Arrival.Result)));
		return;
	}
	if (bCompiledRefused && OnCompiledUnitRefused(Arrival.Representation, *Why))
	{
		return;
	}
	if (bNotResident)
	{
		OnUnitNotResident(NowSeconds, ERL5ImageFetch::Resident, Result.Locked, *Why);
		return;
	}
	RefuseArrival(Result.Locked, Why);
}

void FRL5Residency::LaunchNextPass(FRL5ResidencyUpdate::EPass Pass, FTaskResult& Result)
{
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	Arrival.Pass = Pass;
	Arrival.Holders = ListLiveHolders(ERL5HolderFilter::Live);
	LaunchTask(MoveTemp(Result.Locked), EFetch::None, TOptional<FFirstUse>(), MoveTemp(Result.Arrival));
}

void FRL5Residency::EndReservations(const FRL5FrameEnd& FrameEnd, FRL5ResidencyUpdate& Arrival)
{
	// Every compile over them returned, the arrival's rig the residency's: ahead of its schedule, behind a refused
	// reserve or compile, and where its task's result is discarded.
	check(IsInGameThread() && Rig.IsValid() && Arrival.Rig == Rig);
	const uint32 NumEnded = Arrival.EndReservations(Rig->GetRigLogic(FrameEnd));
	ForTestRecord([NumEnded](FStepRecord& Record) { Record.NumReservationsEnded += NumEnded; });
}

void FRL5Residency::RefuseArrival(const FDNA3LockedImage& Locked, const FString& Why)
{
	bArrivalRefused = true;
	Fetch.bMissed = false;
	Fetch.bMissLogged = false;
	CountResidentSize(Locked);
	UE_LOGF(LogRL5, Error, "%ls: the rig's LODs finer than %u are not fetched again: %ls", *Name, Rig->GetFirstLOD().Value, *Why);
}

void FRL5Residency::Publish(double NowSeconds, FTaskResult& Result)
{
	// Each holder of the arrival that still stands over the capture the pass listed takes its mapping and the rig its
	// names; a holder made or replaced behind the pass's launch stays unmapped for the next pass, and a mapping no holder
	// takes ends in the arrival's release.
	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5Residency::Publish);
	TOptional<UE::RL5Module::Private::FStepSeconds> Timed;
	ForTestRecord([&Timed](FStepRecord& Record) { Timed.Emplace(Record.PublishSeconds); });
	FRL5ResidencyUpdate& Arrival = Result.Arrival.GetValue();
	check(IsInGameThread() && Rig.IsValid() && Arrival.Rig == Rig && Arrival.Holders.HolderKeys.Num() == Arrival.Holders.Meshes.Num()
		&& Arrival.Holders.HolderKeys.Num() == Arrival.Mappings.Num() && Arrival.Holders.HolderKeys.Num() == Arrival.Holders.Records.Num());
	++BindGeneration;
	// Ahead of the holders' records: a holder is judged under the names the rig holds from this publish on.
	if (Arrival.Names.IsSet())
	{
		Swap(Rig->Names, Arrival.Names);
	}
	for (int32 Index = 0; Index < Arrival.Holders.HolderKeys.Num(); ++Index)
	{
		FRL5PublishedMapping* Holder = Rig->Holders.Find(Arrival.Holders.HolderKeys[Index]);
		if (Holder != nullptr && Holder->Mesh.Get() == &Arrival.Holders.Meshes[Index].Get())
		{
			Swap(Holder->Mapping, Arrival.Mappings[Index]);
			TakeSkeletonFrame(Arrival.Holders.HolderKeys[Index], *Holder);
			TakeRecord(Arrival.Holders.HolderKeys[Index], *Holder, Arrival.Holders.Records[Index]);
		}
	}
	Rig->FirstLOD = Arrival.FirstLOD.Value;
	CountResidentSize(Result.Locked);
	ForTestRecord([NowSeconds](FStepRecord& Record)
	{
		Record.PublishTakenSeconds = NowSeconds;
		++Record.NumPublishes;
	});
	Arrival.ForTestRecord([this](TSharedPtr<FRL5ReleaseCounts>& Counts)
	{
		Rig->ForTestRecord([&Counts](const TSharedRef<FRL5ReleaseCounts>& Record) { Counts = Record; });
	});
	Arrival.Rig.Reset();
	ReleaseOnAWorker(MoveTemp(Arrival));
	Result.Arrival.Reset();
}

void FRL5Residency::TakeSkeletonFrame(TObjectKey<const USkeletalMesh> MeshKey, FRL5PublishedMapping& Holder) const
{
	check(IsInGameThread() && Rig.IsValid());
	if (Holder.SkeletonFrame.IsSet() || !Holder.Mapping.IsValid() || Holder.Mapping->GetFirstLOD().Value != 0u)
	{
		return;
	}
	Holder.SkeletonFrame.Emplace(Holder.Mapping->GetSkeletonFrame());
	const FRL5SkeletonFrame& Compared = Holder.SkeletonFrame.GetValue();
	// A collected mesh has no node to pass through.
	const USkeletalMesh* Mesh = Compared.IsSkeletonInRigFrame() ? nullptr : MeshKey.ResolveObjectPtr();
	if (Mesh == nullptr)
	{
		return;
	}
	const FString Why = FString::Printf(TEXT("the skeleton is not in the rig's joint frame: in the reference pose more than half of the %d bones compared are turned %.3f degrees or more from their joints' neutral rotations, past the bound of %.2f; the nodes on the mesh pass the source pose through"),
		Compared.NumComparedJoints, Compared.ReferenceAngle, FRL5SkeletonFrame::MaxReferenceAngle);
	UE_LOGF(LogRL5, Warning, "%ls on %ls: %ls", *Mesh->GetPathName(), *Name, *Why);
#if WITH_EDITOR
	FMessageLog LoadErrors(TEXT("LoadErrors"));
	LoadErrors.SuppressLoggingToOutputLog(true);
	LoadErrors.Warning()
		->AddToken(FUObjectToken::Create(Mesh))
		->AddToken(FTextToken::Create(FText::FromString(TEXT("RigLogic 5: ") + Why)))
		->AddToken(FUObjectToken::Create(FSoftObjectPath(Name).ResolveObject()));
#endif
}

void FRL5Residency::TakeRecord(TObjectKey<const USkeletalMesh> MeshKey, FRL5PublishedMapping& Holder, const TOptional<FRL5RecordVerdict>& Record)
{
	check(IsInGameThread() && Rig.IsValid());
	const USkeletalMesh* Mesh = MeshKey.ResolveObjectPtr();
	const FString MeshName = Mesh != nullptr ? Mesh->GetPathName() : FString(TEXT("a collected mesh"));
	const bool bTaken = !Holder.Record.IsSet() && Record.IsSet();
	if (bTaken)
	{
		Holder.Record = Record;
	}
	const ERL5RecordRefusal* Refusal = Holder.Record.IsSet() ? Holder.Record->TryGetError() : nullptr;
	const bool bRefused = Refusal != nullptr && *Refusal != ERL5RecordRefusal::NoRecord;
	const bool bNamesMapIt = Holder.Mapping.IsValid() || Rig->GetNames() != nullptr || (bImageHoldsNames && !bArrivalRefused);
	if (bTaken && bRefused && bNamesMapIt)
	{
		UE_LOGF(LogRL5, Log, "%ls on %ls: %ls: the rig's names map the mesh", *MeshName, *Name, UE::RL5Module::Private::DescribeRecordRefusal(*Refusal));
	}
	if (Holder.Mapping.IsValid() || Holder.bNoNames || Refusal == nullptr || Rig->GetNames() != nullptr)
	{
		return;
	}
	if (bNamesMapIt)
	{
		Rig->bHolderAddedUnmapped = true;
		return;
	}
	Holder.bNoNames = true;
	++BindGeneration;
	const TCHAR* Why = !bImageHoldsNames ? TEXT("the image does not hold every unit the names are read from") : TEXT("the rig fetches none of its units again, its names' units among them");
	UE_LOGF(LogRL5, Error, "%ls on %ls: the mesh is not driven, the nodes on it pass the pose through: %ls, and %ls", *MeshName, *Name, UE::RL5Module::Private::DescribeRecordRefusal(*Refusal), Why);
}

FRL5RigLogic* FRL5Residency::GetRigLogic(const FRL5FrameEnd& FrameEnd)
{
	check(IsInGameThread());
	return !Task.IsInFlight() && Rig.IsValid() ? &Rig->GetRigLogic(FrameEnd) : nullptr;
}

void FRL5Residency::Finish(double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	check(IsInGameThread());
	// With no FrameEnd nothing an arrival brings may be applied, so none of it is waited for. A fetch whose locked image
	// ended is waited for only while a LOD is told or in use: a LOD not told within the eviction delay makes no fetch.
	const bool bWaitsForArrivals = FrameEnd != nullptr;
	do
	{
		if (bWaitsForArrivals || Task.GetTaskInFlight() != ETask::Arrival)
		{
			WaitForTask();
		}
		// With no rig, a fetch of the image's whose locked image ended holds the first use off.
		if (!Task.IsInFlight() && !Rig.IsValid() && !KeptAlive.IsEmpty())
		{
			Image->WaitForFetch();
		}
	}
	while (Advance(NowSeconds, FrameEnd));
}

void FRL5Residency::ReleaseCompletedTask(const FRL5FrameEnd* FrameEnd)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRL5Residency::ReleaseCompletedTask);
	if (!Task.IsComplete())
	{
		return;
	}
	// An arrival's reservations are closed at a frame's end alone: with none, its result waits for the next. Non-null for
	// an arrival alone.
	const FRL5FrameEnd* ArrivalFrameEnd = nullptr;
	if (Task.GetResult().Arrival.IsSet())
	{
		if (FrameEnd == nullptr || JoinEvaluations())
		{
			return;
		}
		ArrivalFrameEnd = FrameEnd;
	}
	FTaskResult Taken = Task.Take();
	{
		const FDNA3ImageLock<UE::DNA3Module::FMutableResidency> Locked = MoveTemp(Taken.Locked);
	}
	if (ArrivalFrameEnd != nullptr)
	{
		EndReservations(*ArrivalFrameEnd, Taken.Arrival.GetValue());
		Taken.Arrival->Rig.Reset();
	}
	ReleaseOnAWorker(MoveTemp(Taken));
}

void FRL5Residency::OnUnitNotResident(double NowSeconds, ERL5ImageFetch InFetchState, const FDNA3LockedImage& Locked, const TCHAR* Why)
{
	// No verdict on the layout stands; InFetchState does where no rig stands.
	++BindGeneration;
	ImageResult = dna3::Result();
	if (!Rig.IsValid())
	{
		Fetch.Status = InFetchState;
	}
	Fetch.bMissed = true;
	Fetch.MissedSeconds = NowSeconds;
	CountResidentSize(Locked);
	if (!Fetch.bMissLogged)
	{
		Fetch.bMissLogged = true;
		UE_LOGF(LogRL5, Warning, "%ls: the DNA3 asset's image did not arrive: %ls", *Name, Why);
	}
}

bool FRL5Residency::OnCompiledUnitRefused(rl5::UnitRepresentation AskedIn, const TCHAR* Why)
{
	// Asked under Compiled, a rig or an arrival refused for any status: the residency turns to Source for its life, with
	// one error, and no miss is recorded; the work is asked again under Source, and a refusal there stands. A whole
	// image holds every unit, so the representation chooses none and a second ask would repeat the refusal; an image of
	// compiled units only holds no source to ask, so nothing turns and the caller's refusal stands.
	if (AskedIn != rl5::UnitRepresentation::Compiled || !Image->IsStreamed() || !Image->HoldsEveryRigUnit())
	{
		return false;
	}
	if (Representation == rl5::UnitRepresentation::Compiled)
	{
		Representation = rl5::UnitRepresentation::Source;
		ForTestRecord([](FStepRecord& Record) { ++Record.NumSourceFallbacks; });
		LogCompiledUnitRefused(Why, TEXT("the rig's units are fetched from source from here on"));
	}
	return true;
}

void FRL5Residency::LogCompiledUnitRefused(const TCHAR* Why, const TCHAR* Then) const
{
	UE_LOGF(LogRL5, Error, "%ls: a compiled unit was refused (%ls): %ls", *Name, Why, Then);
}

void FRL5Residency::LogCompiledFromSource(uint32 NumFromSource, uint32 NumUnits) const
{
	LogCompiledUnitRefused(*FString::Printf(TEXT("%u of its %u units do not restore"), NumFromSource, NumUnits), TEXT("they compile from the source the asset holds"));
}

void FRL5Residency::CountResidentSize(const FDNA3LockedImage& Locked)
{
	Image->SetResidentSize(FRL5ResidencyTask::ResidentSizeOf(Locked));
}
