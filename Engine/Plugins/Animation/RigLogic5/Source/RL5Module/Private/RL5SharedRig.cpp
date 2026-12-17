// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5SharedRig.h"

#include "DNA3Asset.h"
#include "DNA3Image.h"
#include "DNA3Module.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformTime.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreDelegates.h"
#include "RL5ImageExtension.h"
#include "RL5MeshMapping.h"
#include "RL5Configuration.h"
#include "RL5Module.h"
#include "RL5Residency.h"
#include "RL5Result.h"
#include "RL5RigLogic.h"
#include "RL5Settings.h"
#include "RL5StepSeconds.h"
#include "Engine/World.h"
#include "Stats/Stats.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "RL5CompilingManager.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(RL5SharedRig)

DECLARE_CYCLE_STAT(TEXT("Residency Tick Time"), STAT_RigLogic5_ResidencyTickTime, STATGROUP_RigLogic5);
// As the last Advance of the residencies left them.
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Resident Rig Count"), STAT_RigLogic5_ResidentRigCount, STATGROUP_RigLogic5);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Task In Flight Count"), STAT_RigLogic5_TaskInFlightCount, STATGROUP_RigLogic5);
DECLARE_MEMORY_STAT(TEXT("Resident Image Bytes"), STAT_RigLogic5_ResidentImageBytes, STATGROUP_RigLogic5);

namespace UE::RL5Module::Private
{
	// Each read where a residency is made: a residency keeps the policy it was made with.
	static TAutoConsoleVariable<FString> CVarResidencyPolicy(
		TEXT("a.RigLogic5.ResidencyPolicy"),
		TEXT(""),
		TEXT("The residency policy of every DNA3 asset's rig made from here on; empty: each asset's own.\n")
		TEXT("OnDemand: the LOD in use and every coarser LOD; a finer LOD arrives when a character's mesh LOD comes in use.\n")
		TEXT("Eager: every LOD at the first use, whatever LOD is in use; no LOD arrives later."),
		ECVF_Default);

	static TAutoConsoleVariable<FString> CVarEvictionPolicy(
		TEXT("a.RigLogic5.EvictionPolicy"),
		TEXT(""),
		TEXT("The eviction policy of every DNA3 asset's rig made from here on, none under Eager; empty: each asset's own.\n")
		TEXT("Never: a rig's LODs stay resident while it stands.\n")
		TEXT("WhenUnused: the LODs finer than every LOD in use are evicted a.RigLogic5.ResidencyEvictionDelay seconds behind the last frame they were in use."),
		ECVF_Default);

	static EDNA3ResidencyPolicy ResidencyPolicyOf(const UDNA3Asset& Asset)
	{
		const int64 Override = EnumeratorValueOf(*StaticEnum<EDNA3ResidencyPolicy>(), CVarResidencyPolicy.GetValueOnGameThread());
		return Override == INDEX_NONE ? Asset.GetResidencyPolicy() : static_cast<EDNA3ResidencyPolicy>(Override);
	}

	// The eviction the resolved pair runs under, each from the asset, the project or a console variable: Eager beside
	// WhenUnused is a setting, not a defect, and never reaches the residency's ensure.
	static EDNA3EvictionPolicy EvictionPolicyOf(const UDNA3Asset& Asset)
	{
		const int64 Override = EnumeratorValueOf(*StaticEnum<EDNA3EvictionPolicy>(), CVarEvictionPolicy.GetValueOnGameThread());
		return UE::DNA3Module::EvictionPolicyUnder(ResidencyPolicyOf(Asset), Override == INDEX_NONE ? Asset.GetEvictionPolicy() : static_cast<EDNA3EvictionPolicy>(Override));
	}
}

