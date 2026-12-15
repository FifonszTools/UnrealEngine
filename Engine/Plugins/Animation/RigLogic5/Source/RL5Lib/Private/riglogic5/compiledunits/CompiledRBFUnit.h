// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One RBF compute unit's tables as its compile left them, one array a table of rl5::RBFCompiledTables in the order of
// its block, then the pose table the unit keeps for finer compiles, one array a table of rl5::RBFPoseUnit; nothing the
// machine chose (the kernels, the extents and the pool buffer lengths are formed again). `values` holds the floats the
// cook's kernel wrote.
struct CompiledRBFUnit : n2io::UnitDef<units::compiledRBF, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledRBF";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<float> values;
    n2io::Array<RBFSolver> solvers;
    n2io::Array<RBFChunk> chunks;
    n2io::Array<RBFPose> solverPoses;
    n2io::Array<float> poseOutputWeights;
    n2io::Array<RBFRotationConversion> conversions;
    n2io::Array<std::uint32_t> chunkSolvers;
    n2io::Array<RBFEulerRotation> eulerRotations;
    n2io::Array<std::uint16_t> chunkRotations;
    n2io::Array<Slot> outputSlots;
    n2io::Array<Slot> rotationSlots;
    n2io::Array<Slot> quaternionSlots;
    n2io::Array<Slot> inputSlots;
    n2io::Array<std::uint16_t> inputRows;
    n2io::Array<std::uint16_t> metricRows;
    n2io::Array<Slot> poseInputSlots;
    n2io::Array<std::uint16_t> outputs;
    n2io::Array<std::uint16_t> poseOutputRows;
    n2io::Array<RBFPoseLists> poses;
    n2io::Array<n2io::PersistentId> poseInputs;
    n2io::Array<n2io::PersistentId> poseOutputs;
    n2io::Array<float> poseWeights;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::RBFSolverIdTableUnit, n2io::Same>,
                                           n2io::Dependency<dna3::format::RBFPoseIdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledRBFUnit) == 384u && alignof(CompiledRBFUnit) == 8u, "the compiled RBF unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::RBFSolver> {
    using Record = rl5::RBFSolver;

    struct Radius : Field<Record, decltype(Record::radius), &Record::radius> {
        static const std::size_t kOffset = offsetof(Record, radius);
        static constexpr const char* name() {
            return "radius";
        }
    };
    struct RadiusSquared : Field<Record, decltype(Record::radiusSquared), &Record::radiusSquared> {
        static const std::size_t kOffset = offsetof(Record, radiusSquared);
        static constexpr const char* name() {
            return "radiusSquared";
        }
    };
    struct WeightThreshold : Field<Record, decltype(Record::weightThreshold), &Record::weightThreshold> {
        static const std::size_t kOffset = offsetof(Record, weightThreshold);
        static constexpr const char* name() {
            return "weightThreshold";
        }
    };
    struct PoseStride : Field<Record, decltype(Record::poseStride), &Record::poseStride> {
        static const std::size_t kOffset = offsetof(Record, poseStride);
        static constexpr const char* name() {
            return "poseStride";
        }
    };
    struct NumMetrics : Field<Record, decltype(Record::numMetrics), &Record::numMetrics> {
        static const std::size_t kOffset = offsetof(Record, numMetrics);
        static constexpr const char* name() {
            return "numMetrics";
        }
    };
    struct TargetOffset : Field<Record, decltype(Record::targetOffset), &Record::targetOffset> {
        static const std::size_t kOffset = offsetof(Record, targetOffset);
        static constexpr const char* name() {
            return "targetOffset";
        }
    };
    struct CoefficientOffset : Field<Record, decltype(Record::coefficientOffset), &Record::coefficientOffset> {
        static const std::size_t kOffset = offsetof(Record, coefficientOffset);
        static constexpr const char* name() {
            return "coefficientOffset";
        }
    };
    struct ScaleOffset : Field<Record, decltype(Record::scaleOffset), &Record::scaleOffset> {
        static const std::size_t kOffset = offsetof(Record, scaleOffset);
        static constexpr const char* name() {
            return "scaleOffset";
        }
    };
    struct NeutralOffset : Field<Record, decltype(Record::neutralOffset), &Record::neutralOffset> {
        static const std::size_t kOffset = offsetof(Record, neutralOffset);
        static constexpr const char* name() {
            return "neutralOffset";
        }
    };
    struct DirectFirst : Field<Record, decltype(Record::directFirst), &Record::directFirst> {
        static const std::size_t kOffset = offsetof(Record, directFirst);
        static constexpr const char* name() {
            return "directFirst";
        }
    };
    struct ConversionsFirst : Field<Record, decltype(Record::conversionsFirst), &Record::conversionsFirst> {
        static const std::size_t kOffset = offsetof(Record, conversionsFirst);
        static constexpr const char* name() {
            return "conversionsFirst";
        }
    };
    struct MetricRowsFirst : Field<Record, decltype(Record::metricRowsFirst), &Record::metricRowsFirst> {
        static const std::size_t kOffset = offsetof(Record, metricRowsFirst);
        static constexpr const char* name() {
            return "metricRowsFirst";
        }
    };
    struct EulerRotationsFirst : Field<Record, decltype(Record::eulerRotationsFirst), &Record::eulerRotationsFirst> {
        static const std::size_t kOffset = offsetof(Record, eulerRotationsFirst);
        static constexpr const char* name() {
            return "eulerRotationsFirst";
        }
    };
    struct PosesFirst : Field<Record, decltype(Record::posesFirst), &Record::posesFirst> {
        static const std::size_t kOffset = offsetof(Record, posesFirst);
        static constexpr const char* name() {
            return "posesFirst";
        }
    };
    struct OutputsFirst : Field<Record, decltype(Record::outputsFirst), &Record::outputsFirst> {
        static const std::size_t kOffset = offsetof(Record, outputsFirst);
        static constexpr const char* name() {
            return "outputsFirst";
        }
    };
    struct NumInputs : Field<Record, decltype(Record::numInputs), &Record::numInputs> {
        static const std::size_t kOffset = offsetof(Record, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    struct NumPoses : Field<Record, decltype(Record::numPoses), &Record::numPoses> {
        static const std::size_t kOffset = offsetof(Record, numPoses);
        static constexpr const char* name() {
            return "numPoses";
        }
    };
    struct NumDirect : Field<Record, decltype(Record::numDirect), &Record::numDirect> {
        static const std::size_t kOffset = offsetof(Record, numDirect);
        static constexpr const char* name() {
            return "numDirect";
        }
    };
    struct NumConversions : Field<Record, decltype(Record::numConversions), &Record::numConversions> {
        static const std::size_t kOffset = offsetof(Record, numConversions);
        static constexpr const char* name() {
            return "numConversions";
        }
    };
    struct NumEulerRotations : Field<Record, decltype(Record::numEulerRotations), &Record::numEulerRotations> {
        static const std::size_t kOffset = offsetof(Record, numEulerRotations);
        static constexpr const char* name() {
            return "numEulerRotations";
        }
    };
    struct NumOutputs : Field<Record, decltype(Record::numOutputs), &Record::numOutputs> {
        static const std::size_t kOffset = offsetof(Record, numOutputs);
        static constexpr const char* name() {
            return "numOutputs";
        }
    };
    struct MetricConversions : Field<Record, decltype(Record::metricConversions), &Record::metricConversions> {
        static const std::size_t kOffset = offsetof(Record, metricConversions);
        static constexpr const char* name() {
            return "metricConversions";
        }
    };
    struct SolverType : Field<Record, decltype(Record::solverType), &Record::solverType> {
        static const std::size_t kOffset = offsetof(Record, solverType);
        static constexpr const char* name() {
            return "solverType";
        }
    };
    struct DistanceMethod : Field<Record, decltype(Record::distanceMethod), &Record::distanceMethod> {
        static const std::size_t kOffset = offsetof(Record, distanceMethod);
        static constexpr const char* name() {
            return "distanceMethod";
        }
    };
    struct WeightFunction : Field<Record, decltype(Record::weightFunction), &Record::weightFunction> {
        static const std::size_t kOffset = offsetof(Record, weightFunction);
        static constexpr const char* name() {
            return "weightFunction";
        }
    };
    struct NormalizeMethod : Field<Record, decltype(Record::normalizeMethod), &Record::normalizeMethod> {
        static const std::size_t kOffset = offsetof(Record, normalizeMethod);
        static constexpr const char* name() {
            return "normalizeMethod";
        }
    };
    struct TwistAxis : Field<Record, decltype(Record::twistAxis), &Record::twistAxis> {
        static const std::size_t kOffset = offsetof(Record, twistAxis);
        static constexpr const char* name() {
            return "twistAxis";
        }
    };
    struct MapsMetric : Field<Record, decltype(Record::mapsMetric), &Record::mapsMetric> {
        static const std::size_t kOffset = offsetof(Record, mapsMetric);
        static constexpr const char* name() {
            return "mapsMetric";
        }
    };
    using Fields = reflect::FieldList<Radius,
                                      RadiusSquared,
                                      WeightThreshold,
                                      PoseStride,
                                      NumMetrics,
                                      TargetOffset,
                                      CoefficientOffset,
                                      ScaleOffset,
                                      NeutralOffset,
                                      DirectFirst,
                                      ConversionsFirst,
                                      MetricRowsFirst,
                                      EulerRotationsFirst,
                                      PosesFirst,
                                      OutputsFirst,
                                      NumInputs,
                                      NumPoses,
                                      NumDirect,
                                      NumConversions,
                                      NumEulerRotations,
                                      NumOutputs,
                                      MetricConversions,
                                      SolverType,
                                      DistanceMethod,
                                      WeightFunction,
                                      NormalizeMethod,
                                      TwistAxis,
                                      MapsMetric>;
};

template<>
struct Reflect<rl5::RBFChunk> {
    using Record = rl5::RBFChunk;

    struct SolversFirst : Field<Record, decltype(Record::solversFirst), &Record::solversFirst> {
        static const std::size_t kOffset = offsetof(Record, solversFirst);
        static constexpr const char* name() {
            return "solversFirst";
        }
    };
    struct NumSolvers : Field<Record, decltype(Record::numSolvers), &Record::numSolvers> {
        static const std::size_t kOffset = offsetof(Record, numSolvers);
        static constexpr const char* name() {
            return "numSolvers";
        }
    };
    struct RotationsFirst : Field<Record, decltype(Record::rotationsFirst), &Record::rotationsFirst> {
        static const std::size_t kOffset = offsetof(Record, rotationsFirst);
        static constexpr const char* name() {
            return "rotationsFirst";
        }
    };
    struct NumRotations : Field<Record, decltype(Record::numRotations), &Record::numRotations> {
        static const std::size_t kOffset = offsetof(Record, numRotations);
        static constexpr const char* name() {
            return "numRotations";
        }
    };
    using Fields = reflect::FieldList<SolversFirst, NumSolvers, RotationsFirst, NumRotations>;
};

template<>
struct Reflect<rl5::RBFPose> {
    using Record = rl5::RBFPose;

    struct InputOffset : Field<Record, decltype(Record::inputOffset), &Record::inputOffset> {
        static const std::size_t kOffset = offsetof(Record, inputOffset);
        static constexpr const char* name() {
            return "inputOffset";
        }
    };
    struct NumInputs : Field<Record, decltype(Record::numInputs), &Record::numInputs> {
        static const std::size_t kOffset = offsetof(Record, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    struct OutputOffset : Field<Record, decltype(Record::outputOffset), &Record::outputOffset> {
        static const std::size_t kOffset = offsetof(Record, outputOffset);
        static constexpr const char* name() {
            return "outputOffset";
        }
    };
    struct NumOutputs : Field<Record, decltype(Record::numOutputs), &Record::numOutputs> {
        static const std::size_t kOffset = offsetof(Record, numOutputs);
        static constexpr const char* name() {
            return "numOutputs";
        }
    };
    using Fields = reflect::FieldList<InputOffset, NumInputs, OutputOffset, NumOutputs>;
};

template<>
struct Reflect<rl5::RBFRotationConversion> {
    using Record = rl5::RBFRotationConversion;

    struct Entry : Field<Record, decltype(Record::entry), &Record::entry> {
        static const std::size_t kOffset = offsetof(Record, entry);
        static constexpr const char* name() {
            return "entry";
        }
    };
    struct Rows : Field<Record, decltype(Record::rows), &Record::rows> {
        static const std::size_t kOffset = offsetof(Record, rows);
        static constexpr const char* name() {
            return "rows";
        }
    };
    using Fields = reflect::FieldList<Entry, Rows>;
};

template<>
struct Reflect<rl5::RBFEulerRotation> {
    using Record = rl5::RBFEulerRotation;

    struct Rows : Field<Record, decltype(Record::rows), &Record::rows> {
        static const std::size_t kOffset = offsetof(Record, rows);
        static constexpr const char* name() {
            return "rows";
        }
    };
    struct MetricQuaternion : Field<Record, decltype(Record::metricQuaternion), &Record::metricQuaternion> {
        static const std::size_t kOffset = offsetof(Record, metricQuaternion);
        static constexpr const char* name() {
            return "metricQuaternion";
        }
    };
    struct Quaternion : Field<Record, decltype(Record::quaternion), &Record::quaternion> {
        static const std::size_t kOffset = offsetof(Record, quaternion);
        static constexpr const char* name() {
            return "quaternion";
        }
    };
    using Fields = reflect::FieldList<Rows, MetricQuaternion, Quaternion>;
};

template<>
struct Reflect<rl5::RBFPoseLists> {
    using Record = rl5::RBFPoseLists;

    struct Id : Field<Record, decltype(Record::id), &Record::id> {
        static const std::size_t kOffset = offsetof(Record, id);
        static constexpr const char* name() {
            return "id";
        }
    };
    struct InputsFirst : Field<Record, decltype(Record::inputsFirst), &Record::inputsFirst> {
        static const std::size_t kOffset = offsetof(Record, inputsFirst);
        static constexpr const char* name() {
            return "inputsFirst";
        }
    };
    struct NumInputs : Field<Record, decltype(Record::numInputs), &Record::numInputs> {
        static const std::size_t kOffset = offsetof(Record, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    struct OutputsFirst : Field<Record, decltype(Record::outputsFirst), &Record::outputsFirst> {
        static const std::size_t kOffset = offsetof(Record, outputsFirst);
        static constexpr const char* name() {
            return "outputsFirst";
        }
    };
    struct NumOutputs : Field<Record, decltype(Record::numOutputs), &Record::numOutputs> {
        static const std::size_t kOffset = offsetof(Record, numOutputs);
        static constexpr const char* name() {
            return "numOutputs";
        }
    };
    struct Scale : Field<Record, decltype(Record::scale), &Record::scale> {
        static const std::size_t kOffset = offsetof(Record, scale);
        static constexpr const char* name() {
            return "scale";
        }
    };
    struct Refused : Field<Record, decltype(Record::refused), &Record::refused> {
        static const std::size_t kOffset = offsetof(Record, refused);
        static constexpr const char* name() {
            return "refused";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    using Fields = reflect::FieldList<Id, InputsFirst, NumInputs, OutputsFirst, NumOutputs, Scale, Refused, Padding>;
};

template<>
struct Reflect<rl5::format::CompiledRBFUnit> {
    using Unit = rl5::format::CompiledRBFUnit;

    struct SlotTables : Field<Unit, decltype(Unit::slotTables), &Unit::slotTables> {
        static const std::size_t kOffset = offsetof(Unit, slotTables);
        static constexpr const char* name() {
            return "slotTables";
        }
    };
    struct SlotObjects : Field<Unit, decltype(Unit::slotObjects), &Unit::slotObjects> {
        static const std::size_t kOffset = offsetof(Unit, slotObjects);
        static constexpr const char* name() {
            return "slotObjects";
        }
    };
    struct Values : Field<Unit, decltype(Unit::values), &Unit::values> {
        static const std::size_t kOffset = offsetof(Unit, values);
        static constexpr const char* name() {
            return "values";
        }
    };
    struct Solvers : Field<Unit, decltype(Unit::solvers), &Unit::solvers> {
        static const std::size_t kOffset = offsetof(Unit, solvers);
        static constexpr const char* name() {
            return "solvers";
        }
    };
    struct Chunks : Field<Unit, decltype(Unit::chunks), &Unit::chunks> {
        static const std::size_t kOffset = offsetof(Unit, chunks);
        static constexpr const char* name() {
            return "chunks";
        }
    };
    struct SolverPoses : Field<Unit, decltype(Unit::solverPoses), &Unit::solverPoses> {
        static const std::size_t kOffset = offsetof(Unit, solverPoses);
        static constexpr const char* name() {
            return "solverPoses";
        }
    };
    struct PoseOutputWeights : Field<Unit, decltype(Unit::poseOutputWeights), &Unit::poseOutputWeights> {
        static const std::size_t kOffset = offsetof(Unit, poseOutputWeights);
        static constexpr const char* name() {
            return "poseOutputWeights";
        }
    };
    struct Conversions : Field<Unit, decltype(Unit::conversions), &Unit::conversions> {
        static const std::size_t kOffset = offsetof(Unit, conversions);
        static constexpr const char* name() {
            return "conversions";
        }
    };
    struct ChunkSolvers : Field<Unit, decltype(Unit::chunkSolvers), &Unit::chunkSolvers> {
        static const std::size_t kOffset = offsetof(Unit, chunkSolvers);
        static constexpr const char* name() {
            return "chunkSolvers";
        }
    };
    struct EulerRotations : Field<Unit, decltype(Unit::eulerRotations), &Unit::eulerRotations> {
        static const std::size_t kOffset = offsetof(Unit, eulerRotations);
        static constexpr const char* name() {
            return "eulerRotations";
        }
    };
    struct ChunkRotations : Field<Unit, decltype(Unit::chunkRotations), &Unit::chunkRotations> {
        static const std::size_t kOffset = offsetof(Unit, chunkRotations);
        static constexpr const char* name() {
            return "chunkRotations";
        }
    };
    struct OutputSlots : Field<Unit, decltype(Unit::outputSlots), &Unit::outputSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    struct RotationSlots : Field<Unit, decltype(Unit::rotationSlots), &Unit::rotationSlots>,
                           rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Unit, rotationSlots);
        static constexpr const char* name() {
            return "rotationSlots";
        }
    };
    struct QuaternionSlots : Field<Unit, decltype(Unit::quaternionSlots), &Unit::quaternionSlots>,
                             rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Unit, quaternionSlots);
        static constexpr const char* name() {
            return "quaternionSlots";
        }
    };
    struct InputSlots : Field<Unit, decltype(Unit::inputSlots), &Unit::inputSlots>,
                        rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Unit, inputSlots);
        static constexpr const char* name() {
            return "inputSlots";
        }
    };
    struct InputRows : Field<Unit, decltype(Unit::inputRows), &Unit::inputRows> {
        static const std::size_t kOffset = offsetof(Unit, inputRows);
        static constexpr const char* name() {
            return "inputRows";
        }
    };
    struct MetricRows : Field<Unit, decltype(Unit::metricRows), &Unit::metricRows> {
        static const std::size_t kOffset = offsetof(Unit, metricRows);
        static constexpr const char* name() {
            return "metricRows";
        }
    };
    struct PoseInputSlots : Field<Unit, decltype(Unit::poseInputSlots), &Unit::poseInputSlots>,
                            rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, poseInputSlots);
        static constexpr const char* name() {
            return "poseInputSlots";
        }
    };
    struct Outputs : Field<Unit, decltype(Unit::outputs), &Unit::outputs> {
        static const std::size_t kOffset = offsetof(Unit, outputs);
        static constexpr const char* name() {
            return "outputs";
        }
    };
    struct PoseOutputRows : Field<Unit, decltype(Unit::poseOutputRows), &Unit::poseOutputRows> {
        static const std::size_t kOffset = offsetof(Unit, poseOutputRows);
        static constexpr const char* name() {
            return "poseOutputRows";
        }
    };
    struct Poses : Field<Unit, decltype(Unit::poses), &Unit::poses> {
        static const std::size_t kOffset = offsetof(Unit, poses);
        static constexpr const char* name() {
            return "poses";
        }
    };
    struct PoseInputs : Field<Unit, decltype(Unit::poseInputs), &Unit::poseInputs> {
        static const std::size_t kOffset = offsetof(Unit, poseInputs);
        static constexpr const char* name() {
            return "poseInputs";
        }
    };
    struct PoseOutputs : Field<Unit, decltype(Unit::poseOutputs), &Unit::poseOutputs> {
        static const std::size_t kOffset = offsetof(Unit, poseOutputs);
        static constexpr const char* name() {
            return "poseOutputs";
        }
    };
    struct PoseWeights : Field<Unit, decltype(Unit::poseWeights), &Unit::poseWeights> {
        static const std::size_t kOffset = offsetof(Unit, poseWeights);
        static constexpr const char* name() {
            return "poseWeights";
        }
    };
    using Fields = reflect::FieldList<SlotTables,
                                      SlotObjects,
                                      Values,
                                      Solvers,
                                      Chunks,
                                      SolverPoses,
                                      PoseOutputWeights,
                                      Conversions,
                                      ChunkSolvers,
                                      EulerRotations,
                                      ChunkRotations,
                                      OutputSlots,
                                      RotationSlots,
                                      QuaternionSlots,
                                      InputSlots,
                                      InputRows,
                                      MetricRows,
                                      PoseInputSlots,
                                      Outputs,
                                      PoseOutputRows,
                                      Poses,
                                      PoseInputs,
                                      PoseOutputs,
                                      PoseWeights>;
};

}  // namespace n2io
