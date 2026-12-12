// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5Arrival.h"

#include "DNA3Image.h"
#include "DNA3Module.h"
#include "RL5MeshMapping.h"
#include "RL5MeshNames.h"
#include "RL5Module.h"
#include "RL5Release.h"
#include "RL5RigLogic.h"
#include "Stats/Stats.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/LODSets.h>
#include <riglogic5/riglogic/RigLogic.h>

DECLARE_CYCLE_STAT(TEXT("Residency Arrival Reserve Time"), STAT_RigLogic5_ResidencyArrivalReserveTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Residency Arrival Compile Time"), STAT_RigLogic5_ResidencyArrivalCompileTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Residency Arrival Link Time"), STAT_RigLogic5_ResidencyArrivalLinkTime, STATGROUP_RigLogic5);

namespace
{
	// Whether Set holds a LOD of [First, Last]; Last may be MAX_uint32.
	bool HoldsALODIn(const dna3::LODSet& Set, uint32 First, uint32 Last)
	{
		const uint64 End = static_cast<uint64>(FMath::Min(Last, Set.span.last)) + 1u;
		for (uint64 LOD = FMath::Max(First, Set.span.first); LOD < End; ++LOD)
		{
			if (Set.activeAt(static_cast<uint32>(LOD)))
			{
				return true;
			}
		}
		return false;
	}

	// The status of the first entry Compilation holds whose compile did not answer Ok; Ok where none did, as a refusal
	// ahead of every entry leaves it.
	rl5::CompilationStatus FirstRefusedStatus(const rl5::Compilation& Compilation)
	{
		for (std::size_t Entry = 0u; Entry < Compilation.length(); ++Entry)
		{
			if (!Compilation.result(Entry))
			{
				return Compilation.status(Entry);
			}
		}
		return rl5::CompilationStatus::Ok;
	}
}

uint32 UE::RL5Module::Private::OwnFirstLODAt(const FRL5SharedRig::FFragmentLODs& Fragment, FRL5RigLOD RigLOD)
{
	return RigLOD.Value < static_cast<uint32>(Fragment.OwnFirstLODs.Num()) ? Fragment.OwnFirstLODs[RigLOD.Value] : 0u;
}

void FRL5Arrival::NameUnits(const FDNA3LockedImage& Locked)
{
	using namespace UE::RL5Module::Private;

	const TConstArrayView<rl5::UnitType> UnitTypes = Rig->GetRigLogic().GetUnitTypes();
	for (const FRL5SharedRig::FFragmentLODs& Each : Rig->GetFragmentLODs())
	{
		const uint32 OwnFirstLOD = OwnFirstLODAt(Each, FirstLOD);
		const uint32 OwnEndLOD = OwnFirstLODAt(Each, EndLOD);
		const dna3::Fragment* Fragment = OwnFirstLOD < OwnEndLOD ? Locked.GetDNA().find(Each.AssetId, Each.FragmentId) : nullptr;
		if (Fragment == nullptr)
		{
			continue;
		}
		// The chunks whose set, read as the library reads it to give a LOD its plan, holds an own LOD of [OwnFirstLOD,
		// OwnEndLOD) and none the rig keeps from OwnEndLOD on: in the layout dna3algo::setLODRanges writes, those below the
		// declared LODs and those that state one LOD alone. The library's reserve orders the ids itself.
		const dna3::LODSets Sets(Fragment->descriptor());
		FRL5Reserving& Reserving = Reservations.AddDefaulted_GetRef();
		Reserving.Fragment = Fragment;
		for (uint32 Chunk = FMath::Min(Fragment->unitIdSpan(), static_cast<uint32>(Sets.numChunks())); Chunk-- > 0u;)
		{
			dna3::LODSet Set{};
			if (!Sets.setOf(Chunk, &Set) || !HoldsALODIn(Set, OwnFirstLOD, OwnEndLOD - 1u) || HoldsALODIn(Set, OwnEndLOD, Each.OwnLastLOD))
			{
				continue;
			}
			for (const rl5::UnitType UnitType : UnitTypes)
			{
				Reserving.Ids.Add(rl5::CompilationId{Fragment->assetId(), Fragment->fragmentId(), Chunk, UnitType});
			}
		}
	}
}

void FRL5Arrival::Compile(const FDNA3LockedImage& Locked)
{
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyArrivalCompileTime);
	const FRL5RigLogic& RigLogic = Rig->GetRigLogic();
	// One compilation is reused for every fragment: each amend leaves it empty, moving the units into the plan on its resource.
	const pma::ScopedPtr<rl5::Compilation> Compilation = pma::makeScoped<rl5::Compilation>(Locked.GetMemoryResources()->Get(EDNA3MemoryCategory::Rig));
	Plan = pma::makeScoped<rl5::EvaluationPlan>(Locked.GetMemoryResources()->Get(EDNA3MemoryCategory::Rig));
	for (int32 Index = 0; Result && Index < Reservations.Num(); ++Index)
	{
		const FRL5Reserving& Each = Reservations[Index];
		// A fragment with no ids is neither compiled nor amended: an amend over a compile of no ids is StaleReservation.
		if (Each.Ids.IsEmpty())
		{
			continue;
		}
		// One compile of the fragment's ids answers its first refusal in their order; the amend behind an Ok hands every
		// unit to the plan in that order.
		rl5::Result Done = RigLogic.GetLibraryRig().compile(*Each.Fragment, *Each.Reservation, rl5::ConstArrayView<rl5::CompilationId>(Each.Ids.GetData(), static_cast<std::size_t>(Each.Ids.Num())), Compilation.get());
		CompiledStatus = Done ? rl5::CompilationStatus::Ok : FirstRefusedStatus(*Compilation);
		const TCHAR* By = TEXT("a compile");
		if (Done)
		{
			Done = RigLogic.Amend(Compilation.get(), Plan.get());
			By = TEXT("an amend");
		}
		if (!Done)
		{
			Result = Done;
			RefusedBy = By;
		}
	}
}

