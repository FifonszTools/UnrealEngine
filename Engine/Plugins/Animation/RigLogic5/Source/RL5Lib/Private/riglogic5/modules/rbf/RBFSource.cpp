// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/rbf/RBFSource.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <type_traits>
#include <utility>

namespace rl5 {

namespace {

// A pose's lists as a compile reads them, from a pose table's view or from what the rig kept of one.
struct PoseLists {
    const PersistentId* inputs;
    std::uint64_t numInputs;
    const PersistentId* outputs;
    const float* weights;
    std::uint64_t numOutputs;
    float scale;
};

N2IO_IGNORE_USELESS_CAST_PUSH

// The pose columns of an rbfPoseIdTable unit, viewed once for the poses read of it.
template<class TView>
struct PoseColumns {
    decltype(std::declval<const TView&>().inputControlIds()) inputs;
    decltype(std::declval<const TView&>().outputRBFControlIds()) outputs;
    decltype(std::declval<const TView&>().outputControlWeights()) weights;
    decltype(std::declval<const TView&>().scales()) scales;
};

template<class TView>
PoseColumns<TView> poseColumnsOf(const TView& view) {
    return {view.inputControlIds(), view.outputRBFControlIds(), view.outputControlWeights(), view.scales()};
}

// The lists of the pose at `index` of `columns`; false where a column of the table is shorter than its ids or the
// weights shorter than the outputs.
template<class TView>
bool poseListsOf(const PoseColumns<TView>& columns, n2io::LengthType index, PoseLists* lists) {
    if ((columns.inputs.length() <= index) || (columns.outputs.length() <= index) || (columns.weights.length() <= index) ||
        (columns.scales.length() <= index)) {
        return false;
    }
    const auto inputs = columns.inputs[index];
    const auto outputs = columns.outputs[index];
    const auto weights = columns.weights[index];
    if (weights.length() < outputs.length()) {
        return false;
    }
    *lists = PoseLists{inputs.data(), inputs.length(), outputs.data(), weights.data(), outputs.length(), columns.scales[index]};
    return true;
}

N2IO_IGNORE_USELESS_CAST_POP

PoseLists poseListsOf(const RBFPoseUnit& unit, const RBFPoseLists& pose) {
    return PoseLists{unit.inputs.data() + pose.inputsFirst,
                     pose.numInputs,
                     unit.outputs.data() + pose.outputsFirst,
                     unit.weights.data() + pose.outputsFirst,
                     pose.numOutputs,
                     pose.scale};
}

}  // namespace

SolverSource::SolverSource(MemoryResource* memRes) :
    id{},
    solverType{},
    distanceMethod{},
    weightFunction{},
    normalizeMethod{},
    twistAxis{},
    automaticRadius{},
    radius{},
    weightThreshold{},
    joints{memRes},
    attributes{memRes},
    poseInputOffsets{memRes},
    poseOutputOffsets{memRes},
    poseInputs{memRes},
    poseOutputs{memRes},
    poseWeights{memRes},
    targets{memRes},
    scales{memRes} {
}

RBFSource::RBFSource(MemoryResource* memRes) :
    solvers{memRes} {
}

N2IO_IGNORE_USELESS_CAST_PUSH

Result RBFSource::read(const Fragment& fragment,
                       const ResidentUnits& resident,
                       const ModuleUnits& published,
                       n2io::UnitId unit,
                       MemoryResource* memRes) {
    constexpr UnitType kTables[] = {dna3::units::rbfSolverIdTable, dna3::units::rbfPoseIdTable, dna3::units::jointIdTable};
    const dna3::LODSet set = resident.setOf(unit);
    if (!holdsALOD(set)) {
        return Status::Ok;
    }
    if (!resident.unitsReadable(kTables, unit) || !resident.unitsReadable(kBehaviorInputTables, unit)) {
        return Status::NotResident;
    }
    const ResidentUnits::UnitIds solverUnits = resident.of(dna3::units::rbfSolverIdTable, set);
    if (std::find(solverUnits.begin(), solverUnits.end(), unit) == solverUnits.end()) {
        return Status::Ok;
    }
    // The pose table of another chunk whose stated set holds every LOD of the unit's is what the rig kept of it, else
    // its Ready unit; one listed and not loaded waits.
    constexpr UnitType kPoses[] = {dna3::units::rbfPoseIdTable};
    TrackedTables poseTables{memRes};
    Vector<const RBFPoseUnit*> keptPoses{memRes};
    const dna3::LODSets sets = resident.sets();
    for (n2io::UnitId poseUnit = 0u; poseUnit < sets.numChunks(); ++poseUnit) {
        dna3::LODSet poseSet{};
        if ((poseUnit != unit) && !(sets.setOf(poseUnit, &poseSet) && holdsEvery(poseSet, set))) {
            continue;
        }
        const RBFComputeUnit* kept =
            (poseUnit != unit) ? static_cast<const RBFComputeUnit*>(published.at(published.unitType, poseUnit)) : nullptr;
        const RBFPoseUnit* captured = (kept != nullptr) ? kept->poses.get() : nullptr;
        const n2io::Unit table = fragment.unit(dna3::units::rbfPoseIdTable, poseUnit);
        if (captured != nullptr) {
            keptPoses.push_back(captured);
        } else if (!resident.unitsReadable(kPoses, poseUnit)) {
            return Status::NotResident;
        } else if (table && (table.status() == n2io::UnitStatus::Ready)) {
            poseTables.track(fragment.rbfPoses(poseUnit).ids(), dna3::objects::RBFPose, poseUnit);
        }
    }
    // The kernel indexes rows and poses with 16-bit integers; their product, the interpolation
    // matrix, is unbounded.
    constexpr std::uint64_t kIndexCeiling = std::numeric_limits<std::uint16_t>::max();
    // The pose offsets address a solver's concatenated input and output lists in 32 bits; a pose's lists are
    // appended once per listing, so a total past the offsets is a defect of this reader's shape, not a fact of the
    // fragment, and the guard below refuses rather than wraps it.
    constexpr std::uint64_t kOffsetCeiling = std::numeric_limits<std::uint32_t>::max();
    const auto view = fragment.rbfSolvers(unit);
    const auto ids = view.ids();
    const auto solverTypes = view.solverTypes();
    const auto distanceMethods = view.distanceMethods();
    const auto functionTypes = view.functionTypes();
    const auto normalizeMethods = view.normalizeMethods();
    const auto automaticRadiusModes = view.automaticRadiusModes();
    const auto axes = view.axes();
    const auto radii = view.radii();
    const auto weightThresholds = view.weightThresholds();
    const auto jointIds = view.jointIds();
    const auto attributes = view.attributes();
    const auto rbfPoseIds = view.rbfPoseIds();
    const auto deltas = view.deltas();
    const n2io::LengthType numSolvers = ids.length();
    if ((solverTypes.length() < numSolvers) || (distanceMethods.length() < numSolvers) || (functionTypes.length() < numSolvers) ||
        (normalizeMethods.length() < numSolvers) || (automaticRadiusModes.length() < numSolvers) ||
        (axes.length() < numSolvers) || (radii.length() < numSolvers) || (weightThresholds.length() < numSolvers) ||
        (jointIds.length() < numSolvers) || (attributes.length() < numSolvers) || (rbfPoseIds.length() < numSolvers) ||
        (deltas.length() < numSolvers)) {
        return Status::ModuleRefused;
    }
    solvers.reserve(static_cast<std::size_t>(numSolvers));
    // Per named pose of the solver read: its input and output lists, the weights parallel to the outputs.
    Vector<PoseLists> poseLists{memRes};
    // The columns of the pose table a pose was read from last, viewed again where a pose lies in another.
    PoseColumns<decltype(fragment.rbfPoses(unit))> columns{};
    std::size_t columnsTable = poseTables.ids.size();
    for (n2io::LengthType s = 0u; s < numSolvers; ++s) {
        const auto rowJoints = jointIds[s];
        const auto rowAttributes = attributes[s];
        const auto poses = rbfPoseIds[s];
        const auto values = deltas[s];
        const std::uint64_t rows = rowJoints.length();
        const std::uint64_t numPoses = poses.length();
        if ((rows == 0u) || (numPoses == 0u) || (rowAttributes.length() == 0u) || (values.length() == 0u)) {
            continue;
        }
        if ((rows > kIndexCeiling) || (numPoses > kIndexCeiling) || (rowAttributes.length() < rows) ||
            (values.length() < rows * numPoses)) {
            return Status::ModuleRefused;
        }
        SolverSource solver{memRes};
        solver.id = ids[s];
        solver.solverType = solverTypes[s];
        solver.distanceMethod = distanceMethods[s];
        solver.weightFunction = functionTypes[s];
        solver.normalizeMethod = normalizeMethods[s];
        solver.twistAxis = axes[s];
        solver.automaticRadius = (automaticRadiusModes[s] == dna3::AutomaticRadiusMode::On);
        solver.radius = radii[s];
        solver.weightThreshold = weightThresholds[s];
        solver.joints.reserve(static_cast<std::size_t>(rows));
        solver.attributes.reserve(static_cast<std::size_t>(rows));
        for (n2io::LengthType r = 0u; r < rows; ++r) {
            solver.joints.push_back(rowJoints[r]);
            solver.attributes.push_back(rowAttributes[r]);
        }
        solver.targets.resize(static_cast<std::size_t>(rows * numPoses));
        for (n2io::LengthType r = 0u; r < rows; ++r) {
            for (n2io::LengthType p = 0u; p < numPoses; ++p) {
                solver.targets[static_cast<std::size_t>(p * rows + r)] = values[r * numPoses + p];
            }
        }
        solver.scales.assign(static_cast<std::size_t>(numPoses), 1.0f);
        solver.poseInputOffsets.assign(static_cast<std::size_t>(numPoses) + 1ul, 0u);
        solver.poseOutputOffsets.assign(static_cast<std::size_t>(numPoses) + 1ul, 0u);
        // The poses' lists are measured first, so each concatenated list is filled at its final length.
        poseLists.clear();
        poseLists.reserve(static_cast<std::size_t>(numPoses));
        std::uint64_t inputsLength = 0u;
        std::uint64_t outputsLength = 0u;
        for (n2io::LengthType p = 0u; p < numPoses; ++p) {
            const PersistentId poseId = poses[p];
            // A null pose id is the authored empty pose; a named pose absent from the unit's pose tables is a
            // dangling reference.
            if (poseId != PersistentId{}) {
                PoseLists lists{};
                n2io::LengthType index = n2io::kInvalidSlot;
                const std::size_t table = poseTables.find(poseId, &index);
                const RBFPoseLists* keptPose = nullptr;
                const RBFPoseUnit* keptUnit = nullptr;
                for (std::size_t k = 0ul; (table >= poseTables.ids.size()) && (keptPose == nullptr) && (k < keptPoses.size());
                     ++k) {
                    keptUnit = keptPoses[k];
                    keptPose = keptUnit->find(poseId);
                }
                if (table < poseTables.ids.size()) {
                    if (table != columnsTable) {
                        columns = poseColumnsOf(fragment.rbfPoses(poseTables.units[table]));
                        columnsTable = table;
                    }
                    if (!poseListsOf(columns, index, &lists)) {
                        return Status::ModuleRefused;
                    }
                } else if ((keptPose == nullptr) || (keptPose->refused != 0u)) {
                    return Status::ModuleRefused;
                } else {
                    lists = poseListsOf(*keptUnit, *keptPose);
                }
                solver.scales[static_cast<std::size_t>(p)] = lists.scale;
                inputsLength += lists.numInputs;
                outputsLength += lists.numOutputs;
                poseLists.push_back(lists);
            }
            if ((inputsLength > kOffsetCeiling) || (outputsLength > kOffsetCeiling)) {
                return Status::ModuleRefused;
            }
            solver.poseInputOffsets[static_cast<std::size_t>(p + 1u)] = static_cast<std::uint32_t>(inputsLength);
            solver.poseOutputOffsets[static_cast<std::size_t>(p + 1u)] = static_cast<std::uint32_t>(outputsLength);
        }
        if (outputsLength == 0u) {
            continue;
        }
        solver.poseInputs.reserve(static_cast<std::size_t>(inputsLength));
        solver.poseOutputs.reserve(static_cast<std::size_t>(outputsLength));
        solver.poseWeights.reserve(static_cast<std::size_t>(outputsLength));
        for (const PoseLists& pose : poseLists) {
            const auto inputsOf = static_cast<std::size_t>(pose.numInputs);
            const auto outputsOf = static_cast<std::size_t>(pose.numOutputs);
            solver.poseInputs.insert(solver.poseInputs.end(), pose.inputs, pose.inputs + inputsOf);
            solver.poseOutputs.insert(solver.poseOutputs.end(), pose.outputs, pose.outputs + outputsOf);
            solver.poseWeights.insert(solver.poseWeights.end(), pose.weights, pose.weights + outputsOf);
        }
        solvers.push_back(std::move(solver));
    }
    std::stable_sort(solvers.begin(), solvers.end(), [](const SolverSource& a, const SolverSource& b) {
        return a.id.ordinal() < b.id.ordinal();
    });
    return Status::Ok;
}

RBFPoseUnit RBFPoseUnit::layOut(const Lengths& lengths, BlockLayout* layout) {
    return RBFPoseUnit{layout->place<RBFPoseLists>(lengths.poses),
                       layout->place<PersistentId>(lengths.inputs),
                       layout->place<PersistentId>(lengths.outputs),
                       layout->place<float>(lengths.outputs)};
}

const RBFPoseLists* RBFPoseUnit::find(PersistentId pose) const {
    const auto found = std::lower_bound(poses.begin(), poses.end(), pose, [](const RBFPoseLists& a, PersistentId b) {
        return a.id.ordinal() < b.ordinal();
    });
    return ((found != poses.end()) && (found->id == pose)) ? &*found : nullptr;
}

std::size_t RBFPoseUnit::bytes() const {
    return (poses.size() * sizeof(RBFPoseLists)) + ((inputs.size() + outputs.size()) * sizeof(PersistentId)) +
           (weights.size() * sizeof(float));
}

void readRBFPoses(const Fragment& fragment, n2io::UnitId unit, Captured<RBFPoseUnit>* captured, MemoryResource* memRes) {
    const auto view = fragment.rbfPoses(unit);
    const auto ids = view.ids();
    const auto columns = poseColumnsOf(view);
    // A pose's lists are kept where they fit the 32-bit offsets behind the lists kept before it.
    const auto kept = [&columns](n2io::LengthType p, std::uint64_t numInputs, std::uint64_t numOutputs, PoseLists* lists) {
        const std::uint64_t kOffsetCeiling = std::numeric_limits<std::uint32_t>::max();
        return poseListsOf(columns, p, lists) && (numInputs + lists->numInputs <= kOffsetCeiling) &&
               (numOutputs + lists->numOutputs <= kOffsetCeiling);
    };
    RBFPoseUnit::Lengths lengths{0u, 0u, 0u};
    const bool held = asLength(ids.length(), &lengths.poses);
    for (n2io::LengthType p = 0u; held && (p < ids.length()); ++p) {
        PoseLists lists{};
        if (kept(p, lengths.inputs, lengths.outputs, &lists)) {
            lengths.inputs += static_cast<std::uint32_t>(lists.numInputs);
            lengths.outputs += static_cast<std::uint32_t>(lists.numOutputs);
        }
    }
    RBFPoseUnit* poses = held ? captured->capture(memRes, lengths) : nullptr;
    // Poses no block holds end the process, as poses no allocation holds do: the read returns no verdict.
    if (poses == nullptr) {
        std::terminate();
    }
    std::size_t numInputs = 0ul;
    std::size_t numOutputs = 0ul;
    for (n2io::LengthType p = 0u; p < ids.length(); ++p) {
        RBFPoseLists pose{ids[p], 0u, 0u, 0u, 0u, 1.0f, 1u, {0u, 0u, 0u}};
        PoseLists lists{};
        if (kept(p, numInputs, numOutputs, &lists)) {
            const auto poseInputs = static_cast<std::size_t>(lists.numInputs);
            const auto poseOutputs = static_cast<std::size_t>(lists.numOutputs);
            pose = RBFPoseLists{ids[p],
                                static_cast<std::uint32_t>(numInputs),
                                static_cast<std::uint32_t>(poseInputs),
                                static_cast<std::uint32_t>(numOutputs),
                                static_cast<std::uint32_t>(poseOutputs),
                                lists.scale,
                                0u,
                                {0u, 0u, 0u}};
            std::copy(lists.inputs, lists.inputs + poseInputs, poses->inputs.begin() + numInputs);
            std::copy(lists.outputs, lists.outputs + poseOutputs, poses->outputs.begin() + numOutputs);
            std::copy(lists.weights, lists.weights + poseOutputs, poses->weights.begin() + numOutputs);
            numInputs += poseInputs;
            numOutputs += poseOutputs;
        }
        poses->poses[static_cast<std::size_t>(p)] = pose;
    }
    std::stable_sort(poses->poses.begin(), poses->poses.end(), [](const RBFPoseLists& a, const RBFPoseLists& b) {
        return a.id.ordinal() < b.id.ordinal();
    });
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace rl5
