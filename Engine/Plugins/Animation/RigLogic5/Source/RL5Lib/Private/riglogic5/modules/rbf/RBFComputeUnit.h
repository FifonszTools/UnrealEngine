// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/types/PaddedBlockView.h"

#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

using dna3::RBFDistanceMethod;
using dna3::RBFFunctionType;
using dna3::RBFNormalizeMethod;
using dna3::RBFSolverType;
using dna3::TwistAxis;

// Pose vector widths: a solver of up to kNarrowPoseWidth poses pads them to it, a wider one to a
// multiple of kWidePoseWidth; the kernel's narrow and wide pose vectors divide these widths.
constexpr std::uint32_t kNarrowPoseWidth = 4u;
constexpr std::uint32_t kWidePoseWidth = 8u;

inline std::uint32_t poseStrideOf(std::uint16_t numPoses) {
    if (numPoses <= kNarrowPoseWidth) {
        return kNarrowPoseWidth;
    }
    return ((numPoses + kWidePoseWidth - 1u) / kWidePoseWidth) * kWidePoseWidth;
}

inline bool measuresRotation(RBFDistanceMethod method) {
    return (method == RBFDistanceMethod::Quaternion) || (method == RBFDistanceMethod::SwingAngle) ||
           (method == RBFDistanceMethod::TwistAngle);
}

// One pose of a solver: the Control multipliers `poseInputSlots[inputOffset, +numInputs)` of its weight and the rows
// `poseOutputRows[outputOffset, +numOutputs)` it drives with the parallel `poseOutputWeights`, both lists the unit's.
struct RBFPose {
    std::uint32_t inputOffset;
    std::uint32_t numInputs;
    std::uint32_t outputOffset;
    std::uint32_t numOutputs;
};

static_assert((sizeof(RBFPose) == 16ul) && (alignof(RBFPose) == 4ul), "an RBFPose is laid in a unit's block as it is");

// A driver joint whose rotation rows are of the other family than the Transform space holds: the step converts the
// unit rotation `chunkRotations[entry]` once per lane in the descriptor's convention, into the rows of the state's
// entry `entry` of `chunkRotations` (its chunk's entry of that rotation), and component `c` of the result lands at
// row `rows[c]` of the input vector, kNoRow where the solver has no row for it.
struct RBFRotationConversion {
    std::uint32_t entry;
    std::uint16_t rows[4];
};

static_assert((sizeof(RBFRotationConversion) == 12ul) && (alignof(RBFRotationConversion) == 4ul),
              "an RBFRotationConversion is laid in a unit's block as it is");

// A joint whose rotation rows are an Euler triple under a rotation metric: the angles at input
// rows `rows[0..2]` (kNoRow reads 0), in the descriptor's convention and unit, are quaternion
// `metricQuaternion` of the metric's vector. Where the Transform space holds quaternions and the
// joint is not null, `quaternion` is the unit's quaternion read (`RBFComputeUnit::quaternionSlots`),
// taken as the space holds it at evaluation, the rows converted for the tables alone; kNoRow where
// the rows are converted at evaluation too.
struct RBFEulerRotation {
    std::uint16_t rows[3];
    std::uint16_t metricQuaternion;
    std::uint16_t quaternion;
};

static_assert((sizeof(RBFEulerRotation) == 10ul) && (alignof(RBFEulerRotation) == 2ul),
              "an RBFEulerRotation is laid in a unit's block as it is");

