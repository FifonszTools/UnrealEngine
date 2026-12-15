// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/PaddedBlockView.h"

#include <dna3/LODSets.h>
#include <dna3/Types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

// The gate on a Source before anything is packed, sized or declared from it, over the facts the
// fragment's validation does not establish: the residency of a record at the LOD and the unit's
// own allocation ceiling; and over the lengths the bake and the kernels index a record's columns by:
// a layer's weights and biases cover its matrix and no layer reads more rows than the one before it
// writes, a WeightedSum has a weight per dependency, a scatter a row of every column per output, and a
// joint is written at one of a joint's attributes.
struct MLValidator {
    // Ceiling on the floats of one unit's operation spans, held once per LOD the set its chunk states holds, and of
    // its packed weights; both are DNA-supplied sizes a small file can inflate. The spans are judged
    // as the Source lists them, an upper bound of what the bake lays out but for its rounding of each
    // to a cache line: it gives none to an import, a folded Gather or an operation nothing reads,
    // and reuses a span after its last consumer within its item.
    static constexpr std::uint64_t kMaxWorkBufferFloats = std::uint64_t{1} << 26;

    // `set` the one the unit's chunk states.
    static bool validate(const MLSource& source, const dna3::LODSet& set) {
        const std::uint64_t numLODs = numLODsOf(set);
        std::uint64_t spans = 0u;
        std::uint64_t packed = 0u;
        for (std::size_t i = 0ul; i < source.operations.size(); ++i) {
            const MLSource::Operation& op = source.operations[i];
            // No row of the chunks the LOD reads names the operation (dna3algo's
            // MLOperationConfigurationMissing, or a row stored at a finer unit than its operation).
            if (source.targets[i] == kUnresolved) {
                return false;
            }
            if (op.type == dna3::MLOperationType::Network) {
                const auto layers = source.layersOf(source.targets[i]);
                if (layers.size() == 0ul) {
                    return false;
                }
                // Its span is its two half buffers; the padded rows of its layers are packed once.
                std::uint64_t halfSize = layers[0].inputs;
                std::uint32_t rowsBefore = layers[0].inputs;
                for (const auto& layer : layers) {
                    if ((layer.weights.size() < std::uint64_t{layer.outputs} * layer.inputs) ||
                        ((layer.biases.size() != 0ul) && (layer.biases.size() < layer.outputs)) || (layer.inputs > rowsBefore)) {
                        return false;
                    }
                    rowsBefore = layer.outputs;
                    const std::uint64_t paddedRows = roundUp<std::uint64_t>(layer.outputs, 4u);
                    halfSize = std::max(halfSize, paddedRows);
                    packed += paddedRows * layer.inputs + paddedRows;
                }
                spans += 2u * halfSize;
            } else {
                if (op.type == dna3::MLOperationType::WeightedSum) {
                    if (source.weightedSums[source.targets[i]].weights.size() < op.dependencies.size()) {
                        return false;
                    }
                } else if (op.type == dna3::MLOperationType::ControlScatter) {
                    const MLSource::ControlScatter& record = source.controlScatters[source.targets[i]];
                    if ((record.defaults.size() < record.outputs.size()) || (record.sources.size() < record.outputs.size())) {
                        return false;
                    }
                } else if (op.type == dna3::MLOperationType::TransformScatter) {
                    const MLSource::TransformScatter& record = source.transformScatters[source.targets[i]];
                    if ((record.attributes.size() < record.joints.size()) || (record.sources.size() < record.joints.size())) {
                        return false;
                    }
                    for (const JointAttribute attribute : record.attributes) {
                        if ((attribute == JointAttribute::Invalid) || (attribute > JointAttribute::ScaleZ)) {
                            return false;
                        }
                    }
                }
                spans += source.widthOf(i);
            }
            // numLODs * spans + packed past the ceiling, checked by the quotient: no product wraps.
            if ((packed > kMaxWorkBufferFloats) || (spans > (kMaxWorkBufferFloats - packed) / numLODs)) {
                return false;
            }
        }
        return true;
    }
};

}  // namespace rl5
