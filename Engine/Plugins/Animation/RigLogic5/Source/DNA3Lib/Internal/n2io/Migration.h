// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Columns.h"
#include "n2io/Image.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/Manifest.h"
#include "n2io/QualifiedUnitKey.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/TypeList.h"
#include "n2io/Types.h"
#include "n2io/UnitSplice.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstring>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// Migration<TSrc, TDst, TRule, TStatements...>: an optional base of the
// UnitConverter of two declarations of one unit type whose fields the
// declarations pair. A converter written by hand, over Image::move or any
// other verb, is as valid and stands beside Migration ones in one chain.
// A destination field takes the source field of its name and value
// type, byte for byte - a slot map's ids and directory, nested arrays and
// strings included: the field's payload moves as one block and only the
// headers in the root are re-pointed, so no id is assigned and no entry
// rebuilt. Every field the names and types do not pair is STATED, or the
// converter does not compile:
//   Added<TDstField>             no source field fills it: a scalar starts
//                                zero, a list empty - absent beside its
//                                anchor on a keyless owner - and a column
//                                parallel to its table's key gets one entry
//                                per key, the column's defaultEntry()
//   Dropped<TSrcField>           no destination field takes it
//   Paired<TSrcField, TDstField> the pair although the names or the value
//                                types differ; the types store alike
// TRule states what the pairing cannot: Verbatim - every unit the source
// declaration admits is, migrated, one the destination admits - or a type
// whose `static bool apply(Image*, AbsOffType srcOff, AbsOffType dstOff)`
// runs over both units once the destination stands, to fill, re-encode or
// refuse.
//
// Premise: the source unit lies in declared order (what the UnitLayout gate
// judges). The checks here bound what the migration reads and writes; they
// do not judge the unit. A refusal ahead of the first write mutates
// nothing; a later one - an added column the store cannot hold, or the
// rule - leaves the destination for the conversion to evict and the source
// as it stood. What lies behind the source unit's last slot is not moved.

namespace n2io {

template<class TDstField>
struct Added {};

template<class TSrcField>
struct Dropped {};

template<class TSrcField, class TDstField>
struct Paired {};

struct Verbatim {
    static bool apply(Image* /*image*/, AbsOffType /*srcOff*/, AbsOffType /*dstOff*/) {
        return true;
    }
};

namespace impl {

constexpr bool sameName(const char* a, const char* b) {
    return (*a == *b) && ((*a == '\0') || sameName(a + 1, b + 1));
}

// Two value types whose stored bytes read alike: one type, or two enums of
// one size (a kept declaration's own enumerator set), under any Array or
// Pointer nesting.
template<typename A, typename B>
struct StoresAlike : std::integral_constant<bool,
                                            std::is_same<A, B>::value || (std::is_enum<A>::value && std::is_enum<B>::value &&
                                                                          sizeof(A) == sizeof(B) && alignof(A) == alignof(B))> {};

template<typename A, typename B>
struct StoresAlike<Array<A>, Array<B>> : StoresAlike<A, B> {};

template<typename A, typename B>
struct StoresAlike<Pointer<A>, Pointer<B>> : StoresAlike<A, B> {};

// What the statements say of destination field D: its stated source
// (void: none) and whether it is stated Added.
template<class D, class... TStatements>
struct StatedDestination {
    using Source = void;
    static const bool kAdded = false;
};

template<class D, class S, class... TRest>
struct StatedDestination<D, Paired<S, D>, TRest...> {
    using Source = S;
    static const bool kAdded = false;
};

template<class D, class... TRest>
struct StatedDestination<D, Added<D>, TRest...> {
    using Source = void;
    static const bool kAdded = true;
};

template<class D, class THead, class... TRest>
struct StatedDestination<D, THead, TRest...> : StatedDestination<D, TRest...> {};

template<class S, class... TStatements>
struct IsDropped : std::false_type {};

template<class S, class... TRest>
struct IsDropped<S, Dropped<S>, TRest...> : std::true_type {};

template<class S, class THead, class... TRest>
struct IsDropped<S, THead, TRest...> : IsDropped<S, TRest...> {};

template<class S, class... TStatements>
struct IsStatedSource : std::false_type {};

template<class S, class... TRest>
struct IsStatedSource<S, Dropped<S>, TRest...> : std::true_type {};

template<class S, class D, class... TRest>
struct IsStatedSource<S, Paired<S, D>, TRest...> : std::true_type {};

template<class S, class THead, class... TRest>
struct IsStatedSource<S, THead, TRest...> : IsStatedSource<S, TRest...> {};

// Which source fields destination field D takes: the one stated for it or,
// with none stated and D not Added, those of D's name and value type no
// statement speaks of.
template<class D, class TSrcList, class... TStatements>
struct TakenSource;

template<class D, class... TSrcFields, class... TStatements>
struct TakenSource<D, TypeList<TSrcFields...>, TStatements...> {
    using Stated = typename StatedDestination<D, TStatements...>::Source;
    static const bool kAdded = StatedDestination<D, TStatements...>::kAdded;
    static const bool kStated = !std::is_void<Stated>::value;
    static const std::size_t kLength = sizeof...(TSrcFields);