// One solver, plain data laid out for its kernel over its input vector (the driver rows in authored
// order) and the metric's vector the kernel measures: the input vector itself for Euclidean, one
// quaternion (four rows) per rotation joint of the solver for the rotation metrics. One record per
// solver of the unit, read by every LOD chunk the solver is active at: its slots are per object, its lists
// are ranges of the unit's (`RBFCompiledTables`), and its outputs, conversions and quaternion reads index the
// unit's lists.
struct RBFSolver {
    // In radians whatever the rig's unit; `radiusSquared` the Gaussian kernel's divisor.
    float radius;           // 1.0472 (60 degrees)
    float radiusSquared;    // 1.0966
    float weightThreshold;  // 0.001
    // The poses padded to the pose vector's width, zero past `numPoses`: every per-pose table has
    // `poseStride` columns.
    std::uint32_t poseStride;  // 16
    std::uint32_t numMetrics;  // 4: one quaternion
    // The tables in the unit's `values`: the targets, `numMetrics` rows of `poseStride` poses in
    // the metric's form; Interpolative only, the inverted interpolation matrix with row j the
    // coefficient of pose weight j in every output; the pose scales; the input vector's first
    // value, `numInputs` floats (the identity's 1 for a QuaternionW row, 0 otherwise: what a row
    // whose joint is null reads).
    std::uint32_t targetOffset;       // 1536: 4 rows x 16 poses
    std::uint32_t coefficientOffset;  // 1600: 14 rows x 16
    std::uint32_t scaleOffset;        // 1824: 16
    std::uint32_t neutralOffset;      // 1840: [0 0 0 1]
    // The first entries of the solver's ranges of the unit's lists, each range `numDirect`, `numConversions`,
    // `numMetrics` (where `mapsMetric`), `numEulerRotations`, `numPoses`, `numOutputs` long: `inputSlots[i]` lands at
    // row `inputRows[i]` and the conversions fill the rows of the other rotation family.
    std::uint32_t directFirst;
    std::uint32_t conversionsFirst;
    std::uint32_t metricRowsFirst;
    std::uint32_t eulerRotationsFirst;
    std::uint32_t posesFirst;
    std::uint32_t outputsFirst;
    std::uint16_t numInputs;          // 4: the driver's quaternion rows
    std::uint16_t numPoses;           // 14
    std::uint16_t numDirect;          // 4: the driver's quaternion slots under quaternion output
    std::uint16_t numConversions;     // 0: one, the driver, under Euler output
    std::uint16_t numEulerRotations;  // 0: the rows are quaternion-authored
    // The unit outputs the solver writes, row i of the chunk's output buffer: as RigLogic 4 did per
    // solver, each is reset before its poses add `poseOutputWeights` times their weights onto its row
    // (`poseOutputRows`) and published onto what the slot held before the step.
    std::uint16_t numOutputs;  // 14 unit positions, one pose control each
    std::uint16_t
        metricConversions;     // 0: the Euler triples of `eulerRotations` converted per frame, those without a quaternion read
    RBFSolverType solverType;  // Interpolative
    RBFDistanceMethod distanceMethod;  // SwingAngle
    RBFFunctionType weightFunction;    // Gaussian
    RBFNormalizeMethod normalizeMethod;
    TwistAxis twistAxis;  // X; read by the twist and swing metrics alone
    // Whether `metricRows` holds the solver's range: `metricRows[4q + c]` is the input row of component c of
    // quaternion q where the joint is quaternion-authored, kNoRow reading the identity's component where there is none
    // (DNA3 refuses an incomplete family of a named joint; a null joint's rows form a quaternion of their own and need
    // not be complete); an Euler-authored joint fills its four through `eulerRotations`; a row that is not a rotation
    // contributes nothing. None where the metric's vector is the input vector as it is (`numMetrics` then equals
    // `numInputs`) and where the solver has no rotation row at all (`numMetrics` 0).
    std::uint8_t mapsMetric;  // 0: the metric's vector is the input vector
};

static_assert((sizeof(RBFSolver) == 80ul) && (alignof(RBFSolver) == 4ul), "an RBFSolver is laid in a unit's block as it is");

