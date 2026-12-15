// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/rbf/RBFComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledRBFUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/modules/rbf/RBFSource.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/JointAttributes.h"
#include "riglogic5/utils/Components.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <tdm/Ang.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

namespace {

constexpr std::uint32_t kNoComponent = ~0u;

// Participating lanes of one vector from which the lane form runs; a vector below it is evaluated lane by
// lane, the 16-wide one as its narrow tail where the first eight hold the narrow threshold. Measured on
// Zen 4 (a body rig, Euler and quaternion output): the 8-wide tile costs about four one-lane solves, the
// 16-wide the narrow tile plus three, so up to eleven participating lanes of a 16-stride run as the narrow
// tile and the lanes past it. On Cortex-A57 the 8-wide NEON tile (two registers) runs 6-10 percent faster than
// a 4-wide one at 8 and 64 lanes; its thresholds and the 4-wide tail's are unmeasured there.
inline Lane laneThresholdOf(Lane vectorWidth) {
    return (vectorWidth >= 16u) ? 12u : (vectorWidth >= 8u) ? 4u : 2u;
}

// Whether an Euler-authored row of a rotation-metric solver is read as the quaternion the Transform
// space holds; a null joint has no slots and reads the identity through its rows.
bool readsQuaternion(const RBFSolver& solver, JointAttribute attribute, PersistentId joint, RotationType rotationType) {
    return measuresRotation(solver.distanceMethod) && isEulerFamily(attribute) && (rotationType == RotationType::Quaternions) &&
           (joint != PersistentId{});
}

// The unit's tables as compile grows them, a list a table of its block, copied into the block once whole; and, read
// by compile alone, each conversion's unit rotation, each pose output's position among the unit's outputs and each
// solver's first entry of `poseInputSlots`.
struct CompiledLists {
    Vector<RBFSolver> solvers;
    Vector<RBFChunk> chunks;
    Vector<RBFPose> solverPoses;
    Vector<float> poseOutputWeights;
    Vector<RBFRotationConversion> conversions;
    Vector<std::uint32_t> chunkSolvers;
    Vector<RBFEulerRotation> eulerRotations;
    Vector<std::uint16_t> chunkRotations;
    Vector<Slot> outputSlots;
    Vector<Slot> rotationSlots;
    Vector<Slot> quaternionSlots;
    Vector<Slot> inputSlots;
    Vector<std::uint16_t> inputRows;
    Vector<std::uint16_t> metricRows;
    Vector<Slot> poseInputSlots;
    Vector<std::uint16_t> outputs;
    Vector<std::uint16_t> poseOutputRows;
    Vector<std::uint16_t> conversionRotations;
    Vector<std::uint16_t> poseOutputs;
    Vector<std::uint32_t> poseInputsFirst;

    explicit CompiledLists(MemoryResource* memRes) :
        solvers{memRes},
        chunks{memRes},
        solverPoses{memRes},
        poseOutputWeights{memRes},
        conversions{memRes},
        chunkSolvers{memRes},
        eulerRotations{memRes},
        chunkRotations{memRes},
        outputSlots{memRes},
        rotationSlots{memRes},
        quaternionSlots{memRes},
        inputSlots{memRes},
        inputRows{memRes},
        metricRows{memRes},
        poseInputSlots{memRes},
        outputs{memRes},
        poseOutputRows{memRes},
        conversionRotations{memRes},
        poseOutputs{memRes},
        poseInputsFirst{memRes} {
    }
};

template<typename T>
std::uint32_t endOf(const Vector<T>& list) {
    return static_cast<std::uint32_t>(list.size());
}

// The rotation metrics' quaternion per rotation joint of the solver, by the family its rows use; an
// Euler rotation's `quaternion` is assigned when the drivers resolve.
void mapMetric(const SolverSource& source, RBFSolver* solver, CompiledLists* lists, MemoryResource* memRes) {
    solver->numMetrics = solver->numInputs;
    solver->metricRowsFirst = endOf(lists->metricRows);
    solver->eulerRotationsFirst = endOf(lists->eulerRotations);
    if (!measuresRotation(solver->distanceMethod)) {
        return;
    }
    const std::size_t rowsFirst = lists->metricRows.size();
    const std::size_t eulerFirst = lists->eulerRotations.size();
    UnorderedMap<PersistentId, std::uint16_t> quaternionOf{memRes};
    UnorderedMap<PersistentId, std::uint16_t> eulerOf{memRes};
    std::uint16_t numQuaternions = 0u;
    for (std::uint16_t r = 0u; r < solver->numInputs; ++r) {
        const JointAttribute attribute = source.attributes[r];
        if (!isRotationFamily(attribute)) {
            continue;
        }
        const PersistentId joint = source.joints[r];
        if (isQuaternionFamily(attribute)) {
            auto found = quaternionOf.find(joint);
            if (found == quaternionOf.end()) {
                const std::uint16_t quaternion = numQuaternions++;
                found = quaternionOf.emplace(joint, quaternion).first;
                lists->metricRows.resize(rowsFirst + static_cast<std::size_t>(numQuaternions) * 4ul, kNoRow);
            }
            lists->metricRows[rowsFirst + static_cast<std::size_t>(found->second) * 4ul + componentOf(attribute)] = r;
            continue;
        }
        auto found = eulerOf.find(joint);
        if (found == eulerOf.end()) {
            const auto euler = static_cast<std::uint16_t>(lists->eulerRotations.size() - eulerFirst);
            found = eulerOf.emplace(joint, euler).first;
            RBFEulerRotation rotation{};
            std::fill(std::begin(rotation.rows), std::end(rotation.rows), kNoRow);
            rotation.metricQuaternion = numQuaternions++;
            rotation.quaternion = kNoRow;
            lists->eulerRotations.push_back(rotation);
            lists->metricRows.resize(rowsFirst + static_cast<std::size_t>(numQuaternions) * 4ul, kNoRow);
        }
        lists->eulerRotations[eulerFirst + found->second].rows[componentOf(attribute)] = r;
    }
    solver->numMetrics = static_cast<std::uint32_t>(numQuaternions) * 4u;
    solver->numEulerRotations = static_cast<std::uint16_t>(lists->eulerRotations.size() - eulerFirst);
    bool identity = (solver->numEulerRotations == 0u) && (solver->numMetrics == solver->numInputs);
    for (std::size_t i = 0ul; identity && (rowsFirst + i < lists->metricRows.size()); ++i) {
        identity = (lists->metricRows[rowsFirst + i] == i);
    }
    if (identity) {
        lists->metricRows.resize(rowsFirst);
    }
    solver->mapsMetric = (lists->metricRows.size() != rowsFirst) ? 1u : 0u;
}

// The solver's kernel parameters and metric from its authored form.
RBFSolver compileSolver(const SolverSource& authored, bool degrees, CompiledLists* lists, MemoryResource* memRes) {
    RBFSolver solver{};
    solver.solverType = authored.solverType;
    solver.distanceMethod = authored.distanceMethod;
    solver.weightFunction = authored.weightFunction;
    solver.normalizeMethod = authored.normalizeMethod;
    solver.twistAxis = authored.twistAxis;
    solver.numInputs = static_cast<std::uint16_t>(authored.joints.size());
    solver.numPoses = static_cast<std::uint16_t>(authored.numPoses());
    // RigLogic 4 reads the authored radius in the rig's angle unit, every metric alike.
    solver.radius = degrees ? tdm::frad{tdm::fdeg{authored.radius}}.value : authored.radius;
    solver.weightThreshold = authored.weightThreshold;
    mapMetric(authored, &solver, lists, memRes);
    return solver;
}

// The unit-wide lists the solver records index, grown as the solvers resolve: the pose controls the
// unit writes (`outputs.positions` per pose output), the converted driver joints and the quaternion
// reads, each joint once.
struct UnitObjects {
    PortObjects outputs;
    Vector<std::uint32_t> writerOf;
    UnorderedMap<PersistentId, std::uint16_t> rotationOf;
    UnorderedMap<PersistentId, std::uint16_t> quaternionOf;

