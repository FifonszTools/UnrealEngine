// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Test-time conformance checks for the declaration roles in n2io/Schema.h;
// a schema's test suite asserts them per unit type. Every walk runs over a
// zeroed staging object (structure only), so no image is needed.

#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/Types.h"
#include "n2io/Utils.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstring>
#include <new>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace impl {

// Uniform view over a maybe-absent declaration, so one runtime visitor
// serves declared and undeclared units alike.
template<class TUnit, bool Declared = IsKeyedTable<TUnit>::value>
struct DeclarationOf;

template<class TUnit>
struct DeclarationOf<TUnit, true> {
    static bool declared() {
        return true;
    }

    static std::size_t keyOffset() {
        return ParallelColumnsOf<TUnit>::kKeyOffset;
    }

    static std::size_t columnsLength() {
        return ParallelColumnsOf<TUnit>::kLength;
    }

    static bool declaresColumn(std::size_t memberOffset) {
        return ParallelColumnsOf<TUnit>::declaresColumn(memberOffset);
    }
};

template<class TUnit>
struct DeclarationOf<TUnit, false> {
    static bool declared() {
        return false;
    }

    static std::size_t keyOffset() {
        return 0;
    }

    static std::size_t columnsLength() {
        return 0;
    }

    static bool declaresColumn(std::size_t) {
        return false;
    }
};

}  // namespace impl

struct ParallelConformanceReport {
    bool declared;               // ParallelColumnsOf<TUnit> is specialized
    bool keyIsSlotMap;           // the declared key offset names a SlotMap member
    std::size_t numSlotMaps;     // SlotMap members met on the walk
    std::size_t numArrays;       // direct Array members met on the walk
    std::size_t columnsMatched;  // declared column offsets that named an Array member
    std::size_t unclassified;    // Array members with no declared role at all
    std::size_t misclassified;   // offsets declared BOTH parallel and shared
};

namespace impl {

template<class TUnit>
struct ParallelConformanceDetector : reflect::Walker<ParallelConformanceDetector<TUnit>> {
    const char* unitBase;
    ParallelConformanceReport report;

    explicit ParallelConformanceDetector(const char* unitBase_) :
        unitBase(unitBase_),
        report() {
        report.declared = DeclarationOf<TUnit>::declared();
    }

    using reflect::Walker<ParallelConformanceDetector<TUnit>>::operator();

    template<std::uint16_t OTV>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, TUnit& /*owner*/) {
        ++report.numSlotMaps;
        if (report.declared && offsetOf(unitBase, slotMap) == DeclarationOf<TUnit>::keyOffset()) {
            report.keyIsSlotMap = true;
        }
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Array<U>& array, Owner& /*owner*/) {
        ++report.numArrays;
        const auto abs = offsetOf(unitBase, array);
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto memberOffset = static_cast<std::size_t>(abs);
        N2IO_IGNORE_USELESS_CAST_POP
        const bool parallel = DeclarationOf<TUnit>::declaresColumn(memberOffset);
        const bool optedOut = ColumnsOf<TUnit>::declaresPool(memberOffset);
        // Completeness asks only that every Array member carries SOME column
        // role - the key, a reference or a data column under any disposition
        // (key-parallel, ParallelTo, Matrix, Anchor or Pool).
        const bool classified = ColumnsOf<TUnit>::classifies(memberOffset);
        if (parallel) {
            ++report.columnsMatched;
        }
        if (parallel && optedOut) {
            ++report.misclassified;
        }
        if (!classified) {
            ++report.unclassified;
        }
        // No descent: direct members only.
    }

    template<typename U, class Owner>
    void operator()(const char* /*name*/, Pointer<U>& /*pointer*/, Owner& /*owner*/) {
    }

    // A record's own columns answer to its own declaration.
    template<class TRecord, class Owner>
    void descendRecord(const char* /*name*/, TRecord& /*record*/, Owner& /*owner*/) {
    }
};

}  // namespace impl

