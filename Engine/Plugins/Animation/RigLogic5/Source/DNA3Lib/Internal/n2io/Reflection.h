// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Image.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/TypeList.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// n2io::reflect - the reflection/visitor vocabulary: Reflect<> field
// descriptors, category traits, descent helpers, the Walker CRTP base and
// the per-unit dispatch glue. Everything that MOVES bytes builds on these.

namespace n2io {

// Every walkable composite is described by a Reflect<T> specialization
// carrying `Fields`. A specialization must be visible in every TU that
// walks the type; an invisible one reads as undescribed.
template<typename T>
struct Reflect;

// Bytes of a described type that no field occupies.
struct PaddingRange {
    std::size_t offset;
    std::size_t size;
};

namespace impl {

template<std::size_t Cursor, std::size_t Alignment>
struct AlignedCursor : std::integral_constant<std::size_t, (Cursor + Alignment - 1u) / Alignment * Alignment> {};

template<std::size_t Offset, std::size_t Size>
struct PaddingAt {
    static const std::size_t kOffset = Offset;
    static const std::size_t kSize = Size;
};

// TRanges plus [From, To) when it holds a byte.
template<class TRanges, std::size_t From, std::size_t To, bool Empty = (From == To)>
struct WithPadding;

template<class... TRanges, std::size_t From, std::size_t To>
struct WithPadding<TypeList<TRanges...>, From, To, true> {
    using type = TypeList<TRanges...>;
};

template<class... TRanges, std::size_t From, std::size_t To>
struct WithPadding<TypeList<TRanges...>, From, To, false> {
    using type = TypeList<TRanges..., PaddingAt<From, To - From>>;
};

template<class TField>
class DeclaresOffset {
private:
    template<class U>
    static auto detect(int) -> decltype(static_cast<std::size_t>(U::kOffset), std::true_type());

    template<class>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<TField>(0))::value;
};

// A descriptor declaring kOffset declares the offset its list derives for it.
template<class TField, std::size_t Derived, bool Declared = DeclaresOffset<TField>::value>
struct OffsetAgrees : std::true_type {};

template<class TField, std::size_t Derived>
struct OffsetAgrees<TField, Derived, true> : std::integral_constant<bool, TField::kOffset == Derived> {};

// Where a field lands when the fields before it end at Cursor.
template<std::size_t Cursor, class TField>
struct FieldPlacement {
    static const std::size_t kOffset = AlignedCursor<Cursor, alignof(typename TField::Value)>::value;
    static const std::size_t kEnd = kOffset + sizeof(typename TField::Value);
};

// The layout a field list states: each field at its type's alignment, in
// declaration order, the owner's size rounded to its own alignment. Padding
// is every byte the fields leave: the one derivation of it.
template<class TOwner, std::size_t Cursor, class TRanges, bool OffsetsAgree, class TFields>
struct FieldsLayout;

template<class TOwner, std::size_t Cursor, class TRanges, bool OffsetsAgree>
struct FieldsLayout<TOwner, Cursor, TRanges, OffsetsAgree, TypeList<>> {
    static const std::size_t kSize = AlignedCursor<Cursor, alignof(TOwner)>::value;
    static const bool kOffsetsAgree = OffsetsAgree;
    using Padding = typename WithPadding<TRanges, Cursor, kSize>::type;
};

template<class TOwner, std::size_t Cursor, class TRanges, bool OffsetsAgree, class THead, class... TTail>
struct FieldsLayout<TOwner, Cursor, TRanges, OffsetsAgree, TypeList<THead, TTail...>>
    : FieldsLayout<TOwner,
                   FieldPlacement<Cursor, THead>::kEnd,
                   typename WithPadding<TRanges, Cursor, FieldPlacement<Cursor, THead>::kOffset>::type,
                   OffsetsAgree && OffsetAgrees<THead, FieldPlacement<Cursor, THead>::kOffset>::value,
                   TypeList<TTail...>> {};

// The stated layout is the owner's: its size, and every offset a descriptor
// declares. Not judged: a list declaring no field (it names no owner and
// walks nothing), and what the size alone cannot tell where no offset is
// declared - a member left out that fits inside alignment padding, a
// reordering or an over-aligned member that keeps the size. Those the
// conformance check closes: conformsToByteCoverage, against the padding
// total its caller states.
template<class TFields>
struct FieldsStateLayout : std::true_type {};

template<class THead, class... TTail>
struct FieldsStateLayout<TypeList<THead, TTail...>> {
    using Layout = FieldsLayout<typename THead::Owner, 0u, TypeList<>, true, TypeList<THead, TTail...>>;
    static const bool value = Layout::kSize == sizeof(typename THead::Owner) && Layout::kOffsetsAgree;
};

// Field::Owner and Field::Value reach a descriptor's base only while the
// descriptor is named otherwise: its injected class name shadows the alias.
template<class TField>
struct FieldAliasesReachable {
    static const bool value =
        !std::is_same<typename TField::Owner, TField>::value && !std::is_same<typename TField::Value, TField>::value;
};

template<class TFields>
struct FieldsShareOwner : std::true_type {};

template<class THead, class... TTail>
struct FieldsShareOwner<TypeList<THead, TTail...>>
    : std::integral_constant<bool, AllOf<std::is_same<typename TTail::Owner, typename THead::Owner>::value...>::value> {};

template<class TRanges>
struct PaddingRanges;

template<class... TRanges>
struct PaddingRanges<TypeList<TRanges...>> {
    static const std::size_t kLength = sizeof...(TRanges);

