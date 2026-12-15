// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/types/FixedList.h"

#include <n2io/Columns.h>
#include <n2io/Schema.h>
#include <n2io/TypeList.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace impl {

// A set of the distinct unit types of a schema: bit r for the type of rank r, its place among them rising.
template<std::size_t TWords>
struct TypeBits {
    std::uint64_t words[TWords];

    constexpr bool holds(std::size_t rank) const {
        return ((words[rank / 64u] >> (rank % 64u)) & 1u) != 0u;
    }
};

template<std::size_t TWords>
using WordIndices = typename n2io::impl::MakeIndexSequence<TWords>::type;

// The bit of `rank`; none where `rank` lies past the words.
template<std::size_t TWords, std::size_t... Is>
constexpr TypeBits<TWords> bitOf(std::size_t rank, n2io::impl::IndexSequence<Is...> /*unused*/) {
    return TypeBits<TWords>{{(((rank / 64u) == Is) ? (std::uint64_t{1u} << (rank % 64u)) : std::uint64_t{0u})...}};
}

template<std::size_t TWords, std::size_t... Is>
constexpr TypeBits<TWords> joined(const TypeBits<TWords>& a,
                                  const TypeBits<TWords>& b,
                                  n2io::impl::IndexSequence<Is...> /*unused*/) {
    return TypeBits<TWords>{{(a.words[Is] | b.words[Is])...}};
}

template<std::size_t TWords>
constexpr bool sameBits(const TypeBits<TWords>& a, const TypeBits<TWords>& b, std::size_t word) {
    return (word == TWords) || ((a.words[word] == b.words[word]) && sameBits(a, b, word + 1u));
}

// The positions p of [lo, hi) at which TPredicate::at(p, context...) holds, counted by halves as n2io's scans recurse.
template<class TPredicate, class... TContext>
constexpr std::size_t countPositions(std::size_t lo, std::size_t hi, const TContext&... context) {
    return (hi - lo < 2u) ? (((lo < hi) && TPredicate::at(lo, context...)) ? 1u : 0u)
                          : (countPositions<TPredicate>(lo, n2io::impl::midpoint(lo, hi), context...) +
                             countPositions<TPredicate>(n2io::impl::midpoint(lo, hi), hi, context...));
}

struct SameUnitType {
    template<std::size_t N>
    static constexpr bool at(std::size_t p, const n2io::impl::UnitCoords<N>& units, UnitType type) {
        return units.types[p] == type;
    }
};

struct FirstOfUnitType {
    template<std::size_t N>
    static constexpr bool at(std::size_t p, const n2io::impl::UnitCoords<N>& units) {
        return !n2io::impl::anyPosition<SameUnitType>(0u, p, units, units.types[p]);
    }
};

// Counted over a pack, the rank of `type`.
struct FirstOfUnitTypeBelow {
    template<std::size_t N>
    static constexpr bool at(std::size_t p, const n2io::impl::UnitCoords<N>& units, UnitType type) {
        return (units.types[p] < type) && FirstOfUnitType::at(p, units);
    }
};
template<class TUnits, UnitType TType>
struct UnitTypeRank;

template<class... TUnits, UnitType TType>
struct UnitTypeRank<n2io::TypeList<TUnits...>, TType> {
    // TType as a variable: Visual Studio 2015 binds no template parameter to a reference.
    static constexpr UnitType kType = TType;
    static_assert(n2io::impl::anyPosition<SameUnitType>(0u, sizeof...(TUnits), n2io::impl::unitCoordsOf<TUnits...>(), kType),
                  "every DependsOn edge of a schema is onto a type it declares");
    static constexpr std::size_t value =
        countPositions<FirstOfUnitTypeBelow>(0u, sizeof...(TUnits), n2io::impl::unitCoordsOf<TUnits...>(), kType);
};

template<class... TUnits, UnitType TType>
constexpr UnitType UnitTypeRank<n2io::TypeList<TUnits...>, TType>::kType;

template<class TUnit, class TDependency>
struct DeclaredEdge {
    static const UnitType kFrom = TUnit::type();
    static const UnitType kTo = TDependency::Unit::type();
};

template<class TUnit, class TDependencies>
struct EdgesOfUnit;

template<class TUnit, class... TDependencies>
struct EdgesOfUnit<TUnit, n2io::DependencyList<TDependencies...>> {
    using type = n2io::TypeList<DeclaredEdge<TUnit, TDependencies>...>;
};

// The edges of every TUnits behind TEdges, in declaration order.
template<class TEdges, class... TUnits>
struct EdgesOfUnits {
    using type = TEdges;
};

template<class TEdges, class TUnit, class... TUnits>
struct EdgesOfUnits<TEdges, TUnit, TUnits...>
    : EdgesOfUnits<typename n2io::impl::Concat<TEdges, typename EdgesOfUnit<TUnit, typename TUnit::DependsOn>::type>::type,
                   TUnits...> {};