template<class TUnit>
inline ParallelConformanceReport checkParallelColumns() {
    // Placement-new a real TUnit rather than type-punning a char[]: value-init
    // zeroes the relative-pointer members and the walk runs on a genuine
    // TUnit* with no strict-aliasing violation.
    alignas(TUnit) char staging[sizeof(TUnit)];
    TUnit* unit = new (static_cast<void*>(staging)) TUnit();
    impl::ParallelConformanceDetector<TUnit> detector{staging};
    reflect::applyFields(*unit, detector);
    unit->~TUnit();
    return detector.report;
}

// An undeclared unit conforms only when it has no SlotMap - every keyed unit
// must declare its table (an empty column pack is valid for a keyed unit
// with only off-table pools). A declared unit conforms when its key names
// the unit's single SlotMap, every declared offset matched an Array member,
// and every Array member is classified exactly once.
template<class TUnit>
inline bool conformsToParallelColumns() {
    const auto report = checkParallelColumns<TUnit>();
    if (!report.declared) {
        return report.numSlotMaps == 0;
    }
    return report.keyIsSlotMap && report.numSlotMaps == 1 && report.misclassified == 0 && report.unclassified == 0 &&
           report.columnsMatched == impl::DeclarationOf<TUnit>::columnsLength();
}

// Descriptor names identify members wherever a path is spoken by name
// (introspection paths, reference metadata, diagnostics): two fields of one
// record sharing a name are indistinguishable there. Checked for the owner
// and every record reachable through Array / Pointer / native-array
// wrappers.

namespace impl {

template<class TName, class TList>
struct NameUnusedIn;

template<class TName>
struct NameUnusedIn<TName, TypeList<>> {
    static bool check() {
        return true;
    }
};

template<class TName, class THead, class... TTail>
struct NameUnusedIn<TName, TypeList<THead, TTail...>> {
    static bool check() {
        return std::strcmp(TName::name(), THead::name()) != 0 && NameUnusedIn<TName, TypeList<TTail...>>::check();
    }
};

template<class TList>
struct DescriptorNamesUnique;

template<class T, bool Described = reflect::IsReflectable<T>::value && !reflect::IsSlotMap<T>::value>
struct UnwrappedNamesUnique;

template<class T>
struct UnwrappedNamesUnique<T, false> {
    static bool check() {
        return true;
    }
};

template<class T>
struct UnwrappedNamesUnique<T, true> {
    static bool check() {
        return DescriptorNamesUnique<typename Reflect<T>::Fields::List>::check();
    }
};

// Strips one wrapper per step; the unstripped arm must not name a strip
// again (&& does not short-circuit template instantiation).
template<class T, bool Wrapped = walk::impl::StripWrapper<T>::kStripped>
struct MemberNamesUnique {
    static bool check() {
        return UnwrappedNamesUnique<T>::check();
    }
};

template<class T>
struct MemberNamesUnique<T, true> {
    static bool check() {
        return MemberNamesUnique<typename walk::impl::StripWrapper<T>::type>::check();
    }
};

template<>
struct DescriptorNamesUnique<TypeList<>> {
    static bool check() {
        return true;
    }
};

template<class THead, class... TTail>
struct DescriptorNamesUnique<TypeList<THead, TTail...>> {
    static bool check() {
        return NameUnusedIn<THead, TypeList<TTail...>>::check() && MemberNamesUnique<typename THead::Value>::check() &&
               DescriptorNamesUnique<TypeList<TTail...>>::check();
    }
};

}  // namespace impl

template<class TOwner>
inline bool conformsToUniqueDescriptorNames() {
    return impl::DescriptorNamesUnique<typename Reflect<TOwner>::Fields::List>::check();
}

// Declared-reference completeness: every field-visited column whose leaf is
// PersistentId must be CLASSIFIED by its owner's column descriptor - the
// SlotMap key (KeyColumn), a declared reference (RefColumn), or the
// deliberate opt-out (DataColumn: own-keyspace bookkeeping, never
// scanned/nulled/closed over). Record-typed members recurse into the
// record's own ColumnsOf.