    // visit(range) per range, ascending.
    template<class TVisitor>
    static void each(TVisitor& visit) {
        N2IO_UNUSED(visit);
        using expander = int[];
        (void)expander{0, (visit(PaddingRange{TRanges::kOffset, TRanges::kSize}), 0)...};
    }
};

}  // namespace impl

// The CROSS-REPO FROZEN surface consumer libraries build their walks on.
namespace reflect {

template<typename T>
struct IsSlotMap : std::false_type {};

template<std::uint16_t OTV>
struct IsSlotMap<SlotMap<OTV>> : std::true_type {};

template<typename T>
struct IsArray : std::false_type {};

template<typename U>
struct IsArray<Array<U>> : std::true_type {};

template<typename T>
struct IsPointer : std::false_type {};

template<typename U>
struct IsPointer<Pointer<U>> : std::true_type {};

// Reflect<T>::Fields - THE typed description of T's fields, queryable
// WITHOUT an instance (forEachField) and generating every value walk
// (applyFields). Descriptor contract, one struct per field: the access
// surface (Owner, Value, of) through the Field base plus a constexpr
// name(); a column-bearing descriptor adds kOffset and its declarations:
//
//   struct Ids : Field<MyUnit, decltype(MyUnit::ids), &MyUnit::ids> {
//       static constexpr const char* name() { return "ids"; }
//   };
//
// Declaration order IS the walk order.
template<class... TFields>
struct FieldList {
    using List = TypeList<TFields...>;
    static const std::size_t kLength = sizeof...(TFields);
};

template<typename T>
class HasFields {
private:
    template<typename U>
    static auto detect(int) -> decltype(static_cast<std::size_t>(Reflect<U>::Fields::kLength), std::true_type());

    template<typename>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<T>(0))::value;
};

// Where a field may hold a SlotMap: as a direct member of a unit, nowhere
// else. Judged on the owner's descriptor when a walk first expands it - a
// descriptor declared after its schema's instantiation, which the
// schema-level guard judged undescribed, is refused the moment a walk
// reaches it.
template<class TField>
struct FieldSlotMapPlacement {
    using Bare = typename std::remove_cv<typename TField::Value>::type;
    static const bool kDirectUnitMember =
        impl::IsUnitDeclaration<typename TField::Owner>::value && impl::IsSlotMapValue<Bare>::value;
    static const bool value = kDirectUnitMember || !impl::ContainsSlotMap<Bare>::value;
};

// A field list as a walk expands it: every walk kernel names its list
// through this, so the placement rule is judged once per list.
template<class TList>
struct PlacedFields;

template<class... TFields>
struct PlacedFields<TypeList<TFields...>> {
    static_assert(impl::AllOf<FieldSlotMapPlacement<TFields>::value...>::value,
                  "a SlotMap is a direct unit member; a record's descriptor declares none and a unit's member nests none");
    static_assert(impl::FieldsHoldNoUnit<TypeList<TFields...>>::value, "a unit is a schema entry, never a record");
    static_assert(impl::AllOf<impl::FieldAliasesReachable<TFields>::value...>::value,
                  "a field descriptor named Owner or Value shadows the alias its Field base declares");
    static_assert(impl::FieldsShareOwner<TypeList<TFields...>>::value, "a field list describes one owner");
    static_assert(impl::FieldsStateLayout<TypeList<TFields...>>::value,
                  "a described type's bytes are its fields, each at its alignment in declaration order, and the padding "
                  "between them");
    using type = TypeList<TFields...>;
};

// Pack expansion, not suffix recursion: a SINGLE instantiation per field
// list. Suffix recursion multiplies across every walker x unit and blows
// the MSVC per-object section limit.
template<class TList>
struct FieldListWalk;

