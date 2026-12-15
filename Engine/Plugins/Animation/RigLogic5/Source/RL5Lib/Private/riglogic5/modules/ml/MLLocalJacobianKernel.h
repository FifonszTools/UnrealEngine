// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLLocalJacobian.h"
#include "riglogic5/modules/ml/operations/scatter/RotationScatter.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/FloatArray.h"
#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"
#include "riglogic5/utils/RotationProduct.h"

#include <dna3/Types.h>
#include <tdm/TDM.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rl5 {

namespace ml {

// One chunk's sweep of one lane: each operation's output rows beside their derivatives over the chunk's columns, and
// the entries of what the chunk writes. Over the one-lane form TFLane, whose arm this instantiation is: the layer
// sums are products and sums over a float and the rotation records' conversions tdm's forms over one with its slopes.
template<typename TFLane>
struct JacobianSweep {
    // A rotation record's components as the inputs its conversion's Jacobian is taken over.
    using Component = Dual<TFLane, 4ul>;

    // A network's values as the kernels' block layout holds them, in either value type.
    struct NetworkValues {
        const float* floats;
        const std::uint16_t* halves;

        NetworkValues(const MLComputeUnit& unit, const MLNetwork& net) :
            floats{(unit.kernels.valueType == FloatingPointType::Float)
                       ? reinterpret_cast<const float*>(unit.values.data() + net.values)
                       : nullptr},
            halves{reinterpret_cast<const std::uint16_t*>(unit.values.data() + net.values)} {
        }

        float at(std::size_t index) const {
            return (floats != nullptr) ? floats[index] : halfToFloat(halves[index]);
        }
    };

    // A layer's output and its slope over the biased sum, on the side the kernels' activations take: a sum below zero
    // alone is on the negative arm, zero itself on the positive. A packed layer holds only a function the switch returns
    // from, so no layer reaches the value and slope zero behind it.
    static void activate(dna3::MLActivationFunctionType function, const float* params, float sum, float* value, float* slope) {
        using Function = dna3::MLActivationFunctionType;
        switch (function) {
        case Function::Linear:
            *value = sum;
            *slope = 1.0f;
            return;
        case Function::ReLU:
            *value = (sum < 0.0f) ? 0.0f : sum;
            *slope = (sum < 0.0f) ? 0.0f : 1.0f;
            return;
        case Function::LeakyReLU:
            *value = (sum < 0.0f) ? sum * params[0] : sum;
            *slope = (sum < 0.0f) ? params[0] : 1.0f;
            return;
        case Function::Tanh:
            *value = std::tanh(sum);
            *slope = 1.0f - *value * *value;
            return;
        case Function::Sigmoid:
            *value = 1.0f / (1.0f + std::exp(-sum));
            *slope = *value * (1.0f - *value);
            return;
        case Function::Invalid:
            break;
        }
        *value = 0.0f;
        *slope = 0.0f;
    }

    // The forward's re-expression of a record's angles in the rig's sequence, run over the components.
    static tdm::rad3<Component> reexpressed(const tdm::rad3<Component>& euler,
                                            const MLTransformScatter& scatter,
                                            const EulerConvention& convention) {
        switch (convention.sequence) {
        case tdm::rot_seq::xyz:
            return ml::reexpressed<Component, tdm::rot_seq::xyz>(euler, scatter, convention.signs);
        case tdm::rot_seq::xzy:
            return ml::reexpressed<Component, tdm::rot_seq::xzy>(euler, scatter, convention.signs);
        case tdm::rot_seq::yxz:
            return ml::reexpressed<Component, tdm::rot_seq::yxz>(euler, scatter, convention.signs);
        case tdm::rot_seq::yzx:
            return ml::reexpressed<Component, tdm::rot_seq::yzx>(euler, scatter, convention.signs);
        case tdm::rot_seq::zxy:
            return ml::reexpressed<Component, tdm::rot_seq::zxy>(euler, scatter, convention.signs);
        case tdm::rot_seq::zyx:
            break;
        }
        return ml::reexpressed<Component, tdm::rot_seq::zyx>(euler, scatter, convention.signs);
    }

    static_assert(sizeof(tdm::quat<Component>) == kRotationFloats * sizeof(float),
                  "a record's rotation is kRotationFloats floats");
    static_assert(std::is_trivially_copyable<tdm::quat<Component>>::value, "a record's rotation is kept as its bytes");

