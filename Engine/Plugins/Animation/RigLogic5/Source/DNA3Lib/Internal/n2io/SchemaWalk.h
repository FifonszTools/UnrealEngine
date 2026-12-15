// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The SCHEMA walk: the declared field tree of a (type, version) with no
// instance, descending by TYPE. Unlike a value walk it discloses the nested
// declarations of empty arrays and absent pointer targets.

#include "n2io/Columns.h"
#include "n2io/FieldWalk.h"
#include "n2io/Introspect.h"
#include "n2io/Macros.h"
#include "n2io/Reflection.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

namespace impl {

// The structural projection of one field: its Column's disposition and
// the group anchor it resolves to, read against the owner's key.
template<class TField, class TOwner, class TColumn, bool HasKey>
struct ColumnDispositionOf {
    typedef n2io::impl::ColumnMetadata<TOwner, HasKey, TColumn> Structure;

    static constexpr Disposition disposition() {
        return Structure::kPool          ? Disposition::Pool
               : Structure::kAnchor      ? Disposition::Anchor
               : Structure::kParallelTo  ? Disposition::ParallelTo
               : Structure::kMatrix      ? Disposition::Matrix
               : Structure::kKeyParallel ? Disposition::KeyParallel
                                         : Disposition::None;
    }
};

template<class TAnchorField>
struct AnchorIdentityOf {
    static constexpr const char* field() {
        return TAnchorField::name();
    }

    static FieldId fieldId() {
        return fieldIdOf<TAnchorField>();
    }
};

template<>
struct AnchorIdentityOf<void> {
    static constexpr const char* field() {
        return nullptr;
    }

    static FieldId fieldId() {
        return nullptr;
    }
};

// The anchor a disposition names, in disposition()'s order: none for a
// Pool, the field itself for Anchor, the ParallelTo endpoint, a matrix's
// rows anchor, the key for the keyed default, none otherwise; the columns
// anchor is a matrix's alone.
template<class TField, class TOwner, class TColumn, bool HasKey>
struct GroupAnchorOf {
    typedef n2io::impl::ColumnMetadata<TOwner, HasKey, TColumn> Structure;
    typedef typename std::conditional<
        Structure::kPool,
        void,
        typename std::conditional<Structure::kAnchor,
                                  TField,
                                  typename std::conditional<Structure::kParallelTo || Structure::kMatrix,
                                                            typename Structure::AnchorField,
                                                            typename std::conditional<Structure::kKeyParallel,
                                                                                      typename ColumnsOf<TOwner>::KeyField,
                                                                                      void>::type>::type>::type>::type
        AnchorField;
    typedef AnchorIdentityOf<AnchorField> Identity;
    typedef AnchorIdentityOf<typename Structure::ColumnAnchorField> ColumnIdentity;
};

template<class TField, class TOwner, bool Declared = n2io::impl::DeclaresColumn<TField>::value>
struct StructureOf {
    static constexpr Disposition disposition() {
        return Disposition::None;
    }

    static constexpr bool required() {
        return false;
    }

    static constexpr OwnershipScope ownershipScope() {
        return OwnershipScope::None;
    }

    static constexpr const char* anchorField() {
        return nullptr;
    }

    static FieldId anchorFieldId() {
        return nullptr;
    }

    static constexpr const char* columnAnchorField() {
        return nullptr;
    }

    static FieldId columnAnchorFieldId() {
        return nullptr;
    }
};

template<class TField, class TOwner>
struct StructureOf<TField, TOwner, true> {
    typedef ColumnDispositionOf<TField, TOwner, typename TField::Column, ColumnsOf<TOwner>::kHasKey> Column;
    typedef GroupAnchorOf<TField, TOwner, typename TField::Column, ColumnsOf<TOwner>::kHasKey> Group;

    static constexpr Disposition disposition() {
        return Column::disposition();
    }

    static constexpr bool required() {
        return Column::Structure::kRequired;
    }

    static constexpr OwnershipScope ownershipScope() {
        return n2io::impl::OwnershipScopeOf<typename TField::Column>::value;
    }

    static constexpr const char* anchorField() {
        return Group::Identity::field();
    }

    static FieldId anchorFieldId() {
        return Group::Identity::fieldId();
    }

    static constexpr const char* columnAnchorField() {
        return Group::ColumnIdentity::field();
    }