template<class... TFields>
struct FieldListWalk<TypeList<TFields...>> {
    template<class TCallback>
    static void each(TCallback& callback) {
        N2IO_UNUSED(callback);
        using expander = int[];
        (void)expander{0, (callback.N2IO_TEMPLATE_KEYWORD operator()<TFields>(), 0)...};
    }

    template<class TOwner, class TVisitor>
    static void apply(TOwner& owner, TVisitor& visit) {
        N2IO_UNUSED(owner);
        N2IO_UNUSED(visit);
        using expander = int[];
        (void)expander{0, (visit(TFields::name(), TFields::of(owner), owner), 0)...};
    }
};

// callback.template operator()<TField>() per descriptor, no instance.
template<class T, class TCallback>
inline void forEachField(TCallback& callback) {
    FieldListWalk<typename PlacedFields<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::type>::each(callback);
}

// visit(name, value, owner) per field.
template<class T, class TVisitor>
inline void applyFields(T& owner, TVisitor& visit) {
    FieldListWalk<typename PlacedFields<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::type>::apply(owner,
                                                                                                                        visit);
}

// Undescribed types are leaves.
template<typename T>
struct IsReflectable {
    static const bool value = HasFields<T>::value;
};

// The leaf types a walk may reach UNDESCRIBED: arithmetic, enum,
// PersistentId, ObjectType (two bytes, swapped as one word), and every
// consumer scalar registered by specializing this trait for the unqualified
// type (the cv forms delegate to it). A scalar
// leaf is kept whole and opaque by every walk (layout, mutation, validation,
// compare's raw-bytes catch-all, TypeTag::Opaque); the byte-order swap
// reverses it by its ByteOrderSwap<T> rule. Registering here is the one
// sanctioned way to add a leaf, since a walker-private rule would let a
// composite hide offsets from the layout walks: an Array / Pointer / SlotMap
// inside an opaque blob is never laid out, shifted, validated or swapped,
// and no byte-coverage oracle can tell (the blob's sizeof bytes count as
// visited). Every other undescribed type is refused at the leaf sites: give
// it a Reflect<> description. Trivial copyability is no test; a struct
// wrapping an Array is trivially copyable.
template<typename T>
struct IsScalarLeaf {
    static const bool value = std::is_arithmetic<T>::value || std::is_enum<T>::value || std::is_same<T, PersistentId>::value ||
                              std::is_same<T, ObjectType>::value;
};

static_assert(sizeof(ObjectType) == 2u && alignof(ObjectType) == 2u, "ObjectType is a two-byte wire leaf");

template<typename T>
struct IsScalarLeaf<const T> : IsScalarLeaf<T> {};

template<typename T>
struct IsScalarLeaf<volatile T> : IsScalarLeaf<T> {};

template<typename T>
struct IsScalarLeaf<const volatile T> : IsScalarLeaf<T> {};

// Every leaf reachable through T's declarations is a scalar leaf: T itself,
// or a described record whose fields all are, native extents stripped. A
// described record owning no offsets is kept whole by the layout walks, so
// an undescribed composite one field down would hide behind its
// description; the leaf sites validate the whole subtree.
template<typename T, bool Described = HasFields<typename std::remove_cv<typename std::remove_all_extents<T>::type>::type>::value>
struct HasScalarLeaves;

template<class TList>
struct AllFieldsHaveScalarLeaves;

template<>
struct AllFieldsHaveScalarLeaves<TypeList<>> {
    static const bool value = true;
};

template<class THead, class... TTail>
struct AllFieldsHaveScalarLeaves<TypeList<THead, TTail...>> {
    static const bool value =
        HasScalarLeaves<typename THead::Value>::value && AllFieldsHaveScalarLeaves<TypeList<TTail...>>::value;
};

template<typename T>
struct HasScalarLeaves<T, true> {
    using Bare = typename std::remove_cv<typename std::remove_all_extents<T>::type>::type;
    static const bool value = AllFieldsHaveScalarLeaves<typename Reflect<Bare>::Fields::List>::value;
};

template<typename T>
struct HasScalarLeaves<T, false> {
    static const bool value = IsScalarLeaf<typename std::remove_cv<typename std::remove_all_extents<T>::type>::type>::value;
};

// T carries relOffset-bearing structure the layout machinery must maintain:
// itself an Array/Pointer/SlotMap, or a described composite whose fields
// transitively do. Derived from the declarations, so a container smuggled
// into any described record is seen by every layout walk.
template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct HasOwnedOffsets;

template<class TList>
struct AnyFieldOwnsOffsets;

template<>
struct AnyFieldOwnsOffsets<TypeList<>> {
    static const bool value = false;
};

template<class THead, class... TTail>
struct AnyFieldOwnsOffsets<TypeList<THead, TTail...>> {
    static const bool value = HasOwnedOffsets<typename THead::Value>::value || AnyFieldOwnsOffsets<TypeList<TTail...>>::value;
};