    static void keep(const tdm::quat<Component>& rotation, float* floats) {
        std::memcpy(floats, &rotation, sizeof(rotation));
    }

    static tdm::quat<Component> kept(const float* floats) {
        tdm::quat<Component> rotation;
        std::memcpy(static_cast<void*>(&rotation), floats, sizeof(rotation));
        return rotation;
    }

    const MLComputeUnit& unit;
    MLLocalJacobian& work;
    const MLChunkColumns& columns;
    const float* controls;
    const float* intermediate;
    const float* masks;
    Lane lane;
    Lane stride;

    float maskWeight(const MLOperation& op) const {
        float weight = 1.0f;
        for (std::uint32_t m = 0u; m < op.numMasks; ++m) {
            weight *= masks[address(unit.maskSlots[op.masks + m], lane, stride)];
        }
        return weight;
    }

    // Row `row` of an operation's outputs: an import's where its producer stored it, any other's as swept.
    float valueOf(std::uint32_t index, std::uint32_t row) const {
        const MLOperation& op = unit.operations[index];
        if (op.kind == dna3::MLOperationType::Invalid) {
            return intermediate[address(static_cast<Slot>(op.write + row), lane, stride)];
        }
        return work.values[work.operationValues[index] + row];
    }

    // `factor` times the row's derivative over the columns, added onto `dest`: an imported row and a gathered one are
    // their own column, a gathered one zero under a zero weight, which gathers zeros, and where its input is null.
    void accumulate(std::uint32_t index, std::uint32_t row, float factor, float* dest) const {
        const MLOperation& op = unit.operations[index];
        if (op.kind == dna3::MLOperationType::Invalid) {
            dest[work.importColumns[index] + row] += factor;
        } else if (op.kind == dna3::MLOperationType::Gather) {
            const std::uint32_t column = work.gatherColumns[op.first + row];
            if ((work.weights[index] != 0.0f) && (column != kNoColumn)) {
                dest[column] += factor;
            }
        } else {
            const float* tangent = work.tangents.data() + work.operationTangents[index] + row * columns.length;
            for (std::uint32_t s = 0u; s < columns.length; ++s) {
                dest[s] += factor * tangent[s];
            }
        }
    }

    // The same as entries of the write at `write`.
    Result emit(std::uint32_t index, std::uint32_t row, float factor, std::uint32_t write) const {
        const MLOperation& op = unit.operations[index];
        if (op.kind == dna3::MLOperationType::Invalid) {
            return work.add(write, work.reads[work.importColumns[index] + row], factor);
        }
        if (op.kind == dna3::MLOperationType::Gather) {
            const std::uint32_t column = work.gatherColumns[op.first + row];
            if (column == kNoColumn) {
                return Status::Ok;
            }
            return work.add(write, work.reads[column], (work.weights[index] != 0.0f) ? factor : 0.0f);
        }
        // Read once: `add` is opaque, past which each would be loaded again an entry.
        const std::uint32_t length = columns.length;
        const std::uint32_t* reads = work.reads.data();
        const float* tangent = work.tangents.data() + work.operationTangents[index] + row * length;
        for (std::uint32_t s = 0u; s < length; ++s) {
            const Result added = work.add(write, reads[s], (factor != 0.0f) ? factor * tangent[s] : 0.0f);
            if (!added) {
                return added;
            }
        }
        return Status::Ok;
    }

    // Every row of the Gather's span, a null input's 0.0: the first record of one listing nulls sweeps the rows its
    // later records fill in the forward, and those are passed over.
    void gather(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        float* values = work.values.data() + work.operationValues[index];
        const bool zeros = (work.weights[index] == 0.0f);
        for (std::uint32_t r = 0u; r < op.width; ++r) {
            const Slot slot = unit.gatherSlots[op.first + r];
            values[r] = (zeros || (slot == kInvalidSlot)) ? 0.0f : controls[address(slot, lane, stride)];
        }
    }

