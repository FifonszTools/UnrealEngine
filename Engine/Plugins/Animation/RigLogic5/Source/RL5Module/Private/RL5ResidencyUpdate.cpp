// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5ResidencyUpdate.h"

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
	// Whether Set holds one of OwnLODs; MAX_uint32, the LOD of a rig LOD that pairs none, is held by no set.
	bool HoldsOneOf(const dna3::LODSet& Set, TConstArrayView<uint32> OwnLODs)
	{
		for (const uint32 OwnLOD : OwnLODs)
		{
			if (OwnLOD != MAX_uint32 && Set.activeAt(OwnLOD))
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

void FRL5ResidencyUpdate::ListUnitIds(const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
{
	const dna3::DNA& DNA = Locked.GetDNA();
	const TConstArrayView<rl5::UnitType> UnitTypes = Rig->GetRigLogic().GetUnitTypes();
	// The rig's LODs the limit evaluates: the window's, [FirstLOD, AskedEnd), then those the rig keeps.
	const uint32 NumLODs = Rig->GetLODLimit().Max + 1u;
	const uint32 AskedEnd = FMath::Min(EndLOD.Value, NumLODs);
	if (FirstLOD.Value >= AskedEnd)
	{
		return;
	}
	const TArray<uint32> MemberAssetIds = UE::DNA3Module::GetCompositionAssetIds(Locked, Composition);
	TArray<uint32, TInlineAllocator<16>> PairedLODs;
	for (const dna3::Fragment* Fragment : DNA.fragments())
	{
		PairedLODs.Reset();
		for (uint32 LOD = FirstLOD.Value; LOD < NumLODs; ++LOD)
		{
			PairedLODs.Add(FRL5RigLogic::PairedLODOf(DNA, Composition, MemberAssetIds, *Fragment, LOD));
		}
		const TConstArrayView<uint32> Paired(PairedLODs);
		const TConstArrayView<uint32> Asked = Paired.Slice(0, static_cast<int32>(AskedEnd - FirstLOD.Value));
		const TConstArrayView<uint32> Kept = Paired.Slice(Asked.Num(), Paired.Num() - Asked.Num());
		bool bAdds = false;
		for (const uint32 OwnLOD : Asked)
		{
			bAdds |= OwnLOD != MAX_uint32 && !Kept.Contains(OwnLOD);
		}
		if (!bAdds)
		{
			continue;
		}
		// The chunks whose set, read as the library reads it to give a LOD its plan, holds an own LOD a rig LOD of the
		// window pairs and none a LOD the rig keeps pairs, LOD by LOD as the library's filter fetches them: never one of an
		// own LOD between two paired ones. The library's reserve orders the ids itself.
		const dna3::LODSets Sets(Fragment->descriptor());
		FRL5Reserving& Reserving = Reservations.AddDefaulted_GetRef();
		Reserving.Fragment = Fragment;
		for (uint32 Chunk = FMath::Min(Fragment->unitIdSpan(), static_cast<uint32>(Sets.numChunks())); Chunk-- > 0u;)
		{
			dna3::LODSet Set{};
			if (!Sets.setOf(Chunk, &Set) || !HoldsOneOf(Set, Asked) || HoldsOneOf(Set, Kept))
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

void FRL5ResidencyUpdate::Compile(const FDNA3LockedImage& Locked)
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

bool FRL5ResidencyUpdate::CaptureRigNames(const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
{
	if (!bReadsNames || !Result)
	{
		return false;
	}
	Names.Emplace(FRL5RigNames::Read(Locked, static_cast<uint32>(Rig->GetRigLogic().GetLibraryRig().lods().length()), Composition));
	return true;
}

void FRL5ResidencyUpdate::Link()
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
		Holders = FRL5HolderListing();
	}
}

void FRL5ResidencyUpdate::Map()
{
	using namespace UE::RL5Module::Private;

	const FRL5RigLogic& RigLogic = Rig->GetRigLogic();
	if (Pass == EPass::Map)
	{
		// What the schedule left in the plan: the rig's former plans and the units it no longer keeps.
		Plan.reset();
	}
	else if (Plan.get() == nullptr)
	{
		// Behind a refused Link, which ended the holders.
		return;
	}
	const rl5::EvaluationPlan& FromPlan = Plan.get() != nullptr ? *Plan : *RigLogic.GetLibraryRig().plan();
	// The names this pass read, else the rig's.
	const FRL5RigNames* RigNames = Names.IsSet() ? &Names.GetValue() : Rig->GetNames();
	Mappings.Reset();
	for (int32 Index = 0; Index < Holders.Meshes.Num(); ++Index)
	{
		const FRL5MeshCapture& Mesh = *Holders.Meshes[Index];
		TOptional<FRL5RecordVerdict>& Record = Holders.Records[Index];
		if (!Record.IsSet())
		{
			Record.Emplace(RecordOf(Mesh, Rig->GetRecordKey()));
		}
		Mappings.Add(MappingOf(Record.GetValue(), RigNames, Mesh, RigLogic, FromPlan, FirstLOD));
	}
}

bool FRL5ResidencyUpdate::Reserve(FRL5RigLogic& RigLogic, const FDNA3LockedImage& Locked)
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

void FRL5ResidencyUpdate::RetireIds(FRL5RigLogic& RigLogic) const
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

uint32 FRL5ResidencyUpdate::EndReservations(FRL5RigLogic& RigLogic)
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
