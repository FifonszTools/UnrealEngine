// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/ClosureCells.h"
#include "riglogic5/compiledunits/UnitGraph.h"

#include <n2io/TypeList.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace impl {

// TGraph's cells as TCells derives them: the types rising; the closure of each by rank, its sources in words
// [r * kWords, (r + 1) * kWords) and their number; its keyed tables (a type whose units assign an object type's ids);
// its Derived types. The cell past the last rank holds no type and an empty closure.
template<class TGraph, template<class, class, class, class> class TCells>
using ClosureCellsOf = TCells<TGraph,
                              typename n2io::impl::MakeIndexSequence<TGraph::kNumTypes>::type,
                              typename n2io::impl::MakeIndexSequence<TGraph::kNumTypes * TGraph::kWords>::type,
                              WordIndices<TGraph::kWords>>;

template<class TGraph, class TCells, class TWords>
struct GraphClosures;

// TGraph's cells and edges: constants of the program, so the closures of a schema are read, never walked.
template<class TGraph, class TCells, std::size_t... TWords>
struct GraphClosures<TGraph, TCells, n2io::impl::IndexSequence<TWords...>> : TCells {
    using Bits = typename TGraph::Bits;
    using Closure = typename TGraph::Closure;
    using Table = EdgeTable<TGraph, typename TGraph::Edges>;
    using Types = typename TGraph::Types;

    static constexpr std::size_t kNumUnits = TGraph::kNumUnits;
    static constexpr std::size_t kNumTypes = TGraph::kNumTypes;
    static constexpr std::size_t kNumEdges = Table::kNumEdges;
    static constexpr std::size_t kWords = TGraph::kWords;

    // The rank of `type`; kNumTypes where the schema declares no unit of it.
    static std::size_t rankOf(UnitType type) {
        const UnitType* const end = TCells::kRising + kNumTypes;
        const UnitType* const at = std::lower_bound(TCells::kRising, end, type);
        return ((at != end) && (*at == type)) ? static_cast<std::size_t>(at - TCells::kRising) : kNumTypes;
    }

    static Bits sourcesOf(std::size_t rank) {
        return Bits{{TCells::kSources[(rank * kWords) + TWords]...}};
    }

    // What `type` is made from; nothing where the schema declares no unit of it.
    static Closure closureOf(UnitType type) {
        const std::size_t rank = rankOf(type);
        return Closure{sourcesOf(rank), TCells::kNumSourceTypes[rank]};
    }

    static Bits keyedTables() {
        return Bits{{TCells::kKeyedTables[TWords]...}};
    }

    static Bits derived() {
        return Bits{{TCells::kDerived[TWords]...}};
    }

    static bool keyedTable(UnitType type) {
        const std::size_t rank = rankOf(type);
        return (rank != kNumTypes) && keyedTables().holds(rank);
    }
};

template<class TGraph>
using ClosuresOf = GraphClosures<TGraph, ClosureCellsOf<TGraph, ClosureCells>, WordIndices<TGraph::kWords>>;

template<class TSchema>
using SchemaClosures = ClosuresOf<UnitGraph<typename TSchema::Units>>;

// The sources of `compiled`'s closure in TSchema: its own edges' targets first, in declared order, then the rest rising.
template<class TSchema>
typename SchemaClosures<TSchema>::Types compiledSourceTypesOf(UnitType compiled) {
    using Closures = SchemaClosures<TSchema>;
    typename Closures::Types types;
    const std::size_t rank = Closures::rankOf(compiled);
    const typename Closures::Bits sources = Closures::sourcesOf(rank);
    const auto listed = [&types](UnitType type) { return std::find(types.begin(), types.end(), type) != types.end(); };
    for (std::size_t e = 0u; e < Closures::kNumEdges; ++e) {
        // Read ahead of the condition: msvc-v143 (19.44) fails with C1001 on kFrom[e] as an operand of the && chain.
        const std::size_t from = Closures::Table::kFrom[e];
        const std::size_t to = Closures::Table::kTo[e];
        if ((from == rank) && sources.holds(to) && !listed(Closures::kRising[to])) {
            types.push_back(Closures::kRising[to]);
        }
    }
    for (std::size_t r = 0u; r < Closures::kNumTypes; ++r) {
        if (sources.holds(r) && !listed(Closures::kRising[r])) {
            types.push_back(Closures::kRising[r]);
        }
    }
    return types;
}

}  // namespace impl

}  // namespace rl5
