// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Columns.h"
#include "n2io/Hash.h"
#include "n2io/Introspect.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Schema.h"
#include "n2io/SchemaWalk.h"
#include "n2io/TypeDefs.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

N2IO_IGNORE_WEAK_VTABLES_PUSH

// The fingerprint of the schema walk it is handed, a whole schema's or one
// unit's, for a test that pins a unit's declaration to its (type, version),
// for a schema's fingerprint() and, in the UnitLayout scope, for a host that
// holds the declarations an image was written under: bytes written under
// another declaration of a (type, version) that still lay out pass every
// gate.
//
// Each unit is fnv1a64qword over the stream below, begun afresh and ended
// with three more numbers, each the high half of the hash so far; value()
// is the sum of the units ended, modulo 2^64. So the order units are
// walked in does not show, and no unit ended answers 0. Without the ending
// one change made in two units moves their hashes by amounts that can be
// opposite, and the sum stands still; fnv1a64qword carries a difference
// upward alone, so each of the three brings the high half down for the
// next to carry, and a change of a number's top bit takes all three.
// RECORDED IN TESTS AND HELD BY HOSTS: a change to the stream, to the value
// of an enumerator written into it or to the hash moves every recorded and
// every held fingerprint.
//
// The stream is qwords, one per number: its 64-bit value least significant
// byte first, so the value is what is hashed on a host of either byte
// order, and a small one lies in the low bits, which fnv1a64qword mixes
// into every higher one. A text is its length and then its characters, a
// number each; an absent text is the number 0xFFFFFFFF alone.
//   unit        label, type, version, file version, flags, size, alignment
//   dependency  1, unit type
//   table       begin: 2, label, assigns; end: 3
//   field       begin: 4, name, leaf type, leaf encoding, offset, size,
//               leaf size, leaf alignment, semantic, flags, target object
//               type, disposition, required, ownership scope, anchor name,
//               column anchor name, the binding's length (0 without one)
//               then per member name and offset, display name, name
//               uniqueness, the descriptions' length then
//               per description type, foreign name, via name, direction,
//               source scope, target scope; end: 6
//   enum        5, name, byte width, the entries' length then per entry
//               label and value (two's complement)
//   array       begin: 7, declared length; end: 8
//   target      begin: 9; end: 10
// An arithmetic leaf's type is written as Opaque: its encoding and size
// name it, where its tag follows the spelling of its C++ type (unsigned
// long long is U64 on one platform and Opaque on another).
//
// Under Declaration every event and every member the walk hands over is
// written but the descriptor identities, which are addresses, and a unit's
// schema status. What the walk does not hand over does not show: the
// enumerators of an enum with no EnumOf description (the language lists
// none) or left out of one, and the interior of a registered scalar
// (opaque to every walk) - both by size, alignment and
// encoding alone; which format of a platform's own a floating leaf is in,
// its size and alignment showing; an edge's relation; a description's
// foreign owner; the schema's signature and version; the meaning of a
// plain integer's bits and a constant a reader applies, which no
// declaration states; and the engine's own structures, which are the file
// version's. A type whose layout or underlying type the platform chooses
// has a fingerprint per platform, as it has bytes per platform.
class SchemaFingerprint : public SchemaVisitor {
public:
    explicit SchemaFingerprint(FingerprintScope scope_ = FingerprintScope::Declaration) :
        scope{scope_},
        unit{fnv1a64seed()},
        sum{0u} {
    }

    HashType value() const {
        return sum;
    }

    void onUnitBegin(const UnitMetadata& metadata) override {
        unit = fnv1a64seed();
        label(metadata.unitLabel);
        number(metadata.type);
        number(metadata.version);
        declared(metadata.fileVersion);
        number(static_cast<std::uint32_t>(metadata.flags));
        number(metadata.size);
        number(metadata.alignment);
    }

    void onUnitDependency(UnitType dependsOn) override {
        if (scope == FingerprintScope::UnitLayout) {
            return;
        }
        event(Event::UnitDependency);
        number(dependsOn);
    }

    void onUnitEnd() override {
        for (std::size_t fold = 0u; fold != 3u; ++fold) {
            number(unit >> 32u);
        }
        sum += unit;
    }

    void onTableBegin(const char* unitLabel, ObjectType assigns) override {
        event(Event::TableBegin);
        label(unitLabel);
        number(assigns.value);
    }