    explicit UnitObjects(MemoryResource* memRes) :
        outputs{memRes},
        writerOf{memRes},
        rotationOf{memRes},
        quaternionOf{memRes} {
    }
};

// Resolves the solver's driver rows against the unit's lists: a row of the family the space holds is
// read directly into its input row; a row of the other family goes through a conversion of its joint's
// rotation (one per joint per unit); an Euler-authored row of a rotation metric under quaternion
// rotation reads its joint's quaternion as it is (one per joint per unit). The slots the rows land on
// are the chunks' to fill.
void resolveDrivers(const SolverSource& authored,
                    RotationType rotationType,
                    UnitObjects* unit,
                    RBFSolver* solver,
                    CompiledLists* lists,
                    MemoryResource* memRes) {
    const bool quaternions = (rotationType == RotationType::Quaternions);
    UnorderedMap<PersistentId, std::size_t> conversionOf{memRes};
    // A row of the other family converts, and every row read as a quaternion is of it.
    const auto converted = [quaternions](JointAttribute attribute) {
        return quaternions ? isEulerFamily(attribute) : isQuaternionFamily(attribute);
    };
    solver->directFirst = endOf(lists->inputRows);
    solver->conversionsFirst = endOf(lists->conversions);
    RBFEulerRotation* const eulerBegin = lists->eulerRotations.data() + solver->eulerRotationsFirst;
    RBFEulerRotation* const eulerEnd = eulerBegin + solver->numEulerRotations;
    for (std::uint16_t r = 0u; r < solver->numInputs; ++r) {
        const PersistentId joint = authored.joints[r];
        const JointAttribute attribute = authored.attributes[r];
        if (joint == PersistentId{}) {
            continue;
        }
        if (readsQuaternion(*solver, attribute, joint, rotationType)) {
            // A row shadowed by a later row of its joint and component has no reader.
            const auto found = std::find_if(eulerBegin, eulerEnd, [r, attribute](const RBFEulerRotation& candidate) {
                return candidate.rows[componentOf(attribute)] == r;
            });
            if ((found == eulerEnd) || (found->quaternion != kNoRow)) {
                continue;
            }
            const auto shared = unit->quaternionOf.find(joint);
            if (shared != unit->quaternionOf.end()) {
                found->quaternion = shared->second;
                continue;
            }
            found->quaternion = static_cast<std::uint16_t>(unit->quaternionOf.size());
            unit->quaternionOf.emplace(joint, found->quaternion);
            continue;
        }
        if (!converted(attribute)) {
            lists->inputRows.push_back(r);
            continue;
        }
        auto found = conversionOf.find(joint);
        if (found == conversionOf.end()) {
            const std::size_t position = lists->conversions.size();
            found = conversionOf.emplace(joint, position).first;
            RBFRotationConversion conversion{};
            std::fill(std::begin(conversion.rows), std::end(conversion.rows), kNoRow);
            std::uint16_t rotation = 0u;
            const auto shared = unit->rotationOf.find(joint);
            if (shared != unit->rotationOf.end()) {
                rotation = shared->second;
            } else {
                rotation = static_cast<std::uint16_t>(unit->rotationOf.size());
                unit->rotationOf.emplace(joint, rotation);
            }
            lists->conversions.push_back(conversion);
            lists->conversionRotations.push_back(rotation);
        }
        lists->conversions[found->second].rows[componentOf(attribute)] = r;
    }
    solver->numDirect = static_cast<std::uint16_t>(lists->inputRows.size() - solver->directFirst);
    solver->numConversions = static_cast<std::uint16_t>(lists->conversions.size() - solver->conversionsFirst);
    lists->inputSlots.resize(lists->inputRows.size(), kInvalidSlot);
}

// Resolves the solver's poses against the unit's outputs: every pose output a position in the unit's
// list, the solver's distinct ones its outputs. False where the solver's distinct outputs pass their 16-bit length.
bool resolvePoses(const SolverSource& authored,
                  std::uint32_t solverIndex,
                  UnitObjects* unit,
                  RBFSolver* solver,
                  CompiledLists* lists,
                  MemoryResource* memRes) {
    solver->posesFirst = endOf(lists->solverPoses);
    solver->outputsFirst = endOf(lists->outputs);
    const std::size_t inputsFirst = lists->poseInputSlots.size();
    const std::size_t poseOutputsFirst = lists->poseOutputs.size();
    lists->poseInputsFirst.push_back(static_cast<std::uint32_t>(inputsFirst));
    lists->poseInputSlots.resize(inputsFirst + authored.poseInputs.size(), kInvalidSlot);
    for (std::size_t p = 0ul; p < authored.numPoses(); ++p) {
        const auto inputs = authored.inputsOf(p);
        const auto outputs = authored.outputsOf(p);
        const auto weights = authored.weightsOf(p);
        const RBFPose record{static_cast<std::uint32_t>(inputsFirst + authored.poseInputOffsets[p]),
                             static_cast<std::uint32_t>(inputs.size()),
                             static_cast<std::uint32_t>(lists->poseOutputs.size()),
                             static_cast<std::uint32_t>(outputs.size())};
        for (const PersistentId control : outputs) {
            unit->outputs.add(control);
            const std::uint16_t position = unit->outputs.positions.back();
            if (position == unit->writerOf.size()) {
                unit->writerOf.push_back(solverIndex);
            }
            lists->poseOutputs.push_back(position);
        }
        lists->poseOutputWeights.insert(lists->poseOutputWeights.end(), weights.begin(), weights.end());
        lists->solverPoses.push_back(record);
    }
    Vector<std::uint16_t> rowOf{unit->outputs.objects.size(), kNoRow, memRes};
    for (std::size_t o = poseOutputsFirst; o < lists->poseOutputs.size(); ++o) {
        const std::uint16_t output = lists->poseOutputs[o];
        if (rowOf[output] == kNoRow) {
            rowOf[output] = static_cast<std::uint16_t>(lists->outputs.size() - solver->outputsFirst);
            lists->outputs.push_back(output);
        }
        lists->poseOutputRows.push_back(rowOf[output]);
    }
    const std::size_t numOutputs = lists->outputs.size() - solver->outputsFirst;
    solver->numOutputs = static_cast<std::uint16_t>(numOutputs);
    return numOutputs <= std::numeric_limits<std::uint16_t>::max();
}

// The lists one chunk declares, reused across the chunks of a compile: the Transform reads, the distinct
// pose multipliers (`multipliers.positions` per declared one, in solver order), the distinct pose controls
// written (`outputChunk[position]` the chunk that holds the control's declaration).
struct ChunkDeclarations {
    Vector<PersistentId> joints;
    Vector<JointAttribute> attributes;
    PortObjects multipliers;
    Vector<PersistentId> controls;
    Vector<std::uint32_t> outputChunk;

