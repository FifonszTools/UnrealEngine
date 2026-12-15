// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The generic TABLE walks: per-unit key-table events (TableVisitor read
// surface, TableEditor edit surface), owner-anchor discovery on BOTH
// capabilities, table framing for field walks, and the partition iteration
// every scope driver shares. The schema is the registry - consumers never
// keep a table list.

#include "n2io/Buffer.h"
#include "n2io/Columns.h"
#include "n2io/Filter.h"
#include "n2io/ImageImpl.h"
#include "n2io/Introspect.h"
#include "n2io/Manifest.h"
#include "n2io/Reflection.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/UnitRanges.h"
#include "n2io/Utils.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

// Keyed units frame onTableBegin/onTableEnd inside the unit frame. Templated
// on the sink: field and diff visitors share the event names.
template<class TUnit, class TSink>
inline void tableFrameBegin(TSink& sink, std::true_type /*keyed*/) {
    sink.onTableBegin(TUnit::unitLabel(), ColumnsOf<TUnit>::KeyField::Value::objectType());
}

template<class TUnit, class TSink>
inline void tableFrameBegin(TSink& /*sink*/, std::false_type /*keyed*/) {
}

template<class TUnit, class TSink>
inline void tableFrameEnd(TSink& sink, std::true_type /*keyed*/) {
    sink.onTableEnd();
}

template<class TUnit, class TSink>
inline void tableFrameEnd(TSink& /*sink*/, std::false_type /*keyed*/) {
}

template<class TSink>
struct TableFrameBeginDispatcher {
    TSink* sink;

    template<class TUnit>
    void operator()() {
        tableFrameBegin<TUnit>(*sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    }
};

template<class TSink>
struct TableFrameEndDispatcher {
    TSink* sink;

