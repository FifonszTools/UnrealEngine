// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/operations/network/Activation.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/StoredWeights.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace ml {

/*
 * Register tile of 4 output rows x 2 lane vectors over the lane buffer: the row's weight is the
 * broadcast, the lanes fill the vector, so every weight load serves 2 * TFVec::size() lanes. The
 * columns are summed in column order into one accumulator per row, the bias last; the one-lane
 * kernel sums them in residue classes of its column unrolling and folds the classes, so a lane's
 * value differs from that kernel's at the rounding of the summation order, the "ML lane tile
 * summation order" parity class (reproducing the class walk cost 22 percent on an ML rig and 7
 * percent on an ML face rig at 8-64 lanes, riglogic5-init-baseline).
 */
template<class TWeights, typename TFVec, bool TwoVectors>
static FORCE_INLINE void accumulate4x2(const typename TWeights::value_type* block,
                                       std::size_t blockRows,
                                       std::uint32_t rowOffset,
                                       std::uint32_t numCols,
                                       const float* inputs,
                                       std::size_t laneStride,
                                       TFVec& a0,
                                       TFVec& a1,
                                       TFVec& a2,
                                       TFVec& a3,
                                       TFVec& b0,
                                       TFVec& b1,
                                       TFVec& b2,
                                       TFVec& b3) {
    const typename TWeights::value_type* column = block + rowOffset;
    const float* const inputsEnd = inputs + static_cast<std::size_t>(numCols) * laneStride;
    for (const float* in = inputs; in < inputsEnd; in += laneStride, column += blockRows) {
        const typename TWeights::Rows weights{column};
        const TFVec inA = TFVec::fromAlignedSource(in);
        const TFVec w0{weights[0]};
        const TFVec w1{weights[1]};
        const TFVec w2{weights[2]};
        const TFVec w3{weights[3]};
        a0 += w0 * inA;
        a1 += w1 * inA;
        a2 += w2 * inA;
        a3 += w3 * inA;
        if (TwoVectors) {
            const TFVec inB = TFVec::fromAlignedSource(in + TFVec::size());
            b0 += w0 * inB;
            b1 += w1 * inB;
            b2 += w2 * inB;
            b3 += w3 * inB;
        }
    }
}

// The vectors of the tile at `v` of the list: a pair where the next vector is adjacent.
template<typename TFVec>
static FORCE_INLINE std::size_t tileVectors(ConstArrayView<Lane> vectorOffsets, std::size_t v) {
    return (((v + 1ul) < vectorOffsets.size()) &&
            (vectorOffsets[v + 1ul] == (vectorOffsets[v] + static_cast<Lane>(TFVec::size()))))
               ? 2ul
               : 1ul;
}

// One output row's vector by the vector's store form; `mask` is the vector's lanes of the mask row.
template<typename TFVec>
static FORCE_INLINE void storeRow(float* dest, const TFVec& value, StoreForm form, const float* mask) {
    if (form == StoreForm::Masked) {
        value.alignedStore(dest,
                           trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(TFVec::fromAlignedSource(mask)));
        return;
    }
    if (form == StoreForm::Blended) {
        select(TFVec::fromAlignedSource(mask), value, TFVec::fromAlignedSource(dest)).alignedStore(dest);
        return;
    }
    value.alignedStore(dest);
}

template<typename TFVec, bool TwoVectors, dna3::MLActivationFunctionType F>
static FORCE_INLINE void finishRow(float rowBias, const float* params, TFVec& a, TFVec& b) {
    const TFVec bias{rowBias};
    a += bias;
    a = Activation<F>::apply(params, a);
    if (TwoVectors) {
        b += bias;
        b = Activation<F>::apply(params, b);
    }
}