    static FieldId columnAnchorFieldId() {
        return Group::ColumnIdentity::fieldId();
    }
};

template<class TDirection>
struct ViaDirectionOf;

template<>
struct ViaDirectionOf<Forward> {
    static const ViaDirection value = ViaDirection::Forward;
};

template<>
struct ViaDirectionOf<Reverse> {
    static const ViaDirection value = ViaDirection::Reverse;
};

template<class TScope>
struct ValueScopeOf;

template<>
struct ValueScopeOf<WholeField> {
    static const ValueScope value = ValueScope::WholeField;
};

template<>
struct ValueScopeOf<EntryValue> {
    static const ValueScope value = ValueScope::EntryValue;
};

// Per-annotation fill: descriptions transcribe their endpoints, the rest
// contribute nothing.
template<class TAnnotation>
struct DescriptionFiller {
    static void fill(FieldDescription*, std::uint32_t&) {
    }
};

template<class TForeign, class TDirection, class TRefField, class TSource, class TTarget>
inline void fillDescription(DescriptionType type, FieldDescription* out, std::uint32_t& i) {
    out[i].type = type;
    out[i].foreignField = TForeign::name();
    out[i].foreignFieldId = fieldIdOf<TForeign>();
    out[i].viaField = TRefField::name();
    out[i].viaFieldId = fieldIdOf<TRefField>();
    out[i].direction = ViaDirectionOf<TDirection>::value;
    out[i].sourceScope = ValueScopeOf<TSource>::value;
    out[i].targetScope = ValueScopeOf<TTarget>::value;
    ++i;
}

template<class TForeign, class TDirection, class TRefField, class TSource, class TTarget>
struct DescriptionFiller<CorrespondsTo<TForeign, Via<TDirection, TRefField>, TSource, TTarget>> {
    static void fill(FieldDescription* out, std::uint32_t& i) {
        fillDescription<TForeign, TDirection, TRefField, TSource, TTarget>(DescriptionType::CorrespondsTo, out, i);
    }
};

template<class TForeign, class TDirection, class TRefField, class TSource, class TTarget>
struct DescriptionFiller<IndicesInto<TForeign, Via<TDirection, TRefField>, TSource, TTarget>> {
    static void fill(FieldDescription* out, std::uint32_t& i) {
        fillDescription<TForeign, TDirection, TRefField, TSource, TTarget>(DescriptionType::IndicesInto, out, i);
    }
};

template<class TList>
struct DescriptionsOf;

// Pack expansion, not suffix recursion: one instantiation per annotation
// list.
template<class... TAnnotations>
struct DescriptionsOf<TypeList<TAnnotations...>> {
    static const std::size_t kLength = MetadataList<TAnnotations...>::kNumDescriptions;

    static const FieldDescription* descriptions(std::uint32_t& length) {
        struct Holder {
            FieldDescription entries[kLength == 0 ? 1 : kLength];

            Holder() {
                entries[0].type = DescriptionType::CorrespondsTo;
                entries[0].foreignField = nullptr;
                entries[0].foreignFieldId = nullptr;
                entries[0].viaField = nullptr;
                entries[0].viaFieldId = nullptr;
                entries[0].direction = ViaDirection::Forward;
                entries[0].sourceScope = ValueScope::WholeField;
                entries[0].targetScope = ValueScope::WholeField;
                std::uint32_t i = 0;
                N2IO_UNUSED(i);
                using expander = int[];
                (void)expander{0, (DescriptionFiller<TAnnotations>::fill(entries, i), 0)...};
            }
        };
        static const Holder holder;
        length = static_cast<std::uint32_t>(kLength);
        return holder.entries;
    }
};

template<class... TAnnotations>
const std::size_t DescriptionsOf<TypeList<TAnnotations...>>::kLength;

}  // namespace impl

// Everything the schema declares about TField of TOwner, as one record.
template<class TField, class TOwner>
inline FieldMetadata fieldMetadataOf() {
    using Value = typename std::remove_cv<typename TField::Value>::type;
    using Leaf = typename std::remove_cv<typename LeafOf<Value>::type>::type;
    using AnnotationList = typename n2io::impl::MetadataOf<TField>::type;
    FieldMetadata metadata{};
    // The schema walk holds no stored owner to read the field's position
    // on, so it reads it on one of its own, which the owner is
    // value-initialised for; kOffset is a column's alone.
    typename TField::Owner owner{};
    metadata.field = TField::name();
    metadata.fieldId = fieldIdOf<TField>();
    metadata.leafType = TypeTagOf<Value>::value;
    metadata.leafEncoding = LeafEncodingOf<Leaf>::value;
    metadata.offset = static_cast<std::uint32_t>(offsetOf(reinterpret_cast<const char*>(&owner), TField::of(owner)));
    metadata.size = static_cast<std::uint32_t>(sizeof(Value));
    metadata.leafSize = static_cast<std::uint32_t>(sizeof(Leaf));
    metadata.leafAlignment = static_cast<std::uint32_t>(alignof(Leaf));
    metadata.semantic = FieldSemanticsOf<TField>::kSemantic;
    metadata.flags = FieldSemanticsOf<TField>::flags();
    metadata.targetObjectType = FieldSemanticsOf<TField>::targetObjectType();
    metadata.disposition = impl::StructureOf<TField, TOwner>::disposition();
    metadata.required = impl::StructureOf<TField, TOwner>::required();
    metadata.ownershipScope = impl::StructureOf<TField, TOwner>::ownershipScope();
    metadata.anchorField = impl::StructureOf<TField, TOwner>::anchorField();
    metadata.anchorFieldId = impl::StructureOf<TField, TOwner>::anchorFieldId();
    metadata.columnAnchorField = impl::StructureOf<TField, TOwner>::columnAnchorField();
    metadata.columnAnchorFieldId = impl::StructureOf<TField, TOwner>::columnAnchorFieldId();
    metadata.binding = n2io::impl::BindingRecordOf<typename FieldSemanticsOf<TField>::Binding>::declared();
    metadata.displayName = AnnotationList::kDisplayName;
    metadata.nameUniqueness = AnnotationList::kNameUniqueness;
    metadata.descriptions = impl::DescriptionsOf<typename AnnotationList::Annotations>::descriptions(metadata.descriptionLength);
    return metadata;
}