    template<class TUnit>
    void operator()() {
        tableFrameEnd<TUnit>(*sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    }
};

// The declared DisplayName column of the unit the walk has resolved (an
// empty handle when undeclared), on the image's capability.
template<class TUnit, class TImage>
inline Buffer<n2io::impl::ConstAsImage<Buffer<char>, TImage>> keyTableNames(const UnitGeneration* unit,
                                                                            TImage image,
                                                                            AbsOffType unitOffset,
                                                                            ObjectType type,
                                                                            std::true_type /*named*/) {
    return n2io::impl::BufferOf<Buffer<char>, TableColumnOf<TUnit, ColumnsOf<TUnit>::kDisplayNameOffset>>::at(unit,
                                                                                                              image,
                                                                                                              unitOffset,
                                                                                                              type);
}

template<class TUnit, class TImage>
inline Buffer<n2io::impl::ConstAsImage<Buffer<char>, TImage>> keyTableNames(const UnitGeneration* /*unit*/,
                                                                            TImage /*image*/,
                                                                            AbsOffType /*unitOffset*/,
                                                                            ObjectType /*type*/,
                                                                            std::false_type /*named*/) {
    return {};
}

template<class TUnit, bool Declared = ColumnsOf<TUnit>::kHasDisplayName>
struct DisplayNameFieldNameOf {
    static constexpr const char* name() {
        return nullptr;
    }
};

template<class TUnit>
struct DisplayNameFieldNameOf<TUnit, true> {
    static constexpr const char* name() {
        return ColumnsOf<TUnit>::DisplayNameInfo::Field::name();
    }
};

// One KeyTableMetadata - identity, location and the declared columns; the
// data surface travels as event parameters on both capabilities.
template<class TUnit>
inline KeyTableMetadata keyTableMetadataOf(UnitId id) {
    KeyTableMetadata metadata;
    metadata.table = TUnit::unitLabel();
    metadata.unit = TUnit::type();
    metadata.version = TUnit::version();
    metadata.assigns = ColumnsOf<TUnit>::KeyField::Value::objectType();
    metadata.unitId = id;
    metadata.partitioned = std::is_same<typename TUnit::Distribution, Partitioned>::value;
    metadata.displayNameField = DisplayNameFieldNameOf<TUnit>::name();
    metadata.displayNameFieldId = fieldIdOf<typename ColumnsOf<TUnit>::DisplayNameInfo::Field>();
    metadata.nameUniqueness = ColumnsOf<TUnit>::kNameUniqueness;
    metadata.columns = ColumnsOf<TUnit>::referenceColumns();
    metadata.numColumns = ColumnsOf<TUnit>::kReferenceColumnsLength;
    return metadata;
}

// How a step of a table walk ended: Sink - an event answered false;
// Diverged - the walk's own stop at a diverged table; None - the walk goes
// on. Sink is the zero value, as an event's false is - the order under
// which a walk that goes on pays no instruction for the stop (measured,
// gcc 11 and clang 14) - so a value-initialized WalkStop reads stopped.
enum class WalkStop : std::uint8_t {
    Sink,
    Diverged,
    None
};

// Owner-anchor discovery, shared by both capabilities: one event per
// anchor group's OwnerRef column per owner INSTANCE - a keyless owner's
// (unit or record) flat column once, a keyed table's ragged column once
// per entry on the edit capability alone (a key-parallel flat OwnerRef
// column names the keyed record's own owner and rides the key cascade: not
// an anchor). Each event carries
// the path of the column it hands out (the record hops and the entry
// subscript included). Positions are re-read from the image before every
// event: an editor may erase through the handle, and the shifted payloads
// move every later inner header. TOwnersFn binds an absolute offset to the
// capability's buffer type; its kEdit selects the erase events (an
// ErasedWithTarget / OwnedList array column per instance, a record array's
// scalar ErasedWithTarget / OwnerRef columns before its records), which the
// read capability neither fires nor instantiates.
template<class TOwner>
inline bool ownerAnchorColumn(const DeclaredReference& ref, bool keyed) {
    if (!anyOf(ref.flags, RefFlags::OwnerRef) || (keyed ? !ref.ragged : !ref.flat)) {
        return false;
    }
    return ColumnsOf<TOwner>::findAnchor(ref.offset) != nullptr;
}

inline bool erasedEntryColumn(const DeclaredReference& ref, bool keyed) {
    return anyOf(ref.flags, RefFlags::ErasedWithTarget | RefFlags::OwnedList) && (keyed ? ref.ragged : (ref.flat || ref.ragged));
}

inline bool erasedRecordColumn(const DeclaredReference& ref) {
    return !ref.flat && !ref.ragged && anyOf(ref.flags, RefFlags::ErasedWithTarget | RefFlags::OwnerRef);
}

inline OwnerAnchorMetadata ownerAnchorMetadataOf(const DeclaredReference& ref,
                                                 UnitType unit,
                                                 UnitId id,
                                                 const PathComponent* path) {
    OwnerAnchorMetadata metadata;
    metadata.field = ref.field;
    metadata.fieldId = ref.fieldId;
    metadata.unit = unit;
    metadata.unitId = id;
    metadata.flags = ref.flags;
    metadata.targetObjectType = ref.targetObjectType;
    metadata.ownershipScope = ref.ownershipScope;
    metadata.path = path;
    return metadata;
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop ownerAnchorEventsOf(const Image* image,
                                    UnitType unit,
                                    UnitId id,
                                    AbsOffType ownerAbs,
                                    const PathComponent* parent,
                                    TSink& sink,
                                    TOwnersFn ownersOf,
                                    std::false_type /*keyless*/) {
    N2IO_UNUSED(image);
    for (std::size_t r = 0; r < ColumnsOf<TOwner>::kReferenceColumnsLength; ++r) {
        const DeclaredReference ref = ColumnsOf<TOwner>::referenceColumns()[r];
        if (!ownerAnchorColumn<TOwner>(ref, false)) {
            continue;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType column = ownerAbs + static_cast<AbsOffType>(ref.offset);
        N2IO_IGNORE_USELESS_CAST_POP
        const PathComponent member{parent, ref.field, 0u, PathComponentType::Member};
        const std::uint64_t captured = ownersOf.capture();
        if (!sink.onOwnerAnchor(ownerAnchorMetadataOf(ref, unit, id, &member), ownersOf(column))) {
            return WalkStop::Sink;
        }
        const WalkStop stop = ownersOf.stopPast(captured, ownerAbs, sizeof(TOwner));
        if (stop != WalkStop::None) {
            return stop;
        }
    }
    return WalkStop::None;
}

// A populated ragged column beside a key follows the key row for row; the
// transit state of a Propagation::Off edit does not.
template<class TOwner, bool Keyed = IsKeyedTable<TOwner>::value>
struct RowAlignment {
    static bool aligned(const Image*, AbsOffType, AbsOffType) {
        return true;
    }
};

template<class TOwner>
struct RowAlignment<TOwner, true> {
    static bool aligned(const Image* image, AbsOffType ownerAbs, AbsOffType column) {
        const auto* outer = reinterpret_cast<const Array<Array<PersistentId>>*>(image->get(column));
        const auto& owner = *reinterpret_cast<const TOwner*>(image->get(ownerAbs));
        return outer->length() == 0u || outer->length() == ColumnsOf<TOwner>::KeyField::of(owner).ids.length();
    }
};

template<class TOwner>
inline bool rowAligned(const Image* image, AbsOffType ownerAbs, AbsOffType column) {
    return RowAlignment<TOwner>::aligned(image, ownerAbs, column);
}

// One `event(entry path, inner list offset)` per inner list of the ragged
// `column` of the owner at `ownerAbs`, on the edit capability; the stop an
// event returns where one stops, Diverged, ahead of the first, where the
// rows are not aligned.
template<class TOwner, class TEvent>
inline WalkStop raggedColumnEvents(const Image* image,
                                   AbsOffType ownerAbs,
                                   AbsOffType column,
                                   const PathComponent& member,
                                   TEvent event) {
    if (!rowAligned<TOwner>(image, ownerAbs, column)) {
        return WalkStop::Diverged;
    }
    for (LengthType e = 0;; ++e) {
        const auto* outer = reinterpret_cast<const Array<Array<PersistentId>>*>(image->get(column));
        if (e >= outer->length()) {
            break;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType innerAbs =
            column + static_cast<AbsOffType>(outer->offset()) + static_cast<AbsOffType>(e) * sizeof(Array<PersistentId>);
        N2IO_IGNORE_USELESS_CAST_POP
        const PathComponent entry{&member, nullptr, e, PathComponentType::Index};
        const WalkStop stop = event(entry, innerAbs);
        if (stop != WalkStop::None) {
            return stop;
        }
    }
    return WalkStop::None;
}

// A keyed entry's anchor list on the edit capability: one event per entry.
template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop keyedAnchorColumnEvents(const Image* image,
                                        const DeclaredReference& ref,
                                        UnitType unit,
                                        UnitId id,
                                        AbsOffType ownerAbs,
                                        AbsOffType column,
                                        const PathComponent& member,
                                        TSink& sink,
                                        TOwnersFn ownersOf,
                                        std::true_type /*edit*/) {
    const auto anchor = [&](const PathComponent& entry, AbsOffType innerAbs) {
        const std::uint64_t captured = ownersOf.capture();
        if (!sink.onOwnerAnchor(ownerAnchorMetadataOf(ref, unit, id, &entry), ownersOf(innerAbs))) {
            return WalkStop::Sink;
        }
        return ownersOf.stopPast(captured, column, sizeof(Array<Array<PersistentId>>));
    };
    return raggedColumnEvents<TOwner>(image, ownerAbs, column, member, anchor);
}

// On the read capability the unit's onKeyTable has handed the lists through
// `references`: no event, only the alignment judgement that stops the walk.
template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop keyedAnchorColumnEvents(const Image* image,
                                        const DeclaredReference&,
                                        UnitType,
                                        UnitId,
                                        AbsOffType ownerAbs,
                                        AbsOffType column,
                                        const PathComponent&,
                                        TSink&,
                                        TOwnersFn,
                                        std::false_type /*read*/) {
    return rowAligned<TOwner>(image, ownerAbs, column) ? WalkStop::None : WalkStop::Diverged;
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop ownerAnchorEventsOf(const Image* image,
                                    UnitType unit,
                                    UnitId id,
                                    AbsOffType ownerAbs,
                                    const PathComponent* parent,
                                    TSink& sink,
                                    TOwnersFn ownersOf,
                                    std::true_type /*keyed*/) {
    for (std::size_t r = 0; r < ColumnsOf<TOwner>::kReferenceColumnsLength; ++r) {
        const DeclaredReference ref = ColumnsOf<TOwner>::referenceColumns()[r];
        if (!ownerAnchorColumn<TOwner>(ref, true)) {
            continue;
        }
        const PathComponent member{parent, ref.field, 0u, PathComponentType::Member};
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType column = ownerAbs + static_cast<AbsOffType>(ref.offset);
        N2IO_IGNORE_USELESS_CAST_POP
        const WalkStop stop = keyedAnchorColumnEvents<TOwner>(image,
                                                              ref,
                                                              unit,
                                                              id,
                                                              ownerAbs,
                                                              column,
                                                              member,
                                                              sink,
                                                              ownersOf,
                                                              std::integral_constant<bool, TOwnersFn::kEdit>{});
        if (stop != WalkStop::None) {
            return stop;
        }
    }
    return WalkStop::None;
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop erasedEntryEventsOf(const Image* image,
                                    UnitType unit,
                                    UnitId id,
                                    AbsOffType ownerAbs,
                                    const PathComponent* parent,
                                    TSink& sink,
                                    TOwnersFn ownersOf,
                                    std::true_type /*edit*/) {
    const bool keyed = ColumnsOf<TOwner>::kHasKey;
    for (std::size_t r = 0; r < ColumnsOf<TOwner>::kReferenceColumnsLength; ++r) {
        const DeclaredReference ref = ColumnsOf<TOwner>::referenceColumns()[r];
        if (!erasedEntryColumn(ref, keyed)) {
            continue;
        }
        const PathComponent member{parent, ref.field, 0u, PathComponentType::Member};
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType column = ownerAbs + static_cast<AbsOffType>(ref.offset);
        N2IO_IGNORE_USELESS_CAST_POP
        if (ref.flat) {
            const std::uint64_t captured = ownersOf.capture();
            if (!sink.onErasedWithTarget(ownerAnchorMetadataOf(ref, unit, id, &member), ownersOf(column))) {
                return WalkStop::Sink;
            }
            const WalkStop stop = ownersOf.stopPast(captured, ownerAbs, sizeof(TOwner));
            if (stop != WalkStop::None) {
                return stop;
            }
            continue;
        }
        const auto erased = [&](const PathComponent& entry, AbsOffType innerAbs) {
            const std::uint64_t captured = ownersOf.capture();
            if (!sink.onErasedWithTarget(ownerAnchorMetadataOf(ref, unit, id, &entry), ownersOf(innerAbs))) {
                return WalkStop::Sink;
            }
            return ownersOf.stopPast(captured, column, sizeof(Array<Array<PersistentId>>));
        };
        const WalkStop stop = raggedColumnEvents<TOwner>(image, ownerAbs, column, member, erased);
        if (stop != WalkStop::None) {
            return stop;
        }
    }
    return WalkStop::None;
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop erasedEntryEventsOf(const Image*,
                                    UnitType,
                                    UnitId,
                                    AbsOffType,
                                    const PathComponent*,
                                    TSink&,
                                    TOwnersFn,
                                    std::false_type /*read*/) {
    return WalkStop::None;
}

// The record array's scalar erase columns, one RecordCells handle each,
// before any record is entered.
template<class TRecord, class TSink, class TOwnersFn>
inline WalkStop erasedRecordEventsOf(UnitType unit,
                                     UnitId id,
                                     AbsOffType arrayAbs,
                                     const PathComponent* parent,
                                     TSink& sink,
                                     TOwnersFn ownersOf,
                                     std::true_type /*edit, described element*/) {
    for (std::size_t r = 0; r < ColumnsOf<TRecord>::kReferenceColumnsLength; ++r) {
        const DeclaredReference ref = ColumnsOf<TRecord>::referenceColumns()[r];
        if (!erasedRecordColumn(ref)) {
            continue;
        }
        RecordCells records = ownersOf.records(arrayAbs, sizeof(TRecord), ref.offset);
        const std::uint64_t captured = ownersOf.capture();
        if (!sink.onErasedWithTargetRecords(ownerAnchorMetadataOf(ref, unit, id, parent), &records)) {
            return WalkStop::Sink;
        }
        const WalkStop stop = ownersOf.stopPast(captured, arrayAbs, sizeof(Array<TRecord>));
        if (stop != WalkStop::None) {
            return stop;
        }
    }
    return WalkStop::None;
}

template<class TRecord, class TSink, class TOwnersFn>
inline WalkStop erasedRecordEventsOf(UnitType, UnitId, AbsOffType, const PathComponent*, TSink&, TOwnersFn, std::false_type) {
    return WalkStop::None;
}

// Records below the unit that may carry owner anchors: a described type
// with an OwnerRef column in one of its anchor groups, or one reaching such
// a record through Array / Pointer wrappers. The compile-time prune of the
// record walk: an owner whose fields reach none instantiates no walk. The
// edit capability's prune adds the erase columns (ReachesErasedEntries).
template<class T, bool Described = reflect::HasFields<T>::value>
struct ReachesOwnerAnchors;

template<class T, bool Described = reflect::HasFields<T>::value>
struct ReachesErasedEntries;

template<class TOwner, bool HasKey, class TList>
struct AnyGroupOwnerRef;

template<class TOwner, bool HasKey>
struct AnyGroupOwnerRef<TOwner, HasKey, TypeList<>> {
    static const bool value = false;
};

template<class TOwner, bool HasKey, class THead, class... TTail>
struct AnyGroupOwnerRef<TOwner, HasKey, TypeList<THead, TTail...>> {
    static const bool value = n2io::impl::OwnershipScopeOf<THead>::value == OwnershipScope::Entry ||
                              AnyGroupOwnerRef<TOwner, HasKey, TypeList<TTail...>>::value;
};

template<class V, bool Wrapped = walk::impl::StripWrapper<V>::kStripped>
struct ValueReachesOwnerAnchors {
    static const bool value = ReachesOwnerAnchors<V>::value;
};

template<class V>
struct ValueReachesOwnerAnchors<V, true> {
    static const bool value = ValueReachesOwnerAnchors<typename walk::impl::StripWrapper<V>::type>::value;
};

template<class TList>
struct FieldsReachOwnerAnchors;

template<>
struct FieldsReachOwnerAnchors<TypeList<>> {
    static const bool value = false;
};

template<class THead, class... TTail>
struct FieldsReachOwnerAnchors<TypeList<THead, TTail...>> {
    static const bool value =
        ValueReachesOwnerAnchors<typename THead::Value>::value || FieldsReachOwnerAnchors<TypeList<TTail...>>::value;
};

template<class T>
struct ReachesOwnerAnchors<T, true> {
    static const bool value =
        AnyGroupOwnerRef<T,
                         ColumnsOf<T>::kHasKey,
                         typename n2io::impl::DeclaredColumnsIn<TypeList<>, typename Reflect<T>::Fields::List>::type>::value ||
        FieldsReachOwnerAnchors<typename Reflect<T>::Fields::List>::value;
};

template<class T>
struct ReachesOwnerAnchors<T, false> {
    static const bool value = false;
};

template<class TOwner, bool HasKey, class TList>
struct AnyErasedEntryColumn;

template<class TOwner, bool HasKey>
struct AnyErasedEntryColumn<TOwner, HasKey, TypeList<>> {
    static const bool value = false;
};

template<class TOwner, bool HasKey, class THead, class... TTail>
struct AnyErasedEntryColumn<TOwner, HasKey, TypeList<THead, TTail...>> {
    typedef typename std::remove_cv<typename THead::Field::Value>::type Value;
    static const bool kErases = anyOf(n2io::impl::RefFlagsOf<THead>::value, RefFlags::ErasedWithTarget | RefFlags::OwnedList);
    static const bool kFlat = std::is_same<Value, Array<PersistentId>>::value;
    static const bool kRagged = std::is_same<Value, Array<Array<PersistentId>>>::value;
    static const bool value =
        (kErases && (HasKey ? kRagged : (kFlat || kRagged))) || AnyErasedEntryColumn<TOwner, HasKey, TypeList<TTail...>>::value;
};

// A described type's scalar erase columns, false for every other type.
template<class T, bool Described = reflect::HasFields<T>::value>
struct HasErasedRecordColumns {
    static const bool value = false;
};

template<class T>
struct HasErasedRecordColumns<T, true> {
    static const bool value = ColumnsOf<T>::kErasesRecord;
};

template<class V, bool Wrapped = walk::impl::StripWrapper<V>::kStripped>
struct ValueReachesErasedEntries {
    static const bool value = ReachesErasedEntries<V>::value;
};

// An Array element's scalar erase columns are the array's event; any other
// wrapper only descends.
template<class V>
struct ValueReachesErasedEntries<V, true> {
    typedef typename walk::impl::StripWrapper<V>::type Element;
    static const bool value =
        (reflect::IsArray<V>::value && HasErasedRecordColumns<Element>::value) || ValueReachesErasedEntries<Element>::value;
};

template<class TList>
struct FieldsReachErasedEntries;

template<>
struct FieldsReachErasedEntries<TypeList<>> {
    static const bool value = false;
};

template<class THead, class... TTail>
struct FieldsReachErasedEntries<TypeList<THead, TTail...>> {
    static const bool value =
        ValueReachesErasedEntries<typename THead::Value>::value || FieldsReachErasedEntries<TypeList<TTail...>>::value;
};

template<class T>
struct ReachesErasedEntries<T, true> {
    static const bool value =
        AnyErasedEntryColumn<
            T,
            ColumnsOf<T>::kHasKey,
            typename n2io::impl::DeclaredColumnsIn<TypeList<>, typename Reflect<T>::Fields::List>::type>::value ||
        FieldsReachErasedEntries<typename Reflect<T>::Fields::List>::value;
};

template<class T>
struct ReachesErasedEntries<T, false> {
    static const bool value = false;
};

// What a capability's walk descends for: the owner anchors, plus the erase
// columns on the edit capability.
template<class V, bool Edit>
struct ValueReachesTableEvents {
    static const bool value = ValueReachesOwnerAnchors<V>::value || (Edit && ValueReachesErasedEntries<V>::value);
};

template<class TList, bool Edit>
struct FieldsReachTableEvents {
    static const bool value = FieldsReachOwnerAnchors<TList>::value || (Edit && FieldsReachErasedEntries<TList>::value);
};

template<class TValue, class TSink, class TOwnersFn>
WalkStop ownerAnchorsBelow(const Image* image,
                           UnitType unit,
                           UnitId id,
                           AbsOffType abs,
                           const PathComponent* parent,
                           TSink& sink,
                           TOwnersFn ownersOf);

template<class TRecord, class TSink, class TOwnersFn>
WalkStop recordOwnerAnchors(const Image* image,
                            UnitType unit,
                            UnitId id,
                            AbsOffType abs,
                            const PathComponent* parent,
                            TSink& sink,
                            TOwnersFn ownersOf);

template<class TOwner, class TList>
struct FieldOwnerAnchors;

template<class TOwner>
struct FieldOwnerAnchors<TOwner, TypeList<>> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image*, UnitType, UnitId, AbsOffType, const PathComponent*, TSink&, TOwnersFn) {
        return WalkStop::None;
    }
};

template<class TOwner, class THead, class... TTail>
struct FieldOwnerAnchors<TOwner, TypeList<THead, TTail...>> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image* image,
                         UnitType unit,
                         UnitId id,
                         AbsOffType ownerAbs,
                         const PathComponent* parent,
                         TSink& sink,
                         TOwnersFn ownersOf) {
        const WalkStop stop =
            field(image,
                  unit,
                  id,
                  ownerAbs,
                  parent,
                  sink,
                  ownersOf,
                  std::integral_constant<bool, ValueReachesTableEvents<typename THead::Value, TOwnersFn::kEdit>::value>{});
        if (stop != WalkStop::None) {
            return stop;
        }
        return FieldOwnerAnchors<TOwner, TypeList<TTail...>>::walk(image, unit, id, ownerAbs, parent, sink, ownersOf);
    }

    // A plain field spells no kOffset: its position is read through the
    // descriptor's access surface on the owner's current bytes.
    template<class TSink, class TOwnersFn>
    static WalkStop field(const Image* image,
                          UnitType unit,
                          UnitId id,
                          AbsOffType ownerAbs,
                          const PathComponent* parent,
                          TSink& sink,
                          TOwnersFn ownersOf,
                          std::true_type) {
        const auto& owner = *reinterpret_cast<const TOwner*>(image->get(ownerAbs));
        const auto* ownerBytes = reinterpret_cast<const char*>(&owner);
        const auto* fieldBytes = reinterpret_cast<const char*>(&THead::of(owner));
        N2IO_IGNORE_USELESS_CAST_PUSH
        const AbsOffType fieldAbs = ownerAbs + static_cast<AbsOffType>(fieldBytes - ownerBytes);
        N2IO_IGNORE_USELESS_CAST_POP
        const PathComponent member{parent, THead::name(), 0u, PathComponentType::Member};
        return ownerAnchorsBelow<typename std::remove_cv<typename THead::Value>::type>(image,
                                                                                       unit,
                                                                                       id,
                                                                                       fieldAbs,
                                                                                       &member,
                                                                                       sink,
                                                                                       ownersOf);
    }

    template<class TSink, class TOwnersFn>
    static WalkStop field(const Image*, UnitType, UnitId, AbsOffType, const PathComponent*, TSink&, TOwnersFn, std::false_type) {
        return WalkStop::None;
    }
};

// The value at `abs` by its wrapper chain: every element / row / target
// that is a record gets its own anchors and its interior walked. Lengths
// and offsets are re-read per step (the sink may edit).
template<class TValue, bool Described = reflect::HasFields<TValue>::value>
struct OwnerAnchorsIn {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image*, UnitType, UnitId, AbsOffType, const PathComponent*, TSink&, TOwnersFn) {
        return WalkStop::None;
    }
};

template<class TRecord>
struct OwnerAnchorsIn<TRecord, true> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image* image,
                         UnitType unit,
                         UnitId id,
                         AbsOffType abs,
                         const PathComponent* parent,
                         TSink& sink,
                         TOwnersFn ownersOf) {
        return recordOwnerAnchors<TRecord>(image, unit, id, abs, parent, sink, ownersOf);
    }
};

template<class U>
struct OwnerAnchorsIn<Array<U>, false> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image* image,
                         UnitType unit,
                         UnitId id,
                         AbsOffType abs,
                         const PathComponent* parent,
                         TSink& sink,
                         TOwnersFn ownersOf) {
        typedef typename std::remove_cv<U>::type Element;
        const WalkStop erased = erasedRecordEventsOf<Element>(unit,
                                                              id,
                                                              abs,
                                                              parent,
                                                              sink,
                                                              ownersOf,
                                                              std::integral_constant < bool,
                                                              TOwnersFn::kEdit&& HasErasedRecordColumns<Element>::value > {});
        if (erased != WalkStop::None) {
            return erased;
        }
        for (LengthType e = 0;; ++e) {
            const auto* array = reinterpret_cast<const Array<U>*>(image->get(abs));
            if (e >= array->length()) {
                return WalkStop::None;
            }
            N2IO_IGNORE_USELESS_CAST_PUSH
            const AbsOffType element = abs + static_cast<AbsOffType>(array->offset()) + static_cast<AbsOffType>(e) * sizeof(U);
            N2IO_IGNORE_USELESS_CAST_POP
            const PathComponent index{parent, nullptr, e, PathComponentType::Index};
            const WalkStop stop =
                ownerAnchorsBelow<typename std::remove_cv<U>::type>(image, unit, id, element, &index, sink, ownersOf);
            if (stop != WalkStop::None) {
                return stop;
            }
        }
    }
};