TValueOrError<TSharedRef<FRL5SharedRig>, rl5::Result> FRL5SharedRig::Create(const FDNA3LockedImage& Locked, const FRL5Configuration& Configuration, FRL5RigLOD FirstLOD, const FDNA3LODLimit* LODLimit, TFunction<void(double CreateSeconds, double NamesSeconds)> OnTimed, bool bReadsNames, TOptional<FRL5RecordKey> RecordKey)
{
	using namespace UE::RL5Module::Private;

	const uint64 CreateCycles = FPlatformTime::Cycles64();
	TValueOrError<TSharedRef<FRL5RigLogic>, rl5::Result> Made = FRL5RigLogic::Create(Locked, Configuration);
	const double CreateSeconds = SecondsSince(CreateCycles);
	if (Made.HasError())
	{
		if (OnTimed)
		{
			OnTimed(CreateSeconds, 0.0);
		}
		return MakeError(Made.StealError());
	}
	const TSharedRef<FRL5RigLogic> Rig = Made.StealValue();
	// The library's verdict, within the window, as an arrival takes it: a LOD with no plan evaluates nothing. None of the
	// window resident: no rig, NotResident. The window ends at the limit's coarsest: no coarser LOD's own units are fetched.
	const uint32 NumLODs = static_cast<uint32>(Rig->GetLibraryRig().lods().length());
	const FDNA3LODLimit Limit = (LODLimit != nullptr ? *LODLimit : FDNA3LODLimit()).HeldTo(NumLODs);
	const uint32 EndLOD = FMath::Min(Limit.Max + 1u, NumLODs);
	const uint32 WindowFirstLOD = FMath::Min(FirstLOD.Value, Limit.Max);
	uint32 RigFirstLOD = EndLOD;
	while (RigFirstLOD > WindowFirstLOD && Rig->GetLibraryRig().resident(RigFirstLOD - 1u))
	{
		--RigFirstLOD;
	}
	if (RigFirstLOD == EndLOD)
	{
		if (OnTimed)
		{
			OnTimed(CreateSeconds, 0.0);
		}
		return MakeError(rl5::Result(rl5::Status::NotResident));
	}
	const uint64 NamesCycles = FPlatformTime::Cycles64();
	TOptional<FRL5RigNames> Names;
	if (bReadsNames)
	{
		Names.Emplace(FRL5RigNames::Read(Locked, NumLODs, Configuration.Composition));
	}
	if (OnTimed)
	{
		OnTimed(CreateSeconds, bReadsNames ? SecondsSince(NamesCycles) : 0.0);
	}
	return MakeValue(TSharedRef<FRL5SharedRig>(new FRL5SharedRig(Rig, MoveTemp(Names), RecordKey, RigFirstLOD, Limit)));
}

FRL5SharedRig::FRL5SharedRig(const TSharedRef<FRL5RigLogic>& InRig, TOptional<FRL5RigNames>&& InNames, TOptional<FRL5RecordKey> InRecordKey, uint32 InFirstLOD, const FDNA3LODLimit& InLODLimit)
	: Rig(InRig)
	, Names(MoveTemp(InNames))
	, RecordKey(InRecordKey)
	, FirstLOD(InFirstLOD)
	, LODLimit(InLODLimit)
{
}

FRL5SharedRig::~FRL5SharedRig()
{
	ForTestRecord([](const TSharedRef<FRL5ReleaseCounts>& Record) { Record->NumRigsDestroyedOnTheGameThread += IsInGameThread() ? 1u : 0u; });
}

const FRL5RigLogic& FRL5SharedRig::GetRigLogic() const
{
	return *Rig;
}

FRL5RigLOD FRL5SharedRig::GetFirstLOD() const
{
	return FRL5RigLOD{FirstLOD};
}

const FDNA3LODLimit& FRL5SharedRig::GetLODLimit() const
{
	return LODLimit;
}

FRL5PublishedMapping FRL5SharedRig::GetMapping(const USkeletalMesh& Mesh, ERL5NameCheck NameCheck)
{
	check(IsInGameThread());
	if (const FRL5PublishedMapping* Found = Holders.Find(TObjectKey<const USkeletalMesh>(&Mesh)); Found != nullptr && Found->Mesh->IsCurrent(Mesh, NameCheck)
		&& Found->Mesh->IsRecordCurrent(FRL5MeshCapture::UserDataOf(Mesh)))
	{
		return *Found;
	}
	return AddHolder(Mesh, FRL5MeshCapture::Read(Mesh), nullptr);
}

