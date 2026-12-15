// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/JointAttributes.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// A joint's translation and scale are vectors, the one representation of each there is; the
// Configuration selects the rotation's alone.
enum class TranslationType : std::uint8_t {
    Vector
};

enum class ScaleType : std::uint8_t {
    Vector
};

// Slots a component takes in a joint's Transform span. The spans are these functions' values and
// not the enumerators' (RigLogic 4's `Vector = 3`, `Quaternions = 4`): the public RotationType
// enumerates from zero and stays as it is, so the three types read alike.
constexpr Slot span(TranslationType) {
    return Slot{3u};
}

constexpr Slot span(RotationType rotationType) {
    return (rotationType == RotationType::Quaternions) ? Slot{4u} : Slot{3u};
}

constexpr Slot span(ScaleType) {
    return Slot{3u};
}

constexpr std::size_t kWidestTransformStride = static_cast<std::size_t>(span(TranslationType::Vector)) +
                                               static_cast<std::size_t>(span(RotationType::Quaternions)) +
                                               static_cast<std::size_t>(span(ScaleType::Vector));

// A joint's Transform span: translation, rotation in the rig's representation, scale, from the
// joint's base; built once from the Configuration. `attributes` is Invalid past the stride and
// `offsets` kInvalidSlot (- below) for an attribute outside the span.
struct TransformLayout {
    TranslationType translationType;                    // the translation's representation                  [Vector]
    RotationType rotationType;                          // the Configuration's                               [EulerAngles]
    ScaleType scaleType;                                // the scale's representation                        [Vector]
    Slot translationSpan;                               // slots of the translation                          [3]
    Slot rotationSpan;                                  // slots of the rotation, 4 under quaternions        [3]
    Slot scaleSpan;                                     // slots of the scale                                [3]
    Slot translationOffset;                             // first translation slot from the joint's base      [0]
    Slot rotationOffset;                                // first rotation slot                               [3]
    Slot scaleOffset;                                   // first scale slot, 7 under quaternions             [6]
    Slot stride;                                        // the joint's slots, 10 under quaternions           [9]
    JointAttribute attributes[kWidestTransformStride];  // per slot its attribute   [TranslationX .. ScaleZ Invalid]
    Slot offsets[dna3::kNumJointAttributes];            // per attribute its slot   [- 0 1 2 3 4 5 - - - - 6 7 8]

    explicit TransformLayout(const Configuration& config) :
        translationType{TranslationType::Vector},
        rotationType{config.rotationType},
        scaleType{ScaleType::Vector},
        translationSpan{span(translationType)},
        rotationSpan{span(rotationType)},
        scaleSpan{span(scaleType)},
        translationOffset{0u},
        rotationOffset{static_cast<Slot>(translationOffset + translationSpan)},
        scaleOffset{static_cast<Slot>(rotationOffset + rotationSpan)},
        stride{static_cast<Slot>(scaleOffset + scaleSpan)},
        attributes{},
        offsets{} {
        for (JointAttribute& attribute : attributes) {
            attribute = JointAttribute::Invalid;
        }
        for (Slot& offset : offsets) {
            offset = kInvalidSlot;
        }
        const auto place = [this](JointAttribute first, Slot offset, Slot length) {
            for (Slot c = 0u; c < length; ++c) {
                const auto slot = static_cast<Slot>(offset + c);
                attributes[slot] = attributeAt(first, static_cast<std::uint8_t>(c));
                offsets[static_cast<std::size_t>(attributes[slot])] = slot;
            }
        };
        const JointAttribute rotationX =
            (rotationType == RotationType::Quaternions) ? JointAttribute::QuaternionX : JointAttribute::EulerX;
        place(JointAttribute::TranslationX, translationOffset, translationSpan);
        place(rotationX, rotationOffset, rotationSpan);
        place(JointAttribute::ScaleX, scaleOffset, scaleSpan);
    }

    // Offset of an attribute within a joint's span; kInvalidSlot for the other rotation family.
    Slot attributeOffset(JointAttribute attribute) const {
        const auto tag = static_cast<std::size_t>(attribute);
        return (tag < dna3::kNumJointAttributes) ? offsets[tag] : kInvalidSlot;
    }

    // The rotation attributes in slot order.
    ConstArrayView<JointAttribute> rotationAttributes() const {
        return {attributes + rotationOffset, rotationSpan};
    }
};

}  // namespace rl5