namespace impl {

// fieldEnumOf's emitter surface over a SchemaVisitor.
struct SchemaEnumEmitter {
    SchemaVisitor* sink;

    void fieldEnum(const EnumMetadata& metadata) {
        sink->onFieldEnum(metadata);
    }
};

template<class TField, class TOwner>
void schemaField(SchemaVisitor& sink);

template<class TOwner, class TList>
struct SchemaFieldsOf;

// The wrapper chain + leaf of a field's VALUE TYPE. Dynamic arrays frame
// with declaredLength 0 (the schema declares no length), native T[N] with
// N; pointer targets walk inline; slot maps disclose their two
// projections through the same synthetic descriptors the value walks use.
template<typename T, bool Described = reflect::HasFields<T>::value>
struct SchemaValueOf {
    static void walk(SchemaVisitor& sink) {
        SchemaFieldsOf<T, typename reflect::PlacedFields<typename Reflect<T>::Fields::List>::type>::walk(sink);
    }
};

template<class TOwner, class... TFields>
struct SchemaFieldsOf<TOwner, TypeList<TFields...>> {
    static void walk(SchemaVisitor& sink) {
        N2IO_UNUSED(sink);
        using expander = int[];
        (void)expander{0, (schemaField<TFields, TOwner>(sink), 0)...};
    }
};

template<typename T>
struct SchemaValueOf<T, false> {
    static void walk(SchemaVisitor&) {
    }
};

template<typename U>
struct SchemaValueOf<Array<U>, false> {
    static void walk(SchemaVisitor& sink) {
        sink.onArrayBegin(0u);
        SchemaValueOf<typename std::remove_cv<U>::type>::walk(sink);
        sink.onArrayEnd();
    }
};

template<typename U>
struct SchemaValueOf<Pointer<U>, false> {
    static void walk(SchemaVisitor& sink) {
        // Optionality is declared: the target's declaration frames.
        sink.onTargetBegin();
        SchemaValueOf<typename std::remove_cv<U>::type>::walk(sink);
        sink.onTargetEnd();
    }
};

template<typename U, std::size_t N>
struct SchemaValueOf<U[N], false> {
    static void walk(SchemaVisitor& sink) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        sink.onArrayBegin(static_cast<LengthType>(N));
        N2IO_IGNORE_USELESS_CAST_POP
        SchemaValueOf<typename std::remove_cv<U>::type>::walk(sink);
        sink.onArrayEnd();
    }
};

template<std::uint16_t OTV>
struct SchemaValueOf<SlotMap<OTV>, false> {
    static void walk(SchemaVisitor& sink) {
        schemaField<SlotMapIdsField<OTV>, SlotMap<OTV>>(sink);
        schemaField<SlotMapOrdinalToSlotField<OTV>, SlotMap<OTV>>(sink);
    }
};

template<class TField, class TOwner>
void schemaField(SchemaVisitor& sink) {
    sink.onFieldBegin(fieldMetadataOf<TField, TOwner>());
    SchemaEnumEmitter enums{&sink};
    fieldEnumOf<typename std::remove_cv<typename TField::Value>::type>(enums);
    SchemaValueOf<typename std::remove_cv<typename TField::Value>::type>::walk(sink);
    sink.onFieldEnd();
}

}  // namespace impl

namespace impl {

// The declared DependsOn edges, one event per dependency target.
template<class TList>
struct EmitUnitDependencies;

template<class... TDeps>
struct EmitUnitDependencies<DependencyList<TDeps...>> {
    static void emit(SchemaVisitor& sink) {
        N2IO_UNUSED(sink);
        using expander = int[];
        (void)expander{0, (sink.onUnitDependency(TDeps::Unit::type()), 0)...};
    }
};

}  // namespace impl

// One unit type's declared tree, framed by onUnitBegin/onUnitEnd (keyed
// units additionally frame their table, as on the field walk).
template<class TUnit>
inline void schemaUnitBody(SchemaVisitor& sink) {
    sink.onUnitBegin(unitMetadataOf<TUnit>());
    impl::EmitUnitDependencies<typename TUnit::DependsOn>::emit(sink);
    tableFrameBegin<TUnit>(sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    impl::SchemaFieldsOf<TUnit, typename reflect::PlacedFields<typename Reflect<TUnit>::Fields::List>::type>::walk(sink);
    tableFrameEnd<TUnit>(sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    sink.onUnitEnd();
}

template<class TVisitor>
struct SchemaUnitDispatcher {
    TVisitor* sink;

    template<class TUnit>
    void operator()() {
        schemaUnitBody<TUnit>(*sink);
    }
};

}  // namespace walk
}  // namespace n2io
