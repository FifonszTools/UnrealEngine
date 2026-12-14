// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/linear/LaneTileKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace linear {

// A block's column stride: a full block's, its height, a constant every column starts on a vector at; a last block's,
// its rows, a run-time value its columns start between vectors at.
template<typename TFVec>
using FullBlockStride = std::integral_constant<std::size_t, 2ul * TFVec::size()>;

template<typename TFVec, typename T, std::size_t Stride>
static FORCE_INLINE TFVec loadWeights(const T* values, std::integral_constant<std::size_t, Stride> /*unused*/) {
    static_assert((Stride % TFVec::size()) == 0ul, "a constant stride keeps every column on a vector");
    return TFVec::fromAlignedSource(values);
}

template<typename TFVec, typename T>
static FORCE_INLINE TFVec loadWeights(const T* values, std::size_t /*unused*/) {
    return TFVec::fromUnalignedSource(values);
}

/*
 * Process the remainder portion after 8x4 blocks
 *
 * Consumes 4 x 2 values per input index, but input indexes are processed one
 * by one. The maximum number of iterations performed is 3, as anything larger
 * would be already consumed by the 8x4 block processor. It's executed only
 * after the 8x4 block processor in cases when the matrix column count is not
 * divisible by 8.
 *
 *  [ x x x x x x x x X Y Z ] Input Vector
 *
 *    0 1 2 3 4 5 6 7 8 9 0
 *  0 x x x x x x x x A C E  |  X * A + Y * C + Z * E
 *  1 x x x x x x x x A C E  |  X * A + Y * C + Z * E
 *  2 x x x x x x x x A C E  |  X * A + Y * C + Z * E
 *  3 x x x x x x x x A C E  |  X * A + Y * C + Z * E
 *  4 x x x x x x x x B D F  |  X * B + Y * D + Z * F
 *  5 x x x x x x x x B D F  |  X * B + Y * D + Z * F
 *  6 x x x x x x x x B D F  |  X * B + Y * D + Z * F
 *  7 x x x x x x x x B D F  |  X * B + Y * D + Z * F
 *  8 x x x x x x x x x x x  |
 *  9 x x x x x x x x x x x  |
 * 10 x x x x x x x x x x x  |
 * 11 x x x x x x x x x x x  |
 *
 */
template<typename TFVec, typename T, typename TStride>
static FORCE_INLINE void processBlocks8x1(const std::uint16_t* inputIndicesEndAlignedTo4,
                                          const std::uint16_t* inputIndicesEnd,
                                          const float* inputs,
                                          const T* values,
                                          TStride columnStride,
                                          TFVec& sum1,
                                          TFVec& sum2) {
    const std::size_t stride = columnStride;
    for (const std::uint16_t* inputIndices = inputIndicesEndAlignedTo4; inputIndices < inputIndicesEnd;
         ++inputIndices, values += stride) {
        const TFVec inputVec{inputs[*inputIndices]};
        const TFVec blk1 = loadWeights<TFVec>(values, columnStride);
        const TFVec blk2 = loadWeights<TFVec>(values + TFVec::size(), columnStride);
        accumulate(sum1, blk1, inputVec);
        accumulate(sum2, blk2, inputVec);
    }
}