// A schema's DependsOn edges in declaration order, by the ranks of their ends; and its Derived types. One trailing pad
// cell keeps a schema of no edge's arrays non-empty.
template<std::size_t TNumEdges, std::size_t TWords>
struct RankedEdges {
    std::size_t from[TNumEdges + 1u];
    std::size_t to[TNumEdges + 1u];
    TypeBits<TWords> derived;
};

template<std::size_t TNumUnits>
struct UnitRanks {
    std::size_t at[TNumUnits + 1u];
};

// The bits of the ranks of the positions of [lo, hi) whose verdict holds.
template<std::size_t TWords, std::size_t N>
constexpr TypeBits<TWords> bitsWhere(const n2io::impl::Verdicts<N>& verdicts,
                                     const UnitRanks<N>& ranks,
                                     std::size_t lo,
                                     std::size_t hi) {
    return (hi - lo < 2u) ? bitOf<TWords>(((lo < hi) && verdicts.at(lo)) ? ranks.at[lo] : 64u * TWords, WordIndices<TWords>{})
                          : joined(bitsWhere<TWords>(verdicts, ranks, lo, n2io::impl::midpoint(lo, hi)),
                                   bitsWhere<TWords>(verdicts, ranks, n2io::impl::midpoint(lo, hi), hi),
                                   WordIndices<TWords>{});
}

// What a type of a schema is made from: `sources` every type its DependsOn edges reach through the schema, itself and
// every Derived type apart. An edit of any unit of them stales a compiled unit of the type.
template<std::size_t TWords>
struct SourceClosure {
    TypeBits<TWords> sources;
    std::uint32_t numSourceTypes;
};

// TUnits' distinct unit types and DependsOn edges, counted at compile time.
template<class TUnits>
struct UnitGraph;

template<class... TUnits>
struct UnitGraph<n2io::TypeList<TUnits...>> {
    using Units = n2io::TypeList<TUnits...>;
    using Edges = typename EdgesOfUnits<n2io::TypeList<>, TUnits...>::type;

    static constexpr std::size_t kNumUnits = sizeof...(TUnits);
    static constexpr std::size_t kNumTypes =
        countPositions<FirstOfUnitType>(0u, sizeof...(TUnits), n2io::impl::unitCoordsOf<TUnits...>());
    static constexpr std::size_t kWords = (kNumTypes == 0u) ? 1u : ((kNumTypes + 63u) / 64u);

    using Bits = TypeBits<kWords>;
    using Closure = SourceClosure<kWords>;
    // A closure, whose types are distinct: one place a type.
    using Types = FixedList<UnitType, kNumTypes>;

    static constexpr n2io::impl::UnitCoords<kNumUnits> coords() {
        return n2io::impl::unitCoordsOf<TUnits...>();
    }

    static constexpr UnitRanks<kNumUnits> ranks() {
        return UnitRanks<kNumUnits>{{UnitTypeRank<Units, TUnits::type()>::value..., 0u}};
    }

    template<template<class> class TTrait>
    static constexpr Bits bitsOf() {
        return bitsWhere<kWords>(n2io::impl::TraitKeep<TTrait, Units>::verdicts(), ranks(), 0u, kNumUnits);
    }
};

template<class TGraph, class TEdges>
struct EdgeTable;

// The constexpr return `edges()` feeds the closures' evaluation; the arrays are its ranks at run time.
template<class TGraph, class... TEdges>
struct EdgeTable<TGraph, n2io::TypeList<TEdges...>> {
    static constexpr std::size_t kNumEdges = sizeof...(TEdges);

    static constexpr std::size_t kFrom[kNumEdges + 1u] = {UnitTypeRank<typename TGraph::Units, TEdges::kFrom>::value..., 0u};
    static constexpr std::size_t kTo[kNumEdges + 1u] = {UnitTypeRank<typename TGraph::Units, TEdges::kTo>::value..., 0u};

    static constexpr RankedEdges<kNumEdges, TGraph::kWords> edges() {
        return RankedEdges<kNumEdges, TGraph::kWords>{{UnitTypeRank<typename TGraph::Units, TEdges::kFrom>::value..., 0u},
                                                      {UnitTypeRank<typename TGraph::Units, TEdges::kTo>::value..., 0u},
                                                      TGraph::template bitsOf<n2io::impl::HasDerivedUnit>()};
    }
};

template<class TGraph, class... TEdges>
constexpr std::size_t EdgeTable<TGraph, n2io::TypeList<TEdges...>>::kFrom[];

template<class TGraph, class... TEdges>
constexpr std::size_t EdgeTable<TGraph, n2io::TypeList<TEdges...>>::kTo[];

}  // namespace impl

}  // namespace rl5