FRL5PublishedMapping& FRL5SharedRig::AddHolder(const USkeletalMesh& Mesh, const TSharedRef<const FRL5MeshCapture>& Capture, const TSharedPtr<const FRL5MeshMapping>& Mapping)
{
	check(IsInGameThread());
	FRL5PublishedMapping& Holder = Holders.FindOrAdd(TObjectKey<const USkeletalMesh>(&Mesh));
	FRL5Residency::ReleaseOnAWorker(*this, MoveTemp(Holder.Mesh), MoveTemp(Holder.Mapping));
	Holder.Mapping = Mapping;
	Holder.Mesh = Capture;
	Holder.SkeletonFrame.Reset();
	Holder.Record.Reset();
	Holder.bNoNames = false;
	if (!Mapping.IsValid())
	{
		bHolderAddedUnmapped = true;
	}
	return Holder;
}

bool FRL5SharedRig::Purge()
{
	bool bDropped = false;
	for (auto It = Holders.CreateIterator(); It; ++It)
	{
		if (It->Key.ResolveObjectPtr() == nullptr)
		{
			FRL5Residency::ReleaseOnAWorker(*this, MoveTemp(It->Value.Mesh), MoveTemp(It->Value.Mapping));
			It.RemoveCurrent();
			bDropped = true;
		}
	}
	return bDropped;
}

FRL5RigLogic& FRL5SharedRig::GetRigLogic(const FRL5FrameEnd&)
{
	check(IsInGameThread());
	return *Rig;
}

void URL5SharedRigs::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	PostGarbageCollect = FCoreUObjectDelegates::GetPostGarbageCollect().AddUObject(this, &URL5SharedRigs::OnPostGarbageCollect);
	EndFrame = FCoreDelegates::OnEndFrame.AddUObject(this, &URL5SharedRigs::OnEndFrame);
	WorldTickStart = FWorldDelegates::OnWorldTickStart.AddUObject(this, &URL5SharedRigs::OnWorldTickStart);
	WorldTickEnd = FWorldDelegates::OnWorldTickEnd.AddUObject(this, &URL5SharedRigs::OnWorldTickEnd);
#if STATS
	MemoryResources = FDNA3Module::Get().GetMemoryResources();
	ImageAllocatedBytesStat = FDynamicStats::CreateMemoryStatId<FStatGroup_STATGROUP_RigLogic5>(FName(TEXT("Image Allocated Bytes")));
	RigAllocatedBytesStat = FDynamicStats::CreateMemoryStatId<FStatGroup_STATGROUP_RigLogic5>(FName(TEXT("Rig Allocated Bytes")));
	InstanceAllocatedBytesStat = FDynamicStats::CreateMemoryStatId<FStatGroup_STATGROUP_RigLogic5>(FName(TEXT("Instance Allocated Bytes")));
#endif
#if WITH_EDITOR
	TakeCompilingManager();
#endif
}

void URL5SharedRigs::Deinitialize()
{
#if WITH_EDITOR
	LetGoOfCompilingManager();
#endif
	FWorldDelegates::OnWorldTickEnd.Remove(WorldTickEnd);
	FWorldDelegates::OnWorldTickStart.Remove(WorldTickStart);
	FCoreDelegates::OnEndFrame.Remove(EndFrame);
	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGarbageCollect);
	// Every join ahead of the wait: a join's post-evaluation is game code, which may bind and launch a task.
	TArray<TSharedRef<FRL5Residency>> Ending;
	Residencies.GenerateValueArray(Ending);
	Ending.Append(PendingRelease);
	for (const TSharedRef<FRL5Residency>& Each : Ending)
	{
		Each->JoinEvaluations();
	}
	// At exit the game thread waits for each task in flight, its reads included, and ends its result here: the game
	// thread runs no batch's callback at exit, and a task a residency's end hands it would run at no later frame. The
	// residencies ended are those standing behind the joins.
	WaitForTasks();
	Residencies.GenerateValueArray(Ending);
	Ending.Append(PendingRelease);
	// An arrival's reservations are discarded under it: no world ticks at exit.
	const TOptional<FRL5FrameEnd> FrameEnd = MakeFrameEnd();
	for (const TSharedRef<FRL5Residency>& Each : Ending)
	{
		// No evaluation is in flight behind the joins, so the join inside the release finds no task and the arrival's result
		// is released.
		Each->ReleaseCompletedTask(FrameEnd.GetPtrOrNull());
	}
	Ending.Empty();
	Residencies.Empty();
	PendingRelease.Empty();
	FRL5Residency::WaitForReleases();