// Four columns of an 8x4 block into the eight accumulators, processBlocks8x4's loop body, which stays as
// written; the prefetching form reads this. Each weight vector is loaded, multiplied and added in turn: eight loads ahead of the
// multiplies made gcc 13 spill four accumulators in the half-float loop (40 instructions and 8 stack operands per 32 weights
// against 36 and none; Zen 4, a face rig at LOD 0, one lane, half 0.0468 -> 0.0357 ms), clang and MSVC emit the same loop either
// way.
template<typename TFVec, typename T, typename TStride>
static FORCE_INLINE void accumulate8x4(const std::uint16_t* inputIndices,
                                       const float* inputs,
                                       const T* values,
                                       TStride columnStride,
                                       TFVec& sum1,
                                       TFVec& sum2,
                                       TFVec& sum3,
                                       TFVec& sum4,
                                       TFVec& sum5,
                                       TFVec& sum6,
                                       TFVec& sum7,
                                       TFVec& sum8) {
    const TFVec inputVec1{inputs[inputIndices[0]]};
    const TFVec inputVec2{inputs[inputIndices[1]]};
    const TFVec inputVec3{inputs[inputIndices[2]]};
    const TFVec inputVec4{inputs[inputIndices[3]]};
    const std::size_t stride = columnStride;
    sum1 += (loadWeights<TFVec>(values, columnStride) * inputVec1);
    sum2 += (loadWeights<TFVec>(values + TFVec::size(), columnStride) * inputVec1);
    sum3 += (loadWeights<TFVec>(values + stride, columnStride) * inputVec2);
    sum4 += (loadWeights<TFVec>(values + stride + TFVec::size(), columnStride) * inputVec2);
    sum5 += (loadWeights<TFVec>(values + stride * 2ul, columnStride) * inputVec3);
    sum6 += (loadWeights<TFVec>(values + stride * 2ul + TFVec::size(), columnStride) * inputVec3);
    sum7 += (loadWeights<TFVec>(values + stride * 3ul, columnStride) * inputVec4);
    sum8 += (loadWeights<TFVec>(values + stride * 3ul + TFVec::size(), columnStride) * inputVec4);
}

/*
 * Process the main portion of the matrix that's partitionable into 8x4 blocks
 *
 * Consumes 4 x 2 values per input index, and loads 4 input indexes per iteration,
 * thus a single iteration processes 32 values. This is the most performant of all
 * the block processors as for every 4 x 2 values only a single input vector needs
 * to be filled (which is expensive as it involves a lot of shuffle instructions).
 *
 *  [ S T U V W X Y Z x x x ] Input Vector
 *
 *    0 1 2 3 4 5 6 7 8 9 0
 *  0 A C E G I K M O x x x  |  S * A + T * C + U * E + V * G + W * I + X * K + Y * M + Z * O
 *  1 A C E G I K M O x x x  |  S * A + T * C + U * E + V * G + W * I + X * K + Y * M + Z * O
 *  2 A C E G I K M O x x x  |  S * A + T * C + U * E + V * G + W * I + X * K + Y * M + Z * O
 *  3 A C E G I K M O x x x  |  S * A + T * C + U * E + V * G + W * I + X * K + Y * M + Z * O
 *  4 B D F H J L N P x x x  |  S * B + T * D + U * F + V * H + W * J + X * L + Y * N + Z * P
 *  5 B D F H J L N P x x x  |  S * B + T * D + U * F + V * H + W * J + X * L + Y * N + Z * P
 *  6 B D F H J L N P x x x  |  S * B + T * D + U * F + V * H + W * J + X * L + Y * N + Z * P
 *  7 B D F H J L N P x x x  |  S * B + T * D + U * F + V * H + W * J + X * L + Y * N + Z * P
 *  8 x x x x x x x x x x x  |
 *  9 x x x x x x x x x x x  |
 * 10 x x x x x x x x x x x  |
 * 11 x x x x x x x x x x x  |
 *
 */
template<typename TFVec, typename T, typename TStride>
static FORCE_INLINE void processBlocks8x4(const std::uint16_t* inputIndicesStart,
                                          const std::uint16_t* inputIndicesEndAlignedTo4,
                                          const std::uint16_t* inputIndicesEnd,
                                          const float* inputs,
                                          const T* values,
                                          TStride columnStride,
                                          float* outbuf) {
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    for (const std::uint16_t* inputIndices = inputIndicesStart; inputIndices < inputIndicesEndAlignedTo4;
         inputIndices += 4ul, values += (4ul * columnStride)) {
        accumulate8x4(inputIndices, inputs, values, columnStride, sum1, sum2, sum3, sum4, sum5, sum6, sum7, sum8);
    }
    // Process 8x1 horizontal remainder portion after 8x4 blocks are consumed
    processBlocks8x1(inputIndicesEndAlignedTo4, inputIndicesEnd, inputs, values, columnStride, sum1, sum2);

    sum1 += sum3;
    sum2 += sum4;
    sum5 += sum7;
    sum6 += sum8;
    sum1 += sum5;
    sum2 += sum6;

    sum1.alignedStore(outbuf);
    sum2.alignedStore(outbuf + TFVec::size());
}

