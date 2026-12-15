// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/linear/BlockProcessors.h"
#include "riglogic5/modules/joints/linear/InterleavedBlock.h"
#include "riglogic5/modules/joints/linear/LaneTileKernel.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace linear {

// A full block's 8x4 walk with no third vector.
template<typename TFVec, typename T>
struct NoHalfBlock {
    template<std::uint32_t Residue>
    FORCE_INLINE void accumulateChunk(const T* /*unused*/, const TFVec& /*unused*/) {
    }

    FORCE_INLINE void accumulate1(const T* /*unused*/, const TFVec& /*unused*/) {
    }

    template<std::uint32_t Residue>
    FORCE_INLINE void accumulateListed(std::uint32_t /*unused*/, const TFVec& /*unused*/) {
    }

    FORCE_INLINE void store(float* /*unused*/) {
    }
};

// The load of a full column of the interleaved block: aligned where four half columns keep every chunk on a vector
// whatever the half block's rows, unaligned otherwise (the stride's value is not read).
template<typename TFVec, typename T>
using InterleavedFullLoad =
    typename std::conditional<((4ul * sizeof(T)) % TFVec::alignment()) == 0ul, FullBlockStride<TFVec>, std::size_t>::type;

// A block's columns read one at a time by the listed walk: `at(c)` is column c's first row, `Load` its loads' form.
template<typename T, typename TStride>
struct StridedColumns {
    using Load = TStride;
    const T* values;
    TStride stride;

    FORCE_INLINE const T* at(std::uint32_t column) const {
        return values + static_cast<std::size_t>(column) * static_cast<std::size_t>(stride);
    }
};

template<typename TFVec, typename T>
struct InterleavedFullColumns {
    using Load = InterleavedFullLoad<TFVec, T>;
    InterleavedBlock<T, FullBlockStride<TFVec>> block;

    FORCE_INLINE const T* at(std::uint32_t column) const {
        return block.full(column);
    }
};

template<typename TFVec, typename T>
struct InterleavedHalfColumns {
    using Load = std::size_t;
    InterleavedBlock<T, FullBlockStride<TFVec>> block;

    FORCE_INLINE const T* at(std::uint32_t column) const {
        return block.half(column);
    }
};

// The half block of the interleaved block as the 8x4 walks' third vector, summed in the full block's order: a column
// lands in the accumulator of its residue of four up to the 4-aligned end and in the first past it, the reduction is
// the block's. The dense walk hands it each column of a chunk (accumulateChunk) and each past the 4-aligned end
// (accumulate1), the listed walk a column (accumulateListed).
template<typename TFVec, typename T>
struct HalfBlockBehind {
    InterleavedBlock<T, FullBlockStride<TFVec>> block;
    TFVec sum1;
    TFVec sum2;
    TFVec sum3;
    TFVec sum4;

    explicit HalfBlockBehind(const InterleavedBlock<T, FullBlockStride<TFVec>>& interleaved) :
        block{interleaved},
        sum1{},
        sum2{},
        sum3{},
        sum4{} {
    }

    template<std::uint32_t Residue>
    FORCE_INLINE TFVec& sumOf() {
        return (Residue == 0u) ? sum1 : ((Residue == 1u) ? sum2 : ((Residue == 2u) ? sum3 : sum4));
    }

    // The column of residue `Residue` of the chunk whose half rows start at `at`.
    template<std::uint32_t Residue>
    FORCE_INLINE void accumulateChunk(const T* at, const TFVec& inputVec) {
        sumOf<Residue>() += (loadWeights<TFVec>(at + block.halfStride * Residue, block.halfStride) * inputVec);
    }

    FORCE_INLINE void accumulate1(const T* at, const TFVec& inputVec) {
        accumulate(sum1, loadWeights<TFVec>(at, block.halfStride), inputVec);
    }

    template<std::uint32_t Residue>
    FORCE_INLINE void accumulateListed(std::uint32_t column, const TFVec& inputVec) {
        accumulate(sumOf<Residue>(), loadWeights<TFVec>(block.half(column), block.halfStride), inputVec);
    }

    FORCE_INLINE void store(float* outbuf) {
        sum1 += sum2;
        sum3 += sum4;
        sum1 += sum3;
        sum1.alignedStore(outbuf);
    }
};

