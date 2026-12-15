// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The generic FIELD walk over the ValueWalk kernel: leaf classification,
// static column semantics, the policy binding the kernel to a pluggable
// emitter, the FieldVisitor emitter and the per-unit dispatch. Consumers
// bind application scopes and diff emitters on top; the traversal lives
// here once.

#include "n2io/Columns.h"
#include "n2io/Introspect.h"
#include "n2io/Manifest.h"
#include "n2io/Reflection.h"
#include "n2io/TableWalk.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

// TypeTagOf<T> - compile-time leaf classification delivered with
// onFieldBegin. Containers report their ELEMENT's leaf tag (recursively),
// described composites tag Struct, everything else falls to Opaque
// (delivered via onScalarBytes).
template<typename T, bool IsReflectable = reflect::IsReflectable<T>::value>
struct TypeTagOf {
    static const TypeTag value = TypeTag::Struct;
};

// Non-described scalars split on the enum description: described enums tag
// Enum (onFieldEnum follows with the labels), the rest stay Opaque.
template<typename T, bool Described>
struct OpaqueOrEnumTag {
    static const TypeTag value = TypeTag::Opaque;
};

template<typename T>
struct OpaqueOrEnumTag<T, true> {
    static const TypeTag value = TypeTag::Enum;
};

template<typename T>
struct TypeTagOf<T, false> {
    static const TypeTag value = OpaqueOrEnumTag<T, reflect::IsDescribedEnum<T>::value>::value;
};

template<>
struct TypeTagOf<float, false> {
    static const TypeTag value = TypeTag::F32;
};

template<>
struct TypeTagOf<std::uint8_t, false> {
    static const TypeTag value = TypeTag::U8;
};

template<>
struct TypeTagOf<std::uint16_t, false> {
    static const TypeTag value = TypeTag::U16;
};

template<>
struct TypeTagOf<std::uint32_t, false> {
    static const TypeTag value = TypeTag::U32;
};

template<>
struct TypeTagOf<std::uint64_t, false> {
    static const TypeTag value = TypeTag::U64;
};

template<>
struct TypeTagOf<char, false> {
    static const TypeTag value = TypeTag::Char;
};

template<>
struct TypeTagOf<PersistentId, false> {
    static const TypeTag value = TypeTag::PersistentId;
};

template<>
struct TypeTagOf<ObjectType, false> {
    static const TypeTag value = TypeTag::ObjectType;
};

template<typename U>
struct TypeTagOf<Array<U>, false> {
    static const TypeTag value = TypeTagOf<U>::value;
};

template<typename U>
struct TypeTagOf<Pointer<U>, false> {
    static const TypeTag value = TypeTagOf<U>::value;
};

template<typename U, std::size_t N>
struct TypeTagOf<U[N], false> {
    static const TypeTag value = TypeTagOf<U>::value;
};

template<std::uint16_t OTV>
struct TypeTagOf<SlotMap<OTV>, false> {
    static const TypeTag value = TypeTag::Struct;
};

// The container-stripped leaf type - what TypeTagOf classifies and what
// the enum event keys on.
template<class T>
struct LeafOf {
    using type = T;
};

template<class U>
struct LeafOf<Array<U>> {
    using type = typename LeafOf<U>::type;
};

template<class U>
struct LeafOf<Pointer<U>> {
    using type = typename LeafOf<U>::type;
};

template<class U, std::size_t N>
struct LeafOf<U[N]> {
    using type = typename LeafOf<U>::type;
};

template<typename T, bool Arithmetic = std::is_arithmetic<T>::value, bool Enum = std::is_enum<T>::value>
struct LeafEncodingOf {
    static const LeafEncoding value = LeafEncoding::None;
};

template<typename T>
struct LeafEncodingOf<T, true, false> {
    // The significand of the IEC 60559 binary format of T's size: long
    // double is x87 extended on one platform and binary128 on another, in
    // the same sixteen bytes.
    static const int kBinaryDigits = sizeof(T) == 4u ? 24 : sizeof(T) == 8u ? 53 : sizeof(T) == 16u ? 113 : 0;
    static const LeafEncoding value =
        !std::is_floating_point<T>::value ? (std::is_signed<T>::value ? LeafEncoding::Signed : LeafEncoding::Unsigned)
        : std::numeric_limits<T>::is_iec559 && std::numeric_limits<T>::digits == kBinaryDigits ? LeafEncoding::Floating
                                                                                               : LeafEncoding::None;
};

template<>
struct LeafEncodingOf<char, true, false> {
    static const LeafEncoding value = LeafEncoding::None;
};