// Lays the solver's tables out from `*end` of the unit's `values`, every table at a multiple of kWidePoseWidth so a row
// of either width loads aligned, the neutral row zero to whole wide vectors, and advances `*end` past them; false, `*end`
// unmoved, where the tables would run past the 32-bit offsets that address them or past the floats a
// std::size_t of bytes holds (the narrower bound on a 32-bit build). The extents are summed in 64 bits: a
// 32-bit size_t wraps below either bound on the pose ceiling's Interpolative table.
inline bool layoutTables(RBFSolver* solver, std::size_t* end) {
    constexpr std::uint64_t wide = kWidePoseWidth;
    solver->poseStride = poseStrideOf(solver->numPoses);
    const std::uint64_t stride = solver->poseStride;
    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::uint64_t targetOffset = roundUp(static_cast<std::uint64_t>(*end), wide);
    const std::uint64_t coefficientOffset = roundUp(targetOffset + static_cast<std::uint64_t>(solver->numMetrics) * stride, wide);
    const std::uint64_t coefficientLength =
        (solver->solverType == RBFSolverType::Interpolative) ? static_cast<std::uint64_t>(solver->numPoses) * stride : 0u;
    const std::uint64_t scaleOffset = coefficientOffset + coefficientLength;
    const std::uint64_t neutralOffset = roundUp(scaleOffset + stride, wide);
    const std::uint64_t tablesEnd = neutralOffset + roundUp(static_cast<std::uint64_t>(solver->numInputs), wide);
    if ((tablesEnd > std::numeric_limits<std::uint32_t>::max()) || !allocatable<float>(tablesEnd)) {
        return false;
    }
    *end = static_cast<std::size_t>(tablesEnd);
    N2IO_IGNORE_USELESS_CAST_POP
    solver->targetOffset = static_cast<std::uint32_t>(targetOffset);
    solver->coefficientOffset = static_cast<std::uint32_t>(coefficientOffset);
    solver->scaleOffset = static_cast<std::uint32_t>(scaleOffset);
    solver->neutralOffset = static_cast<std::uint32_t>(neutralOffset);
    return true;
}

// One declared chunk of the unit, serving every LOD of it: the Prepare chunk, which lists the lanes at a LOD and holds
// no solver, or behind it a component of the unit's solvers, `chunkSolvers[solversFirst, +numSolvers)`, run in
// that order: their ids' ordinals (the authoring order, RigLogic 4's solver order on an imported rig), a solver
// chained to another by a pose multiplier reading its pose control after it; and the unit rotations
// `chunkRotations[rotationsFirst, +numRotations)` they convert, once per lane for every solver of the chunk, the
// rotation at `chunkRotations[i]` into the i-th four rotation rows of a thread's scratch. The chunks stand back to
// back in the two lists, so a span of them is one range of each and evaluates as one chunk: the kernels take the
// span's first and last chunk.
struct RBFChunk {
    std::uint32_t solversFirst;    // 5: chunkSolvers[5, 7) are this chunk's two chained solvers
    std::uint32_t numSolvers;      // 2
    std::uint32_t rotationsFirst;  // 5: chunkRotations[5, 7) are the two driver joints they convert
    std::uint32_t numRotations;    // 2 (0 under quaternion output: the rows are read as they are)
};

static_assert((sizeof(RBFChunk) == 16ul) && (alignof(RBFChunk) == 4ul), "an RBFChunk is laid in a unit's block as it is");

// A chunk index naming no chunk.
constexpr std::uint32_t kNoChunk = ~0u;

// The size `chunk` declares, of the unit's tables alone: 1 for the Prepare chunk, else its solvers' poses times input
// rows, saturated to 32 bits. `chunkSolvers[solversFirst, +numSolvers)` index `solvers`.
inline std::uint32_t chunkSizeOf(ConstArrayView<RBFSolver> solvers,
                                 ConstArrayView<std::uint32_t> chunkSolvers,
                                 const RBFChunk& chunk) {
    if (chunk.numSolvers == 0u) {
        return 1u;
    }
    constexpr std::uint64_t kSizeCeiling = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t size = 0u;
    for (std::uint32_t i = 0u; i < chunk.numSolvers; ++i) {
        const RBFSolver& solver = solvers[chunkSolvers[chunk.solversFirst + i]];
        const std::uint64_t work = std::uint64_t{solver.numPoses} * solver.numInputs;
        size = (work > kSizeCeiling - size) ? kSizeCeiling : size + work;
    }
    return static_cast<std::uint32_t>(size);
}

