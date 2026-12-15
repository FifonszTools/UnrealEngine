// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One ML compute unit's tables as its compile left them, one array a table of rl5::MLCompiledTables in the order of its
// block, the network values as the values of the compile's storage type; then whether the unit keeps its operations, a
// fact of the fragment's finer ids its tables do not state (a unit that keeps may keep none).
struct CompiledMLUnit : n2io::UnitDef<units::compiledML, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledML";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<float> values;
    n2io::Array<std::uint16_t> halfValues;
    n2io::Array<MLOperationLists> producedOperations;
    n2io::Array<n2io::PersistentId> producedLists;
    n2io::Array<MLTransformScatter> transformScatters;
    n2io::Array<MLOperation> operations;
    n2io::Array<MLChunk> chunks;
    n2io::Array<std::uint32_t> dependencySpans;
    n2io::Array<float> sumWeights;
    n2io::Array<MLControlRow> controlRows;
    n2io::Array<MLAdditiveRow> additiveRows;
    n2io::Array<MLRotationGroup> rotationGroups;
    n2io::Array<MLNetwork> networks;
    n2io::Array<MLLayer> layers;
    n2io::Array<float> activationParams;
    n2io::Array<Slot> maskSlots;
    n2io::Array<Slot> gatherSlots;
    std::uint32_t keeps;  // MLComputeUnit::keeps, 0 or 1
    std::uint32_t tailPadding;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::MLOperationIdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledMLUnit) == 312u && alignof(CompiledMLUnit) == 8u, "the compiled ML unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::MLOperationLists> {
    struct Id : Field<rl5::MLOperationLists, decltype(rl5::MLOperationLists::id), &rl5::MLOperationLists::id> {
        static const std::size_t kOffset = offsetof(rl5::MLOperationLists, id);
        static constexpr const char* name() {
            return "id";
        }
    };
    struct Width : Field<rl5::MLOperationLists, decltype(rl5::MLOperationLists::width), &rl5::MLOperationLists::width> {
        static const std::size_t kOffset = offsetof(rl5::MLOperationLists, width);
        static constexpr const char* name() {
            return "width";
        }
    };
    struct NumRegions
        : Field<rl5::MLOperationLists, decltype(rl5::MLOperationLists::numRegions), &rl5::MLOperationLists::numRegions> {
        static const std::size_t kOffset = offsetof(rl5::MLOperationLists, numRegions);
        static constexpr const char* name() {
            return "numRegions";
        }
    };
    struct Type : Field<rl5::MLOperationLists, decltype(rl5::MLOperationLists::type), &rl5::MLOperationLists::type> {
        static const std::size_t kOffset = offsetof(rl5::MLOperationLists, type);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct Reserved : Field<rl5::MLOperationLists, decltype(rl5::MLOperationLists::reserved), &rl5::MLOperationLists::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLOperationLists, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    using Fields = reflect::FieldList<Id, Width, NumRegions, Type, Reserved>;
};

