// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/BlockProcessors.h"
#include "riglogic5/modules/joints/linear/InterleavedBlock.h"
#include "riglogic5/modules/joints/linear/InterleavedBlockProcessors.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace linear {

// A full block's 8x4 walk over every column of the group.
template<typename TFVec, typename T, typename TProcessors>
struct DenseFullBlock {
    const std::uint16_t* inputIndices;
    const std::uint16_t* inputIndicesEndAlignedTo4;
    const std::uint16_t* inputIndicesEndAlignedTo8;
    const std::uint16_t* inputIndicesEnd;
    const float* inputs;

    FORCE_INLINE void operator()(const T* values, float* outbuf) const {
        TProcessors::blocks8x4(inputIndices,
                               inputIndicesEndAlignedTo4,
                               inputIndicesEnd,
                               inputs,
                               values,
                               FullBlockStride<TFVec>{},
                               outbuf);
    }

    // The interleaved block, its half block summed in the full block's order, its rows from outbuf's third vector on.
    FORCE_INLINE void interleaved(const T* values, std::size_t halfStride, float* outbuf, std::true_type /*unused*/) const {
        const InterleavedBlock<T, FullBlockStride<TFVec>> block{values, {}, halfStride, numColumns()};
        HalfBlockBehind<TFVec, T> half{block};
        processInterleavedBlocks8x4<TFVec>(inputIndices, inputIndicesEndAlignedTo4, inputIndicesEnd, inputs, block, half, outbuf);
    }

    // The interleaved block, its half block summed in the 4x8 order.
    FORCE_INLINE void interleaved(const T* values, std::size_t halfStride, float* outbuf, std::false_type /*unused*/) const {
        const InterleavedBlock<T, FullBlockStride<TFVec>> block{values, {}, halfStride, numColumns()};
        NoHalfBlock<TFVec, T> none;
        processInterleavedBlocks8x4<TFVec>(inputIndices, inputIndicesEndAlignedTo4, inputIndicesEnd, inputs, block, none, outbuf);
        processInterleavedHalfBlock4x8<TFVec>(inputIndices,
                                              inputIndicesEndAlignedTo8,
                                              inputIndicesEnd,
                                              inputs,
                                              block,
                                              outbuf + 2ul * TFVec::size());
    }

    FORCE_INLINE std::uint32_t numColumns() const {
        return static_cast<std::uint32_t>(inputIndicesEnd - inputIndices);
    }
};

// The group's last full block and the half block laid behind its columns, walked by `walk` in the order of the set's
// walks (`rides`, the tag a walk's interleaved overloads on beside its three values: the full block's 8x4 order, else
// the 4x8 one), the rows of both written.
template<typename TFVec, typename T, typename TWalk, bool Rides>
static FORCE_INLINE void rideHalfBlock(std::integral_constant<bool, Rides> rides,
                                       const TWalk& walk,
                                       const T* values,
                                       std::size_t lastBlockStride,
                                       const std::uint16_t* outputIndices,
                                       float* outputs) {
    alignas(TFVec::alignment()) float outbuf[3ul * TFVec::size()];
    walk.interleaved(values, lastBlockStride, static_cast<float*>(outbuf), rides);
    // The full block's rows to the block height, a constant, as its walk alone writes them, then the half block's.
    constexpr std::size_t fullBlockHeight = 2ul * TFVec::size();
    for (std::size_t i = 0ul; i < fullBlockHeight; ++i) {
        outputs[outputIndices[i]] = outbuf[i];
    }
    for (std::size_t i = fullBlockHeight; i < fullBlockHeight + lastBlockStride; ++i) {
        outputs[outputIndices[i]] = outbuf[i];
    }
}

