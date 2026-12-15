// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/UnitGraph.h"

#include <n2io/Columns.h>
#include <n2io/Schema.h>
#include <n2io/TypeList.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace impl {

struct HeldRank {
    template<std::size_t TWords>
    static constexpr bool at(std::size_t rank, const TypeBits<TWords>& bits) {
        return bits.holds(rank);
    }
};

// The type of rank `rank` among the positions of [lo, hi); none where none holds it.
template<std::size_t N>
constexpr UnitType
typeOfRank(const n2io::impl::UnitCoords<N>& units, const UnitRanks<N>& ranks, std::size_t rank, std::size_t lo, std::size_t hi) {
    return (hi - lo < 2u) ? (((lo < hi) && (ranks.at[lo] == rank)) ? units.types[lo] : UnitType{})
                          : ((typeOfRank(units, ranks, rank, lo, n2io::impl::midpoint(lo, hi)) != UnitType{})
                                 ? typeOfRank(units, ranks, rank, lo, n2io::impl::midpoint(lo, hi))
                                 : typeOfRank(units, ranks, rank, n2io::impl::midpoint(lo, hi), hi));
}

// Whether edge `e` is followed from `compiled` once `reached` is reached: out of either, onto neither `compiled` nor a
// Derived type.
template<std::size_t TNumEdges, std::size_t TWords>
constexpr bool followed(const RankedEdges<TNumEdges, TWords>& edges,
                        std::size_t compiled,
                        const TypeBits<TWords>& reached,
                        std::size_t e) {
    return ((edges.from[e] == compiled) || reached.holds(edges.from[e])) && (edges.to[e] != compiled) &&
           !edges.derived.holds(edges.to[e]);
}

template<std::size_t TNumEdges, std::size_t TWords>
constexpr TypeBits<TWords> targetsOf(const RankedEdges<TNumEdges, TWords>& edges,
                                     std::size_t compiled,
                                     const TypeBits<TWords>& reached,
                                     std::size_t lo,
                                     std::size_t hi) {
    return (hi - lo < 2u) ? bitOf<TWords>(((lo < hi) && followed(edges, compiled, reached, lo)) ? edges.to[lo] : 64u * TWords,
                                          WordIndices<TWords>{})
                          : joined(targetsOf(edges, compiled, reached, lo, n2io::impl::midpoint(lo, hi)),
                                   targetsOf(edges, compiled, reached, n2io::impl::midpoint(lo, hi), hi),
                                   WordIndices<TWords>{});
}

// The types the followed edges of `compiled` reach, `reached` reached and `next` one step on: whole where a step
// reaches no type more.
template<std::size_t TNumEdges, std::size_t TWords>
constexpr TypeBits<TWords> closureFrom(const RankedEdges<TNumEdges, TWords>& edges,
                                       std::size_t compiled,
                                       const TypeBits<TWords>& reached,
                                       const TypeBits<TWords>& next) {
    return sameBits(reached, next, 0u)
               ? reached
               : closureFrom(edges,
                             compiled,
                             next,
                             joined(next, targetsOf(edges, compiled, next, 0u, TNumEdges), WordIndices<TWords>{}));
}

// What the type of rank TRank is made from. Every fact a table holds of it is a constant evaluation of its own, as a
// compiler bounds the steps of one, held in a scalar: Visual Studio 2015 constant-evaluates no static member of a
// class type.
template<class TGraph, std::size_t TRank>
struct ClosureAt {
    using Table = EdgeTable<TGraph, typename TGraph::Edges>;

    static constexpr typename TGraph::Bits sources() {
        return closureFrom(Table::edges(),
                           TRank,
                           bitOf<TGraph::kWords>(64u * TGraph::kWords, WordIndices<TGraph::kWords>{}),
                           targetsOf(Table::edges(),
                                     TRank,
                                     bitOf<TGraph::kWords>(64u * TGraph::kWords, WordIndices<TGraph::kWords>{}),
                                     0u,
                                     Table::kNumEdges));
    }
};

template<class TGraph, std::size_t TRank, std::size_t TWord>
struct ClosureWord {
    static constexpr std::uint64_t value = ClosureAt<TGraph, TRank>::sources().words[TWord];
};

template<class TGraph, std::size_t TRank, class TWords>
struct ClosureLength;

template<class TGraph, std::size_t TRank, std::size_t... TWords>
struct ClosureLength<TGraph, TRank, n2io::impl::IndexSequence<TWords...>> {
    static constexpr std::uint32_t value = static_cast<std::uint32_t>(
        countPositions<HeldRank>(0u, TGraph::kNumTypes, typename TGraph::Bits{{ClosureWord<TGraph, TRank, TWords>::value...}}));
};

