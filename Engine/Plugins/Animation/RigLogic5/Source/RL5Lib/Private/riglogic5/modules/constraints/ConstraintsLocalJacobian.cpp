// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/constraints/ConstraintsLocalJacobian.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeModule.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/modules/constraints/ConstraintsDualLane.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

using constraints::kLaneFloats;
using constraints::kSlopes;

constexpr std::uint32_t kNoInput = ~std::uint32_t{0u};

// The sets an entry holds: one per translation component it stores, one for its rotation.
constexpr std::size_t kEntrySets = 4ul;
constexpr std::size_t kTranslationSets = 3ul;
constexpr std::size_t kRotationSet = 3ul;

// The inputs each entry of one chunk follows, as bits over the chunk's inputs: per entry a set for each component of
// the translation it stores and one for the rotation, an entry's sets holding those of the entries before it whose
// stored slots its paths read. What gives nothing at any value is in no set:
//
//   a target of stored weight zero        its path and its weight control
//   a weight control                      where fewer than two targets have a stored weight
//   a rotation                            a path joint's translation and scale
//   a position                            of a path's first joint, composed forward onto the path's start (a
//                                         target's offset, the origin for an aim's target and an up object): its
//                                         scale along an axis the start has no component on, its rotation under a
//                                         start at the origin
//   a translation component               of a path's last joint, the others of its translation where it is composed
//                                         forward and of its scale where it is inverted; of a path of one joint
//                                         composed forward onto a start on one axis, under quaternions, the
//                                         quaternion's component on that axis and its scalar part, where the
//                                         joint's neutral turns about that axis or not at all
//   an up path under ObjectRotation       its joints' translations and scales
struct Following {
    const ConstraintsComputeUnit& unit;
    std::size_t words;
    Vector<std::uint64_t> sets;
    Vector<std::uint32_t> transformInputs;  // per Transform slot: its input, kNoInput for a slot that is none
    Vector<std::uint32_t> controlInputs;    // per Control slot, the same
    Vector<std::uint32_t> lastSets;         // per Transform slot: the set of the entry that stored it last so far
    Vector<std::uint8_t> stored;            // per Transform slot: an entry of the chunk stores it

    Following(const ConstraintsComputeUnit& unit_, MemoryResource* memRes) :
        unit{unit_},
        words{},
        sets{memRes},
        transformInputs{memRes},
        controlInputs{memRes},
        lastSets{memRes},
        stored{memRes} {
    }

    bool holds(std::size_t set, std::uint32_t input) const {
        return ((sets[set * words + input / 64u] >> (input % 64u)) & 1u) != 0u;
    }

    // Whether any set of entry `p` holds an input of [first, end).
    bool reaches(std::uint32_t p, std::uint32_t first, std::uint32_t end) const {
        for (std::size_t set = kEntrySets * p; set < kEntrySets * (p + 1ul); ++set) {
            for (std::uint32_t input = first; input < end; ++input) {
                if (holds(set, input)) {
                    return true;
                }
            }
        }
        return false;
    }

    // `input` into the `span` sets from `set`.
    void follow(std::size_t set, std::size_t span, std::uint32_t input) {
        for (std::size_t k = 0ul; (input != kNoInput) && (k < span); ++k) {
            sets[(set + k) * words + input / 64u] |= std::uint64_t{1u} << (input % 64u);
        }
    }

    // A slot an earlier entry stored is followed through that entry's set of it; one stored only by a later entry
    // is read by no path, compile ordering a reader after every writer.
    void followSlot(std::size_t set, std::size_t span, Slot slot) {
        if (stored[slot] == 0u) {
            follow(set, span, transformInputs[slot]);
            return;
        }
        for (std::size_t k = 0ul; (lastSets[slot] != kNoInput) && (k < span); ++k) {
            for (std::size_t w = 0ul; w < words; ++w) {
                sets[(set + k) * words + w] |= sets[lastSets[slot] * words + w];
            }
        }
    }

    // The axis `start` lies on alone, where `neutral` turns about no other; 3 where there is none. TDM rotates a vector
    // v by u and w as v + w t + u x t, t = 2 (u x v): along an axis v lies on alone the result holds neither u's
    // component on that axis nor w, and a neutral about that axis, multiplied on, mixes neither into the others.
    static std::size_t axisOf(const tdm::fvec3& start, const tdm::fquat& neutral) {
        const float turn[3] = {neutral.x, neutral.y, neutral.z};
        std::size_t axis = 3ul;
        for (tdm::dim_t c = 0u; c < 3u; ++c) {
            if (start[c] != 0.0f) {
                if (axis != 3ul) {
                    return 3ul;
                }
                axis = c;
            }
        }
        for (std::size_t c = 0ul; c < 3ul; ++c) {
            if ((c != axis) && (turn[c] != 0.0f)) {
                return 3ul;
            }
        }
        return axis;
    }