    // The layers in turn over the network's inputs in `work.layerInputs`: the last layer's first `rows` outputs and
    // their derivatives over those inputs, where they are left.
    void layers(const MLNetwork& net, std::uint32_t rows, const float** outputs, const float** jacobian) const {
        const NetworkValues stored{unit, net};
        const std::uint32_t inputs = net.inputs;
        float* in = work.layerInputs.data();
        float* out = work.layerOutputs.data();
        float* inTangents = work.inputTangents.data();
        float* outTangents = work.outputTangents.data();
        const std::uint32_t end = net.layers + net.numLayers;
        for (std::uint32_t l = net.layers; l < end; ++l) {
            const MLLayer& layer = unit.layers[l];
            const float* params = unit.activationParams.data() + layer.params;
            const std::uint32_t computed = (l + 1u == end) ? std::min(rows, layer.outputs) : layer.outputs;
            const std::uint32_t fullRows = layer.paddedOutputs - (layer.paddedOutputs % kFullBlock);
            std::size_t block = layer.weights;
            for (std::uint32_t first = 0u; first < computed;) {
                const std::uint32_t height = (first < fullRows) ? kFullBlock : kHalfBlock;
                for (std::uint32_t i = 0u; (i < height) && (first + i < computed); ++i) {
                    const std::uint32_t r = first + i;
                    float sum = 0.0f;
                    for (std::uint32_t c = 0u; c < layer.inputs; ++c) {
                        sum += stored.at(block + static_cast<std::size_t>(c) * height + i) * in[c];
                    }
                    sum += stored.at(static_cast<std::size_t>(layer.biases) + r);
                    float slope = 0.0f;
                    activate(layer.activation, params, sum, out + r, &slope);
                    float* tangent = outTangents + static_cast<std::size_t>(r) * inputs;
                    if (l == net.layers) {
                        for (std::uint32_t c = 0u; c < inputs; ++c) {
                            tangent[c] = slope * stored.at(block + static_cast<std::size_t>(c) * height + i);
                        }
                        continue;
                    }
                    std::fill_n(tangent, inputs, 0.0f);
                    for (std::uint32_t c = 0u; c < layer.inputs; ++c) {
                        const float weight = stored.at(block + static_cast<std::size_t>(c) * height + i);
                        const float* inTangent = inTangents + static_cast<std::size_t>(c) * inputs;
                        for (std::uint32_t k = 0u; k < inputs; ++k) {
                            tangent[k] += weight * inTangent[k];
                        }
                    }
                    for (std::uint32_t k = 0u; k < inputs; ++k) {
                        tangent[k] *= slope;
                    }
                }
                block += static_cast<std::size_t>(layer.inputs) * height;
                first += height;
            }
            std::swap(in, out);
            std::swap(inTangents, outTangents);
        }
        *outputs = in;
        *jacobian = inTangents;
    }

    // A network's rows: its layers over the controls of its folded gather or its producers' rows end to end, scaled
    // by its mask weight; zeros under a zero weight, which the kernels skip it under.
    FORCE_INLINE void network(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        const MLNetwork& net = unit.networks[op.first];
        const std::uint32_t inputs = net.inputs;
        const std::uint32_t rows = op.width;
        const float weight = work.weights[index];
        float* values = work.values.data() + work.operationValues[index];
        float* tangents = work.tangents.data() + work.operationTangents[index];
        std::fill_n(values, rows, 0.0f);
        std::fill_n(tangents, static_cast<std::size_t>(rows) * columns.length, 0.0f);
        if ((weight == 0.0f) || (net.numLayers == 0u)) {
            return;
        }
        const std::uint32_t folded = std::min(op.numInputs, inputs);
        float* in = work.layerInputs.data();
        std::fill_n(in, inputs, 0.0f);
        for (std::uint32_t c = 0u; c < folded; ++c) {
            in[c] = controls[address(unit.gatherSlots[op.inputSlots + c], lane, stride)];
        }
        std::uint32_t at = folded;
        for (std::uint32_t d = 0u; d < op.numDependencies; ++d) {
            const std::uint32_t producer = unit.dependencySpans[op.dependencies + d];
            for (std::uint32_t r = 0u; (r < unit.operations[producer].width) && (at < inputs); ++r, ++at) {
                in[at] = valueOf(producer, r);
            }
        }
        const float* outputs = nullptr;
        const float* jacobian = nullptr;
        layers(net, rows, &outputs, &jacobian);
        const std::uint32_t computed = std::min(rows, unit.layers[net.layers + net.numLayers - 1u].outputs);
        for (std::uint32_t r = 0u; r < computed; ++r) {
            values[r] = outputs[r] * weight;
            float* tangent = tangents + static_cast<std::size_t>(r) * columns.length;
            const float* row = jacobian + static_cast<std::size_t>(r) * inputs;
            for (std::uint32_t c = 0u; c < folded; ++c) {
                tangent[work.gatherColumns[op.inputSlots + c]] += weight * row[c];
            }
            at = folded;
            for (std::uint32_t d = 0u; d < op.numDependencies; ++d) {
                const std::uint32_t producer = unit.dependencySpans[op.dependencies + d];
                for (std::uint32_t p = 0u; (p < unit.operations[producer].width) && (at < inputs); ++p, ++at) {
                    accumulate(producer, p, weight * row[at], tangent);
                }
            }
        }
    }