// Bytes ahead of its loads at which the 8x4 block processor prefetches the weights, the two cache lines at that
// distance, 0 running the processor as written. Float weights, in a build with RL5_BUILD_WITH_PREFETCH: 128
// under the SSE and AVX vectors and 512 under NEON's; in one without, 0. Measured: Zen 4 (Threadripper PRO 7985WX), a
// large face rig's dense one-lane evaluate, pinned and interleaved, the median of 11 rounds with its quartiles, 128
// against 0: hot, the weights in cache, AVX 85.1 against 84.0 us, paired 1.001 [0.970 .. 1.256], SSE 122.3 against 118.7
// us, paired 0.975 [0.941 .. 1.013]; cold, 48 rigs evaluated in turn, 104 MB against a 32 MB last-level cache, AVX 349
// against 358 us, paired 1.008 [0.968 .. 1.112], SSE 349 against 360 us, paired 0.993 [0.849 .. 1.213]; one line an
// iteration in place of two: no better; 28 and 66 thousand more instructions a frame of that rig under AVX and SSE.
// Cortex-A57, 512: 7.3-7.7 percent faster at LOD 0 idle, within 1 percent under three streaming readers; 256 halves the
// gain in the harness. Half-float weights: 0 under the x86 vectors (Zen 4: 64, 128 and 256 bytes 0.9-5.9 percent slower
// on two face rigs, within 2 percent on a third face rig and an ML rig) and 0 under NEON's (unmeasured: the Cortex-A57
// resolves half-float storage to float). The synthesized widths and the AVX-512 vector: unmeasured, 0.
template<typename TFVec, typename T>
struct WeightsPrefetchBytes : std::integral_constant<std::size_t, 0ul> {};

#ifdef RL5_BUILD_WITH_PREFETCH
    #if defined(RL5_BUILD_WITH_SSE) || defined(RL5_BUILD_WITH_AVX) || defined(RL5_BUILD_WITH_AVX512)
template<trimd::FPModel TM, typename TMeta>
struct WeightsPrefetchBytes<trimd::sse::TF128<TM, 4, TMeta>, float> : std::integral_constant<std::size_t, 128ul> {};
    #endif  // RL5_BUILD_WITH_SSE || RL5_BUILD_WITH_AVX || RL5_BUILD_WITH_AVX512

    #if defined(RL5_BUILD_WITH_AVX) || defined(RL5_BUILD_WITH_AVX512)
template<trimd::FPModel TM, typename TMeta>
struct WeightsPrefetchBytes<trimd::avx::TF256<TM, TMeta>, float> : std::integral_constant<std::size_t, 128ul> {};
    #endif  // RL5_BUILD_WITH_AVX || RL5_BUILD_WITH_AVX512

    #ifdef RL5_BUILD_WITH_NEON
template<trimd::FPModel TM, typename TMeta>
struct WeightsPrefetchBytes<trimd::neon::TF128<TM, 4, TMeta>, float> : std::integral_constant<std::size_t, 512ul> {};
    #endif  // RL5_BUILD_WITH_NEON
#endif      // RL5_BUILD_WITH_PREFETCH

// Whether any of a set's widths prefetches its T weights. The one-lane walks are instantiated by it, not by
// `Configuration::cpu.prefetch` alone: where no width prefetches (half floats on x86) both settings run one walk.
template<typename T, typename... TFVecs>
struct PrefetchesAny : std::false_type {};

template<typename T, typename TFVec, typename... TFRest>
struct PrefetchesAny<T, TFVec, TFRest...>
    : std::integral_constant<bool, (WeightsPrefetchBytes<TFVec, T>::value != 0ul) || PrefetchesAny<T, TFRest...>::value> {};

// The iterations of an 8x4 walk over `columns` x 2 vectors of T, from its start, whose farther prefetched
// line, Distance + cacheLineAlignment bytes in, starts inside the walk.
template<typename TFVec, typename T, std::size_t Distance>
static FORCE_INLINE std::size_t prefetchedIterations(std::size_t columns) {
    constexpr std::size_t iterationBytes = 8ul * TFVec::size() * sizeof(T);
    constexpr std::size_t reach = Distance + cacheLineAlignment;
    const std::size_t walkBytes = columns * 2ul * TFVec::size() * sizeof(T);
    return (walkBytes > reach) ? (((walkBytes - reach - 1ul) / iterationBytes) + 1ul) : 0ul;
}

