// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

namespace {

constexpr std::uint32_t kUnmarked = ~0u;

bool within(std::uint64_t first, std::uint64_t length, std::size_t size) {
    return first + length <= size;
}

bool isFlag(std::uint8_t value) {
    return value <= 1u;
}

// A span of `length` slots from `first`, none of them kInvalidSlot.
bool isSlotSpan(std::uint64_t first, std::uint64_t length) {
    return first + length <= kInvalidSlot;
}

bool entryBounded(const ConstraintsCompiledTables& tables, const TransformLayout& layout, const ConstraintsEntry& entry) {
    bool bounded = (static_cast<std::uint8_t>(entry.type) <= static_cast<std::uint8_t>(ConstraintKind::Aim)) &&
                   (static_cast<std::size_t>(entry.interpolation) < dna3::kNumInterpolationModes) &&
                   (static_cast<std::size_t>(entry.upMode) < dna3::kNumWorldUpModes) && (entry.padding == 0u) &&
                   within(entry.targetsFirst, entry.numTargets, tables.targets.size()) &&
                   within(entry.upPathFirst, entry.numUpPathSteps, tables.steps.size()) &&
                   ((entry.constrained < tables.joints.size()) || (entry.constrained == kNoConstraintJoint)) &&
                   isFlag(entry.writesTranslation) && isFlag(entry.writesRotation);
    for (std::size_t c = layout.scaleOffset; c < kWidestTransformStride; ++c) {
        bounded = bounded && (entry.writes[c] == kInvalidSlot);
    }
    if (entry.type == ConstraintKind::Aim) {
        const std::uint64_t x = entry.constrainedTranslation[0];
        bounded = bounded && (entry.constrainedTranslation[1] == x + 1u) && (entry.constrainedTranslation[2] == x + 2u) &&
                  isSlotSpan(x, 3u);
    } else {
        for (const Slot slot : entry.constrainedTranslation) {
            bounded = bounded && (slot == kInvalidSlot);
        }
    }
    return bounded;
}

bool recordsBounded(const ConstraintsCompiledTables& tables, const TransformLayout& layout) {
    for (const ConstraintsEntry& entry : tables.entries) {
        if (!entryBounded(tables, layout, entry)) {
            return false;
        }
    }
    for (const ConstraintsTarget& target : tables.targets) {
        if ((target.padding != 0u) || !within(target.pathFirst, target.numPathSteps, tables.steps.size())) {
            return false;
        }
    }
    for (const ConstraintsPathStep& step : tables.steps) {
        if ((step.joint >= tables.joints.size()) || !isFlag(step.inverse) || (step.padding[0] != 0u) || (step.padding[1] != 0u) ||
            (step.padding[2] != 0u)) {
            return false;
        }
    }
    for (const ConstraintsJoint& joint : tables.joints) {
        if (joint.padding != 0u) {
            return false;
        }
    }
    return true;
}

// The groups back to back over both lists, each ending at its list's length; every group joint's joint in `joints`,
// its span below kInvalidSlot and `listedBy` no later group.
bool groupsBounded(const ConstraintsCompiledTables& tables, Slot stride) {
    std::uint64_t entriesEnd = 0u;
    std::uint64_t jointsEnd = 0u;
    for (std::size_t r = 0ul; r < tables.groups.size(); ++r) {
        const ConstraintsGroup& group = tables.groups[r];
        if ((group.entriesFirst != entriesEnd) || (group.jointsFirst != jointsEnd)) {
            return false;
        }
        entriesEnd += group.numEntries;
        jointsEnd += group.numJoints;
        if ((entriesEnd > tables.groupEntries.size()) || (jointsEnd > tables.groupJoints.size())) {
            return false;
        }
        for (std::uint32_t k = 0u; k < group.numJoints; ++k) {
            // Within the list, so within std::size_t.
            const ConstraintsGroupJoint& listed = tables.groupJoints[std::size_t{group.jointsFirst} + k];
            if ((listed.joint >= tables.joints.size()) || ((listed.listedBy > r) && (listed.listedBy != kNoConstraintGroup)) ||
                !isSlotSpan(tables.joints[listed.joint].first, stride)) {
                return false;
            }
        }
    }
    return (entriesEnd == tables.groupEntries.size()) && (jointsEnd == tables.groupJoints.size());
}

// The targets back to back over the entries, the steps over each entry's targets' paths and then its up path, each list
// ending at its length, and every joint some step's: no record lies past the ones an index reaches. Reads spans
// recordsBounded passed; `marks` all kUnmarked.
bool listsTight(const ConstraintsCompiledTables& tables, Vector<std::uint32_t>* marks) {
    std::uint64_t targetsEnd = 0u;
    std::uint64_t stepsEnd = 0u;
    for (const ConstraintsEntry& entry : tables.entries) {
        if (entry.targetsFirst != targetsEnd) {
            return false;
        }
        targetsEnd += entry.numTargets;
        for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
            const ConstraintsTarget& target = tables.targets[std::size_t{entry.targetsFirst} + t];
            if ((target.numPathSteps != 0u) && (target.pathFirst != stepsEnd)) {
                return false;
            }
            stepsEnd += target.numPathSteps;
        }
        if ((entry.numUpPathSteps != 0u) && (entry.upPathFirst != stepsEnd)) {
            return false;
        }
        stepsEnd += entry.numUpPathSteps;
    }
    if ((targetsEnd != tables.targets.size()) || (stepsEnd != tables.steps.size())) {
        return false;
    }
    for (const ConstraintsPathStep& step : tables.steps) {
        (*marks)[step.joint] = 0u;
    }
    return std::find(marks->begin(), marks->begin() + static_cast<std::ptrdiff_t>(tables.joints.size()), kUnmarked) ==
           marks->begin() + static_cast<std::ptrdiff_t>(tables.joints.size());
}

