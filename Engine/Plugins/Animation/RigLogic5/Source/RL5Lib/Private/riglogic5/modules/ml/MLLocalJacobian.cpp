// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/ml/MLLocalJacobian.h"

#include "riglogic5/modules/ml/MLComputeModule.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/Utils.h"

#include <dna3/Types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

// A clearing record computes nothing the Jacobian reads: the derivative fills a Network's unfed inputs with zeros itself.
bool computes(const MLComputeUnit& unit, std::uint32_t index) {
    const MLOperation& op = unit.operations[index];
    return ((op.kind == dna3::MLOperationType::Network) || (op.kind == dna3::MLOperationType::WeightedSum)) &&
           !clearsUnfedRows(unit, index);
}

}  // namespace

MLLocalJacobian::MLLocalJacobian(const MLComputeUnit& unit, ml::JacobianKernel kernel_, MemoryResource* memRes) :
    LocalJacobian{memRes},
    kernel{kernel_},
    chunks{memRes},
    columnSlots{memRes},
    records{memRes},
    gatherColumns{unit.gatherSlots.size(), 0u, memRes},
    importColumns{unit.operations.size(), 0u, memRes},
    operationValues{unit.operations.size(), 0u, memRes},
    operationTangents{unit.operations.size(), 0u, memRes},
    weights{unit.operations.size(), 1.0f, memRes},
    values{memRes},
    tangents{memRes},
    reads{memRes},
    rotations{memRes},
    multiplied{memRes},
    layerInputs{memRes},
    layerOutputs{memRes},
    inputTangents{memRes},
    outputTangents{memRes} {
    std::size_t controlSpan = 0ul;
    for (const Slot slot : unit.gatherSlots) {
        if (slot != kInvalidSlot) {
            controlSpan = std::max<std::size_t>(controlSpan, static_cast<std::size_t>(slot) + 1ul);
        }
    }
    for (const MLControlRow& entry : unit.controlRows) {
        controlSpan = std::max<std::size_t>(controlSpan, static_cast<std::size_t>(entry.slot) + 1ul);
    }
    Vector<std::uint32_t> columnOf{memRes};  // per Control slot: its column in the chunk in flight
    Vector<std::uint8_t> written{memRes};    // per Control slot: a control scatter of the chunk writes it
    Vector<std::uint8_t> imported{memRes};   // per operation: the chunk has it among its columns
    std::size_t valueLength = 0ul;
    std::size_t tangentLength = 0ul;
    std::size_t columnLength = 0ul;
    std::size_t recordLength = 0ul;
    chunks.reserve(unit.chunks.size());
    for (const MLChunk& chunk : unit.chunks) {
        MLChunkColumns columns{static_cast<std::uint32_t>(columnSlots.size()),
                               0u,
                               0u,
                               static_cast<std::uint32_t>(records.size()),
                               0u,
                               false};
        columnOf.assign(controlSpan, ml::kNoColumn);
        written.assign(controlSpan, std::uint8_t{0u});
        imported.assign(unit.operations.size(), std::uint8_t{0u});
        const auto gathered = [this, &unit, &columnOf, &columns](std::uint32_t first, std::uint32_t length) {
            for (std::uint32_t g = first; g < first + length; ++g) {
                const Slot slot = unit.gatherSlots[g];
                if (slot == kInvalidSlot) {
                    gatherColumns[g] = ml::kNoColumn;
                    continue;
                }
                if (columnOf[slot] == ml::kNoColumn) {
                    columnOf[slot] = columns.length++;
                    columnSlots.push_back(slot);
                }
                gatherColumns[g] = columnOf[slot];
            }
        };
        for (std::uint32_t index = chunk.first; index < chunk.first + chunk.numOperations; ++index) {
            const MLOperation& op = unit.operations[index];
            if (op.kind == dna3::MLOperationType::Gather) {
                gathered(op.first, op.width);
            } else if (op.kind == dna3::MLOperationType::Network) {
                gathered(op.inputSlots, op.numInputs);
            } else if (op.kind == dna3::MLOperationType::ControlScatter) {
                for (std::uint32_t r = op.first; r < op.first + op.numRows; ++r) {
                    written[unit.controlRows[r].slot] = 1u;
                }
            } else if ((op.kind == dna3::MLOperationType::TransformScatter) && (unit.rotationType == RotationType::Quaternions)) {
                const MLTransformScatter& scatter = unit.transformScatters[op.first];
                for (std::uint32_t g = scatter.rotations; g < scatter.rotations + scatter.numRotations; ++g) {
                    records.push_back(MLRotationRecord{index, g});
                }
            }
        }
        columns.recordLength = static_cast<std::uint32_t>(records.size()) - columns.records;
        // The forward writes a joint's held group ahead of the next one of that joint, and a scatter holds one group
        // of a joint: a joint's records in the chunk's order.
        std::sort(records.begin() + static_cast<std::ptrdiff_t>(columns.records),
                  records.end(),
                  [&unit](const MLRotationRecord& a, const MLRotationRecord& b) {
                      const Slot slotA = unit.rotationGroups[a.group].slot;
                      const Slot slotB = unit.rotationGroups[b.group].slot;
                      return (slotA != slotB) ? (slotA < slotB) : (a.operation < b.operation);
                  });
        columns.controls = columns.length;
        for (std::uint32_t s = 0u; s < columns.controls; ++s) {
            columns.refuses = columns.refuses || (written[columnSlots[columns.first + s]] != 0u);
        }
        std::size_t rows = 0ul;
        std::size_t computedRows = 0ul;
        for (std::uint32_t index = chunk.first; index < chunk.first + chunk.numOperations;
             index += 1u + laterRecords(&unit.operations[index])) {
            const MLOperation& op = unit.operations[index];
            for (std::uint32_t d = 0u; d < op.numDependencies; ++d) {
                const std::uint32_t producer = unit.dependencySpans[op.dependencies + d];
                const MLOperation& importedOperation = unit.operations[producer];
                if ((importedOperation.kind != dna3::MLOperationType::Invalid) || (imported[producer] != 0u)) {
                    continue;
                }
                imported[producer] = 1u;
                importColumns[producer] = columns.length;
                for (std::uint32_t r = 0u; r < importedOperation.width; ++r) {
                    columnSlots.push_back(static_cast<Slot>(importedOperation.write + r));
                }
                columns.length += importedOperation.width;
            }
            const bool computed = computes(unit, index);
            if ((op.kind == dna3::MLOperationType::Gather) || computed) {
                operationValues[index] = static_cast<std::uint32_t>(rows);
                rows += op.width;
            }
            if (computed) {
                operationTangents[index] = static_cast<std::uint32_t>(computedRows);
                computedRows += op.width;
            }
        }
        // A row's derivative is as long as the columns, known once every import is counted. The rows are addressed by
        // uint32 offsets, `operationTangents` and a sweep's `row * columns.length`, so their floats are held to what
        // such an offset addresses.
        const std::size_t chunkTangentLength = lengthOf<float, std::uint32_t>(computedRows, columns.length);
        for (std::uint32_t index = chunk.first; index < chunk.first + chunk.numOperations; ++index) {
            if (computes(unit, index)) {
                operationTangents[index] *= columns.length;
            }
        }
        valueLength = std::max(valueLength, rows);
        tangentLength = std::max(tangentLength, chunkTangentLength);
        columnLength = std::max(columnLength, static_cast<std::size_t>(columns.length));
        recordLength = std::max(recordLength, static_cast<std::size_t>(columns.recordLength));
        chunks.push_back(columns);
    }
    values.assign(valueLength, 0.0f);
    tangents.assign(tangentLength, 0.0f);
    reads.assign(columnLength, 0u);
    rotations.assign(lengthOf<float>(recordLength, ml::kRotationFloats), 0.0f);
    multiplied.assign(lengthOf<float>(recordLength, 4ul), 0.0f);
    std::size_t layerWidth = 0ul;
    std::size_t networkInputs = 0ul;
    for (const MLNetwork& net : unit.networks) {
        networkInputs = std::max(networkInputs, static_cast<std::size_t>(net.inputs));
    }
    for (const MLLayer& layer : unit.layers) {
        layerWidth = std::max(layerWidth, static_cast<std::size_t>(std::max(layer.inputs, layer.outputs)));
    }
    layerWidth = std::max(layerWidth, networkInputs);
    layerInputs.assign(layerWidth, 0.0f);
    layerOutputs.assign(layerWidth, 0.0f);
    const std::size_t layerTangentLength = lengthOf<float>(layerWidth, networkInputs);
    inputTangents.assign(layerTangentLength, 0.0f);
    outputTangents.assign(layerTangentLength, 0.0f);
}