#if STATS
	MemoryResources.Reset();
#endif
	Super::Deinitialize();
}

void URL5SharedRigs::WaitForTasks()
{
	check(IsInGameThread());
	for (const TPair<TObjectKey<const UDNA3Asset>, TSharedRef<FRL5Residency>>& Each : Residencies)
	{
		Each.Value->WaitForTask();
	}
	for (const TSharedRef<FRL5Residency>& Each : PendingRelease)
	{
		Each->WaitForTask();
	}
}

#if WITH_EDITOR
void URL5SharedRigs::TakeCompilingManager()
{
	CompilingManager = &FRL5Module::GetCompilingManager();
	CompilingManager->SetRigs(this);
}

void URL5SharedRigs::LetGoOfCompilingManager()
{
	CompilingManager->SetRigs(nullptr);
	CompilingManager = nullptr;
}
#endif

TSharedPtr<FRL5Residency> URL5SharedRigs::GetResidency(UDNA3Asset& Asset)
{
#if WITH_EDITOR
	return GetResidency(Asset, GetTargetPlatformManagerRef().GetRunningTargetPlatform());
#else
	return GetResidency(Asset, nullptr);
#endif
}

TSharedPtr<FRL5Residency> URL5SharedRigs::GetResidency(UDNA3Asset& Asset, const ITargetPlatform* Running)
{
	check(IsInGameThread());
	ForTestRecord([](FTestRecord& Record) { ++Record.NumResidencyLookups; });
	const TSharedPtr<FDNA3Image> Image = Asset.GetImage();
	const TObjectKey<const UDNA3Asset> Key(&Asset);
	if (const TSharedRef<FRL5Residency>* Found = Residencies.Find(Key))
	{
		if ((*Found)->GetImage() == Image && (*Found)->GetComposition() == Asset.GetComposition())
		{
			return *Found;
		}
		QueueForRelease(*Found);
		Residencies.Remove(Key);
	}
	// No residency stands for no image.
	if (!Image.IsValid())
	{
		return nullptr;
	}
	LLM_SCOPE_BYTAG(Animation_RigLogic5);
	const TOptional<FRL5Configuration> Configuration = FRL5Configuration::OfAsset(Asset, Running);
	if (!Configuration.IsSet())
	{
		UE_LOGF(LogRL5, Error, "%ls: no rig is made: the asset carries no configuration a cook resolved for its platform: cook it again", *Asset.GetPathName());
		return nullptr;
	}
	// Compiled units cooked under other DNA3 unit declarations are not restored: the designed path is the rig compiled
	// from the source units the package holds, so a Log line, not a warning.
	rl5::UnitRepresentation Representation = UE::RL5Module::Private::RepresentationPolicy();
	const TOptional<uint64> CookedDeclarations = Asset.GetSchemaFingerprint();
	const uint64 Declarations = UE::DNA3Module::SchemaFingerprint();
	const bool bOtherDeclarations = CookedDeclarations.IsSet() && CookedDeclarations.GetValue() != Declarations;
	// An asset of compiled units only has no source to fall to: a policy or declarations that restore none refuse its rig,
	// and the residency stands refused, so a later bind finds the refusal and logs nothing.
	const bool bRefused = !Image->HoldsEveryRigUnit() && (Representation == rl5::UnitRepresentation::Source || bOtherDeclarations);
	if (!bRefused && Representation == rl5::UnitRepresentation::Compiled && bOtherDeclarations)
	{
		UE_LOGF(LogRL5, Log, "%ls: cooked under other DNA3 unit declarations (schema fingerprint %llu) than this build reads (%llu): no compiled unit is restored, the rig compiles from source",
			*Asset.GetPathName(), static_cast<unsigned long long>(CookedDeclarations.GetValue()), static_cast<unsigned long long>(Declarations));
		Representation = rl5::UnitRepresentation::Source;
	}
	const FDNA3LODLimit LODLimit = Asset.GetLODLimit();
	const TSharedRef<FRL5Residency> Made = FRL5Residency::Create(Image.ToSharedRef(), Configuration.GetValue(), UE::RL5Module::Private::ResidencyPolicyOf(Asset),
		UE::RL5Module::Private::EvictionPolicyOf(Asset), Representation, Asset.GetPathName(), &LODLimit);
	if (bRefused)
	{
		const rl5::CompilationStatus Refused = Representation == rl5::UnitRepresentation::Source ? rl5::CompilationStatus::Configuration : rl5::CompilationStatus::Build;
		Made->RefuseRig(rl5::Result(rl5::Status::CompiledUnitRefused, static_cast<std::size_t>(Refused)));
	}
	return Residencies.Add(Key, Made);
}