bool FRL5Arrival::ReadNames(const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
{
	if (!bReadsNames || !Result)
	{
		return false;
	}
	Names.Emplace(FRL5RigNames::Read(Locked, Rig->GetRigLogic().GetLibraryRig().lods(), Composition));
	return true;
}

void FRL5Arrival::Link()
{
	const FRL5RigLogic& RigLogic = Rig->GetRigLogic();
	if (Result)
	{
		SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyArrivalLinkTime);
		Result = RigLogic.Link(Plan.get());
		RefusedBy = Result ? TEXT("") : TEXT("the plan's link");
	}
	if (!Result)
	{
		Plan.reset();
		Mappings.Empty();
		Meshes.Empty();
		HolderKeys.Empty();
		Records.Empty();
		return;
	}
	MapHolders(RigLogic, *Plan);
}

void FRL5Arrival::Map()
{
	const FRL5RigLogic& RigLogic = Rig->GetRigLogic();
	// What the schedule left in the plan: the rig's former plans and the units it no longer keeps.
	Plan.reset();
	MapHolders(RigLogic, *RigLogic.GetLibraryRig().plan());
}

void FRL5Arrival::MapHolders(const FRL5RigLogic& RigLogic, const rl5::EvaluationPlan& FromPlan)
{
	using namespace UE::RL5Module::Private;

	// A holder's record, else the names this pass read, else the rig's; neither: no mapping, for the residency to judge.
	const FRL5RigNames* RigNames = Names.IsSet() ? &Names.GetValue() : Rig->GetNames();
	Mappings.Reset();
	for (int32 Index = 0; Index < Meshes.Num(); ++Index)
	{
		const FRL5MeshCapture& Mesh = *Meshes[Index];
		TOptional<FRL5RecordVerdict>& Record = Records[Index];
		if (!Record.IsSet())
		{
			Record.Emplace(RecordOf(Mesh, Rig->GetRecordKey()));
		}
		const FRL5RecordVerdict& Verdict = Record.GetValue();
		Mappings.Add(Verdict.HasValue() ? FRL5MeshMapping::Create(RigLogic, FromPlan, *Verdict.GetValue(), Mesh, FirstLOD).ToSharedPtr()
			: RigNames != nullptr ? FRL5MeshMapping::Create(RigLogic, FromPlan, FRL5MeshNames::Resolve(*RigNames, Mesh), Mesh, FirstLOD).ToSharedPtr()
			: TSharedPtr<const FRL5MeshMapping>());
	}
}

bool FRL5Arrival::Reserve(FRL5RigLogic& RigLogic, const FDNA3LockedImage& Locked)
{
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ResidencyArrivalReserveTime);
	check(IsInGameThread());
	for (FRL5Reserving& Each : Reservations)
	{
		// Reserved again, the reservation is filled anew, which closes the opening it held: a new one would leave that open.
		if (Each.Reservation.get() == nullptr)
		{
			Each.Reservation = pma::makeScoped<rl5::Reservation>(Locked.GetMemoryResources()->Get(EDNA3MemoryCategory::Rig));
		}
		const rl5::Result Reserved = RigLogic.Reserve(*Each.Fragment, Each.Ids, Each.Reservation.get());
		if (!Reserved)
		{
			Result = Reserved;
			RefusedBy = TEXT("a reserve");
			return false;
		}
	}
	return true;
}

void FRL5Arrival::GiveUp(FRL5RigLogic& RigLogic) const
{
	check(IsInGameThread());
	for (const FRL5Reserving& Each : Reservations)
	{
		for (const rl5::CompilationId& Id : Each.Ids)
		{
			RigLogic.Retire(Id);
		}
	}
}

uint32 FRL5Arrival::EndReservations(FRL5RigLogic& RigLogic)
{
	check(IsInGameThread());
	TArray<pma::ScopedPtr<rl5::Reservation>> Ended;
	for (FRL5Reserving& Each : Reservations)
	{
		if (Each.Reservation.get() != nullptr)
		{
			// One whose reserve was refused holds no opening: StaleReservation, nothing changed.
			RigLogic.Discard(Each.Reservation.get());
			Ended.Add(MoveTemp(Each.Reservation));
		}
	}
	const uint32 NumEnded = static_cast<uint32>(Ended.Num());
	// Each holds a copy of the rig's slot tables, whose end writes nothing of the rig: freed on the release's worker,
	// launched while the residency's reference to the rig stands.
	if (NumEnded > 0u)
	{
		FRL5Residency::ReleaseOnAWorker(MoveTemp(Ended));
	}
	return NumEnded;
}
