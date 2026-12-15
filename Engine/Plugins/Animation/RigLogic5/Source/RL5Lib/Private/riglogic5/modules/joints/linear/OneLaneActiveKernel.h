// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/BlockProcessors.h"
#include "riglogic5/modules/joints/linear/InterleavedBlock.h"
#include "riglogic5/modules/joints/linear/InterleavedBlockProcessors.h"
#include "riglogic5/modules/joints/linear/OneLaneKernel.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace linear {

/*
 * The active-columns walk: the same blocks over the group's nonzero columns alone
 *
 * A column whose input is exactly zero adds exactly zero to the accumulators it feeds, and no
 * accumulator ever holds a negative zero (each starts at +0 and +0 + -0 is +0; under Fast a fused
 * product below 2^-150 leaves -0, which a zero-input column's +0 product restores in the dense walk
 * alone, so the walks then differ in the sign of an exactly zero row, one value), so leaving such
 * columns out changes no bit of the result as long as every remaining column lands in the
 * accumulator the dense walk gives it, in the dense order. The dense 8x4 walk gives column c the
 * accumulator pair c % 4 up to the 4-aligned end and pair 0 past it; the 4x8 walk gives it
 * accumulator c % 8 up to the 8-aligned end and accumulator 0 past it; `columns` is ascending, so
 * each accumulator sees its columns in the dense order. A column's vectors start c column
 * strides from the block's start, the block's stride its rows a column. The identity rests on two more facts:
 * the weights are finite (a fragment RigLogic compiles has passed dna3algo::validate, whose
 * NonFiniteValue issue is an Error by default), so an omitted zero-input column's products are
 * +0 or -0 and not NaN; and the multiply-add here is the dense walk's wherever the compiler contracts
 * that in full (accumulate; LinearOneLaneKernelTest.ActiveColumnsStoreTheDenseWalksBits pins the bits
 * per build and model).
 *
 *  [ 0 T 0 0 0 X 0 Z x x x ] Input Vector      columns = { 1, 5, 7 }
 *
 *    0 1 2 3 4 5 6 7 8 9 0
 *  0 . C . . . K . O . . .  |  T * C + X * K + Z * O   (pair 1, pair 1, pair 3: as the dense walk sums them)
 *  4 . D . . . L . P . . .  |  T * D + X * L + Z * P
 *
 */
template<typename TFVec, typename T, typename TColumns, typename THalf>
static FORCE_INLINE void activeBlocks8x4(const std::uint16_t* columns,
                                         std::uint32_t numColumns,
                                         std::uint32_t alignedTo4,
                                         const std::uint16_t* inputIndices,
                                         const float* inputs,
                                         const TColumns& block,
                                         THalf& half,
                                         float* outbuf) {
    const typename TColumns::Load load{};
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    for (std::uint32_t i = 0u; i < numColumns; ++i) {
        const std::uint32_t column = columns[i];
        const TFVec inputVec{inputs[inputIndices[column]]};
        const T* at = block.at(column);
        const TFVec blk1 = loadWeights<TFVec>(at, load);
        const TFVec blk2 = loadWeights<TFVec>(at + TFVec::size(), load);
        switch ((column < alignedTo4) ? (column & 3u) : 0u) {
        case 0u:
            accumulate(sum1, blk1, inputVec);
            accumulate(sum2, blk2, inputVec);
            half.template accumulateListed<0u>(column, inputVec);
            break;
        case 1u:
            accumulate(sum3, blk1, inputVec);
            accumulate(sum4, blk2, inputVec);
            half.template accumulateListed<1u>(column, inputVec);
            break;
        case 2u:
            accumulate(sum5, blk1, inputVec);
            accumulate(sum6, blk2, inputVec);
            half.template accumulateListed<2u>(column, inputVec);
            break;
        default:
            accumulate(sum7, blk1, inputVec);
            accumulate(sum8, blk2, inputVec);
            half.template accumulateListed<3u>(column, inputVec);
            break;
        }
    }
    sum1 += sum3;
    sum2 += sum4;
    sum5 += sum7;
    sum6 += sum8;
    sum1 += sum5;
    sum2 += sum6;
    sum1.alignedStore(outbuf);
    sum2.alignedStore(outbuf + TFVec::size());
    half.store(outbuf + 2ul * TFVec::size());
}