// Every entry once in groupEntries, which is as long as `entries`: each entry in exactly one group.
bool entriesGroupedOnce(const ConstraintsCompiledTables& tables, Vector<std::uint32_t>* marks) {
    if (tables.groupEntries.size() != tables.entries.size()) {
        return false;
    }
    for (const std::uint32_t entry : tables.groupEntries) {
        if ((entry >= tables.entries.size()) || ((*marks)[entry] != kUnmarked)) {
            return false;
        }
        (*marks)[entry] = 0u;
    }
    return true;
}

// Per unit joint, the last group whose entry wrote it and the last whose path read its local.
struct JointUses {
    std::uint32_t written;
    std::uint32_t read;
};

// Whether `joint` is listed by the group whose joints start at `jointsFirst`: `marks` holds per joint its last listing.
bool listedIn(const Vector<std::uint32_t>& marks, std::uint32_t joint, std::uint32_t jointsFirst) {
    const std::uint32_t at = marks[joint];
    return (at != kUnmarked) && (at >= jointsFirst);
}

// A path of group `r`: every joint listed by the group, each noted read by it.
bool pathListed(const ConstraintsCompiledTables& tables,
                std::uint32_t r,
                const Vector<std::uint32_t>& marks,
                std::uint32_t pathFirst,
                std::uint32_t numSteps,
                Vector<JointUses>* uses) {
    const std::uint32_t jointsFirst = tables.groups[r].jointsFirst;
    for (std::uint32_t k = 0u; k < numSteps; ++k) {
        const std::uint32_t joint = tables.steps[pathFirst + k].joint;
        if (!listedIn(marks, joint, jointsFirst)) {
            return false;
        }
        (*uses)[joint].read = r;
    }
    return true;
}

// Whether `listed`, a joint of group `r` whose last earlier listing is `prior` (kUnmarked: none), holds its `listedBy`.
bool listedByNearest(const ConstraintsCompiledTables& tables,
                     std::uint32_t r,
                     const ConstraintsGroupJoint& listed,
                     std::uint32_t prior) {
    if (listed.listedBy == r) {
        return true;
    }
    if (prior == kUnmarked) {
        return listed.listedBy == kNoConstraintGroup;
    }
    if (listed.listedBy >= r) {
        return false;
    }
    const ConstraintsGroup& nearest = tables.groups[listed.listedBy];
    return (prior >= nearest.jointsFirst) && (prior - nearest.jointsFirst < nearest.numJoints);
}

