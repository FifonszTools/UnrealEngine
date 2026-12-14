// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/Composition.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/quaternion/LaneKernel.h"
#include "riglogic5/modules/joints/quaternion/OneLaneKernel.h"
#include "riglogic5/modules/joints/quaternion/RotationAdapter.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/Optimizer.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace quaternion {

// The Quaternion family's kernels for one instruction set, arm, value type and rotation convention, chosen once at
// compile: `oneLane` over a group's view and an index pair and `layOut` the writers of a group's row-major values
// (x, y, z, w per joint) into the block layout in the storage's value type, per block and column the x of its joints,
// then the y, z and w, `compose` a lane's added rows and quads onto their Transform slots (the kernel's
// own arithmetic, over the narrow vector: a lane's quads are few, the wide vector unmeasured), `lanes` the lane
// kernel over a chunk's tiled vectors (null without one: SSE, the scalar set, as the Linear
// tile), `blockHeight` the rows of a full block (four per joint of the wide vector) and `padTo` the rows a group's
// last block pads to (four per joint of the narrow vector); the entries null where the build lacks the rotation
// sequence's conversion. `readColumn` is what the local Jacobian blends over; the Linear
// table has none, its kernel over one column at an input of one answering the stored weights where this one's answers
// the delta normalized.
struct Kernels {
    void (*oneLane)(const GroupView& group,
                    const std::uint16_t* columnIndices,
                    const std::uint16_t* rowIndices,
                    const JointConversion& conversion,
                    const float* inputs,
                    float* outputs);
    void (*lanes)(const GroupView& group,
                  const std::uint16_t* columnSlots,
                  const std::uint16_t* rowSlots,
                  const JointConversion& conversion,
                  const float* controls,
                  float* transforms,
                  Lane laneStride,
                  const TiledLanes& lanes,
                  bool exclusive);
    void (*compose)(float* transforms,
                    const float* outputs,
                    const Slot* rowSlots,
                    const GroupView& group,
                    std::uint32_t numAdds,
                    std::uint32_t numQuads,
                    Lane lane,
                    Lane stride);
    const BlockWriters* layOut;
    void (*readColumn)(const GroupView& group, std::uint32_t column, float* deltas);
    std::uint32_t blockHeight;
    std::uint32_t padTo;
};

// The block order's passes: the four components of a joint.
constexpr std::uint32_t kQuaternionStride = 4u;

// A group's writer into the block layout, its row-major values of type TSource.
template<typename T, typename TSource, typename TFWide, typename TFNarrow>
void layOut(ConstArrayView<TSource> rowMajor, Extent dimensions, std::uint32_t /*unused*/, void* dest) {
    using Writer = Optimizer<TFWide,
                             4u * static_cast<std::uint32_t>(TFWide::size()),
                             4u * static_cast<std::uint32_t>(TFNarrow::size()),
                             kQuaternionStride>;
    Writer::optimize(static_cast<T*>(dest), rowMajor.data(), dimensions, dimensions.cols);
}

// The writers of a storage of values of type T over the set's wide and narrow vectors.
template<typename T, typename TFWide, typename TFNarrow>
struct Writers;

template<typename TFWide, typename TFNarrow>
struct Writers<float, TFWide, TFNarrow> {
    static const BlockWriters table;
};

template<typename TFWide, typename TFNarrow>
const BlockWriters Writers<float, TFWide, TFNarrow>::table = {&layOut<float, float, TFWide, TFNarrow>, nullptr};

template<typename TFWide, typename TFNarrow>
struct Writers<std::uint16_t, TFWide, TFNarrow> {
    static const BlockWriters table;
};

template<typename TFWide, typename TFNarrow>
const BlockWriters Writers<std::uint16_t, TFWide, TFNarrow>::table = {&layOut<std::uint16_t, float, TFWide, TFNarrow>,
                                                                      &layOut<std::uint16_t, std::uint16_t, TFWide, TFNarrow>};

// The lane kernel over the set's tile vectors (InstructionSets.h's rule), blending over the
// 256-bit vector where that is native and the 128-bit one otherwise.
template<bool Tiles, typename T, class TAdapter, typename TF512, typename TFWide, typename TFNarrow>
struct Lanes {
    static Kernels into(Kernels kernels) {
        using TFLane = typename std::conditional<IsSynthesizedWidth<TFWide>::value, TFNarrow, TFWide>::type;
        kernels.lanes = &evaluateLanes<StoredWeights<T, TFNarrow>,
                                       TAdapter,
                                       WidestNativeVec<TF512, TFWide, TFNarrow>,
                                       TailVec<TF512, TFWide, TFNarrow>,
                                       TFLane>;
        return kernels;
    }
};

