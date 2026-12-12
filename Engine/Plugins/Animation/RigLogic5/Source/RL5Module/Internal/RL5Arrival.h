// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

#include "RL5KeptAlive.h"
#include "RL5MeshMapping.h"
#include "RL5SharedRig.h"

#include <n2io/PersistentId.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/riglogic/Compilation.h>
#include <riglogic5/riglogic/CompiledUnits.h>
#include <riglogic5/riglogic/EvaluationPlan.h>
#include <riglogic5/types/Status.h>

class FDNA3LockedImage;
class FRL5RigLogic;

namespace dna3
{
	class Fragment;
}

namespace UE::RL5Module::Private
{
	// The first own LOD of Fragment that the rig's LODs from RigLOD to its last evaluate it at, as the rig holds it.
	uint32 OwnFirstLODAt(const FRL5SharedRig::FFragmentLODs& Fragment, FRL5RigLOD RigLOD);
}

// Which of the rig's live holders a listing takes: every one, or those with no mapping.
enum class ERL5HolderFilter : uint8
{
	Live,
	Unmapped,
};

// One fragment's part of an arrival: the ids its reserve and its compile name, one per (chunk, unit type a module of the
// rig is registered under), and the reservation its first reserve makes, every reserve fills and its compile reads.
struct FRL5Reserving
{
	// The locked image's: valid while the locked image moves with the arrival.
	const dna3::Fragment* Fragment = nullptr;
	TArray<rl5::CompilationId> Ids;
	pma::ScopedPtr<rl5::Reservation> Reservation;
};

// What a task does to a rig that stands, from its launch to its publish; it moves with the locked image. The passes and
// their order are the residency's, stated in RL5Residency.cpp.
struct FRL5Arrival
{
	enum class EPass : uint8
	{
		Gate,
		Compile,
		Link,
		Map,
	};

	// Pass Gate's, on the task: each fragment's ids at every chunk whose set holds an own LOD the rig LODs [FirstLOD,
	// EndLOD) add and none of the rig's from EndLOD on; EvictUnusedLODs retires the same ids.
	void NameUnits(const FDNA3LockedImage& Locked);
	// Pass Compile's, on the task: each fragment's ids compiled in one call and amended into a new Plan.
	void Compile(const FDNA3LockedImage& Locked);
	// Behind Compile, on the task: where bReadsNames, the names read anew where it compiled every id; whether it read
	// them.
	bool ReadNames(const FDNA3LockedImage& Locked, n2io::PersistentId Composition);
	// Pass Link's, and Compile's behind it, on the task: Plan linked and the holders mapped from it; refused, the
	// arrival's units end here, its rig standing.
	void Link();
	// Pass Map's, on the task: the holders mapped whole from FirstLOD from the rig's own plan.
	void Map();
	// One reserve per fragment, each into its reservation, made from Locked's Rig category where it holds none; false,
	// Result the refusal, where one is refused. At a frame end.
	bool Reserve(FRL5RigLogic& RigLogic, const FDNA3LockedImage& Locked);
	// Retires every id the arrival names: takes back what it reserved and no schedule published. At a frame end.
	void GiveUp(FRL5RigLogic& RigLogic) const;
	// Discards each reservation, which closes its opening of the rig, and frees it on the release's worker, ahead of
	// the rig's end; the ids stay. None is ended twice. The number ended. At a frame end.
	uint32 EndReservations(FRL5RigLogic& RigLogic);

	// The residency's rig, never the last reference while the residency stands. Declared first: the reservations and
	// the plan, which hold its units, end ahead of it.
	TSharedPtr<const FRL5SharedRig> Rig;
	EPass Pass = EPass::Map;
	FRL5RigLOD FirstLOD;
	FRL5RigLOD EndLOD;
	// The residency's at the launch.
	rl5::UnitRepresentation Representation = rl5::UnitRepresentation::Source;
	// Its fetch and its gate ask the names' units, and the pass behind them reads the names: set where the rig reads its
	// names (FRL5SharedRig::GetNames), and for the pass Map that makes it read them.
	bool bReadsNames = false;
	// A reserve's picture of the rig is frozen at that reserve, so a unit naming an object a later fragment of the same
	// arrival brought is NotResident: set where its compile was asked again once, every fragment reserved again.
	bool bReservedAgain = false;
	// One per fragment with units to reserve.
	TArray<FRL5Reserving> Reservations;
	// From pass Compile's amends to the schedule that publishes them, then what that schedule left in it.
	pma::ScopedPtr<rl5::EvaluationPlan> Plan;
	// The first reserve, compile, amend or link that did not answer Ok, and which one it was.
	rl5::Result Result;
	const TCHAR* RefusedBy = TEXT("");
	// The rl5::Compilation::status of the first refused entry of the compile Result holds; Ok where Result is no compile's. A compile NotResident with
	// it not Ok waits for its module's source, which a fetch under Compiled never brings.
	rl5::CompilationStatus CompiledStatus = rl5::CompilationStatus::Ok;
	// Read by pass Compile, or by pass Map where bReadsNames; unset: the rig's.
	TOptional<FRL5RigNames> Names;
	// The meshes whose holders the pass maps, as listed at its launch, each holder's capture, and the mapping the pass
	// made from it, null for none: the publish swaps it for what the mesh's holder holds where that holder's capture is
	// still the one listed.
	TArray<TObjectKey<const USkeletalMesh>> HolderKeys;
	TArray<TSharedRef<const FRL5MeshCapture>> Meshes;
	TArray<TSharedPtr<const FRL5MeshMapping>> Mappings;
	// Each listed holder's FRL5PublishedMapping::Record, parsed by the pass where unset; the publish hands it back with
	// the mapping.
	TArray<TOptional<FRL5RecordVerdict>> Records;
	template <typename FWrite>
	void ForTestRecord([[maybe_unused]] FWrite&& Write)
	{
#if WITH_DEV_AUTOMATION_TESTS
		Write(Counts);
#endif
	}

#if WITH_DEV_AUTOMATION_TESTS
	// The rig's test record, set by the publish.
	TSharedPtr<FRL5ReleaseCounts> Counts;
#endif

private:
	void MapHolders(const FRL5RigLogic& RigLogic, const rl5::EvaluationPlan& Plan);
};
