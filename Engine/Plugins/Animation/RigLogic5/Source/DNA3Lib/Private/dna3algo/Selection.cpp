// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Selection.h"

#include "dna3algo/Common.h"
#include "dna3algo/SelectionAccess.h"

#include <n2io/Macros.h>

#include <cassert>
#include <utility>

namespace dna3algo {

IndexEnumerator::~IndexEnumerator() = default;

IdEnumerator::~IdEnumerator() = default;

namespace {

Result deliver(const pma::UnorderedSet<n2io::PersistentId>& ids, IdEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    for (auto it = ids.begin(); it != ids.end() && !delivery.stopped; ++it) {
        ++delivery.delivered;
        delivery.stopped = !enumerator->visit(*it);
    }
    return delivery.verdict();
}

}  // namespace

Selection::Selection(dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Selection::Selection(const Selection& other) :
    Selection{other.pImpl.get() != nullptr ? other.memoryResource() : nullptr} {
    if (other.pImpl.get() != nullptr) {
        pImpl->members = other.pImpl->members;
        pImpl->excludedIds = other.pImpl->excludedIds;
        pImpl->mask = other.pImpl->mask;
    }
}

Selection::Selection(Selection&& other) noexcept = default;

Selection& Selection::operator=(const Selection& other) {
    if (this != &other) {
        if (pImpl.get() == nullptr) {
            dna3::MemoryResource* memRes = other.pImpl.get() != nullptr ? other.memoryResource() : nullptr;
            pImpl = dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes);
        }
        if (other.pImpl.get() == nullptr) {
            clear();
            pImpl->mask = attributes::kWholeObject;
        } else {
            pImpl->members = other.pImpl->members;
            pImpl->excludedIds = other.pImpl->excludedIds;
            pImpl->mask = other.pImpl->mask;
        }
    }
    return *this;
}

Selection& Selection::operator=(Selection&& other) noexcept = default;

Selection::~Selection() = default;

void Selection::insert(n2io::PersistentId id) {
    pImpl->members.insert(id);
    pImpl->excludedIds.erase(id);
}

void Selection::erase(n2io::PersistentId id) {
    pImpl->members.erase(id);
}

bool Selection::contains(n2io::PersistentId id) const {
    return pImpl->members.count(id) != 0u;
}

n2io::SizeType Selection::size() const {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return static_cast<n2io::SizeType>(pImpl->members.size());
    N2IO_IGNORE_USELESS_CAST_POP
}

bool Selection::empty() const {
    return pImpl->members.empty();
}

void Selection::clear() {
    pImpl->members.clear();
    pImpl->excludedIds.clear();
    pImpl->mask = attributes::kWholeObject;
}

void Selection::exclude(n2io::PersistentId id) {
    pImpl->excludedIds.insert(id);
    pImpl->members.erase(id);
}

bool Selection::excluded(n2io::PersistentId id) const {
    return pImpl->excludedIds.count(id) != 0u;
}

Result Selection::ids(IdEnumerator* enumerator) const {
    return deliver(pImpl->members, enumerator);
}

n2io::SizeType Selection::excludedSize() const {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return static_cast<n2io::SizeType>(pImpl->excludedIds.size());
    N2IO_IGNORE_USELESS_CAST_POP
}

Result Selection::excluded(IdEnumerator* enumerator) const {
    return deliver(pImpl->excludedIds, enumerator);
}

void Selection::invertWithin(av::ConstArrayView<n2io::PersistentId> universe) {
    auto inverted = impl::makeHashed<pma::UnorderedSet<n2io::PersistentId>>(pImpl->alloc);
    for (std::size_t i = 0; i < universe.size(); ++i) {
        if (pImpl->members.count(universe[i]) == 0u) {
            inverted.insert(universe[i]);
            pImpl->excludedIds.erase(universe[i]);
        } else {
            pImpl->excludedIds.insert(universe[i]);
        }
    }
    pImpl->members = std::move(inverted);
}

void Selection::setComponents(AttributeComponents mask) {
    pImpl->mask = mask;
}

AttributeComponents Selection::components() const {
    return pImpl->mask;
}

Result componentRows(n2io::Buffer<const dna3::JointAttribute> attributes,
                     AttributeComponents components,
                     IndexEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    const auto length = attributes.length();
    for (n2io::LengthType row = 0; row < length && !delivery.stopped; ++row) {
        if (attributes::covers(components, attributes[row])) {
            ++delivery.delivered;
            delivery.stopped = !enumerator->visit(row);
            assert(attributes.length() == length && "fragment edited structurally from a visit of a componentRows walk");
        }
    }
    return delivery.verdict();
}

dna3::MemoryResource* Selection::memoryResource() const {
    return pImpl->memRes;
}

}  // namespace dna3algo