// processBlocks8x4 with the weights prefetched `Distance` bytes ahead over the first prefetchedIterations,
// plain after: the address is formed in integer space and never leaves the block's columns, and no
// iteration compares anything.
template<typename TFVec, typename T, std::size_t Distance>
static FORCE_INLINE void processBlocks8x4Prefetching(const std::uint16_t* inputIndicesStart,
                                                     const std::uint16_t* inputIndicesEndAlignedTo4,
                                                     const std::uint16_t* inputIndicesEnd,
                                                     const float* inputs,
                                                     const T* values,
                                                     float* outbuf) {
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    const std::size_t iterations = static_cast<std::size_t>(inputIndicesEndAlignedTo4 - inputIndicesStart) / 4ul;
    const std::size_t prefetched =
        prefetchedIterations<TFVec, T, Distance>(static_cast<std::size_t>(inputIndicesEnd - inputIndicesStart));
    const std::uint16_t* const prefetchedEnd = inputIndicesStart + 4ul * std::min(prefetched, iterations);
    const std::uint16_t* inputIndices = inputIndicesStart;
    for (; inputIndices < prefetchedEnd; inputIndices += 4ul, values += (8ul * TFVec::size())) {
        const std::uintptr_t ahead = reinterpret_cast<std::uintptr_t>(values) + Distance;
        TFVec::prefetchT0(reinterpret_cast<const T*>(ahead));
        TFVec::prefetchT0(reinterpret_cast<const T*>(ahead + cacheLineAlignment));
        accumulate8x4(inputIndices, inputs, values, FullBlockStride<TFVec>{}, sum1, sum2, sum3, sum4, sum5, sum6, sum7, sum8);
    }
    for (; inputIndices < inputIndicesEndAlignedTo4; inputIndices += 4ul, values += (8ul * TFVec::size())) {
        accumulate8x4(inputIndices, inputs, values, FullBlockStride<TFVec>{}, sum1, sum2, sum3, sum4, sum5, sum6, sum7, sum8);
    }
    processBlocks8x1(inputIndicesEndAlignedTo4, inputIndicesEnd, inputs, values, FullBlockStride<TFVec>{}, sum1, sum2);
    sum1 += sum3;
    sum2 += sum4;
    sum5 += sum7;
    sum6 += sum8;
    sum1 += sum5;
    sum2 += sum6;
    sum1.alignedStore(outbuf);
    sum2.alignedStore(outbuf + TFVec::size());
}

/*
 * Process the remainder portion after 4x8 blocks
 *
 * Consumes 4 x 1 values per input index, but input indexes are processed one
 * by one. The maximum number of iterations performed is 7, as anything larger
 * would be already consumed by the 4x8 block processor. It's executed only
 * after the 4x8 block processor, in cases when the matrix column count is not
 * divisible by 8.
 *
 *  [ x x x x x x x x T U V W X Y Z ] Input Vector
 *
 *    0 1 2 3 4 5 6 7 8 9 0 1 2 3 4
 *  0 x x x x x x x x x x x x x x x  |
 *  1 x x x x x x x x x x x x x x x  |
 *  2 x x x x x x x x x x x x x x x  |
 *  3 x x x x x x x x x x x x x x x  |
 *  4 x x x x x x x x x x x x x x x  |
 *  5 x x x x x x x x x x x x x x x  |
 *  6 x x x x x x x x x x x x x x x  |
 *  7 x x x x x x x x x x x x x x x  |
 *  8 x x x x x x x x A B C D E F G  |  T * A + U * B + V * C + W * D + X * E + Y * F + Z * G
 *  9 x x x x x x x x A B C D E F G  |  T * A + U * B + V * C + W * D + X * E + Y * F + Z * G
 * 10 x x x x x x x x A B C D E F G  |  T * A + U * B + V * C + W * D + X * E + Y * F + Z * G
 * 11 x x x x x x x x A B C D E F G  |  T * A + U * B + V * C + W * D + X * E + Y * F + Z * G
 *
 */
