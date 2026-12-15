// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Macros.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/TypeList.h"
#include "n2io/UnitRanges.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <type_traits>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace impl {

template<class TRelation>
class HasDependentRanges {
private:
    template<class U>
    static auto detect(int)
        -> decltype(U::forEachDependentRange(UnitId{}, UnitId{}, std::declval<UnitIdRangeVisit&>()), std::true_type());

    template<class>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<TRelation>(0))::value;
};

// Whether an edge under TRelation gives its target an id the selection
// does not hold.
template<class TRelation>
constexpr bool reachesPastTheIdsSelected(const TRelation* /*relation*/, Selection /*selection*/) {
    return true;
}

constexpr bool reachesPastTheIdsSelected(const Plural* /*relation*/, Selection selection) {
    return selection == Selection::Units;
}

// The pack position of each edge's target, in the edges' order. One
// trailing pad cell keeps an empty list's array non-empty.
template<std::size_t N>
struct EdgeTargets {
    std::size_t positions[N + 1u];
};

// How many of the edges at [lo, hi) are onto the unit at `target`.
template<std::size_t N>
constexpr std::size_t edgesOnto(const EdgeTargets<N>& edges, std::size_t target, std::size_t lo, std::size_t hi) {
    return hi - lo < 2u ? ((lo < hi && edges.positions[lo] == target) ? 1u : 0u)
                        : edgesOnto(edges, target, lo, midpoint(lo, hi)) + edgesOnto(edges, target, midpoint(lo, hi), hi);
}

// The edge at [lo, hi) onto the unit at `target` that `ordinal` such edges
// precede there; [lo, hi) holds more than `ordinal` of them.
template<std::size_t N>
constexpr std::size_t edgeOnto(const EdgeTargets<N>& edges,
                               std::size_t target,
                               std::size_t ordinal,
                               std::size_t lo,
                               std::size_t hi) {
    return hi - lo < 2u
               ? lo
               : (ordinal < edgesOnto(edges, target, lo, midpoint(lo, hi))
                      ? edgeOnto(edges, target, ordinal, lo, midpoint(lo, hi))
                      : edgeOnto(edges, target, ordinal - edgesOnto(edges, target, lo, midpoint(lo, hi)), midpoint(lo, hi), hi));
}

}  // namespace impl

// Apply-time enumeration of dependents: `forEachDependentRange(type,
// version, first, last, selection, visit)` calls `visit(dependentType,
// dependentVersion, a, b)` once per range a..b of the ids at which a
// TDependent's DependsOn pulls in the queried unit at one of first..last
// under `selection`. No precomputed edge tables: the queried unit is found
// among the schema's by bisection and the edges onto it alone are walked,
// each Relation's ranges in place; an edge onto a unit the schema does not
// declare would be walked for no query and is refused. A Singleton's sole
// unit is at id 0, so of a Singleton dependent's range id 0 alone is
// visited. A self edge's ranges may repeat the ids queried and a cycle of
// edges returns to them: what was visited is the caller's to hold.
template<class TSchema>
struct DependencyWalker {
private:
    using Units = typename TSchema::Units;
    using Pack = impl::LoadClosurePack<Units>;

    // TDependent's DependsOn edge TDependency.
    template<class TDependent, class TDependency>
    struct Edge {
        using Dependent = TDependent;
        using Target = typename TDependency::Unit;
        using Relation = typename TDependency::Relation;

        static_assert(Pack::template PositionOf<Target>::value != Pack::kLength,
                      "the dependency walk needs every dependency target declared by its schema");
        static_assert(impl::HasDependentRanges<Relation>::value,
                      "the dependency walk reads a relation through its forEachDependentRange(first, last, visit)");
        static_assert(!std::is_same<Relation, Plural>::value ||
                          (impl::HasSingletonUnit<TDependent>::value && !Pack::template HasSingletonAt<Target>::value),
                      "Plural is the edge of a Singleton unit onto a Partitioned one");
    };

    template<class TDependent, class TDependencies>
    struct EdgesOf;

    template<class TDependent, class... TDependencies>
    struct EdgesOf<TDependent, DependencyList<TDependencies...>> {
        using type = TypeList<Edge<TDependent, TDependencies>...>;
    };

    // The edges of every TDependents behind TEdges.
    template<class TEdges, class... TDependents>
    struct EdgesOfUnits {
        using type = TEdges;
    };

