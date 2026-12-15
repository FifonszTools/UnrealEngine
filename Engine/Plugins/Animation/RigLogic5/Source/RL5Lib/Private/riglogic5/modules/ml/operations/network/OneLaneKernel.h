// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/operations/network/Activation.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/Optimizer.h"
#include "riglogic5/types/PaddedBlockView.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rl5 {

namespace ml {

// One matrix, row-major, into the block layout, `dest` in the kernels' value type.
template<typename T, typename TF128>
void layOut(ConstArrayView<float> rowMajor, Extent dimensions, void* dest) {
    using Writer = Optimizer<TF128, kFullBlock, kHalfBlock, 1u>;
    Writer::optimize(static_cast<T*>(dest), rowMajor.data(), dimensions, dimensions.cols);
}

// A full block as two TF128 accumulators per input: TFull trimd's fallback pair, or a set's 4-lane vector standing
// in for the 8-lane one.
template<typename TFull>
struct PairedFullBlock : std::integral_constant<bool, IsSynthesizedWidth<TFull>::value || (TFull::size() != kFullBlock)> {};

/*
 * RigLogic 4's one-lane forward pass of one layer over one lane's column of the lane-indexed work buffer:
 * input c at `inputs[c * stride]`, output r at `outputs[r * stride]`. A full block of 8 rows takes one
 * TFull accumulator per input (the table's TF256) where that is the instruction set's own 8-lane vector and two TF128
 * accumulators otherwise (`PairedFullBlock`: MSVC keeps the pair's halves in registers only when they are
 * written out, the SSE one-lane step on an ML rig measured 10 percent slower with the pair form), four
 * inputs unrolled; a half block of 4 rows one TF128 accumulator per input, eight inputs unrolled. The columns
 * are summed in residue classes of the unrolling and the classes folded, bias last, the tail of the columns
 * past the unrolling one input at a time into the first class. A row's sum sees the same terms in the same
 * order whatever width carries it, and the activation follows the bias in register, so the pass computes
 * exactly what RigLogic 4 computes, in its order.
 */
template<typename TFull, bool Strided, typename T>
static FORCE_INLINE void
processBlocks8x1(const float* inputs, std::uint32_t begin, std::uint32_t end, Lane stride, const T* weights, TFull& sum1) {
    TFull remainder{};
    for (std::uint32_t c = begin; c < end; ++c, weights += TFull::size()) {
        const TFull input{inputs[static_cast<std::size_t>(c) * (Strided ? stride : 1u)]};
        const TFull blk = TFull::fromAlignedSource(weights);
        remainder += (blk * input);
    }
    sum1 += remainder;
}

template<typename TF128, bool Strided, typename T>
static FORCE_INLINE void processBlocks8x1(const float* inputs,
                                          std::uint32_t begin,
                                          std::uint32_t end,
                                          Lane stride,
                                          const T* weights,
                                          TF128& sum1,
                                          TF128& sum2) {
    TF128 remainder1{};
    TF128 remainder2{};
    for (std::uint32_t c = begin; c < end; ++c, weights += TF128::size() * 2) {
        const TF128 input{inputs[static_cast<std::size_t>(c) * (Strided ? stride : 1u)]};
        const TF128 blk1 = TF128::fromAlignedSource(weights);
        const TF128 blk2 = TF128::fromAlignedSource(weights + TF128::size());
        remainder1 += (blk1 * input);
        remainder2 += (blk2 * input);
    }
    sum1 += remainder1;
    sum2 += remainder2;
}

// Bytes ahead of its loads at which the 8x4 block processor prefetches the weights, the two cache lines at that
// distance, 0 running the processor as written; the ML network kernel's own distance per weight vector and value
// type, measured apart from the Joints kernel's (whose x86 distance is 128). Float weights: 512 under NEON's
// vector (Cortex-A57, the ML step at one lane: 20 / 5 percent faster on an ML face rig at LOD 0 / 3 and 18 percent on
// an ML rig at LOD 0, IPC 0.56 -> 0.79 at the same L1D refills per frame; the 8-lane tile cells unchanged) and 0
// under the SSE and AVX vectors (Zen 4 at the Joints kernel's 128 bytes: the ML step at one lane 2.3 percent slower
// on an ML rig and 3.0 / 2.1 percent on an ML face rig at LOD 0 / 3, spreads 0-2 percent, the as-written walk within
// spread of the base; other x86 distances unmeasured). Half-float weights, the synthesized widths and the AVX-512
// vector: unmeasured, 0. `Configuration::cpu.prefetch` false runs every width as written.
template<typename TFVec, typename T>
struct WeightsPrefetchBytes : std::integral_constant<std::size_t, 0ul> {};

#ifdef RL5_BUILD_WITH_NEON
template<trimd::FPModel TM, typename TMeta>
struct WeightsPrefetchBytes<trimd::neon::TF128<TM, 4, TMeta>, float> : std::integral_constant<std::size_t, 512ul> {};
#endif  // RL5_BUILD_WITH_NEON

// A network walk's distance, its weight vector's (the TF128 pair where the full block is paired). The walk is
// instantiated per distance, not per `Configuration::cpu.prefetch`: where the distance is 0 both settings run one
// walk, which halves what cl generates for an x86 set's table.
template<typename T, typename TF128, typename TFull>
struct NetworkPrefetchBytes
    : WeightsPrefetchBytes<typename std::conditional<PairedFullBlock<TFull>::value, TF128, TFull>::type, T> {};

// The 8x4 block loop's software prefetch of the weights `Distance` bytes ahead, the two cache lines at that
// distance, over the first `columns` of a walk from `weights`: the iterations whose farther line starts inside
// the network's values (every layer's weights and biases, ending at `valuesEnd`), one span walked front to
// back, so the prefetch runs on across block and layer edges and only the span's last lines are walked plain.
// Distance 0 walks every column as written.
template<typename TFVec, std::size_t IterationBytes, std::size_t Distance>
struct WeightsPrefetch {
    static FORCE_INLINE std::uint32_t columns(const void* weights, std::uintptr_t valuesEnd, std::uint32_t columnsAlignedTo4) {
        constexpr std::size_t reach = Distance + cacheLineAlignment;
        const std::size_t walkBytes = valuesEnd - reinterpret_cast<std::uintptr_t>(weights);
        const std::size_t iterations = (walkBytes > reach) ? (((walkBytes - reach - 1ul) / IterationBytes) + 1ul) : 0ul;
        return static_cast<std::uint32_t>(std::min<std::size_t>(iterations * 4ul, columnsAlignedTo4));
    }

