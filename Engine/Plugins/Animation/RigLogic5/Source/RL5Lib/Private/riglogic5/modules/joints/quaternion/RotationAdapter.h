// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/Quat.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace quaternion {

// A quaternion rig: the block's blended quads scattered as they are.
struct Passthrough {
    template<typename TFVec>
    static FORCE_INLINE void forward(const float* quaternions,
                                     std::size_t numQuaternions,
                                     const std::uint16_t* outputIndices,
                                     float* outputs,
                                     const tdm::rot_sign& /*unused*/,
                                     const TFVec& /*unused*/) {
        // quaternions    [x, x, x, x, x, x, x, x, y, y, y, y, y, y, y, y, z, z, z, z, z, z, z, z, w, w, w, w, w, w, w, w]
        // output indices [x, y, z, w, x, y, z, w, x, y, z, w, x, y, z, w, x, y, z, w, x, y, z, w, x, y, z, w, x, y, z, w]
        constexpr std::size_t stride = TFVec::size();
        for (std::size_t qi = {}; qi < numQuaternions; ++qi) {
            outputs[outputIndices[qi * 4 + 0]] = quaternions[stride * 0 + qi];  // x
            outputs[outputIndices[qi * 4 + 1]] = quaternions[stride * 1 + qi];  // y
            outputs[outputIndices[qi * 4 + 2]] = quaternions[stride * 2 + qi];  // z
            outputs[outputIndices[qi * 4 + 3]] = quaternions[stride * 3 + qi];  // w
        }
    }

    // One joint's blend across the lanes of a vector into its four Transform slots at `laneOffset`: stored outright
    // by an exclusive chunk, left-multiplied onto the slots' quaternion by a co-writer (composeLane's product over the
    // lane vector), the lanes whose mask is clear keeping theirs where `Masked`, neither loaded nor stored where
    // `Participating` (a lane at another LOD among them).
    template<typename TFVec, bool Exclusive, bool Masked, bool Participating>
    static FORCE_INLINE void lanes(const tdm::quat<TFVec>& q,
                                   const std::uint16_t* rowSlots,
                                   float* transforms,
                                   Lane stride,
                                   Lane laneOffset,
                                   const TFVec& mask,
                                   const tdm::rot_sign& /*unused*/,
                                   const TFVec& /*unused*/) {
        float* x = transforms + address(rowSlots[0], laneOffset, stride);
        float* y = transforms + address(rowSlots[1], laneOffset, stride);
        float* z = transforms + address(rowSlots[2], laneOffset, stride);
        float* w = transforms + address(rowSlots[3], laneOffset, stride);
        tdm::quat<TFVec> stored = q;
        if (!Exclusive) {
            stored = q * tdm::quat<TFVec>{TFVec::fromAlignedSource(x),
                                          TFVec::fromAlignedSource(y),
                                          TFVec::fromAlignedSource(z),
                                          TFVec::fromAlignedSource(w)};
        }
        if (Participating) {
            const auto bits = trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(mask);
            stored.x.alignedStore(x, bits);
            stored.y.alignedStore(y, bits);
            stored.z.alignedStore(z, bits);
            stored.w.alignedStore(w, bits);
            return;
        }
        if (Masked) {
            stored.x = select(mask, stored.x, TFVec::fromAlignedSource(x));
            stored.y = select(mask, stored.y, TFVec::fromAlignedSource(y));
            stored.z = select(mask, stored.z, TFVec::fromAlignedSource(z));
            stored.w = select(mask, stored.w, TFVec::fromAlignedSource(w));
        }
        stored.x.alignedStore(x);
        stored.y.alignedStore(y);
        stored.z.alignedStore(z);
        stored.w.alignedStore(w);
    }
};

// The block's conversion out of line: under the address sanitizer MSVC's optimizer runs out of heap on the
// conversion inlined into every instantiation (the same operations under the same region).
template<tdm::rot_seq Order, typename TFVec>
RL5_NOINLINE tdm::rad3<TFVec> eulerOutOfLine(const tdm::quat<TFVec>& q, const tdm::rot_sign& signs) {
    return q.template euler<Order>(signs);
}