template<>
struct LeafEncodingOf<bool, true, false> {
    static const LeafEncoding value = LeafEncoding::Boolean;
};

template<typename T>
struct LeafEncodingOf<T, false, true> : LeafEncodingOf<typename std::underlying_type<T>::type> {};

// onFieldEnum firing, keyed on the field's leaf type being a described
// enum (tag-dispatched: naming EnumOf<T> members on undescribed types is
// ill-formed).
template<class TLeaf, class TEmitter>
inline void emitFieldEnum(TEmitter& emit, std::true_type /*described*/) {
    emit.fieldEnum(reflect::enumMetadataOf<TLeaf>());
}

template<class TLeaf, class TEmitter>
inline void emitFieldEnum(TEmitter& /*emit*/, std::false_type /*described*/) {
}

template<class T, class TEmitter>
inline void fieldEnumOf(TEmitter& emit) {
    using Leaf = typename LeafOf<T>::type;
    emitFieldEnum<Leaf>(emit, std::integral_constant<bool, reflect::IsDescribedEnum<Leaf>::value>());
}

// Static column semantics of a described field, classified from the declared
// Column type with no runtime offset scan. The slot map's projected
// ids/ordinalToSlot descriptors declare no Column and stay Plain.
template<class TColumn>
struct ColumnSemanticsOf {
    static const FieldSemantic kSemantic = FieldSemantic::Plain;
    using Binding = void;

    static constexpr RefFlags flags() {
        return RefFlags::None;
    }

    static constexpr ObjectType targetObjectType() {
        return kNoTargetObjectType;
    }
};

template<class TF>
struct ColumnSemanticsOf<KeyColumn<TF>> {
    static const FieldSemantic kSemantic = FieldSemantic::Key;
    using Binding = void;

    static constexpr RefFlags flags() {
        return RefFlags::None;
    }

    static constexpr ObjectType targetObjectType() {
        return kNoTargetObjectType;
    }
};

template<class TF, class... TT>
struct ColumnSemanticsOf<RefColumn<TF, TT...>> {
    static const FieldSemantic kSemantic = FieldSemantic::Reference;
    using Binding = typename n2io::impl::BindingOfField<TF>::type;

    static constexpr RefFlags flags() {
        return RefColumn<TF, TT...>::kFlags;
    }

    static constexpr ObjectType targetObjectType() {
        return ObjectType{RefColumn<TF, TT...>::kTargetObjectTypeValue};
    }
};

template<class TField, bool Declared = n2io::impl::DeclaresColumn<TField>::value>
struct FieldSemanticsOf {
    static const FieldSemantic kSemantic = FieldSemantic::Plain;
    using Binding = void;

    static constexpr RefFlags flags() {
        return RefFlags::None;
    }

    static constexpr ObjectType targetObjectType() {
        return kNoTargetObjectType;
    }
};

template<class TField>
struct FieldSemanticsOf<TField, true> : ColumnSemanticsOf<typename TField::Column> {};

// Runtime-offset classification for walks whose field handle is an offset
// rather than a descriptor (a paired diff's B side). Must derive the SAME
// semantics as FieldSemanticsOf - the two routes never disagree on a field's
// meaning.
template<class TOwner>
inline bool isKeyMember(std::size_t memberOffset, std::true_type /*hasKey*/) {
    return memberOffset == ColumnsOf<TOwner>::kKeyOffset;
}

// A keyless owner reports kKeyOffset 0 - offset 0 must not read as the key.
template<class TOwner>
inline bool isKeyMember(std::size_t /*memberOffset*/, std::false_type /*hasKey*/) {
    return false;
}

template<class TOwner>
inline FieldSemantic classifyMember(std::size_t memberOffset, RefFlags& flags) {
    flags = RefFlags::None;
    if (isKeyMember<TOwner>(memberOffset, std::integral_constant<bool, ColumnsOf<TOwner>::kHasKey>())) {
        return FieldSemantic::Key;
    }
    const DeclaredReference* declared = ColumnsOf<TOwner>::find(memberOffset);
    if (declared != nullptr) {
        flags = declared->flags;
        return FieldSemantic::Reference;
    }
    return FieldSemantic::Plain;
}

// Binds the kernel to a field-event emitter. The kernel owns ALL structural
// recursion; the policy only translates hooks into the emitter's duck-typed
// surface:
//   fieldBegin(name, TypeTag, FieldSemantic, RefFlags) + fieldEnum /
//   fieldEnd / arrayBegin(len) / arrayIndex(i) / arrayEnd / leaf(v)
// Records and pointer targets carry no events of their own - the protocol
// frames fields and arrays only.
template<class TEmitter>
struct FieldEventPolicy : PolicyBase<FieldEventPolicy<TEmitter>> {
    TEmitter emit;

