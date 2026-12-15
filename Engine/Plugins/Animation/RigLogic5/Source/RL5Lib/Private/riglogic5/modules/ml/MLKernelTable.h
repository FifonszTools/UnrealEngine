// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLKernels.h"
#include "riglogic5/modules/ml/MaskWeights.h"
#include "riglogic5/modules/ml/operations/Operations.h"
#include "riglogic5/modules/ml/operations/gather/Gather.h"
#include "riglogic5/modules/ml/operations/network/LaneTileKernel.h"
#include "riglogic5/modules/ml/operations/network/OneLaneKernel.h"
#include "riglogic5/modules/ml/operations/scatter/RotationScatter.h"
#include "riglogic5/modules/ml/operations/scatter/RowScatter.h"
#include "riglogic5/modules/ml/operations/weightedsum/WeightedSum.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Types.h>

#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace ml {

template<bool Tiles, typename T, typename TF512, typename TF256, typename TF128>
struct Tile {
    static MLKernels into(MLKernels kernels) {
        using Wide = WidestNativeVec<TF512, TF256, TF128>;
        using Narrow = TailVec<TF512, TF256, TF128>;
        kernels.evaluateNetworkLanes = &evaluateNetworkLanes<StoredWeights<T, TF128>, Wide, Narrow>;
        kernels.vectorWidth = static_cast<Lane>(Wide::size());
        kernels.narrowWidth = static_cast<Lane>(Narrow::size());
        return kernels;
    }
};

template<typename T, typename TF512, typename TF256, typename TF128>
struct Tile<false, T, TF512, TF256, TF128> {
    static MLKernels into(MLKernels kernels) {
        return kernels;
    }
};

// The six RL5_BUILD_WITH_*_ROTATION_ORDER toggles are the cases: the rotation scatter of `sequence` over the set's block,
// half (the 4-lane vector a one-lane flush composes the block's quaternions over), lane and narrow vectors and the
// flush of its held blocks, null for a sequence the build left out.
template<typename TBlock, typename THalf, typename TFVec, typename TNarrow>
MLKernels scatteringRotations(MLKernels kernels, tdm::rot_seq sequence) {
#ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xyz) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::xyz>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::xyz>;
    }
#endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xzy) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::xzy>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::xzy>;
    }
#endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yxz) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::yxz>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::yxz>;
    }
#endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yzx) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::yzx>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::yzx>;
    }
#endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zxy) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::zxy>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::zxy>;
    }
#endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zyx) {
        kernels.scatterRotations = &scatterRotations<TBlock, THalf, TFVec, TNarrow, tdm::rot_seq::zyx>;
        kernels.flushRotations = &flushRotations<TBlock, THalf, tdm::rot_seq::zyx>;
    }
#endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
#if !defined(RL5_BUILD_WITH_XYZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_XZY_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_ZYX_ROTATION_ORDER)
    RL5_UNUSED(sequence);
#endif
    return kernels;
}

// An instruction set's table over its three vector types (its ISAVectors) in the value type T; the tile where the set
// tiles.
template<typename T, typename TF512, typename TF256, typename TF128>
MLKernels kernelsWith(bool prefetch, tdm::rot_seq sequence) {
    using Wide = WidestNativeVec<TF512, TF256, TF128>;
    using Narrow = TailVec<TF512, TF256, TF128>;
    MLKernels kernels{};
    kernels.valueType = std::is_same<T, std::uint16_t>::value ? FloatingPointType::HalfFloat : FloatingPointType::Float;
    kernels.layOut = &layOut<T, TF128>;
    kernels.evaluateNetwork = &evaluateNetwork<T, TF128, TF256, 0ul>;
    kernels.evaluateNetworkContiguous = &evaluateNetworkContiguous<T, TF128, TF256, 0ul>;
    if (prefetch) {
        kernels.evaluateNetwork = &evaluateNetwork<T, TF128, TF256, NetworkPrefetchBytes<T, TF128, TF256>::value>;
        kernels.evaluateNetworkContiguous =
            &evaluateNetworkContiguous<T, TF128, TF256, NetworkPrefetchBytes<T, TF128, TF256>::value>;
    }
    kernels.maskWeights = &maskWeights<TF128>;
    kernels.gather = &gather<TF128>;
    kernels.scale = &scale<TF128>;
    kernels.accumulate = &accumulate<TF128>;
    kernels.scatterControls = &scatterControls<TF128>;
    kernels.scatterAdditive = &scatterAdditive<TF128>;
    kernels.evaluateOperations = &evaluateOperations<TF128>;
    kernels = scatteringRotations<TF256, TF128, Wide, Narrow>(kernels, sequence);
    kernels.rotationBlockWidth = static_cast<Lane>(TF256::size());
    kernels.scatterJoints = RoundsProducts<TF128>::value ? &scatterJoints<TF128> : nullptr;
    return Tile<LaneKernelTiles<TF512, TF256, TF128>::value, T, TF512, TF256, TF128>::into(kernels);
}

// A set's entry over all three of its vectors: half-float weights where the build and the features select them and
// the set loads them (the scalar vector loads floats alone, and a half-float request never resolves to the scalar set).
template<typename ISA, bool Halves = !IsScalarVec<typename ISA::TF128>::value>
struct ISAKernels {
    static MLKernels of(FloatingPointType type, bool prefetch, tdm::rot_seq sequence) {
#ifdef RL5_BUILD_WITH_HALF_FLOATS
        if (type == FloatingPointType::HalfFloat) {
            return with<std::uint16_t>(prefetch, sequence);
        }
#else
        RL5_UNUSED(type);
#endif  // RL5_BUILD_WITH_HALF_FLOATS
        return with<float>(prefetch, sequence);
    }

    // The entry of one storage, weights of type T.
    template<typename T>
    static MLKernels with(bool prefetch, tdm::rot_seq sequence) {
        return kernelsWith<T, typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>(prefetch, sequence);
    }
};

template<typename ISA>
struct ISAKernels<ISA, false> {
    static MLKernels of(FloatingPointType /*unused*/, bool prefetch, tdm::rot_seq sequence) {
        return kernelsWith<float, typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>(prefetch, sequence);
    }
};

}  // namespace ml

}  // namespace rl5