    static constexpr Verdicts<sizeof...(TSrcFields)> verdicts() {
        return Verdicts<sizeof...(TSrcFields)>{
            {(kStated ? std::is_same<Stated, TSrcFields>::value
                      : (!kAdded && std::is_same<typename TSrcFields::Value, typename D::Value>::value &&
                         sameName(TSrcFields::name(), D::name()) && !IsStatedSource<TSrcFields, TStatements...>::value))...,
             false}};
    }
};

template<class S, class D>
struct StatedPairStoresAlike : StoresAlike<typename S::Value, typename D::Value> {};

template<class D>
struct StatedPairStoresAlike<void, D> : std::true_type {};

// The source position destination field D takes, kNone where it takes
// none; kDecided false when D is neither paired nor stated, or is stated
// Paired with a source that stores apart.
template<class D, class TSrcList, class... TStatements>
struct SourceOf {
    using Taken = TakenSource<D, TSrcList, TStatements...>;
    static const std::size_t kNone = Taken::kLength;
    static const std::size_t value = NthTrueOf<Taken, 0u>::value;
    static const bool kDecided = (Taken::kAdded || value != kNone) && StatedPairStoresAlike<typename Taken::Stated, D>::value;
};

// The destination fields taking source field I.
template<std::size_t I, class TSrcList, class TDstList, class... TStatements>
struct NumTakers;

template<std::size_t I, class TSrcList, class... TDstFields, class... TStatements>
struct NumTakers<I, TSrcList, TypeList<TDstFields...>, TStatements...>
    : CountOf<(SourceOf<TDstFields, TSrcList, TStatements...>::value == I)...> {};

template<class TSrcList, class TDstList, class... TStatements>
struct DestinationsDecided;

template<class TSrcList, class... TDstFields, class... TStatements>
struct DestinationsDecided<TSrcList, TypeList<TDstFields...>, TStatements...>
    : AllOf<SourceOf<TDstFields, TSrcList, TStatements...>::kDecided...> {};

// Every source field is taken by exactly one destination field, or stated
// Dropped and taken by none.
template<class TSrcList, class TDstList, class TSeq, class... TStatements>
struct SourcesDecided;

template<class... TSrcFields, class TDstList, std::size_t... Is, class... TStatements>
struct SourcesDecided<TypeList<TSrcFields...>, TDstList, IndexSequence<Is...>, TStatements...>
    : AllOf<(NumTakers<Is, TypeList<TSrcFields...>, TDstList, TStatements...>::value ==
             (IsDropped<TSrcFields, TStatements...>::value ? 0u : 1u))...> {};

// The two lists are of one length and every destination field takes the
// source field of its own position: the two declarations lay the same bytes
// out the same way (each pair stores alike, so sizes, alignments and with
// them the offsets agree).
template<class TSrcList, class TDstList, class TSeq, class... TStatements>
struct TakesInPlace;

template<class... TSrcFields, class... TDstFields, std::size_t... Is, class... TStatements>
struct TakesInPlace<TypeList<TSrcFields...>, TypeList<TDstFields...>, IndexSequence<Is...>, TStatements...>
    : AllOf<(sizeof...(TSrcFields) == sizeof...(TDstFields)),
            (SourceOf<TDstFields, TypeList<TSrcFields...>, TStatements...>::value == Is)...> {};

// The headers of a field whose root bytes were copied from `srcField`:
// each still holds the offset it had there, and is re-pointed at the place
// its target took in the moved block. A target outside the field's range
// (an empty header off its cursor) lands on the nearer end of the block.
struct PairedHeaderRepointer : reflect::Walker<PairedHeaderRepointer> {
    const char* base;
    AbsOffType srcField;
    AbsOffType dstField;
    AbsOffType rangeStart;
    AbsOffType rangeEnd;
    AbsOffType cursor;

