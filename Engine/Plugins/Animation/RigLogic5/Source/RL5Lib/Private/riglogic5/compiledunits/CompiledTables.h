// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/riglogic/Slots.h"

#include <n2io/Reflection.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rl5 {

namespace impl {

// The key order of a list of slot tables: (space, unitId, objectType).
bool slotTableBefore(const format::CompiledSlotTable& a, const format::CompiledSlotTable& b);

template<std::size_t... TValues>
struct SumOf : std::integral_constant<std::size_t, 0u> {};

template<std::size_t TFirst, std::size_t... TRest>
struct SumOf<TFirst, TRest...> : std::integral_constant<std::size_t, TFirst + SumOf<TRest...>::value> {};

// A function, not a comparison of two template arguments: cl reads `0 > N` in a template argument as always false
// (C4296).
constexpr std::size_t largerOf(std::size_t a, std::size_t b) {
    return (a < b) ? b : a;
}

template<std::size_t... TValues>
struct MaxOf : std::integral_constant<std::size_t, 0u> {};

template<std::size_t TFirst, std::size_t... TRest>
struct MaxOf<TFirst, TRest...> : std::integral_constant<std::size_t, largerOf(TFirst, MaxOf<TRest...>::value)> {};

template<typename T>
struct IsSlotList : std::integral_constant<bool,
                                           std::is_same<T, format::CompiledSlotTable>::value ||
                                               std::is_same<T, format::CompiledSlotObject>::value> {};

// Whether a Reflect field `TField` carries a SlotsOf tag, read from the tag's base and not from the name of its member:
// cl 14.0 takes `decltype(TField::kSlotSpace)` and `decltype(TField::kValueType)` in a partial specialization for one.
template<AddressSpace TSpace>
std::true_type carriesSlotsOf(const format::SlotsOf<TSpace>* field);
std::false_type carriesSlotsOf(const void* field);

template<class TField>
struct IsSlotField : decltype(carriesSlotsOf(static_cast<const TField*>(nullptr))){};

// Whether a Reflect field `TField` carries a ValuesOf tag.
template<FloatingPointType TValueType>
std::true_type carriesValuesOf(const format::ValuesOf<TValueType>* field);
std::false_type carriesValuesOf(const void* field);

template<class TField>
struct IsValuesField : decltype(carriesValuesOf(static_cast<const TField*>(nullptr))){};

template<class T, bool = n2io::reflect::HasFields<T>::value>
struct RecordSlotFields : std::integral_constant<std::size_t, 0u> {};

template<class... TFields>
struct RecordSlotFields<n2io::TypeList<TFields...>, false>
    : std::integral_constant<std::size_t, SumOf<(IsSlotField<TFields>::value ? 1u : 0u)...>::value> {};

template<class T>
struct RecordSlotFields<T, true> : RecordSlotFields<typename n2io::Reflect<T>::Fields::List> {};

// What a unit's field `TField` adds to its compiled arrays: an array but the two slot lists, holding the slot fields
// its own tag and its element's tagged Reflect fields declare; a slot list.
template<class TField, bool = n2io::reflect::IsArray<typename TField::Value>::value>
struct CompiledArrayField {
    static constexpr std::size_t kArrays = 0u;
    static constexpr std::size_t kSlotFields = 0u;
    static constexpr std::size_t kSlotLists = 0u;
};

template<class TField>
struct CompiledArrayField<TField, true> {
    using T = typename TField::Value::ValueType;
    static constexpr std::size_t kArrays = IsSlotList<T>::value ? 0u : 1u;
    static constexpr std::size_t kSlotFields = (IsSlotField<TField>::value ? 1u : 0u) + RecordSlotFields<T>::value;
    static constexpr std::size_t kSlotLists = IsSlotList<T>::value ? 1u : 0u;
};

// A unit's compiled arrays as its Reflect fields state them: how many, the maximum number of slot fields an element of
// one holds, whether it holds the slot lists that make it a compiled unit, and whether a field of it carries a ValuesOf
// tag (its values are held in the storage type of the compile that dumped it).
template<class TUnit, bool = n2io::reflect::HasFields<TUnit>::value>
struct CompiledArraysOf {
    static constexpr std::size_t kArrays = 0u;
    static constexpr std::size_t kSlotFields = 0u;
    static constexpr bool kCompiled = false;
    static constexpr bool kTyped = false;
};

template<class... TFields>
struct CompiledArraysOf<n2io::TypeList<TFields...>, false> {
    static constexpr std::size_t kArrays = SumOf<CompiledArrayField<TFields>::kArrays...>::value;
    static constexpr std::size_t kSlotFields = MaxOf<CompiledArrayField<TFields>::kSlotFields...>::value;
    static constexpr bool kCompiled = SumOf<CompiledArrayField<TFields>::kSlotLists...>::value != 0u;
    static constexpr bool kTyped = SumOf<(IsValuesField<TFields>::value ? 1u : 0u)...>::value != 0u;
};

template<class TUnit>
struct CompiledArraysOf<TUnit, true> : CompiledArraysOf<typename n2io::Reflect<TUnit>::Fields::List> {};

// What compiledArrayIndexIn returns for a field its list does not hold.
constexpr std::size_t kNoCompiledArray = ~static_cast<std::size_t>(0u);

// Functions, not a class template: a class template's static members leave a constant record, named with every
// argument, in each instantiation's debug information; a constexpr function read in constant expressions leaves none.
template<class TField>
constexpr std::size_t compiledArrayIndexIn(const n2io::TypeList<>* /*unused*/, std::size_t /*unused*/) {
    return kNoCompiledArray;
}

// The place of `TField` in the compiled arrays of the fields `TFirst, TRest...`, past `arraysAhead` arrays.
template<class TField, class TFirst, class... TRest>
constexpr std::size_t compiledArrayIndexIn(const n2io::TypeList<TFirst, TRest...>* /*unused*/, std::size_t arraysAhead) {
    return std::is_same<TFirst, TField>::value
               ? arraysAhead
               : compiledArrayIndexIn<TField>(static_cast<const n2io::TypeList<TRest...>*>(nullptr),
                                              arraysAhead + CompiledArrayField<TFirst>::kArrays);
}

// The place of `TUnit`'s Reflect field `TField` in the unit's compiled arrays: the arrays its fields ahead of it add.
template<class TUnit, class TField>
constexpr std::size_t arrayIndexOf() {
    using Fields = typename n2io::Reflect<TUnit>::Fields::List;
    // A template argument, so that the scan runs at compile time only, where a caller reads the place at run time.
    using Index = std::integral_constant<std::size_t, compiledArrayIndexIn<TField>(static_cast<const Fields*>(nullptr), 0u)>;
    static_assert((Index::value != kNoCompiledArray) && (CompiledArrayField<TField>::kArrays == 1u),
                  "a compiled array of the unit");
    return Index::value;
}

template<class TList>
struct WidestCompiledUnits;

template<class... TUnits>
struct WidestCompiledUnits<n2io::TypeList<TUnits...>> {
    static constexpr std::size_t kArrays =
        MaxOf<(CompiledArraysOf<TUnits>::kCompiled ? CompiledArraysOf<TUnits>::kArrays : 0u)...>::value;
    static constexpr std::size_t kSlotFields =
        MaxOf<(CompiledArraysOf<TUnits>::kCompiled ? CompiledArraysOf<TUnits>::kSlotFields : 0u)...>::value;
};

// The capacities of CompiledArrays: those of the widest compiled unit of the schema. A unit past them is refused by
// the walk's static_assert, never at a dump or a restore.
constexpr std::size_t kMostCompiledArrays = WidestCompiledUnits<format::CompiledUnitsSchema::Units>::kArrays;
constexpr std::size_t kMaxNumSlotFields = WidestCompiledUnits<format::CompiledUnitsSchema::Units>::kSlotFields;

static_assert(kMostCompiledArrays != 0u && kMaxNumSlotFields != 0u, "the schema holds a compiled unit with a slot field");

// One slot field of an array's element: the span of `length` consecutive Slots at `offset` there, one Slot or a native
// array of them, each naming one slot or kInvalidSlot.
struct SlotFieldAt {
    SlotFieldAt() = default;

