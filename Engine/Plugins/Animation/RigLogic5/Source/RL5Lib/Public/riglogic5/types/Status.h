// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/types/Aliases.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// Every fallible operation returns a Result; nothing throws. `data` carries the one number the
// code names, zero otherwise.
enum class Status : std::uint16_t {
    Ok = 0,
    NullArgument,
    InvalidConfiguration,
    // A unit the call reads is listed and not loaded: the fragment's descriptor, a unit a module reads or the
    // slot widths of an id table its unit is compiled from are read from, or at compile the table of an object
    // still pending; or a descriptor the call reads, loaded, ends ahead of its number of LODs, which no load ends: the
    // fragment's at reserve and compile, at create and validate a member's that the composition's pairing reads; or at
    // evaluate, a LOD that has no plan (`RigLogic::resident`).
    NotResident,
    // A PersistentId that resolves to no object of the expected kind in the resident fragments: a
    // bind's, a setter's or a module port's, which compile answers as NotResident where the object may
    // still be assigned (`RigLogic::compile`), and as it is otherwise; `data` = the unit type there.
    UnknownObject,
    // A fragment the rig is not made of, handed to reserve: one of another database than the rig's or, under a
    // `composition`, of an asset that is neither the composing one nor a member the composition names; another
    // fragment than the one the id handed beside it names; at retire and `RigLogic::resident` one the rig was never shown.
    UnknownFragment,
    UnknownLOD,
    // A unit type no module of the rig is registered under, in the id handed to reserve, retire or `RigLogic::resident`.
    UnknownUnitType,
    UnknownLane,
    UnknownStep,
    UnknownThread,
    // An address space would need more than 65535 slots after this reserve; `data` = the space.
    SlotCeilingExceeded,
    // At the link, a LOD's plan would hold more steps, clears, dependency entries or units than `PlanIndex` holds,
    // or name a chunk past it; `data` = the LOD.
    PlanCeilingExceeded,
    // The order of the steps the declared ports require has a cycle, or leaves a read's place among
    // the writers of its slot undecided; `data` = the unit type that closed it, or the reader's.
    PortCycle,
    // A compute module's build refused its data, or its `differentiate` a request with any verdict but
    // NotDifferentiable, or it added other entries than its first call of the request, or the rig's create refused its
    // ModuleMetadata; `data` = the unit type.
    ModuleRefused,
    // A write to a slot that some module's declared write set owns, or owned before its unit
    // was retired: a host setter's, or at the plan a second chunk's outside Transform; `data` = the unit
    // type of one of the slot's first two writers: the plan's where the other is a unit of the rig the link keeps, else
    // the restored one where it alone is restored, else the second; zero for a setter.
    SlotWrittenByModule,
    // The instance or binding was made against an earlier rig generation.
    StaleGeneration,
    // At compile, the reservation holds no reserve of the id by the rig for the fragment; at amend, the compilation
    // holds no compile by the rig that answered Ok.
    StaleReservation,
    // The plan holds another rig's units, or at schedule no link made by this rig since its last reserve,
    // retire or schedule that answered Ok.
    StalePlan,
    // At schedule, the plan leaves out a unit of a fragment a reservation is open for - filled by a reserve and
    // neither discarded nor filled again - which a compile over it may read; `data` = that unit's type. At reserve,
    // the reservation handed holds an opening of another rig; `data` = zero.
    ReservationOpen,
    // A step whose module does not differentiate lies between the variables and the requested
    // outputs; `data` = the unit type. Also a module's own answer from the default `differentiate`.
    NotDifferentiable,
    // The operation exists in the API and is not implemented yet.
    NotImplemented,
    // CompiledUnits::validate and the static RigLogic::dump return it, a reserve and a compile never; `data` = the
    // CompilationStatus reason.
    CompiledUnitRefused,
    // A module's build refused a unit whose groups need kernels of the rig's rotation sequence, one this build does not
    // support (it compiled no kernels for it); `data` = the tdm::rot_seq.
    RotationSequenceNotSupported
};

// The enumerator's spelling, "Unknown" for a value outside the enumeration: a view of a literal, valid for the
// program's life, whose bytes end in a zero.
RL5API StringView statusName(Status status);

struct Result {
    Status status;
    std::size_t data;

    Result() :
        status{Status::Ok},
        data{} {
    }

    // Implicit on purpose: a bare code is a complete verdict, so `return Status::UnknownLane;` and
    // `result == Status::Ok` read as they should.
    Result(Status status_) :
        status{status_},
        data{} {
    }

    Result(Status status_, std::size_t data_) :
        status{status_},
        data{data_} {
    }

    explicit operator bool() const {
        return status == Status::Ok;
    }
};

inline bool operator==(Result a, Result b) {
    return a.status == b.status && a.data == b.data;
}

inline bool operator!=(Result a, Result b) {
    return !(a == b);
}

}  // namespace rl5
