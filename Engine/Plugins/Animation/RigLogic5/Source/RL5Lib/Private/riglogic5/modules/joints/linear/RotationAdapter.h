// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/Quat.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace linear {

// An Euler rig: the rows are the outputs. Its conversion reads no index pair's layout, so the direct entries of its kernel
// table are the dense ones, no second instantiation of the same body.
struct NoRotation {
    static constexpr bool kReadsPairLayout = false;

    template<bool Dense>
    static FORCE_INLINE void convert(const GroupView& /*unused*/,
                                     const std::uint16_t* /*unused*/,
                                     const JointConversion& /*unused*/,
                                     float* /*unused*/) {
    }

    template<bool Dense>
    static FORCE_INLINE void convertZeros(const GroupView& /*unused*/,
                                          const std::uint16_t* /*unused*/,
                                          const JointConversion& /*unused*/,
                                          float* /*unused*/) {
    }
};

RL5_FORCE_MSVC_PRECISE_FP_BEGIN
// A quaternion rig: each converted rotation's Euler angles, read from its rows (zero for an element without one) in the
// rig's unit, become the quad at its output, one rotation at a time through tdm over TLane, the kernel's one-lane lane
// of the same tag, so the whole conversion runs inside the kernel TU's model region and the tag reaches every symbol. A
// rotation reads its angles before it stores its quad; a compile lays a rotation's angles in its own quad alone
// (GroupView), so the rotations run in any order. A restored unit is not held to that lay: two rotations on one quad,
// or a row on a slot of its own group's quad, convert to values no compile lays, every read and store inside the
// Transform values (a quad's slots are listed writes, each below the space's ceiling). A group whose every rotation has
// three rows reads three consecutive floats a rotation and tests nothing. A block of several rotations through a wider
// vector measured slower on a face rig and on an ML rig (four a block: +16 thousand instructions a frame of a dense
// large face, +11 to +16 thousand of the ML rig). The unit scale is one multiply, by one under radians.
template<tdm::rot_seq Order, typename TLane>
struct EulerToQuaternion {
    static constexpr bool kReadsPairLayout = true;

    // `Dense` states a dense pair's layout at compile time, row r at output r and quad q at the group's rows + 4q, so no
    // table is read; over the slots (Dense false) quad q stands at its x slot (quadSlotOf), its angles in it.
    template<bool Dense>
    static FORCE_INLINE float* quadOf(float* outputs, const GroupView& jointGroup, const std::uint16_t* at, std::size_t q) {
        const std::size_t rows = jointGroup.region.rows.size;
        return Dense ? outputs + rows + 4ul * q : outputs + (static_cast<std::size_t>(at[rows + q]) - 3ul);
    }

    static FORCE_INLINE void land(float x, float y, float z, const JointConversion& conversion, float* quad) {
        const TLane scale{conversion.toRadians};
        const tdm::rad3<TLane> euler{tdm::rad<TLane>{scale * TLane{x}},
                                     tdm::rad<TLane>{scale * TLane{y}},
                                     tdm::rad<TLane>{scale * TLane{z}}};
        const tdm::quat<TLane> q = tdm::quat<TLane>::template from_euler<Order>(euler, conversion.rotationSigns);
        q.x.alignedStore(quad);
        q.y.alignedStore(quad + 1);
        q.z.alignedStore(quad + 2);
        q.w.alignedStore(quad + 3);
    }

    // Rotation `q` of a group listing its elements, its rows ending at `*end`, which moves to its first: its angles read
    // and its quad landed.
    template<bool Dense>
    static FORCE_INLINE float* convertListed(const GroupView& jointGroup,
                                             const std::uint16_t* at,
                                             const JointConversion& conversion,
                                             std::size_t q,
                                             std::size_t* end,
                                             float* outputs) {
        const std::uint32_t elements = jointGroup.rotationElements[q];
        float* quad = quadOf<Dense>(outputs, jointGroup, at, q);
        float angles[3];
        for (std::size_t e = 3ul; e-- > 0ul;) {
            const bool present = ((elements >> e) & 1u) != 0u;
            *end -= present ? 1ul : 0ul;
            angles[e] = !present ? 0.0f : (Dense ? outputs[*end] : quad[e]);
        }
        land(angles[0], angles[1], angles[2], conversion, quad);
        return quad;
    }

    // Rotation `q` of a group whose every rotation has three rows, `first` its first converted row.
    template<bool Dense>
    static FORCE_INLINE float* convertWhole(const GroupView& jointGroup,
                                            const std::uint16_t* at,
                                            const JointConversion& conversion,
                                            std::size_t q,
                                            std::size_t first,
                                            float* outputs) {
        float* quad = quadOf<Dense>(outputs, jointGroup, at, q);
        const float* angles = Dense ? outputs + first + 3ul * q : quad;
        land(angles[0], angles[1], angles[2], conversion, quad);
        return quad;
    }

    template<bool Dense>
    static FORCE_INLINE void convert(const GroupView& jointGroup,
                                     const std::uint16_t* rowIndices,
                                     const JointConversion& conversion,
                                     float* outputs) {
        const std::size_t rotations = jointGroup.rotations;
        if (rotations == 0ul) {
            return;
        }
        if (jointGroup.rotationElements == nullptr) {
            const std::size_t first = jointGroup.region.rows.size - 3ul * rotations;
            for (std::size_t q = 0ul; q < rotations; ++q) {
                convertWhole<Dense>(jointGroup, rowIndices, conversion, q, first, outputs);
            }
            return;
        }
        std::size_t end = jointGroup.region.rows.size;
        for (std::size_t q = rotations; q-- > 0ul;) {
            convertListed<Dense>(jointGroup, rowIndices, conversion, q, &end, outputs);
        }
    }

    // convert over outputs whose every row holds +0: each rotation's angles are the same, so the last rotation's
    // conversion, its own rows read, is every quad's bits, stored to the others.
    template<bool Dense>
    static FORCE_INLINE void convertZeros(const GroupView& jointGroup,
                                          const std::uint16_t* rowIndices,
                                          const JointConversion& conversion,
                                          float* outputs) {
        const std::size_t rotations = jointGroup.rotations;
        if (rotations == 0ul) {
            return;
        }
        std::size_t end = jointGroup.region.rows.size;
        const float* converted =
            (jointGroup.rotationElements == nullptr)
                ? convertWhole<Dense>(jointGroup, rowIndices, conversion, rotations - 1ul, end - 3ul * rotations, outputs)
                : convertListed<Dense>(jointGroup, rowIndices, conversion, rotations - 1ul, &end, outputs);
        const float x = converted[0];
        const float y = converted[1];
        const float z = converted[2];
        const float w = converted[3];
        for (std::size_t q = rotations - 1ul; q-- > 0ul;) {
            float* quad = quadOf<Dense>(outputs, jointGroup, rowIndices, q);
            quad[0] = x;
            quad[1] = y;
            quad[2] = z;
            quad[3] = w;
        }
    }
};
RL5_FORCE_MSVC_PRECISE_FP_END

}  // namespace linear

}  // namespace rl5