const FRL5Residency* URL5SharedRigs::FindResidency(const UDNA3Asset& Asset) const
{
	check(IsInGameThread());
	const TSharedRef<FRL5Residency>* Found = Residencies.Find(TObjectKey<const UDNA3Asset>(&Asset));
	return Found != nullptr ? &Found->Get() : nullptr;
}

TArray<FRL5ResidencyStats> URL5SharedRigs::ListResidencies(FOutputDevice* Output) const
{
	check(IsInGameThread());
	TArray<FRL5ResidencyStats> Listed;
	Listed.Reserve(Residencies.Num() + PendingRelease.Num());
	const auto ListOne = [Output, &Listed](const FRL5Residency& Residency, bool bPendingRelease)
	{
		FRL5ResidencyStats& Stats = Listed.Add_GetRef(Residency.GetStats());
		Stats.bPendingRelease = bPendingRelease;
		if (Output == nullptr)
		{
			return;
		}
		const FString InUse = Stats.MinMeshLODInUse == INDEX_NONE ? FString(TEXT("none"))
			: Stats.MinMeshLODInUse == FRL5Residency::CoarsestLOD ? FString(TEXT("the coarsest")) : FString::FromInt(Stats.MinMeshLODInUse);
		const TSharedPtr<FRL5SharedRig> Rig = Residency.GetRig().Rig;
		FString Resident(TEXT("no rig"));
		if (Rig.IsValid())
		{
			const rl5::ActiveFeatures Active = Rig->GetRigLogic().GetLibraryRig().configuration().active();
			Resident = FString::Printf(TEXT("from LOD %d, instruction set %s, floating point type %s"), Stats.FirstResidentRigLOD,
				*StaticEnum<ERL5InstructionSet>()->GetNameStringByValue(static_cast<int64>(Active.instructionSet)),
				static_cast<int64>(Active.floatingPointType) == static_cast<int64>(ERL5FloatingPointType::Float) ? TEXT("Float") : TEXT("HalfFloat"));
		}
		Output->Logf(TEXT("%s%s: policy %s, eviction %s, representation %s, finest LOD in use %s, resident %s"), *Stats.AssetPath,
			Stats.bPendingRelease ? TEXT(" (pending release)") : TEXT(""),
			*StaticEnum<EDNA3ResidencyPolicy>()->GetNameStringByValue(static_cast<int64>(Stats.ResidencyPolicy)),
			*StaticEnum<EDNA3EvictionPolicy>()->GetNameStringByValue(static_cast<int64>(Stats.EvictionPolicy)),
			*StaticEnum<ERL5UnitRepresentation>()->GetNameStringByValue(static_cast<int64>(Stats.Representation)), *InUse, *Resident);
	};
	for (const TPair<TObjectKey<const UDNA3Asset>, TSharedRef<FRL5Residency>>& Each : Residencies)
	{
		ListOne(*Each.Value, false);
	}
	for (const TSharedRef<FRL5Residency>& Each : PendingRelease)
	{
		ListOne(*Each, true);
	}
	return Listed;
}

void URL5SharedRigs::AdvanceFrameEnd(double NowSeconds)
{
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyTickTime);
	const TOptional<FRL5FrameEnd> FrameEnd = MakeFrameEnd();
	AdvanceResidencies(NowSeconds, FrameEnd.GetPtrOrNull());
	// Behind every Advance, over the live map, a residency added during the walk included: no game code runs from here to
	// the return.
	for (const TPair<TObjectKey<const UDNA3Asset>, TSharedRef<FRL5Residency>>& Each : Residencies)
	{
		Each.Value->OnEndFrame(NowSeconds);
	}
#if WITH_EDITOR
	if (CompilingManager != nullptr)
	{
		CompilingManager->RecordNumRemainingAssets();
	}
#endif
}