template<typename TFVec, typename T>
static FORCE_INLINE void processBlocks4x1(const std::uint16_t* inputIndicesEndAlignedTo8,
                                          const std::uint16_t* inputIndicesEnd,
                                          const float* inputs,
                                          const T* values,
                                          std::size_t columnStride,
                                          TFVec& sum1) {
    for (const std::uint16_t* inputIndices = inputIndicesEndAlignedTo8; inputIndices < inputIndicesEnd;
         ++inputIndices, values += columnStride) {
        const TFVec inputVec{inputs[*inputIndices]};
        const TFVec blk = loadWeights<TFVec>(values, columnStride);
        accumulate(sum1, blk, inputVec);
    }
}

/*
 * Process the vertical remainder portion of the matrix that's partitionable into 4x8 blocks
 *
 * Consumes 4 x 1 values per input index, and loads 8 input indexes per
 * iteration, thus a single iteration processes 32 values. Although it
 * processes the same number of values per iteration as the 8x4 block
 * processor, it does so by having to fill 8 input vectors (one for each
 * 4 x 1 value-block), thus requiring twice the number of shuffle instructions
 * which makes it somewhat less performant than the 8x4 variant. It gets
 * executed only in cases when the matrix row count is not divisible by 8.
 *
 *  [ S T U V W X Y Z x x x ] Input Vector
 *
 *    0 1 2 3 4 5 6 7 8 9 0
 *  0 x x x x x x x x x x x  |
 *  1 x x x x x x x x x x x  |
 *  2 x x x x x x x x x x x  |
 *  3 x x x x x x x x x x x  |
 *  4 x x x x x x x x x x x  |
 *  5 x x x x x x x x x x x  |
 *  6 x x x x x x x x x x x  |
 *  7 x x x x x x x x x x x  |
 *  8 A B C D E F G H x x x  |  S * A + T * B + U * C + V * D + W * E + X * F + Y * G + Z * H
 *  9 A B C D E F G H x x x  |  S * A + T * B + U * C + V * D + W * E + X * F + Y * G + Z * H
 * 10 A B C D E F G H x x x  |  S * A + T * B + U * C + V * D + W * E + X * F + Y * G + Z * H
 * 11 A B C D E F G H x x x  |  S * A + T * B + U * C + V * D + W * E + X * F + Y * G + Z * H
 *
 */
template<typename TFVec, typename T>
static FORCE_INLINE void processBlocks4x8(const std::uint16_t* inputIndicesStart,
                                          const std::uint16_t* inputIndicesEndAlignedTo8,
                                          const std::uint16_t* inputIndicesEnd,
                                          const float* inputs,
                                          const T* values,
                                          std::size_t columnStride,
                                          float* outbuf) {
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    for (const std::uint16_t* inputIndices = inputIndicesStart; inputIndices < inputIndicesEndAlignedTo8;
         inputIndices += 8ul, values += (columnStride * 8ul)) {
        const TFVec inputVec1{inputs[inputIndices[0]]};
        const TFVec inputVec2{inputs[inputIndices[1]]};
        const TFVec inputVec3{inputs[inputIndices[2]]};
        const TFVec inputVec4{inputs[inputIndices[3]]};
        const TFVec inputVec5{inputs[inputIndices[4]]};
        const TFVec inputVec6{inputs[inputIndices[5]]};
        const TFVec inputVec7{inputs[inputIndices[6]]};
        const TFVec inputVec8{inputs[inputIndices[7]]};
        const TFVec blk1 = loadWeights<TFVec>(values, columnStride);
        const TFVec blk2 = loadWeights<TFVec>(values + columnStride, columnStride);
        const TFVec blk3 = loadWeights<TFVec>(values + columnStride * 2ul, columnStride);
        const TFVec blk4 = loadWeights<TFVec>(values + columnStride * 3ul, columnStride);
        const TFVec blk5 = loadWeights<TFVec>(values + columnStride * 4ul, columnStride);
        const TFVec blk6 = loadWeights<TFVec>(values + columnStride * 5ul, columnStride);
        const TFVec blk7 = loadWeights<TFVec>(values + columnStride * 6ul, columnStride);
        const TFVec blk8 = loadWeights<TFVec>(values + columnStride * 7ul, columnStride);
        sum1 += (blk1 * inputVec1);
        sum2 += (blk2 * inputVec2);
        sum3 += (blk3 * inputVec3);
        sum4 += (blk4 * inputVec4);
        sum5 += (blk5 * inputVec5);
        sum6 += (blk6 * inputVec6);
        sum7 += (blk7 * inputVec7);
        sum8 += (blk8 * inputVec8);
    }
    // Process 4x1 horizontal remainder portion after 4x8 blocks are consumed
    processBlocks4x1(inputIndicesEndAlignedTo8, inputIndicesEnd, inputs, values, columnStride, sum1);

    sum1 += sum2;
    sum3 += sum4;
    sum5 += sum6;
    sum7 += sum8;
    sum1 += sum3;
    sum5 += sum7;
    sum1 += sum5;

    sum1.alignedStore(outbuf);
}