    SlotFieldAt(std::uint16_t at, AddressSpace of, std::uint16_t span = 1u) :
        offset{at},
        length{span},
        space{of} {
    }

    std::uint16_t offset;
    std::uint16_t length;
    AddressSpace space;
};

// A compiled unit's arrays, one an n2io::Array field of its Reflect descriptor, in declaration order: the first are
// its module's UnitTables block's, in the order the block's layOut places them, any after those the module's own;
// beside them the two lists its slots are numbered over. Each views the image it was read from: valid until the
// image's next change. A span of consecutive `typed` arrays (ValuesOf fields) is ONE array of the block or of the
// trailing ones, held by the one of the compile's storage type.
struct CompiledArrays {
    struct Held {
        const char* data;
        std::size_t length;
        std::size_t elementSize;
        SlotFieldAt slotFields[kMaxNumSlotFields];
        std::size_t numSlotFields;
        bool typed;
        FloatingPointType valueType;
    };

    // The array at `index` as T's; empty where it holds no array of T's size.
    template<typename T>
    ConstArrayView<T> view(std::size_t index) const {
        if ((index >= length) || (arrays[index].elementSize != sizeof(T)) || (arrays[index].length == 0u)) {
            return ConstArrayView<T>{};
        }
        return ConstArrayView<T>{reinterpret_cast<const T*>(arrays[index].data), arrays[index].length};
    }