template<typename TFVec, typename T, typename TColumns>
static FORCE_INLINE void activeBlocks4x8(const std::uint16_t* columns,
                                         std::uint32_t numColumns,
                                         std::uint32_t alignedTo8,
                                         const std::uint16_t* inputIndices,
                                         const float* inputs,
                                         const TColumns& block,
                                         float* outbuf) {
    const typename TColumns::Load load{};
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    for (std::uint32_t i = 0u; i < numColumns; ++i) {
        const std::uint32_t column = columns[i];
        const TFVec inputVec{inputs[inputIndices[column]]};
        const TFVec blk = loadWeights<TFVec>(block.at(column), load);
        switch ((column < alignedTo8) ? (column & 7u) : 0u) {
        case 0u:
            accumulate(sum1, blk, inputVec);
            break;
        case 1u:
            accumulate(sum2, blk, inputVec);
            break;
        case 2u:
            accumulate(sum3, blk, inputVec);
            break;
        case 3u:
            accumulate(sum4, blk, inputVec);
            break;
        case 4u:
            accumulate(sum5, blk, inputVec);
            break;
        case 5u:
            accumulate(sum6, blk, inputVec);
            break;
        case 6u:
            accumulate(sum7, blk, inputVec);
            break;
        default:
            accumulate(sum8, blk, inputVec);
            break;
        }
    }
    sum1 += sum2;
    sum3 += sum4;
    sum5 += sum6;
    sum7 += sum8;
    sum1 += sum3;
    sum5 += sum7;
    sum1 += sum5;
    sum1.alignedStore(outbuf);
}

// The active block processors as BlockProcessors: inlined for the native vectors, out of line for the
// synthesized widths.
template<typename TFVec, typename T, bool IsSynthesized = IsSynthesizedWidth<TFVec>::value>
struct ActiveBlockProcessors {

    template<typename TColumns, typename THalf>
    static FORCE_INLINE void blocks8x4(const std::uint16_t* columns,
                                       std::uint32_t numColumns,
                                       std::uint32_t alignedTo4,
                                       const std::uint16_t* inputIndices,
                                       const float* inputs,
                                       const TColumns& block,
                                       THalf& half,
                                       float* outbuf) {
        activeBlocks8x4<TFVec, T>(columns, numColumns, alignedTo4, inputIndices, inputs, block, half, outbuf);
    }

    template<typename TColumns>
    static FORCE_INLINE void blocks4x8(const std::uint16_t* columns,
                                       std::uint32_t numColumns,
                                       std::uint32_t alignedTo8,
                                       const std::uint16_t* inputIndices,
                                       const float* inputs,
                                       const TColumns& block,
                                       float* outbuf) {
        activeBlocks4x8<TFVec, T>(columns, numColumns, alignedTo8, inputIndices, inputs, block, outbuf);
    }
};

template<typename TFVec, typename T>
struct ActiveBlockProcessors<TFVec, T, true> {

    template<typename TColumns, typename THalf>
    static RL5_NOINLINE void blocks8x4(const std::uint16_t* columns,
                                       std::uint32_t numColumns,
                                       std::uint32_t alignedTo4,
                                       const std::uint16_t* inputIndices,
                                       const float* inputs,
                                       const TColumns& block,
                                       THalf& half,
                                       float* outbuf) {
        activeBlocks8x4<TFVec, T>(columns, numColumns, alignedTo4, inputIndices, inputs, block, half, outbuf);
    }

    template<typename TColumns>
    static RL5_NOINLINE void blocks4x8(const std::uint16_t* columns,
                                       std::uint32_t numColumns,
                                       std::uint32_t alignedTo8,
                                       const std::uint16_t* inputIndices,
                                       const float* inputs,
                                       const TColumns& block,
                                       float* outbuf) {
        activeBlocks4x8<TFVec, T>(columns, numColumns, alignedTo8, inputIndices, inputs, block, outbuf);
    }
};

