// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/rbf/RBFComputeUnit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace rl5 {

namespace {

// The ends of the solvers' ranges walked so far: the next solver's firsts, and the end of its tables in `values`;
// `bounded` false from the first range that does not follow the one before it within its list.
struct SolverEnds {
    bool bounded;
    std::uint64_t direct;
    std::uint64_t conversions;
    std::uint64_t metricRows;
    std::uint64_t eulerRotations;
    std::uint64_t poses;
    std::uint64_t outputs;
    std::uint64_t poseInputs;
    std::uint64_t poseOutputs;
    std::size_t values;
};

bool rowBounded(std::uint16_t row, std::uint16_t numInputs) {
    return (row < numInputs) || (row == kNoRow);
}

template<std::size_t N>
bool eachRowBounded(const std::uint16_t (&rows)[N], std::uint16_t numInputs) {
    return std::all_of(std::begin(rows), std::end(rows), [numInputs](std::uint16_t row) { return rowBounded(row, numInputs); });
}

bool enumsBounded(const RBFSolver& solver) {
    return (solver.solverType <= RBFSolverType::Interpolative) && (solver.distanceMethod <= RBFDistanceMethod::TwistAngle) &&
           (solver.weightFunction <= RBFFunctionType::Quintic) &&
           (solver.normalizeMethod <= RBFNormalizeMethod::AlwaysNormalize) && (solver.twistAxis <= TwistAxis::Z) &&
           (solver.mapsMetric <= 1u);
}

// The ends behind the solver's ranges, back to back behind the solver before it and within their lists, and behind
// its tables, where layoutTables lays them behind that solver's.
SolverEnds rangesBounded(const RBFCompiledTables& tables, const RBFSolver& solver, const SolverEnds& ends) {
    RBFSolver laid = solver;
    SolverEnds next = ends;
    next.direct += solver.numDirect;
    next.conversions += solver.numConversions;
    next.metricRows += (solver.mapsMetric != 0u) ? solver.numMetrics : 0u;
    next.eulerRotations += solver.numEulerRotations;
    next.poses += solver.numPoses;
    next.outputs += solver.numOutputs;
    next.bounded = ends.bounded && layoutTables(&laid, &next.values) && (laid.poseStride == solver.poseStride) &&
                   (laid.targetOffset == solver.targetOffset) && (laid.coefficientOffset == solver.coefficientOffset) &&
                   (laid.scaleOffset == solver.scaleOffset) && (laid.neutralOffset == solver.neutralOffset) &&
                   (solver.directFirst == ends.direct) && (solver.conversionsFirst == ends.conversions) &&
                   (solver.metricRowsFirst == ends.metricRows) && (solver.eulerRotationsFirst == ends.eulerRotations) &&
                   (solver.posesFirst == ends.poses) && (solver.outputsFirst == ends.outputs) &&
                   (next.direct <= tables.inputRows.size()) && (next.conversions <= tables.conversions.size()) &&
                   (next.metricRows <= tables.metricRows.size()) && (next.eulerRotations <= tables.eulerRotations.size()) &&
                   (next.poses <= tables.solverPoses.size()) && (next.outputs <= tables.outputs.size());
    return next;
}

// The metric's vector as mapMetric forms it: the input vector as it is for a metric that measures no rotation, else
// whole quaternions: of mapped rows or, mapping none, the input vector as it is or no row at all (any other length
// reads metric rows the solver holds none of).
bool metricBounded(const RBFSolver& solver) {
    if (!measuresRotation(solver.distanceMethod)) {
        return (solver.mapsMetric == 0u) && (solver.numEulerRotations == 0u) && (solver.numMetrics == solver.numInputs);
    }
    return ((solver.numMetrics % 4u) == 0u) &&
           ((solver.mapsMetric != 0u) ||
            ((solver.numEulerRotations == 0u) && ((solver.numMetrics == solver.numInputs) || (solver.numMetrics == 0u))));
}

// Every row the solver's lists name below its `numInputs` (a direct row always, the others or kNoRow), every metric
// quaternion below its `numMetrics`, every quaternion read an entry of `quaternionSlots`, `metricConversions` the
// Euler triples without one.
bool rowsBounded(const RBFCompiledTables& tables, const RBFSolver& solver) {
    const std::uint16_t numInputs = solver.numInputs;
    for (const std::uint16_t row : tables.inputRowsOf(solver)) {
        if (row >= numInputs) {
            return false;
        }
    }
    for (const std::uint16_t row : tables.metricRowsOf(solver)) {
        if (!rowBounded(row, numInputs)) {
            return false;
        }
    }
    for (const RBFRotationConversion& conversion : tables.conversionsOf(solver)) {
        if (!eachRowBounded(conversion.rows, numInputs)) {
            return false;
        }
    }
    std::uint32_t numConverted = 0u;
    for (const RBFEulerRotation& rotation : tables.eulerRotationsOf(solver)) {
        const bool read = (rotation.quaternion == kNoRow) || (rotation.quaternion < tables.quaternionSlots.size());
        if (!eachRowBounded(rotation.rows, numInputs) || !read ||
            (std::uint64_t{rotation.metricQuaternion} * 4u + 3u >= solver.numMetrics)) {
            return false;
        }
        numConverted += (rotation.quaternion == kNoRow) ? 1u : 0u;
    }
    return numConverted == solver.metricConversions;
}

// The ends behind the solver's poses: their multipliers and their outputs back to back within `poseInputSlots` and
// `poseOutputRows`, each output a row of the solver's outputs, and those an entry of `outputSlots`.
SolverEnds posesBounded(const RBFCompiledTables& tables, const RBFSolver& solver, const SolverEnds& ends) {
    SolverEnds next = ends;
    for (const RBFPose& pose : tables.posesOf(solver)) {
        const bool follows = (pose.inputOffset == next.poseInputs) && (pose.outputOffset == next.poseOutputs);
        next.poseInputs += pose.numInputs;
        next.poseOutputs += pose.numOutputs;
        next.bounded = next.bounded && follows && (next.poseInputs <= tables.poseInputSlots.size()) &&
                       (next.poseOutputs <= tables.poseOutputRows.size());
        for (std::uint32_t o = pose.outputOffset; next.bounded && (o < pose.outputOffset + pose.numOutputs); ++o) {
            next.bounded = (tables.poseOutputRows[o] < solver.numOutputs);
        }
        if (!next.bounded) {
            return next;
        }
    }
    for (const std::uint16_t output : tables.outputsOf(solver)) {
        next.bounded = next.bounded && (output < tables.outputSlots.size());
    }
    return next;
}

// What the walk over the chunks has seen: per solver whether a chunk listed it, per chunk rotation whether a conversion
// named it, per output the chunk whose solvers write it (kNoChunk: none yet).
struct ChunkMarks {
    // Chunk `k`'s solvers, each of `solvers` and listed by no chunk before it, their outputs written by no other chunk
    // (the plan refuses a Control slot two chunks write), their conversions' entries the chunk's rotations, each of
    // those named by a conversion (the kernels convert every one, and only a conversion declares its slots) and an
    // entry of `rotationSlots`; marks what it has seen.
    bool chunkBounded(const RBFCompiledTables& tables, std::uint32_t k);

