// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The model region of the RBF kernels, whose driver conversions the values here repeat.
#include "riglogic5/system/simd/Macros.h"

TRIMD_PRECISE_FP_BEGIN

#include "riglogic5/modules/rbf/RBFLocalJacobian.h"

#include "riglogic5/modules/rbf/RBFComputeModule.h"
#include "riglogic5/modules/rbf/RBFMetric.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Dual.h"

#include <tdm/Quat.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

namespace {

constexpr std::uint32_t kNotWritten = ~std::uint32_t{0u};

// The Transform slots a solver's input vector is gathered from: its direct rows and the rotations it converts.
std::size_t slotLengthOf(const RBFComputeUnit& unit, const RBFSolver& solver) {
    return std::size_t{solver.numDirect} + std::size_t{solver.numConversions} * unit.rotationSpan;
}

// The quaternion of an Euler triple in the rig's unit, as the kernel converts a driver, and its rows over the three
// angles: tdm's conversion of the rig's sequence over a float with its slopes, in the scalar set's Precise one-lane form,
// the form the Joints and Twist and Swing Jacobians' Precise arm converts over: a copy of the six sequences' bodies over
// another form is 12 KiB of a linked library (measured, gcc-11).
void quaternionOf(const EulerConvention& convention, const float* angles, float* quaternion, double* rows) {
    using Angle = Dual<trimd::LaneOf<ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>::TF128>, 3ul>;
    const float toRadians = convention.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f;
    tdm::rad3<Angle> radians{};
    for (std::size_t k = 0ul; k < 3ul; ++k) {
        radians[k] = tdm::rad<Angle>{Angle{toRadians} * Angle::input(angles[k], k)};
    }
    const tdm::quat<Angle> converted{radians, convention.sequence, convention.signs};
    const Angle components[4] = {converted.x, converted.y, converted.z, converted.w};
    for (std::size_t c = 0ul; c < 4ul; ++c) {
        quaternion[c] = components[c].value;
        for (std::size_t k = 0ul; k < 3ul; ++k) {
            rows[c * 3ul + k] = static_cast<double>(components[c].tangents[k]);
        }
    }
}

// At entry the entries from `first` on are in the order they were added; they are made one per output and column,
// their values summed in that order, the sort's key being total so that no standard library's order of equal keys
// decides a sum: a multiplier's chain copies its writer's entries once per pose, so unmerged the copies would
// multiply by every branch of a chain of solvers.
void mergeFrom(std::uint32_t first, Vector<RBFChainedEntry>* entries) {
    const auto begin = entries->begin() + static_cast<std::ptrdiff_t>(first);
    std::uint32_t sequence = 0u;
    for (auto entry = begin; entry != entries->end(); ++entry) {
        entry->sequence = sequence;
        ++sequence;
    }
    std::sort(begin, entries->end(), [](const RBFChainedEntry& left, const RBFChainedEntry& right) {
        if (left.output != right.output) {
            return left.output < right.output;
        }
        return (left.column != right.column) ? (left.column < right.column) : (left.sequence < right.sequence);
    });
    auto kept = begin;
    for (auto entry = begin; entry != entries->end(); ++entry) {
        if ((kept != begin) && ((kept - 1)->output == entry->output) && ((kept - 1)->column == entry->column)) {
            (kept - 1)->value += entry->value;
        } else {
            *kept = *entry;
            ++kept;
        }
    }
    entries->erase(kept, entries->end());
}

}  // namespace

RBFLocalJacobian::RBFLocalJacobian(const RBFComputeUnit& unit, MemoryResource* memRes) :
    LocalJacobian{memRes},
    solve{memRes},
    inputs{memRes},
    slots{memRes},
    inputRows{memRes},
    weightRows{memRes},
    slotLength{},
    chains{false},
    chainedFirst{unit.outputSlots.size(), kNotWritten, memRes},
    chained{memRes} {
    std::size_t numInputs = 0ul;
    std::size_t numMetrics = 0ul;
    std::size_t numPoses = 0ul;
    for (const RBFSolver& solver : unit.solvers) {
        numInputs = std::max<std::size_t>(numInputs, solver.numInputs);
        numMetrics = std::max<std::size_t>(numMetrics, solver.numMetrics);
        numPoses = std::max<std::size_t>(numPoses, solver.numPoses);
        slotLength = std::max(slotLength, slotLengthOf(unit, solver));
    }
    for (const Slot multiplier : unit.poseInputSlots) {
        chains = chains || (std::find(unit.outputSlots.begin(), unit.outputSlots.end(), multiplier) != unit.outputSlots.end());
    }
    solve.reserve(numPoses, numMetrics);
    inputs.resize(numInputs);
    slots.resize(slotLength);
    inputRows.resize(lengthOf<double>(numInputs, slotLength));
    weightRows.resize(lengthOf<double>(numPoses, slotLength));
}

