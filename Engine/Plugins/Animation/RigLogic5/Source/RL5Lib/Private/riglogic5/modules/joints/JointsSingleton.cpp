// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsSingleton.h"

#include "riglogic5/compiledunits/CompiledJointsSingletonUnit.h"
#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/modules/joints/JointsSource.h"

#include <dna3/DNA.h>
#include <dna3/Views.h>
#include <n2io/Unit.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace {

using CompiledSingletonFields = n2io::Reflect<format::CompiledJointsSingletonUnit>;

constexpr std::size_t kIdsArray =
    impl::arrayIndexOf<format::CompiledJointsSingletonUnit, CompiledSingletonFields::DeltaGroupIds>();
constexpr std::size_t kSlotsArray =
    impl::arrayIndexOf<format::CompiledJointsSingletonUnit, CompiledSingletonFields::DeltaGroupSlots>();

// Whether a restored delta group table is one readDeltaGroups captures: its slots each position of the table once, its
// ids ascending, an id the table repeats at its slots ascending.
bool groupsBounded(const DeltaGroupUnit& groups, MemoryResource* memRes) {
    Vector<std::uint8_t> seen{groups.slots.size(), std::uint8_t{}, memRes};
    for (std::size_t s = 0ul; s < groups.slots.size(); ++s) {
        const std::uint32_t slot = groups.slots[s];
        if ((slot >= seen.size()) || (seen[slot] != 0u)) {
            return false;
        }
        seen[slot] = 1u;
        const bool ordered = (s == 0ul) || precedes(groups.ids[s - 1ul], groups.ids[s]) ||
                             ((groups.ids[s - 1ul] == groups.ids[s]) && (groups.slots[s - 1ul] < slot));
        if (!ordered) {
            return false;
        }
    }
    return true;
}

}  // namespace

Result compileJointsSingleton(const Fragment& fragment, JointsComputeUnit* target) {
    target->unit = kSingletonUnitId;
    const n2io::Unit table = fragment.unit(dna3::units::deltaGroupIdTable, 0u);
    if (!table) {
        return Status::Ok;
    }
    if (table.status() != n2io::UnitStatus::Ready) {
        return Status::NotResident;
    }
    readDeltaGroups(fragment, &target->deltaGroups, target->memRes);
    return Status::Ok;
}

Result dumpJointsSingleton(const JointsComputeUnit& source, Fragment* fragment) {
    using Unit = format::CompiledJointsSingletonUnit;
    const DeltaGroupUnit* groups = source.deltaGroups.get();
    n2io::ResidentImage* image = dna3::ext::image(fragment);
    const bool dumped = (groups != nullptr) &&
                        impl::assignCompiledArray<Unit, offsetof(Unit, deltaGroupIds)>(
                            image,
                            0u,
                            ConstArrayView<PersistentId>{groups->ids.data(), groups->ids.size()}) &&
                        impl::assignCompiledArray<Unit, offsetof(Unit, deltaGroupSlots)>(
                            image,
                            0u,
                            ConstArrayView<std::uint32_t>{groups->slots.data(), groups->slots.size()});
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::deltaGroupIdTable};
}

Result restoreJointsSingleton(const Fragment& fragment, JointsComputeUnit* target) {
    using Unit = format::CompiledJointsSingletonUnit;
    const Result refused{Status::ModuleRefused, dna3::units::deltaGroupIdTable};
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(fragment, 0u), &arrays)) {
        return refused;
    }
    const std::size_t length = arrays.arrays[kIdsArray].length;
    if (arrays.arrays[kSlotsArray].length != length) {
        return refused;
    }
    DeltaGroupUnit* groups = target->deltaGroups.capture(target->memRes, DeltaGroupUnit::Lengths{length});
    if (groups == nullptr) {
        return refused;
    }
    if (length != 0u) {
        std::memcpy(groups->ids.data(), arrays.view<PersistentId>(kIdsArray).data(), length * sizeof(PersistentId));
        std::memcpy(groups->slots.data(), arrays.view<std::uint32_t>(kSlotsArray).data(), length * sizeof(std::uint32_t));
    }
    target->unit = kSingletonUnitId;
    return groupsBounded(*groups, target->memRes) ? Result{Status::Ok} : refused;
}

Result lackedGroupVerdict(const Fragment& fragment, PersistentId group, bool restored) {
    const Result lacking{Status::ModuleRefused, dna3::units::deltaGroupIdTable};
    if (restored) {
        return lacking;
    }
    const n2io::Unit table = fragment.unit(dna3::units::deltaGroupIdTable, 0u);
    if (!table) {
        return Status::Ok;
    }
    if (table.status() != n2io::UnitStatus::Ready) {
        return Result{Status::NotResident, dna3::units::deltaGroupIdTable};
    }
    // The table's own slot map finds the slot of `group`'s ordinal; another fragment's group may share it.
    const auto ids = fragment.deltaGroups().ids();
    const n2io::LengthType slot = ids.slot(group);
    return ((slot < ids.length()) && (ids[slot] == group)) ? lacking : Result{Status::Ok};
}

}  // namespace rl5