    Vector<std::uint8_t> listed;
    Vector<std::uint8_t> named;
    Vector<std::uint32_t> writer;
};

bool ChunkMarks::chunkBounded(const RBFCompiledTables& tables, std::uint32_t k) {
    const RBFChunk& chunk = tables.chunks[k];
    std::uint32_t numNamed = 0u;
    for (std::uint32_t i = chunk.solversFirst; i < chunk.solversFirst + chunk.numSolvers; ++i) {
        const std::uint32_t s = tables.chunkSolvers[i];
        if ((s >= tables.solvers.size()) || (listed[s] != 0u)) {
            return false;
        }
        listed[s] = 1u;
        for (const std::uint16_t output : tables.outputsOf(tables.solvers[s])) {
            if ((writer[output] != kNoChunk) && (writer[output] != k)) {
                return false;
            }
            writer[output] = k;
        }
        for (const RBFRotationConversion& conversion : tables.conversionsOf(tables.solvers[s])) {
            if ((conversion.entry < chunk.rotationsFirst) || (conversion.entry - chunk.rotationsFirst >= chunk.numRotations)) {
                return false;
            }
            numNamed += (named[conversion.entry] == 0u) ? 1u : 0u;
            named[conversion.entry] = 1u;
        }
    }
    if (numNamed != chunk.numRotations) {
        return false;
    }
    for (std::uint32_t i = chunk.rotationsFirst; i < chunk.rotationsFirst + chunk.numRotations; ++i) {
        if (tables.chunkRotations[i] >= tables.rotationSlots.size()) {
            return false;
        }
    }
    return true;
}

// The Prepare chunk first, of no solver and no rotation, then chunks of one solver or more, their ranges back to back
// and ending at the lists' lengths, every solver listed once; tables of no solver hold no chunk.
bool chunksBounded(const RBFCompiledTables& tables, MemoryResource* memRes) {
    if (tables.solvers.size() == 0ul) {
        return (tables.chunks.size() == 0ul) && (tables.chunkSolvers.size() == 0ul) && (tables.chunkRotations.size() == 0ul);
    }
    if ((tables.chunks.size() == 0ul) || (tables.chunkSolvers.size() != tables.solvers.size())) {
        return false;
    }
    ChunkMarks marks{Vector<std::uint8_t>{tables.solvers.size(), std::uint8_t{0u}, memRes},
                     Vector<std::uint8_t>{tables.chunkRotations.size(), std::uint8_t{0u}, memRes},
                     Vector<std::uint32_t>{tables.outputSlots.size(), kNoChunk, memRes}};
    std::uint64_t solversEnd = 0u;
    std::uint64_t rotationsEnd = 0u;
    for (std::uint32_t k = 0u; k < tables.chunks.size(); ++k) {
        const RBFChunk& chunk = tables.chunks[k];
        const bool prepare = (k == 0u);
        const bool follows = (chunk.solversFirst == solversEnd) && (chunk.rotationsFirst == rotationsEnd);
        solversEnd += chunk.numSolvers;
        rotationsEnd += chunk.numRotations;
        if ((prepare != (chunk.numSolvers == 0u)) || (prepare && (chunk.numRotations != 0u)) || !follows ||
            (solversEnd > tables.chunkSolvers.size()) || (rotationsEnd > tables.chunkRotations.size()) ||
            !marks.chunkBounded(tables, k)) {
            return false;
        }
    }
    return (solversEnd == tables.chunkSolvers.size()) && (rotationsEnd == tables.chunkRotations.size());
}

// The kept poses in ordinal order, each one's lists within the kept unit's, its byte of refusal 0 or 1 and its
// padding zero, the lists' lengths summing to the unit's.
bool keptBounded(const RBFPoseUnit& kept) {
    if (kept.weights.size() != kept.outputs.size()) {
        return false;
    }
    std::uint64_t numInputs = 0u;
    std::uint64_t numOutputs = 0u;
    for (std::size_t p = 0ul; p < kept.poses.size(); ++p) {
        const RBFPoseLists& pose = kept.poses[p];
        const bool zeroed =
            std::all_of(std::begin(pose.padding), std::end(pose.padding), [](std::uint8_t byte) { return byte == 0u; });
        const bool ordered = (p == 0ul) || (kept.poses[p - 1ul].id.ordinal() <= pose.id.ordinal());
        if ((pose.refused > 1u) || !zeroed || !ordered ||
            (std::uint64_t{pose.inputsFirst} + pose.numInputs > kept.inputs.size()) ||
            (std::uint64_t{pose.outputsFirst} + pose.numOutputs > kept.outputs.size())) {
            return false;
        }
        numInputs += pose.numInputs;
        numOutputs += pose.numOutputs;
    }
    return (numInputs == kept.inputs.size()) && (numOutputs == kept.outputs.size());
}

// Whether each of the `length` entries of a slot list is named by an index `named(i)` of `numIndices` (kNoRow names
// none): a compile lays no slot that nothing reads or writes. `memRes` holds the walk's marks.
template<typename Named>
bool covered(std::size_t length, std::size_t numIndices, Named named, MemoryResource* memRes) {
    Vector<std::uint8_t> marks{length, std::uint8_t{0u}, memRes};
    std::size_t numMarked = 0ul;
    for (std::size_t i = 0ul; i < numIndices; ++i) {
        const std::uint16_t index = named(i);
        if ((index != kNoRow) && (index < length) && (marks[index] == 0u)) {
            marks[index] = 1u;
            ++numMarked;
        }
    }
    return numMarked == length;
}

// Whether no two entries of `slots` are one slot: a compile lays an entry per object. `memRes` holds the walk's copy.
bool distinct(ConstArrayView<Slot> slots, MemoryResource* memRes) {
    Vector<Slot> sorted{slots.begin(), slots.end(), memRes};
    std::sort(sorted.begin(), sorted.end());
    return std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
}

// Every slot of `outputSlots`, `rotationSlots` and `quaternionSlots` named by the solvers' outputs, the chunks'
// rotations and the Euler rotations' quaternion reads.
bool slotsCovered(const RBFCompiledTables& tables, MemoryResource* memRes) {
    return covered(
               tables.outputSlots.size(),
               tables.outputs.size(),
               [&tables](std::size_t i) { return tables.outputs[i]; },
               memRes) &&
           covered(
               tables.rotationSlots.size(),
               tables.chunkRotations.size(),
               [&tables](std::size_t i) { return tables.chunkRotations[i]; },
               memRes) &&
           covered(
               tables.quaternionSlots.size(),
               tables.eulerRotations.size(),
               [&tables](std::size_t i) { return tables.eulerRotations[i].quaternion; },
               memRes);
}

}  // namespace