struct RBFPoseUnit;

// An RBF unit's tables, in the order of its block: `values` first, behind Lengths of one cache line, so that it starts
// on one as buildTables and the kernels load it.
struct RBFCompiledTables {
    struct Lengths {
        std::uint32_t values;
        std::uint32_t solvers;
        std::uint32_t chunks;
        std::uint32_t solverPoses;
        std::uint32_t poseOutputs;  // of poseOutputWeights and poseOutputRows
        std::uint32_t conversions;
        std::uint32_t chunkSolvers;
        std::uint32_t eulerRotations;
        std::uint32_t chunkRotations;
        std::uint32_t outputSlots;
        std::uint32_t rotationSlots;
        std::uint32_t quaternionSlots;
        std::uint32_t inputs;  // of inputSlots and inputRows
        std::uint32_t metricRows;
        std::uint32_t poseInputSlots;
        std::uint32_t outputs;
    };

    static RBFCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    // Whether every index the kernels and a finer compile follow lies in the tables, and in `kept` (null where the
    // unit keeps no pose table), as a compile lays them: each solver's ranges back to back behind the solver before
    // it, its tables where layoutTables lays them, the last ending `values`, its rows, enums and metric as
    // compileSolver forms them; the chunks' ranges back to back behind the Prepare chunk, every solver listed once,
    // a conversion's entry among its chunk's rotations; tables of no solver hold no chunk; the poses' multiplier and
    // output ranges back to back, ending at their lists' lengths; each entry of the three slot lists named by an
    // index of the tables. The slots' values are the ports' to bound. `memRes` holds the walk's marks.
    bool bounded(const RBFPoseUnit* kept, MemoryResource* memRes) const;

    ConstArrayView<Slot> inputSlotsOf(const RBFSolver& solver) const {
        return ConstArrayView<Slot>{inputSlots.data() + solver.directFirst, solver.numDirect};
    }
    ConstArrayView<std::uint16_t> inputRowsOf(const RBFSolver& solver) const {
        return ConstArrayView<std::uint16_t>{inputRows.data() + solver.directFirst, solver.numDirect};
    }
    ConstArrayView<RBFRotationConversion> conversionsOf(const RBFSolver& solver) const {
        return ConstArrayView<RBFRotationConversion>{conversions.data() + solver.conversionsFirst, solver.numConversions};
    }
    // Empty where the solver maps no metric row.
    ConstArrayView<std::uint16_t> metricRowsOf(const RBFSolver& solver) const {
        return ConstArrayView<std::uint16_t>{metricRows.data() + solver.metricRowsFirst,
                                             (solver.mapsMetric != 0u) ? solver.numMetrics : 0u};
    }
    ConstArrayView<RBFEulerRotation> eulerRotationsOf(const RBFSolver& solver) const {
        return ConstArrayView<RBFEulerRotation>{eulerRotations.data() + solver.eulerRotationsFirst, solver.numEulerRotations};
    }
    ConstArrayView<RBFPose> posesOf(const RBFSolver& solver) const {
        return ConstArrayView<RBFPose>{solverPoses.data() + solver.posesFirst, solver.numPoses};
    }
    ConstArrayView<std::uint16_t> outputsOf(const RBFSolver& solver) const {
        return ConstArrayView<std::uint16_t>{outputs.data() + solver.outputsFirst, solver.numOutputs};
    }

