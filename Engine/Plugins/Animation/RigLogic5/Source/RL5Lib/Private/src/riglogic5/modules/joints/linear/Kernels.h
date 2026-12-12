// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/Composition.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/LaneTileKernel.h"
#include "riglogic5/modules/joints/linear/Layout.h"
#include "riglogic5/modules/joints/linear/OneLaneActiveKernel.h"
#include "riglogic5/modules/joints/linear/OneLaneKernel.h"
#include "riglogic5/modules/joints/linear/RotationAdapter.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/Optimizer.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>

namespace rl5 {

namespace linear {

// The Linear family's kernels for one instruction set, arm, value type and rotation convention, chosen once at
// compile: `oneLane` over a dense row pair (the column slots or the gathered positions in, scratch rows out),
// `oneLaneActive` the same over the group's listed nonzero columns alone, `oneLaneDirect` and `oneLaneActiveDirect`
// both over the slots (each converted quad landing at its x slot, where a dense pair's quads lie 4 apart),
// `convertRotations` its adapter alone over a dense pair (the Euler triples a tiled lane left in the outputs), `compose`
// a lane's added rows and converted quads onto their Transform slots (the kernel's own arithmetic, over the set's
// narrowest vector), `lanes` the tile (null without one: SSE, the scalar set), `sumPairs` one lane's gathered inputs of
// the `numColumns` walked columns `columns` of a merging group each added its pair's second read (secondReadOf), inside
// the set's model; `columns` null for every pair, the group's last walked columns, summed in column order without a
// list to read back, `layOut` a group's row-major values into the block layout in the storage's value type, `walked`
// the heights the set's walks read, widest first, `numWalked` of them, the first `numTaller` of them taller than every
// height it lays, the rest the heights it lays, the layout's candidates (blockHeights). All null where the build lacks the
// rotation sequence's conversion.
struct Kernels {
    void (*oneLane)(const GroupView& group,
                    const std::uint16_t* columnIndices,
                    const std::uint16_t* rowIndices,
                    const JointConversion& conversion,
                    const float* inputs,
                    float* outputs);
    void (*oneLaneActive)(const GroupView& group,
                          const std::uint16_t* columnIndices,
                          const std::uint16_t* rowIndices,
                          const JointConversion& conversion,
                          const std::uint16_t* columns,
                          std::uint32_t numColumns,
                          const float* inputs,
                          float* outputs);
    void (*oneLaneDirect)(const GroupView& group,
                          const std::uint16_t* columnIndices,
                          const std::uint16_t* rowIndices,
                          const JointConversion& conversion,
                          const float* inputs,
                          float* outputs);
    void (*oneLaneActiveDirect)(const GroupView& group,
                                const std::uint16_t* columnIndices,
                                const std::uint16_t* rowIndices,
                                const JointConversion& conversion,
                                const std::uint16_t* columns,
                                std::uint32_t numColumns,
                                const float* inputs,
                                float* outputs);
    void (*convertRotations)(const GroupView& group,
                             const std::uint16_t* rowIndices,
                             const JointConversion& conversion,
                             float* outputs);
    void (*compose)(float* transforms,
                    const float* outputs,
                    const Slot* rowSlots,
                    const GroupView& group,
                    std::uint32_t numAdds,
                    std::uint32_t numQuads,
                    Lane lane,
                    Lane stride);
    void (*lanes)(const GroupView& group,
                  const std::uint16_t* columnIndices,
                  const LaneRows& rows,
                  const float* controls,
                  float* transforms,
                  float* scratch,
                  const float** columnInputs,
                  float* panel,
                  Lane panelStride,
                  Lane laneStride,
                  const TiledLanes& lanes,
                  bool exclusive,
                  std::uint32_t numMergedPairs);
    void (*sumPairs)(const JointGroup& group,
                     const float* controls,
                     const std::uint16_t* columns,
                     std::uint32_t numColumns,
                     float* inputs,
                     Lane lane,
                     Lane stride);
    void (*layOut)(ConstArrayView<float> rowMajor, Extent dimensions, std::uint32_t blockHeight, void* dest);
    const std::uint32_t* walked;
    std::uint32_t numWalked;
    std::uint32_t numTaller;
    Lane vectorWidth;
    Lane narrowWidth;

    ConstArrayView<std::uint32_t> blockHeights() const {
        return ConstArrayView<std::uint32_t>{walked + numTaller, numWalked - numTaller};
    }