// Group `r`'s joints each listed once in it with its `listedBy`, every joint its entries read or write listed by it,
// and its entries in an order that runs a joint's writers ahead of its readers: every joint listed by the group itself
// written by one of its entries and written behind no read of it, so read behind a write of it. formGroups lists a
// joint once per group; orderEntries places every writer of a joint ahead of every entry whose path reads it, and an
// edge links the two into one group.
bool groupListsItsJoints(const ConstraintsCompiledTables& tables,
                         std::uint32_t r,
                         Vector<std::uint32_t>* marks,
                         Vector<JointUses>* uses) {
    const ConstraintsGroup& group = tables.groups[r];
    for (std::uint32_t j = group.jointsFirst; j < group.jointsFirst + group.numJoints; ++j) {
        const ConstraintsGroupJoint& listed = tables.groupJoints[j];
        if (listedIn(*marks, listed.joint, group.jointsFirst) || !listedByNearest(tables, r, listed, (*marks)[listed.joint])) {
            return false;
        }
        (*marks)[listed.joint] = j;
    }
    for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
        const ConstraintsEntry& entry = tables.entries[tables.groupEntries[group.entriesFirst + i]];
        bool listed = pathListed(tables, r, *marks, entry.upPathFirst, entry.numUpPathSteps, uses);
        for (std::uint32_t t = 0u; listed && (t < entry.numTargets); ++t) {
            const ConstraintsTarget& target = tables.targets[entry.targetsFirst + t];
            listed = pathListed(tables, r, *marks, target.pathFirst, target.numPathSteps, uses);
        }
        if (entry.constrained != kNoConstraintJoint) {
            listed = listed && listedIn(*marks, entry.constrained, group.jointsFirst) &&
                     (tables.groupJoints[(*marks)[entry.constrained]].listedBy == r) && ((*uses)[entry.constrained].read != r);
            (*uses)[entry.constrained].written = r;
        }
        if (!listed) {
            return false;
        }
    }
    for (std::uint32_t j = group.jointsFirst; j < group.jointsFirst + group.numJoints; ++j) {
        const ConstraintsGroupJoint& listed = tables.groupJoints[j];
        if ((listed.listedBy == r) && ((*uses)[listed.joint].written != r)) {
            return false;
        }
    }
    return true;
}

// A slot an entry of a group writes: per slot, the entry's latest place in the group and its constrained joint.
struct SlotWrite {
    Slot slot;
    std::uint32_t place;
    std::uint32_t constrained;
};

// The write at `slot` among `writes`, one per slot sorted by slot; null where the group writes it not.
const SlotWrite* writeAt(const Vector<SlotWrite>& writes, std::uint64_t slot) {
    const auto at = std::lower_bound(writes.begin(), writes.end(), slot, [](const SlotWrite& write, std::uint64_t wanted) {
        return write.slot < wanted;
    });
    return ((at == writes.end()) || (at->slot != slot)) ? nullptr : &*at;
}