template<>
struct Reflect<rl5::MLTransformScatter> {
    struct Additive
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::additive), &rl5::MLTransformScatter::additive> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, additive);
        static constexpr const char* name() {
            return "additive";
        }
    };
    struct NumAdditives : Field<rl5::MLTransformScatter,
                                decltype(rl5::MLTransformScatter::numAdditives),
                                &rl5::MLTransformScatter::numAdditives> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, numAdditives);
        static constexpr const char* name() {
            return "numAdditives";
        }
    };
    struct Rotations
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::rotations), &rl5::MLTransformScatter::rotations> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, rotations);
        static constexpr const char* name() {
            return "rotations";
        }
    };
    struct NumRotations : Field<rl5::MLTransformScatter,
                                decltype(rl5::MLTransformScatter::numRotations),
                                &rl5::MLTransformScatter::numRotations> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, numRotations);
        static constexpr const char* name() {
            return "numRotations";
        }
    };
    struct NumQuaternions : Field<rl5::MLTransformScatter,
                                  decltype(rl5::MLTransformScatter::numQuaternions),
                                  &rl5::MLTransformScatter::numQuaternions> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, numQuaternions);
        static constexpr const char* name() {
            return "numQuaternions";
        }
    };
    struct ChangeOfBasis : Field<rl5::MLTransformScatter,
                                 decltype(rl5::MLTransformScatter::changeOfBasis),
                                 &rl5::MLTransformScatter::changeOfBasis> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, changeOfBasis);
        static constexpr const char* name() {
            return "changeOfBasis";
        }
    };
    struct FlushBefore
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::flushBefore), &rl5::MLTransformScatter::flushBefore> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, flushBefore);
        static constexpr const char* name() {
            return "flushBefore";
        }
    };
    struct Convert
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::convert), &rl5::MLTransformScatter::convert> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, convert);
        static constexpr const char* name() {
            return "convert";
        }
    };
    struct Remap : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::remap), &rl5::MLTransformScatter::remap> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, remap);
        static constexpr const char* name() {
            return "remap";
        }
    };
    struct Degrees
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::degrees), &rl5::MLTransformScatter::degrees> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, degrees);
        static constexpr const char* name() {
            return "degrees";
        }
    };
    struct TargetAxis
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::targetAxis), &rl5::MLTransformScatter::targetAxis> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, targetAxis);
        static constexpr const char* name() {
            return "targetAxis";
        }
    };
    struct AxisSigns
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::axisSigns), &rl5::MLTransformScatter::axisSigns> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, axisSigns);
        static constexpr const char* name() {
            return "axisSigns";
        }
    };
    struct Determinant
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::determinant), &rl5::MLTransformScatter::determinant> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, determinant);
        static constexpr const char* name() {
            return "determinant";
        }
    };
    struct RotationSigns : Field<rl5::MLTransformScatter,
                                 decltype(rl5::MLTransformScatter::rotationSigns),
                                 &rl5::MLTransformScatter::rotationSigns> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, rotationSigns);
        static constexpr const char* name() {
            return "rotationSigns";
        }
    };
    struct QuaternionSigns : Field<rl5::MLTransformScatter,
                                   decltype(rl5::MLTransformScatter::quaternionSigns),
                                   &rl5::MLTransformScatter::quaternionSigns> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, quaternionSigns);
        static constexpr const char* name() {
            return "quaternionSigns";
        }
    };
    struct Sequence
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::sequence), &rl5::MLTransformScatter::sequence> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, sequence);
        static constexpr const char* name() {
            return "sequence";
        }
    };
    struct Signs : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::signs), &rl5::MLTransformScatter::signs> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, signs);
        static constexpr const char* name() {
            return "signs";
        }
    };
    struct Reserved
        : Field<rl5::MLTransformScatter, decltype(rl5::MLTransformScatter::reserved), &rl5::MLTransformScatter::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLTransformScatter, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    using Fields = reflect::FieldList<Additive,
                                      NumAdditives,
                                      Rotations,
                                      NumRotations,
                                      NumQuaternions,
                                      ChangeOfBasis,
                                      FlushBefore,
                                      Convert,
                                      Remap,
                                      Degrees,
                                      TargetAxis,
                                      AxisSigns,
                                      Determinant,
                                      RotationSigns,
                                      QuaternionSigns,
                                      Sequence,
                                      Signs,
                                      Reserved>;
};