template<typename T>
struct HasOwnedOffsets<T, true> {
    static const bool value = AnyFieldOwnsOffsets<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::value;
};

template<typename T>
struct HasOwnedOffsets<T, false> {
    using Bare = typename std::remove_cv<T>::type;
    static const bool value = IsArray<Bare>::value || IsPointer<Bare>::value || IsSlotMap<Bare>::value;
};

// A native T[N] owns whatever its elements own; otherwise a fixed array of
// Arrays/Pointers would read as a scalar leaf to every layout walk.
template<typename U, std::size_t N>
struct HasOwnedOffsets<U[N], false> {
    static const bool value = HasOwnedOffsets<U>::value;
};

// The padding of T's own bytes; an undescribed type is a leaf, kept whole.
template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct PaddingOf : impl::PaddingRanges<TypeList<>> {};

template<typename T>
struct PaddingOf<T, true>
    : impl::PaddingRanges<typename impl::FieldsLayout<
          typename std::remove_cv<T>::type,
          0u,
          TypeList<>,
          true,
          typename PlacedFields<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::type>::Padding> {};

// T, or anything a walk reaches below it, holds a padding byte.
template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct HasPadding;

template<class TList>
struct AnyFieldHasPadding;

template<>
struct AnyFieldHasPadding<TypeList<>> : std::false_type {};

template<class THead, class... TTail>
struct AnyFieldHasPadding<TypeList<THead, TTail...>>
    : std::integral_constant<bool, HasPadding<typename THead::Value>::value || AnyFieldHasPadding<TypeList<TTail...>>::value> {};

template<typename T>
struct HasPadding<T, true>
    : std::integral_constant<bool,
                             PaddingOf<T>::kLength != 0u ||
                                 AnyFieldHasPadding<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::value> {};

template<typename T>
struct HasPadding<T, false> : std::false_type {};

template<typename U>
struct HasPadding<Array<U>, false> : HasPadding<U> {};

template<typename U>
struct HasPadding<Pointer<U>, false> : HasPadding<U> {};

template<typename U, std::size_t N>
struct HasPadding<U[N], false> : HasPadding<U> {};

// T declares a direct member owning offsets that is itself neither Array,
// Pointer nor SlotMap (a record owning offsets, or a native array of such):
// headers inside T's own byte range that are not T's own fields.
template<class TList>
struct AnyFieldIsDirectOffsetOwner;

template<>
struct AnyFieldIsDirectOffsetOwner<TypeList<>> {
    static const bool value = false;
};

template<class THead, class... TTail>
struct AnyFieldIsDirectOffsetOwner<TypeList<THead, TTail...>> {
    using Bare = typename std::remove_cv<typename THead::Value>::type;
    static const bool value =
        (!IsArray<Bare>::value && !IsPointer<Bare>::value && !IsSlotMap<Bare>::value && HasOwnedOffsets<Bare>::value) ||
        AnyFieldIsDirectOffsetOwner<TypeList<TTail...>>::value;
};

template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct HasDirectOffsetOwningMembers {
    static const bool value = false;
};

template<typename T>
struct HasDirectOffsetOwningMembers<T, true> {
    static const bool value =
        AnyFieldIsDirectOffsetOwner<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::value;
};

// The deepest component a field walk enters below a type. An Array, a
// Pointer or a SlotMap is one (the SlotMap's `ids` and `ordinalToSlot` lie
// below it); an element or target that is a described record is one of its
// own, as is a direct record owning offsets and each row of a native array
// of offset owners; a scalar, a native array of scalars and a direct record
// without offsets are never entered. Derived from the declarations, so a
// path buffer sized by it cannot overflow on any compiled schema.
// EnteredDepthOf: T visited as an Array element or Pointer target;
// MemberDepthOf: T visited as a direct member or a native-array row;
// DeclaredDepthOf: T as the walk's root (a unit, no component of its own).
template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct EnteredDepthOf;

template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct MemberDepthOf;

template<class TList>
struct DeepestFieldOf;

template<>
struct DeepestFieldOf<TypeList<>> {
    static const std::size_t value = 0;
};

template<class THead, class... TTail>
struct DeepestFieldOf<TypeList<THead, TTail...>> {
    static const std::size_t kHead = MemberDepthOf<typename THead::Value>::value;
    static const std::size_t kTail = DeepestFieldOf<TypeList<TTail...>>::value;
    static const std::size_t value = kHead > kTail ? kHead : kTail;
};

template<typename T>
struct EnteredDepthOf<T, true> {
    static const std::size_t value = 1 + DeepestFieldOf<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::value;
};