    explicit ChunkDeclarations(MemoryResource* memRes) :
        joints{memRes},
        attributes{memRes},
        multipliers{memRes},
        controls{memRes},
        outputChunk{memRes} {
    }
};

// The joint of a conversion or a quaternion read: any authored row of it.
PersistentId jointOf(const SolverSource& authored, const std::uint16_t* rows, std::size_t numRows) {
    for (std::size_t c = 0ul; c < numRows; ++c) {
        if (rows[c] != kNoRow) {
            return authored.joints[rows[c]];
        }
    }
    return PersistentId{};
}

// Declares the chunk's ports solver by solver and writes the slots into the unit's slot lists. Transform first: a
// solver's direct rows, then the span of each converted joint (the family the space holds), then each quaternion
// read's four; Control: the pose multipliers; the chunk's distinct pose controls written.
Result declareSolverPorts(const RBFSource& source,
                          const UnitObjects& objects,
                          const TransformLayout& transformLayout,
                          std::uint32_t chunkIndex,
                          Ports* ports,
                          CompiledLists* lists,
                          ChunkDeclarations* declared) {
    const RBFChunk& chunk = lists->chunks[chunkIndex];
    const JointAttribute convertedFirst = transformLayout.rotationAttributes()[0];
    const Slot convertedSpan = transformLayout.rotationSpan;
    const std::uint32_t* solvers = lists->chunkSolvers.data() + chunk.solversFirst;
    declared->joints.clear();
    declared->attributes.clear();
    declared->multipliers.clear();
    declared->controls.clear();
    for (std::uint32_t s = 0u; s < chunk.numSolvers; ++s) {
        const SolverSource& authored = source.solvers[solvers[s]];
        const RBFSolver& solver = lists->solvers[solvers[s]];
        for (std::uint32_t i = solver.directFirst; i < solver.directFirst + solver.numDirect; ++i) {
            declared->joints.push_back(authored.joints[lists->inputRows[i]]);
            declared->attributes.push_back(authored.attributes[lists->inputRows[i]]);
        }
        for (std::uint32_t i = solver.conversionsFirst; i < solver.conversionsFirst + solver.numConversions; ++i) {
            const PersistentId joint = jointOf(authored, lists->conversions[i].rows, 4ul);
            for (std::uint8_t c = 0u; c < convertedSpan; ++c) {
                declared->joints.push_back(joint);
                declared->attributes.push_back(attributeAt(convertedFirst, c));
            }
        }
        for (std::uint32_t i = solver.eulerRotationsFirst; i < solver.eulerRotationsFirst + solver.numEulerRotations; ++i) {
            const RBFEulerRotation& rotation = lists->eulerRotations[i];
            if (rotation.quaternion == kNoRow) {
                continue;
            }
            const PersistentId joint = jointOf(authored, rotation.rows, 3ul);
            for (std::uint8_t c = 0u; c < 4u; ++c) {
                declared->joints.push_back(joint);
                declared->attributes.push_back(attributeAt(JointAttribute::QuaternionX, c));
            }
        }
        for (const PersistentId control : authored.poseInputs) {
            declared->multipliers.add(control);
        }
    }
    const Result transforms = ports->read(chunkIndex,
                                          AddressSpace::Transform,
                                          ConstArrayView<PersistentId>{declared->joints},
                                          ConstArrayView<JointAttribute>{declared->attributes});
    if (!transforms) {
        return transforms;
    }
    const Result multipliers =
        ports->read(chunkIndex, AddressSpace::Control, ConstArrayView<PersistentId>{declared->multipliers.objects});
    if (!multipliers) {
        return multipliers;
    }
    for (std::uint32_t s = 0u; s < chunk.numSolvers; ++s) {
        const RBFSolver& solver = lists->solvers[solvers[s]];
        for (std::uint32_t i = solver.outputsFirst; i < solver.outputsFirst + solver.numOutputs; ++i) {
            const std::uint16_t output = lists->outputs[i];
            if (declared->outputChunk[output] != chunkIndex) {
                declared->outputChunk[output] = chunkIndex;
                declared->controls.push_back(objects.outputs.objects[output]);
            }
        }
    }
    const Result outputs = ports->write(chunkIndex, AddressSpace::Control, ConstArrayView<PersistentId>{declared->controls});
    if (!outputs) {
        return outputs;
    }
    const auto transformSlots = ports->readSlots(chunkIndex, AddressSpace::Transform);
    const auto controlSlots = ports->readSlots(chunkIndex, AddressSpace::Control);
    const auto outputSlots = ports->writeSlots(chunkIndex, AddressSpace::Control);
    std::size_t transform = 0ul;
    std::size_t multiplier = 0ul;
    for (std::uint32_t s = 0u; s < chunk.numSolvers; ++s) {
        const RBFSolver& solver = lists->solvers[solvers[s]];
        for (std::uint32_t i = solver.directFirst; i < solver.directFirst + solver.numDirect; ++i) {
            lists->inputSlots[i] = transformSlots[transform++];
        }
        for (std::uint32_t i = solver.conversionsFirst; i < solver.conversionsFirst + solver.numConversions; ++i) {
            lists->rotationSlots[lists->conversionRotations[i]] = transformSlots[transform];
            transform += convertedSpan;
        }
        for (std::uint32_t i = solver.eulerRotationsFirst; i < solver.eulerRotationsFirst + solver.numEulerRotations; ++i) {
            const RBFEulerRotation& rotation = lists->eulerRotations[i];
            if (rotation.quaternion != kNoRow) {
                lists->quaternionSlots[rotation.quaternion] = transformSlots[transform];
                transform += 4ul;
            }
        }
        const std::size_t inputsFirst = lists->poseInputsFirst[solvers[s]];
        for (std::size_t i = 0ul; i < source.solvers[solvers[s]].poseInputs.size(); ++i) {
            lists->poseInputSlots[inputsFirst + i] = controlSlots[declared->multipliers.positions[multiplier++]];
        }
    }
    std::size_t output = 0ul;
    for (std::uint32_t s = 0u; s < chunk.numSolvers; ++s) {
        const RBFSolver& solver = lists->solvers[solvers[s]];
        for (std::uint32_t i = solver.outputsFirst; i < solver.outputsFirst + solver.numOutputs; ++i) {
            const std::uint16_t position = lists->outputs[i];
            if (declared->outputChunk[position] == chunkIndex) {
                declared->outputChunk[position] = kNoChunk;
                lists->outputSlots[position] = outputSlots[output++];
            }
        }
    }
    return Status::Ok;
}

// The chunk's solvers writer before reader: a solver follows every solver of the chunk whose pose control a
// multiplier of its reads (`edges`, reader then writer per pair), the ordinal order otherwise. False where a pass
// places no solver: the multipliers form a ring (RBFSolverDependencyCycle, a solver multiplied by its own pose control
// a ring of one), which no order serves. `ordered` and `placed` are the caller's scratch, `placed` a byte a solver,
// zero on entry and on return.
bool orderWritersFirst(ConstArrayView<std::uint32_t> edges,
                       ConstArrayView<std::uint32_t> chunkOfSolver,
                       std::uint32_t chunk,
                       Vector<std::uint32_t>* members,
                       Vector<std::uint32_t>* ordered,
                       Vector<std::uint8_t>* placedScratch) {
    Vector<std::uint8_t>& placed = *placedScratch;
    ordered->clear();
    bool progressed = true;
    while (progressed && (ordered->size() < members->size())) {
        progressed = false;
        for (const std::uint32_t s : *members) {
            if (placed[s] != 0u) {
                continue;
            }
            bool ready = true;
            for (std::size_t e = 0ul; ready && (e < edges.size()); e += 2ul) {
                const std::uint32_t writer = edges[e + 1ul];
                ready = (edges[e] != s) || (chunkOfSolver[writer] != chunk) || (placed[writer] != 0u);
            }
            if (ready) {
                ordered->push_back(s);
                placed[s] = 1u;
                progressed = true;
            }
        }
    }
    for (const std::uint32_t s : *members) {
        placed[s] = 0u;
    }
    std::copy(ordered->begin(), ordered->end(), members->begin());
    return progressed;
}

// The unit's chunks, each serving every LOD of it: its Prepare chunk, then one per component of its solvers, a
// component the solvers chained by a multiplier reading another's pose control, so no chunk reads what another
// writes; two solvers of two chunks writing one pose control (RBFSolverOutputDuplicate) are two writers of one Control
// slot, which the plan refuses. A rotation two chunks convert stands in both chunks' lists: each converts it for itself.
// A solver's conversions are given their entries among the unit's rotations. False where a chunk's solvers have no
// order (orderWritersFirst).
bool cutChunks(const RBFSource& source,
               const UnitObjects& objects,
               ConstArrayView<std::uint32_t> edges,
               Components* components,
               CompiledLists* lists,
               MemoryResource* memRes) {
    const auto numSolvers = static_cast<std::uint32_t>(source.solvers.size());
    Vector<std::uint32_t> componentOfRoot{numSolvers, kNoComponent, memRes};
    Vector<std::uint32_t> componentOf{memRes};
    componentOf.reserve(numSolvers);
    std::uint32_t numComponents = 0u;
    for (std::uint32_t s = 0u; s < numSolvers; ++s) {
        std::uint32_t& component = componentOfRoot[components->rootOf(s)];
        if (component == kNoComponent) {
            component = numComponents++;
        }
        componentOf.push_back(component);
    }
    Vector<std::uint32_t> rotationChunk{objects.rotationOf.size(), kNoChunk, memRes};
    Vector<std::uint32_t> rotationEntry{objects.rotationOf.size(), 0u, memRes};
    lists->chunks.push_back(RBFChunk{0u, 0u, 0u, 0u});
    Vector<std::uint32_t> chunkOfSolver{numSolvers, kNoChunk, memRes};
    Vector<std::uint32_t> members{memRes};
    members.reserve(numSolvers);
    Vector<std::uint32_t> ordered{memRes};
    ordered.reserve(numSolvers);
    Vector<std::uint8_t> placed{numSolvers, std::uint8_t{0u}, memRes};
    for (std::uint32_t k = 0u; k < numComponents; ++k) {
        RBFChunk chunk{};
        chunk.solversFirst = endOf(lists->chunkSolvers);
        chunk.rotationsFirst = endOf(lists->chunkRotations);
        const auto index = endOf(lists->chunks);
        members.clear();
        for (std::uint32_t s = 0u; s < numSolvers; ++s) {
            if (componentOf[s] == k) {
                members.push_back(s);
                chunkOfSolver[s] = index;
            }
        }
        if (!orderWritersFirst(edges, ConstArrayView<std::uint32_t>{chunkOfSolver}, index, &members, &ordered, &placed)) {
            return false;
        }
        for (const std::uint32_t s : members) {
            const RBFSolver& solver = lists->solvers[s];
            lists->chunkSolvers.push_back(s);
            for (std::uint32_t i = solver.conversionsFirst; i < solver.conversionsFirst + solver.numConversions; ++i) {
                const std::uint16_t rotation = lists->conversionRotations[i];
                if (rotationChunk[rotation] != index) {
                    rotationChunk[rotation] = index;
                    rotationEntry[rotation] = endOf(lists->chunkRotations);
                    lists->chunkRotations.push_back(rotation);
                }
                lists->conversions[i].entry = rotationEntry[rotation];
            }
        }
        chunk.numSolvers = endOf(lists->chunkSolvers) - chunk.solversFirst;
        chunk.numRotations = endOf(lists->chunkRotations) - chunk.rotationsFirst;
        lists->chunks.push_back(chunk);
    }
    return true;
}

// Whether the solver's kernels convert between the rotation families per frame: a driver of the other family than the
// Transform space holds, or an Euler triple under a rotation metric the space's quaternion read does not carry.
bool convertsRotations(const RBFSolver& solver) {
    return (solver.numConversions != 0u) || (solver.metricConversions != 0u);
}

// The settings of chunk `k` of the tables a unit lays, every chunk stating `lods`, the LODs the unit's chunk states.
ChunkConfig chunkConfigOf(ConstArrayView<RBFSolver> solvers,
                          ConstArrayView<std::uint32_t> chunkSolvers,
                          const RBFChunk& chunk,
                          LODRange lods) {
    ChunkConfig chunkConfig{lods};
    const bool prepare = (chunk.numSolvers == 0u);
    chunkConfig.type = prepare ? ChunkType::Prepare : ChunkType::Compute;
    chunkConfig.store = prepare ? StorePolicy::Compose : StorePolicy::OverwriteIfExclusive;
    chunkConfig.size = chunkSizeOf(solvers, chunkSolvers, chunk);
    return chunkConfig;
}

template<typename T>
void copyList(const Vector<T>& list, ArrayView<T> view) {
    std::copy(list.begin(), list.end(), view.begin());
}

// The unit's block of `lists`: allocated whole, each list copied into its table, then every solver's neutral row and
// tables written into `values` through `kernels`; refused as the block refuses `lengths`.
Result fillBlock(const RBFSource& source,
                 const CompiledLists& lists,
                 const RBFCompiledTables::Lengths& lengths,
                 const RBFKernels& kernels,
                 RBFComputeUnit* unit) {
    const Result allocated = unit->allocate(unit->memRes, lengths);
    if (!allocated) {
        return allocated;
    }
    copyList(lists.solvers, unit->solvers);
    copyList(lists.chunks, unit->chunks);
    copyList(lists.solverPoses, unit->solverPoses);
    copyList(lists.poseOutputWeights, unit->poseOutputWeights);
    copyList(lists.conversions, unit->conversions);
    copyList(lists.chunkSolvers, unit->chunkSolvers);
    copyList(lists.eulerRotations, unit->eulerRotations);
    copyList(lists.chunkRotations, unit->chunkRotations);
    copyList(lists.outputSlots, unit->outputSlots);
    copyList(lists.rotationSlots, unit->rotationSlots);
    copyList(lists.quaternionSlots, unit->quaternionSlots);
    copyList(lists.inputSlots, unit->inputSlots);
    copyList(lists.inputRows, unit->inputRows);
    copyList(lists.metricRows, unit->metricRows);
    copyList(lists.poseInputSlots, unit->poseInputSlots);
    copyList(lists.outputs, unit->outputs);
    copyList(lists.poseOutputRows, unit->poseOutputRows);
    // buildTables loads and stores the tables aligned.
    assert((reinterpret_cast<std::uintptr_t>(unit->values.data()) % cacheLineAlignment) == 0ul);
    RBFTableScratch tables{unit->memRes};
    for (std::size_t s = 0ul; s < unit->solvers.size(); ++s) {
        const SolverSource& authored = source.solvers[s];
        RBFSolver& solver = unit->solvers[s];
        for (std::uint16_t r = 0u; r < solver.numInputs; ++r) {
            unit->values[solver.neutralOffset + r] = (authored.attributes[r] == JointAttribute::QuaternionW) ? 1.0f : 0.0f;
        }
        kernels.buildTables(&solver,
                            *unit,
                            unit->convention,
                            ConstArrayView<float>{authored.targets},
                            ConstArrayView<float>{authored.scales},
                            authored.automaticRadius,
                            unit->values.data(),
                            &tables);
    }
    return Status::Ok;
}

}  // namespace

