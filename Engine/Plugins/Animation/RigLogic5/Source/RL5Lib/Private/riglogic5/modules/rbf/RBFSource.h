// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

// One solver as authored: `targets` pose-major [poses x rows], the transpose of the stored row-major
// deltas; pose `p` reading the input controls `poseInputs[poseInputOffsets[p], poseInputOffsets[p + 1])`
// and driving `poseOutputs` and `poseWeights` over `[poseOutputOffsets[p], poseOutputOffsets[p + 1])`; a
// null or unresolved pose spans nothing.
struct SolverSource {
    PersistentId id;
    RBFSolverType solverType;
    RBFDistanceMethod distanceMethod;
    RBFFunctionType weightFunction;
    RBFNormalizeMethod normalizeMethod;
    TwistAxis twistAxis;
    bool automaticRadius;
    float radius;
    float weightThreshold;
    Vector<PersistentId> joints;
    Vector<JointAttribute> attributes;
    Vector<std::uint32_t> poseInputOffsets;
    Vector<std::uint32_t> poseOutputOffsets;
    Vector<PersistentId> poseInputs;
    Vector<PersistentId> poseOutputs;
    Vector<float> poseWeights;
    Vector<float> targets;
    Vector<float> scales;

    explicit SolverSource(MemoryResource* memRes);

    std::size_t numPoses() const {
        return poseInputOffsets.size() - 1ul;
    }

    ConstArrayView<PersistentId> inputsOf(std::size_t pose) const {
        return ConstArrayView<PersistentId>{poseInputs.data() + poseInputOffsets[pose],
                                            poseInputOffsets[pose + 1ul] - poseInputOffsets[pose]};
    }

    ConstArrayView<PersistentId> outputsOf(std::size_t pose) const {
        return ConstArrayView<PersistentId>{poseOutputs.data() + poseOutputOffsets[pose],
                                            poseOutputOffsets[pose + 1ul] - poseOutputOffsets[pose]};
    }

    ConstArrayView<float> weightsOf(std::size_t pose) const {
        return ConstArrayView<float>{poseWeights.data() + poseOutputOffsets[pose],
                                     poseOutputOffsets[pose + 1ul] - poseOutputOffsets[pose]};
    }
};

// The solvers of one rbfSolverIdTable unit in ordinal order, each with its poses resolved from the pose
// tables at the unit's chunk and at every chunk whose stated set holds every LOD of its (a pose is owned at the chunk
// whose set is every LOD of the solvers referencing it); none where the unit's chunk states no LOD. A
// solver without rows (the import paired its drivers with no joint), without poses, whose attributes or
// deltas are absent beside its rows (the schema requires both; dna3algo::validate's RequiredColumnAbsent)
// or whose poses drive no control computes nothing and is dropped; a null pose keeps its target column and
// drives nothing; a null joint keeps its row. The shapes, enums, references and attributes of the units are
// DNA3's guarantees; `read` answers NotResident while a unit it reads at the id is listed but not
// loaded, and refuses what the kernels cannot index: a column shorter than the ids, rows or outputs it is read
// by, rows or poses past their 16-bit indices, a solver's pose inputs or outputs past their 32-bit offsets, and
// a pose id no loaded pose table holds. Another chunk's pose table is read from what the RBF unit `published` holds
// at its id kept of it, else from its unit, NotResident where that is listed and not loaded.
struct RBFSource {
    Vector<SolverSource> solvers;

    explicit RBFSource(MemoryResource* memRes);

    Result read(const Fragment& fragment,
                const ResidentUnits& resident,
                ConstArrayView<const ComputeUnit*> published,
                n2io::UnitId unit,
                MemoryResource* memRes);
};

// Captures into `poses`, which holds nothing yet, every pose of the rbfPoseIdTable unit at `unit`.
void readRBFPoses(const Fragment& fragment, n2io::UnitId unit, Captured<RBFPoseUnit>* poses, MemoryResource* memRes);

}  // namespace rl5