    // The position a path carries into the `span` sets from `set`: three, a set per component, or one.
    void followPosition(std::size_t set,
                        std::size_t span,
                        std::uint32_t pathFirst,
                        std::uint32_t numPathSteps,
                        const tdm::fvec3& start) {
        const TransformLayout& layout = unit.layout;
        for (std::uint32_t k = 0u; k < numPathSteps; ++k) {
            const ConstraintsPathStep& step = unit.steps[pathFirst + k];
            const Slot first = unit.joints[step.joint].first;
            const bool onto = (k == 0u) && !step.inverse;
            const bool last = (k + 1u == numPathSteps) && (span == kTranslationSets);
            for (Slot c = 0u; c < 3u; ++c) {
                const bool own = last && !step.inverse;
                followSlot(own ? (set + c) : set, own ? 1ul : span, static_cast<Slot>(first + layout.translationOffset + c));
            }
            const bool turned = !onto || (start[0] != 0.0f) || (start[1] != 0.0f) || (start[2] != 0.0f);
            const bool quaternions = (layout.rotationType == RotationType::Quaternions);
            const std::size_t along = (onto && last && quaternions)
                                          ? axisOf(start, constraints::broadcast<float>(unit.joints[step.joint].neutral.rotation))
                                          : 3ul;
            for (Slot c = 0u; turned && (c < layout.rotationSpan); ++c) {
                const auto slot = static_cast<Slot>(first + layout.rotationOffset + c);
                if ((along < 3ul) && ((c == along) || (c == 3u))) {
                    followSlot(set + (along + 1ul) % 3ul, 1ul, slot);
                    followSlot(set + (along + 2ul) % 3ul, 1ul, slot);
                } else {
                    followSlot(set, span, slot);
                }
            }
            for (Slot c = 0u; c < 3u; ++c) {
                if (!onto || (start[static_cast<tdm::dim_t>(c)] != 0.0f)) {
                    const bool own = last && step.inverse;
                    followSlot(own ? (set + c) : set, own ? 1ul : span, static_cast<Slot>(first + layout.scaleOffset + c));
                }
            }
        }
    }

    void followRotation(std::size_t set, std::uint32_t pathFirst, std::uint32_t numPathSteps) {
        const TransformLayout& layout = unit.layout;
        for (std::uint32_t k = 0u; k < numPathSteps; ++k) {
            const Slot first = unit.joints[unit.steps[pathFirst + k].joint].first;
            for (Slot c = 0u; c < layout.rotationSpan; ++c) {
                followSlot(set, 1ul, static_cast<Slot>(first + layout.rotationOffset + c));
            }
        }
    }

    // Entry `entry`, whose sets start at `set`.
    void followEntry(const ConstraintsEntry& entry, std::size_t set) {
        const bool aim = (entry.type == ConstraintKind::Aim);
        const std::size_t rotation = set + kRotationSet;
        const tdm::fvec3 origin{};
        std::uint32_t weighted = 0u;
        for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
            weighted += (unit.targets[entry.targetsFirst + t].weight != 0.0f) ? 1u : 0u;
        }
        if (weighted == 0u) {
            return;
        }
        for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
            const ConstraintsTarget& target = unit.targets[entry.targetsFirst + t];
            if (target.weight == 0.0f) {
                continue;
            }
            const std::uint32_t control =
                ((weighted > 1u) && (target.weightControl != kInvalidSlot)) ? controlInputs[target.weightControl] : kNoInput;
            if (aim) {
                if (entry.writesRotation) {
                    followPosition(rotation, 1ul, target.pathFirst, target.numPathSteps, origin);
                    follow(rotation, 1ul, control);
                }
                continue;
            }
            if (entry.writesTranslation) {
                followPosition(set,
                               kTranslationSets,
                               target.pathFirst,
                               target.numPathSteps,
                               constraints::broadcast<float>(target.offset.translation));
                follow(set, kTranslationSets, control);
            }
            if (entry.writesRotation) {
                followRotation(rotation, target.pathFirst, target.numPathSteps);
                follow(rotation, 1ul, control);
            }
        }
        if (!aim || !entry.writesRotation) {
            return;
        }
        for (Slot c = 0u; c < 3u; ++c) {
            followSlot(rotation, 1ul, static_cast<Slot>(entry.constrainedTranslation[0] + c));
        }
        if (entry.upMode == dna3::WorldUpMode::Object) {
            followPosition(rotation, 1ul, entry.upPathFirst, entry.numUpPathSteps, origin);
        } else if (entry.upMode == dna3::WorldUpMode::ObjectRotation) {
            followRotation(rotation, entry.upPathFirst, entry.numUpPathSteps);
        }
    }

    // The set of an entry's stored slot `c` of the layout: of its translation component, or of its rotation.
    std::size_t setOf(std::uint32_t p, Slot c) const {
        const TransformLayout& layout = unit.layout;
        const bool rotation = (c >= layout.rotationOffset) && (c < layout.scaleOffset);
        return kEntrySets * p + (rotation ? kRotationSet : std::size_t{c} - layout.translationOffset);
    }

    void walk(const ConstraintsGroup& chunk, std::size_t numInputs) {
        const std::uint32_t* entries = unit.groupEntries.data() + chunk.entriesFirst;
        words = (numInputs + 63ul) / 64ul;
        sets.assign(kEntrySets * chunk.numEntries * words, std::uint64_t{0u});
        std::fill(lastSets.begin(), lastSets.end(), kNoInput);
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            followEntry(entry, kEntrySets * p);
            for (Slot c = 0u; c < unit.layout.stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    lastSets[entry.writes[c]] = static_cast<std::uint32_t>(setOf(p, c));
                }
            }
        }
    }
};

}  // namespace