// An Euler rig: the block's TFVec::size() quads converted at once through tdm over the block's vector, the
// first `numQuaternions` of them scattered as angles of the sequence in the rig's unit (`toUnit`, the kernel's broadcast of
// the group's, one vector multiply, by one under radians); a quad's fourth index is written by nothing. TTag, the
// kernel's wide vector type, carries the kernel's FP-model tag into the symbol and nothing else, so each arm's
// adapter is its own copy.
template<tdm::rot_seq Order, typename TTag>
struct QuaternionToEuler {
    template<typename TFVec>
    static FORCE_INLINE void forward(const float* quaternions,
                                     std::size_t numQuaternions,
                                     const std::uint16_t* outputIndices,
                                     float* outputs,
                                     const tdm::rot_sign& rotationSigns,
                                     const TFVec& toUnit) {
        constexpr std::size_t stride = TFVec::size();
        const tdm::quat<TFVec> q{TFVec::fromAlignedSource(quaternions),
                                 TFVec::fromAlignedSource(quaternions + stride),
                                 TFVec::fromAlignedSource(quaternions + stride * 2),
                                 TFVec::fromAlignedSource(quaternions + stride * 3)};
        // Inlined, the conversion is 6-8 percent of the step faster than the call per block (measured, a body rig); under
        // the address sanitizer MSVC's optimizer runs out of heap on it inlined into every instantiation here, so those
        // builds call the out-of-line form, the same operations under the same region.
#if defined(__SANITIZE_ADDRESS__)
        const tdm::rad3<TFVec> e = eulerOutOfLine<Order>(q, rotationSigns);
#else
        const tdm::rad3<TFVec> e = q.template euler<Order>(rotationSigns);
#endif
        alignas(TFVec::alignment()) float angles[3][stride];
        (toUnit * e[0].value).alignedStore(angles[0]);
        (toUnit * e[1].value).alignedStore(angles[1]);
        (toUnit * e[2].value).alignedStore(angles[2]);
        for (std::size_t qi = {}; qi < numQuaternions; ++qi) {
            outputs[outputIndices[qi * 4 + 0]] = angles[0][qi];
            outputs[outputIndices[qi * 4 + 1]] = angles[1][qi];
            outputs[outputIndices[qi * 4 + 2]] = angles[2][qi];
        }
    }

    // One joint's blend across the lanes of a vector converted at once, the three angles in the rig's unit into the
    // quad's first three Transform slots at `laneOffset`: stored outright by an exclusive chunk, added by a co-writer,
    // the lanes whose mask is clear keeping theirs where `Masked`, neither loaded nor stored where `Participating`;
    // the fourth slot is written by nothing.
    template<typename TFVec, bool Exclusive, bool Masked, bool Participating>
    static FORCE_INLINE void lanes(const tdm::quat<TFVec>& q,
                                   const std::uint16_t* rowSlots,
                                   float* transforms,
                                   Lane stride,
                                   Lane laneOffset,
                                   const TFVec& mask,
                                   const tdm::rot_sign& rotationSigns,
                                   const TFVec& toUnit) {
#if defined(__SANITIZE_ADDRESS__)
        const tdm::rad3<TFVec> e = eulerOutOfLine<Order>(q, rotationSigns);
#else
        const tdm::rad3<TFVec> e = q.template euler<Order>(rotationSigns);
#endif
        const auto bits = trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(mask);
        for (std::size_t c = 0ul; c < 3ul; ++c) {
            float* dest = transforms + address(rowSlots[c], laneOffset, stride);
            const TFVec angle = toUnit * e[c].value;
            TFVec stored = Exclusive ? angle : (TFVec::fromAlignedSource(dest) + angle);
            if (Participating) {
                stored.alignedStore(dest, bits);
                continue;
            }
            if (Masked) {
                stored = select(mask, stored, TFVec::fromAlignedSource(dest));
            }
            stored.alignedStore(dest);
        }
    }
};

}  // namespace quaternion

}  // namespace rl5
