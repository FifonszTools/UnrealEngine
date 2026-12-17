// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Common.h"

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

constexpr std::size_t kNoNode = ~std::size_t{0};

using PidToChainNode = pma::UnorderedMap<n2io::PersistentId, std::size_t>;

// The chains of single successors through a set of ids, an id's chain
// itself and its successors in turn; a chain returning on itself holds
// every id of its cycle. A node's chains are a forest whose roots are the
// chain ends and the cycles, each cycle one root: an id is on a chain iff
// its node's [enter, leave) span holds the chain's first node's enter.
struct ChainIndex {
    PidToChainNode nodeOf;
    pma::Vector<std::size_t> next;
    pma::Vector<std::size_t> enter;
    pma::Vector<std::size_t> leave;
};

inline ChainIndex makeChainIndex(const pma::PolyAllocator<char>& alloc) {
    return ChainIndex{impl::makeHashed<PidToChainNode>(alloc),
                      impl::makeVec<std::size_t>(alloc),
                      impl::makeVec<std::size_t>(alloc),
                      impl::makeVec<std::size_t>(alloc)};
}

// Adds the chain from `from` to `index`, `successorOf(id, &next)` false at
// its end; stops at the first id already indexed, so the chains of a set
// ask `successorOf` once an id. Index the chains (indexChains) after the
// last is added.
template<class TSuccessorOf>
void addChain(ChainIndex& index, n2io::PersistentId from, TSuccessorOf successorOf) {
    n2io::PersistentId current = from;
    std::size_t previous = kNoNode;
    for (;;) {
        const std::size_t node = index.next.size();
        const auto placed = index.nodeOf.emplace(current, node);
        if (previous != kNoNode) {
            index.next[previous] = placed.first->second;
        }
        if (!placed.second) {
            return;
        }
        index.next.push_back(kNoNode);
        previous = placed.first->second;
        if (!successorOf(current, &current)) {
            return;
        }
    }
}

// Each node's root in the forest: a cycle's first node met for each node
// on it, the node itself for every other.
inline void markCycles(const ChainIndex& index, pma::Vector<std::size_t>& rootOf, pma::Vector<std::size_t>& walkOf) {
    const std::size_t numNodes = index.next.size();
    rootOf.assign(numNodes, kNoNode);
    walkOf.assign(numNodes, kNoNode);
    for (std::size_t start = 0; start < numNodes; ++start) {
        std::size_t node = start;
        while (node != kNoNode && walkOf[node] == kNoNode) {
            walkOf[node] = start;
            node = index.next[node];
        }
        if (node == kNoNode || walkOf[node] != start) {
            continue;
        }
        std::size_t member = node;
        do {
            rootOf[member] = node;
            member = index.next[member];
        } while (member != node);
    }
    for (std::size_t node = 0; node < numNodes; ++node) {
        rootOf[node] = rootOf[node] == kNoNode ? node : rootOf[node];
    }
}

// The forest of the chains: `parentOf` each node's parent, kNoNode for a
// root; a cycle's nodes are its first node, every other of them its
// first node's alias.
struct ChainForest {
    pma::Vector<std::size_t> parentOf;
    pma::Vector<std::size_t> firstChild;
    pma::Vector<std::size_t> children;
    pma::Vector<std::size_t> cursor;
    pma::Vector<std::size_t> stack;
    std::size_t clock;
};

inline bool onCycle(const ChainIndex& index, const pma::Vector<std::size_t>& rootOf, std::size_t node) {
    return rootOf[node] != node || (index.next[node] != kNoNode && rootOf[index.next[node]] == node);
}

inline void linkForest(const ChainIndex& index, const pma::Vector<std::size_t>& rootOf, ChainForest& forest) {
    const std::size_t numNodes = index.next.size();
    forest.parentOf.assign(numNodes, kNoNode);
    forest.firstChild.assign(numNodes + 1u, 0u);
    for (std::size_t node = 0; node < numNodes; ++node) {
        if (index.next[node] != kNoNode && !onCycle(index, rootOf, node)) {
            forest.parentOf[node] = rootOf[index.next[node]];
            ++forest.firstChild[forest.parentOf[node] + 1u];
        }
    }
    for (std::size_t node = 0; node < numNodes; ++node) {
        forest.firstChild[node + 1u] += forest.firstChild[node];
    }
    forest.children.assign(numNodes, kNoNode);
    forest.cursor.assign(forest.firstChild.begin(), forest.firstChild.end() - 1);
    for (std::size_t node = 0; node < numNodes; ++node) {
        if (forest.parentOf[node] != kNoNode) {
            forest.children[forest.cursor[forest.parentOf[node]]++] = node;
        }
    }
    forest.cursor.assign(forest.firstChild.begin(), forest.firstChild.end() - 1);
}

inline void numberTree(ChainIndex& index, ChainForest& forest, std::size_t root) {
    forest.stack.clear();
    forest.stack.push_back(root);
    index.enter[root] = forest.clock++;
    while (!forest.stack.empty()) {
        const std::size_t top = forest.stack.back();
        if (forest.cursor[top] == forest.firstChild[top + 1u]) {
            index.leave[top] = forest.clock;
            forest.stack.pop_back();
            continue;
        }
        const std::size_t child = forest.children[forest.cursor[top]++];
        index.enter[child] = forest.clock++;
        forest.stack.push_back(child);
    }
}

inline void indexChains(ChainIndex& index, const pma::PolyAllocator<char>& alloc) {
    const std::size_t numNodes = index.next.size();
    auto rootOf = impl::makeVec<std::size_t>(alloc);
    auto walkOf = impl::makeVec<std::size_t>(alloc);
    markCycles(index, rootOf, walkOf);
    ChainForest forest{std::move(walkOf),
                       impl::makeVec<std::size_t>(alloc),
                       impl::makeVec<std::size_t>(alloc),
                       impl::makeVec<std::size_t>(alloc),
                       impl::makeVec<std::size_t>(alloc),
                       0u};
    linkForest(index, rootOf, forest);
    index.enter.assign(numNodes, 0u);
    index.leave.assign(numNodes, 0u);
    for (std::size_t node = 0; node < numNodes; ++node) {
        if (rootOf[node] == node && forest.parentOf[node] == kNoNode) {
            numberTree(index, forest, node);
        }
    }
    for (std::size_t node = 0; node < numNodes; ++node) {
        index.enter[node] = index.enter[rootOf[node]];
        index.leave[node] = index.leave[rootOf[node]];
    }
}

inline void clearChains(ChainIndex& index) {
    index.nodeOf.clear();
    index.next.clear();
    index.enter.clear();
    index.leave.clear();
}

// Whether the chain from `from` holds `id`; false where either is no node.
inline bool chainHolds(const ChainIndex& index, n2io::PersistentId from, n2io::PersistentId id) {
    const auto start = index.nodeOf.find(from);
    const auto target = index.nodeOf.find(id);
    if (start == index.nodeOf.end() || target == index.nodeOf.end()) {
        return false;
    }
    const std::size_t at = index.enter[start->second];
    return index.enter[target->second] <= at && at < index.leave[target->second];
}

}  // namespace validation

}  // namespace dna3algo