RBFComputeModule::RBFComputeModule(const Configuration& config_) :
    config{config_},
    transformLayout{config_},
    features{featuresOf(config_.cpu)} {
}

ComputeUnit* RBFComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<RBFComputeUnit>{memRes}.newObject(memRes);
}

void RBFComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    auto* rbf = static_cast<RBFComputeUnit*>(unit);
    rbf->poses.release(memRes);
    PolyAllocator<RBFComputeUnit>{memRes}.deleteObject(rbf);
}

ComputeState* RBFComputeModule::createState(const ComputeUnit* unit,
                                            Lane numLanes,
                                            std::uint32_t /*unused*/,
                                            MemoryResource* memRes) const {
    const auto& compiled = *static_cast<const RBFComputeUnit*>(unit);
    return createLaneListsState<RBFComputeState>(numLanes, compiled.tiling, memRes, compiled, numLanes, memRes);
}

void RBFComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<RBFComputeState>{memRes}.deleteObject(static_cast<RBFComputeState*>(state));
}

// The solver table, then the rbfPoseIdTable whose poses an id keeps for the finer ones.
constexpr UnitType kRBFUnitTypes[] = {dna3::units::rbfSolverIdTable, dna3::units::rbfPoseIdTable};

ModuleMetadata RBFComputeModule::metadata() const {
    return ModuleMetadata{ConstArrayView<UnitType>{kRBFUnitTypes, 2ul},
                          units::compiledRBF,
                          1u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

namespace {

// The rotation convention the fragment's descriptor states.
EulerConvention conventionOf(const Fragment& fragment) {
    const auto descriptor = fragment.descriptor();
    return EulerConvention{descriptor.rotationSequence(),
                           descriptor.rotationSigns(),
                           descriptor.rotationMeasure() != dna3::RotationMeasure::Radian};
}

// Whether the unit at `unitId` keeps the id's pose table: the fragment lists one there and a solver table finer.
bool keepsPoses(const CompileContext& context, n2io::UnitId unitId) {
    return context.fragment().unit(dna3::units::rbfPoseIdTable, unitId) &&
           CompileContextAccess::units(context).listedFiner(ConstArrayView<UnitType>{kRBFUnitTypes, 1ul}, unitId);
}

// The compilation (fragment, u) over DNA3 unit u: its solvers compiled and resolved against the unit's
// lists once, the tables laid out end to end, the chunks cut once for every LOD u's chunk states and each declared, then
// the unit's block allocated once at its final length and the tables built into it.
Result compileTables(CompileContext* context,
                     const TransformLayout& transformLayout,
                     const ActiveFeatures& features,
                     RBFComputeUnit* target) {
    const Fragment& fragment = context->fragment();
    Ports* ports = context->ports();
    const n2io::UnitId unitId = context->unitId();
    const ConstArrayView<const ComputeUnit*> published = context->published();
    RBFComputeUnit& unit = *target;
    MemoryResource* memRes = unit.memRes;
    unit.unit = unitId;
    unit.convention = conventionOf(fragment);
    // The id keeps its pose table where a finer id lists a solver table, waiting while it is not loaded; past that, an
    // id listing no solver table compiles nothing.
    if (keepsPoses(*context, unitId)) {
        if (fragment.unit(dna3::units::rbfPoseIdTable, unitId).status() != n2io::UnitStatus::Ready) {
            return Status::NotResident;
        }
        readRBFPoses(fragment, unitId, &unit.poses, unit.memRes);
    }
    if (!fragment.unit(dna3::units::rbfSolverIdTable, unitId)) {
        return Status::Ok;
    }
    RBFSource source{memRes};
    const Result read = source.read(fragment, CompileContextAccess::units(*context), published, unitId, memRes);
    if (!read) {
        return read;
    }
    const auto numSolvers = static_cast<std::uint32_t>(source.solvers.size());
    if (numSolvers == 0u) {
        return Status::Ok;
    }
    const RBFKernels kernels = rbfKernels(features, unit.convention.sequence);
    CompiledLists lists{memRes};
    UnitObjects objects{memRes};
    std::size_t valuesLength = 0ul;
    lists.solvers.reserve(numSolvers);
    for (std::uint32_t s = 0u; s < numSolvers; ++s) {
        RBFSolver solver = compileSolver(source.solvers[s], unit.convention.degrees, &lists, memRes);
        if (!layoutTables(&solver, &valuesLength)) {
            return Status::ModuleRefused;
        }
        resolveDrivers(source.solvers[s], transformLayout.rotationType, &objects, &solver, &lists, memRes);
        if (!resolvePoses(source.solvers[s], s, &objects, &solver, &lists, memRes)) {
            return Status::ModuleRefused;
        }
        const RBFEulerRotation* rotations = lists.eulerRotations.data() + solver.eulerRotationsFirst;
        solver.metricConversions = static_cast<std::uint16_t>(
            std::count_if(rotations, rotations + solver.numEulerRotations, [](const RBFEulerRotation& rotation) {
                return rotation.quaternion == kNoRow;
            }));
        if (convertsRotations(solver) && (kernels.conversions.rotations == nullptr)) {
            return Result{Status::RotationSequenceNotSupported, static_cast<std::size_t>(unit.convention.sequence)};
        }
        lists.solvers.push_back(solver);
    }
    lists.outputSlots.assign(objects.outputs.objects.size(), kInvalidSlot);
    lists.rotationSlots.assign(objects.rotationOf.size(), kInvalidSlot);
    lists.quaternionSlots.assign(objects.quaternionOf.size(), kInvalidSlot);
    Components components{numSolvers, memRes};
    Vector<std::uint32_t> edges{memRes};
    for (std::uint32_t s = 0u; s < numSolvers; ++s) {
        for (const PersistentId control : source.solvers[s].poseInputs) {
            const std::uint16_t position = objects.outputs.positionOf(control);
            if (position == kNoPosition) {
                continue;
            }
            const std::uint32_t writer = objects.writerOf[position];
            components.unite(s, writer);
            edges.push_back(s);
            edges.push_back(writer);
        }
    }
    unit.numLODs = context->metadata().numLODs;
    // The chunks list every solver once, each at every LOD the unit's chunk states.
    lists.chunkSolvers.reserve(std::size_t{numSolvers});
    if (!cutChunks(source, objects, ConstArrayView<std::uint32_t>{edges}, &components, &lists, memRes)) {
        return Status::ModuleRefused;
    }
    ChunkDeclarations declared{memRes};
    declared.outputChunk.assign(lists.outputSlots.size(), kNoChunk);
    for (std::uint32_t k = 0u; k < lists.chunks.size(); ++k) {
        const ChunkConfig chunkConfig = chunkConfigOf(ConstArrayView<RBFSolver>{lists.solvers},
                                                      ConstArrayView<std::uint32_t>{lists.chunkSolvers},
                                                      lists.chunks[k],
                                                      context->lods());
        const bool prepare = (chunkConfig.type == ChunkType::Prepare);
        Result ported = prepare ? Result{} : declareSolverPorts(source, objects, transformLayout, k, ports, &lists, &declared);
        if (ported) {
            ported = ports->configure(k, chunkConfig);
        }
        if (!ported) {
            return ported;
        }
    }
    // A list past the 32-bit offsets that address it is refused.
    RBFCompiledTables::Lengths lengths{};
    const bool held =
        asLength(valuesLength, &lengths.values) && asLength(lists.solvers.size(), &lengths.solvers) &&
        asLength(lists.chunks.size(), &lengths.chunks) && asLength(lists.solverPoses.size(), &lengths.solverPoses) &&
        asLength(lists.poseOutputs.size(), &lengths.poseOutputs) && asLength(lists.conversions.size(), &lengths.conversions) &&
        asLength(lists.chunkSolvers.size(), &lengths.chunkSolvers) &&
        asLength(lists.eulerRotations.size(), &lengths.eulerRotations) &&
        asLength(lists.chunkRotations.size(), &lengths.chunkRotations) &&
        asLength(lists.outputSlots.size(), &lengths.outputSlots) &&
        asLength(lists.rotationSlots.size(), &lengths.rotationSlots) &&
        asLength(lists.quaternionSlots.size(), &lengths.quaternionSlots) && asLength(lists.inputSlots.size(), &lengths.inputs) &&
        asLength(lists.metricRows.size(), &lengths.metricRows) &&
        asLength(lists.poseInputSlots.size(), &lengths.poseInputSlots) && asLength(lists.outputs.size(), &lengths.outputs);
    if (!held) {
        return Status::ModuleRefused;
    }
    return fillBlock(source, lists, lengths, kernels, &unit);
}

// Declares the chunks of the bounded tables of `unit` at `lods`, the LODs its chunk states, by slot, each as declareSolverPorts
// declares it from the source: per solver its direct slots, the `rotationSpan` slots of each conversion's rotation and the 4 of
// each quaternion read (Transform), the pose multipliers once each in first-use order (Control), then each output slot once at
// its first solver (Control writes); the Prepare chunk its settings alone. ModuleRefused where a span passes the slots a Slot
// numbers, else what Ports refuses.
Result declareRestoredChunks(Ports* ports, const RBFComputeUnit& unit, LODRange lods, std::uint32_t rotationSpan) {
    const Result refused{Status::ModuleRefused, dna3::units::rbfSolverIdTable};
    Vector<Slot> transforms{unit.memRes};
    Vector<Slot> multipliers{unit.memRes};
    Vector<Slot> writes{unit.memRes};
    Vector<std::uint32_t> outputChunk{unit.outputSlots.size(), kNoChunk, unit.memRes};
    // Appends the `span` slots from `offset` to the chunk's Transform reads; false where they pass the slots a Slot
    // numbers.
    const auto appendSpan = [&transforms](Slot offset, std::uint32_t span) {
        if (std::uint64_t{offset} + span > std::numeric_limits<Slot>::max()) {
            return false;
        }
        for (std::uint32_t c = 0u; c < span; ++c) {
            transforms.push_back(static_cast<Slot>(offset + c));
        }
        return true;
    };
    const ConstArrayView<RBFSolver> solvers{unit.solvers.data(), unit.solvers.size()};
    const ConstArrayView<std::uint32_t> chunkSolvers{unit.chunkSolvers.data(), unit.chunkSolvers.size()};
    for (std::uint32_t k = 0u; k < unit.chunks.size(); ++k) {
        const RBFChunk& chunk = unit.chunks[k];
        transforms.clear();
        multipliers.clear();
        writes.clear();
        for (std::uint32_t i = chunk.solversFirst; i < chunk.solversFirst + chunk.numSolvers; ++i) {
            const RBFSolver& solver = solvers[chunkSolvers[i]];
            const ConstArrayView<Slot> direct = unit.inputSlotsOf(solver);
            transforms.insert(transforms.end(), direct.begin(), direct.end());
            bool spans = true;
            for (const RBFRotationConversion& conversion : unit.conversionsOf(solver)) {
                spans = spans && appendSpan(unit.rotationSlots[unit.chunkRotations[conversion.entry]], rotationSpan);
            }
            for (const RBFEulerRotation& rotation : unit.eulerRotationsOf(solver)) {
                spans = spans && ((rotation.quaternion == kNoRow) || appendSpan(unit.quaternionSlots[rotation.quaternion], 4u));
            }
            if (!spans) {
                return refused;
            }
            for (const RBFPose& pose : unit.posesOf(solver)) {
                for (std::uint32_t p = pose.inputOffset; p < pose.inputOffset + pose.numInputs; ++p) {
                    const Slot multiplier = unit.poseInputSlots[p];
                    if (std::find(multipliers.begin(), multipliers.end(), multiplier) == multipliers.end()) {
                        multipliers.push_back(multiplier);
                    }
                }
            }
            for (const std::uint16_t output : unit.outputsOf(solver)) {
                if (outputChunk[output] != k) {
                    outputChunk[output] = k;
                    writes.push_back(unit.outputSlots[output]);
                }
            }
        }
        Result declared{};
        if (chunk.numSolvers != 0u) {
            declared = ports->read(k, AddressSpace::Transform, ConstArrayView<Slot>{transforms.data(), transforms.size()});
            if (declared) {
                declared = ports->read(k, AddressSpace::Control, ConstArrayView<Slot>{multipliers.data(), multipliers.size()});
            }
            if (declared) {
                declared = ports->write(k, AddressSpace::Control, ConstArrayView<Slot>{writes.data(), writes.size()});
            }
        }
        if (declared) {
            declared = ports->configure(k, chunkConfigOf(solvers, chunkSolvers, chunk, lods));
        }
        if (!declared) {
            return declared;
        }
    }
    return Status::Ok;
}

}  // namespace

Result RBFComputeModule::compile(CompileContext* context, ComputeUnit* computeUnit) const {
    auto* target = static_cast<RBFComputeUnit*>(computeUnit);
    const Result compiled = compileTables(context, transformLayout, features, target);
    const Result formed = makeView(target);
    return compiled ? formed : compiled;
}

Result RBFComputeModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const RBFComputeUnit*>(unit);
    const LODRange span = spanOf(setAt(lodSetsOf(*fragment), unitId));
    bool active = (ports.chunks() == source.chunks.size());
    for (std::uint32_t k = 0u; active && (k < ports.chunks()); ++k) {
        const LODRange lods = ports.configuration(k).lods;
        active = (lods.first == span.first) && (lods.end == span.end);
    }
    const RBFPoseUnit none{};
    const RBFPoseUnit& kept = (source.poses.get() != nullptr) ? *source.poses.get() : none;
    const impl::CompiledArrays::Held trailing[] = {
        impl::heldArrayOf(ConstArrayView<RBFPoseLists>{kept.poses.data(), kept.poses.size()}),
        impl::heldArrayOf(ConstArrayView<PersistentId>{kept.inputs.data(), kept.inputs.size()}),
        impl::heldArrayOf(ConstArrayView<PersistentId>{kept.outputs.data(), kept.outputs.size()}),
        impl::heldArrayOf(ConstArrayView<float>{kept.weights.data(), kept.weights.size()})};
    const bool dumped =
        active && (impl::dumpCompiledTables<format::CompiledRBFUnit>(dna3::ext::image(fragment),
                                                                     unitId,
                                                                     source,
                                                                     ports,
                                                                     ConstArrayView<impl::CompiledArrays::Held>{trailing, 4u},
                                                                     FloatingPointType::Float,
                                                                     source.memRes) != nullptr);
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::rbfSolverIdTable};
}

