// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/modules/constraints/ConstraintsDualLane.h"
#include "riglogic5/modules/constraints/ConstraintsLaneKernel.h"
#include "riglogic5/modules/constraints/ConstraintsLocalJacobian.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace constraints {

// One chunk's solve of one lane over DualLane<TFLane>, the lane kernel's own over one lane in float with its slopes,
// over the one-lane form TFLane, whose arm this instantiation is.
template<typename TFLane>
struct JacobianSolve {
    using SlopedLane = DualLane<TFLane>;

    static constexpr Lane kLaneStride = static_cast<Lane>(kLaneFloats);
    static constexpr Lane kLanes[kLaneFloats] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u};

    // Every slope of a slot, a bit per input of a block.
    static constexpr std::uint32_t kEverySlope = (std::uint32_t{1u} << kSlopes) - 1u;

    static void load(float* mirror, const float* values, Slot slot, Lane lane, Lane stride) {
        float* at = mirror + static_cast<std::size_t>(slot) * kLaneFloats;
        at[0] = values[address(slot, lane, stride)];
        std::fill(at + 1, at + kLaneFloats, 0.0f);
    }

    static void gather(const ConstraintsComputeUnit& unit, std::uint32_t joint, ConstraintsLocalJacobian* work) {
        gatherLocal<SlopedLane>(unit,
                                joint,
                                work->transforms.data(),
                                kLanes,
                                kLaneFloats,
                                kLaneStride,
                                localAt<SlopedLane>(work->scratch.data(), joint));
    }

    // Of a stored slot that carries the mark or holds a number that is not finite: every slope where it carries the
    // mark or its value is not finite, else the ones that are not finite. Out of line, as `takeBack` is: such a slot is
    // rare, and inlined the two cost every request.
    static RL5_NOINLINE std::uint32_t slopesNotFinite(const SlopedLane& stored) {
        if ((stored.lengthless != 0.0f) || !std::isfinite(stored.dual.value)) {
            return kEverySlope;
        }
        std::uint32_t slopes = 0u;
        for (std::size_t i = 0ul; i < kSlopes; ++i) {
            slopes |= std::isfinite(stored.dual.tangents[i]) ? 0u : (std::uint32_t{1u} << i);
        }
        return slopes;
    }

    // The slopes a stored slot is slopeless of, which it does not add: none where it carries no mark and its value and
    // slopes are finite.
    static std::uint32_t slopeless(const float* at) {
        const SlopedLane stored = SlopedLane::fromAlignedSource(at);
        return ((stored.lengthless == 0.0f) && isFinite(stored.dual)) ? 0u : slopesNotFinite(stored);
    }

    // The slopes `taken` of a stored slot, short of every one, taken back to none.
    static RL5_NOINLINE void takeBack(float* at, std::uint32_t taken) {
        for (std::size_t i = 0ul; (taken >> i) != 0u; ++i) {
            at[1ul + i] = (((taken >> i) & 1u) != 0u) ? 0.0f : at[1ul + i];
        }
    }

    // The slopes of the slots an entry stored, taken back to none: every one, with the mark, or with `slopelessOnly` those
    // a translation slot is slopeless of and, of the rotation's slots together, those one of them is. Whether any were.
    static bool settle(const ConstraintsComputeUnit& unit, const ConstraintsEntry& entry, bool slopelessOnly, float* mirror) {
        const TransformLayout& layout = unit.layout;
        const auto stored = [&entry, mirror](Slot c) { return mirror + static_cast<std::size_t>(entry.writes[c]) * kLaneFloats; };
        std::uint32_t rotationless = 0u;
        for (Slot c = layout.rotationOffset; slopelessOnly && (c < layout.scaleOffset); ++c) {
            rotationless |= (entry.writes[c] != kInvalidSlot) ? slopeless(stored(c)) : 0u;
        }
        bool settled = false;
        for (Slot c = 0u; c < layout.stride; ++c) {
            if (entry.writes[c] == kInvalidSlot) {
                continue;
            }
            const bool rotation = (c >= layout.rotationOffset) && (c < layout.scaleOffset);
            float* at = stored(c);
            const std::uint32_t taken = !slopelessOnly ? kEverySlope : (rotation ? rotationless : slopeless(at));
            if (taken == kEverySlope) {
                std::fill(at + 1, at + kLaneFloats, 0.0f);
            } else if (taken != 0u) {
                takeBack(at, taken);
            }
            settled = settled || (taken != 0u);
        }
        return settled;
    }

    static Result differentiate(const RigInstance& instance,
                                const ConstraintsComputeUnit& unit,
                                std::uint32_t group,
                                Lane lane,
                                ConstraintsLocalJacobian* out) {
        ConstraintsLocalJacobian& work = *out;
        const ConstraintsGroup& chunk = unit.groups[group];
        const ConstraintsChunkJacobian& shape = work.chunks[group];
        const std::uint32_t* entries = unit.groupEntries.data() + chunk.entriesFirst;
        const ConstraintsGroupJoint* chunkJoints = unit.groupJoints.data() + chunk.jointsFirst;
        const ConstraintsInput* inputs = work.inputs.data() + shape.inputsFirst;
        const float* transformValues = instance.values(AddressSpace::Transform).data();
        const float* controlValues = instance.values(AddressSpace::Control).data();
        const Lane stride = instance.laneStride();
        float* transforms = work.transforms.data();
        float* controls = work.controls.data();

        for (std::uint32_t k = 0u; k < chunk.numJoints; ++k) {
            for (Slot c = 0u; c < unit.layout.stride; ++c) {
                load(transforms, transformValues, static_cast<Slot>(unit.joints[chunkJoints[k].joint].first + c), lane, stride);
            }
        }
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            for (Slot c = 0u; (entry.type == ConstraintKind::Aim) && (c < 3u); ++c) {
                load(transforms, transformValues, static_cast<Slot>(entry.constrainedTranslation[0] + c), lane, stride);
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const Slot control = unit.targets[entry.targetsFirst + t].weightControl;
                if (control != kInvalidSlot) {
                    load(controls, controlValues, control, lane, stride);
                }
            }
        }
        for (std::uint32_t i = 0u; i < shape.numInputs; ++i) {
            work.columns[i] = out->column(inputs[i].addressSpace, inputs[i].slot);
        }

        float* weights = work.scratch.data() + unit.joints.size() * kLocalFloats * kLaneFloats;
        const auto solve = [&unit, entries, &work, weights](std::uint32_t p) {
            solveEntry<SlopedLane>(unit,
                                   unit.entries[entries[p]],
                                   work.transforms.data(),
                                   work.controls.data(),
                                   kLaneStride,
                                   kLanes,
                                   kLaneFloats,
                                   work.scratch.data(),
                                   weights);
        };

        for (std::uint32_t k = 0u; k < chunk.numJoints; ++k) {
            gather(unit, chunkJoints[k].joint, &work);
        }
        for (std::uint32_t p = 0u; p < chunk.numEntries; ++p) {
            const ConstraintsEntry& entry = unit.entries[entries[p]];
            solve(p);
            settle(unit, entry, false, transforms);
            if (entry.constrained != kNoConstraintJoint) {
                gather(unit, entry.constrained, &work);
            }
        }
        for (std::uint32_t q = 0u; q < shape.numQuads; ++q) {
            const ConstraintsQuad& quad = work.quads[shape.quadsFirst + q];
            float rotation[4];
            bool number = true;
            for (std::size_t k = 0ul; k < 4ul; ++k) {
                rotation[k] = transforms[(std::size_t{quad.first} + k) * kLaneFloats];
                number = number && std::isfinite(rotation[k]);
            }
            if (!number) {
                std::fill(rotation, rotation + 4, 0.0f);
            }
            const Result stated = out->multiply(quad.row, rotation);
            if (!stated) {
                return stated;
            }
        }

        for (std::uint32_t b = 0u; b < shape.numBlocks; ++b) {
            const ConstraintsBlock& block = work.blocks[shape.blocksFirst + b];
            const std::uint32_t first = b * static_cast<std::uint32_t>(kSlopes);
            const std::uint32_t end = std::min(first + static_cast<std::uint32_t>(kSlopes), shape.numInputs);
            const auto seed = [&inputs, first, end, transforms, controls](float slope) {
                for (std::uint32_t i = first; i < end; ++i) {
                    float* mirror = (inputs[i].addressSpace == AddressSpace::Transform) ? transforms : controls;
                    mirror[std::size_t{inputs[i].slot} * kLaneFloats + 1ul + (i - first)] = slope;
                }
            };
            const std::uint32_t* blockJoints = work.joints.data() + block.jointsFirst;
            seed(1.0f);
            for (std::uint32_t k = 0u; k < block.numSeeded; ++k) {
                gather(unit, blockJoints[k], &work);
            }
            for (std::uint32_t r = 0u; r < block.numSolves; ++r) {
                const ConstraintsSolve& solved = work.solves[block.solvesFirst + r];
                const ConstraintsEntry& entry = unit.entries[entries[solved.entry]];
                solve(solved.entry);
                if (settle(unit, entry, true, transforms) && (entry.constrained != kNoConstraintJoint)) {
                    gather(unit, entry.constrained, &work);
                }
                for (std::uint32_t s = 0u; s < solved.numSlopes; ++s) {
                    const ConstraintsSlope& slope = work.slopes[solved.slopesFirst + s];
                    const float value = transforms[std::size_t{slope.written} * kLaneFloats + 1ul + (slope.input - first)];
                    const Result added = out->add(slope.row, work.columns[slope.input], value);
                    if (!added) {
                        return added;
                    }
                }
            }
            seed(0.0f);
            for (std::uint32_t r = 0u; r < block.numSolves; ++r) {
                settle(unit, unit.entries[entries[work.solves[block.solvesFirst + r].entry]], false, transforms);
            }
            for (std::uint32_t k = 0u; k < block.numJoints; ++k) {
                gather(unit, blockJoints[k], &work);
            }
        }
        return Status::Ok;
    }
};

template<typename TFLane>
constexpr Lane JacobianSolve<TFLane>::kLaneStride;

template<typename TFLane>
constexpr Lane JacobianSolve<TFLane>::kLanes[kLaneFloats];

template<typename TFLane>
constexpr std::uint32_t JacobianSolve<TFLane>::kEverySlope;

// One arm's kernel over the scalar set's one-lane form.
template<typename ISA>
JacobianKernel jacobianKernelOf() {
    return &JacobianSolve<trimd::LaneOf<typename ISA::TF128>>::differentiate;
}

}  // namespace constraints

}  // namespace rl5