    ConstArrayView<std::uint32_t> walkedHeights() const {
        return ConstArrayView<std::uint32_t>{walked, numWalked};
    }

    // The zeroed values a unit's values end with, compiled or restored alike: those of every height the set's walks take,
    // a function of the kernels alone, never of a unit's records, so a restore sizes it before it copies them.
    std::uint32_t slack() const {
        return slackOf(walkedHeights());
    }
};

// The instruction set's narrowest vector, the last of its list (widest first).
template<typename... TFVecs>
struct NarrowOf {
    using type = typename std::tuple_element<sizeof...(TFVecs) - 1ul, std::tuple<TFVecs...>>::type;
};

template<typename... TFVecs>
struct HeightsEncodable : std::true_type {};

template<typename TFVec, typename... TFRest>
struct HeightsEncodable<TFVec, TFRest...>
    : std::integral_constant<bool, encodableHeight(2ul * TFVec::size(), 256ul) && HeightsEncodable<TFRest...>::value> {};

template<typename... TFVecs>
struct BlockHeights {
    static_assert(HeightsEncodable<TFVecs...>::value, "every candidate height is a bit of the block layout's low byte");
    static const std::uint32_t values[sizeof...(TFVecs)];
};

template<typename... TFVecs>
const std::uint32_t BlockHeights<TFVecs...>::values[sizeof...(TFVecs)] = {2u * static_cast<std::uint32_t>(TFVecs::size())...};

// The heights a set walks: its block heights, behind the tallest walked one where that holds more than one pair of its
// widest vector (WalkedBlockPairs).
template<std::size_t Pairs, typename TFVec, typename... TFRest>
struct WalkedHeights {
    static_assert(encodableHeight(2ul * Pairs * TFVec::size(), 256ul), "every walked height is a bit of the low byte");
    static const std::uint32_t values[2ul + sizeof...(TFRest)];
};

template<std::size_t Pairs, typename TFVec, typename... TFRest>
const std::uint32_t WalkedHeights<Pairs, TFVec, TFRest...>::values[2ul + sizeof...(TFRest)] = {
    2u * static_cast<std::uint32_t>(Pairs * TFVec::size()),
    2u * static_cast<std::uint32_t>(TFVec::size()),
    2u * static_cast<std::uint32_t>(TFRest::size())...};

template<typename TFVec, typename... TFRest>
struct WalkedHeights<1ul, TFVec, TFRest...> : BlockHeights<TFVec, TFRest...> {};

// The tile's vectors over an instruction set's, widest first: the widest, and as the narrow tail the next vector
// where the widest is the 512-bit one (InstructionSets.h's TailVec rule), the widest itself otherwise; a
// set tiles the native 8- and 16-lane vectors and NEON's 4-lane one (measured in InstructionSets.h).
template<typename TFVec, typename... TFRest>
struct TileOf {
    using Wide = TFVec;
    using Next = typename std::tuple_element<0ul, std::tuple<TFRest..., TFVec>>::type;
    using Narrow = typename std::conditional<(TFVec::size() == 16ul), Next, TFVec>::type;
    static constexpr bool value = (TFVec::size() >= 8ul) || IsNEONVec<TFVec>::value;
};

// Kernels::sumPairs, an instantiation per instruction set and model (`TVec` the set's narrowest vector).
template<typename TVec>
void sumPairs(const JointGroup& group,
              const float* controls,
              const std::uint16_t* columns,
              std::uint32_t numColumns,
              float* inputs,
              Lane lane,
              Lane stride) {
    const std::uint32_t walked = group.view.region.columns.size;
    if (columns == nullptr) {
        const std::uint32_t firstPair = walked - group.view.numMergedPairs;
        for (std::uint32_t k = 0u; k < group.view.numMergedPairs; ++k) {
            inputs[firstPair + k] += controls[address(group.columnSlots[walked + k], lane, stride)];
        }
        return;
    }
    for (std::uint32_t i = 0u; i < numColumns; ++i) {
        const std::uint32_t c = columns[i];
        const std::uint32_t second = secondReadOf(walked, group.view.numMergedPairs, c);
        if (second != kNoRead) {
            inputs[c] += controls[address(group.columnSlots[second], lane, stride)];
        }
    }
}

// The block layout writer at the group's block height over the instruction set's vectors, widest first.
template<typename T, typename TFVec>
void layOut(ConstArrayView<float> rowMajor, Extent dimensions, std::uint32_t /*unused*/, void* dest) {
    constexpr std::uint32_t blockHeight = 2u * static_cast<std::uint32_t>(TFVec::size());
    layOutBlocks<Optimizer<TFVec, blockHeight, kLinearPadTo, 1u>>(static_cast<T*>(dest), rowMajor.data(), dimensions);
}

template<typename T, typename TFVec, typename TFNext, typename... TFRest>
void layOut(ConstArrayView<float> rowMajor, Extent dimensions, std::uint32_t blockHeight, void* dest) {
    if (blockHeight == 2u * static_cast<std::uint32_t>(TFVec::size())) {
        layOut<T, TFVec>(rowMajor, dimensions, blockHeight, dest);
    } else {
        layOut<T, TFNext, TFRest...>(rowMajor, dimensions, blockHeight, dest);
    }
}

template<bool Tiles, typename T, typename... TFVecs>
struct Tile {
    static Kernels into(Kernels kernels) {
        using Wide = typename TileOf<TFVecs...>::Wide;
        using Narrow = typename TileOf<TFVecs...>::Narrow;
        kernels.lanes = &evaluateLanes<StoredWeights<T, typename NarrowOf<TFVecs...>::type>, Wide, Narrow>;
        kernels.vectorWidth = static_cast<Lane>(Wide::size());
        kernels.narrowWidth = static_cast<Lane>(Narrow::size());
        return kernels;
    }
};

template<typename T, typename... TFVecs>
struct Tile<false, T, TFVecs...> {
    static Kernels into(Kernels kernels) {
        return kernels;
    }
};

// Whether a set's one-lane walks sum a half block behind a full block in that block's 8x4 order (HalfBlockBehind): SSE
// and AVX alone. Not where the widest vector is the 16-lane one, whose kernel sources the riding walk cost cl 35 to 50
// seconds each, nor the scalar set's, 14 to 16 (Release, the plugin's flags), nor under NEON, where it was not measured.
template<typename TFVec, typename... TFRest>
struct RidesHalfBlocks
    : std::integral_constant<bool, (TFVec::size() != 16ul) && !IsNEONVec<TFVec>::value && !IsScalarVec<TFVec>::value> {};

template<typename T, class TRotation, typename... TFVecs>
Kernels kernelsWith(bool prefetch) {
    Kernels kernels{};
    constexpr bool kDirectDense = !TRotation::kReadsPairLayout;
    constexpr bool kPrefetches = PrefetchesAny<T, TFVecs...>::value;
    constexpr bool kRides = RidesHalfBlocks<TFVecs...>::value;
    kernels.oneLane = &evaluateOneLane<T, TRotation, false, kRides, true, TFVecs...>;
    kernels.oneLaneDirect = &evaluateOneLane<T, TRotation, false, kRides, kDirectDense, TFVecs...>;
    if (prefetch) {
        kernels.oneLane = &evaluateOneLane<T, TRotation, kPrefetches, kRides, true, TFVecs...>;
        kernels.oneLaneDirect = &evaluateOneLane<T, TRotation, kPrefetches, kRides, kDirectDense, TFVecs...>;
    }
    kernels.oneLaneActive = &evaluateOneLaneActive<T, TRotation, kRides, true, TFVecs...>;
    kernels.oneLaneActiveDirect = &evaluateOneLaneActive<T, TRotation, kRides, kDirectDense, TFVecs...>;
    kernels.convertRotations = &TRotation::template convert<true>;
    using Narrow = typename NarrowOf<TFVecs...>::type;
    kernels.compose = &joints::composeLane<JointGroupKind::Linear, Narrow, trimd::LaneOf<Narrow>>;
    kernels.sumPairs = &sumPairs<Narrow>;
    kernels.layOut = &layOut<T, TFVecs...>;
    using Walked = WalkedHeights<WalkedBlockPairs<TFVecs...>::value, TFVecs...>;
    kernels.walked = Walked::values;
    kernels.numWalked = static_cast<std::uint32_t>(sizeof(Walked::values) / sizeof(Walked::values[0]));
    kernels.numTaller = kernels.numWalked - static_cast<std::uint32_t>(sizeof...(TFVecs));
    return kernels;
}

// The rotation-sequence switch, written once: the six RL5_BUILD_WITH_*_ROTATION_ORDER toggles are its
// cases; an instruction set TU instantiates it for its vectors. The AVX and AVX-512 TUs declare each sequence's
// kernelsWith extern and instantiate it in a TU of its own, each value type the build holds
// (Linear<Sequence>Kernels<Set><Arm>.cpp): one TU holding every sequence took cl 19.44 (/Ox) over 120 CPU seconds. Under cl
// alone: gcc 11 and clang 14 compile a set's TU whole in at most 31 seconds, under clang the empty target region of such a TU
// is exempt from -Wpragma-clang-attribute, and the parse of a TU a sequence took the kernel sources 32 and 67 percent more of
// their CPU in sum.
template<typename T, typename... TFVecs>
Kernels kernelsOf(RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    using TagLane = trimd::LaneOf<typename NarrowOf<TFVecs...>::type>;
    // The lane tile reads no rotation: it joins the table here, so a sequence's TU instantiates no tile.
    using LaneTile = Tile<TileOf<TFVecs...>::value, T, TFVecs...>;
    if (rotationType == RotationType::EulerAngles) {
        return LaneTile::into(kernelsWith<T, NoRotation, TFVecs...>(prefetch));
    }
#ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xyz) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::xyz, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xzy) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::xzy, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yxz) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::yxz, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yzx) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::yzx, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zxy) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::zxy, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zyx) {
        return LaneTile::into(kernelsWith<T, EulerToQuaternion<tdm::rot_seq::zyx, TagLane>, TFVecs...>(prefetch));
    }
#endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
#if !defined(RL5_BUILD_WITH_XYZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_XZY_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_ZYX_ROTATION_ORDER)
    RL5_UNUSED(sequence);
#endif
    return Kernels{};
}

// A set's entry: half floats where the build and the features select them and the set loads them (the scalar vector
// loads floats alone, and a half-float request never resolves to the scalar set). The family instantiates over the
// set's native vectors, widest first: the three on AVX512, the 256- and 128-bit ones on AVX, the 128-bit one on SSE,
// NEON and the scalar set.
template<typename ISA, bool Halves = !IsScalarVec<typename ISA::TF128>::value>
struct ISAKernels {
    static Kernels of(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
#ifdef RL5_BUILD_WITH_HALF_FLOATS
        if (type == FloatingPointType::HalfFloat) {
            return with<std::uint16_t>(rotationType, sequence, prefetch);
        }
#else
        RL5_UNUSED(type);
#endif  // RL5_BUILD_WITH_HALF_FLOATS
        return with<float>(rotationType, sequence, prefetch);
    }