Result RBFComputeModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<RBFComputeUnit*>(unit);
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->unitId();
    const Result refused{Status::ModuleRefused, dna3::units::rbfSolverIdTable};
    using Unit = format::CompiledRBFUnit;
    impl::CompiledArrays arrays;
    using Fields = n2io::Reflect<Unit>;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(fragment, unitId), &arrays)) {
        return refused;
    }
    const std::uint32_t keptPoses = arrays.lengthOf<Unit, Fields::Poses>();
    const std::uint32_t keptInputs = arrays.lengthOf<Unit, Fields::PoseInputs>();
    const std::uint32_t keptOutputs = arrays.lengthOf<Unit, Fields::PoseOutputs>();
    // The kept pose table stands where the compile keeps one, its weights parallel to its outputs.
    const bool keeps = keepsPoses(*context, unitId);
    if ((arrays.lengthOf<Unit, Fields::PoseWeights>() != keptOutputs) ||
        (!keeps && ((keptPoses | keptInputs | keptOutputs) != 0u))) {
        return refused;
    }
    char* kept[4] = {nullptr, nullptr, nullptr, nullptr};
    if (keeps) {
        RBFPoseUnit* poses = target->poses.capture(target->memRes, RBFPoseUnit::Lengths{keptPoses, keptInputs, keptOutputs});
        if (poses == nullptr) {
            return refused;
        }
        kept[0] = reinterpret_cast<char*>(poses->poses.data());
        kept[1] = reinterpret_cast<char*>(poses->inputs.data());
        kept[2] = reinterpret_cast<char*>(poses->outputs.data());
        kept[3] = reinterpret_cast<char*>(poses->weights.data());
    }
    const RBFCompiledTables::Lengths lengths{arrays.lengthOf<Unit, Fields::Values>(),
                                             arrays.lengthOf<Unit, Fields::Solvers>(),
                                             arrays.lengthOf<Unit, Fields::Chunks>(),
                                             arrays.lengthOf<Unit, Fields::SolverPoses>(),
                                             arrays.lengthOf<Unit, Fields::PoseOutputWeights>(),
                                             arrays.lengthOf<Unit, Fields::Conversions>(),
                                             arrays.lengthOf<Unit, Fields::ChunkSolvers>(),
                                             arrays.lengthOf<Unit, Fields::EulerRotations>(),
                                             arrays.lengthOf<Unit, Fields::ChunkRotations>(),
                                             arrays.lengthOf<Unit, Fields::OutputSlots>(),
                                             arrays.lengthOf<Unit, Fields::RotationSlots>(),
                                             arrays.lengthOf<Unit, Fields::QuaternionSlots>(),
                                             arrays.lengthOf<Unit, Fields::InputSlots>(),
                                             arrays.lengthOf<Unit, Fields::MetricRows>(),
                                             arrays.lengthOf<Unit, Fields::PoseInputSlots>(),
                                             arrays.lengthOf<Unit, Fields::Outputs>()};
    const Result restored = impl::restoreCompiledTables(arrays,
                                                        lengths,
                                                        context->ports(),
                                                        target,
                                                        ConstArrayView<char*>{kept, keeps ? 4u : 0u},
                                                        FloatingPointType::Float,
                                                        target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    // The image's bytes may move after they are read: the bounds walk reads the copies alone. A unit of no solver holds
    // no table, as its compile leaves none.
    const bool solverless = (lengths.solvers == 0u);
    if (!target->bounded(target->poses.get(), target->memRes)) {
        return refused;
    }
    if (solverless) {
        target->release(target->memRes);
    }
    target->unit = unitId;
    target->convention = conventionOf(fragment);
    target->numLODs = solverless ? 0u : context->metadata().numLODs;
    const RBFKernels kernels = rbfKernels(features, target->convention.sequence);
    for (const RBFSolver& solver : target->solvers) {
        if (convertsRotations(solver) && (kernels.conversions.rotations == nullptr)) {
            return refused;
        }
    }
    const Result declared = declareRestoredChunks(context->ports(), *target, context->lods(), transformLayout.rotationSpan);
    return declared ? makeView(target) : declared;
}