    // The length of `TUnit`'s compiled array `TField`: one readCompiledArrays read fits 32 bits.
    template<class TUnit, class TField>
    std::uint32_t lengthOf() const {
        return static_cast<std::uint32_t>(arrays[arrayIndexOf<TUnit, TField>()].length);
    }

    Held arrays[kMostCompiledArrays];
    std::size_t length;
    ConstArrayView<format::CompiledSlotTable> slotTables;
    ConstArrayView<format::CompiledSlotObject> slotObjects;
};

template<typename T>
CompiledArrays::Held heldArrayOf(ConstArrayView<T> values) {
    return CompiledArrays::Held{reinterpret_cast<const char*>(values.data()),
                                values.size(),
                                sizeof(T),
                                {},
                                0u,
                                false,
                                FloatingPointType::Float};
}

template<class TField, bool = IsSlotField<TField>::value>
struct SlotFieldOf {
    static void append(std::size_t /*offset*/, CompiledArrays::Held* /*held*/) {
    }
};

// The Slots one element holds by a tagged field of `TValue`: an Array<Slot> of a unit, a Slot or Slot[N] of a record.
template<typename TValue>
struct SlotSpanOf : std::integral_constant<std::size_t, std::is_array<TValue>::value ? std::extent<TValue>::value : 1u> {
    static_assert(std::is_same<typename std::remove_extent<TValue>::type, Slot>::value && (std::rank<TValue>::value <= 1u),
                  "a tagged field is an Array<Slot>, a Slot or a native array of them");
};

template<>
struct SlotSpanOf<n2io::Array<Slot>> : std::integral_constant<std::size_t, 1u> {};

// A tagged field: one slot field, its span SlotSpanOf.
template<class TField>
struct SlotFieldOf<TField, true> {
    static constexpr std::size_t kSpan = SlotSpanOf<typename TField::Value>::value;

    static void append(std::size_t offset, CompiledArrays::Held* held) {
        held->slotFields[held->numSlotFields++] =
            SlotFieldAt{static_cast<std::uint16_t>(offset), TField::kSlotSpace, static_cast<std::uint16_t>(kSpan)};
    }
};

struct ElementSlotFields {
    template<class TField>
    void operator()() {
        SlotFieldOf<TField>::append(TField::kOffset, held);
    }