    // The entry of one storage, weights of type T.
    template<typename T>
    static Kernels with(RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
        return native<T>(rotationType, sequence, prefetch, Native512{}, Native256{});
    }

private:
    using Native512 = std::integral_constant<bool, !IsSynthesizedWidth<typename ISA::TF512>::value>;
    using Native256 = std::integral_constant<bool, !IsSynthesizedWidth<typename ISA::TF256>::value>;

    template<typename T>
    static Kernels
    native(RotationType rotationType, tdm::rot_seq sequence, bool prefetch, std::true_type /*512*/, std::true_type /*256*/) {
        return kernelsOf<T, typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>(rotationType, sequence, prefetch);
    }

    template<typename T>
    static Kernels
    native(RotationType rotationType, tdm::rot_seq sequence, bool prefetch, std::false_type /*512*/, std::true_type /*256*/) {
        return kernelsOf<T, typename ISA::TF256, typename ISA::TF128>(rotationType, sequence, prefetch);
    }

    template<typename T>
    static Kernels
    native(RotationType rotationType, tdm::rot_seq sequence, bool prefetch, std::false_type /*512*/, std::false_type /*256*/) {
        return kernelsOf<T, typename ISA::TF128>(rotationType, sequence, prefetch);
    }
};

// The scalar set: floats over its one native vector.
template<typename ISA>
struct ISAKernels<ISA, false> {
    static Kernels of(FloatingPointType /*unused*/, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
        return kernelsOf<float, typename ISA::TF128>(rotationType, sequence, prefetch);
    }
};

// One definition per instruction set in every build, each in its own TU under its arm's floating point region.
Kernels kernelsScalarPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsSSEPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsAVXPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsAVX512Precise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsNEONPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsScalarFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsSSEFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsAVXFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsNEONFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
// The SSE set's half-float kernels, in a TU of their own, which kernelsSSE<Model> hands a HalfFloat request to; the
// Fast one exists where the build has the floating point regions.
Kernels kernelsSSEHalfPrecise(RotationType rotationType, tdm::rot_seq sequence, bool prefetch);
Kernels kernelsSSEHalfFast(RotationType rotationType, tdm::rot_seq sequence, bool prefetch);

}  // namespace linear

}  // namespace rl5