Result RBFComputeModule::makeView(RBFComputeUnit* unit) const {
    unit->kernels = rbfKernels(features, unit->convention.sequence);
    unit->rotationType = transformLayout.rotationType;
    unit->rotationSpan = transformLayout.rotationSpan;
    const LaneWidths widths{unit->kernels.vectorWidth, unit->kernels.narrowWidth};
    const LaneThresholds thresholds{laneThresholdOf(widths.tile), laneThresholdOf(widths.tail)};
    unit->tiling = LaneTiling{widths, thresholds};
    unit->prefetch = config.cpu.prefetch;
    // A refused block is viewed by none: the extents below are a unit's of no solver.
    const Result viewed = unit->view();
    unit->numInputs = 0u;
    unit->numMetrics = 0u;
    unit->poseStride = 0u;
    unit->numOutputs = 0u;
    for (const RBFSolver& solver : unit->solvers) {
        unit->numInputs = std::max(unit->numInputs, static_cast<std::uint32_t>(solver.numInputs));
        unit->numMetrics = std::max(unit->numMetrics, solver.numMetrics);
        unit->poseStride = std::max(unit->poseStride, solver.poseStride);
        unit->numOutputs = std::max(unit->numOutputs, static_cast<std::uint32_t>(solver.numOutputs));
    }
    return viewed;
}