MLLocalJacobian::~MLLocalJacobian() = default;

LocalJacobian* MLComputeModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<MLLocalJacobian> alloc{memRes};
    return alloc.newObject(*static_cast<const MLComputeUnit*>(unit),
                           armOf(features, ml::jacobianKernelPrecise(), ml::jacobianKernelFast()),
                           alloc.getMemoryResource());
}

void MLComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<MLLocalJacobian>{memRes}.deleteObject(static_cast<MLLocalJacobian*>(jacobian));
}

// What the chunk writes at the lane - ML controls, joint attributes and the Intermediate rows a finer unit reads - over
// the controls its gathers read and the Intermediate rows it imports: its operations run once more over the lane from
// the values the instance holds, in the scalar order of this sweep and not a kernel's, each carrying its rows'
// derivatives. A branch is judged on the sweep's own values, an activation's side on its sum and a quaternion record's
// length on its rows: a value within rounding of the branch may fall on the other side than the kernel's did. A
// mask weight scales a network and is no variable; under a zero weight an operation's outputs are constants. The read
// and write lists are the step's, each slot placed by the sink.
Result MLComputeModule::differentiate(const RigInstance& instance,
                                      const ComputeUnit* unit,
                                      const ComputeState* /*unused*/,
                                      std::uint32_t chunk,
                                      Lane lane,
                                      LocalJacobian* out) const {
    const auto& compiled = *static_cast<const MLComputeUnit*>(unit);
    auto* work = static_cast<MLLocalJacobian*>(out);
    if (work->chunks[chunk].refuses) {
        return Status::NotDifferentiable;
    }
    return work->kernel(instance, compiled, chunk, lane, work);
}

}  // namespace rl5