    void onTableEnd() override {
        event(Event::TableEnd);
    }

    void onFieldBegin(const FieldMetadata& metadata) override {
        event(Event::FieldBegin);
        text(metadata.field);
        const bool arithmetic = metadata.leafEncoding != LeafEncoding::None && metadata.leafType != TypeTag::Enum;
        number(static_cast<std::uint8_t>(arithmetic ? TypeTag::Opaque : metadata.leafType));
        number(static_cast<std::uint8_t>(metadata.leafEncoding));
        number(metadata.offset);
        number(metadata.size);
        number(metadata.leafSize);
        number(metadata.leafAlignment);
        number(static_cast<std::uint8_t>(metadata.semantic));
        declared(static_cast<std::uint32_t>(metadata.flags));
        declared(metadata.targetObjectType.value);
        number(static_cast<std::uint8_t>(metadata.disposition));
        declared(metadata.required ? 1u : 0u);
        declared(static_cast<std::uint8_t>(metadata.ownershipScope));
        text(metadata.anchorField);
        text(metadata.columnAnchorField);
        if (scope == FingerprintScope::UnitLayout) {
            return;
        }
        const std::uint32_t bindingLength = metadata.binding != nullptr ? metadata.binding->length : 0u;
        number(bindingLength);
        for (std::uint32_t i = 0u; i != bindingLength; ++i) {
            text(metadata.binding->fields[i]);
            number(metadata.binding->offsets[i]);
        }
        number(metadata.displayName ? 1u : 0u);
        number(static_cast<std::uint8_t>(metadata.nameUniqueness));
        number(metadata.descriptionLength);
        for (std::uint32_t i = 0u; i != metadata.descriptionLength; ++i) {
            const FieldDescription& description = metadata.descriptions[i];
            number(static_cast<std::uint8_t>(description.type));
            text(description.foreignField);
            text(description.viaField);
            number(static_cast<std::uint8_t>(description.direction));
            number(static_cast<std::uint8_t>(description.sourceScope));
            number(static_cast<std::uint8_t>(description.targetScope));
        }
    }

    void onFieldEnum(const EnumMetadata& metadata) override {
        event(Event::FieldEnum);
        label(metadata.name);
        number(metadata.byteWidth);
        number(metadata.entryLength);
        for (std::uint32_t i = 0u; i != metadata.entryLength; ++i) {
            text(metadata.entries[i].label);
            number(static_cast<std::uint64_t>(metadata.entries[i].value));
        }
    }

    void onFieldEnd() override {
        event(Event::FieldEnd);
    }

    void onArrayBegin(LengthType declaredLength) override {
        event(Event::ArrayBegin);
        number(declaredLength);
    }

    void onArrayEnd() override {
        event(Event::ArrayEnd);
    }

    void onTargetBegin() override {
        event(Event::TargetBegin);
    }

    void onTargetEnd() override {
        event(Event::TargetEnd);
    }

private:
    enum class Event : std::uint8_t {
        UnitDependency = 1,
        TableBegin = 2,
        TableEnd = 3,
        FieldBegin = 4,
        FieldEnum = 5,
        FieldEnd = 6,
        ArrayBegin = 7,
        ArrayEnd = 8,
        TargetBegin = 9,
        TargetEnd = 10,
    };

    void number(std::uint64_t word) {
        std::uint8_t qword[sizeof(HashType)];
        for (std::size_t i = 0u; i != sizeof(qword); ++i) {
            qword[i] = static_cast<std::uint8_t>(word >> (8u * i));
        }
        unit = fnv1a64qword(qword, sizeof(qword), unit);
    }

    void event(Event type) {
        number(static_cast<std::uint8_t>(type));
    }

    void declared(std::uint64_t word) {
        if (scope == FingerprintScope::Declaration) {
            number(word);
        }
    }

    void label(const char* characters) {
        if (scope == FingerprintScope::Declaration) {
            text(characters);
        }
    }

    void text(const char* characters) {
        if (characters == nullptr) {
            number(0xFFFFFFFFu);
            return;
        }
        const std::size_t length = std::strlen(characters);
        number(length);
        for (std::size_t i = 0u; i != length; ++i) {
            number(static_cast<unsigned char>(characters[i]));
        }
    }

    FingerprintScope scope;
    HashType unit;
    HashType sum;
};

N2IO_IGNORE_WEAK_VTABLES_POP

}  // namespace walk

}  // namespace n2io