    CompiledArrays::Held* held;
};

template<typename T>
void elementSlotFields(CompiledArrays::Held* /*held*/, std::false_type /*unused*/) {
}

template<typename T>
void elementSlotFields(CompiledArrays::Held* held, std::true_type /*unused*/) {
    ElementSlotFields fields{held};
    n2io::reflect::forEachField<T>(fields);
}

template<class TField>
FloatingPointType valueTypeOf(std::false_type /*unused*/) {
    return FloatingPointType::Float;
}

template<class TField>
FloatingPointType valueTypeOf(std::true_type /*unused*/) {
    return TField::kValueType;
}

// `held`'s element size, slot fields and value type as the unit's array field `TField` declares them: the field's own
// tags (an Array<Slot>'s, a ValuesOf), and the slot fields of its element's Reflect fields.
template<class TField>
void slotFieldsOf(CompiledArrays::Held* held) {
    using T = typename TField::Value::ValueType;
    static_assert(!IsSlotField<TField>::value || std::is_same<T, Slot>::value, "a tagged array holds Slots");
    static_assert(CompiledArrayField<TField>::kSlotFields <= kMaxNumSlotFields, "an element's slot fields fit CompiledArrays");
    static_assert(!IsValuesField<TField>::value || (CompiledArrayField<TField>::kSlotFields == 0u),
                  "a typed array holds no slot");
    held->elementSize = sizeof(T);
    held->numSlotFields = 0u;
    SlotFieldOf<TField>::append(0u, held);
    elementSlotFields<T>(held, std::integral_constant<bool, n2io::reflect::HasFields<T>::value>{});
    held->typed = IsValuesField<TField>::value;
    held->valueType = valueTypeOf<TField>(IsValuesField<TField>{});
}

// The end of the span of `arrays`' arrays from `offset` that is one array: the typed ones that follow it, or it alone.
inline std::size_t spanEndOf(const CompiledArrays& arrays, std::size_t offset) {
    std::size_t end = offset + 1u;
    while (arrays.arrays[offset].typed && (end < arrays.length) && arrays.arrays[end].typed) {
        ++end;
    }
    return end;
}

// The array of a span holding its bytes under one storage type, null where none is; `refused` where another array of a
// typed span is not empty, or two are of that type.
struct SpanHeld {
    const CompiledArrays::Held* held;
    bool refused;
};

// The SpanHeld of the span [offset, end) of `arrays` under the storage type `valueType`.
inline SpanHeld spanHeldOf(const CompiledArrays& arrays, std::size_t offset, std::size_t end, FloatingPointType valueType) {
    SpanHeld span{nullptr, false};
    for (std::size_t i = offset; i < end; ++i) {
        const CompiledArrays::Held& held = arrays.arrays[i];
        if (!held.typed || (held.valueType == valueType)) {
            span.refused = span.refused || (span.held != nullptr);
            span.held = &held;
        } else if (held.length != 0u) {
            span.refused = true;
        }
    }
    return span;
}

// Sets the arrays of `fields`, a unit's array fields as CompiledSlotFieldsOf declares them, to `arrays` in order: an
// untyped field to one, a typed span to one, viewed as the values of the span's field of the storage type `valueType`,
// every other field of the span empty; `fields->length` then counts the fields set. False where an untyped field's
// element size differs from its array's, a typed span's array is no whole number of its field's elements or is not
// empty and no field of the span is of `valueType`, or `arrays` holds more arrays than the fields.
inline bool setFieldArrays(ConstArrayView<CompiledArrays::Held> arrays, FloatingPointType valueType, CompiledArrays* fields) {
    std::size_t first = 0u;
    for (const CompiledArrays::Held& array : arrays) {
        if (first == fields->length) {
            return false;
        }
        const std::size_t end = spanEndOf(*fields, first);
        const std::size_t bytes = array.length * array.elementSize;
        bool held = false;
        for (std::size_t f = first; f < end; ++f) {
            CompiledArrays::Held& field = fields->arrays[f];
            const bool selected = !field.typed || (field.valueType == valueType);
            const bool sized = field.typed ? ((bytes % field.elementSize) == 0u) : (field.elementSize == array.elementSize);
            if (selected && (held || !sized)) {
                return false;
            }
            field.data = selected ? array.data : nullptr;
            field.length = selected ? bytes / field.elementSize : 0u;
            held = held || selected;
        }
        if (!held && (bytes != 0u)) {
            return false;
        }
        first = end;
    }
    fields->length = first;
    return true;
}

// Calls `visit(space, slot, at)` for every slot of `held`'s elements at `data` that names one, each Slot of a field's
// span alone, `at` its bytes: false at the first it refuses.
template<typename TByte, typename TVisit>
bool forEachSlot(const CompiledArrays::Held& held, TByte* data, TVisit&& visit) {
    for (std::size_t e = 0u; (e < held.length) && (held.numSlotFields != 0u); ++e) {
        TByte* element = data + e * held.elementSize;
        for (std::size_t f = 0u; f < held.numSlotFields; ++f) {
            const SlotFieldAt& field = held.slotFields[f];
            for (std::size_t s = 0u; s < field.length; ++s) {
                TByte* at = element + field.offset + s * sizeof(Slot);
                Slot slot{};
                std::memcpy(&slot, at, sizeof(Slot));
                if ((slot != kInvalidSlot) && !visit(field.space, slot, at)) {
                    return false;
                }
            }
        }
    }
    return true;
}

// A unit's numbering against one rig: in each space its slot numbers run from 0 over its `tables` of that space in list
// order, then its `objects` of that space, each taking `length` numbers; a segment is one of them, `offset` in the
// unit, `base` in the rig.
struct UnitSlotLayout {
    struct Segment {
        AddressSpace space;
        Slot offset;
        Slot length;
        Slot base;
    };

    explicit UnitSlotLayout(MemoryResource* memRes);

    // Dump: the lists of the rig slots `arrays` hold against `reserved`, the dumping fragment `fragment`'s. False: a
    // slot in no table of the fragment and no object of another, or a space whose numbers pass kInvalidSlot.
    bool collect(const CompiledArrays& arrays, const CompileFrame& reserved, FragmentKey fragment);
    // Restore: the lists `arrays` read, of the compile's `fragment`, against `reserved`, each entry read once. Ok;
    // NotResident where an own table is not reserved yet and `reserved` awaits it, or an object holds no span and `reserved`
    // awaits its fragment; else ModuleRefused for a list not strictly rising, padding not zero, an empty entry, a space no slot
    // field declares, a space past kInvalidSlot numbers, an own table the manifest does not list, the reservation holds at
    // another length or the rig never lays out, and an object of another database, of the fragment itself, of no span or of a
    // span of another length.
    Result read(const CompiledArrays& arrays, const Fragment& fragment, const CompileFrame& reserved);
    // kInvalidSlot where `rigSlot` lies in no segment of `space`.
    Slot unitSlotOf(AddressSpace space, Slot rigSlot) const;
    // Of a numbering `read` made Ok: kInvalidSlot where `unitSlot` lies in no segment of `space`.
    Slot rigSlotOf(AddressSpace space, Slot unitSlot) const {
        const std::size_t s = spaceIndex(space);
        const std::size_t at = std::size_t{rigSlotsFirst[s]} + unitSlot;
        return (at < rigSlotsFirst[s + 1ul]) ? rigSlots[at] : kInvalidSlot;
    }