    // A weighted sum's rows: its terms' rows by their weights; zeros under a zero weight.
    void weightedSum(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        float* values = work.values.data() + work.operationValues[index];
        float* tangents = work.tangents.data() + work.operationTangents[index];
        std::fill_n(values, op.width, 0.0f);
        std::fill_n(tangents, static_cast<std::size_t>(op.width) * columns.length, 0.0f);
        if (work.weights[index] == 0.0f) {
            return;
        }
        for (std::uint32_t d = 0u; d < op.numDependencies; ++d) {
            const std::uint32_t producer = unit.dependencySpans[op.dependencies + d];
            const float sumWeight = unit.sumWeights[op.first + d];
            const std::uint32_t rows = std::min(op.width, unit.operations[producer].width);
            for (std::uint32_t r = 0u; r < rows; ++r) {
                values[r] += sumWeight * valueOf(producer, r);
                accumulate(producer, r, sumWeight, tangents + static_cast<std::size_t>(r) * columns.length);
            }
        }
    }

    // The rows a Network or WeightedSum stores in Intermediate for the finer units; its padded rows are constants.
    Result store(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        for (std::uint32_t r = 0u; r < std::min(op.width, op.numWrites); ++r) {
            const std::uint32_t write = work.row(AddressSpace::Intermediate, static_cast<Slot>(op.write + r));
            const Result emitted = emit(index, r, 1.0f, write);
            if (!emitted) {
                return emitted;
            }
        }
        return Status::Ok;
    }

    // A control row adds its source row; under a zero weight it adds its default, a constant.
    Result controlScatter(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        const float factor = (work.weights[index] == 0.0f) ? 0.0f : 1.0f;
        const std::uint32_t producer = unit.dependencySpans[op.dependencies];
        for (std::uint32_t r = op.first; r < op.first + op.numRows; ++r) {
            const MLControlRow& row = unit.controlRows[r];
            const Result emitted = emit(producer, row.source, factor, work.row(AddressSpace::Control, row.slot));
            if (!emitted) {
                return emitted;
            }
        }
        return Status::Ok;
    }

    // One rotation record as the rig's family, over the record's components: the forward's own conversion (a
    // quaternion record remapped and normalised, an Euler one remapped or re-expressed, either converted where the
    // rig's family is the other) run over them, so each slope is the conversion's own, of the arm it took. `rotation`
    // takes an Euler rig's three angles in radians or a quaternion rig's quad; a component the record has no row for
    // is its constant, and a quaternion record of zero length, which the forward composes nothing of, the identity.
    // False for a quaternion record of no length.
    bool converted(const MLTransformScatter& scatter,
                   const MLRotationGroup& group,
                   std::uint32_t producer,
                   Component* rotation) const {
        const EulerConvention& convention = unit.convention;
        const bool quaternionRig = (unit.rotationType == RotationType::Quaternions);
        const std::size_t components = group.quaternion ? 4ul : 3ul;
        Component parts[4] = {Component{0.0f}, Component{0.0f}, Component{0.0f}, Component{1.0f}};
        for (std::size_t c = 0ul; c < components; ++c) {
            if (group.sources[c] >= 0) {
                parts[c] = Component::input(valueOf(producer, static_cast<std::uint32_t>(group.sources[c])), c);
            }
        }
        tdm::rad3<Component> euler;
        tdm::quat<Component> q{parts[0], parts[1], parts[2], parts[3]};
        bool length = true;
        if (group.quaternion) {
            const float length2 = q.length2().value;
            length = hasLength(length2);
            if (scatter.convert) {
                q = tdm::remap_rotation(q, ml::basisMapOf(scatter));
            }
            if (length2 == 0.0f) {
                q = tdm::quat<Component>{Component{0.0f}, Component{0.0f}, Component{0.0f}, Component{1.0f}};
            }
            q = tdm::normalize(q);
            if (!quaternionRig) {
                euler = q.euler(convention.sequence, convention.signs);
            }
        } else {
            const Component toRadians{scatter.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f};
            euler = tdm::rad3<Component>{tdm::rad<Component>{toRadians * parts[0]},
                                         tdm::rad<Component>{toRadians * parts[1]},
                                         tdm::rad<Component>{toRadians * parts[2]}};
            if (scatter.convert) {
                euler =
                    scatter.remap ? tdm::remap_rotation(euler, ml::basisMapOf(scatter)) : reexpressed(euler, scatter, convention);
            }
            if (quaternionRig) {
                q = tdm::quat<Component>{euler, convention.sequence, convention.signs};
            }
        }
        if (quaternionRig) {
            rotation[0] = q.x;
            rotation[1] = q.y;
            rotation[2] = q.z;
            rotation[3] = q.w;
        } else {
            rotation[0] = euler[0].value;
            rotation[1] = euler[1].value;
            rotation[2] = euler[2].value;
        }
        return length;
    }