struct ReferenceConformanceReport {
    std::size_t pidColumns;    // PersistentId-leaf columns met, under any wrapper chain
    std::size_t classified;    // ... that the descriptor classifies
    std::size_t refsMatched;   // declared reference offsets the walk visited
    std::size_t declaredRefs;  // length of the declared reference columns
    // Records with a scalar ErasedWithTarget column reached otherwise than
    // as an Array element - held directly, behind a Pointer or in a native
    // array - which the table walk has no array to erase from: declarable
    // but unreachable, so conformance REJECTS them - silence never means
    // completeness.
    std::size_t erasersUnreachable;
    bool nestedOk;  // every reachable record conforms too
};

namespace impl {

template<class TOwner>
ReferenceConformanceReport checkOwnerReferencesReport(bool arrayElement);

template<class TOwner>
struct ReferenceConformanceDetector : reflect::Walker<ReferenceConformanceDetector<TOwner>> {
    const char* base;
    ReferenceConformanceReport report;

    // The leaf under a stored value's wrapper chain (Array, Pointer, native
    // array in any order and depth), derived independently of the walkers
    // this check gates, and whether the innermost wrapper is an Array - the
    // leaf an Array element.
    template<class V>
    struct ValueLeaf {
        using Leaf = V;
        static const bool kWrapped = false;
        static const bool kArrayElement = false;
    };

    template<class U>
    struct ValueLeaf<Array<U>> {
        using Leaf = typename ValueLeaf<U>::Leaf;
        static const bool kWrapped = true;
        static const bool kArrayElement = !ValueLeaf<U>::kWrapped || ValueLeaf<U>::kArrayElement;
    };

    template<class U>
    struct ValueLeaf<Pointer<U>> {
        using Leaf = typename ValueLeaf<U>::Leaf;
        static const bool kWrapped = true;
        static const bool kArrayElement = ValueLeaf<U>::kWrapped && ValueLeaf<U>::kArrayElement;
    };

    template<class U, std::size_t N>
    struct ValueLeaf<U[N]> {
        using Leaf = typename ValueLeaf<U>::Leaf;
        static const bool kWrapped = true;
        static const bool kArrayElement = ValueLeaf<U>::kWrapped && ValueLeaf<U>::kArrayElement;
    };

    explicit ReferenceConformanceDetector(const char* base_) :
        base(base_),
        report() {
        report.declaredRefs = ColumnsOf<TOwner>::kReferenceColumnsLength;
        report.nestedOk = true;
    }

    using reflect::Walker<ReferenceConformanceDetector<TOwner>>::operator();

    void leaf(std::size_t memberOffset) {
        ++report.pidColumns;
        if (ColumnsOf<TOwner>::classifies(memberOffset)) {
            ++report.classified;
        }
        if (ColumnsOf<TOwner>::declaresReference(memberOffset)) {
            ++report.refsMatched;
        }
    }

    // The reference walk reaches every nested record (native arrays and
    // Pointer targets included); the record's own conformance decides.
    template<class U>
    void mergeNested(bool arrayElement) {
        const ReferenceConformanceReport nested = checkOwnerReferencesReport<U>(arrayElement);
        const bool ok = nested.nestedOk && nested.erasersUnreachable == 0 && nested.pidColumns == nested.classified &&
                        nested.refsMatched == nested.declaredRefs;
        if (!ok) {
            report.nestedOk = false;
        }
    }