    PairedHeaderRepointer(const char* base_,
                          AbsOffType srcField_,
                          AbsOffType dstField_,
                          AbsOffType rangeStart_,
                          AbsOffType rangeEnd_,
                          AbsOffType cursor_) :
        base(base_),
        srcField(srcField_),
        dstField(dstField_),
        rangeStart(rangeStart_),
        rangeEnd(rangeEnd_),
        cursor(cursor_) {
    }

    using reflect::Walker<PairedHeaderRepointer>::operator();

    RelOffType repointed(AbsOffType dstHeader, RelOffType stored) const {
        const AbsOffType srcHeader = srcField + (dstHeader - dstField);
        const AbsOffType target = srcHeader + static_cast<AbsOffType>(stored);
        const AbsOffType place = target < rangeStart
                                     ? cursor
                                     : (target > rangeEnd ? cursor + (rangeEnd - rangeStart) : cursor + (target - rangeStart));
        return static_cast<RelOffType>(place) - static_cast<RelOffType>(dstHeader);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& /*owner*/) {
        array.relOffset = repointed(offsetOf(base, array), array.relOffset);
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& pointer, Owner& /*owner*/) {
        if (!pointer.isNull()) {
            pointer.relOffset = repointed(offsetOf(base, pointer), pointer.relOffset);
        }
    }
};

// What a migration keeps of the slots a UnitSlotCollector lists: `first`,
// where the first one listed since it was last reset lies (0: none),
// `end`, the end of the last one, and `ordered` while each lies at or
// behind the end of the one before it.
struct DeclaredOrderSlots {
    AbsOffType first;
    AbsOffType end;
    bool ordered;

    void push_back(const UnitSlot& slot) {
        if (slot.size != 0u) {
            if (first == 0u) {
                first = slot.data;
            }
            ordered = ordered && slot.data >= end;
            end = slot.data + slot.size;
        }
    }
};

struct PayloadRange {
    AbsOffType start;
    AbsOffType end;
};

template<class TUnit, class TList>
struct PayloadRanges;

// The payload range of every root field of the unit at `unitOff`, in
// declared order; false when the slots do not lie in declared order
// inside the unit.
template<class TUnit, class... TFields>
struct PayloadRanges<TUnit, TypeList<TFields...>> {
    static const std::size_t kLength = sizeof...(TFields);

    PayloadRange ranges[sizeof...(TFields) + 1u];

    bool find(Image* image, AbsOffType unitOff, AbsOffType unitEnd) {
        const char* base = image->get(0);
        auto& unit = *viewAs<TUnit>(image->get(unitOff));
        UnitDataStartFinder payloadStart{unitOff};
        payloadStart.operator()<TUnit>();
        if (payloadStart.result > unitEnd) {
            return false;
        }
        DeclaredOrderSlots slots{0u, payloadStart.result, true};
        UnitSlotCollector<DeclaredOrderSlots> collector{base, payloadStart.result, unitEnd, &slots};
        AbsOffType firsts[sizeof...(TFields) + 1u] = {};
        std::size_t i = 0u;
        using expander = int[];
        (void)expander{0, (firsts[i++] = firstPayloadOf<TFields>(&collector, unit), 0)...};
        if (collector.corrupt || !slots.ordered) {
            return false;
        }
        // Every slot lies behind the one before it: so do the fields' firsts.
        AbsOffType next = slots.end;
        for (std::size_t k = kLength; k-- > 0u;) {
            if (firsts[k] == 0u) {
                ranges[k] = PayloadRange{next, next};
                continue;
            }
            ranges[k] = PayloadRange{firsts[k], next};
            next = firsts[k];
        }
        return true;
    }

private:
    // The first payload byte TField owns - where the first slot its walk
    // lists lies; 0 when it owns none.
    template<class TField>
    static AbsOffType firstPayloadOf(UnitSlotCollector<DeclaredOrderSlots>* collector, TUnit& unit) {
        collector->slots->first = 0u;
        (*collector)(TField::name(), TField::of(unit), unit);
        return collector->slots->first;
    }
};

template<class TSrc, class TDst, class... TStatements>
struct MigrationPlan {
    using SrcList = typename reflect::PlacedFields<typename Reflect<TSrc>::Fields::List>::type;
    using DstList = typename reflect::PlacedFields<typename Reflect<TDst>::Fields::List>::type;