template<typename TFVec, bool TwoVectors>
static FORCE_INLINE void storeRows(float* dest,
                                   std::size_t laneStride,
                                   StoreForm formA,
                                   StoreForm formB,
                                   const float* mask,
                                   const TFVec& a0,
                                   const TFVec& a1,
                                   const TFVec& a2,
                                   const TFVec& a3,
                                   const TFVec& b0,
                                   const TFVec& b1,
                                   const TFVec& b2,
                                   const TFVec& b3) {
    if ((formA == StoreForm::Whole) && (formB == StoreForm::Whole)) {
        a0.alignedStore(dest);
        a1.alignedStore(dest + laneStride);
        a2.alignedStore(dest + 2ul * laneStride);
        a3.alignedStore(dest + 3ul * laneStride);
        if (TwoVectors) {
            b0.alignedStore(dest + TFVec::size());
            b1.alignedStore(dest + laneStride + TFVec::size());
            b2.alignedStore(dest + 2ul * laneStride + TFVec::size());
            b3.alignedStore(dest + 3ul * laneStride + TFVec::size());
        }
        return;
    }
    storeRow<TFVec>(dest, a0, formA, mask);
    storeRow<TFVec>(dest + laneStride, a1, formA, mask);
    storeRow<TFVec>(dest + 2ul * laneStride, a2, formA, mask);
    storeRow<TFVec>(dest + 3ul * laneStride, a3, formA, mask);
    if (TwoVectors) {
        storeRow<TFVec>(dest + TFVec::size(), b0, formB, mask + TFVec::size());
        storeRow<TFVec>(dest + laneStride + TFVec::size(), b1, formB, mask + TFVec::size());
        storeRow<TFVec>(dest + 2ul * laneStride + TFVec::size(), b2, formB, mask + TFVec::size());
        storeRow<TFVec>(dest + 3ul * laneStride + TFVec::size(), b3, formB, mask + TFVec::size());
    }
}

// The tile: four rows of a layer over two lane vectors a and b at once (one vector where the tile has no
// pair), each weight a broadcast, each input a lane vector of the lanes' columns. Rows r0..r3, inputs
// x0, x1 (x_c[a] the vector of input c over the lanes of a):
//
//   sum_r[a] = W[r][0] * x0[a] + W[r][1] * x1[a]      sum_r[b] = W[r][0] * x0[b] + W[r][1] * x1[b]
//   out_r[a] = act(sum_r[a] + b_r)                    out_r[b] = act(sum_r[b] + b_r)
//
// Rows [row, row + 4) of the layer, the padding rows included: the output half holds every padded row. The sums are
// finished ahead of the one test of the store forms: a test above the arithmetic would make two copies of it, which a
// contracting floating point model fuses each by its own code (one ulp apart under cl 19.44, /arch:AVX2, Fast).
template<class TWeights, typename TFVec, bool TwoVectors, dna3::MLActivationFunctionType F>
static FORCE_INLINE void processQuad(const typename TWeights::value_type* block,
                                     std::size_t blockRows,
                                     std::uint32_t rowOffset,
                                     std::uint32_t numCols,
                                     const typename TWeights::value_type* biases,
                                     std::uint32_t row,
                                     const float* params,
                                     const float* inputs,
                                     float* outputs,
                                     std::size_t laneStride,
                                     StoreForm formA,
                                     StoreForm formB,
                                     const float* mask) {
    TFVec a0{}, a1{}, a2{}, a3{}, b0{}, b1{}, b2{}, b3{};
    accumulate4x2<TWeights,
                  TFVec,
                  TwoVectors>(block, blockRows, rowOffset, numCols, inputs, laneStride, a0, a1, a2, a3, b0, b1, b2, b3);
    const typename TWeights::Rows bias{biases + row};
    finishRow<TFVec, TwoVectors, F>(bias[0], params, a0, b0);
    finishRow<TFVec, TwoVectors, F>(bias[1], params, a1, b1);
    finishRow<TFVec, TwoVectors, F>(bias[2], params, a2, b2);
    finishRow<TFVec, TwoVectors, F>(bias[3], params, a3, b3);
    storeRows<TFVec, TwoVectors>(outputs + static_cast<std::size_t>(row) * laneStride,
                                 laneStride,
                                 formA,
                                 formB,
                                 mask,
                                 a0,
                                 a1,
                                 a2,
                                 a3,
                                 b0,
                                 b1,
                                 b2,
                                 b3);
}

