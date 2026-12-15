// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// What a chunk's derivative is taken over, its columns: the controls its gathers read, each once, then the
// Intermediate rows it imports; beside them a quaternion rig's chunk has the rotation records it multiplies into its
// joints' quads. `refuses` where the chunk's derivative is not built: a gather of it reads a control one of its own
// control scatters writes, whose value the gather saw the instance no longer holds.
struct MLChunkColumns {
    std::uint32_t first;         // (address) its columns' slots in `columnSlots`, `length` of them          [0]
    std::uint32_t controls;      // the first of them are Control slots, the rest Intermediate               [3]
    std::uint32_t length;        //                                                                           [7]
    std::uint32_t records;       // (address) a quaternion rig's: its rotation records in `records`,
                                 // `recordLength` of them                                                    [0]
    std::uint32_t recordLength;  //                                                                           [2]
    bool refuses;                //                                                                           [false]
};

namespace ml {

// The floats a rotation record's rotation is kept in between the two walks of its joint's records: its four components,
// each its value then its slopes over the record's four components.
constexpr std::size_t kRotationFloats = 20ul;

// No column: a Control slot's the chunk in flight has not met, and a gathered row's no control fills, a null input's.
constexpr std::uint32_t kNoColumn = ~std::uint32_t{0u};

}  // namespace ml

// One rotation record a quaternion rig's chunk multiplies into its joint's quad.
struct MLRotationRecord {
    std::uint32_t operation;  // (address) its TransformScatter in the unit's `operations`  [5]
    std::uint32_t group;      // (address) its group in the unit's `rotationGroups`         [0]
};

class MLLocalJacobian;
class RigInstance;

namespace ml {

// One arm of the local Jacobian: the chunk's sweep of the lane `lane` from the values the instance holds.
using JacobianKernel =
    Result (*)(const RigInstance& instance, const MLComputeUnit& unit, std::uint32_t chunk, Lane lane, MLLocalJacobian* out);

JacobianKernel jacobianKernelPrecise();
JacobianKernel jacobianKernelFast();

}  // namespace ml

// A unit's chunks as the derivative reads them, laid out once from the unit, the arm its module's features resolved
// and what one chunk's sweep of a lane works in: every operation's output rows and, of a Network and a WeightedSum,
// each row's derivative over the chunk's columns.
class MLLocalJacobian : public LocalJacobian {
public:
    MLLocalJacobian(const MLComputeUnit& unit, ml::JacobianKernel kernel_, MemoryResource* memRes);
    ~MLLocalJacobian() override;

    ml::JacobianKernel kernel;
    Vector<MLChunkColumns> chunks;  // per chunk of the unit
    Vector<Slot> columnSlots;       // every chunk's columns                                    [0 1 2 / 12 13 14 15]
    // Every chunk's rotation records, a joint's end to end in the order the chunk multiplies them into its quad.
    Vector<MLRotationRecord> records;
    // Per row of the unit's `gatherSlots`: its control's column, `ml::kNoColumn` for a null input's.
    Vector<std::uint32_t> gatherColumns;    //                                                         [0 1 0 2]
    Vector<std::uint32_t> importColumns;    // per operation: an import's first column                  [3]
    Vector<std::uint32_t> operationValues;  // per operation: (address) its output rows in `values`   [0 2 6]
    // Per operation: (address) a Network's or WeightedSum's rows in `tangents`, a row the chunk's columns long.
    Vector<std::uint32_t> operationTangents;  //                                                      [0 28]
    Vector<float> weights;                    // per operation: its mask weight at the lane           [1 0.5]
    Vector<float> values;                     // the chunk in flight's output rows, its operations end to end
    Vector<float> tangents;                   // those rows' derivatives over the columns
    Vector<std::uint32_t> reads;              // per column of the chunk: the sink's column of its slot  [4 0 1]
    Vector<float> rotations;                  // per record of the chunk in flight: its rotation  [kRotationFloats]
    Vector<float> multiplied;                 // per record: the product of its joint's records before it, x y z w
    Vector<float> layerInputs;                // the network in flight: a layer's inputs, as wide as the widest layer
    Vector<float> layerOutputs;               // its outputs
    Vector<float> inputTangents;              // per layer input: its derivative over the network's inputs
    Vector<float> outputTangents;             // per layer output
};

}  // namespace rl5