template<class U, std::size_t N>
struct OwnerAnchorsIn<U[N], false> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image* image,
                         UnitType unit,
                         UnitId id,
                         AbsOffType abs,
                         const PathComponent* parent,
                         TSink& sink,
                         TOwnersFn ownersOf) {
        for (LengthType row = 0; row < N; ++row) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            const AbsOffType element = abs + static_cast<AbsOffType>(row) * sizeof(U);
            N2IO_IGNORE_USELESS_CAST_POP
            const PathComponent index{parent, nullptr, row, PathComponentType::Index};
            const WalkStop stop =
                ownerAnchorsBelow<typename std::remove_cv<U>::type>(image, unit, id, element, &index, sink, ownersOf);
            if (stop != WalkStop::None) {
                return stop;
            }
        }
        return WalkStop::None;
    }
};

template<class U>
struct OwnerAnchorsIn<Pointer<U>, false> {
    template<class TSink, class TOwnersFn>
    static WalkStop walk(const Image* image,
                         UnitType unit,
                         UnitId id,
                         AbsOffType abs,
                         const PathComponent* parent,
                         TSink& sink,
                         TOwnersFn ownersOf) {
        const auto* pointer = reinterpret_cast<const Pointer<U>*>(image->get(abs));
        if (!*pointer) {
            return WalkStop::None;
        }
        const PathComponent target{parent, nullptr, 0u, PathComponentType::Indirection};
        N2IO_IGNORE_USELESS_CAST_PUSH
        return ownerAnchorsBelow<typename std::remove_cv<U>::type>(image,
                                                                   unit,
                                                                   id,
                                                                   abs + static_cast<AbsOffType>(pointer->offset()),
                                                                   &target,
                                                                   sink,
                                                                   ownersOf);
        N2IO_IGNORE_USELESS_CAST_POP
    }
};

