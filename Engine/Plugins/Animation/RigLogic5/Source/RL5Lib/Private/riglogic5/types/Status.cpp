// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/types/Status.h"

#include "riglogic5/riglogic/Compilation.h"

#include <cstddef>

namespace rl5 {

namespace {

template<std::size_t N>
StringView literal(const char (&text)[N]) {
    return {text, N - 1u};
}

}  // namespace

// An enumerator without a case fails the gcc and clang compile even where warnings stay warnings.
#if defined(__GNUC__) || defined(__clang__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic error "-Wswitch"
#endif
StringView statusName(Status status) {
    switch (status) {
    case Status::Ok:
        return literal("Ok");
    case Status::NullArgument:
        return literal("NullArgument");
    case Status::InvalidConfiguration:
        return literal("InvalidConfiguration");
    case Status::NotResident:
        return literal("NotResident");
    case Status::UnknownObject:
        return literal("UnknownObject");
    case Status::UnknownFragment:
        return literal("UnknownFragment");
    case Status::UnknownLOD:
        return literal("UnknownLOD");
    case Status::UnknownUnitType:
        return literal("UnknownUnitType");
    case Status::UnknownLane:
        return literal("UnknownLane");
    case Status::UnknownStep:
        return literal("UnknownStep");
    case Status::UnknownThread:
        return literal("UnknownThread");
    case Status::SlotCeilingExceeded:
        return literal("SlotCeilingExceeded");
    case Status::PlanCeilingExceeded:
        return literal("PlanCeilingExceeded");
    case Status::PortCycle:
        return literal("PortCycle");
    case Status::ModuleRefused:
        return literal("ModuleRefused");
    case Status::SlotWrittenByModule:
        return literal("SlotWrittenByModule");
    case Status::StaleGeneration:
        return literal("StaleGeneration");
    case Status::StaleReservation:
        return literal("StaleReservation");
    case Status::StalePlan:
        return literal("StalePlan");
    case Status::ReservationOpen:
        return literal("ReservationOpen");
    case Status::NotDifferentiable:
        return literal("NotDifferentiable");
    case Status::NotImplemented:
        return literal("NotImplemented");
    case Status::CompiledUnitRefused:
        return literal("CompiledUnitRefused");
    case Status::RotationSequenceNotSupported:
        return literal("RotationSequenceNotSupported");
    }
    return literal("Unknown");
}

StringView compilationStatusName(CompilationStatus status) {
    switch (status) {
    case CompilationStatus::Ok:
        return literal("Ok");
    case CompilationStatus::Build:
        return literal("Build");
    case CompilationStatus::Configuration:
        return literal("Configuration");
    case CompilationStatus::BlockLayout:
        return literal("BlockLayout");
    case CompilationStatus::Source:
        return literal("Source");
    case CompilationStatus::Damaged:
        return literal("Damaged");
    case CompilationStatus::Content:
        return literal("Content");
    case CompilationStatus::Adapted:
        return literal("Adapted");
    }
    return literal("Unknown");
}
#if defined(__GNUC__) || defined(__clang__)
    #pragma GCC diagnostic pop
#endif

}  // namespace rl5