    template<class TEdges, class TDependent, class... TDependents>
    struct EdgesOfUnits<TEdges, TDependent, TDependents...>
        : EdgesOfUnits<typename impl::Concat<TEdges, typename EdgesOf<TDependent, typename TDependent::DependsOn>::type>::type,
                       TDependents...> {};

    template<class TUnits>
    struct SchemaEdges;

    template<class... TUnits>
    struct SchemaEdges<TypeList<TUnits...>> : EdgesOfUnits<TypeList<>, TUnits...> {};

    using Edges = typename SchemaEdges<Units>::type;

    // The edges onto a unit are found among the schema's by value - a scan
    // of their targets' positions per queried unit - so an edge is
    // instantiated once, for the unit it is onto.
    template<class TEdges>
    struct TargetsOf;

    template<class... TEdges>
    struct TargetsOf<TypeList<TEdges...>> {
        static constexpr std::size_t kLength = sizeof...(TEdges);

        static constexpr impl::EdgeTargets<sizeof...(TEdges)> positions() {
            return impl::EdgeTargets<sizeof...(TEdges)>{{Pack::template PositionOf<typename TEdges::Target>::value..., 0u}};
        }
    };

    using Targets = TargetsOf<Edges>;

    template<class TTarget>
    struct EdgeLengthOnto {
        static constexpr std::size_t value =
            impl::edgesOnto(Targets::positions(), Pack::template PositionOf<TTarget>::value, 0u, Targets::kLength);
    };

    // The edge onto TTarget that `Ordinal` edges onto it precede.
    template<class TTarget, std::size_t Ordinal>
    struct EdgeOnto {
        static constexpr std::size_t position =
            impl::edgeOnto(Targets::positions(), Pack::template PositionOf<TTarget>::value, Ordinal, 0u, Targets::kLength);
        using type = typename impl::At<Edges, position>::type;
    };

    template<class TEdge, class F>
    static void emit(UnitId first, UnitId last, Selection selection, F& outer) {
        using Dependent = typename TEdge::Dependent;
        using Relation = typename TEdge::Relation;
        if (impl::reachesPastTheIdsSelected(static_cast<const Relation*>(nullptr), selection)) {
            struct Inner {
                UnitType dependentType;
                VersionType dependentVersion;
                bool singleton;
                F* outer;
                void operator()(UnitId dependentFirst, UnitId dependentLast) const {
                    if (!singleton) {
                        (*outer)(dependentType, dependentVersion, dependentFirst, dependentLast);
                    } else if (dependentFirst == 0u) {
                        (*outer)(dependentType, dependentVersion, dependentFirst, dependentFirst);
                    }
                }
            };
            Inner inner{Dependent::type(), Dependent::version(), impl::HasSingletonUnit<Dependent>::value, &outer};
            Relation::forEachDependentRange(first, last, inner);
        }
    }

    template<class TTarget, class TOrdinals>
    struct EdgesOnto;

    template<class TTarget, std::size_t... Ordinals>
    struct EdgesOnto<TTarget, impl::IndexSequence<Ordinals...>> {
        template<class F>
        static void run(UnitId first, UnitId last, Selection selection, F& visit) {
            using expander = int[];
            (void)expander{0, (emit<typename EdgeOnto<TTarget, Ordinals>::type>(first, last, selection, visit), 0)...};
            N2IO_UNUSED(first);
            N2IO_UNUSED(last);
            N2IO_UNUSED(selection);
            N2IO_UNUSED(visit);
        }
    };

    // forUnit callback: the queried unit, found.
    template<class F>
    struct DependentRangesEnumerator {
        UnitId first;
        UnitId last;
        Selection selection;
        F* visit;

        template<class TTarget>
        void operator()() {
            using Ordinals = typename impl::MakeIndexSequence<EdgeLengthOnto<TTarget>::value>::type;
            EdgesOnto<TTarget, Ordinals>::run(first, last, selection, *visit);
        }
    };

public:
    template<class F>
    static void forEachDependentRange(UnitType type,
                                      VersionType version,
                                      UnitId first,
                                      UnitId last,
                                      Selection selection,
                                      F& visit) {
        DependentRangesEnumerator<F> enumerator{first, last, selection, &visit};
        impl::UnitPackDispatch<Units>::template forUnit<LookupType::Binary>(type, version, enumerator);
    }
};

}  // namespace n2io