template<typename T>
struct EnteredDepthOf<T, false> {
    static const std::size_t value = 0;
};

template<typename U>
struct EnteredDepthOf<Array<U>, false> {
    static const std::size_t value = 1 + EnteredDepthOf<U>::value;
};

template<typename U>
struct EnteredDepthOf<Pointer<U>, false> {
    static const std::size_t value = 1 + EnteredDepthOf<U>::value;
};

template<typename U, std::size_t N>
struct EnteredDepthOf<U[N], false> {
    static const std::size_t value = HasOwnedOffsets<U>::value ? 1 + MemberDepthOf<U>::value : 0;
};

template<std::uint16_t OTV>
struct EnteredDepthOf<SlotMap<OTV>, false> {
    static const std::size_t kIds = EnteredDepthOf<decltype(SlotMap<OTV>::ids)>::value;
    static const std::size_t kDirectory = EnteredDepthOf<decltype(SlotMap<OTV>::ordinalToSlot)>::value;
    static const std::size_t value = 1 + (kIds > kDirectory ? kIds : kDirectory);
};

template<typename T>
struct MemberDepthOf<T, true> {
    static const std::size_t value = HasOwnedOffsets<T>::value ? EnteredDepthOf<T>::value : 0;
};

template<typename T>
struct MemberDepthOf<T, false> : EnteredDepthOf<T> {};

template<typename T, bool Described = HasFields<typename std::remove_cv<T>::type>::value>
struct DeclaredDepthOf {
    static const std::size_t value = DeepestFieldOf<typename Reflect<typename std::remove_cv<T>::type>::Fields::List>::value;
};

template<typename T>
struct DeclaredDepthOf<T, false> {
    static const std::size_t value = 0;
};

template<class TList>
struct DeclaredDepthOfPack;

template<>
struct DeclaredDepthOfPack<TypeList<>> {
    static const std::size_t value = 0;
};

template<class THead, class... TTail>
struct DeclaredDepthOfPack<TypeList<THead, TTail...>> {
    static const std::size_t kHead = DeclaredDepthOf<THead>::value;
    static const std::size_t kTail = DeclaredDepthOfPack<TypeList<TTail...>>::value;
    static const std::size_t value = kHead > kTail ? kHead : kTail;
};

// The visitor protocol's `name` argument is a described member's descriptor
// name and nullptr for the nameless visits the descents make (an element, a
// row, a target): the Walker frames a visit by it, consumer visitors report
// it in diagnostics.

// How a walk reached the field it frames: a described field under its
// descriptor name, an Array element, a native-array row, a Pointer target.
enum class Descent : std::uint8_t {
    Member,
    Element,
    Row,
    Target
};

// The framing hooks, no-ops here: enter / leave bracket every component a
// walk enters below its root - a named offset-owning member (Array, Pointer,
// SlotMap, a record owning offsets, a native array of such) at its visit, and
// every entered element, row and target at the descent that reaches it,
// around its visit - so a visitor spelling the path to a field sees one
// balanced pair per component, in walk order, nested as the declarations
// nest. `descent` is how the walk reached the field; `subscript` is an
// element's or a row's position, 0 otherwise. A visitor that shadows a visit
// owns that visit's frame.
struct Unframed {
    template<typename T, class Owner>
    void enter(const char* /*name*/, T& /*field*/, Owner& /*owner*/, Descent /*descent*/, std::size_t /*subscript*/) {
    }

    void leave() {
    }
};

// An element, row or target that is a component of its own; a scalar one is
// visited directly.
template<typename U>
struct IsEntered {
    static const bool value = IsReflectable<U>::value || HasOwnedOffsets<U>::value;
};