ConstraintsLocalJacobian::ConstraintsLocalJacobian(const ConstraintsComputeUnit& unit,
                                                   constraints::JacobianKernel kernel_,
                                                   MemoryResource* memRes) :
    LocalJacobian{memRes},
    kernel{kernel_},
    transforms{memRes},
    controls{memRes},
    scratch{memRes},
    columns{memRes},
    chunks{memRes},
    inputs{memRes},
    blocks{memRes},
    solves{memRes},
    slopes{memRes},
    joints{memRes},
    quads{memRes} {
    const TransformLayout& layout = unit.layout;
    const Slot stride = layout.stride;
    std::size_t transformSlots = 0ul;
    std::size_t controlSlots = 0ul;
    std::size_t weightSpan = 0ul;
    for (const ConstraintsGroup& chunk : unit.groups) {
        for (std::uint32_t k = 0u; k < chunk.numJoints; ++k) {
            transformSlots =
                std::max(transformSlots, std::size_t{unit.joints[unit.groupJoints[chunk.jointsFirst + k].joint].first} + stride);
        }
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[unit.groupEntries[chunk.entriesFirst + p]];
            for (Slot c = 0u; c < stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    transformSlots = std::max(transformSlots, std::size_t{entry.writes[c]} + 1u);
                }
            }
            if (entry.type == ConstraintKind::Aim) {
                transformSlots = std::max(transformSlots, std::size_t{entry.constrainedTranslation[0]} + 3u);
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const Slot control = unit.targets[entry.targetsFirst + t].weightControl;
                if (control != kInvalidSlot) {
                    controlSlots = std::max(controlSlots, std::size_t{control} + 1u);
                }
            }
            weightSpan = std::max(weightSpan, std::size_t{entry.numTargets});
        }
    }
    transforms.resize(transformSlots * kLaneFloats, 0.0f);
    controls.resize(controlSlots * kLaneFloats, 0.0f);
    scratch.resize((unit.joints.size() * constraints::kLocalFloats + weightSpan) * kLaneFloats, 0.0f);

    Following following{unit, memRes};
    following.transformInputs.resize(transformSlots);
    following.controlInputs.resize(controlSlots);
    following.lastSets.resize(transformSlots);
    following.stored.resize(transformSlots);
    Vector<std::uint32_t> jointOf{transformSlots, kNoInput, memRes};
    Vector<std::uint32_t> gathered{unit.joints.size(), kNoInput, memRes};
    Vector<std::uint32_t> storedIn{transformSlots, kNoInput, memRes};
    Vector<std::uint32_t> firstRows{memRes};
    Vector<ConstraintsInput> candidates{memRes};
    std::uint32_t gathering = 0u;
    std::size_t inputSpan = 0ul;
    for (const ConstraintsGroup& chunk : unit.groups) {
        const std::uint32_t* entries = unit.groupEntries.data() + chunk.entriesFirst;
        const ConstraintsGroupJoint* chunkJoints = unit.groupJoints.data() + chunk.jointsFirst;
        std::fill(following.stored.begin(), following.stored.end(), std::uint8_t{0u});
        std::fill(following.transformInputs.begin(), following.transformInputs.end(), kNoInput);
        std::fill(following.controlInputs.begin(), following.controlInputs.end(), kNoInput);
        std::fill(jointOf.begin(), jointOf.end(), kNoInput);
        firstRows.clear();
        std::uint32_t numRows = 0u;
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            firstRows.push_back(numRows);
            for (Slot c = 0u; c < stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    following.stored[entry.writes[c]] = 1u;
                    ++numRows;
                }
            }
        }
        // Every slot the chunk reads and does not store, in the order of its ports; the walk over them tells which
        // an entry follows, and those alone are the chunk's inputs.
        candidates.clear();
        const auto consider = [&candidates](AddressSpace addressSpace, Slot slot, Vector<std::uint32_t>* places) {
            if ((*places)[slot] == kNoInput) {
                (*places)[slot] = static_cast<std::uint32_t>(candidates.size());
                candidates.push_back(ConstraintsInput{addressSpace, slot});
            }
        };
        for (std::uint32_t k = 0u; k < chunk.numJoints; ++k) {
            for (Slot c = 0u; c < stride; ++c) {
                const auto slot = static_cast<Slot>(unit.joints[chunkJoints[k].joint].first + c);
                jointOf[slot] = chunkJoints[k].joint;
                if (following.stored[slot] == 0u) {
                    consider(AddressSpace::Transform, slot, &following.transformInputs);
                }
            }
        }
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            for (Slot c = 0u; (entry.type == ConstraintKind::Aim) && (c < 3u); ++c) {
                const auto slot = static_cast<Slot>(entry.constrainedTranslation[0] + c);
                if (following.stored[slot] == 0u) {
                    consider(AddressSpace::Transform, slot, &following.transformInputs);
                }
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const Slot control = unit.targets[entry.targetsFirst + t].weightControl;
                if (control != kInvalidSlot) {
                    consider(AddressSpace::Control, control, &following.controlInputs);
                }
            }
        }
        following.walk(chunk, candidates.size());
        ConstraintsChunkJacobian shape{};
        shape.answered = true;
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            shape.answered = shape.answered && !((entry.type == ConstraintKind::Aim) && entry.writesTranslation);
        }
        shape.inputsFirst = static_cast<std::uint32_t>(inputs.size());
        for (std::uint32_t i = 0u; i < candidates.size(); ++i) {
            bool followed = false;
            for (std::size_t set = 0ul; !followed && (set < kEntrySets * chunk.numEntries); ++set) {
                followed = following.holds(set, i);
            }
            Vector<std::uint32_t>& places =
                (candidates[i].addressSpace == AddressSpace::Transform) ? following.transformInputs : following.controlInputs;
            places[candidates[i].slot] = followed ? (static_cast<std::uint32_t>(inputs.size()) - shape.inputsFirst) : kNoInput;
            if (followed) {
                inputs.push_back(candidates[i]);
            }
        }
        shape.numInputs = static_cast<std::uint32_t>(inputs.size()) - shape.inputsFirst;
        following.walk(chunk, shape.numInputs);
        inputSpan = std::max(inputSpan, std::size_t{shape.numInputs});

        shape.blocksFirst = static_cast<std::uint32_t>(blocks.size());
        for (std::uint32_t first = 0u; first < shape.numInputs; first += static_cast<std::uint32_t>(kSlopes)) {
            const std::uint32_t end = std::min(first + static_cast<std::uint32_t>(kSlopes), shape.numInputs);
            ConstraintsBlock block{};
            block.solvesFirst = static_cast<std::uint32_t>(solves.size());
            block.jointsFirst = static_cast<std::uint32_t>(joints.size());
            ++gathering;
            const auto gatherOnce = [this, &gathered, gathering](std::uint32_t joint) {
                if (gathered[joint] != gathering) {
                    gathered[joint] = gathering;
                    joints.push_back(joint);
                }
            };
            for (std::uint32_t i = first; i < end; ++i) {
                const ConstraintsInput& input = inputs[shape.inputsFirst + i];
                if ((input.addressSpace == AddressSpace::Transform) && (jointOf[input.slot] != kNoInput)) {
                    gatherOnce(jointOf[input.slot]);
                }
            }
            block.numSeeded = static_cast<std::uint32_t>(joints.size()) - block.jointsFirst;
            for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
                const ConstraintsEntry& entry = unit.entries[entries[p]];
                bool solvedAgain = following.reaches(p, first, end);
                for (Slot c = 0u; !solvedAgain && (c < stride); ++c) {
                    solvedAgain = (entry.writes[c] != kInvalidSlot) && (storedIn[entry.writes[c]] == gathering);
                }
                if (!solvedAgain) {
                    continue;
                }
                ConstraintsSolve solve{p, static_cast<std::uint32_t>(slopes.size()), 0u};
                std::uint32_t next = firstRows[p];
                for (Slot c = 0u; c < stride; ++c) {
                    const Slot slot = entry.writes[c];
                    if (slot == kInvalidSlot) {
                        continue;
                    }
                    storedIn[slot] = gathering;
                    const std::uint32_t place = next++;
                    for (std::uint32_t i = first; i < end; ++i) {
                        if (following.holds(following.setOf(p, c), i)) {
                            slopes.push_back(ConstraintsSlope{place, i, slot});
                        }
                    }
                }
                solve.numSlopes = static_cast<std::uint32_t>(slopes.size()) - solve.slopesFirst;
                solves.push_back(solve);
                if (entry.constrained != kNoConstraintJoint) {
                    gatherOnce(entry.constrained);
                }
            }
            block.numSolves = static_cast<std::uint32_t>(solves.size()) - block.solvesFirst;
            block.numJoints = static_cast<std::uint32_t>(joints.size()) - block.jointsFirst;
            blocks.push_back(block);
        }
        shape.numBlocks = static_cast<std::uint32_t>(blocks.size()) - shape.blocksFirst;

        shape.quadsFirst = static_cast<std::uint32_t>(quads.size());
        for (std::uint32_t p = 0u; (layout.rotationType == RotationType::Quaternions) && (p < chunk.numEntries); ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            const Slot x = entry.writes[layout.rotationOffset];
            if (x == kInvalidSlot) {
                continue;
            }
            std::uint32_t place = firstRows[p];
            for (Slot c = 0u; c < layout.rotationOffset; ++c) {
                place += (entry.writes[c] != kInvalidSlot) ? 1u : 0u;
            }
            // Of the entries storing one slot the last is the one whose rotation stands.
            const auto held = std::find_if(quads.begin() + static_cast<std::ptrdiff_t>(shape.quadsFirst),
                                           quads.end(),
                                           [x](const ConstraintsQuad& quad) { return quad.first == x; });
            if (held != quads.end()) {
                *held = ConstraintsQuad{p, place, x};
            } else {
                quads.push_back(ConstraintsQuad{p, place, x});
            }
        }
        shape.numQuads = static_cast<std::uint32_t>(quads.size()) - shape.quadsFirst;
        chunks.push_back(shape);
    }
    columns.resize(inputSpan, 0u);
}

