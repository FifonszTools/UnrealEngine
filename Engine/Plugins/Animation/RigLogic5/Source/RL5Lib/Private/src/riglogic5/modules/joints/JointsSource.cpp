// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsSource.h"

#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/modules/joints/JointsSingleton.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/JointAttributes.h"

#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>

namespace rl5 {

namespace {

// The threshold a row is judged by: translation, rotation (either representation), scale.
float thresholdOf(JointAttribute attribute, const Configuration& config) {
    if (attribute <= JointAttribute::TranslationZ) {
        return config.translationPruningThreshold;
    }
    return isRotationFamily(attribute) ? config.rotationPruningThreshold : config.scalePruningThreshold;
}

bool exceeds(const float* values, std::size_t numValues, float threshold) {
    for (std::size_t i = 0ul; i < numValues; ++i) {
        if (std::fabs(values[i]) > threshold) {
            return true;
        }
    }
    return false;
}

}  // namespace

JointsSource::JointsSource(MemoryResource* memRes) :
    groups{memRes},
    unit{},
    rotationSequence{},
    rotationSigns{},
    rotationMeasure{} {
}

DeltaGroupUnit DeltaGroupUnit::layOut(const Lengths& lengths, BlockLayout* layout) {
    return DeltaGroupUnit{layout->place<PersistentId>(lengths.groups), layout->place<std::uint32_t>(lengths.groups)};
}

n2io::LengthType DeltaGroupUnit::slotOf(PersistentId id) const {
    const auto found = std::lower_bound(ids.begin(), ids.end(), id, precedes);
    return ((found != ids.end()) && (*found == id)) ? n2io::LengthType{slots[static_cast<std::size_t>(found - ids.begin())]}
                                                    : n2io::kInvalidSlot;
}

std::size_t DeltaGroupUnit::bytes() const {
    return (ids.size() * sizeof(PersistentId)) + (slots.size() * sizeof(std::uint32_t));
}

// n2io lengths are 64-bit where size_t may not be: the casts are needed on one platform and useless on another.
N2IO_IGNORE_USELESS_CAST_PUSH

void readDeltaGroups(const Fragment& fragment, Captured<DeltaGroupUnit>* captured, MemoryResource* memRes) {
    const auto table = fragment.deltaGroups().ids();
    const auto length = static_cast<std::size_t>(table.length());
    DeltaGroupUnit* groups = captured->capture(memRes, DeltaGroupUnit::Lengths{length});
    // A table no block holds ends the process, as one no allocation holds does: the read returns no verdict.
    if (groups == nullptr) {
        std::terminate();
    }
    for (std::size_t s = 0ul; s < length; ++s) {
        groups->slots[s] = static_cast<std::uint32_t>(s);
    }
    std::sort(groups->slots.begin(), groups->slots.end(), [&table](std::uint32_t a, std::uint32_t b) {
        return precedes(table[a], table[b]) || ((table[a] == table[b]) && (a < b));
    });
    for (std::size_t s = 0ul; s < length; ++s) {
        groups->ids[s] = table[groups->slots[s]];
    }
}

Result JointsSource::read(const Fragment& fragment,
                          PublishedSingleton singleton,
                          n2io::UnitId unitId,
                          const Configuration& config) {
    MemoryResource* memRes = groups.get_allocator().getMemoryResource();
    const auto* held = static_cast<const JointsComputeUnit*>(singleton.unit);
    const DeltaGroupUnit* deltaGroups = (held != nullptr) ? held->deltaGroups.get() : nullptr;
    const bool restored = (singleton.representation == UnitRepresentation::Compiled);
    // Only a Singleton unit not yet resident can still bring a group: one resident that lacks it never will.
    const Result lacking =
        (held == nullptr) ? Result{Status::NotResident} : Result{Status::ModuleRefused, dna3::units::deltaGroupIdTable};
    if ((deltaGroups == nullptr) && fragment.unit(dna3::units::deltaGroupIdTable, 0u)) {
        return lacking;
    }
    unit = unitId;
    const auto descriptor = fragment.descriptor();
    rotationSequence = descriptor.rotationSequence();
    rotationSigns = descriptor.rotationSigns();
    rotationMeasure = descriptor.rotationMeasure();
    groups.clear();
    // Per row of the block: whether it is kept and, for a quaternion row, its joint's position.
    Vector<std::uint8_t> rowKept{memRes};
    Vector<std::size_t> jointOf{memRes};
    Vector<PersistentId> quaternionJoints{memRes};
    UnorderedMap<PersistentId, std::size_t> positionOf{memRes};
    Vector<std::uint8_t> jointKept{memRes};
    Vector<std::size_t> rowOf{memRes};
    Vector<std::uint8_t> columnKept{memRes};
    // The columns no row has kept yet, ascending.
    Vector<std::uint32_t> pending{memRes};
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    // Room for a group a block, the common case; a block of both kinds takes two.
    groups.reserve(static_cast<std::size_t>(blocks.length()));
    for (n2io::LengthType b = 0u; b < blocks.length(); ++b) {
        const auto block = blocks[b];
        // With no table a block's group is another fragment's, or none's, and carries nothing.
        if (deltaGroups == nullptr) {
            continue;
        }
        const auto controlIds = block.controlIds();
        const auto jointIds = block.jointIds();
        const auto attributes = block.attributes();
        const auto deltas = block.deltas();
        const auto columns = static_cast<std::size_t>(controlIds.length());
        // A block without columns, rows or a matrix carries nothing, whatever group it names; the three being parallel is
        // the fragment's validation's.
        if ((columns == 0ul) || (deltas.length() == 0u)) {
            continue;
        }
        const std::size_t rows = std::min(static_cast<std::size_t>(std::min(jointIds.length(), attributes.length())),
                                          static_cast<std::size_t>(deltas.length()) / columns);
        if (rows == 0ul) {
            continue;
        }
        const n2io::LengthType group = deltaGroups->slotOf(block.deltaGroupId());
        if (group == n2io::kInvalidSlot) {
            const Result verdict = lackedGroupVerdict(fragment, block.deltaGroupId(), restored);
            if (!verdict) {
                return verdict;
            }
            continue;
        }
        // A place names a block, and a row of it below kNoBlockRow, in 32 bits, where n2io's lengths are 64 and no
        // gate ahead of this read bounds them: a unit's block past the 2^32nd, and a block of more rows than 2^32 - 1,
        // is refused rather than read through a truncated place.
        if ((columns > kTableCeiling) || (b > kNoBlockRow) || (static_cast<std::uint64_t>(rows) > kNoBlockRow)) {
            return Status::ModuleRefused;
        }
        // The block's arrays, each read once: the two row arrays hold `rows` entries and the matrix rows * columns.
        // Taken from their handles rather than re-fetched each use (a measured exception to n2io's rule): each
        // pointer is read only while its handle lives, over a const Fragment on one thread, and nothing between
        // the fetch and the reads can relocate a store.
        const auto* const rowAttributes = attributes.data();
        const PersistentId* const rowJoints = jointIds.data();
        const float* const values = deltas.data();
        rowKept.assign(rows, std::uint8_t{0u});
        jointOf.assign(rows, kNoSourceIndex);
        quaternionJoints.clear();
        positionOf.clear();
        bool linear = false;
        for (std::size_t r = 0ul; r < rows; ++r) {
            const JointAttribute attribute = rowAttributes[r];
            const float* row = values + r * columns;
            if (!isQuaternionFamily(attribute)) {
                rowKept[r] = exceeds(row, columns, thresholdOf(attribute, config)) ? 1u : 0u;
                linear = linear || (rowKept[r] != 0u);
                continue;
            }
            const PersistentId joint = rowJoints[r];
            const auto found = positionOf.find(joint);
            if (found == positionOf.end()) {
                const std::size_t position = quaternionJoints.size();
                positionOf.emplace(joint, position);
                jointOf[r] = position;
                quaternionJoints.push_back(joint);
            } else {
                jointOf[r] = found->second;
            }
            // The w row is kept with its joint: a rotation is judged by its x, y and z.
            rowKept[r] =
                ((attribute != JointAttribute::QuaternionW) && exceeds(row, columns, config.rotationPruningThreshold)) ? 1u : 0u;
        }
        // A quaternion joint stays whole while any of its x, y and z rows stays.
        jointKept.assign(quaternionJoints.size(), std::uint8_t{0u});
        for (std::size_t r = 0ul; r < rows; ++r) {
            if ((jointOf[r] != kNoSourceIndex) && (rowKept[r] != 0u)) {
                jointKept[jointOf[r]] = 1u;
            }
        }
        for (std::size_t r = 0ul; r < rows; ++r) {
            if (jointOf[r] != kNoSourceIndex) {
                rowKept[r] = jointKept[jointOf[r]];
            }
        }
        std::size_t keptJoints = 0ul;
        for (const std::uint8_t flag : jointKept) {
            keptJoints += flag;
        }
        for (int pass = 0; pass < 2; ++pass) {
            const JointGroupKind kind = (pass == 0) ? JointGroupKind::Linear : JointGroupKind::Quaternion;
            if ((kind == JointGroupKind::Linear) ? !linear : (keptJoints == 0ul)) {
                continue;
            }
            // A column stays while a kept row of the kind exceeds its threshold in it: a row is read in the columns
            // still pending alone, and the scan ends with the last of them.
            columnKept.assign(columns, std::uint8_t{0u});
            pending.resize(columns);
            for (std::size_t c = 0ul; c < columns; ++c) {
                pending[c] = static_cast<std::uint32_t>(c);
            }
            std::size_t pendingLength = columns;
            for (std::size_t r = 0ul; (r < rows) && (pendingLength != 0ul); ++r) {
                const JointAttribute attribute = rowAttributes[r];
                if ((rowKept[r] == 0u) || ((jointOf[r] != kNoSourceIndex) != (kind == JointGroupKind::Quaternion)) ||
                    (attribute == JointAttribute::QuaternionW)) {
                    continue;
                }
                const float threshold = thresholdOf(attribute, config);
                const float* row = values + r * columns;
                std::size_t still = 0ul;
                for (std::size_t p = 0ul; p < pendingLength; ++p) {
                    const std::uint32_t c = pending[p];
                    if (std::fabs(row[c]) > threshold) {
                        columnKept[c] = 1u;
                    } else {
                        pending[still++] = c;
                    }
                }
                pendingLength = still;
            }
            const std::size_t keptColumns = columns - pendingLength;
            std::size_t keptRows = 4ul * keptJoints;
            if (kind == JointGroupKind::Linear) {
                keptRows = 0ul;
                for (std::size_t r = 0ul; r < rows; ++r) {
                    keptRows += ((rowKept[r] != 0u) && (jointOf[r] == kNoSourceIndex)) ? 1ul : 0ul;
                }
            }
            if (keptRows > kTableCeiling) {
                return Status::ModuleRefused;
            }
            groups.emplace_back(memRes);
            JointGroupSource& source = groups.back();
            source.kind = kind;
            source.group = static_cast<std::uint32_t>(group);
            source.controls.reserve(keptColumns);
            std::uint32_t* place = source.placePart(static_cast<std::size_t>(b), keptRows, keptColumns);
            const PersistentId* const columnControls = controlIds.data();
            for (std::size_t c = 0ul; c < columns; ++c) {
                if (columnKept[c] != 0u) {
                    *place++ = JointGroupSource::columnPlace(c, source.controls.size());
                    source.controls.push_back(columnControls[c]);
                }
            }
            if (kind == JointGroupKind::Linear) {
                source.joints.reserve(keptRows);
                source.attributes.reserve(keptRows);
                for (std::size_t r = 0ul; r < rows; ++r) {
                    if ((rowKept[r] == 0u) || (jointOf[r] != kNoSourceIndex)) {
                        continue;
                    }
                    source.joints.push_back(rowJoints[r]);
                    source.attributes.push_back(rowAttributes[r]);
                    *place++ = static_cast<std::uint32_t>(r);
                }
            } else {
                rowOf.clear();
                source.joints.resize(keptJoints);
                std::size_t k = 0ul;
                for (std::size_t j = 0ul; j < quaternionJoints.size(); ++j) {
                    if (jointKept[j] != 0u) {
                        rowOf.push_back(k * 4ul);
                        source.joints[k++] = quaternionJoints[j];
                    } else {
                        rowOf.push_back(kNoSourceIndex);
                    }
                }
                for (std::size_t r = 0ul; r < rows; ++r) {
                    if ((jointOf[r] == kNoSourceIndex) || (rowOf[jointOf[r]] == kNoSourceIndex)) {
                        continue;
                    }
                    const auto component =
                        static_cast<std::size_t>(rowAttributes[r]) - static_cast<std::size_t>(JointAttribute::QuaternionX);
                    place[rowOf[jointOf[r]] + component] = static_cast<std::uint32_t>(r);
                }
            }
        }
    }
    return fuseLinearGroups(&groups, config.rotationType == RotationType::Quaternions, memRes);
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace rl5