    template<std::uint16_t OTV, class TO>
    void operator()(const char* /*name*/, SlotMap<OTV>& slotMap, TO& /*owner*/) {
        // The key's ids ARE PersistentIds; KeyColumn classifies the whole member.
        N2IO_IGNORE_USELESS_CAST_PUSH
        leaf(static_cast<std::size_t>(offsetOf(base, slotMap)));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    template<class TO>
    void operator()(const char* /*name*/, PersistentId& member, TO& /*owner*/) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        leaf(static_cast<std::size_t>(offsetOf(base, member)));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // A PersistentId leaf behind ANY wrapper chain is one classified CELL
    // column; a described leaf behind any chain conforms type-level - the
    // walk descends every present element and target.
    template<class U, class TO>
    void operator()(const char* /*name*/, Array<U>& member, TO& /*owner*/) {
        wrapped(member);
    }

    template<class U, class TO>
    void operator()(const char* /*name*/, Pointer<U>& member, TO& /*owner*/) {
        wrapped(member);
    }

    // A native array's elements are stored content.
    template<class U, std::size_t N, class TO>
    void operator()(const char* /*name*/, U (&member)[N], TO& /*owner*/) {
        wrapped(member);
    }

    // Direct records merge type-level (MergeDirectRecords), offset-owning
    // and offset-free alike.
    template<class TRecord, class TO>
    void descendRecord(const char* /*name*/, TRecord& /*record*/, TO& /*owner*/) {
    }

    template<class V>
    void wrapped(V& member) {
        using Leaf = typename ValueLeaf<V>::Leaf;
        N2IO_IGNORE_USELESS_CAST_PUSH
        wrappedLeaf<Leaf>(
            static_cast<std::size_t>(offsetOf(base, member)),
            ValueLeaf<V>::kArrayElement,
            std::integral_constant<bool, std::is_same<Leaf, PersistentId>::value>(),
            std::integral_constant<bool, reflect::IsReflectable<Leaf>::value && !reflect::IsSlotMap<Leaf>::value>());
        N2IO_IGNORE_USELESS_CAST_POP
    }

    template<class Leaf>
    void wrappedLeaf(std::size_t memberOffset, bool /*arrayElement*/, std::true_type /*pid cell*/, std::false_type) {
        leaf(memberOffset);
    }

    template<class Leaf>
    void wrappedLeaf(std::size_t /*memberOffset*/, bool arrayElement, std::false_type, std::true_type /*record*/) {
        mergeNested<Leaf>(arrayElement);
    }

    template<class Leaf>
    void wrappedLeaf(std::size_t /*memberOffset*/, bool /*arrayElement*/, std::false_type, std::false_type) {
    }
};

// Direct described members, whether the layout walks keep them whole or
// descend them, conform by their own declaration. Type-level pass over the
// owner's field list: a leaf overload on the detector would be ambiguous
// with the walker's generic leaf.
template<class TDetector, class TList>
struct MergeDirectRecords;

template<class TDetector>
struct MergeDirectRecords<TDetector, TypeList<>> {
    static void apply(TDetector& /*detector*/) {
    }
};

template<class TDetector, class THead, class... TTail>
struct MergeDirectRecords<TDetector, TypeList<THead, TTail...>> {
    template<class V>
    static void merge(TDetector& detector, std::true_type /*direct record*/) {
        detector.template mergeNested<V>(false);
    }

    template<class V>
    static void merge(TDetector& /*detector*/, std::false_type) {
    }