/*
 * Orchestrate the execution of the needed block processors for a given joint group
 *
 * The group's values lie block after block, each block column-major: block b holds its blockHeight
 * rows of every column, column c's rows contiguous; a half block behind the last full block lies behind each four of
 * that block's columns (layOutBlocks). Under the 8-lane vector a group of 19 rows x 5 columns at block
 * height 16 (`region`: columns 5 / 4 / 0, rows 19 / 16 / 16) is one full block and a half block of 3 rows, laid as
 * one interleaved block (the full rows walk at their height, the half rows at theirs, a run-time stride):
 *
 *   values  chunk 0 (cols 0-3)  col 0: r0 .. r15 | ... | col 3: r0 .. r15 | col 0: r16 r17 r18 | ... | col 3: r16 r17 r18
 *           chunk 1 (col 4)     col 4: r0 .. r15 | col 4: r16 r17 r18                                     95 floats
 *
 *   one iteration over chunk 0, then column 4 as the 8x1 remainder
 *     in_c    = broadcast(inputs[columnIndices[c]])                 the column's control
 *     sum1   += (r0 .. r7 of c) * in_c                              two vectors per column,
 *     sum2   += (r8 .. r15 of c) * in_c                             the 8x4 iteration's into sum1 .. sum8
 *     half   += (8 weights from column c's r16) * in_c              into the half block's four, one unaligned vector
 *                                                                   whose last five lanes are the next columns' (past
 *                                                                   column 4: the next group's or the storage's slack)
 *     outbuf[0 .. 18] -> outputs[rowIndices[0 .. 18]]              lanes 19-23 are past the column, dropped
 *
 * That is the walk of a set whose walks sum a half block behind a full block in the block's order (`Rides`); under one
 * that does not, the half rows walk in the 4x8 order after the full rows. A last block over half the block height
 * walks blocks8x4 at its column stride, its lanes past its rows dropped; a half block with no full block ahead of it,
 * blocks4x8.
 */
template<typename TFVec, typename T, bool Prefetch, bool Rides>
static FORCE_INLINE void processJointGroupBlocks(const GroupView& jointGroup,
                                                 const std::uint16_t* columnIndices,
                                                 const std::uint16_t* rowIndices,
                                                 const float* inputs,
                                                 float* outputs) {
    using Processors = typename std::conditional<(Prefetch && (WeightsPrefetchBytes<TFVec, T>::value != 0ul)),
                                                 PrefetchingBlockProcessors<TFVec, T>,
                                                 BlockProcessors<TFVec, T>>::type;
    const T* values = static_cast<const T*>(jointGroup.values);
    const Region& region = jointGroup.region;
    const std::uint16_t* const inputIndices = columnIndices;
    const std::uint16_t* const inputIndicesEnd = inputIndices + region.columns.size;
    const std::uint16_t* const inputIndicesEndAlignedTo4 = inputIndices + region.columns.sizeAlignedTo4;
    const std::uint16_t* const inputIndicesEndAlignedTo8 = inputIndices + region.columns.sizeAlignedTo8;
    const std::uint16_t* outputIndices = rowIndices;
    const std::uint16_t* const outputIndicesEnd = outputIndices + region.rows.size;
    const std::uint16_t* const outputIndicesEndPaddedToLastFullBlock = outputIndices + region.rows.sizePaddedToLastFullBlock;
    const std::uint16_t* const outputIndicesEndPaddedToSecondLastFullBlock =
        outputIndices + region.rows.sizePaddedToSecondLastFullBlock;
    constexpr std::size_t halfBlockHeight = TFVec::size();
    constexpr std::size_t fullBlockHeight = 2ul * TFVec::size();
    const std::size_t fullBlockSize = jointGroup.region.columns.size * fullBlockHeight;
    const std::size_t lastBlockStride = lastBlockStrideOf(region.rows.size, fullBlockHeight, kLinearPadTo);
    const bool halfBlockBehind = laysInterleavedBlock(region);
    const std::uint16_t* const outputIndicesEndOfTwoVectorBlocks =
        halfBlockBehind ? (outputIndicesEndPaddedToSecondLastFullBlock - fullBlockHeight)
                        : outputIndicesEndPaddedToSecondLastFullBlock;
    const DenseFullBlock<TFVec, T, Processors> walk{inputIndices,
                                                    inputIndicesEndAlignedTo4,
                                                    inputIndicesEndAlignedTo8,
                                                    inputIndicesEnd,
                                                    inputs};
    // Process portion of matrix that's partitionable into 8x4 blocks
    for (; outputIndices < outputIndicesEndOfTwoVectorBlocks; outputIndices += fullBlockHeight, values += fullBlockSize) {
        alignas(TFVec::alignment()) float outbuf[fullBlockHeight];
        walk(values, static_cast<float*>(outbuf));
        for (std::size_t i = 0ul; i < fullBlockHeight; ++i) {
            outputs[outputIndices[i]] = outbuf[i];
        }
    }
    if (halfBlockBehind) {
        rideHalfBlock<TFVec, T>(std::integral_constant<bool, Rides>{}, walk, values, lastBlockStride, outputIndices, outputs);
    } else if (outputIndices < outputIndicesEndPaddedToLastFullBlock) {
        // The last block over more than half the block height: its lanes past its rows, read past its columns, dropped
        alignas(TFVec::alignment()) float outbuf[fullBlockHeight];
        BlockProcessors<TFVec, T>::blocks8x4(inputIndices,
                                             inputIndicesEndAlignedTo4,
                                             inputIndicesEnd,
                                             inputs,
                                             values,
                                             lastBlockStride,
                                             static_cast<float*>(outbuf));
        for (std::size_t i = 0ul; i < (region.rows.size % fullBlockHeight); ++i) {
            outputs[outputIndices[i]] = outbuf[i];
        }
    } else if (outputIndices < outputIndicesEnd) {
        // Process vertical remainder portion of matrix that's partitionable into 4x8 blocks
        alignas(TFVec::alignment()) float outbuf[halfBlockHeight];
        BlockProcessors<TFVec, T>::blocks4x8(inputIndices,
                                             inputIndicesEndAlignedTo8,
                                             inputIndicesEnd,
                                             inputs,
                                             values,
                                             lastBlockStride,
                                             static_cast<float*>(outbuf));
        // The lanes past the rows, read past the block's columns, dropped
        auto maskOffStart = static_cast<std::size_t>(outputIndicesEnd - outputIndices);
        for (std::size_t i = 0; i < maskOffStart; ++i) {
            outputs[outputIndices[i]] = outbuf[i];
        }
    }
}