    ArrayView<float> values;                       // every solver's tables end to end, each at a multiple of kWidePoseWidth
    ArrayView<RBFSolver> solvers;                  // 42, in ordinal order
    ArrayView<RBFChunk> chunks;                    // 42: the Prepare chunk and 41 components
    ArrayView<RBFPose> solverPoses;                // the solvers' poses back to back
    ArrayView<float> poseOutputWeights;            // per pose output: its weight             [1.0 ...]
    ArrayView<RBFRotationConversion> conversions;  // the solvers' conversions back to back
    ArrayView<std::uint32_t> chunkSolvers;         // the chunks' solver indices back to back, 42
    ArrayView<RBFEulerRotation> eulerRotations;    // the solvers' Euler triples back to back
    ArrayView<std::uint16_t> chunkRotations;       // the chunks' unit rotation indices back to back
    ArrayView<Slot> outputSlots;                   // one per pose control the unit writes, Control space          (address)
    ArrayView<Slot> rotationSlots;                 // 42 converted driver joints, the first slot of each rotation  (address)
    ArrayView<Slot> quaternionSlots;               // quaternion reads of Euler-authored rotation-metric joints    (address)
    ArrayView<Slot> inputSlots;                    // per direct row of a solver: its Transform slot               (address)
    ArrayView<std::uint16_t> inputRows;            // per direct row of a solver: its input row            (identity)
    ArrayView<std::uint16_t> metricRows;           // the solvers' metric rows back to back                (identity)
    ArrayView<Slot> poseInputSlots;                // per pose multiplier: its Control slot                (address)
    ArrayView<std::uint16_t> outputs;              // per solver output: its unit position, one pose control each
    ArrayView<std::uint16_t> poseOutputRows;       // per pose output: its row of the solver's outputs     [0 1 .. 13]
};