RBFCompiledTables RBFCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    RBFCompiledTables tables{};
    tables.values = layout->place<float>(lengths.values);
    tables.solvers = layout->place<RBFSolver>(lengths.solvers);
    tables.chunks = layout->place<RBFChunk>(lengths.chunks);
    tables.solverPoses = layout->place<RBFPose>(lengths.solverPoses);
    tables.poseOutputWeights = layout->place<float>(lengths.poseOutputs);
    tables.conversions = layout->place<RBFRotationConversion>(lengths.conversions);
    tables.chunkSolvers = layout->place<std::uint32_t>(lengths.chunkSolvers);
    tables.eulerRotations = layout->place<RBFEulerRotation>(lengths.eulerRotations);
    tables.chunkRotations = layout->place<std::uint16_t>(lengths.chunkRotations);
    tables.outputSlots = layout->place<Slot>(lengths.outputSlots);
    tables.rotationSlots = layout->place<Slot>(lengths.rotationSlots);
    tables.quaternionSlots = layout->place<Slot>(lengths.quaternionSlots);
    tables.inputSlots = layout->place<Slot>(lengths.inputs);
    tables.inputRows = layout->place<std::uint16_t>(lengths.inputs);
    tables.metricRows = layout->place<std::uint16_t>(lengths.metricRows);
    tables.poseInputSlots = layout->place<Slot>(lengths.poseInputSlots);
    tables.outputs = layout->place<std::uint16_t>(lengths.outputs);
    tables.poseOutputRows = layout->place<std::uint16_t>(lengths.poseOutputs);
    return tables;
}