template<typename TFVec, typename T, bool IsSynthesized = IsSynthesizedWidth<TFVec>::value>
struct BlockProcessors {

    template<typename TStride>
    static FORCE_INLINE void blocks8x4(const std::uint16_t* inputIndicesStart,
                                       const std::uint16_t* inputIndicesEndAlignedTo4,
                                       const std::uint16_t* inputIndicesEnd,
                                       const float* inputs,
                                       const T* values,
                                       TStride columnStride,
                                       float* outbuf) {
        processBlocks8x4<TFVec>(inputIndicesStart,
                                inputIndicesEndAlignedTo4,
                                inputIndicesEnd,
                                inputs,
                                values,
                                columnStride,
                                outbuf);
    }

    static FORCE_INLINE void blocks4x8(const std::uint16_t* inputIndicesStart,
                                       const std::uint16_t* inputIndicesEndAlignedTo8,
                                       const std::uint16_t* inputIndicesEnd,
                                       const float* inputs,
                                       const T* values,
                                       std::size_t columnStride,
                                       float* outbuf) {
        processBlocks4x8<TFVec>(inputIndicesStart,
                                inputIndicesEndAlignedTo8,
                                inputIndicesEnd,
                                inputs,
                                values,
                                columnStride,
                                outbuf);
    }
};

template<typename TFVec, typename T>
struct BlockProcessors<TFVec, T, true> {

    template<typename TStride>
    static RL5_NOINLINE void blocks8x4(const std::uint16_t* inputIndicesStart,
                                       const std::uint16_t* inputIndicesEndAlignedTo4,
                                       const std::uint16_t* inputIndicesEnd,
                                       const float* inputs,
                                       const T* values,
                                       TStride columnStride,
                                       float* outbuf) {
        processBlocks8x4<TFVec>(inputIndicesStart,
                                inputIndicesEndAlignedTo4,
                                inputIndicesEnd,
                                inputs,
                                values,
                                columnStride,
                                outbuf);
    }

    static RL5_NOINLINE void blocks4x8(const std::uint16_t* inputIndicesStart,
                                       const std::uint16_t* inputIndicesEndAlignedTo8,
                                       const std::uint16_t* inputIndicesEnd,
                                       const float* inputs,
                                       const T* values,
                                       std::size_t columnStride,
                                       float* outbuf) {
        processBlocks4x8<TFVec>(inputIndicesStart,
                                inputIndicesEndAlignedTo8,
                                inputIndicesEnd,
                                inputs,
                                values,
                                columnStride,
                                outbuf);
    }
};

// A full block's 8x4 walk prefetching the weights WeightsPrefetchBytes ahead: the block walk runs it for a width with
// a distance and BlockProcessors as written for the rest, so those widths' objects stay byte-identical; a last block
// walks as written.
template<typename TFVec, typename T>
struct PrefetchingBlockProcessors {

    static FORCE_INLINE void blocks8x4(const std::uint16_t* inputIndicesStart,
                                       const std::uint16_t* inputIndicesEndAlignedTo4,
                                       const std::uint16_t* inputIndicesEnd,
                                       const float* inputs,
                                       const T* values,
                                       FullBlockStride<TFVec> /*unused*/,
                                       float* outbuf) {
        processBlocks8x4Prefetching<TFVec, T, WeightsPrefetchBytes<TFVec, T>::value>(inputIndicesStart,
                                                                                     inputIndicesEndAlignedTo4,
                                                                                     inputIndicesEnd,
                                                                                     inputs,
                                                                                     values,
                                                                                     outbuf);
    }
};

}  // namespace linear

}  // namespace rl5