    explicit FieldEventPolicy(TEmitter emit_) :
        emit(emit_) {
    }

    template<class TField, typename TValue, class TOwner>
    Control enterField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
        using Value = typename std::remove_cv<TValue>::type;
        const Control control = emit.fieldBegin(TField::name(),
                                                TypeTagOf<Value>::value,
                                                FieldSemanticsOf<TField>::kSemantic,
                                                FieldSemanticsOf<TField>::flags());
        // Part of the leaf type's description, never of the value: fires
        // regardless of the verdict, and an absent pointer target still
        // announces it.
        fieldEnumOf<Value>(emit);
        return control;
    }

    template<class TField, typename TValue, class TOwner>
    void leaveField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
        emit.fieldEnd();
    }

    Control enterSequence(LengthType length, const PathComponent&) {
        return emit.arrayBegin(length);
    }

    Control element(LengthType index, const PathComponent&) {
        emit.arrayIndex(index);
        return Control::Continue;
    }

    void leaveSequence(const PathComponent&) {
        emit.arrayEnd();
    }

    template<typename T>
    Control leaf(T& value, const PathComponent&) {
        emit.leaf(value);
        return Control::Continue;
    }
};

// One detached value under an emitter (a diff walk's single-side element
// tails): same kernel, synthetic element component.
template<class TEmitter, typename T>
inline void walkDetachedValue(T& value, TEmitter emitter) {
    FieldEventPolicy<TEmitter> policy{emitter};
    ValueWalk<FieldEventPolicy<TEmitter>> kernel{&policy};
    const PathComponent root{nullptr, nullptr, 0u, PathComponentType::Index};
    kernel.walkValue(value, &root);
}

struct FieldVisitorEmitter {
    FieldVisitor* sink;

    Control fieldBegin(const char* name, TypeTag tag, FieldSemantic semantic, RefFlags flags) {
        return sink->onFieldBegin(name, tag, semantic, flags);
    }

    void fieldEnd() {
        sink->onFieldEnd();
    }

    void fieldEnum(const EnumMetadata& metadata) {
        sink->onFieldEnum(metadata);
    }

    Control arrayBegin(LengthType length) {
        return sink->onArrayBegin(length);
    }

    void arrayIndex(LengthType index) {
        sink->onArrayIndex(index);
    }

    void arrayEnd() {
        sink->onArrayEnd();
    }

    void leaf(const float& v) {
        sink->onFloat(v);
    }

    void leaf(const std::uint8_t& v) {
        sink->onU8(v);
    }

    void leaf(const char& v) {
        sink->onU8(static_cast<std::uint8_t>(v));
    }

    void leaf(const std::uint16_t& v) {
        sink->onU16(v);
    }

    void leaf(const std::uint32_t& v) {
        sink->onU32(v);
    }

    void leaf(const std::uint64_t& v) {
        sink->onU64(v);
    }

    void leaf(const PersistentId& v) {
        sink->onPersistentId(v);
    }

    void leaf(const ObjectType& v) {
        sink->onObjectType(v);
    }

    template<class T>
    typename std::enable_if<!reflect::IsReflectable<T>::value, void>::type leaf(const T& v) {
        sink->onScalarBytes(&v, sizeof(T));
    }
};

// One resident unit's field tree, framed by onUnitBegin/onUnitEnd (keyed
// units additionally frame their table). An unrecognised unit emits the
// frame with no field events. Returns false when the visitor stopped the
// walk inside this unit: the frame still closes, the caller enters no
// further unit.
template<class TSchema>
inline bool fieldUnitBody(const Index& idx, const Image* image, FieldVisitor& sink) {
    sink.onUnitBegin(UnitKey{idx.type, idx.version, idx.id});
    TableFrameBeginDispatcher<FieldVisitor> frameBegin{&sink};
    TSchema::forUnit(idx.type, idx.version, frameBegin);
    FieldEventPolicy<FieldVisitorEmitter> policy{FieldVisitorEmitter{&sink}};
    // const_cast: the field walk is strictly read-only.
    UnitWalkDispatcher<FieldEventPolicy<FieldVisitorEmitter>> dispatch{const_cast<char*>(image->get(idx.offset(image->get(0)))),
                                                                       &policy};
    TSchema::forUnit(idx.type, idx.version, dispatch);
    TableFrameEndDispatcher<FieldVisitor> frameEnd{&sink};
    TSchema::forUnit(idx.type, idx.version, frameEnd);
    sink.onUnitEnd();
    return !dispatch.stopped;
}

}  // namespace walk
}  // namespace n2io