RBFLocalJacobian::~RBFLocalJacobian() = default;

LocalJacobian* RBFComputeModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<RBFLocalJacobian> alloc{memRes};
    return alloc.newObject(*static_cast<const RBFComputeUnit*>(unit), alloc.getMemoryResource());
}

void RBFComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<RBFLocalJacobian>{memRes}.deleteObject(static_cast<RBFLocalJacobian*>(jacobian));
}

// The rows of a pose control are over the Transform slots its solver read and the controls that multiply its poses:
// its one solver's, one writer per pose control being DNA3 validation's (RBFSolverOutputDuplicate).
// A driver row is its slot itself; on an Euler rig the four rows of a quaternion-authored driver are its quaternion
// over the three Euler slots, in the rig's unit; on a quaternion rig its four components are four inputs of their
// own, off the unit sphere included. A multiplier that is a pose control an earlier solver of the chunk wrote
// follows that solver's rows, as the value read was the one just written: the step's rows compose only after it; a
// multiplier no earlier solver of the chunk wrote is a control of the lane, a cycle of solvers through their
// multipliers being DNA3 validation's (EvaluationDependencyCycle). A rotation metric over no rotation row measures an
// empty vector: the solver's weights follow no input and its pose controls' rows over its drivers are zero.
// Refused, each a shape no rig holds: a solver whose metric's vector is neither its input vector as it is nor empty
// (Euler-authored rows under a rotation metric, a row that is no rotation beside them) and a quaternion rig's solver
// with Euler-authored rows.
Result RBFComputeModule::differentiate(const RigInstance& instance,
                                       const ComputeUnit* unit,
                                       const ComputeState* /*unused*/,
                                       std::uint32_t chunk,
                                       Lane lane,
                                       LocalJacobian* out) const {
    const auto& compiled = *static_cast<const RBFComputeUnit*>(unit);
    if (chunk >= compiled.chunks.size()) {
        return Status::Ok;
    }
    auto& work = *static_cast<RBFLocalJacobian*>(out);
    const RBFChunk& step = compiled.chunks[chunk];
    const float* transforms = instance.values(AddressSpace::Transform).data();
    const float* controls = instance.values(AddressSpace::Control).data();
    const Lane stride = instance.laneStride();
    const ClampSlope clampSlope = out->options().clampSlope;
    const std::size_t slotLength = work.slotLength;
    std::fill(work.chainedFirst.begin(), work.chainedFirst.end(), kNotWritten);
    work.chained.clear();
    const std::uint32_t* solvers = compiled.chunkSolvers.data() + step.solversFirst;
    for (std::uint32_t s = 0u; s < step.numSolvers; ++s) {
        const RBFSolver& solver = compiled.solvers[solvers[s]];
        const bool converts = (solver.numConversions != 0u);
        if ((converts && (compiled.rotationType != RotationType::EulerAngles)) ||
            (!rbf::metricIsInput(solver) && (solver.numMetrics != 0u))) {
            return Status::NotDifferentiable;
        }
        const std::size_t numInputs = solver.numInputs;
        const std::size_t numPoses = solver.numPoses;
        float* inputs = work.inputs.data();
        double* inputRows = work.inputRows.data();
        Slot* slots = work.slots.data();
        std::size_t held = 0ul;
        const float* neutral = compiled.values.data() + solver.neutralOffset;
        std::copy(neutral, neutral + numInputs, inputs);
        std::fill(inputRows, inputRows + numInputs * slotLength, 0.0);
        const ConstArrayView<Slot> inputSlots = compiled.inputSlotsOf(solver);
        const ConstArrayView<std::uint16_t> directRows = compiled.inputRowsOf(solver);
        for (std::size_t i = 0ul; i < inputSlots.size(); ++i) {
            const std::size_t row = directRows[i];
            inputs[row] = transforms[address(inputSlots[i], lane, stride)];
            slots[held] = inputSlots[i];
            inputRows[row * slotLength + held] = 1.0;
            ++held;
        }
        for (const RBFRotationConversion& conversion : compiled.conversionsOf(solver)) {
            const Slot first = compiled.rotationSlots[compiled.chunkRotations[conversion.entry]];
            float angles[3] = {};
            for (std::size_t k = 0ul; k < 3ul; ++k) {
                angles[k] = transforms[address(static_cast<Slot>(first + k), lane, stride)];
                slots[held + k] = static_cast<Slot>(first + k);
            }
            float quaternion[4] = {};
            double rows[12] = {};
            quaternionOf(compiled.convention, angles, quaternion, rows);
            for (std::size_t c = 0ul; c < 4ul; ++c) {
                if (conversion.rows[c] == kNoRow) {
                    continue;
                }
                const std::size_t row = conversion.rows[c];
                inputs[row] = quaternion[c];
                std::fill(inputRows + row * slotLength, inputRows + (row + 1ul) * slotLength, 0.0);
                for (std::size_t k = 0ul; k < 3ul; ++k) {
                    inputRows[row * slotLength + held + k] = rows[c * 3ul + k];
                }
            }
            held += 3ul;
        }
        rbf::differentiateSolve(solver, compiled.values.data(), inputs, clampSlope, &work.solve);
        double* weightRows = work.weightRows.data();
        std::fill(weightRows, weightRows + numPoses * slotLength, 0.0);
        const std::size_t numMetrics = solver.numMetrics;
        for (std::size_t t = 0ul; t < numPoses; ++t) {
            for (std::size_t r = 0ul; r < numMetrics; ++r) {
                const double over = work.solve.rows[t * numMetrics + r];
                if (over == 0.0) {
                    continue;
                }
                for (std::size_t l = 0ul; l < held; ++l) {
                    weightRows[t * slotLength + l] += over * inputRows[r * slotLength + l];
                }
            }
        }
        const auto chainedBegin = static_cast<std::uint32_t>(work.chained.size());
        const ConstArrayView<std::uint16_t> outputs = compiled.outputsOf(solver);
        const ConstArrayView<RBFPose> poses = compiled.posesOf(solver);
        for (std::size_t t = 0ul; t < numPoses; ++t) {
            const RBFPose& pose = poses[t];
            const double weight = static_cast<double>(work.solve.weights[t]);
            double product = 1.0;
            for (std::size_t i = pose.inputOffset; i < pose.inputOffset + pose.numInputs; ++i) {
                product *= static_cast<double>(controls[address(compiled.poseInputSlots[i], lane, stride)]);
            }
            for (std::size_t o = pose.outputOffset; o < pose.outputOffset + pose.numOutputs; ++o) {
                const std::uint16_t output = outputs[compiled.poseOutputRows[o]];
                const std::uint32_t controlRow = out->row(AddressSpace::Control, compiled.outputSlots[output]);
                const double poseWeight = static_cast<double>(compiled.poseOutputWeights[o]);
                const auto add = [&](std::uint32_t column, double value) {
                    // Judged as a double: narrowing a finite one past the largest finite float is undefined.
                    const bool finite = std::fabs(value) <= static_cast<double>(std::numeric_limits<float>::max());
                    const float entry = finite ? static_cast<float>(value) : 0.0f;
                    if (work.chains) {
                        work.chained.push_back(RBFChainedEntry{output, column, 0u, entry});
                    }
                    return out->add(controlRow, column, entry);
                };
                for (std::size_t l = 0ul; l < held; ++l) {
                    const double value = poseWeight * product * weightRows[t * slotLength + l];
                    const Result added = add(out->column(AddressSpace::Transform, slots[l]), value);
                    if (!added) {
                        return added;
                    }
                }
                for (std::size_t i = pose.inputOffset; i < pose.inputOffset + pose.numInputs; ++i) {
                    double others = poseWeight * weight;
                    for (std::size_t k = pose.inputOffset; k < pose.inputOffset + pose.numInputs; ++k) {
                        if (k != i) {
                            others *= static_cast<double>(controls[address(compiled.poseInputSlots[k], lane, stride)]);
                        }
                    }
                    const Slot multiplier = compiled.poseInputSlots[i];
                    const auto written = std::find(compiled.outputSlots.begin(), compiled.outputSlots.end(), multiplier);
                    const auto writer = static_cast<std::size_t>(written - compiled.outputSlots.begin());
                    if ((written == compiled.outputSlots.end()) || (work.chainedFirst[writer] == kNotWritten)) {
                        const Result added = add(out->column(AddressSpace::Control, multiplier), others);
                        if (!added) {
                            return added;
                        }
                        continue;
                    }
                    for (std::uint32_t e = work.chainedFirst[writer]; e < chainedBegin; ++e) {
                        const RBFChainedEntry entry = work.chained[e];
                        if (entry.output != writer) {
                            continue;
                        }
                        const Result added = add(entry.column, others * static_cast<double>(entry.value));
                        if (!added) {
                            return added;
                        }
                    }
                }
            }
        }
        if (work.chains) {
            mergeFrom(chainedBegin, &work.chained);
        }
        for (const std::uint16_t output : outputs) {
            work.chainedFirst[output] = chainedBegin;
        }
    }
    return Status::Ok;
}

}  // namespace rl5

TRIMD_PRECISE_FP_END