    // One rotation record onto its joint's three angles, an Euler rig's, in the rig's unit; a record of no length
    // adds zeros.
    Result angles(const MLTransformScatter& scatter, const MLRotationGroup& group, std::uint32_t producer, bool weighted) const {
        Component rotation[4];
        const bool adds = converted(scatter, group, producer, rotation) && weighted;
        const std::size_t components = group.quaternion ? 4ul : 3ul;
        const float toUnit = unit.convention.degrees ? static_cast<float>(180.0 / tdm::pi()) : 1.0f;
        for (std::uint32_t angle = 0u; angle < 3u; ++angle) {
            const std::uint32_t write = work.row(AddressSpace::Transform, static_cast<Slot>(group.slot + angle));
            for (std::size_t c = 0ul; c < components; ++c) {
                if (group.sources[c] < 0) {
                    continue;
                }
                const Result emitted = emit(producer,
                                            static_cast<std::uint32_t>(group.sources[c]),
                                            adds ? toUnit * rotation[angle].tangents[c] : 0.0f,
                                            write);
                if (!emitted) {
                    return emitted;
                }
            }
        }
        return Status::Ok;
    }

    // A quaternion rig's rotation records onto their joints' quads, the chunk's operations swept: the forward
    // multiplies a joint's records into its quad one after another, each on the left of those before it, so the
    // rotation the chunk states of the quad is their product. A record the forward composes nothing of, under a zero
    // mask weight or of zero length, is the identity and adds zeros. Out of line: within the sweep a head rig's
    // repeated request costs 3 percent more instructions (measured).
    RL5_NOINLINE Result quads() const {
        const std::uint32_t end = columns.records + columns.recordLength;
        for (std::uint32_t first = columns.records; first < end;) {
            const Slot slot = unit.rotationGroups[work.records[first].group].slot;
            tdm::quat<TFLane> before{};
            std::uint32_t last = first;
            for (; (last < end) && (unit.rotationGroups[work.records[last].group].slot == slot); ++last) {
                const MLRotationRecord& record = work.records[last];
                const MLOperation& op = unit.operations[record.operation];
                Component rotation[4];
                bool adds = converted(unit.transformScatters[op.first],
                                      unit.rotationGroups[record.group],
                                      unit.dependencySpans[op.dependencies],
                                      rotation);
                float value[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                if (work.weights[record.operation] != 0.0f) {
                    bool number = true;
                    for (std::size_t k = 0ul; k < 4ul; ++k) {
                        value[k] = rotation[k].value;
                        number = number && std::isfinite(value[k]);
                    }
                    if (!number) {
                        std::fill_n(value, 4, 0.0f);
                    }
                    adds = adds && number;
                } else {
                    adds = false;
                }
                const std::size_t at = last - columns.records;
                const tdm::quat<Component> factor =
                    adds ? tdm::quat<Component>{rotation[0], rotation[1], rotation[2], rotation[3]} : held<TFLane, 4ul>(value);
                keep(factor, work.rotations.data() + kRotationFloats * at);
                multiplyIn(factor, &before, work.multiplied.data() + 4ul * at);
            }
            const float product[4] = {before.x.value(), before.y.value(), before.z.value(), before.w.value()};
            const Result stated = work.multiply(work.row(AddressSpace::Transform, slot), product);
            if (!stated) {
                return stated;
            }
            tdm::quat<TFLane> after{};
            for (std::uint32_t r = last; r-- > first;) {
                const MLRotationRecord& record = work.records[r];
                const MLRotationGroup& group = unit.rotationGroups[record.group];
                const std::uint32_t producer = unit.dependencySpans[unit.operations[record.operation].dependencies];
                const std::size_t at = r - columns.records;
                const tdm::quat<Component> joint =
                    productOver(kept(work.rotations.data() + kRotationFloats * at), work.multiplied.data() + 4ul * at, &after);
                const Component* rows[4] = {&joint.x, &joint.y, &joint.z, &joint.w};
                const std::size_t components = group.quaternion ? 4ul : 3ul;
                for (std::uint32_t k = 0u; k < 4u; ++k) {
                    const std::uint32_t write = work.row(AddressSpace::Transform, static_cast<Slot>(slot + k));
                    for (std::size_t c = 0ul; c < components; ++c) {
                        if (group.sources[c] < 0) {
                            continue;
                        }
                        const Result emitted =
                            emit(producer, static_cast<std::uint32_t>(group.sources[c]), rows[k]->tangents[c], write);
                        if (!emitted) {
                            return emitted;
                        }
                    }
                }
            }
            first = last;
        }
        return Status::Ok;
    }

    // An additive row adds its source row by its factor; under a zero weight the scatter adds zeros. An Euler rig's
    // rotation records add here too; a quaternion rig's are `quads`'.
    Result transformScatter(std::uint32_t index) const {
        const MLOperation& op = unit.operations[index];
        const bool weighted = (work.weights[index] != 0.0f);
        const std::uint32_t producer = unit.dependencySpans[op.dependencies];
        const MLTransformScatter& scatter = unit.transformScatters[op.first];
        for (std::uint32_t r = scatter.additive; r < scatter.additive + scatter.numAdditives; ++r) {
            const MLAdditiveRow& row = unit.additiveRows[r];
            const Result emitted =
                emit(producer, row.source, weighted ? row.factor : 0.0f, work.row(AddressSpace::Transform, row.slot));
            if (!emitted) {
                return emitted;
            }
        }
        if (unit.rotationType == RotationType::Quaternions) {
            return Status::Ok;
        }
        for (std::uint32_t g = scatter.rotations; g < scatter.rotations + scatter.numRotations; ++g) {
            const Result emitted = angles(scatter, unit.rotationGroups[g], producer, weighted);
            if (!emitted) {
                return emitted;
            }
        }
        return Status::Ok;
    }

    Result run(const MLChunk& chunk) const {
        for (std::uint32_t s = 0u; s < columns.length; ++s) {
            work.reads[s] = work.column((s < columns.controls) ? AddressSpace::Control : AddressSpace::Intermediate,
                                        work.columnSlots[columns.first + s]);
        }
        for (std::uint32_t index = chunk.first; index < chunk.first + chunk.numOperations; ++index) {
            const MLOperation& op = unit.operations[index];
            work.weights[index] = maskWeight(op);
            Result done = Status::Ok;
            switch (op.kind) {
            case dna3::MLOperationType::Gather:
                gather(index);
                index += laterRecords(&op);
                break;
            case dna3::MLOperationType::Network:
                network(index);
                done = store(index);
                break;
            case dna3::MLOperationType::WeightedSum:
                if (!clearsUnfedRows(unit, index)) {
                    weightedSum(index);
                    done = store(index);
                }
                break;
            case dna3::MLOperationType::ControlScatter:
                done = controlScatter(index);
                break;
            case dna3::MLOperationType::TransformScatter:
                done = transformScatter(index);
                break;
            case dna3::MLOperationType::Invalid:
                break;
            }
            if (!done) {
                return done;
            }
        }
        return quads();
    }
};

template<typename TFLane>
Result
differentiate(const RigInstance& instance, const MLComputeUnit& unit, std::uint32_t chunk, Lane lane, MLLocalJacobian* out) {
    const JacobianSweep<TFLane> sweep{unit,
                                      *out,
                                      out->chunks[chunk],
                                      instance.values(AddressSpace::Control).data(),
                                      instance.values(AddressSpace::Intermediate).data(),
                                      instance.values(AddressSpace::Mask).data(),
                                      lane,
                                      instance.laneStride()};
    return sweep.run(unit.chunks[chunk]);
}

template<typename ISA>
JacobianKernel jacobianKernelOf() {
    return &differentiate<trimd::LaneOf<typename ISA::TF128>>;
}

}  // namespace ml

}  // namespace rl5