    Vector<format::CompiledSlotTable> tables;
    Vector<format::CompiledSlotObject> objects;
    // Ascending by (space, first).
    Vector<Segment> segments;
    // Per space the rig slot of each unit slot in order, [rigSlotsFirst[s], rigSlotsFirst[s + 1]) of `rigSlots`: `read`
    // lays it out once from `segments`, so a restore's move of each slot is one read of it.
    DefaultInitVector<Slot> rigSlots;
    std::uint32_t rigSlotsFirst[kNumAddressSpaces + 1ul];

private:
    bool note(AddressSpace space, Slot slot, const CompileFrame& reserved, FragmentKey fragment);
    // A slot of note's in no own table: the object of another fragment holding it, noted apart from the base scan.
    bool noteObject(AddressSpace space, Slot slot, const CompileFrame& reserved, FragmentKey fragment);
    Result number(const CompileFrame& reserved, FragmentKey fragment);
    void layOutRigSlots();
};

template<class TUnit>
struct CompiledArraysRead {
    template<class TField>
    void operator()() {
        visit<TField>(n2io::reflect::IsArray<typename TField::Value>{});
    }

    template<class TField>
    void visit(std::false_type /*unused*/) {
    }

    template<class TField>
    void visit(std::true_type /*unused*/) {
        using T = typename TField::Value::ValueType;
        ConstArrayView<T> elements{};
        std::uint32_t length = 0u;
        // A length a block's Lengths field holds; an 8 GiB unit is past what a pin builds.
        if (!read || !readCompiledArray<TUnit>(bytes, TField::kOffset, &elements) || !asLength(elements.size(), &length)) {
            read = false;
            return;
        }
        take<TField>(elements);
    }

    template<class TField>
    void take(ConstArrayView<format::CompiledSlotTable> elements) {
        arrays->slotTables = elements;
    }

    template<class TField>
    void take(ConstArrayView<format::CompiledSlotObject> elements) {
        arrays->slotObjects = elements;
    }

    template<class TField, typename T>
    void take(ConstArrayView<T> elements) {
        CompiledArrays::Held& held = arrays->arrays[arrays->length++];
        held = heldArrayOf(elements);
        slotFieldsOf<TField>(&held);
    }

    ConstArrayView<char> bytes;
    CompiledArrays* arrays;
    bool read;
};

template<class TUnit>
struct CompiledArraysWrite {
    template<class TField>
    void operator()() {
        visit<TField>(n2io::reflect::IsArray<typename TField::Value>{});
    }

    template<class TField>
    void visit(std::false_type /*unused*/) {
    }

    template<class TField>
    void visit(std::true_type /*unused*/) {
        using T = typename TField::Value::ValueType;
        if (written) {
            written = assign<TField>(static_cast<const T*>(nullptr));
        }
    }

    template<class TField>
    bool assign(const format::CompiledSlotTable* /*unused*/) {
        return assignCompiledArray<TUnit, TField::kOffset, format::CompiledSlotTable>(image, id, slotTables);
    }

    template<class TField>
    bool assign(const format::CompiledSlotObject* /*unused*/) {
        return assignCompiledArray<TUnit, TField::kOffset, format::CompiledSlotObject>(image, id, slotObjects);
    }

    // The fields past `arrays`' are left as they are.
    template<class TField, typename T>
    bool assign(const T* /*unused*/) {
        if (next == arrays->length) {
            return true;
        }
        const CompiledArrays::Held& array = arrays->arrays[next++];
        const ConstArrayView<T> values =
            (array.length == 0u) ? ConstArrayView<T>{} : ConstArrayView<T>{reinterpret_cast<const T*>(array.data), array.length};
        return (array.elementSize == sizeof(T)) && assignCompiledArray<TUnit, TField::kOffset, T>(image, id, values);
    }

    n2io::ResidentImage* image;
    n2io::UnitId id;
    const CompiledArrays* arrays;
    ConstArrayView<format::CompiledSlotTable> slotTables;
    ConstArrayView<format::CompiledSlotObject> slotObjects;
    std::size_t next;
    bool written;
};

// Sets the slot fields of `arrays`' arrays from `TUnit`'s array fields but the two lists, in declaration order.
template<class TUnit>
struct CompiledSlotFieldsOf {
    template<class TField>
    void operator()() {
        visit<TField>(n2io::reflect::IsArray<typename TField::Value>{});
    }

    template<class TField>
    void visit(std::false_type /*unused*/) {
    }