template<class TGraph, class TRanks, class TCells, class TWords>
struct RecursiveClosureCells;

// TGraph's cells by recursion, one constant evaluation a cell: the form a constant evaluator without loops takes.
template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
struct RecursiveClosureCells<TGraph,
                             n2io::impl::IndexSequence<TRanks...>,
                             n2io::impl::IndexSequence<TCells...>,
                             n2io::impl::IndexSequence<TWords...>> {
    static constexpr UnitType kRising[TGraph::kNumTypes + 1u] = {
        typeOfRank(TGraph::coords(), TGraph::ranks(), TRanks, 0u, TGraph::kNumUnits)...,
        UnitType{}};
    static constexpr std::uint64_t kSources[(TGraph::kNumTypes + 1u) * TGraph::kWords] = {
        ClosureWord<TGraph, TCells / TGraph::kWords, TCells % TGraph::kWords>::value...};
    static constexpr std::uint32_t kNumSourceTypes[TGraph::kNumTypes + 1u] = {
        ClosureLength<TGraph, TRanks, WordIndices<TGraph::kWords>>::value...,
        0u};
    static constexpr std::uint64_t kKeyedTables[TGraph::kWords] = {
        TGraph::template bitsOf<n2io::IsKeyedTable>().words[TWords]...};
    static constexpr std::uint64_t kDerived[TGraph::kWords] = {
        TGraph::template bitsOf<n2io::impl::HasDerivedUnit>().words[TWords]...};
};

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr UnitType RecursiveClosureCells<TGraph,
                                         n2io::impl::IndexSequence<TRanks...>,
                                         n2io::impl::IndexSequence<TCells...>,
                                         n2io::impl::IndexSequence<TWords...>>::kRising[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t RecursiveClosureCells<TGraph,
                                              n2io::impl::IndexSequence<TRanks...>,
                                              n2io::impl::IndexSequence<TCells...>,
                                              n2io::impl::IndexSequence<TWords...>>::kSources[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint32_t RecursiveClosureCells<TGraph,
                                              n2io::impl::IndexSequence<TRanks...>,
                                              n2io::impl::IndexSequence<TCells...>,
                                              n2io::impl::IndexSequence<TWords...>>::kNumSourceTypes[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t RecursiveClosureCells<TGraph,
                                              n2io::impl::IndexSequence<TRanks...>,
                                              n2io::impl::IndexSequence<TCells...>,
                                              n2io::impl::IndexSequence<TWords...>>::kKeyedTables[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t RecursiveClosureCells<TGraph,
                                              n2io::impl::IndexSequence<TRanks...>,
                                              n2io::impl::IndexSequence<TCells...>,
                                              n2io::impl::IndexSequence<TWords...>>::kDerived[];

// A constant evaluator without loops (C++11 constexpr: any compiler at C++11, and Visual Studio 2015, which defines no
// __cpp_constexpr at any standard) derives the same cells by recursion; every other toolset at C++14 defines it at 201304
// or above. Visual Studio 2017 defines it there and still refuses closureTableOf as not a constant (C2131), so it takes
// the recursion too. The Microsoft evaluator holds each call of the recursion apart: 2.6 GB for the compiled units'
// graph, where the loops hold 0.1 GB.
#if defined(__cpp_constexpr) && (__cpp_constexpr >= 201304L) && !(defined(_MSC_VER) && !defined(__clang__) && (_MSC_VER < 1920))
    #define RL5_CLOSURE_CELLS_BY_LOOPS
#endif

#ifdef RL5_CLOSURE_CELLS_BY_LOOPS

template<class TGraph>
struct ClosureTable {
    UnitType rising[TGraph::kNumTypes + 1u];
    std::uint64_t sources[(TGraph::kNumTypes + 1u) * TGraph::kWords];
    std::uint32_t numSourceTypes[TGraph::kNumTypes + 1u];
    std::uint64_t keyedTables[TGraph::kWords];
    std::uint64_t derived[TGraph::kWords];
};

// TGraph's cells in one constant evaluation: the types rising by insertion, then each rank's closure, the fixed point
// closureFrom reaches over the same edges and the same `followed`.
template<class TGraph>
constexpr ClosureTable<TGraph> closureTableOf() {
    using Table = EdgeTable<TGraph, typename TGraph::Edges>;
    ClosureTable<TGraph> table{};
    const n2io::impl::UnitCoords<TGraph::kNumUnits> coords = TGraph::coords();
    std::size_t numRising = 0u;
    for (std::size_t p = 0u; p < TGraph::kNumUnits; ++p) {
        std::size_t at = 0u;
        while ((at < numRising) && (table.rising[at] < coords.types[p])) {
            ++at;
        }
        if ((at < numRising) && (table.rising[at] == coords.types[p])) {
            continue;
        }
        for (std::size_t r = numRising; r > at; --r) {
            table.rising[r] = table.rising[r - 1u];
        }
        table.rising[at] = coords.types[p];
        ++numRising;
    }
    const typename TGraph::Bits keyedTables = TGraph::template bitsOf<n2io::IsKeyedTable>();
    const typename TGraph::Bits derived = TGraph::template bitsOf<n2io::impl::HasDerivedUnit>();
    for (std::size_t w = 0u; w < TGraph::kWords; ++w) {
        table.keyedTables[w] = keyedTables.words[w];
        table.derived[w] = derived.words[w];
    }
    const RankedEdges<Table::kNumEdges, TGraph::kWords> edges = Table::edges();
    for (std::size_t rank = 0u; rank < TGraph::kNumTypes; ++rank) {
        typename TGraph::Bits reached{};
        typename TGraph::Bits next{};
        do {
            reached = next;
            for (std::size_t e = 0u; e < Table::kNumEdges; ++e) {
                if (followed(edges, rank, reached, e)) {
                    next.words[edges.to[e] / 64u] |= std::uint64_t{1u} << (edges.to[e] % 64u);
                }
            }
        } while (!sameBits(reached, next, 0u));
        for (std::size_t w = 0u; w < TGraph::kWords; ++w) {
            table.sources[(rank * TGraph::kWords) + w] = reached.words[w];
        }
        for (std::size_t r = 0u; r < TGraph::kNumTypes; ++r) {
            table.numSourceTypes[rank] += reached.holds(r) ? 1u : 0u;
        }
    }
    return table;
}

template<class TGraph, class TRanks, class TCells, class TWords>
struct LoopClosureCells;

// TGraph's cells read from closureTableOf's one evaluation.
template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
struct LoopClosureCells<TGraph,
                        n2io::impl::IndexSequence<TRanks...>,
                        n2io::impl::IndexSequence<TCells...>,
                        n2io::impl::IndexSequence<TWords...>> {
    static constexpr ClosureTable<TGraph> kTable = closureTableOf<TGraph>();
    static constexpr UnitType kRising[TGraph::kNumTypes + 1u] = {kTable.rising[TRanks]..., UnitType{}};
    static constexpr std::uint64_t kSources[(TGraph::kNumTypes + 1u) * TGraph::kWords] = {kTable.sources[TCells]...};
    static constexpr std::uint32_t kNumSourceTypes[TGraph::kNumTypes + 1u] = {kTable.numSourceTypes[TRanks]..., 0u};
    static constexpr std::uint64_t kKeyedTables[TGraph::kWords] = {kTable.keyedTables[TWords]...};
    static constexpr std::uint64_t kDerived[TGraph::kWords] = {kTable.derived[TWords]...};
};

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr ClosureTable<TGraph> LoopClosureCells<TGraph,
                                                n2io::impl::IndexSequence<TRanks...>,
                                                n2io::impl::IndexSequence<TCells...>,
                                                n2io::impl::IndexSequence<TWords...>>::kTable;

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr UnitType LoopClosureCells<TGraph,
                                    n2io::impl::IndexSequence<TRanks...>,
                                    n2io::impl::IndexSequence<TCells...>,
                                    n2io::impl::IndexSequence<TWords...>>::kRising[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t LoopClosureCells<TGraph,
                                         n2io::impl::IndexSequence<TRanks...>,
                                         n2io::impl::IndexSequence<TCells...>,
                                         n2io::impl::IndexSequence<TWords...>>::kSources[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint32_t LoopClosureCells<TGraph,
                                         n2io::impl::IndexSequence<TRanks...>,
                                         n2io::impl::IndexSequence<TCells...>,
                                         n2io::impl::IndexSequence<TWords...>>::kNumSourceTypes[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t LoopClosureCells<TGraph,
                                         n2io::impl::IndexSequence<TRanks...>,
                                         n2io::impl::IndexSequence<TCells...>,
                                         n2io::impl::IndexSequence<TWords...>>::kKeyedTables[];

template<class TGraph, std::size_t... TRanks, std::size_t... TCells, std::size_t... TWords>
constexpr std::uint64_t LoopClosureCells<TGraph,
                                         n2io::impl::IndexSequence<TRanks...>,
                                         n2io::impl::IndexSequence<TCells...>,
                                         n2io::impl::IndexSequence<TWords...>>::kDerived[];

template<class TGraph, class TRanks, class TCells, class TWords>
using ClosureCells = LoopClosureCells<TGraph, TRanks, TCells, TWords>;

#else

template<class TGraph, class TRanks, class TCells, class TWords>
using ClosureCells = RecursiveClosureCells<TGraph, TRanks, TCells, TWords>;

#endif

}  // namespace impl

}  // namespace rl5