static_assert((sizeof(RBFCompiledTables::Lengths) == 64ul) && (alignof(RBFCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are, one cache line");

// A pose of an rbfPoseIdTable unit as an RBF compile reads it: its scale and the spans of its lists in its unit's
// `inputs`, and in `outputs` and `weights`; `refused` where a column of the table is shorter than its ids, or its
// weights shorter than its outputs.
struct RBFPoseLists {
    PersistentId id;
    std::uint32_t inputsFirst;
    std::uint32_t numInputs;
    std::uint32_t outputsFirst;
    std::uint32_t numOutputs;
    float scale;
    std::uint8_t refused;     // 0 or 1
    std::uint8_t padding[3];  // 0
};

static_assert(sizeof(RBFPoseLists) == sizeof(PersistentId) + (6ul * sizeof(std::uint32_t)),
              "an RBFPoseLists is laid in a kept block as it is, each byte a member's");

// The poses of one rbfPoseIdTable unit, `poses` in ordinal order, their lists back to back.
struct RBFPoseUnit {
    struct Lengths {
        std::uint32_t poses;
        std::uint32_t inputs;
        std::uint32_t outputs;
    };

    ArrayView<RBFPoseLists> poses;
    ArrayView<PersistentId> inputs;
    ArrayView<PersistentId> outputs;
    ArrayView<float> weights;  // parallel to `outputs`

    static RBFPoseUnit layOut(const Lengths& lengths, BlockLayout* layout);

    // Null where the unit holds no pose `pose`.
    const RBFPoseLists* find(PersistentId pose) const;
    std::size_t bytes() const;
};

// One DNA3 rbfSolverIdTable unit: its solvers with their tables in one block and its chunks, each serving every
// LOD of the unit, built by compile and immutable afterwards. Slots are per object: `outputSlots` per distinct pose control the
// unit writes, `rotationSlots` per converted driver joint (the first of its rotation slots, the rest contiguous in the joint's
// span), `quaternionSlots` per quaternion read of an Euler-authored rotation-metric joint (the first of four). The members
// `kernels` to `numOutputs` are formed by the module's makeView from the block, `convention` and the module's
// configuration, never compiled.
class RBFComputeUnit : public ComputeUnit, public UnitTables<RBFCompiledTables> {
public:
    explicit RBFComputeUnit(MemoryResource* memRes_);
    ~RBFComputeUnit() override;

    // A dispatch's pool buffer: the `RBFScratchLayout` at `rbfPoolBufferWidth`, 1 at the lanes no vector fits.
    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;       // the unit's, for its block, its kept poses and its compile's scratch
    n2io::UnitId unit;            // 1: the DNA3 unit, the LOD it is compiled at, serving LODs 0..1
    EulerConvention convention;   // the rig's sequence, signs and unit
    std::uint32_t numLODs;        // 2
    RBFKernels kernels;           // kernelsAVXPrecise(xyz): the instruction set's table over the rig's sequence
    RotationType rotationType;    // EulerAngles: what the Transform space holds
    std::uint32_t rotationSpan;   // 3: rotation slots per joint, 4 under quaternions
    LaneTiling tiling;            // 8 wide, narrow 8, from 4 participating lanes
    bool prefetch;                // true: Configuration::cpu.prefetch, the kernels prefetch the next solver record
    std::uint32_t numInputs;      // 4: the widest among the unit's solvers, as the three below
    std::uint32_t numMetrics;     // 4
    std::uint32_t poseStride;     // 16: the widest solver's 14 poses padded to the wide vector
    std::uint32_t numOutputs;     // 14
    Captured<RBFPoseUnit> poses;  // where a finer id lists a solver table: the id's pose table, as finer compiles read it
};

// A caller's pool buffer at `width` floats per row, offsets in floats: the input rows, the metric rows, three per-pose
// buffers of `poseStride` rows and the `numOutputs` output rows of one solver at a time, each sized for the unit's
// widest solver and padded to the wide pose vector so every buffer starts aligned for either pose vector and holds the
// pose form's whole-vector stores past its last row; from `rotations`, on a cache line, four rows of `width` floats per
// rotation the chunks convert. The one-lane kernel addresses it at width 1, the lane forms at the instruction set's
// lane vector (`RBFKernels::vectorWidth`; the narrow form's rows and rotations are packed at its own width inside
// them); a kernel converts its rotations and reads them in one call, so a region holds any of the layouts.
struct RBFScratchLayout {
    std::size_t inputs;
    std::size_t metric;
    std::size_t weights;
    std::size_t chords;
    std::size_t outputWeights;
    std::size_t outputs;
    std::size_t rotations;
    // Summed in 64 bits: an offset size_t cannot hold is of a pool buffer no instance is made with.
    std::uint64_t length;

    RBFScratchLayout(const RBFComputeUnit& unit, std::size_t width) {
        const std::uint64_t metricAt = paddedRows(unit.numInputs, width);
        const std::uint64_t weightsAt = metricAt + paddedRows(unit.numMetrics, width);
        const std::uint64_t chordsAt = weightsAt + paddedRows(unit.poseStride, width);
        const std::uint64_t outputWeightsAt = chordsAt + paddedRows(unit.poseStride, width);
        const std::uint64_t outputsAt = outputWeightsAt + paddedRows(unit.poseStride, width);
        const std::uint64_t rotationsAt =
            padded(outputsAt + paddedRows(unit.numOutputs, width), cacheLineAlignment / sizeof(float));
        N2IO_IGNORE_USELESS_CAST_PUSH
        inputs = 0ul;
        metric = static_cast<std::size_t>(metricAt);
        weights = static_cast<std::size_t>(weightsAt);
        chords = static_cast<std::size_t>(chordsAt);
        outputWeights = static_cast<std::size_t>(outputWeightsAt);
        outputs = static_cast<std::size_t>(outputsAt);
        rotations = static_cast<std::size_t>(rotationsAt);
        N2IO_IGNORE_USELESS_CAST_POP
        length = rotationsAt + std::uint64_t{4u} * unit.chunkRotations.size() * width;
    }

private:
    static std::uint64_t padded(std::uint64_t length, std::uint64_t multiple) {
        return ((length + multiple - 1u) / multiple) * multiple;
    }

    static std::uint64_t paddedRows(std::uint32_t rows, std::size_t width) {
        return padded(std::uint64_t{rows} * width, kWidePoseWidth);
    }
};

// The pool buffer's row width at `numLanes` lanes: the lane vector where one fits the lanes, 1 where no lane form runs
// (one lane, fewer lanes than the narrow vector, or an instruction set without one), where every lane runs the
// one-lane form at width 1.
inline std::size_t rbfPoolBufferWidth(const RBFComputeUnit& unit, Lane numLanes) {
    return unit.tiling.fits(numLanes) ? unit.kernels.vectorWidth : 1ul;
}

}  // namespace rl5