template<class TValue, class TSink, class TOwnersFn>
WalkStop ownerAnchorsBelow(const Image* image,
                           UnitType unit,
                           UnitId id,
                           AbsOffType abs,
                           const PathComponent* parent,
                           TSink& sink,
                           TOwnersFn ownersOf) {
    return OwnerAnchorsIn<TValue>::walk(image, unit, id, abs, parent, sink, ownersOf);
}

// The record walk below an owner is instantiated only where a field can
// reach an owner anchor.
template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop fieldOwnerAnchors(const Image* image,
                                  UnitType unit,
                                  UnitId id,
                                  AbsOffType ownerAbs,
                                  const PathComponent* parent,
                                  TSink& sink,
                                  TOwnersFn ownersOf,
                                  std::true_type /*a field reaches an owner anchor*/) {
    return FieldOwnerAnchors<TOwner, typename reflect::PlacedFields<typename Reflect<TOwner>::Fields::List>::type>::walk(
        image,
        unit,
        id,
        ownerAbs,
        parent,
        sink,
        ownersOf);
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop fieldOwnerAnchors(const Image*,
                                  UnitType,
                                  UnitId,
                                  AbsOffType,
                                  const PathComponent*,
                                  TSink&,
                                  TOwnersFn,
                                  std::false_type) {
    return WalkStop::None;
}

template<class TOwner, class TSink, class TOwnersFn>
inline WalkStop fieldOwnerAnchorsBelow(const Image* image,
                                       UnitType unit,
                                       UnitId id,
                                       AbsOffType ownerAbs,
                                       const PathComponent* parent,
                                       TSink& sink,
                                       TOwnersFn ownersOf) {
    return fieldOwnerAnchors<TOwner>(
        image,
        unit,
        id,
        ownerAbs,
        parent,
        sink,
        ownersOf,
        std::integral_constant<bool, FieldsReachTableEvents<typename Reflect<TOwner>::Fields::List, TOwnersFn::kEdit>::value>{});
}

template<class TRecord, class TSink, class TOwnersFn>
WalkStop recordOwnerAnchors(const Image* image,
                            UnitType unit,
                            UnitId id,
                            AbsOffType abs,
                            const PathComponent* parent,
                            TSink& sink,
                            TOwnersFn ownersOf) {
    const WalkStop anchors = ownerAnchorEventsOf<TRecord>(image,
                                                          unit,
                                                          id,
                                                          abs,
                                                          parent,
                                                          sink,
                                                          ownersOf,
                                                          std::integral_constant<bool, ColumnsOf<TRecord>::kHasKey>{});
    if (anchors != WalkStop::None) {
        return anchors;
    }
    const WalkStop erased = erasedEntryEventsOf<TRecord>(image,
                                                         unit,
                                                         id,
                                                         abs,
                                                         parent,
                                                         sink,
                                                         ownersOf,
                                                         std::integral_constant<bool, TOwnersFn::kEdit>{});
    if (erased != WalkStop::None) {
        return erased;
    }
    return fieldOwnerAnchorsBelow<TRecord>(image, unit, id, abs, parent, sink, ownersOf);
}

// One unit's owner anchors: its own (flat on a keyless unit, per entry on a
// keyed one's edit walk), then every record instance's below it; the edit capability's
// erase columns in the same order.
template<class TUnit, class TSink, class TOwnersFn>
inline WalkStop ownerAnchorEvents(const Image* image, UnitId id, AbsOffType unitOffset, TSink& sink, TOwnersFn ownersOf) {
    static_assert(!ColumnsOf<TUnit>::kErasedWithTarget, "a unit is no Array element: it holds no scalar ErasedWithTarget column");
    const WalkStop anchors = ownerAnchorEventsOf<TUnit>(image,
                                                        TUnit::type(),
                                                        id,
                                                        unitOffset,
                                                        nullptr,
                                                        sink,
                                                        ownersOf,
                                                        std::integral_constant<bool, IsKeyedTable<TUnit>::value>{});
    if (anchors != WalkStop::None) {
        return anchors;
    }
    const WalkStop erased = erasedEntryEventsOf<TUnit>(image,
                                                       TUnit::type(),
                                                       id,
                                                       unitOffset,
                                                       nullptr,
                                                       sink,
                                                       ownersOf,
                                                       std::integral_constant<bool, TOwnersFn::kEdit>{});
    if (erased != WalkStop::None) {
        return erased;
    }
    return fieldOwnerAnchorsBelow<TUnit>(image, TUnit::type(), id, unitOffset, nullptr, sink, ownersOf);
}

// `unit`: the cell of the unit walked, looked up once; every anchor handle
// of the unit is acquired through it.
struct ConstOwners {
    static const bool kEdit = false;
    const ResidentImage* image;
    const UnitGeneration* unit;

    Buffer<const PersistentId> operator()(AbsOffType offset) const {
        return n2io::impl::handleThroughCell<Buffer<const PersistentId>>(unit, image, offset);
    }

    std::uint64_t capture() const {
        return 0u;
    }

    WalkStop stopPast(std::uint64_t, AbsOffType, SizeType) const {
        return WalkStop::None;
    }
};

struct MutableOwners {
    static const bool kEdit = true;
    ResidentImage* image;
    const UnitGeneration* unit;

    Buffer<PersistentId> operator()(AbsOffType offset) const {
        return n2io::impl::handleThroughCell<Buffer<PersistentId>>(unit, image, offset);
    }

    RecordCells records(AbsOffType arrayOffset, std::size_t stride, std::size_t cellOffset) const {
        return RecordCells{image, arrayOffset, stride, cellOffset};
    }

    std::uint64_t capture() const {
        return n2io::impl::captureUnitGeneration(unit);
    }

    // Diverged past a visit that moved the `extent` bytes at `held` - the
    // innermost header or owner the walk reads past the event; every outer
    // one lies ahead of it and a move of one moves it too.
    WalkStop stopPast(std::uint64_t captured, AbsOffType held, SizeType extent) const {
        return unit == nullptr || unit->generation == captured ? WalkStop::None
                                                               : stopPastAdvance(*unit, captured, held, held + extent);
    }

    N2IO_NO_INLINE static WalkStop stopPastAdvance(const UnitGeneration& cell,
                                                   std::uint64_t captured,
                                                   AbsOffType from,
                                                   AbsOffType to) {
        return n2io::impl::outsideAdvances(cell, captured, from, to) ? WalkStop::None : WalkStop::Diverged;
    }
};

// Where the Ready unit of TUnit keyed `id` stands in the live table, past a
// visit: its start and the cell of its slot, or `standing` false where it
// is gone. A backing that reloads answers gone: it moves no resident unit,
// so a whole advance of the unit's cell there is its eviction or a re-init.
struct StandingUnit {
    bool standing;
    AbsOffType start;
    const UnitGeneration* cell;
};

template<class TUnit>
N2IO_NO_INLINE StandingUnit standingUnit(const ResidentImage* image, UnitId id) {
    const StandingUnit gone{false, 0u, nullptr};
    if (n2io::impl::lockedBackingOf(image) != nullptr || !n2io::validation::hasValidIndexLength(image)) {
        return gone;
    }
    const auto* table = viewAs<const IndexTable>(image->get(sizeOf<ImageHeader>()));
    const UnitKey key{TUnit::type(), TUnit::version(), id};
    const n2io::impl::SlotSpan span =
        n2io::impl::slotsOfKeyRange(*table, image->assetId(), image->fragmentId(), UnitKeyRange{key, key});
    if (span.from == span.to || table->indices[span.from].status() != UnitStatus::Ready) {
        return gone;
    }
    return StandingUnit{true,
                        table->indices[span.from].offset(image->get(0)),
                        n2io::impl::unitGenerationCellAt(image, span.from)};
}

// A Diverged unit walk whose visits advanced the unit's cell past
// `entered` and left no unit standing ends the unit's walk alone: the visit
// evicted it. A diverged table, or a move of what the walk held of a unit
// left standing, stops the walk.
template<class TUnit>
inline WalkStop unitStopPast(const MutableOwners& owners, UnitId id, std::uint64_t entered, WalkStop stop) {
    if (stop != WalkStop::Diverged || owners.unit == nullptr || owners.unit->generation == entered) {
        return stop;
    }
    return standingUnit<TUnit>(owners.image, id).standing ? stop : WalkStop::None;
}

// One resident unit's READ table events: keyed units fire onKeyTable (the
// bulk identity surface) then their owner-anchor discovery (the alignment
// check of their own anchor columns, their records' events), keyless units
// the discovery alone.
template<class TUnit>
inline WalkStop tableUnitEvents(const ResidentImage* image,
                                UnitId id,
                                AbsOffType unitOffset,
                                TableVisitor& sink,
                                std::true_type /*keyed*/) {
    const KeyTableMetadata metadata = keyTableMetadataOf<TUnit>(id);
    const UnitGeneration* const unit = n2io::impl::captureUnitGenerationCell(image, unitOffset);
    if (!sink.onKeyTable(metadata,
                         n2io::impl::BufferOf<PersistentId, TableIdsOf<TUnit>>::at(unit, image, unitOffset, metadata.assigns),
                         keyTableNames<TUnit>(unit,
                                              image,
                                              unitOffset,
                                              metadata.assigns,
                                              std::integral_constant<bool, ColumnsOf<TUnit>::kHasDisplayName>()),
                         KeyColumns{image, unit, unitOffset, metadata.columns, metadata.numColumns})) {
        return WalkStop::Sink;
    }
    return ownerAnchorEvents<TUnit>(image, id, unitOffset, sink, ConstOwners{image, unit});
}

template<class TUnit>
inline WalkStop tableUnitEvents(const ResidentImage* image,
                                UnitId id,
                                AbsOffType unitOffset,
                                TableVisitor& sink,
                                std::false_type /*keyless*/) {
    return ownerAnchorEvents<TUnit>(image,
                                    id,
                                    unitOffset,
                                    sink,
                                    ConstOwners{image, n2io::impl::captureUnitGenerationCell(image, unitOffset)});
}

// One resident unit's EDIT table events: keyed units fire the edit surface
// (onKeyTableEdit) then the edit-capable anchor handles, keyless units the
// handles alone.
template<class TUnit>
inline WalkStop tableUnitEvents(ResidentImage* image,
                                UnitId id,
                                AbsOffType unitOffset,
                                TableEditor& sink,
                                std::true_type /*keyed*/) {
    const KeyTableMetadata metadata = keyTableMetadataOf<TUnit>(id);
    const UnitGeneration* const unit = n2io::impl::captureUnitGenerationCell(image, unitOffset);
    const std::uint64_t seen = n2io::impl::captureUnitGeneration(unit);
    if (!sink.onKeyTableEdit(metadata,
                             n2io::impl::BufferOf<PersistentId, TableIdsOf<TUnit>>::at(unit, image, unitOffset, metadata.assigns),
                             keyTableNames<TUnit>(unit,
                                                  image,
                                                  unitOffset,
                                                  metadata.assigns,
                                                  std::integral_constant<bool, ColumnsOf<TUnit>::kHasDisplayName>()))) {
        return WalkStop::Sink;
    }
    // Past a key visit that re-based the unit, moved its slot or evicted it,
    // no anchor event has been delivered: the unit is looked up again by key.
    StandingUnit at{true, unitOffset, unit};
    if (MutableOwners{image, unit}.stopPast(seen, unitOffset, sizeof(TUnit)) != WalkStop::None) {
        at = standingUnit<TUnit>(image, id);
        if (!at.standing) {
            return WalkStop::None;
        }
    }
    const MutableOwners owners{image, at.cell};
    const std::uint64_t entered = n2io::impl::captureUnitGeneration(owners.unit);
    return unitStopPast<TUnit>(owners, id, entered, ownerAnchorEvents<TUnit>(image, id, at.start, sink, owners));
}

template<class TUnit>
inline WalkStop tableUnitEvents(ResidentImage* image,
                                UnitId id,
                                AbsOffType unitOffset,
                                TableEditor& sink,
                                std::false_type /*keyless*/) {
    const MutableOwners owners{image, n2io::impl::captureUnitGenerationCell(image, unitOffset)};
    const std::uint64_t entered = n2io::impl::captureUnitGeneration(owners.unit);
    return unitStopPast<TUnit>(owners, id, entered, ownerAnchorEvents<TUnit>(image, id, unitOffset, sink, owners));
}

// forUnit callback of the table read: `result` is the walk of the unit
// found, for the caller to call once forUnit has returned, and stays as
// it was when the schema does not know the unit. A walk called inside
// the dispatch is inlined there at the compiler's discretion; gcc-11 -O3
// then builds each inlined walk's introspection records for every unit
// dispatched, whatever its type (measured: 6 instructions per unit and
// inlined walk).
struct TableUnitEventsFinder {
    using UnitEventsFn = WalkStop (*)(const ResidentImage*, UnitId, AbsOffType, TableVisitor&);

    UnitEventsFn result;

    template<class TUnit>
    static WalkStop unitEvents(const ResidentImage* image, UnitId id, AbsOffType unitOffset, TableVisitor& sink) {
        return tableUnitEvents<TUnit>(image, id, unitOffset, sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    }

    template<class TUnit>
    void operator()() {
        result = &TableUnitEventsFinder::unitEvents<TUnit>;
    }
};

// Requires a Ready unit at `unitOffset`, `id` its id. Calls the walk inside the
// dispatch, unlike TableUnitEventsFinder: no engine walk over a partition
// goes through it.
struct TableEditUnitDispatcher {
    ResidentImage* image;
    UnitId id;
    AbsOffType unitOffset;
    TableEditor* sink;
    WalkStop stop;  // once a unit is dispatched, how its walk ended, whatever it held before

    template<class TUnit>
    void operator()() {
        stop = tableUnitEvents<TUnit>(image, id, unitOffset, *sink, std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
    }
};

// The EDIT table walk, schema-type-major over the partition. Only entries
// already Ready bind - discovery never creates or fetches units.
// `stop` holds how the last unit entered ended; none is entered once it is
// not None. The walk holds its type's span of the table while the image's
// generation stands across a unit's events, and reads the live table where
// they advanced it. The image's generation is asked once past each unit
// visited and once ahead of the first: on a backing that keeps no
// generation cell, each ask is its lock.
struct TableEditTypeWalk {
    ResidentImage* image;
    AssetId aid;
    FragmentId fid;
    const ImageFilter* filter;  // the units in scope; nullptr admits every one
    TableEditor* sink;
    WalkStop stop;

    template<class TUnit>
    void operator()() {
        if (stop != WalkStop::None) {
            return;
        }
        const ImageImpl* const locking = n2io::impl::lockedBackingOf(image);
        const std::uint64_t* const generationCell = image->generationCell();
        bool held = generationCell != nullptr;
        std::uint64_t generation = held ? *generationCell : 0u;
        // The type's first key the walk has not passed.
        UnitId first = 0u;
        bool more = true;
        while (more) {
            more = false;
            const auto* table = viewAs<const IndexTable>(image->get(sizeOf<ImageHeader>()));
            const n2io::impl::SlotSpan span = n2io::impl::slotsOfKeyRange(*table, aid, fid, keysFrom<TUnit>(first));
            n2io::impl::IndexQuery query{table};
            query.operator()<TUnit>();
            for (LengthType i = span.from; i < span.to && stop == WalkStop::None; ++i) {
                const auto& idx = table->indices[i];
                if ((locking != nullptr ? locking->status(i) : idx.status()) != UnitStatus::Ready) {
                    continue;
                }
                if (filter != nullptr && !filter->isUnitNeeded(query.of(idx), nullptr)) {
                    continue;
                }
                assert((filter == nullptr || n2io::impl::holdsKey(filter->keyRange(), UnitKey{idx.type, idx.version, idx.id})) &&
                       "TableEditTypeWalk: a filter needs a unit outside its keyRange()");
                const UnitId id = idx.id;
                if (!held) {
                    generation = n2io::impl::captureGeneration(image);
                    held = true;
                }
                stop = tableUnitEvents<TUnit>(image,
                                              id,
                                              idx.offset(image->get(0)),
                                              *sink,
                                              std::integral_constant<bool, IsKeyedTable<TUnit>::value>());
                const std::uint64_t visited = generationOf(generationCell);
                if (visited != generation) {
                    generation = visited;
                    if (stop == WalkStop::None && !n2io::validation::hasValidIndexLength(image)) {
                        stop = WalkStop::Diverged;
                    }
                    more = stop == WalkStop::None && id != kLastUnitId;
                    first = id + 1u;
                    break;
                }
            }
        }
    }

    // A raw load where the backing keeps a cell.
    std::uint64_t generationOf(const std::uint64_t* generationCell) const {
        return generationCell != nullptr ? *generationCell : n2io::impl::captureGeneration(image);
    }

    template<class TUnit>
    static UnitKeyRange keysFrom(UnitId first) {
        return UnitKeyRange{UnitKey{TUnit::type(), TUnit::version(), first},
                            UnitKey{TUnit::type(), TUnit::version(), kLastUnitId}};
    }
};

namespace impl {

// forEachPartitionUnit's two reads of an entry's residency, the walk
// instantiated for the one its caller chose: the entry answers, or the
// image by slot. Measured under gcc-11: the choice tested at each entry
// instead costs the walk of a backing that is not Reloadable 3
// instructions a unit.
struct StoredStatus {
    UnitStatus of(const Index& entry) const {
        return entry.status();
    }
};

struct LockedStatus {
    const ImageImpl* image;
    // The walked table's first entry, held for the walk: read from the table
    // per entry, it costs a walk under the lock 2 instructions a unit.
    const Index* entries;

    UnitStatus of(const Index& entry) const {
        return image->status(static_cast<LengthType>(&entry - entries));
    }
};

template<class TSchema, class TStatus, class TCallback>
inline SizeType forEachPartitionUnit(const IndexTable* table,
                                     AssetId aid,
                                     FragmentId fid,
                                     const ImageFilter* filter,
                                     const TStatus& status,
                                     TCallback& cb) {
    const n2io::impl::SlotSpan span = n2io::impl::slotsOfKeyRange<TSchema>(*table, aid, fid, filter);
    const LengthType from = span.from;
    const LengthType to = span.to;
    // Every entry of the span is tested for the partition and asked - but the
    // one entry of a one-key range, fired unasked.
    if (span.oneKey) {
#ifndef NDEBUG
        const UnitKey key = filter->keyRange().first;
        assert(filter->isUnitRangeNeeded(UnitRangeQuery{key.type, key.version, key.id, key.id, aid, fid}, nullptr) &&
               "forEachPartitionUnit: a filter refuses the one key of its keyRange()");
#endif
        if (from == to) {
            return 0u;
        }
        if (status.of(table->indices[from]) != UnitStatus::Ready) {
            return 1u;
        }
        cb(table->indices[from]);
        return 0u;
    }
    SizeType skipped = 0;
    n2io::impl::IndexQuery query{table};
    const Index* const end = table->indices.data() + to;
    for (const Index* entry = table->indices.data() + from; entry < end; ++entry) {
        const Index& idx = *entry;
        if (idx.assetId != aid || idx.fragmentId != fid) {
            continue;
        }
        if (filter != nullptr && !filter->isUnitNeeded(query.of<TSchema>(idx), nullptr)) {
            continue;
        }
        if (status.of(idx) != UnitStatus::Ready) {
            ++skipped;
            continue;
        }
        cb(idx);
    }
    return skipped;
}

}  // namespace impl

// One walk of the partition's IndexTable: fires `cb(idx)` for every Ready
// unit tagged (aid, fid) that `filter` admits (nullptr admits every one);
// returns the count of admitted units SKIPPED for non-residency (the
// walkers' not-resident data value). The walk bisects to the filter's
// keyRange(), so it presumes the table's key order, which the load gate
// and every edit keep. Its queries state TSchema's declarations.
template<class TSchema, class TCallback>
inline SizeType forEachPartitionUnit(const Image* image, AssetId aid, FragmentId fid, const ImageFilter* filter, TCallback& cb) {
    const auto* table = viewAs<const IndexTable>(image->get(sizeOf<ImageHeader>()));
    if (const ImageImpl* const locking = n2io::impl::lockedBackingOf(image)) {
        return impl::forEachPartitionUnit<TSchema>(table,
                                                   aid,
                                                   fid,
                                                   filter,
                                                   impl::LockedStatus{locking, table->indices.data()},
                                                   cb);
    }
    return impl::forEachPartitionUnit<TSchema>(table, aid, fid, filter, impl::StoredStatus{}, cb);
}

}  // namespace walk
}  // namespace n2io
