// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLKernels.h"
#include "riglogic5/modules/ml/MaskWeights.h"
#include "riglogic5/modules/ml/operations/gather/Gather.h"
#include "riglogic5/modules/ml/operations/scatter/RotationScatter.h"
#include "riglogic5/modules/ml/operations/scatter/RowScatter.h"
#include "riglogic5/modules/ml/operations/weightedsum/WeightedSum.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

// What one span of chunks reads and writes: the unit and the span's operations, its LOD's lane lists, the
// instance's values and the pool buffer the dispatch is handed.
struct MLEvaluation {
    const MLComputeUnit* unit;
    std::uint32_t first;     // the span's operations `[first, end)` of the unit's                [1]
    std::uint32_t end;       //                                                                   [7]
    const LaneLists* lists;  // the span's tiled vectors and listed lanes
    float* controls;         // the Control values' first lane
    float* transforms;       // the Transform values' first lane
    float* intermediate;     // the Intermediate values' first lane
    const float* masks;      // the Mask values' first lane
    float* buffer;           // the work buffer, row r of an operation's span at `(op.buffer + r) * stride + lane`
    float* weights;          // per lane, the current operation's mask weight
    MLRotationBlock* held;   // the thread's held rotation groups, one per lane; null for a unit without groups
    Lane stride;             // the instance's lane stride                                [16]
};

namespace ml {

// `rows` rows of a span over the range, `source` and `dest` the first rows, `laneStride` apart: one
// block at stride 1, else one lane's rows one float each (a memcpy of four bytes per row is a call per
// row) or a range's rows one memcpy each.
template<typename TFVec>
FORCE_INLINE void copyRows(const float* source, float* dest, std::uint32_t rows, Lane laneStride, LaneRange lanes) {
    if (laneStride == 1u) {
        std::memcpy(dest, source, static_cast<std::size_t>(rows) * sizeof(float));
        return;
    }
    if (lanes.numLanes == 1u) {
        for (std::uint32_t r = 0u; r < rows; ++r) {
            dest[static_cast<std::size_t>(r) * laneStride + lanes.offset] =
                source[static_cast<std::size_t>(r) * laneStride + lanes.offset];
        }
        return;
    }
    for (std::uint32_t r = 0u; r < rows; ++r) {
        std::memcpy(dest + static_cast<std::size_t>(r) * laneStride + lanes.offset,
                    source + static_cast<std::size_t>(r) * laneStride + lanes.offset,
                    static_cast<std::size_t>(lanes.numLanes) * sizeof(float));
    }
}

template<typename TFVec>
FORCE_INLINE void clearRows(float* dest, std::uint32_t rows, Lane laneStride, LaneRange lanes, const LaneState* states) {
    if (laneStride == 1u) {
        std::memset(dest, 0, static_cast<std::size_t>(rows) * sizeof(float));
        return;
    }
    if (lanes.numLanes == 1u) {
        for (std::uint32_t r = 0u; r < rows; ++r) {
            dest[static_cast<std::size_t>(r) * laneStride + lanes.offset] = 0.0f;
        }
        return;
    }
    // A row another step reaches keeps what its idle and foreign lanes hold.
    if ((states != nullptr) && (storeFormOf(states, lanes.offset, lanes.offset + lanes.numLanes) != StoreForm::Whole)) {
        for (std::uint32_t r = 0u; r < rows; ++r) {
            float* row = dest + static_cast<std::size_t>(r) * laneStride;
            for (Lane l = lanes.offset; l < lanes.offset + lanes.numLanes; ++l) {
                if (states[l] == LaneState::Participating) {
                    row[l] = 0.0f;
                }
            }
        }
        return;
    }
    for (std::uint32_t r = 0u; r < rows; ++r) {
        std::memset(dest + static_cast<std::size_t>(r) * laneStride + lanes.offset,
                    0,
                    static_cast<std::size_t>(lanes.numLanes) * sizeof(float));
    }
}

// The ranges a RangeWalk forms over a dispatch's lists, formed once a dispatch: the first kHeld held, the rest walked
// on from where the held ones end: a walk formed a pass of each operation is paid again on every pass.
class HeldRanges {
public:
    static constexpr std::size_t kHeld = 64ul;