// visitElement / descendArray / descendPointer: a described element recurses
// via applyFields, anything else goes through `visitor(nullptr, field,
// owner)`; an entered element is framed by the visitor's enter / leave.
template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<!IsEntered<U>::value, void>::type visitElement(TVisitor& visitor,
                                                                              U& element,
                                                                              TOwner& owner,
                                                                              std::size_t /*subscript*/) {
    visitor(nullptr, element, owner);
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsEntered<U>::value && !IsReflectable<U>::value, void>::type visitElement(TVisitor& visitor,
                                                                                                         U& element,
                                                                                                         TOwner& owner,
                                                                                                         std::size_t subscript) {
    visitor.enter(nullptr, element, owner, Descent::Element, subscript);
    visitor(nullptr, element, owner);
    visitor.leave();
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsReflectable<U>::value, void>::type visitElement(TVisitor& visitor,
                                                                                 U& element,
                                                                                 TOwner& owner,
                                                                                 std::size_t subscript) {
    visitor.enter(nullptr, element, owner, Descent::Element, subscript);
    applyFields(element, visitor);
    visitor.leave();
}

// The descend functions branch on the element type THEMSELVES rather than
// routing through visitElement: at /Ob0 the forwarder would add one COMDAT
// per (visitor x element x owner) across every walker.
template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<!IsEntered<U>::value, void>::type descendArray(TVisitor& visitor, Array<U>& array, TOwner& owner) {
    for (auto& v : array) {
        visitor(nullptr, v, owner);
    }
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsEntered<U>::value && !IsReflectable<U>::value, void>::type descendArray(TVisitor& visitor,
                                                                                                         Array<U>& array,
                                                                                                         TOwner& owner) {
    std::size_t subscript = 0u;
    for (auto& v : array) {
        visitor.enter(nullptr, v, owner, Descent::Element, subscript);
        visitor(nullptr, v, owner);
        visitor.leave();
        ++subscript;
    }
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsReflectable<U>::value, void>::type descendArray(TVisitor& visitor,
                                                                                 Array<U>& array,
                                                                                 TOwner& owner) {
    std::size_t subscript = 0u;
    for (auto& v : array) {
        visitor.enter(nullptr, v, owner, Descent::Element, subscript);
        applyFields(v, visitor);
        visitor.leave();
        ++subscript;
    }
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<!IsEntered<U>::value, void>::type descendPointer(TVisitor& visitor,
                                                                                Pointer<U>& pointer,
                                                                                TOwner& owner) {
    if (pointer) {
        visitor(nullptr, *pointer, owner);
    }
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsEntered<U>::value && !IsReflectable<U>::value, void>::type descendPointer(TVisitor& visitor,
                                                                                                           Pointer<U>& pointer,
                                                                                                           TOwner& owner) {
    if (pointer) {
        visitor.enter(nullptr, *pointer, owner, Descent::Target, 0u);
        visitor(nullptr, *pointer, owner);
        visitor.leave();
    }
}

template<class TVisitor, typename U, class TOwner>
inline typename std::enable_if<IsReflectable<U>::value, void>::type descendPointer(TVisitor& visitor,
                                                                                   Pointer<U>& pointer,
                                                                                   TOwner& owner) {
    if (pointer) {
        visitor.enter(nullptr, *pointer, owner, Descent::Target, 0u);
        applyFields(*pointer, visitor);
        visitor.leave();
    }
}

// CRTP base for field-walk visitors: leaf no-op for plain scalars, the
// SlotMap drill (`ids` then `ordinalToSlot`, the SlotMap itself as Owner),
// Array/Pointer descent and the descent into a direct offset-owning member.
// All dispatch routes through the DERIVED visitor, so nested fields hit the
// derived overload set; derived visitors pull these in with
// `using Walker<X>::operator();`.
//
// The SlotMap handler is a SFINAE-constrained GENERIC (TSlotMap&) rather
// than SlotMap<OTV>&: a derived `operator()(const char*, SlotMap<OTV>&,
// Owner&)` then wins by partial ordering rather than by HIDING the
// using-imported base one - MSVC fails to apply that hiding to
// same-signature templates with non-type parameters.
//
// Deriving disqualifies aggregate-init (pre-C++17), so each derived visitor
// carries an explicit constructor.
template<class TDerived>
struct Walker : Unframed {
    template<
        typename T,
        class Owner,
        typename std::enable_if<!IsSlotMap<T>::value && !IsArray<T>::value && !IsPointer<T>::value && !HasOwnedOffsets<T>::value,
                                int>::type = 0>
    void operator()(const char* /*name*/, T& /*field*/, Owner& /*owner*/) {
        // Nothing in this dispatch stack strips cv, so a const-qualified
        // member deduces T = const X. A native T[N] of scalar leaves lands
        // here whole; its element is the leaf both checks validate. A const
        // described record owning no offsets lands here as a "scalar" -
        // never laid out, shifted or rewritten; const Array / Pointer /
        // SlotMap members and const offset-owning records fall to the
        // offset-owning overload below (HasOwnedOffsets strips cv). Wire
        // members stay non-const.
        using Element = typename std::remove_all_extents<T>::type;
        using Leaf = typename std::remove_cv<Element>::type;
        static_assert(std::is_same<Element, Leaf>::value || !HasFields<Leaf>::value,
                      "const-qualified record member: the layout walks cannot maintain it - remove the const qualifier");
        static_assert(HasScalarLeaves<Leaf>::value,
                      "undescribed composite leaf: the layout walks cannot see its interior - give the type a Reflect<> "
                      "description, or register a scalar the walks keep whole (IsScalarLeaf<T> and ByteOrderSwap<T>)");
    }

    // A direct offset-owning member that is neither Array, Pointer nor
    // SlotMap: a described record owning offsets, or a native T[N] of
    // records / Arrays / Pointers. Its interior is the owner's own in
    // declaration order - the layout cursor, the shifters and the gates see
    // the record's headers exactly where a flattened declaration would put
    // them - so the base descends, through two derived-shadowable hooks: a
    // native array through descendRows (default: row by row, nameless like
    // Array elements - a row's position is a subscript), a record through
    // descendRecord (default: its fields); a visitor pruning the record or
    // the rows shadows them. Hooks rather than visits to shadow because a
    // record matches no type pattern an overload could name, where an
    // Array, a Pointer or a SlotMap visit is shadowed by its own overload.
    template<
        typename T,
        class Owner,
        typename std::enable_if<!IsSlotMap<T>::value && !IsArray<T>::value && !IsPointer<T>::value && HasOwnedOffsets<T>::value,
                                int>::type = 0>
    void operator()(const char* name, T& field, Owner& owner) {
        using Bare = typename std::remove_cv<T>::type;
        static_assert(std::is_same<T, Bare>::value,
                      "const-qualified offset-owning member (Array, Pointer, SlotMap or a record owning them): the layout "
                      "walks cannot maintain it - remove the const qualifier");
        enterMember(name, field, owner);
        descendOwned(name, field, owner, std::is_array<T>{});
        leaveMember(name);
    }

    template<typename T, class Owner>
    void descendRecord(const char* /*name*/, T& record, Owner& /*owner*/) {
        applyFields(record, static_cast<TDerived&>(*this));
    }

    template<typename T, class Owner>
    void descendRows(const char* /*name*/, T& rows, Owner& owner) {
        auto& self = static_cast<TDerived&>(*this);
        std::size_t subscript = 0u;
        for (auto& row : rows) {
            self.enter(nullptr, row, owner, Descent::Row, subscript);
            self(nullptr, row, owner);
            self.leave();
            ++subscript;
        }
    }

    template<typename TSlotMap, class Owner, typename std::enable_if<IsSlotMap<TSlotMap>::value, int>::type = 0>
    void operator()(const char* name, TSlotMap& slotMap, Owner& owner) {
        auto& self = static_cast<TDerived&>(*this);
        enterMember(name, slotMap, owner);
        self("ids", slotMap.ids, slotMap);
        self("ordinalToSlot", slotMap.ordinalToSlot, slotMap);
        leaveMember(name);
    }

    template<typename TArray, class Owner, typename std::enable_if<IsArray<TArray>::value, int>::type = 0>
    void operator()(const char* name, TArray& array, Owner& owner) {
        enterMember(name, array, owner);
        descendArray(static_cast<TDerived&>(*this), array, owner);
        leaveMember(name);
    }

    template<typename TPointer, class Owner, typename std::enable_if<IsPointer<TPointer>::value, int>::type = 0>
    void operator()(const char* name, TPointer& pointer, Owner& owner) {
        enterMember(name, pointer, owner);
        descendPointer(static_cast<TDerived&>(*this), pointer, owner);
        leaveMember(name);
    }

private:
    // A nameless visit (an element, a row, a target) was framed by the
    // descent that reached it.
    template<typename T, class Owner>
    void enterMember(const char* name, T& field, Owner& owner) {
        if (name != nullptr) {
            static_cast<TDerived&>(*this).enter(name, field, owner, Descent::Member, 0u);
        }
    }

    void leaveMember(const char* name) {
        if (name != nullptr) {
            static_cast<TDerived&>(*this).leave();
        }
    }

    template<typename T, class Owner>
    void descendOwned(const char* name, T& record, Owner& owner, std::false_type /*record*/) {
        static_cast<TDerived&>(*this).descendRecord(name, record, owner);
    }

    template<typename T, class Owner>
    void descendOwned(const char* name, T& rows, Owner& owner, std::true_type /*native array*/) {
        static_cast<TDerived&>(*this).descendRows(name, rows, owner);
    }
};

// forUnit callback running a visitor over a unit's bytes via applyFields.
// Holds BYTES rather than (image, offset) so detached raw buffers (byte-
// order swap of foreign-order blobs, which no Image wraps) dispatch through
// the same type. Callers must not move the backing between construction
// and dispatch.
template<class TVisitor>
struct UnitFieldsDispatcher {
    char* unitBytes;
    TVisitor* visitor;

    UnitFieldsDispatcher(char* unitBytes_, TVisitor* visitor_) :
        unitBytes(unitBytes_),
        visitor(visitor_) {
    }

    template<class TUnit>
    void operator()() {
        applyFields(*reinterpret_cast<TUnit*>(unitBytes), *visitor);
    }
};

}  // namespace reflect

// Manifest-tier descriptors.
template<>
struct Reflect<Endianness> {
    struct Marker : Field<Endianness, decltype(Endianness::marker), &Endianness::marker> {
        static const std::size_t kOffset = offsetof(Endianness, marker);
        static constexpr const char* name() {
            return "marker";
        }
    };
    using Fields = reflect::FieldList<Marker>;
};

template<>
struct Reflect<ImageHeader> {
    struct Signature : Field<ImageHeader, decltype(ImageHeader::signature), &ImageHeader::signature> {
        static const std::size_t kOffset = offsetof(ImageHeader, signature);
        static constexpr const char* name() {
            return "signature";
        }
    };
    struct Version : Field<ImageHeader, decltype(ImageHeader::version), &ImageHeader::version> {
        static const std::size_t kOffset = offsetof(ImageHeader, version);
        static constexpr const char* name() {
            return "version";
        }
    };
    struct Endianness : Field<ImageHeader, decltype(ImageHeader::endianness), &ImageHeader::endianness> {
        static const std::size_t kOffset = offsetof(ImageHeader, endianness);
        static constexpr const char* name() {
            return "endianness";
        }
    };
    struct Flags : Field<ImageHeader, decltype(ImageHeader::flags), &ImageHeader::flags> {
        static const std::size_t kOffset = offsetof(ImageHeader, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    struct ManifestHash : Field<ImageHeader, decltype(ImageHeader::manifestHash), &ImageHeader::manifestHash> {
        static const std::size_t kOffset = offsetof(ImageHeader, manifestHash);
        static constexpr const char* name() {
            return "manifestHash";
        }
    };
    struct DatabaseId : Field<ImageHeader, decltype(ImageHeader::databaseId), &ImageHeader::databaseId> {
        static const std::size_t kOffset = offsetof(ImageHeader, databaseId);
        static constexpr const char* name() {
            return "databaseId";
        }
    };
    struct Reserved : Field<ImageHeader, decltype(ImageHeader::reserved), &ImageHeader::reserved> {
        static const std::size_t kOffset = offsetof(ImageHeader, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    using Fields = reflect::FieldList<Signature, Version, Endianness, Flags, ManifestHash, DatabaseId, Reserved>;
};

template<>
struct Reflect<Index> {
    struct Type : Field<Index, decltype(Index::type), &Index::type> {
        static const std::size_t kOffset = offsetof(Index, type);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct Version : Field<Index, decltype(Index::version), &Index::version> {
        static const std::size_t kOffset = offsetof(Index, version);
        static constexpr const char* name() {
            return "version";
        }
    };
    struct AssetId : Field<Index, decltype(Index::assetId), &Index::assetId> {
        static const std::size_t kOffset = offsetof(Index, assetId);
        static constexpr const char* name() {
            return "assetId";
        }
    };
    struct FragmentId : Field<Index, decltype(Index::fragmentId), &Index::fragmentId> {
        static const std::size_t kOffset = offsetof(Index, fragmentId);
        static constexpr const char* name() {
            return "fragmentId";
        }
    };
    struct Id : Field<Index, decltype(Index::id), &Index::id> {
        static const std::size_t kOffset = offsetof(Index, id);
        static constexpr const char* name() {
            return "id";
        }
    };
    struct Flags : Field<Index, decltype(Index::flags), &Index::flags> {
        static const std::size_t kOffset = offsetof(Index, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    struct Ptr : Field<Index, decltype(Index::ptr), &Index::ptr> {
        static const std::size_t kOffset = offsetof(Index, ptr);
        static constexpr const char* name() {
            return "ptr";
        }
    };
    struct Size : Field<Index, decltype(Index::size), &Index::size> {
        static const std::size_t kOffset = offsetof(Index, size);
        static constexpr const char* name() {
            return "size";
        }
    };
    struct Hash : Field<Index, decltype(Index::hash), &Index::hash> {
        static const std::size_t kOffset = offsetof(Index, hash);
        static constexpr const char* name() {
            return "hash";
        }
    };
    struct Reserved : Field<Index, decltype(Index::reserved), &Index::reserved> {
        static const std::size_t kOffset = offsetof(Index, reserved);
        static constexpr const char* name() {
            return "reserved";
        }
    };
    using Fields = reflect::FieldList<Type, Version, AssetId, FragmentId, Id, Flags, Ptr, Size, Hash, Reserved>;
};

template<>
struct Reflect<IndexTable> {
    struct Indices : Field<IndexTable, decltype(IndexTable::indices), &IndexTable::indices> {
        static const std::size_t kOffset = offsetof(IndexTable, indices);
        static constexpr const char* name() {
            return "indices";
        }
    };
    using Fields = reflect::FieldList<Indices>;
};

}  // namespace n2io