template<>
struct Reflect<rl5::MLOperation> {
    struct Type : Field<rl5::MLOperation, decltype(rl5::MLOperation::kind), &rl5::MLOperation::kind> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, kind);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct InPlace : Field<rl5::MLOperation, decltype(rl5::MLOperation::inPlace), &rl5::MLOperation::inPlace> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, inPlace);
        static constexpr const char* name() {
            return "inPlace";
        }
    };
    struct Write : Field<rl5::MLOperation, decltype(rl5::MLOperation::write), &rl5::MLOperation::write>,
                   rl5::format::SlotsOf<rl5::AddressSpace::Intermediate> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, write);
        static constexpr const char* name() {
            return "write";
        }
    };
    struct Buffer : Field<rl5::MLOperation, decltype(rl5::MLOperation::buffer), &rl5::MLOperation::buffer> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, buffer);
        static constexpr const char* name() {
            return "buffer";
        }
    };
    struct Width : Field<rl5::MLOperation, decltype(rl5::MLOperation::width), &rl5::MLOperation::width> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, width);
        static constexpr const char* name() {
            return "width";
        }
    };
    struct Masks : Field<rl5::MLOperation, decltype(rl5::MLOperation::masks), &rl5::MLOperation::masks> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, masks);
        static constexpr const char* name() {
            return "masks";
        }
    };
    struct NumMasks : Field<rl5::MLOperation, decltype(rl5::MLOperation::numMasks), &rl5::MLOperation::numMasks> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, numMasks);
        static constexpr const char* name() {
            return "numMasks";
        }
    };
    struct Dependencies : Field<rl5::MLOperation, decltype(rl5::MLOperation::dependencies), &rl5::MLOperation::dependencies> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, dependencies);
        static constexpr const char* name() {
            return "dependencies";
        }
    };
    struct NumDependencies
        : Field<rl5::MLOperation, decltype(rl5::MLOperation::numDependencies), &rl5::MLOperation::numDependencies> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, numDependencies);
        static constexpr const char* name() {
            return "numDependencies";
        }
    };
    struct First : Field<rl5::MLOperation, decltype(rl5::MLOperation::first), &rl5::MLOperation::first> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, first);
        static constexpr const char* name() {
            return "first";
        }
    };
    struct NumRows : Field<rl5::MLOperation, decltype(rl5::MLOperation::numRows), &rl5::MLOperation::numRows> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, numRows);
        static constexpr const char* name() {
            return "numRows";
        }
    };
    struct InputSlots : Field<rl5::MLOperation, decltype(rl5::MLOperation::inputSlots), &rl5::MLOperation::inputSlots> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, inputSlots);
        static constexpr const char* name() {
            return "inputSlots";
        }
    };
    struct NumInputs : Field<rl5::MLOperation, decltype(rl5::MLOperation::numInputs), &rl5::MLOperation::numInputs> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    struct NumWrites : Field<rl5::MLOperation, decltype(rl5::MLOperation::numWrites), &rl5::MLOperation::numWrites> {
        static const std::size_t kOffset = offsetof(rl5::MLOperation, numWrites);
        static constexpr const char* name() {
            return "numWrites";
        }
    };
    using Fields = reflect::FieldList<Type,
                                      InPlace,
                                      Write,
                                      Buffer,
                                      Width,
                                      Masks,
                                      NumMasks,
                                      Dependencies,
                                      NumDependencies,
                                      First,
                                      NumRows,
                                      InputSlots,
                                      NumInputs,
                                      NumWrites>;
};

template<>
struct Reflect<rl5::MLChunk> {
    struct First : Field<rl5::MLChunk, decltype(rl5::MLChunk::first), &rl5::MLChunk::first> {
        static const std::size_t kOffset = offsetof(rl5::MLChunk, first);
        static constexpr const char* name() {
            return "first";
        }
    };
    struct NumOperations : Field<rl5::MLChunk, decltype(rl5::MLChunk::numOperations), &rl5::MLChunk::numOperations> {
        static const std::size_t kOffset = offsetof(rl5::MLChunk, numOperations);
        static constexpr const char* name() {
            return "numOperations";
        }
    };
    using Fields = reflect::FieldList<First, NumOperations>;
};

template<>
struct Reflect<rl5::MLControlRow> {
    struct Slot : Field<rl5::MLControlRow, decltype(rl5::MLControlRow::slot), &rl5::MLControlRow::slot>,
                  rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(rl5::MLControlRow, slot);
        static constexpr const char* name() {
            return "slot";
        }
    };
    struct Reserved : Field<rl5::MLControlRow, decltype(rl5::MLControlRow::reserved), &rl5::MLControlRow::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLControlRow, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    struct Source : Field<rl5::MLControlRow, decltype(rl5::MLControlRow::source), &rl5::MLControlRow::source> {
        static const std::size_t kOffset = offsetof(rl5::MLControlRow, source);
        static constexpr const char* name() {
            return "source";
        }
    };
    struct DefaultValue : Field<rl5::MLControlRow, decltype(rl5::MLControlRow::defaultValue), &rl5::MLControlRow::defaultValue> {
        static const std::size_t kOffset = offsetof(rl5::MLControlRow, defaultValue);
        static constexpr const char* name() {
            return "defaultValue";
        }
    };
    using Fields = reflect::FieldList<Slot, Reserved, Source, DefaultValue>;
};