// Quads outer, lane vectors inner, so a quad's weights stay in L1 across the vectors; two adjacent vectors
// run as one tile, a lone one as its first half. The quads serve `rows` rows, the last quad whole. The
// last layer's rows land in `outputs` by each vector's store form (`forms`); with `forms` null, as for the layers before
// it and the layers of a step whose vectors all store whole, every row is filled whole; both are one body. Out of line, one body
// per activation: the five inlined into one processLayer took cl 19.44 (/Ox) 604 seconds of code generation for that one
// function, an AVX-512 kernel source 2,116 CPU seconds, the source 36 with them out of line.
template<class TWeights, typename TFVec, dna3::MLActivationFunctionType F>
static RL5_NOINLINE void processLayerLanes(const MLLayer& layer,
                                           const typename TWeights::value_type* weights,
                                           const typename TWeights::value_type* biases,
                                           const float* params,
                                           const float* inputs,
                                           float* outputs,
                                           std::uint32_t rows,
                                           std::size_t laneStride,
                                           ConstArrayView<Lane> vectorOffsets,
                                           const float* mask,
                                           const StoreForm* forms) {
    constexpr std::uint32_t blockHeight = 8u;
    constexpr std::uint32_t halfHeight = blockHeight / 2u;
    const std::uint32_t numCols = layer.inputs;
    const std::uint32_t fullEnd = layer.paddedOutputs - (layer.paddedOutputs % blockHeight);
    for (std::uint32_t row = 0u; row < rows; row += 4u) {
        const std::uint32_t blockRows = (row < fullEnd) ? blockHeight : halfHeight;
        const std::uint32_t blockStart = row - (row % blockRows);
        const typename TWeights::value_type* block = weights + static_cast<std::size_t>(blockStart) * numCols;
        const std::uint32_t rowOffset = row - blockStart;
        for (std::size_t v = 0ul; v < vectorOffsets.size();) {
            const Lane laneOffset = vectorOffsets[v];
            const StoreForm formA = (forms != nullptr) ? forms[laneOffset] : StoreForm::Whole;
            if (tileVectors<TFVec>(vectorOffsets, v) == 2ul) {
                const StoreForm formB =
                    (forms != nullptr) ? forms[laneOffset + static_cast<Lane>(TFVec::size())] : StoreForm::Whole;
                processQuad<TWeights, TFVec, true, F>(block,
                                                      blockRows,
                                                      rowOffset,
                                                      numCols,
                                                      biases,
                                                      row,
                                                      params,
                                                      inputs + laneOffset,
                                                      outputs + laneOffset,
                                                      laneStride,
                                                      formA,
                                                      formB,
                                                      mask + laneOffset);
                v += 2ul;
            } else {
                processQuad<TWeights, TFVec, false, F>(block,
                                                       blockRows,
                                                       rowOffset,
                                                       numCols,
                                                       biases,
                                                       row,
                                                       params,
                                                       inputs + laneOffset,
                                                       outputs + laneOffset,
                                                       laneStride,
                                                       formA,
                                                       formA,
                                                       mask + laneOffset);
                v += 1ul;
            }
        }
    }
}

// A layer by its activation.
template<class TWeights, typename TFVec>
static RL5_NOINLINE void processLayer(const MLLayer& layer,
                                      const typename TWeights::value_type* weights,
                                      const typename TWeights::value_type* biases,
                                      const float* params,
                                      const float* inputs,
                                      float* outputs,
                                      std::uint32_t rows,
                                      std::size_t laneStride,
                                      ConstArrayView<Lane> vectorOffsets,
                                      const float* mask,
                                      const StoreForm* forms) {
    using Function = dna3::MLActivationFunctionType;
    switch (layer.activation) {
    case Function::Linear:
        processLayerLanes<TWeights, TFVec, Function::Linear>(layer,
                                                             weights,
                                                             biases,
                                                             params,
                                                             inputs,
                                                             outputs,
                                                             rows,
                                                             laneStride,
                                                             vectorOffsets,
                                                             mask,
                                                             forms);
        break;
    case Function::ReLU:
        processLayerLanes<TWeights, TFVec, Function::ReLU>(layer,
                                                           weights,
                                                           biases,
                                                           params,
                                                           inputs,
                                                           outputs,
                                                           rows,
                                                           laneStride,
                                                           vectorOffsets,
                                                           mask,
                                                           forms);
        break;
    case Function::LeakyReLU:
        processLayerLanes<TWeights, TFVec, Function::LeakyReLU>(layer,
                                                                weights,
                                                                biases,
                                                                params,
                                                                inputs,
                                                                outputs,
                                                                rows,
                                                                laneStride,
                                                                vectorOffsets,
                                                                mask,
                                                                forms);
        break;
    case Function::Tanh:
        processLayerLanes<TWeights, TFVec, Function::Tanh>(layer,
                                                           weights,
                                                           biases,
                                                           params,
                                                           inputs,
                                                           outputs,
                                                           rows,
                                                           laneStride,
                                                           vectorOffsets,
                                                           mask,
                                                           forms);
        break;
    case Function::Sigmoid:
        processLayerLanes<TWeights, TFVec, Function::Sigmoid>(layer,
                                                              weights,
                                                              biases,
                                                              params,
                                                              inputs,
                                                              outputs,
                                                              rows,
                                                              laneStride,
                                                              vectorOffsets,
                                                              mask,
                                                              forms);
        break;
    case Function::Invalid:
        break;
    }
}