// Group `r`'s writes as the compile lays them: the writers of one slot constrain one joint; a slot of a joint the group
// lists is written only by an entry constraining that joint, the kernel then building the local its readers use; an
// aim's translation is written by no entry placed behind the aim. A compile constrains an entry to its joint wherever a
// path reads that joint, and an edge places every writer of a joint's translation ahead of an aim on it, in its group.
// One sort of the group's writes; `writes` is reused per group.
bool groupWritesAsLaid(const ConstraintsCompiledTables& tables, std::uint32_t r, Slot stride, Vector<SlotWrite>* writes) {
    const ConstraintsGroup& group = tables.groups[r];
    writes->clear();
    for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
        const ConstraintsEntry& entry = tables.entries[tables.groupEntries[group.entriesFirst + i]];
        for (Slot c = 0u; c < stride; ++c) {
            if (entry.writes[c] != kInvalidSlot) {
                writes->push_back(SlotWrite{entry.writes[c], i, entry.constrained});
            }
        }
    }
    std::sort(writes->begin(), writes->end(), [](const SlotWrite& a, const SlotWrite& b) {
        return (a.slot != b.slot) ? (a.slot < b.slot) : (a.place < b.place);
    });
    std::size_t numSlots = 0ul;
    for (const SlotWrite& write : *writes) {
        if ((numSlots != 0ul) && ((*writes)[numSlots - 1ul].slot == write.slot)) {
            if ((*writes)[numSlots - 1ul].constrained != write.constrained) {
                return false;
            }
            (*writes)[numSlots - 1ul].place = write.place;
        } else {
            (*writes)[numSlots++] = write;
        }
    }
    writes->resize(numSlots);
    for (std::uint32_t j = group.jointsFirst; j < group.jointsFirst + group.numJoints; ++j) {
        const std::uint32_t joint = tables.groupJoints[j].joint;
        for (Slot c = 0u; c < stride; ++c) {
            const SlotWrite* write = writeAt(*writes, std::uint64_t{tables.joints[joint].first} + c);
            if ((write != nullptr) && (write->constrained != joint)) {
                return false;
            }
        }
    }
    for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
        const ConstraintsEntry& entry = tables.entries[tables.groupEntries[group.entriesFirst + i]];
        for (Slot c = 0u; (entry.type == ConstraintKind::Aim) && (c < 3u); ++c) {
            const SlotWrite* write = writeAt(*writes, entry.constrainedTranslation[c]);
            if ((write != nullptr) && (write->place > i)) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace

ConstraintsCompiledTables ConstraintsCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    ConstraintsCompiledTables tables{};
    // Zeroed: readConstraintsJoints writes as many joints as the jointIdTable unit's columns list.
    tables.hierarchy = layout->place<ConstraintsHierarchyJoint>(lengths.hierarchy);
    // Written: layTables copies each whole from its build, records formed with every member.
    tables.entries = layout->place<ConstraintsEntry>(lengths.entries, BlockFill::Written);
    tables.targets = layout->place<ConstraintsTarget>(lengths.targets, BlockFill::Written);
    tables.joints = layout->place<ConstraintsJoint>(lengths.joints, BlockFill::Written);
    tables.groups = layout->place<ConstraintsGroup>(lengths.groups, BlockFill::Written);
    tables.groupJoints = layout->place<ConstraintsGroupJoint>(lengths.groupJoints, BlockFill::Written);
    tables.steps = layout->place<ConstraintsPathStep>(lengths.steps, BlockFill::Written);
    tables.groupEntries = layout->place<std::uint32_t>(lengths.groupEntries, BlockFill::Written);
    return tables;
}

ConstraintsComputeUnit::ConstraintsComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    layout{Configuration{}},
    convention{},
    angleScale{1.0f},
    unitScale{1.0f},
    numLODs{},
    kernels{nullptr},
    scratchLength{} {
}

ConstraintsComputeUnit::~ConstraintsComputeUnit() {
    release(memRes);
}

ComputeUnitMetadata ConstraintsComputeUnit::metadata() const {
    const std::size_t length = paddedToCacheLines<float>(lengthOf<float>(scratchLength));
    return ComputeUnitMetadata{(hierarchy.size() == 0ul) ? ComputeUnitFlags::None : ComputeUnitFlags::Kept,
                               PoolBufferSize{length, length, 0ul, 0ul, 0ul, 0ul},
                               0ul};
}

std::uint32_t ConstraintsComputeUnit::groupSize(std::uint32_t group) const {
    const ConstraintsGroup& g = groups[group];
    std::uint64_t walked = 0u;
    for (std::uint32_t i = 0u; i < g.numEntries; ++i) {
        const ConstraintsEntry& entry = entries[groupEntries[g.entriesFirst + i]];
        for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
            walked += targets[entry.targetsFirst + t].numPathSteps;
        }
        walked += entry.numUpPathSteps;
    }
    const std::uint64_t size = std::uint64_t{g.numEntries} + g.numJoints + walked;
    return static_cast<std::uint32_t>(std::min(size, std::uint64_t{std::numeric_limits<std::uint32_t>::max()}));
}

bool ConstraintsComputeUnit::bounded() const {
    if (!recordsBounded(*this, layout) || !groupsBounded(*this, layout.stride)) {
        return false;
    }
    Vector<std::uint32_t> marks{std::max(entries.size(), joints.size()), kUnmarked, memRes};
    if (!listsTight(*this, &marks)) {
        return false;
    }
    std::fill(marks.begin(), marks.end(), kUnmarked);
    if (!entriesGroupedOnce(*this, &marks)) {
        return false;
    }
    std::fill(marks.begin(), marks.end(), kUnmarked);
    Vector<JointUses> uses{joints.size(), JointUses{kUnmarked, kUnmarked}, memRes};
    Vector<SlotWrite> writes{memRes};
    for (std::uint32_t r = 0u; r < groups.size(); ++r) {
        if (!groupListsItsJoints(*this, r, &marks, &uses) || !groupWritesAsLaid(*this, r, layout.stride, &writes)) {
            return false;
        }
    }
    return true;
}

}  // namespace rl5