// The interleaved block's full rows in processBlocks8x4's order, a chunk an iteration, and `half` handed each column
// (HalfBlockBehind, or NoHalfBlock): one ascending stream, each column's control broadcast once for both blocks. A column's
// half product goes ahead of its two full ones: its last product is then a full one, whose load, aligned for float weights
// in 4-lane vectors, a two-operand encoding folds into the multiply over the broadcast, and one broadcast is live at a time
// (four live at once spill one of the twelve accumulators under gcc 11's SSE without VEX). Its seven parameters
// are processBlocks8x4's: a force-inlined kernel of that family takes them as they are, no parameter object.
template<typename TFVec, typename T, typename THalf>
static FORCE_INLINE void processInterleavedBlocks8x4(const std::uint16_t* inputIndicesStart,
                                                     const std::uint16_t* inputIndicesEndAlignedTo4,
                                                     const std::uint16_t* inputIndicesEnd,
                                                     const float* inputs,
                                                     const InterleavedBlock<T, FullBlockStride<TFVec>>& block,
                                                     THalf& half,
                                                     float* outbuf) {
    constexpr std::size_t fullBlockHeight = 2ul * TFVec::size();
    const InterleavedFullLoad<TFVec, T> load{};
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    const std::size_t chunk = block.chunkStride();
    const T* values = block.values;
    const std::uint16_t* inputIndices = inputIndicesStart;
    for (; inputIndices < inputIndicesEndAlignedTo4; inputIndices += 4ul, values += chunk) {
        const T* const halfChunk = values + fullBlockHeight * 4ul;
        const TFVec inputVec1{inputs[inputIndices[0]]};
        half.template accumulateChunk<0u>(halfChunk, inputVec1);
        sum1 += (loadWeights<TFVec>(values, load) * inputVec1);
        sum2 += (loadWeights<TFVec>(values + TFVec::size(), load) * inputVec1);
        const TFVec inputVec2{inputs[inputIndices[1]]};
        half.template accumulateChunk<1u>(halfChunk, inputVec2);
        sum3 += (loadWeights<TFVec>(values + fullBlockHeight, load) * inputVec2);
        sum4 += (loadWeights<TFVec>(values + fullBlockHeight + TFVec::size(), load) * inputVec2);
        const TFVec inputVec3{inputs[inputIndices[2]]};
        half.template accumulateChunk<2u>(halfChunk, inputVec3);
        sum5 += (loadWeights<TFVec>(values + fullBlockHeight * 2ul, load) * inputVec3);
        sum6 += (loadWeights<TFVec>(values + fullBlockHeight * 2ul + TFVec::size(), load) * inputVec3);
        const TFVec inputVec4{inputs[inputIndices[3]]};
        half.template accumulateChunk<3u>(halfChunk, inputVec4);
        sum7 += (loadWeights<TFVec>(values + fullBlockHeight * 3ul, load) * inputVec4);
        sum8 += (loadWeights<TFVec>(values + fullBlockHeight * 3ul + TFVec::size(), load) * inputVec4);
    }
    const T* halfAt = block.halfRowsOf(values, static_cast<std::size_t>(inputIndicesEnd - inputIndices));
    for (; inputIndices < inputIndicesEnd; ++inputIndices, values += fullBlockHeight, halfAt += block.halfStride) {
        const TFVec inputVec{inputs[*inputIndices]};
        half.accumulate1(halfAt, inputVec);
        accumulate(sum1, loadWeights<TFVec>(values, load), inputVec);
        accumulate(sum2, loadWeights<TFVec>(values + TFVec::size(), load), inputVec);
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

// The interleaved block's half rows in processBlocks4x8's order: two chunks an iteration, the columns past the
// 8-aligned end into the first accumulator.
template<typename TFVec, typename T>
static FORCE_INLINE void processInterleavedHalfBlock4x8(const std::uint16_t* inputIndicesStart,
                                                        const std::uint16_t* inputIndicesEndAlignedTo8,
                                                        const std::uint16_t* inputIndicesEnd,
                                                        const float* inputs,
                                                        const InterleavedBlock<T, FullBlockStride<TFVec>>& block,
                                                        float* outbuf) {
    const std::size_t stride = block.halfStride;
    const std::size_t chunk = block.chunkStride();
    TFVec sum1{};
    TFVec sum2{};
    TFVec sum3{};
    TFVec sum4{};
    TFVec sum5{};
    TFVec sum6{};
    TFVec sum7{};
    TFVec sum8{};
    const T* values = block.halfRowsOf(block.values, 4ul);
    const std::uint16_t* inputIndices = inputIndicesStart;
    for (; inputIndices < inputIndicesEndAlignedTo8; inputIndices += 8ul, values += 2ul * chunk) {
        const TFVec inputVec1{inputs[inputIndices[0]]};
        const TFVec inputVec2{inputs[inputIndices[1]]};
        const TFVec inputVec3{inputs[inputIndices[2]]};
        const TFVec inputVec4{inputs[inputIndices[3]]};
        const TFVec inputVec5{inputs[inputIndices[4]]};
        const TFVec inputVec6{inputs[inputIndices[5]]};
        const TFVec inputVec7{inputs[inputIndices[6]]};
        const TFVec inputVec8{inputs[inputIndices[7]]};
        const T* next = values + chunk;
        sum1 += (loadWeights<TFVec>(values, stride) * inputVec1);
        sum2 += (loadWeights<TFVec>(values + stride, stride) * inputVec2);
        sum3 += (loadWeights<TFVec>(values + stride * 2ul, stride) * inputVec3);
        sum4 += (loadWeights<TFVec>(values + stride * 3ul, stride) * inputVec4);
        sum5 += (loadWeights<TFVec>(next, stride) * inputVec5);
        sum6 += (loadWeights<TFVec>(next + stride, stride) * inputVec6);
        sum7 += (loadWeights<TFVec>(next + stride * 2ul, stride) * inputVec7);
        sum8 += (loadWeights<TFVec>(next + stride * 3ul, stride) * inputVec8);
    }
    for (; inputIndices < inputIndicesEnd; ++inputIndices) {
        const TFVec inputVec{inputs[*inputIndices]};
        const auto column = static_cast<std::uint32_t>(inputIndices - inputIndicesStart);
        accumulate(sum1, loadWeights<TFVec>(block.half(column), stride), inputVec);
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

}  // namespace linear

}  // namespace rl5
