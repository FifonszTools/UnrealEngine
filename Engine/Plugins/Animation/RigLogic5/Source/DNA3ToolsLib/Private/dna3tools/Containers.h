// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Allocator-aware container vocabulary for the dna3tools internals: every
// container routes through the caller's MemoryResource (nullptr = pma
// default), never the global heap. pma::PolyAllocator is a
// scoped_allocator_adaptor, so nesting pma containers propagates the
// resource into elements by itself; the aliases here are the custom-hasher
// keyed containers pma::UnorderedMap / UnorderedSet cannot express
// (allocator-aware string keys, until pma ships that std::hash
// specialization) and the index maps every converter shares: a hash table
// is instantiated once per distinct (key, value) pair, so a lookup stores
// a std::uint32_t position into a vector of the value type rather than
// the value itself (a consumer narrower than the position narrows at the
// read), and an integer key widens losslessly to std::uint64_t. Element
// STRUCTS
// holding allocator-aware members still need the uses-allocator protocol
// (allocator_type + allocator-extended ctors) or their members silently
// fall back to the default resource.

#include <n2io/Hash.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

using String = pma::String<char>;

// Hash for allocator-aware string keys (std::hash covers std::string
// only), riding the house hash (n2io/Hash.h) - in-memory keys only.
struct StringHash {
    std::size_t operator()(const String& s) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return static_cast<std::size_t>(n2io::fnv1a64qword(s.data(), s.size()));
        N2IO_IGNORE_USELESS_CAST_POP
    }
};

// The bits a float is stored as: the key a stored value compares and
// hashes by.
inline std::uint32_t bitsOf(float value) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// An interval endpoint as the evaluator compares it: by value, so the two
// zeros are one; a NaN, which holds no input, by its bits - the key
// dna3algo's activation census uses.
inline std::uint32_t endpointBitsOf(float value) {
    return bitsOf(value == 0.0f ? 0.0f : value);
}

// The house hash over a key spelled as 64-bit words: fnv1a64qword finished
// by murmur3's fmix64, so a word's high bits (a PersistentId's ordinal)
// reach the low bits a power-of-two bucket count reads.
inline std::size_t hashWords(const std::uint64_t* words, std::size_t numWords) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    auto h = n2io::fnv1a64qword(reinterpret_cast<const std::uint8_t*>(words), numWords * sizeof(std::uint64_t));
    h ^= h >> 33u;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33u;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33u;
    return static_cast<std::size_t>(h);
    N2IO_IGNORE_USELESS_CAST_POP
}

template<typename K, typename V, typename THash>
using Map = std::unordered_map<K, V, THash, std::equal_to<K>, pma::PolyAllocator<std::pair<const K, V>>>;

template<typename K, typename THash>
using Set = std::unordered_set<K, THash, std::equal_to<K>, pma::PolyAllocator<K>>;

using PidIndexMap = pma::UnorderedMap<n2io::PersistentId, std::uint32_t>;
using KeyIndexMap = pma::UnorderedMap<std::uint64_t, std::uint32_t>;
using StringIndexMap = Map<String, std::uint32_t, StringHash>;

template<typename TContainer>
TContainer makeHashed(const pma::PolyAllocator<char>& alloc) {
    return TContainer{0u,
                      typename TContainer::hasher{},
                      typename TContainer::key_equal{},
                      typename TContainer::allocator_type{alloc}};
}

template<typename T>
pma::Vector<T> makeVec(const pma::PolyAllocator<char>& alloc) {
    return pma::Vector<T>{typename pma::Vector<T>::allocator_type{alloc}};
}

inline String makeString(const pma::PolyAllocator<char>& alloc) {
    return String{alloc};
}

inline String makeString(const char* data, std::size_t size, const pma::PolyAllocator<char>& alloc) {
    return String{data, size, alloc};
}

}  // namespace impl
}  // namespace dna3tools