// Out of line, one body per vector type: the two widths of one kernel inlined into one function cost
// the Joints module's 16-lane tile 40 percent (MSVC, measured on a face rig at 16 lanes). The last layer of a step with a
// vector out of the whole form (`whole` false) is handed the forms, every vector in one pass over the layer's weights
// with its pair kept; every other layer stores whole.
template<class TWeights, typename TFVec>
static RL5_NOINLINE void processNetworkLanes(const MLNetwork& net,
                                             const MLCompiledTables& tables,
                                             const float* inputs,
                                             float* buffer,
                                             float* outputs,
                                             std::uint32_t rows,
                                             std::size_t laneStride,
                                             ConstArrayView<Lane> vectorOffsets,
                                             const float* mask,
                                             const StoreForm* forms,
                                             bool whole) {
    float* buf1 = buffer + static_cast<std::size_t>(net.inputOffset) * laneStride;
    float* buf2 = buffer + static_cast<std::size_t>(net.half - net.inputOffset) * laneStride;
    const auto* values = reinterpret_cast<const typename TWeights::value_type*>(tables.values.data() + net.values);
    const MLLayer* layers = tables.layers.data();
    const float* params = tables.activationParams.data();
    const std::uint32_t end = net.layers + net.numLayers;
    for (std::uint32_t l = net.layers; l < end; ++l) {
        const MLLayer& layer = layers[l];
        const typename TWeights::value_type* weights = values + layer.weights;
        const typename TWeights::value_type* biases = values + layer.biases;
        const float* layerParams = params + layer.params;
        const bool last = (l + 1u == end);
        float* out = last ? outputs : buf2;
        const std::uint32_t numRows = last ? rows : layer.outputs;
        processLayer<TWeights, TFVec>(layer,
                                      weights,
                                      biases,
                                      layerParams,
                                      inputs,
                                      out,
                                      numRows,
                                      laneStride,
                                      vectorOffsets,
                                      mask,
                                      (last && !whole) ? forms : nullptr);
        inputs = out;
        float* swap = buf1;
        buf1 = buf2;
        buf2 = swap;
    }
}

// The forward pass over the tiled vectors (`lanes`): `buffer` the network's span in a lane buffer of
// `laneStride` floats per row, `inputs` the first layer's input rows, laid out alike; the output rows land
// at `outputs` (row 0 of the span itself, or the network's Intermediate rows), the first `rows` of
// them and the rest of their last quad, each vector's by its store form.
template<class TWeights, typename TFVec, typename TNarrow>
void evaluateNetworkLanes(const MLNetwork& net,
                          const MLCompiledTables& tables,
                          const float* inputs,
                          float* buffer,
                          float* outputs,
                          std::uint32_t rows,
                          Lane laneStride,
                          const TiledLanes& lanes) {
    processNetworkLanes<TWeights, TFVec>(net,
                                         tables,
                                         inputs,
                                         buffer,
                                         outputs,
                                         rows,
                                         laneStride,
                                         lanes.vectorOffsets,
                                         lanes.mask,
                                         lanes.forms,
                                         lanes.whole);
    if (lanes.narrowOffset != kNoLane) {
        processNetworkLanes<TWeights, TNarrow>(net,
                                               tables,
                                               inputs,
                                               buffer,
                                               outputs,
                                               rows,
                                               laneStride,
                                               ConstArrayView<Lane>{&lanes.narrowOffset, 1ul},
                                               lanes.mask,
                                               lanes.forms,
                                               lanes.whole || (lanes.forms[lanes.narrowOffset] == StoreForm::Whole));
    }
}

}  // namespace ml

}  // namespace rl5