    template<class TField>
    void visit(std::true_type /*unused*/) {
        held<TField>(IsSlotList<typename TField::Value::ValueType>{});
    }

    template<class TField>
    void held(std::true_type /*unused*/) {
    }

    template<class TField>
    void held(std::false_type /*unused*/) {
        if (next < arrays->length) {
            slotFieldsOf<TField>(&arrays->arrays[next]);
        }
        ++next;
    }

    CompiledArrays* arrays;
    std::size_t next;
};

// Moves every slot of `TUnit`'s unit at `id` of the Mutable `image` from the rig's numbering into `layout`'s.
template<class TUnit>
struct CompiledSlotsMove {
    template<class TField>
    void operator()() {
        visit<TField>(n2io::reflect::IsArray<typename TField::Value>{});
    }

    template<class TField>
    void visit(std::false_type /*unused*/) {
    }

    template<class TField>
    void visit(std::true_type /*unused*/) {
        held<TField>(IsSlotList<typename TField::Value::ValueType>{});
    }

    template<class TField>
    void held(std::true_type /*unused*/) {
    }

    template<class TField>
    void held(std::false_type /*unused*/) {
        using T = typename TField::Value::ValueType;
        CompiledArrays::Held array = heldArrayOf(ConstArrayView<T>{});
        slotFieldsOf<TField>(&array);
        if (!moved || (array.numSlotFields == 0u)) {
            return;
        }
        auto values = n2io::bufferOf<T, n2io::MemberOf<TUnit, TField::kOffset>>(image, id, n2io::traits::Mutable);
        if (!values) {
            moved = false;
            return;
        }
        array.length = static_cast<std::size_t>(values.length());
        const UnitSlotLayout& numbering = *layout;
        moved = forEachSlot(array, reinterpret_cast<char*>(values.data()), [&numbering](AddressSpace space, Slot slot, char* at) {
            const Slot unitSlot = numbering.unitSlotOf(space, slot);
            if (unitSlot == kInvalidSlot) {
                return false;
            }
            std::memcpy(at, &unitSlot, sizeof(Slot));
            return true;
        });
    }

    n2io::ResidentImage* image;
    n2io::UnitId id;
    const UnitSlotLayout* layout;
    bool moved;
};

// The arrays of `TUnit`'s unit `bytes` into `arrays`. False where the unit is shorter than `TUnit` or misaligned, or an
// array leaves the unit, sits misaligned, or is longer than 32 bits state.
template<class TUnit>
bool readCompiledArrays(ConstArrayView<char> bytes, CompiledArrays* arrays) {
    static_assert(CompiledArraysOf<TUnit>::kArrays <= kMostCompiledArrays, "a compiled unit's arrays fit CompiledArrays");
    arrays->length = 0u;
    arrays->slotTables = {};
    arrays->slotObjects = {};
    if ((bytes.size() < sizeof(TUnit)) || ((reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(TUnit)) != 0u)) {
        return false;
    }
    CompiledArraysRead<TUnit> reader{bytes, arrays, true};
    n2io::reflect::forEachField<TUnit>(reader);
    return reader.read;
}

// The tables of a unit that holds no block: every array of its compiled unit is one after the block.
struct NoCompiledBlock {
    struct Lengths {};