    template<typename T>
    static FORCE_INLINE void ahead(const T* weights) {
        const std::uintptr_t line = reinterpret_cast<std::uintptr_t>(weights) + Distance;
        TFVec::prefetchT0(reinterpret_cast<const T*>(line));
        TFVec::prefetchT0(reinterpret_cast<const T*>(line + cacheLineAlignment));
    }
};

template<typename TFVec, std::size_t IterationBytes>
struct WeightsPrefetch<TFVec, IterationBytes, 0ul> {
    static FORCE_INLINE std::uint32_t columns(const void* /*unused*/, std::uintptr_t /*unused*/, std::uint32_t /*unused*/) {
        return 0u;
    }

    template<typename T>
    static FORCE_INLINE void ahead(const T* /*unused*/) {
    }
};

// Four columns of an 8x4 block into the accumulators, the block loop's body: the weight vectors loaded, then the
// multiply-adds, two TF128 per column where the block is paired and one TFull where the set has the 8-lane vector.
template<typename TF128, typename T>
static FORCE_INLINE void accumulate8x4(const float* input,
                                       Lane step,
                                       const T* weights,
                                       TF128& sum1,
                                       TF128& sum2,
                                       TF128& sum3,
                                       TF128& sum4,
                                       TF128& sum5,
                                       TF128& sum6,
                                       TF128& sum7,
                                       TF128& sum8) {
    const TF128 input1{input[0]};
    const TF128 input2{input[step]};
    const TF128 input3{input[2ul * step]};
    const TF128 input4{input[3ul * step]};
    const TF128 blk1 = TF128::fromAlignedSource(weights + TF128::size() * 0);
    const TF128 blk2 = TF128::fromAlignedSource(weights + TF128::size() * 1);
    const TF128 blk3 = TF128::fromAlignedSource(weights + TF128::size() * 2);
    const TF128 blk4 = TF128::fromAlignedSource(weights + TF128::size() * 3);
    const TF128 blk5 = TF128::fromAlignedSource(weights + TF128::size() * 4);
    const TF128 blk6 = TF128::fromAlignedSource(weights + TF128::size() * 5);
    const TF128 blk7 = TF128::fromAlignedSource(weights + TF128::size() * 6);
    const TF128 blk8 = TF128::fromAlignedSource(weights + TF128::size() * 7);
    sum1 += (blk1 * input1);
    sum2 += (blk2 * input1);
    sum3 += (blk3 * input2);
    sum4 += (blk4 * input2);
    sum5 += (blk5 * input3);
    sum6 += (blk6 * input3);
    sum7 += (blk7 * input4);
    sum8 += (blk8 * input4);
}

template<typename TFull, typename T>
static FORCE_INLINE void
accumulate8x4(const float* input, Lane step, const T* weights, TFull& sum1, TFull& sum2, TFull& sum3, TFull& sum4) {
    const TFull input1{input[0]};
    const TFull input2{input[step]};
    const TFull input3{input[2ul * step]};
    const TFull input4{input[3ul * step]};
    const TFull blk1 = TFull::fromAlignedSource(weights);
    const TFull blk2 = TFull::fromAlignedSource(weights + TFull::size());
    const TFull blk3 = TFull::fromAlignedSource(weights + TFull::size() * 2);
    const TFull blk4 = TFull::fromAlignedSource(weights + TFull::size() * 3);
    sum1 += (blk1 * input1);
    sum2 += (blk2 * input2);
    sum3 += (blk3 * input3);
    sum4 += (blk4 * input4);
}

template<typename TFull, typename TF128, dna3::MLActivationFunctionType F, bool Strided, std::size_t Distance, typename T>
static FORCE_INLINE void processBlocks8x4(const float* inputs,
                                          std::uint32_t columns,
                                          std::uint32_t columnsAlignedTo4,
                                          Lane stride,
                                          const T* weights,
                                          std::uintptr_t valuesEnd,
                                          const T* biases,
                                          const float* params,
                                          float* outbuf,
                                          std::true_type /*paired*/) {
    using Prefetch = WeightsPrefetch<TF128, 8ul * TF128::size() * sizeof(T), Distance>;
    TF128 sum1{};
    TF128 sum2{};
    TF128 sum3{};
    TF128 sum4{};
    TF128 sum5{};
    TF128 sum6{};
    TF128 sum7{};
    TF128 sum8{};
    const Lane step = Strided ? stride : 1u;
    const std::uint32_t prefetchedEnd = Prefetch::columns(weights, valuesEnd, columnsAlignedTo4);
    std::uint32_t c = 0u;
    for (; c < prefetchedEnd; c += 4u, weights += (TF128::size() * 8ul)) {
        Prefetch::ahead(weights);
        accumulate8x4(inputs + static_cast<std::size_t>(c) * step, step, weights, sum1, sum2, sum3, sum4, sum5, sum6, sum7, sum8);
    }
    // The plain loop advances an input pointer to its end, as RigLogic 4's does: no address formed from a column index.
    const float* input = inputs + static_cast<std::size_t>(c) * step;
    const float* const inputsEnd = inputs + static_cast<std::size_t>(columnsAlignedTo4) * step;
    for (; input < inputsEnd; input += 4ul * step, weights += (TF128::size() * 8ul)) {
        accumulate8x4(input, step, weights, sum1, sum2, sum3, sum4, sum5, sum6, sum7, sum8);
    }
    processBlocks8x1<TF128, Strided>(inputs, columnsAlignedTo4, columns, stride, weights, sum1, sum2);

    const TF128 bias1 = TF128::fromAlignedSource(biases + TF128::size() * 0);
    const TF128 bias2 = TF128::fromAlignedSource(biases + TF128::size() * 1);

    sum1 += sum3;
    sum2 += sum4;
    sum5 += sum7;
    sum6 += sum8;
    sum1 += sum5;
    sum2 += sum6;

    sum1 += bias1;
    sum2 += bias2;

    sum1 = Activation<F>::apply(params, sum1);
    sum2 = Activation<F>::apply(params, sum2);

    sum1.alignedStore(outbuf);
    sum2.alignedStore(outbuf + TF128::size());
}

template<typename TFull, typename TF128, dna3::MLActivationFunctionType F, bool Strided, std::size_t Distance, typename T>
static FORCE_INLINE void processBlocks8x4(const float* inputs,
                                          std::uint32_t columns,
                                          std::uint32_t columnsAlignedTo4,
                                          Lane stride,
                                          const T* weights,
                                          std::uintptr_t valuesEnd,
                                          const T* biases,
                                          const float* params,
                                          float* outbuf,
                                          std::false_type /*paired*/) {
    static_assert(TFull::size() == kFullBlock, "the full block is one TFull");
    using Prefetch = WeightsPrefetch<TFull, 4ul * TFull::size() * sizeof(T), Distance>;
    TFull sum1{};
    TFull sum2{};
    TFull sum3{};
    TFull sum4{};
    const Lane step = Strided ? stride : 1u;
    const std::uint32_t prefetchedEnd = Prefetch::columns(weights, valuesEnd, columnsAlignedTo4);
    std::uint32_t c = 0u;
    for (; c < prefetchedEnd; c += 4u, weights += (TFull::size() * 4ul)) {
        Prefetch::ahead(weights);
        accumulate8x4(inputs + static_cast<std::size_t>(c) * step, step, weights, sum1, sum2, sum3, sum4);
    }
    const float* input = inputs + static_cast<std::size_t>(c) * step;
    const float* const inputsEnd = inputs + static_cast<std::size_t>(columnsAlignedTo4) * step;
    for (; input < inputsEnd; input += 4ul * step, weights += (TFull::size() * 4ul)) {
        accumulate8x4(input, step, weights, sum1, sum2, sum3, sum4);
    }
    processBlocks8x1<TFull, Strided>(inputs, columnsAlignedTo4, columns, stride, weights, sum1);

    const TFull bias = TFull::fromAlignedSource(biases);

    sum1 += sum2;
    sum3 += sum4;
    sum1 += sum3;

    sum1 += bias;

    sum1 = Activation<F>::apply(params, sum1);

    sum1.alignedStore(outbuf);
}

template<typename TF128, bool Strided, typename T>
static FORCE_INLINE void
processBlocks4x1(const float* inputs, std::uint32_t begin, std::uint32_t end, Lane stride, const T* weights, TF128& sum1) {
    TF128 remainder{};
    for (std::uint32_t c = begin; c < end; ++c, weights += TF128::size()) {
        const TF128 input{inputs[static_cast<std::size_t>(c) * (Strided ? stride : 1u)]};
        const TF128 blk = TF128::fromAlignedSource(weights);
        remainder += (blk * input);
    }
    sum1 += remainder;
}

template<typename TF128, dna3::MLActivationFunctionType F, bool Strided, typename T>
static FORCE_INLINE void processBlocks4x8(const float* inputs,
                                          std::uint32_t columns,
                                          std::uint32_t columnsAlignedTo8,
                                          Lane stride,
                                          const T* weights,
                                          const T* biases,
                                          const float* params,
                                          float* outbuf) {
    TF128 sum1{};
    TF128 sum2{};
    TF128 sum3{};
    TF128 sum4{};
    TF128 sum5{};
    TF128 sum6{};
    TF128 sum7{};
    TF128 sum8{};
    const Lane step = Strided ? stride : 1u;
    const float* const inputsEnd = inputs + static_cast<std::size_t>(columnsAlignedTo8) * step;
    for (const float* input = inputs; input < inputsEnd; input += 8ul * step, weights += (TF128::size() * 8ul)) {
        const TF128 input1{input[0]};
        const TF128 input2{input[step]};
        const TF128 input3{input[2ul * step]};
        const TF128 input4{input[3ul * step]};
        const TF128 input5{input[4ul * step]};
        const TF128 input6{input[5ul * step]};
        const TF128 input7{input[6ul * step]};
        const TF128 input8{input[7ul * step]};
        const TF128 blk1 = TF128::fromAlignedSource(weights);
        const TF128 blk2 = TF128::fromAlignedSource(weights + TF128::size());
        const TF128 blk3 = TF128::fromAlignedSource(weights + TF128::size() * 2);
        const TF128 blk4 = TF128::fromAlignedSource(weights + TF128::size() * 3);
        const TF128 blk5 = TF128::fromAlignedSource(weights + TF128::size() * 4);
        const TF128 blk6 = TF128::fromAlignedSource(weights + TF128::size() * 5);
        const TF128 blk7 = TF128::fromAlignedSource(weights + TF128::size() * 6);
        const TF128 blk8 = TF128::fromAlignedSource(weights + TF128::size() * 7);
        sum1 += (blk1 * input1);
        sum2 += (blk2 * input2);
        sum3 += (blk3 * input3);
        sum4 += (blk4 * input4);
        sum5 += (blk5 * input5);
        sum6 += (blk6 * input6);
        sum7 += (blk7 * input7);
        sum8 += (blk8 * input8);
    }
    processBlocks4x1<TF128, Strided>(inputs, columnsAlignedTo8, columns, stride, weights, sum1);

    const TF128 bias1 = TF128::fromAlignedSource(biases);

    sum1 += sum2;
    sum3 += sum4;
    sum5 += sum6;
    sum7 += sum8;
    sum1 += sum3;
    sum5 += sum7;
    sum1 += sum5;

    sum1 += bias1;

    sum1 = Activation<F>::apply(params, sum1);

    sum1.alignedStore(outbuf);
}

// A block's `numRows` outputs onto their rows, `stride` apart; contiguous in the dense form.
template<bool Strided>
static FORCE_INLINE void storeRows(const float* outbuf, std::uint32_t numRows, float* outputs, Lane stride) {
    if (!Strided) {
        std::memcpy(outputs, outbuf, numRows * sizeof(float));
        return;
    }
    for (std::uint32_t i = 0u; i < numRows; ++i) {
        outputs[static_cast<std::size_t>(i) * stride] = outbuf[i];
    }
}

// One lane's layer, block by block over the rows: a full block is 8 rows as one TFull sum per input
// column, walked four columns a step, a half block 4 rows as one TF128 sum per column, walked eight a step,
// the columns past the aligned count one at a time; a column is one row of the block layout, the
// per-column sums added at the end. Two inputs x = (x0, x1) into a layer of ten rows: a full block of
// rows r0..r7 and a half block of r8..r11 (r10, r11 padding, weights 0), the next layer starting at the
// 8-value boundary past the biases:
//
//   layout   W00 .. W70 | W01 .. W71 | b0 .. b7 | W80 W90 Wa0 Wb0 | W81 W91 Wa1 Wb1 | b8 b9 ba bb | pad x4 | next
//   full     sum = W.col0 * x0 + W.col1 * x1                        (one TFull of eight rows, column c = W[r][c])
//   half     sum = W.col0 * x0 + W.col1 * x1                        (one TF128 of four rows)
//   out_r    = act(sum_r + b_r), every padded row stored, r10 and r11 read by no consumer
//
// The walk serves `rows` rows and stops after the block that holds row `rows - 1` (a full block whole:
// a cut of one row in the layout above still computes r0..r7 and leaves r8..r11).
template<typename T, typename TF128, typename TFull, dna3::MLActivationFunctionType F, bool Strided, std::size_t Distance>
static FORCE_INLINE void processLayer(const MLLayer& layer,
                                      const T* weights,
                                      std::uintptr_t valuesEnd,
                                      const T* biases,
                                      const float* params,
                                      const float* inputs,
                                      float* outputs,
                                      std::uint32_t rows,
                                      Lane stride) {
    static_assert(TF128::size() == kHalfBlock, "the half block is one TF128");
    constexpr std::uint32_t half = kHalfBlock;
    constexpr std::uint32_t full = kFullBlock;
    const std::uint32_t columns = layer.inputs;
    const std::uint32_t columnsAlignedTo4 = columns - (columns % 4u);
    const std::uint32_t columnsAlignedTo8 = columns - (columns % 8u);
    const std::uint32_t fullRows = layer.paddedOutputs - (layer.paddedOutputs % full);
    const std::uint32_t limit = std::min(roundUp(rows, half), layer.paddedOutputs);
    std::uint32_t row = 0u;
    for (; (row < fullRows) && (row < limit); row += full, biases += full, weights += static_cast<std::size_t>(columns) * full) {
        alignas(TFull::alignment()) float outbuf[full];
        processBlocks8x4<TFull, TF128, F, Strided, Distance>(inputs,
                                                             columns,
                                                             columnsAlignedTo4,
                                                             stride,
                                                             weights,
                                                             valuesEnd,
                                                             biases,
                                                             params,
                                                             outbuf,
                                                             PairedFullBlock<TFull>{});
        storeRows<Strided>(outbuf, full, outputs + static_cast<std::size_t>(row) * stride, stride);
    }
    for (; row < limit; row += half, biases += half, weights += static_cast<std::size_t>(columns) * half) {
        alignas(TF128::alignment()) float outbuf[half];
        processBlocks4x8<TF128, F, Strided>(inputs, columns, columnsAlignedTo8, stride, weights, biases, params, outbuf);
        storeRows<Strided>(outbuf, half, outputs + static_cast<std::size_t>(row) * stride, stride);
    }
}

// Every layer in turn, the block walk instantiated for its activation; the first reads `inputs`, the
// layers after it ping-pong between the two halves, the last one writing to `outputs` the blocks holding
// its first `rows` rows. Inlined into its one caller of each form: the contiguous entry is then the walk itself.
template<typename T, typename TF128, typename TFull, bool Strided, std::size_t Distance>
static FORCE_INLINE void evaluateLayers(const MLNetwork& net,
                                        const MLCompiledTables& tables,
                                        const float* inputs,
                                        float* buf1,
                                        float* buf2,
                                        float* outputs,
                                        std::uint32_t rows,
                                        Lane stride) {
    using Function = dna3::MLActivationFunctionType;
    const T* values = reinterpret_cast<const T*>(tables.values.data() + net.values);
    const float* params = tables.activationParams.data();
    const std::uintptr_t valuesEnd = reinterpret_cast<std::uintptr_t>(values + net.numValues);
    const MLLayer* const layersEnd = tables.layers.data() + net.layers + net.numLayers;
    for (const MLLayer* at = tables.layers.data() + net.layers; at != layersEnd; ++at) {
        const MLLayer& layer = *at;
        const T* weights = values + layer.weights;
        const T* biases = values + layer.biases;
        const float* layerParams = params + layer.params;
        const bool last = (at + 1 == layersEnd);
        float* out = last ? outputs : buf2;
        const std::uint32_t numRows = last ? rows : layer.outputs;
        switch (layer.activation) {
        case Function::Linear:
            processLayer<T, TF128, TFull, Function::Linear, Strided, Distance>(layer,
                                                                               weights,
                                                                               valuesEnd,
                                                                               biases,
                                                                               layerParams,
                                                                               inputs,
                                                                               out,
                                                                               numRows,
                                                                               stride);
            break;
        case Function::ReLU:
            processLayer<T, TF128, TFull, Function::ReLU, Strided, Distance>(layer,
                                                                             weights,
                                                                             valuesEnd,
                                                                             biases,
                                                                             layerParams,
                                                                             inputs,
                                                                             out,
                                                                             numRows,
                                                                             stride);
            break;
        case Function::LeakyReLU:
            processLayer<T, TF128, TFull, Function::LeakyReLU, Strided, Distance>(layer,
                                                                                  weights,
                                                                                  valuesEnd,
                                                                                  biases,
                                                                                  layerParams,
                                                                                  inputs,
                                                                                  out,
                                                                                  numRows,
                                                                                  stride);
            break;
        case Function::Tanh:
            processLayer<T, TF128, TFull, Function::Tanh, Strided, Distance>(layer,
                                                                             weights,
                                                                             valuesEnd,
                                                                             biases,
                                                                             layerParams,
                                                                             inputs,
                                                                             out,
                                                                             numRows,
                                                                             stride);
            break;
        case Function::Sigmoid:
            processLayer<T, TF128, TFull, Function::Sigmoid, Strided, Distance>(layer,
                                                                                weights,
                                                                                valuesEnd,
                                                                                biases,
                                                                                layerParams,
                                                                                inputs,
                                                                                out,
                                                                                numRows,
                                                                                stride);
            break;
        case Function::Invalid:
            break;
        }
        inputs = out;
        float* swap = buf1;
        buf1 = buf2;
        buf2 = swap;
    }
}

// One lane's forward pass: `buffer` the network's span at row 0 of lane `lane`'s column, rows `stride`
// apart, `inputs` row 0 of the first layer's input rows, laid out alike (the span's rows at
// `net.inputOffset`, or a producer's rows where they live); the output rows land at `outputs` (row 0 of
// the span itself, or the network's Intermediate rows), the first `rows` of them and the rest of their
// last block, by the strided walk.
template<typename T, typename TF128, typename TFull, std::size_t Distance>
void evaluateNetwork(const MLNetwork& net,
                     const MLCompiledTables& tables,
                     const float* inputs,
                     float* buffer,
                     float* outputs,
                     std::uint32_t rows,
                     Lane stride,
                     Lane lane) {
    float* buf1 = buffer + static_cast<std::size_t>(net.inputOffset) * stride + lane;
    float* buf2 = buffer + static_cast<std::size_t>(net.half - net.inputOffset) * stride + lane;
    evaluateLayers<T, TF128, TFull, true, Distance>(net, tables, inputs + lane, buf1, buf2, outputs + lane, rows, stride);
}

// The forward pass of the one lane of a stride of one, its rows contiguous, entered with the arguments it reads in
// registers: the two halves come from the network here.
template<typename T, typename TF128, typename TFull, std::size_t Distance>
void evaluateNetworkContiguous(const MLNetwork& net,
                               const MLCompiledTables& tables,
                               const float* inputs,
                               float* buffer,
                               float* outputs,
                               std::uint32_t rows) {
    evaluateLayers<T, TF128, TFull, false, Distance>(net,
                                                     tables,
                                                     inputs,
                                                     buffer + net.inputOffset,
                                                     buffer + (net.half - net.inputOffset),
                                                     outputs,
                                                     rows,
                                                     1u);
}

}  // namespace ml

}  // namespace rl5