    HeldRanges(const LaneLists& lists, const LaneTiling& tiling, const StoreForm* forms) :
        rest{lists, tiling, forms},
        numHeld{0ul},
        more{false} {
        while (numHeld < kHeld) {
            if (!rest.next(&ranges[numHeld])) {
                return;
            }
            ++numHeld;
        }
        more = true;
    }

    template<typename TPass>
    FORCE_INLINE void over(TPass&& pass) const {
        for (std::size_t r = 0ul; r < numHeld; ++r) {
            pass(ranges[r]);
        }
        if (more) {
            LaneRange lanes{};
            for (RangeWalk walk{rest}; walk.next(&lanes);) {
                pass(lanes);
            }
        }
    }

private:
    RangeWalk rest;
    LaneRange ranges[kHeld];
    std::size_t numHeld;
    bool more;
};

// The passes of a dispatch's operations over its lane ranges: over the step's own rows (`byForms` false) the ranges
// no form ends, over rows another step reaches those the lists' forms end; at Strided false the one lane of a stride
// of one as the constant range {0, 1}. The passes, copyRows and clearRows are forced inline: out of line, a crowd's
// strided walk pays a call a pass.
template<typename TFVec, bool Strided>
class LanePass {
public:
    LanePass(const LaneLists& lists, const LaneTiling& tiling) :
        own{lists, tiling, nullptr},
        formed{lists, tiling, lists.forms} {
    }

    template<typename TPass>
    FORCE_INLINE void over(bool byForms, TPass&& pass) const {
        (byForms ? formed : own).over(pass);
    }

private:
    HeldRanges own;
    HeldRanges formed;
};

template<typename TFVec>
class LanePass<TFVec, false> {
public:
    LanePass(const LaneLists& /*unused*/, const LaneTiling& /*unused*/) {
    }