ConstraintsLocalJacobian::~ConstraintsLocalJacobian() = default;

LocalJacobian* ConstraintsComputeModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<ConstraintsLocalJacobian> alloc{memRes};
    return alloc.newObject(*static_cast<const ConstraintsComputeUnit*>(unit),
                           armOf(features, constraints::jacobianKernelPrecise(), constraints::jacobianKernelFast()),
                           alloc.getMemoryResource());
}

void ConstraintsComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<ConstraintsLocalJacobian>{memRes}.deleteObject(static_cast<ConstraintsLocalJacobian*>(jacobian));
}

// The rows are the slots the chunk's entries store, in the entries' order, and the columns the slots it reads; a
// Prepare chunk writes no slot. The
// chunk is solved once as the lane's values stand, which leaves every stored value: the instance holds what the
// steps after this one made of them. Then, per block of inputs, each input's slope set to one, the block's solves
// are run again in the chunk's order, an entry's stored slots carrying their slopes to the entries after
// it as they carry their values, but for the ones a slot is slopeless of. Every stored quad is stated, a co-writer placed
// after the chunk multiplying into it. A chunk with an aim that lists its own joint's translation is not
// differentiable: the aim reads that translation as it finds it and stores it after, so the instance no longer holds
// what it read.
Result ConstraintsComputeModule::differentiate(const RigInstance& instance,
                                               const ComputeUnit* computeUnit,
                                               const ComputeState* /*unused*/,
                                               std::uint32_t chunkIndex,
                                               Lane lane,
                                               LocalJacobian* out) const {
    const auto& unit = *static_cast<const ConstraintsComputeUnit*>(computeUnit);
    // A Prepare chunk writes no slot.
    if ((chunkIndex == 0u) || (chunkIndex >= unit.numChunks())) {
        return Status::Ok;
    }
    const std::uint32_t group = chunkIndex - 1u;
    auto* work = static_cast<ConstraintsLocalJacobian*>(out);
    if (!work->chunks[group].answered) {
        return Status::NotDifferentiable;
    }
    return work->kernel(instance, unit, group, lane, work);
}

}  // namespace rl5