void RBFComputeModule::evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& target = *static_cast<const RBFComputeUnit*>(unit);
    ChunkLaneLists* laneLists = laneListsOf(state);
    const auto end = static_cast<std::uint32_t>(std::min(std::size_t{chunk.end}, target.chunks.size()));
    if (chunk.begin >= end) {
        return;
    }
    const RBFChunk& first = target.chunks[chunk.begin];
    const RBFChunk& last = target.chunks[end - 1u];
    if (first.numSolvers == 0u) {
        partitionLanes(instance, chunk.lod, pool->lod(0u), &target.tiling, laneLists);
        if (last.numSolvers == 0u) {
            return;
        }
    }
    const LaneLists& lists = listsAt(laneLists, chunk.lod, pool->lod(0u));
    const ConstArrayView<float> transforms = static_cast<const RigInstance*>(instance)->values(AddressSpace::Transform);
    const ArrayView<float> controls = instance->values(AddressSpace::Control);
    const Lane stride = instance->laneStride();
    const RBFKernels& kernels = target.kernels;
    float* const work = pool->buffer();
    const LaneState* states = lists.states;
    // The lane form takes one vector: a span of adjacent tiled vectors goes to it vector by vector.
    LaneRange lanes{};
    for (RangeWalk walk{lists, target.tiling, lists.forms}; walk.next(&lanes);) {
        if (lanes.numLanes == 1u) {
            kernels.evaluateLane(target, first, last, kernels.conversions, work, transforms, controls, stride, lanes.offset);
        } else if (lanes.numLanes < kernels.vectorWidth) {
            kernels.evaluateNarrowLanes(target,
                                        first,
                                        last,
                                        kernels.narrowLaneConversions,
                                        work,
                                        transforms,
                                        controls,
                                        stride,
                                        lanes,
                                        states);
        } else {
            for (Lane offset = lanes.offset; offset < lanes.offset + lanes.numLanes; offset += kernels.vectorWidth) {
                kernels.evaluateLanes(target,
                                      first,
                                      last,
                                      kernels.laneConversions,
                                      work,
                                      transforms,
                                      controls,
                                      stride,
                                      LaneRange{offset, kernels.vectorWidth},
                                      states);
            }
        }
    }
}

}  // namespace rl5