    static void apply(TDetector& detector) {
        using Value = typename THead::Value;
        merge<Value>(detector,
                     std::integral_constant<bool,
                                            reflect::IsReflectable<Value>::value && !reflect::IsSlotMap<Value>::value &&
                                                !reflect::IsArray<Value>::value && !reflect::IsPointer<Value>::value>());
        MergeDirectRecords<TDetector, TypeList<TTail...>>::apply(detector);
    }
};

inline std::size_t unreachableErasers(bool arrayElement, std::true_type /*a scalar ErasedWithTarget column*/) {
    return arrayElement ? 0u : 1u;
}

inline std::size_t unreachableErasers(bool /*arrayElement*/, std::false_type) {
    return 0u;
}

template<class TOwner>
ReferenceConformanceReport checkOwnerReferencesReport(bool arrayElement) {
    alignas(TOwner) char staging[sizeof(TOwner)];
    TOwner* owner = new (static_cast<void*>(staging)) TOwner();
    ReferenceConformanceDetector<TOwner> detector{staging};
    reflect::applyFields(*owner, detector);
    MergeDirectRecords<ReferenceConformanceDetector<TOwner>, typename Reflect<TOwner>::Fields::List>::apply(detector);
    owner->~TOwner();
    detector.report.erasersUnreachable +=
        unreachableErasers(arrayElement, std::integral_constant<bool, ColumnsOf<TOwner>::kErasedWithTarget>{});
    return detector.report;
}

}  // namespace impl

// An owner conforms when every PersistentId-bearing column it - or any
// record reachable from it - carries is classified by the owning descriptor
// (the undeclared default classifies nothing), AND every declared reference
// is reachable through the field walk: a walk-invisible reference silently
// escapes byte-order swap, compare, introspection and the reference walk.
// The owner's own scalar ErasedWithTarget columns are its container's
// business (a unit has none: the edit table walk refuses one statically).
template<class TOwner>
inline bool conformsToDeclaredReferences() {
    const auto report = impl::checkOwnerReferencesReport<TOwner>(true);
    return report.nestedOk && report.erasersUnreachable == 0 && report.pidColumns == report.classified &&
           report.refsMatched == report.declaredRefs;
}

// Byte-coverage totality: every byte of a wire struct is field-visited
// exactly once or padding the field list derives. Zero marks = a
// walk-invisible hole (escapes swap / compare / introspection / remap); two
// marks = a double visit (swapped twice = silently NOT swapped). Round-trip
// identity oracles are structurally blind to both. A member left out of the
// list that fits inside alignment padding is derived AS padding and marked:
// only the padding total, stated by the caller, tells it apart.

struct ByteCoverageReport {
    std::size_t unvisited;   // bytes never marked (holes)
    std::size_t doubled;     // bytes marked more than once (double visits)
    std::size_t escaped;     // visited addresses outside the root span
    std::size_t firstIssue;  // offset of the first unvisited/doubled byte
    std::size_t padding;     // bytes the field list derives as padding
};

namespace impl {

// Marks each visited field's ROOT-relative byte range. No descent: a
// member's inline bytes cover any nested content; relative-pointer pools
// live outside sizeof and are covered per element type by their own run.
class ByteCoverageVisitor {
public:
    ByteCoverageVisitor(const char* rootBase, unsigned char* marks_, std::size_t rootSize_, std::size_t* escaped_) :
        base{rootBase},
        marks{marks_},
        rootSize{rootSize_},
        escaped{escaped_} {
    }

    template<class T, class TOwner>
    void operator()(const char* /*name*/, T& field, TOwner& /*owner*/) {
        const char* p = reinterpret_cast<const char*>(&field);
        if (p < base || p + sizeof(T) > base + rootSize) {
            ++(*escaped);
            return;
        }
        const std::size_t offset = static_cast<std::size_t>(p - base);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            ++marks[offset + i];
        }
    }

    void operator()(PaddingRange padding) {
        for (std::size_t i = 0; i < padding.size; ++i) {
            ++marks[padding.offset + i];
        }
        paddingBytes += padding.size;
    }

    std::size_t paddingBytes{0u};

private:
    const char* base;
    unsigned char* marks;
    std::size_t rootSize;
    std::size_t* escaped;
};

}  // namespace impl

// unvisited == doubled == escaped == 0 exactly when visited + padding ==
// sizeof(TOwner) with no byte covered twice; firstIssue then stays
// sizeof(TOwner).
template<class TOwner>
inline ByteCoverageReport checkByteCoverage() {
    alignas(TOwner) char staging[sizeof(TOwner)];
    TOwner* owner = new (static_cast<void*>(staging)) TOwner();
    unsigned char marks[sizeof(TOwner)] = {};
    ByteCoverageReport report{0, 0, 0, sizeof(TOwner), 0};
    impl::ByteCoverageVisitor visitor{staging, marks, sizeof(TOwner), &report.escaped};
    reflect::applyFields(*owner, visitor);
    owner->~TOwner();
    reflect::PaddingOf<TOwner>::each(visitor);
    report.padding = visitor.paddingBytes;
    for (std::size_t i = 0; i < sizeof(TOwner); ++i) {
        if (marks[i] == 1u) {
            continue;
        }
        if (marks[i] == 0u) {
            ++report.unvisited;
        } else {
            ++report.doubled;
        }
        if (report.firstIssue == sizeof(TOwner)) {
            report.firstIssue = i;
        }
    }
    return report;
}

// `paddingBytes`: the bytes the caller's type leaves between its fields.
template<class TOwner>
inline bool conformsToByteCoverage(std::size_t paddingBytes) {
    const auto report = checkByteCoverage<TOwner>();
    return report.unvisited == 0u && report.doubled == 0u && report.escaped == 0u && report.padding == paddingBytes;
}

}  // namespace n2io