    static_assert(TSrc::type() == TDst::type(), "a migration runs between two declarations of one unit type");
    static_assert(DestinationsDecided<SrcList, DstList, TStatements...>::value,
                  "a destination field pairs with no source field of its name and value type: state it Added, or "
                  "Paired with the source field whose bytes it takes (the two value types must store alike)");
    static_assert(
        SourcesDecided<SrcList, DstList, typename MakeIndexSequence<Reflect<TSrc>::Fields::kLength>::type, TStatements...>::value,
        "every source field is taken by exactly one destination field, or stated Dropped and taken by none");
};

template<class TSrc, class TDst, class... TStatements>
struct MigrationRun {
    using SrcList = typename MigrationPlan<TSrc, TDst, TStatements...>::SrcList;
    using DstList = typename MigrationPlan<TSrc, TDst, TStatements...>::DstList;

    Image* image;
    AbsOffType srcOff;
    AbsOffType dstOff;
    PayloadRanges<TSrc, SrcList> src;
    AbsOffType cursor;
    SizeType total;
    bool sized;

    template<class D>
    struct SourceIndex : std::integral_constant<std::size_t, SourceOf<D, SrcList, TStatements...>::value> {};

    template<class D>
    struct TakesSource : std::integral_constant<bool, SourceIndex<D>::value != SourceOf<D, SrcList, TStatements...>::kNone> {};

    template<class D>
    void measure() {
        measure<D>(TakesSource<D>{});
    }

    template<class D>
    void measure(std::true_type) {
        const PayloadRange& range = src.ranges[SourceIndex<D>::value];
        total += range.end - range.start;
    }

    template<class D>
    void measure(std::false_type) {
    }

    template<class D>
    void place() {
        place<D>(TakesSource<D>{});
    }

    template<class D>
    void place(std::true_type) {
        using S = typename At<SrcList, SourceIndex<D>::value>::type;
        const char* base = image->get(0);
        auto& srcUnit = *viewAs<TSrc>(image->get(srcOff));
        auto& dstUnit = *viewAs<TDst>(image->get(dstOff));
        const PayloadRange& range = src.ranges[SourceIndex<D>::value];
        const SizeType bytes = range.end - range.start;
        std::memcpy(static_cast<void*>(&D::of(dstUnit)), static_cast<const void*>(&S::of(srcUnit)), sizeof(typename D::Value));
        if (bytes != 0u) {
            std::memcpy(image->get(cursor), image->get(range.start), static_cast<std::size_t>(bytes));
        }
        PairedHeaderRepointer repointer{base,
                                        offsetOf(base, S::of(srcUnit)),
                                        offsetOf(base, D::of(dstUnit)),
                                        range.start,
                                        range.end,
                                        cursor};
        repointer(D::name(), D::of(dstUnit), dstUnit);
        cursor += bytes;
    }

    template<class D>
    void place(std::false_type) {
        // No source fills the field: its headers stand empty at the cursor.
        auto& dstUnit = *viewAs<TDst>(image->get(dstOff));
        const AbsOffType field = offsetOf(image->get(0), D::of(dstUnit));
        LayoutInitializer empty{image, cursor, field, field + sizeOf<typename D::Value>()};
        empty(D::name(), D::of(dstUnit), dstUnit);
    }

    template<class D>
    void size() {
        judgeDefault<D>(std::integral_constant<bool, HasDefaultEntry<D>::value>{});
        typedef std::integral_constant<bool, !TakesSource<D>::value && FieldColumnMetadata<D>::kKeyParallel> KeyedColumn;
        size<D>(KeyedColumn{});
    }

    template<class D>
    void size(std::true_type) {
        if (!sized) {
            return;
        }
        auto& dstUnit = *viewAs<TDst>(image->get(dstOff));
        const LengthType length = ColumnsOf<TDst>::KeyField::of(dstUnit).ids.length();
        if (length != 0u) {
            sized = image->resize(offsetOf(image->get(0), D::of(dstUnit)), &length, LengthType{1u}, Propagation::Off).applied;
            if (sized) {
                enterDefault<D>(std::integral_constant<bool, HasDefaultEntry<D>::value>{});
            }
        }
    }

    // A default any destination field states is judged, whichever the
    // field's place in the migration.
    template<class D>
    static void judgeDefault(std::true_type) {
        static_assert(sizeof(DefaultEntryOf<D>) != 0u, "");
    }

    template<class D>
    static void judgeDefault(std::false_type) {
    }