    template<typename TPass>
    FORCE_INLINE void over(bool /*unused*/, TPass&& pass) const {
        pass(LaneRange{0u, 1u});
    }
};

// A one-lane scatter `index` of the unit ml::jointMajor marks, written by the joint-major kernel (the lane's held
// groups flushed first where the scatter states flushBefore, its rows where `weight` lets them run); false, writing
// nothing, for an unmarked one. The gate is the overload, chosen by RoundsProducts: the overload of a model that may
// fuse names no kernel and folds away, and no constant condition reaches MSVC's C4127.
FORCE_INLINE bool scatterJointMajor(const MLEvaluation& e,
                                    const MLTransformScatter& scatter,
                                    std::size_t index,
                                    const float* outputs,
                                    float weight,
                                    std::true_type /*roundsProducts*/) {
    const MLComputeUnit& unit = *e.unit;
    if (unit.jointMajors[index] == 0u) {
        return false;
    }
    if (scatter.flushBefore) {
        unit.kernels.flushRotations(e.held, unit.rotationType, unit.convention, Lane{1u});
    }
    if (weight != 0.0f) {
        unit.kernels.scatterJoints(scatter, unit.rotationGroups.data(), unit.additiveRows.data(), outputs, e.transforms);
    }
    return true;
}

FORCE_INLINE bool scatterJointMajor(const MLEvaluation& /*unused*/,
                                    const MLTransformScatter& /*unused*/,
                                    std::size_t /*unused*/,
                                    const float* /*unused*/,
                                    float /*unused*/,
                                    std::false_type /*roundsProducts*/) {
    return false;
}

// The span's operations in order, each over every lane range of the step: its mask weights per lane,
// then its type's kernels over the ranges, the Network's tile over the tiled vectors at once and its
// one-lane kernel per listed lane, skipped under a zero weight since `scale` clears those outputs. The
// weights of an unmasked operation are ones: written once, kept while unmasked operations follow, and
// such a Network's outputs are not scaled. A flagged scatter flushes a listed lane's held rotation
// groups before its rows whether or not its weight lets the rows run: the flags of the scatters after
// it assume the flush. The mask weights, the input rows a Network gathers or copies and an operation's span
// are the step's own and go over spans no form ends; an operation's Intermediate rows and the scatters' slots go over
// the spans the lists' forms end, by the lanes' states.
// At Strided false the lists tile nothing and list lane 0 of a stride of one: the lane, the stride and the one range
// are constants of the code, the lane's weight is read once an operation, and each kernel is its one-lane
// contiguous body; a stride of one is an instance of one lane, so the strided form never runs a lane at stride one.
template<typename TFVec, bool Strided>
void evaluateOperationsOver(const MLEvaluation& e) {
    const MLComputeUnit& unit = *e.unit;
    const MLKernels& k = unit.kernels;
    const LaneLists& lists = *e.lists;
    const LanePass<TFVec, Strided> ranges{lists, unit.laneTiling};
    const Lane stride = Strided ? e.stride : Lane{1u};
    const std::size_t listed = Strided ? lists.listed : 1ul;
    const MLOperation* operations = unit.operations.data();
    const std::uint32_t* dependencies = unit.dependencySpans.data();
    const Slot* maskSlots = unit.maskSlots.data();
    const Slot* gatherSlots = unit.gatherSlots.data();
    const float* sumWeights = unit.sumWeights.data();
    const LaneState* states = lists.states;
    float* weights = e.weights;
    const auto row = [=](std::uint32_t index) { return e.buffer + static_cast<std::size_t>(index) * stride; };
    // An operation's output rows: its Intermediate rows where it has them, else its span's.
    const auto outputsOf = [=, &row](const MLOperation& op) {
        return (op.numWrites != 0u) ? e.intermediate + address(op.write, 0u, stride) : row(op.buffer);
    };
    const auto laneOf = [&lists](std::size_t l) { return Strided ? lists.laneList[l] : Lane{0u}; };
    bool ones = false;
    bool holding = false;
    float weight = 0.0f;
    const MLOperation* const operationsEnd = operations + e.end;
    for (const MLOperation* at = operations + e.first; at != operationsEnd; ++at) {
        const MLOperation& op = *at;
        const bool own = (op.numWrites == 0u);
        const LaneState* outputStates = own ? nullptr : states;
        if ((op.numMasks != 0u) || !ones) {
            ranges.over(false, [&](LaneRange lanes) {
                maskWeights<TFVec>(e.masks, maskSlots + op.masks, op.numMasks, stride, lanes, weights);
            });
            ones = (op.numMasks == 0u);
            weight = Strided ? 0.0f : weights[0];
        }
        switch (op.kind) {
        case dna3::MLOperationType::Gather: {
            ranges.over(false, [&](LaneRange lanes) {
                if (Strided) {
                    gather<TFVec>(gatherSlots + op.first, op.numRows, e.controls, row(op.buffer), stride, lanes, weights);
                } else {
                    gatherLane<TFVec, false>(gatherSlots + op.first,
                                             op.numRows,
                                             e.controls,
                                             row(op.buffer),
                                             stride,
                                             weight == 0.0f);
                }
            });
            break;
        }
        case dna3::MLOperationType::Network: {
            const MLNetwork& net = unit.networks[op.first];
            float* span = row(op.buffer);
            float* outputs = outputsOf(op);
            const float* input = row(op.buffer + net.inputOffset);
            if (op.inPlace) {
                input = outputsOf(operations[dependencies[op.dependencies]]);
            } else {
                float* gathered = row(op.buffer + net.inputOffset);
                ranges.over(false, [&](LaneRange lanes) {
                    if (op.numInputs != 0u) {
                        if (Strided) {
                            gather<TFVec>(gatherSlots + op.inputSlots,
                                          op.numInputs,
                                          e.controls,
                                          gathered,
                                          stride,
                                          lanes,
                                          weights);
                        } else {
                            gatherLane<TFVec, false>(gatherSlots + op.inputSlots,
                                                     op.numInputs,
                                                     e.controls,
                                                     gathered,
                                                     stride,
                                                     weight == 0.0f);
                        }
                    }
                    std::uint32_t offset = 0u;
                    for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
                        const MLOperation& producer = operations[dependencies[d]];
                        copyRows<TFVec>(outputsOf(producer),
                                        gathered + static_cast<std::size_t>(offset) * stride,
                                        producer.width,
                                        stride,
                                        lanes);
                        offset += producer.width;
                    }
                });
            }
            // A bare template parameter: MSVC's C4127 takes `Strided && ...` for a constant condition.
            if (Strided) {
                if (lists.tiled()) {
                    k.evaluateNetworkLanes(net,
                                           unit,
                                           input,
                                           span,
                                           outputs,
                                           op.width,
                                           stride,
                                           own ? lists.ownLanes() : lists.tiledLanes());
                }
            }
            for (std::size_t l = 0ul; l < listed; ++l) {
                const Lane lane = laneOf(l);
                if (!Strided) {
                    if (weight != 0.0f) {
                        k.evaluateNetworkContiguous(net, unit, input, span, outputs, op.width);
                    }
                } else if (weights[lane] != 0.0f) {
                    k.evaluateNetwork(net, unit, input, span, outputs, op.width, stride, lane);
                }
            }
            if (!ones) {
                // Its Intermediate rows are stored to the last padded one: a lane skipped under a zero weight
                // holds zeros in all of them.
                const std::uint32_t stored = own ? op.width : op.numWrites;
                ranges.over(!own, [&](LaneRange lanes) { scale<TFVec>(outputs, stored, stride, lanes, weights, outputStates); });
            }
            break;
        }
        case dna3::MLOperationType::WeightedSum: {
            float* span = outputsOf(op);
            ranges.over(!own, [&](LaneRange lanes) {
                clearRows<TFVec>(span, op.width, stride, lanes, outputStates);
                for (std::uint32_t d = 0u; d < op.numDependencies; ++d) {
                    const MLOperation& producer = operations[dependencies[op.dependencies + d]];
                    const std::uint32_t rows = std::min(op.width, producer.width);
                    if (Strided) {
                        accumulate<TFVec>(outputsOf(producer),
                                          sumWeights[op.first + d],
                                          rows,
                                          span,
                                          stride,
                                          lanes,
                                          weights,
                                          outputStates);
                    } else if (weight != 0.0f) {
                        accumulateLane<TFVec, false>(outputsOf(producer), sumWeights[op.first + d], rows, span, stride);
                    }
                }
            });
            break;
        }
        case dna3::MLOperationType::ControlScatter: {
            const float* outputs = outputsOf(operations[dependencies[op.dependencies]]);
            ranges.over(true, [&](LaneRange lanes) {
                scatterControls<TFVec>(unit.controlRows.data() + op.first,
                                       op.numRows,
                                       outputs,
                                       e.controls,
                                       stride,
                                       lanes,
                                       weights,
                                       states);
            });
            break;
        }
        case dna3::MLOperationType::TransformScatter: {
            const float* outputs = outputsOf(operations[dependencies[op.dependencies]]);
            const MLTransformScatter& scatter = unit.transformScatters[op.first];
            if (!Strided) {
                if (scatterJointMajor(e, scatter, op.first, outputs, weight, RoundsProducts<TFVec>{})) {
                    break;
                }
            }
            ranges.over(true, [&](LaneRange lanes) {
                if (scatter.flushBefore && (lanes.numLanes == 1u)) {
                    k.flushRotations(e.held + lanes.offset, unit.rotationType, unit.convention, stride);
                }
                if (Strided) {
                    scatterAdditive<TFVec>(unit.additiveRows.data() + scatter.additive,
                                           scatter.numAdditives,
                                           outputs,
                                           e.transforms,
                                           stride,
                                           lanes,
                                           weights,
                                           states);
                } else if (weight != 0.0f) {
                    scatterAdditiveLane<TFVec, false>(unit.additiveRows.data() + scatter.additive,
                                                      scatter.numAdditives,
                                                      outputs,
                                                      e.transforms,
                                                      stride);
                }
                if (scatter.numRotations != 0u) {
                    k.scatterRotations(scatter,
                                       unit.rotationGroups.data(),
                                       unit.rotationType,
                                       unit.convention,
                                       outputs,
                                       e.transforms,
                                       stride,
                                       lanes,
                                       weights,
                                       states,
                                       e.held);
                }
            });
            holding = holding || (scatter.numRotations != 0u);
            break;
        }
        case dna3::MLOperationType::Invalid:
            break;
        }
    }
    if (holding) {
        for (std::size_t l = 0ul; l < listed; ++l) {
            k.flushRotations(e.held + laneOf(l), unit.rotationType, unit.convention, stride);
        }
    }
}

// The dispatch's operations, at Strided false where its lists tile nothing and list the one lane of a stride of one.
template<typename TFVec>
void evaluateOperations(const MLEvaluation& e) {
    if ((e.stride == 1u) && (e.lists->listed == 1ul) && !e.lists->tiled()) {
        evaluateOperationsOver<TFVec, false>(e);
    } else {
        evaluateOperationsOver<TFVec, true>(e);
    }
}

}  // namespace ml

}  // namespace rl5