bool RBFCompiledTables::bounded(const RBFPoseUnit* kept, MemoryResource* memRes) const {
    if ((kept != nullptr) && !keptBounded(*kept)) {
        return false;
    }
    SolverEnds ends{true, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0ul};
    for (const RBFSolver& solver : solvers) {
        ends = enumsBounded(solver) ? rangesBounded(*this, solver, ends) : SolverEnds{};
        if (!ends.bounded || !metricBounded(solver) || !rowsBounded(*this, solver)) {
            return false;
        }
        ends = posesBounded(*this, solver, ends);
        if (!ends.bounded) {
            return false;
        }
    }
    return (ends.direct == inputRows.size()) && (inputSlots.size() == inputRows.size()) &&
           (ends.conversions == conversions.size()) && (ends.metricRows == metricRows.size()) &&
           (ends.eulerRotations == eulerRotations.size()) && (ends.poses == solverPoses.size()) &&
           (ends.outputs == outputs.size()) && (ends.poseInputs == poseInputSlots.size()) &&
           (ends.poseOutputs == poseOutputRows.size()) && (poseOutputWeights.size() == poseOutputRows.size()) &&
           (ends.values == values.size()) && chunksBounded(*this, memRes) && slotsCovered(*this, memRes) &&
           distinct(ConstArrayView<Slot>{outputSlots.data(), outputSlots.size()}, memRes);
}

RBFComputeUnit::RBFComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    convention{},
    numLODs{},
    kernels{},
    rotationType{RotationType::EulerAngles},
    rotationSpan{},
    tiling{},
    prefetch{true},
    numInputs{},
    numMetrics{},
    poseStride{},
    numOutputs{},
    poses{} {
}

RBFComputeUnit::~RBFComputeUnit() {
    release(memRes);
}

ComputeUnitMetadata RBFComputeUnit::metadata() const {
    const std::size_t untiled =
        paddedToCacheLines<float>(lengthOf<float>(RBFScratchLayout{*this, rbfPoolBufferWidth(*this, 1u)}.length));
    const std::size_t tiled =
        paddedToCacheLines<float>(lengthOf<float>(RBFScratchLayout{*this, rbfPoolBufferWidth(*this, tiling.widths.tail)}.length));
    return ComputeUnitMetadata{(poses.get() != nullptr) ? ComputeUnitFlags::Kept : ComputeUnitFlags::None,
                               PoolBufferSize{untiled, untiled, 0ul, 0ul, 0ul, tiled - untiled},
                               0ul};
}

}  // namespace rl5