    template<class D>
    void enterDefault(std::true_type) {
        auto& column = D::of(*viewAs<TDst>(image->get(dstOff)));
        const typename DefaultEntryOf<D>::type entry = D::defaultEntry();
        for (LengthType i = 0u; i < column.length(); ++i) {
            column.data()[i] = entry;
        }
    }

    template<class D>
    void enterDefault(std::false_type) {
    }

    template<class D>
    void size(std::false_type) {
    }
};

template<class TList>
struct MigrationSteps;

template<class... TDstFields>
struct MigrationSteps<TypeList<TDstFields...>> {
    template<class TRun>
    static void measure(TRun& run) {
        N2IO_UNUSED(run);
        using expander = int[];
        (void)expander{0, (run.N2IO_TEMPLATE_KEYWORD measure<TDstFields>(), 0)...};
    }

    template<class TRun>
    static void place(TRun& run) {
        N2IO_UNUSED(run);
        using expander = int[];
        (void)expander{0, (run.N2IO_TEMPLATE_KEYWORD place<TDstFields>(), 0)...};
    }

    template<class TRun>
    static void size(TRun& run) {
        N2IO_UNUSED(run);
        using expander = int[];
        (void)expander{0, (run.N2IO_TEMPLATE_KEYWORD size<TDstFields>(), 0)...};
    }
};

}  // namespace impl

template<class TSrc, class TDst, class TRule, class... TStatements>
struct Migration {
    // The pairing is judged where the converter is declared.
    static_assert(sizeof(impl::MigrationPlan<TSrc, TDst, TStatements...>) != 0u, "");

    static constexpr bool exists() {
        return true;
    }

    // One layout under two versions and nothing for a rule to judge.
    static constexpr bool convertsInPlace() {
        return std::is_same<TRule, Verbatim>::value && sizeof(TSrc) == sizeof(TDst) &&
               impl::TakesInPlace<typename impl::MigrationPlan<TSrc, TDst, TStatements...>::SrcList,
                                  typename impl::MigrationPlan<TSrc, TDst, TStatements...>::DstList,
                                  typename impl::MakeIndexSequence<Reflect<TDst>::Fields::kLength>::type,
                                  TStatements...>::value;
    }

    static bool convert(Image* srcImg, AbsOffType srcOff, Image* dstImg, AbsOffType dstOff) {
        using Plan = impl::MigrationPlan<TSrc, TDst, TStatements...>;
        using Run = impl::MigrationRun<TSrc, TDst, TStatements...>;
        using Steps = impl::MigrationSteps<typename Plan::DstList>;
        if (srcImg != dstImg) {
            return false;
        }
        Image* image = dstImg;
        const char* base = image->get(0);
        const Index* srcEntry = indexTableOf(image)->get(srcOff, base);
        const Index* dstEntry = indexTableOf(image)->get(dstOff, base);
        // The destination is the fresh root the conversion inserted: no payload yet.
        if ((srcEntry == nullptr) || (dstEntry == nullptr) || (srcEntry->offset(base) != srcOff) ||
            (dstEntry->offset(base) != dstOff) || (srcEntry->size < impl::pointerSlotSize<TSrc>()) ||
            (dstEntry->size != impl::pointerSlotSize<TDst>())) {
            return false;
        }
        const impl::QualifiedUnitKey srcKey = impl::qualifiedUnitKeyOf(*srcEntry);
        const impl::QualifiedUnitKey dstKey = impl::qualifiedUnitKeyOf(*dstEntry);
        Run run{image, srcOff, dstOff, {}, 0u, 0u, true};
        if (!run.src.find(image, srcOff, srcOff + srcEntry->size)) {
            return false;
        }
        Steps::measure(run);
        run.cursor = extendUnit(image, dstOff, run.total);
        if (run.cursor == 0u) {
            return false;
        }
        // A source behind the destination moved with the bytes the destination took.
        const SizeType moved = impl::offsetOfUnit(image, srcKey) - srcOff;
        run.srcOff += moved;
        for (std::size_t i = 0u; i < run.src.kLength; ++i) {
            run.src.ranges[i].start += moved;
            run.src.ranges[i].end += moved;
        }
        Steps::place(run);
        Steps::size(run);
        image->dirty(dstOff);
        if (!run.sized) {
            return false;
        }
        return TRule::apply(image, impl::offsetOfUnit(image, srcKey), impl::offsetOfUnit(image, dstKey));
    }
};

}  // namespace n2io