template<typename T, class TAdapter, typename TF512, typename TFWide, typename TFNarrow>
struct Lanes<false, T, TAdapter, TF512, TFWide, TFNarrow> {
    static Kernels into(Kernels kernels) {
        return kernels;
    }
};

template<typename T, class TAdapter, typename TF512, typename TFWide, typename TFNarrow>
Kernels kernelsWith() {
    static_assert(encodableHeight(4ul * TFWide::size(), 0x10000ul) && encodableHeight(4ul * TFNarrow::size(), 0x10000ul),
                  "the height and the pad are nibbles of the block layout");
    Kernels kernels{};
    kernels.oneLane = &evaluateOneLane<T, TAdapter, TFWide, TFNarrow>;
    kernels.compose = &joints::composeLane<JointGroupKind::Quaternion, TFNarrow, trimd::LaneOf<TFNarrow>>;
    kernels.layOut = &Writers<T, TFWide, TFNarrow>::table;
    kernels.readColumn = &readColumn<T, TFWide, TFNarrow>;
    kernels.blockHeight = 4u * static_cast<std::uint32_t>(TFWide::size());
    kernels.padTo = 4u * static_cast<std::uint32_t>(TFNarrow::size());
    return Lanes<LaneKernelTiles<TF512, TFWide, TFNarrow>::value, T, TAdapter, TF512, TFWide, TFNarrow>::into(kernels);
}

// The rotation-sequence switch, written once: the six RL5_BUILD_WITH_*_ROTATION_ORDER toggles are its
// cases; an instruction set TU instantiates it for its vectors. Under cl alone, the SSE, AVX and AVX-512 TUs declare each
// sequence's kernelsWith extern and instantiate it in a TU of its own, each value type the build holds
// (Quaternion<Sequence>Kernels<Set><Arm>.cpp).
template<typename T, typename TF512, typename TFWide, typename TFNarrow>
Kernels kernelsOf(RotationType rotationType, tdm::rot_seq sequence) {
    if (rotationType == RotationType::Quaternions) {
        return kernelsWith<T, Passthrough, TF512, TFWide, TFNarrow>();
    }
#ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xyz) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::xyz, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xzy) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::xzy, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yxz) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::yxz, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yzx) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::yzx, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zxy) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::zxy, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zyx) {
        return kernelsWith<T, QuaternionToEuler<tdm::rot_seq::zyx, TFWide>, TF512, TFWide, TFNarrow>();
    }
#endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
#if !defined(RL5_BUILD_WITH_XYZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_XZY_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_ZYX_ROTATION_ORDER)
    RL5_UNUSED(sequence);
#endif
    return Kernels{};
}

// A set's entry over its 256- and 128-bit vectors on every set: half floats where the build and the features select
// them and the set loads them (the scalar vector loads floats alone, and a half-float request never resolves to the
// scalar set).
template<typename ISA, bool Halves = !IsScalarVec<typename ISA::TF128>::value>
struct ISAKernels {
    static Kernels of(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence) {
#ifdef RL5_BUILD_WITH_HALF_FLOATS
        if (type == FloatingPointType::HalfFloat) {
            return with<std::uint16_t>(rotationType, sequence);
        }
#else
        RL5_UNUSED(type);
#endif  // RL5_BUILD_WITH_HALF_FLOATS
        return with<float>(rotationType, sequence);
    }

    // The entry of one storage, values of type T.
    template<typename T>
    static Kernels with(RotationType rotationType, tdm::rot_seq sequence) {
        return kernelsOf<T, typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>(rotationType, sequence);
    }
};

template<typename ISA>
struct ISAKernels<ISA, false> {
    static Kernels of(FloatingPointType /*unused*/, RotationType rotationType, tdm::rot_seq sequence) {
        return kernelsOf<float, typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>(rotationType, sequence);
    }
};

// One definition per instruction set in every build, each in its own TU under its arm's floating point region, the
// kernel templates parsed inside it.
Kernels kernelsScalarPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsSSEPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsAVXPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsAVX512Precise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsNEONPrecise(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsScalarFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsSSEFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsAVXFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsAVX512Fast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsNEONFast(FloatingPointType type, RotationType rotationType, tdm::rot_seq sequence);
// The SSE set's half-float kernels, in a TU of their own, which kernelsSSE<Model> hands a HalfFloat request to; the
// Fast one exists where the build has the floating point regions.
Kernels kernelsSSEHalfPrecise(RotationType rotationType, tdm::rot_seq sequence);
Kernels kernelsSSEHalfFast(RotationType rotationType, tdm::rot_seq sequence);

}  // namespace quaternion

}  // namespace rl5