    static NoCompiledBlock layOut(const Lengths& /*lengths*/, BlockLayout* /*layout*/) {
        return NoCompiledBlock{};
    }
};

// Writes `tables`' block as the first arrays of `TUnit`'s unit at `id` of the Mutable `image`, one an array its layOut
// places (a typed span of fields one, held by its field of the compile's storage type `valueType`), then `trailing` as
// the arrays after those, inserting the unit where it holds none; a unit holding no block writes them empty, and a T
// that places none (NoCompiledBlock) writes `trailing` alone. Its slots are moved into the unit's own numbering over
// the lists of the tables and objects of `ports`' reservation they lie in, written beside. The unit written; null where
// setFieldArrays refuses the arrays, a slot lies in no table of the fragment and no object of another, or a writer
// refuses.
template<class TUnit, typename T>
TUnit* dumpCompiledTables(n2io::ResidentImage* image,
                          n2io::UnitId id,
                          const UnitTables<T>& tables,
                          const Ports& ports,
                          ConstArrayView<CompiledArrays::Held> trailing,
                          FloatingPointType valueType,
                          MemoryResource* memRes) {
    static_assert(CompiledArraysOf<TUnit>::kArrays <= kMostCompiledArrays, "a compiled unit's arrays fit CompiledArrays");
    const CompileFrame* reserved = PortsAccess::frame(ports);
    if ((reserved == nullptr) || !writableCompiledImage(image)) {
        return nullptr;
    }
    typename T::Lengths lengths{};
    std::size_t blockLength = std::numeric_limits<std::size_t>::max();
    if (tables.block.data() != nullptr) {
        std::memcpy(&lengths, tables.block.data(), sizeof(lengths));
        blockLength = tables.block.size();
    }
    PlacedArray placed[kMostCompiledArrays];
    BlockLayout layout{nullptr, sizeof(lengths), blockLength, ArrayView<PlacedArray>{placed, kMostCompiledArrays}};
    T::layOut(lengths, &layout);
    if (!layout.fits() || (layout.placed() > kMostCompiledArrays) || (layout.placed() + trailing.size() > kMostCompiledArrays)) {
        return nullptr;
    }
    CompiledArrays::Held arrays[kMostCompiledArrays];
    for (std::size_t i = 0u; i < layout.placed(); ++i) {
        const PlacedArray& at = placed[i];
        // A block that holds none is no address to offset.
        arrays[i] = CompiledArrays::Held{(at.length == 0u) ? nullptr : tables.block.data() + at.offset,
                                         at.length,
                                         at.elementSize,
                                         {},
                                         0u,
                                         false,
                                         FloatingPointType::Float};
    }
    for (std::size_t i = 0u; i < trailing.size(); ++i) {
        arrays[layout.placed() + i] = trailing[i];
    }
    CompiledArrays source{};
    source.length = CompiledArraysOf<TUnit>::kArrays;
    CompiledSlotFieldsOf<TUnit> fields{&source, 0u};
    n2io::reflect::forEachField<TUnit>(fields);
    UnitSlotLayout numbering{memRes};
    if (!setFieldArrays(ConstArrayView<CompiledArrays::Held>{arrays, layout.placed() + trailing.size()}, valueType, &source) ||
        !numbering.collect(source, *reserved, FragmentKey{image->assetId(), image->fragmentId()})) {
        return nullptr;
    }
    CompiledArraysWrite<TUnit> writer{
        image,
        id,
        &source,
        ConstArrayView<format::CompiledSlotTable>{numbering.tables.data(), numbering.tables.size()},
        ConstArrayView<format::CompiledSlotObject>{numbering.objects.data(), numbering.objects.size()},
        0u,
        true};
    n2io::reflect::forEachField<TUnit>(writer);
    CompiledSlotsMove<TUnit> move{image, id, &numbering, writer.written && (writer.next == source.length)};
    n2io::reflect::forEachField<TUnit>(move);
    return move.moved ? compiledUnitAt<TUnit>(image, id) : nullptr;
}

// The array of `arrays` each array of a unit is restored from, a span of them one (spanHeldOf under `valueType`), written
// into `sources` and viewed there: `placed`'s first, then those after the block, `kept` the storage of each of these
// (null: none). A null view where a span refuses, an array differs in length or element size from the one `placed`
// places for it (a typed span's in bytes: whole elements of the placed array, so a part of a line refuses, and at most
// its bytes, copied at their start, the rest the module's to write: a module widening the span's values places them
// longer), one after the block holds a slot and no storage,
// `arrays` holds fewer arrays than `placed` places, or fewer after them than `kept` names, or more than `sources` holds.
inline ConstArrayView<const CompiledArrays::Held*> restoredSources(const CompiledArrays& arrays,
                                                                   ConstArrayView<PlacedArray> placed,
                                                                   ConstArrayView<char*> kept,
                                                                   FloatingPointType valueType,
                                                                   ArrayView<const CompiledArrays::Held*> sources) {
    bool refused = false;
    std::size_t n = 0u;
    for (std::size_t first = 0u; (first < arrays.length) && !refused; ++n) {
        const std::size_t end = spanEndOf(arrays, first);
        const SpanHeld span = spanHeldOf(arrays, first, end, valueType);
        const CompiledArrays::Held* held = span.held;
        refused = span.refused || (n == sources.size());
        if (refused) {
            break;
        }
        const std::size_t bytes = (held == nullptr) ? 0u : held->length * held->elementSize;
        if (n < placed.size()) {
            const PlacedArray& at = placed[n];
            const bool sized = arrays.arrays[first].typed
                                   ? (((bytes % at.elementSize) == 0u) && (bytes <= at.length * at.elementSize))
                                   : ((held->length == at.length) && (held->elementSize == at.elementSize));
            refused = refused || !sized;
        } else {
            const bool stored = (n - placed.size() < kept.size()) && (kept[n - placed.size()] != nullptr);
            for (std::size_t i = first; i < end; ++i) {
                refused = refused || ((arrays.arrays[i].numSlotFields != 0u) && !stored);
            }
        }
        sources[n] = held;
        first = end;
    }
    if (refused || (n < placed.size()) || (n - placed.size() < kept.size())) {
        return ConstArrayView<const CompiledArrays::Held*>{};
    }
    return ConstArrayView<const CompiledArrays::Held*>{sources.data(), n};
}

// Allocates `tables` of `lengths` on `memRes` and copies into its block the first of `arrays`, one an array its layOut
// places, so that the block owns its tables and views no image, and the arrays after those into `trailing`, the
// module's storage of each (its length times its element size bytes; null: kept nowhere), and moves the copies' slots
// from the unit's numbering into the rig's, through the lists `arrays` read against `ports`' reservation (null: none;
// a unit holding no slot and listing no table or object reads none). A T that places no array (NoCompiledBlock)
// allocates nothing. ModuleRefused, nothing asked of `memRes`, where restoredSources refuses or the block refuses
// `lengths` as it refuses a compile's, both checked ahead of the lists, so lengths no reserve can mend never wait; then
// UnitSlotLayout::read's NotResident or ModuleRefused, nothing held, and ModuleRefused, nothing held, where a
// reservation is needed and `ports` holds none; ModuleRefused where a slot lies in no segment the reservation holds
// (`trailing` then holds what was copied). A slot a module reads as the first of a span (a joint's transform stride, a
// rotation's elements) is moved alone: the span's end is bounded by the module, which declares each slot of the span by
// slot through `ports` (Ports::write and read refuse one past its space's ceiling) ahead of its first use. The image's
// bytes may move after they are read: this move and every check of a restore read the copies alone.
template<typename T>
Result restoreCompiledTables(const CompiledArrays& arrays,
                             const typename T::Lengths& lengths,
                             const Ports* ports,
                             UnitTables<T>* tables,
                             ConstArrayView<char*> trailing,
                             FloatingPointType valueType,
                             MemoryResource* memRes) {
    bool slotted = (arrays.slotTables.size() != 0u) || (arrays.slotObjects.size() != 0u);
    for (std::size_t i = 0u; i < arrays.length; ++i) {
        slotted = slotted || (arrays.arrays[i].numSlotFields != 0u);
    }
    PlacedArray placed[kMostCompiledArrays];
    BlockLayout sizing{nullptr,
                       sizeof(lengths),
                       std::numeric_limits<std::size_t>::max(),
                       ArrayView<PlacedArray>{placed, kMostCompiledArrays}};
    T::layOut(lengths, &sizing);
    const std::size_t numPlaced = sizing.placed();
    const CompiledArrays::Held* storage[kMostCompiledArrays];
    if (!sizing.fits() || (numPlaced > kMostCompiledArrays)) {
        return Status::ModuleRefused;
    }
    const ConstArrayView<const CompiledArrays::Held*> sources =
        restoredSources(arrays,
                        ConstArrayView<PlacedArray>{placed, numPlaced},
                        trailing,
                        valueType,
                        ArrayView<const CompiledArrays::Held*>{storage, kMostCompiledArrays});
    if (sources.data() == nullptr) {
        return Status::ModuleRefused;
    }
    // Not ahead of the length checks: cl's Debug iterators allocate at a container's construction.
    UnitSlotLayout numbering{memRes};
    if (slotted) {
        const CompileFrame* reserved = (ports == nullptr) ? nullptr : PortsAccess::frame(*ports);
        const CompileContext* context = (ports == nullptr) ? nullptr : PortsAccess::context(*ports);
        if ((reserved == nullptr) || (context == nullptr)) {
            return Status::ModuleRefused;
        }
        const Result read = numbering.read(arrays, context->fragment(), *reserved);
        if (!read) {
            return read;
        }
    }
    if (numPlaced != 0u) {
        // restoredSources holds each placed array's source to that array's bytes, a typed span's to at most them: the copy
        // below writes every one but a typed span's rest, which the module writes.
        const Result allocated = tables->allocate(memRes, lengths, BlockFill::Written);
        if (!allocated) {
            return Status::ModuleRefused;
        }
    }
    for (std::size_t i = 0u; i < sources.size(); ++i) {
        const CompiledArrays::Held* held = sources[i];
        char* copy = (i < numPlaced) ? tables->block.data() + placed[i].offset
                                     : ((i - numPlaced < trailing.size()) ? trailing[i - numPlaced] : nullptr);
        if ((held == nullptr) || (held->length == 0u) || (copy == nullptr)) {
            continue;
        }
        std::memcpy(copy, held->data, held->length * held->elementSize);
        const bool moved = forEachSlot(*held, copy, [&numbering](AddressSpace space, Slot slot, char* at) {
            const Slot rigSlot = numbering.rigSlotOf(space, slot);
            if (rigSlot == kInvalidSlot) {
                return false;
            }
            std::memcpy(at, &rigSlot, sizeof(Slot));
            return true;
        });
        if (!moved) {
            if (numPlaced != 0u) {
                tables->release(memRes);
            }
            return Status::ModuleRefused;
        }
    }
    return Status::Ok;
}

}  // namespace impl

}  // namespace rl5