// A full block's 8x4 walk over the group's listed columns; the interleaved block's in the order of the set's walks.
template<typename TFVec, typename T>
struct ActiveFullBlock {
    const std::uint16_t* columns;
    std::uint32_t numColumns;
    AlignedColumns groupColumns;
    const std::uint16_t* inputIndices;
    const float* inputs;

    FORCE_INLINE void operator()(const T* values, float* outbuf) const {
        NoHalfBlock<TFVec, T> none;
        ActiveBlockProcessors<TFVec, T>::blocks8x4(columns,
                                                   numColumns,
                                                   groupColumns.sizeAlignedTo4,
                                                   inputIndices,
                                                   inputs,
                                                   StridedColumns<T, FullBlockStride<TFVec>>{values, {}},
                                                   none,
                                                   outbuf);
    }

    // The half block as the full block's third vector.
    FORCE_INLINE void interleaved(const T* values, std::size_t halfStride, float* outbuf, std::true_type /*unused*/) const {
        HalfBlockBehind<TFVec, T> half{InterleavedBlock<T, FullBlockStride<TFVec>>{values, {}, halfStride, groupColumns.size}};
        ActiveBlockProcessors<TFVec, T>::blocks8x4(columns,
                                                   numColumns,
                                                   groupColumns.sizeAlignedTo4,
                                                   inputIndices,
                                                   inputs,
                                                   InterleavedFullColumns<TFVec, T>{half.block},
                                                   half,
                                                   outbuf);
    }

    // The half block in the 4x8 order after the full block.
    FORCE_INLINE void interleaved(const T* values, std::size_t halfStride, float* outbuf, std::false_type /*unused*/) const {
        const InterleavedBlock<T, FullBlockStride<TFVec>> block{values, {}, halfStride, groupColumns.size};
        NoHalfBlock<TFVec, T> none;
        ActiveBlockProcessors<TFVec, T>::blocks8x4(columns,
                                                   numColumns,
                                                   groupColumns.sizeAlignedTo4,
                                                   inputIndices,
                                                   inputs,
                                                   InterleavedFullColumns<TFVec, T>{block},
                                                   none,
                                                   outbuf);
        ActiveBlockProcessors<TFVec, T>::blocks4x8(columns,
                                                   numColumns,
                                                   groupColumns.sizeAlignedTo8,
                                                   inputIndices,
                                                   inputs,
                                                   InterleavedHalfColumns<TFVec, T>{block},
                                                   outbuf + 2ul * TFVec::size());
    }
};

// processJointGroupBlocks over the group's nonzero columns (`columns`, ascending, `numColumns` of them, at least one).
// Out of line: inlined into evaluateOneLaneActive, its registers were saved for every group of a frame, the groups with
// no listed column too (callgrind, gcc 11, a neutral frame of rig46113e under SSE: 292 instructions over the walk with
// no ride inlined, 1,030 under it out of line).
template<typename TFVec, typename T, bool Rides>
static RL5_NOINLINE void processJointGroupBlocksActive(const GroupView& jointGroup,
                                                       const std::uint16_t* columnIndices,
                                                       const std::uint16_t* rowIndices,
                                                       const std::uint16_t* columns,
                                                       std::uint32_t numColumns,
                                                       const float* inputs,
                                                       float* outputs) {
    const Region& region = jointGroup.region;
    const T* values = static_cast<const T*>(jointGroup.values);
    const std::uint16_t* const inputIndices = columnIndices;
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
    const ActiveFullBlock<TFVec, T> walk{columns, numColumns, region.columns, inputIndices, inputs};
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
        alignas(TFVec::alignment()) float outbuf[fullBlockHeight];
        NoHalfBlock<TFVec, T> none;
        ActiveBlockProcessors<TFVec, T>::blocks8x4(columns,
                                                   numColumns,
                                                   region.columns.sizeAlignedTo4,
                                                   inputIndices,
                                                   inputs,
                                                   StridedColumns<T, std::size_t>{values, lastBlockStride},
                                                   none,
                                                   static_cast<float*>(outbuf));
        for (std::size_t i = 0ul; i < (region.rows.size % fullBlockHeight); ++i) {
            outputs[outputIndices[i]] = outbuf[i];
        }
    } else if (outputIndices < outputIndicesEnd) {
        alignas(TFVec::alignment()) float outbuf[halfBlockHeight];
        ActiveBlockProcessors<TFVec, T>::blocks4x8(columns,
                                                   numColumns,
                                                   region.columns.sizeAlignedTo8,
                                                   inputIndices,
                                                   inputs,
                                                   StridedColumns<T, std::size_t>{values, lastBlockStride},
                                                   static_cast<float*>(outbuf));
        const auto maskOffStart = static_cast<std::size_t>(outputIndicesEnd - outputIndices);
        for (std::size_t i = 0; i < maskOffStart; ++i) {
            outputs[outputIndices[i]] = outbuf[i];
        }
    }
}