template<>
struct Reflect<rl5::MLAdditiveRow> {
    struct Slot : Field<rl5::MLAdditiveRow, decltype(rl5::MLAdditiveRow::slot), &rl5::MLAdditiveRow::slot>,
                  rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(rl5::MLAdditiveRow, slot);
        static constexpr const char* name() {
            return "slot";
        }
    };
    struct Reserved : Field<rl5::MLAdditiveRow, decltype(rl5::MLAdditiveRow::reserved), &rl5::MLAdditiveRow::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLAdditiveRow, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    struct Source : Field<rl5::MLAdditiveRow, decltype(rl5::MLAdditiveRow::source), &rl5::MLAdditiveRow::source> {
        static const std::size_t kOffset = offsetof(rl5::MLAdditiveRow, source);
        static constexpr const char* name() {
            return "source";
        }
    };
    struct Factor : Field<rl5::MLAdditiveRow, decltype(rl5::MLAdditiveRow::factor), &rl5::MLAdditiveRow::factor> {
        static const std::size_t kOffset = offsetof(rl5::MLAdditiveRow, factor);
        static constexpr const char* name() {
            return "factor";
        }
    };
    using Fields = reflect::FieldList<Slot, Reserved, Source, Factor>;
};

template<>
struct Reflect<rl5::MLRotationGroup> {
    struct Slot : Field<rl5::MLRotationGroup, decltype(rl5::MLRotationGroup::slot), &rl5::MLRotationGroup::slot>,
                  rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(rl5::MLRotationGroup, slot);
        static constexpr const char* name() {
            return "slot";
        }
    };
    struct Quaternion
        : Field<rl5::MLRotationGroup, decltype(rl5::MLRotationGroup::quaternion), &rl5::MLRotationGroup::quaternion> {
        static const std::size_t kOffset = offsetof(rl5::MLRotationGroup, quaternion);
        static constexpr const char* name() {
            return "quaternion";
        }
    };
    struct Reserved : Field<rl5::MLRotationGroup, decltype(rl5::MLRotationGroup::reserved), &rl5::MLRotationGroup::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLRotationGroup, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    struct Sources : Field<rl5::MLRotationGroup, decltype(rl5::MLRotationGroup::sources), &rl5::MLRotationGroup::sources> {
        static const std::size_t kOffset = offsetof(rl5::MLRotationGroup, sources);
        static constexpr const char* name() {
            return "sources";
        }
    };
    using Fields = reflect::FieldList<Slot, Quaternion, Reserved, Sources>;
};

template<>
struct Reflect<rl5::MLNetwork> {
    struct Values : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::values), &rl5::MLNetwork::values> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, values);
        static constexpr const char* name() {
            return "values";
        }
    };
    struct NumValues : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::numValues), &rl5::MLNetwork::numValues> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, numValues);
        static constexpr const char* name() {
            return "numValues";
        }
    };
    struct Layers : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::layers), &rl5::MLNetwork::layers> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, layers);
        static constexpr const char* name() {
            return "layers";
        }
    };
    struct NumLayers : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::numLayers), &rl5::MLNetwork::numLayers> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, numLayers);
        static constexpr const char* name() {
            return "numLayers";
        }
    };
    struct Inputs : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::inputs), &rl5::MLNetwork::inputs> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, inputs);
        static constexpr const char* name() {
            return "inputs";
        }
    };
    struct Outputs : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::outputs), &rl5::MLNetwork::outputs> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, outputs);
        static constexpr const char* name() {
            return "outputs";
        }
    };
    struct Half : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::half), &rl5::MLNetwork::half> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, half);
        static constexpr const char* name() {
            return "half";
        }
    };
    struct InputOffset : Field<rl5::MLNetwork, decltype(rl5::MLNetwork::inputOffset), &rl5::MLNetwork::inputOffset> {
        static const std::size_t kOffset = offsetof(rl5::MLNetwork, inputOffset);
        static constexpr const char* name() {
            return "inputOffset";
        }
    };
    using Fields = reflect::FieldList<Values, NumValues, Layers, NumLayers, Inputs, Outputs, Half, InputOffset>;
};