// The block walk at the group's block height, twice the lanes of one of the instruction set's vectors (widest first):
// every height the set lays is one of theirs, so the narrowest is taken untested.
template<typename T, bool Prefetch, bool Rides, typename TFVec>
static FORCE_INLINE void walkBlocks(const GroupView& jointGroup,
                                    const std::uint16_t* columnIndices,
                                    const std::uint16_t* rowIndices,
                                    const float* inputs,
                                    float* outputs) {
    processJointGroupBlocks<TFVec, T, Prefetch, Rides>(jointGroup, columnIndices, rowIndices, inputs, outputs);
}

template<typename T, bool Prefetch, bool Rides, typename TFVec, typename TFNext, typename... TFRest>
static FORCE_INLINE void walkBlocks(const GroupView& jointGroup,
                                    const std::uint16_t* columnIndices,
                                    const std::uint16_t* rowIndices,
                                    const float* inputs,
                                    float* outputs) {
    if (jointGroup.blockHeight == 2u * static_cast<std::uint32_t>(TFVec::size())) {
        processJointGroupBlocks<TFVec, T, Prefetch, Rides>(jointGroup, columnIndices, rowIndices, inputs, outputs);
    } else {
        walkBlocks<T, Prefetch, Rides, TFNext, TFRest...>(jointGroup, columnIndices, rowIndices, inputs, outputs);
    }
}

// One lane's delta-matrix product over a Linear group: `inputs[columnIndices[c]]` times the group's
// values into `outputs[rowIndices[r]]`, then the rotation adapter over the outputs in the pair's layout (`Dense`).
template<typename T, class TRotation, bool Prefetch, bool Rides, bool Dense, typename... TFVecs>
void evaluateOneLane(const GroupView& jointGroup,
                     const std::uint16_t* columnIndices,
                     const std::uint16_t* rowIndices,
                     const JointConversion& conversion,
                     const float* inputs,
                     float* outputs) {
    walkBlocks<T, Prefetch, Rides, TFVecs...>(jointGroup, columnIndices, rowIndices, inputs, outputs);
    TRotation::template convert<Dense>(jointGroup, rowIndices, conversion, outputs);
}

}  // namespace linear

}  // namespace rl5