template<typename T, bool Rides, typename TFVec>
static FORCE_INLINE void walkBlocksActive(const GroupView& jointGroup,
                                          const std::uint16_t* columnIndices,
                                          const std::uint16_t* rowIndices,
                                          const std::uint16_t* columns,
                                          std::uint32_t numColumns,
                                          const float* inputs,
                                          float* outputs) {
    processJointGroupBlocksActive<TFVec, T, Rides>(jointGroup, columnIndices, rowIndices, columns, numColumns, inputs, outputs);
}

template<typename T, bool Rides, typename TFVec, typename TFNext, typename... TFRest>
static FORCE_INLINE void walkBlocksActive(const GroupView& jointGroup,
                                          const std::uint16_t* columnIndices,
                                          const std::uint16_t* rowIndices,
                                          const std::uint16_t* columns,
                                          std::uint32_t numColumns,
                                          const float* inputs,
                                          float* outputs) {
    if (jointGroup.blockHeight == 2u * static_cast<std::uint32_t>(TFVec::size())) {
        processJointGroupBlocksActive<TFVec, T, Rides>(jointGroup,
                                                       columnIndices,
                                                       rowIndices,
                                                       columns,
                                                       numColumns,
                                                       inputs,
                                                       outputs);
    } else {
        walkBlocksActive<T, Rides, TFNext, TFRest...>(jointGroup,
                                                      columnIndices,
                                                      rowIndices,
                                                      columns,
                                                      numColumns,
                                                      inputs,
                                                      outputs);
    }
}

// evaluateOneLane over the group's nonzero columns alone: `columns` ascending, every column not listed
// reading a zero input; bit-identical to evaluateOneLane over the same inputs.
template<typename T, class TRotation, bool Rides, bool Dense, typename... TFVecs>
void evaluateOneLaneActive(const GroupView& jointGroup,
                           const std::uint16_t* columnIndices,
                           const std::uint16_t* rowIndices,
                           const JointConversion& conversion,
                           const std::uint16_t* columns,
                           std::uint32_t numColumns,
                           const float* inputs,
                           float* outputs) {
    // A group with no listed column writes its zeros ahead of the walk, which then sets up nothing for it, eight rows a
    // step of a constant length: a row a step, gcc 11 held `outputs` on the stack and reloaded it for every row under
    // AVX (callgrind, a neutral frame of rig46113e: 1,744 instructions over the walk with the zeros inside it).
    if (numColumns == 0u) {
        constexpr std::ptrdiff_t zerosAStep = 8;
        const std::uint16_t* row = rowIndices;
        const std::uint16_t* const rowsEnd = rowIndices + jointGroup.region.rows.size;
        for (; (rowsEnd - row) >= zerosAStep; row += zerosAStep) {
            for (std::ptrdiff_t i = 0; i < zerosAStep; ++i) {
                outputs[row[i]] = 0.0f;
            }
        }
        for (; row != rowsEnd; ++row) {
            outputs[*row] = 0.0f;
        }
        TRotation::template convertZeros<Dense>(jointGroup, rowIndices, conversion, outputs);
        return;
    }
    walkBlocksActive<T, Rides, TFVecs...>(jointGroup, columnIndices, rowIndices, columns, numColumns, inputs, outputs);
    TRotation::template convert<Dense>(jointGroup, rowIndices, conversion, outputs);
}

}  // namespace linear

}  // namespace rl5