template<>
struct Reflect<rl5::MLLayer> {
    struct Weights : Field<rl5::MLLayer, decltype(rl5::MLLayer::weights), &rl5::MLLayer::weights> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, weights);
        static constexpr const char* name() {
            return "weights";
        }
    };
    struct Biases : Field<rl5::MLLayer, decltype(rl5::MLLayer::biases), &rl5::MLLayer::biases> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, biases);
        static constexpr const char* name() {
            return "biases";
        }
    };
    struct Inputs : Field<rl5::MLLayer, decltype(rl5::MLLayer::inputs), &rl5::MLLayer::inputs> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, inputs);
        static constexpr const char* name() {
            return "inputs";
        }
    };
    struct Outputs : Field<rl5::MLLayer, decltype(rl5::MLLayer::outputs), &rl5::MLLayer::outputs> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, outputs);
        static constexpr const char* name() {
            return "outputs";
        }
    };
    struct PaddedOutputs : Field<rl5::MLLayer, decltype(rl5::MLLayer::paddedOutputs), &rl5::MLLayer::paddedOutputs> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, paddedOutputs);
        static constexpr const char* name() {
            return "paddedOutputs";
        }
    };
    struct Params : Field<rl5::MLLayer, decltype(rl5::MLLayer::params), &rl5::MLLayer::params> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, params);
        static constexpr const char* name() {
            return "params";
        }
    };
    struct Activation : Field<rl5::MLLayer, decltype(rl5::MLLayer::activation), &rl5::MLLayer::activation> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, activation);
        static constexpr const char* name() {
            return "activation";
        }
    };
    struct Reserved : Field<rl5::MLLayer, decltype(rl5::MLLayer::reserved), &rl5::MLLayer::reserved> {
        static const std::size_t kOffset = offsetof(rl5::MLLayer, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    using Fields = reflect::FieldList<Weights, Biases, Inputs, Outputs, PaddedOutputs, Params, Activation, Reserved>;
};

template<>
struct Reflect<rl5::format::CompiledMLUnit> {
    using Unit = rl5::format::CompiledMLUnit;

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
    struct Values : Field<Unit, decltype(Unit::values), &Unit::values>, rl5::format::ValuesOf<rl5::FloatingPointType::Float> {
        static const std::size_t kOffset = offsetof(Unit, values);
        static constexpr const char* name() {
            return "values";
        }
    };
    struct HalfValues : Field<Unit, decltype(Unit::halfValues), &Unit::halfValues>,
                        rl5::format::ValuesOf<rl5::FloatingPointType::HalfFloat> {
        static const std::size_t kOffset = offsetof(Unit, halfValues);
        static constexpr const char* name() {
            return "halfValues";
        }
    };
    struct ProducedOperations : Field<Unit, decltype(Unit::producedOperations), &Unit::producedOperations> {
        static const std::size_t kOffset = offsetof(Unit, producedOperations);
        static constexpr const char* name() {
            return "producedOperations";
        }
    };
    struct ProducedLists : Field<Unit, decltype(Unit::producedLists), &Unit::producedLists> {
        static const std::size_t kOffset = offsetof(Unit, producedLists);
        static constexpr const char* name() {
            return "producedLists";
        }
    };
    struct TransformScatters : Field<Unit, decltype(Unit::transformScatters), &Unit::transformScatters> {
        static const std::size_t kOffset = offsetof(Unit, transformScatters);
        static constexpr const char* name() {
            return "transformScatters";
        }
    };
    struct Operations : Field<Unit, decltype(Unit::operations), &Unit::operations> {
        static const std::size_t kOffset = offsetof(Unit, operations);
        static constexpr const char* name() {
            return "operations";
        }
    };
    struct Chunks : Field<Unit, decltype(Unit::chunks), &Unit::chunks> {
        static const std::size_t kOffset = offsetof(Unit, chunks);
        static constexpr const char* name() {
            return "chunks";
        }
    };
    struct DependencySpans : Field<Unit, decltype(Unit::dependencySpans), &Unit::dependencySpans> {
        static const std::size_t kOffset = offsetof(Unit, dependencySpans);
        static constexpr const char* name() {
            return "dependencySpans";
        }
    };
    struct SumWeights : Field<Unit, decltype(Unit::sumWeights), &Unit::sumWeights> {
        static const std::size_t kOffset = offsetof(Unit, sumWeights);
        static constexpr const char* name() {
            return "sumWeights";
        }
    };
    struct ControlRows : Field<Unit, decltype(Unit::controlRows), &Unit::controlRows> {
        static const std::size_t kOffset = offsetof(Unit, controlRows);
        static constexpr const char* name() {
            return "controlRows";
        }
    };
    struct AdditiveRows : Field<Unit, decltype(Unit::additiveRows), &Unit::additiveRows> {
        static const std::size_t kOffset = offsetof(Unit, additiveRows);
        static constexpr const char* name() {
            return "additiveRows";
        }
    };
    struct RotationGroups : Field<Unit, decltype(Unit::rotationGroups), &Unit::rotationGroups> {
        static const std::size_t kOffset = offsetof(Unit, rotationGroups);
        static constexpr const char* name() {
            return "rotationGroups";
        }
    };
    struct Networks : Field<Unit, decltype(Unit::networks), &Unit::networks> {
        static const std::size_t kOffset = offsetof(Unit, networks);
        static constexpr const char* name() {
            return "networks";
        }
    };
    struct Layers : Field<Unit, decltype(Unit::layers), &Unit::layers> {
        static const std::size_t kOffset = offsetof(Unit, layers);
        static constexpr const char* name() {
            return "layers";
        }
    };
    struct ActivationParams : Field<Unit, decltype(Unit::activationParams), &Unit::activationParams> {
        static const std::size_t kOffset = offsetof(Unit, activationParams);
        static constexpr const char* name() {
            return "activationParams";
        }
    };
    struct MaskSlots : Field<Unit, decltype(Unit::maskSlots), &Unit::maskSlots>, rl5::format::SlotsOf<rl5::AddressSpace::Mask> {
        static const std::size_t kOffset = offsetof(Unit, maskSlots);
        static constexpr const char* name() {
            return "maskSlots";
        }
    };
    struct GatherSlots : Field<Unit, decltype(Unit::gatherSlots), &Unit::gatherSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, gatherSlots);
        static constexpr const char* name() {
            return "gatherSlots";
        }
    };
    struct Keeps : Field<Unit, decltype(Unit::keeps), &Unit::keeps> {
        static const std::size_t kOffset = offsetof(Unit, keeps);
        static constexpr const char* name() {
            return "keeps";
        }
    };
    struct TailPadding : Field<Unit, decltype(Unit::tailPadding), &Unit::tailPadding> {
        static const std::size_t kOffset = offsetof(Unit, tailPadding);
        static constexpr const char* name() {
            return "tailPadding";
        }
    };
    using Fields = reflect::FieldList<SlotTables,
                                      SlotObjects,
                                      Values,
                                      HalfValues,
                                      ProducedOperations,
                                      ProducedLists,
                                      TransformScatters,
                                      Operations,
                                      Chunks,
                                      DependencySpans,
                                      SumWeights,
                                      ControlRows,
                                      AdditiveRows,
                                      RotationGroups,
                                      Networks,
                                      Layers,
                                      ActivationParams,
                                      MaskSlots,
                                      GatherSlots,
                                      Keeps,
                                      TailPadding>;
};

}  // namespace n2io