TOptional<FRL5FrameEnd> URL5SharedRigs::MakeFrameEnd() const
{
	check(IsInGameThread());
	return WorldsInTick == 0 ? TOptional<FRL5FrameEnd>(FRL5FrameEnd()) : TOptional<FRL5FrameEnd>();
}

void URL5SharedRigs::OnWorldTickStart(UWorld*, ELevelTick, float)
{
	++WorldsInTick;
}

void URL5SharedRigs::OnWorldTickEnd(UWorld*, ELevelTick, float)
{
	// A tick that started before the subsystem listened ends with nothing counted.
	WorldsInTick = FMath::Max(WorldsInTick - 1, 0);
}

void URL5SharedRigs::AdvanceResidencies(double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	check(IsInGameThread());
	// A residency pending release hands its locked image back at the first frame's end behind its task, ahead of the
	// moves of a residency waiting for it, and with no frame end where nothing else holds its rig. Both walks are over
	// copies, as the post-evaluation a move's join runs may bind a component, and a Bind may add a residency.
	const TArray<TSharedRef<FRL5Residency>, TInlineAllocator<32>> Pending(PendingRelease);
	for (const TSharedRef<FRL5Residency>& Each : Pending)
	{
		if (FrameEnd != nullptr || !Each->IsRigHeld())
		{
			Each->ReleaseCompletedTask(FrameEnd);
		}
	}
	TArray<TSharedRef<FRL5Residency>, TInlineAllocator<32>> Standing;
	Residencies.GenerateValueArray(Standing);
	for (const TSharedRef<FRL5Residency>& Each : Standing)
	{
		Each->Advance(NowSeconds, FrameEnd);
	}
	PendingRelease.RemoveAll([](const TSharedRef<FRL5Residency>& Residency)
	{
		// A rig a task made and nothing took is the task's alone.
		return (!Residency->HasTaskInFlight() || Residency->IsTaskComplete()) && !Residency->GetImage()->HasFetchInFlight() && !Residency->IsRigHeld();
	});
#if STATS
	int32 NumRigs = 0;
	int32 NumTasks = 0;
	uint64 NumBytes = 0;
	for (const TPair<TObjectKey<const UDNA3Asset>, TSharedRef<FRL5Residency>>& Each : Residencies)
	{
		NumRigs += Each.Value->GetRig().Rig.IsValid() ? 1 : 0;
		NumTasks += Each.Value->HasTaskInFlight() ? 1 : 0;
		NumBytes += Each.Value->GetResidentSize();
	}
	// A residency pending release whose image is locked adds the count it last took.
	for (const TSharedRef<FRL5Residency>& Each : PendingRelease)
	{
		Each->RecordResidentSize();
		NumBytes += Each->GetResidentSize();
	}
	SET_DWORD_STAT(STAT_RigLogic5_ResidentRigCount, NumRigs);
	SET_DWORD_STAT(STAT_RigLogic5_TaskInFlightCount, NumTasks);
	SET_MEMORY_STAT(STAT_RigLogic5_ResidentImageBytes, NumBytes);
	SET_MEMORY_STAT_FName(ImageAllocatedBytesStat.GetName(), MemoryResources->Get(EDNA3MemoryCategory::Image)->GetCount().LiveBytes);
	SET_MEMORY_STAT_FName(RigAllocatedBytesStat.GetName(), MemoryResources->Get(EDNA3MemoryCategory::Rig)->GetCount().LiveBytes);
	SET_MEMORY_STAT_FName(InstanceAllocatedBytesStat.GetName(), MemoryResources->Get(EDNA3MemoryCategory::Instance)->GetCount().LiveBytes);
#endif
}

void URL5SharedRigs::OnEndFrame()
{
	AdvanceFrameEnd(FPlatformTime::Seconds());
}

void URL5SharedRigs::OnPostGarbageCollect()
{
	for (auto It = Residencies.CreateIterator(); It; ++It)
	{
		if (It->Key.ResolveObjectPtr() == nullptr)
		{
			QueueForRelease(It->Value);
			It.RemoveCurrent();
		}
		else
		{
			It->Value->Purge();
		}
	}
}

void URL5SharedRigs::QueueForRelease(const TSharedRef<FRL5Residency>& Residency)
{
	Residency->AdvanceBindGeneration();
	PendingRelease.Add(Residency);
}
