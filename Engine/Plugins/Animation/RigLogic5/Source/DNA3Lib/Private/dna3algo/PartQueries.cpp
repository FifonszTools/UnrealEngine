// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Characterization.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/PartForest.h"

#include <dna3/Fragment.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/PartRoles.h>
#include <dna3/views/PartTypes.h>
#include <dna3/views/Parts.h>
#include <dna3/views/Vocabularies.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>

#include <cstddef>

namespace dna3algo {

MemberEnumerator::~MemberEnumerator() = default;

RoleEnumerator::~RoleEnumerator() = default;

namespace {

N2IO_IGNORE_USELESS_CAST_PUSH
bool sameBytes(n2io::Buffer<const char> stored, av::ConstArrayView<char> text) {
    if (static_cast<std::size_t>(stored.length()) != text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (stored[static_cast<n2io::LengthType>(i)] != text[i]) {
            return false;
        }
    }
    return true;
}

template<class TWords>
n2io::PersistentId wordOf(TWords words, n2io::PersistentId vocabulary, av::ConstArrayView<char> word) {
    if (vocabulary == n2io::PersistentId{}) {
        return n2io::PersistentId{};
    }
    const auto ids = words.ids();
    const auto names = words.names();
    const auto lists = words.vocabularyIds();
    const auto numEntries = ids.length() < lists.length() ? ids.length() : lists.length();
    for (n2io::LengthType s = 0; s < numEntries; ++s) {
        if (ids[s] != n2io::PersistentId{} && lists[s] == vocabulary && sameBytes(impl::rowOf(names, s), word)) {
            return ids[s];
        }
    }
    return n2io::PersistentId{};
}
N2IO_IGNORE_USELESS_CAST_POP

// Hands `visitSlot` the parts table's slots in `order` until it returns
// false; whether it never did.
template<class TVisitSlot>
bool forEachSlot(const impl::FragmentForest& forest, Order order, TVisitSlot visitSlot) {
    const auto ids = forest.parts(0u).ids();
    const auto length = ids.length();
    if (order == Order::Slot) {
        for (n2io::LengthType s = 0; s < length; ++s) {
            if (!visitSlot(s)) {
                return false;
            }
        }
        return true;
    }
    for (n2io::LengthType s = 0; s < length; ++s) {
        const impl::PartSlot root{0u, s};
        if (!impl::isKeyed(forest, root) || impl::parentIdOf(forest, root) != n2io::PersistentId{}) {
            continue;
        }
        if (!visitSlot(s) ||
            !impl::forEachDescendant(forest, ids[s], [&](const impl::PartSlot& at) { return visitSlot(at.slot); })) {
            return false;
        }
    }
    for (n2io::LengthType s = 0; s < length; ++s) {
        if (!impl::reachesRoot(forest, impl::PartSlot{0u, s}) && !visitSlot(s)) {
            return false;
        }
    }
    return true;
}

// Hands `visitSlot` the slots Traversal::Transitive selects from `part` -
// every slot under it and, when `includeSelf`, the part's own - in
// `order`; whether it never returned false.
template<class TVisitSlot>
bool forEachSlotUnder(const impl::FragmentForest& forest,
                      n2io::PersistentId part,
                      bool includeSelf,
                      Order order,
                      TVisitSlot visitSlot) {
    const auto at = forest.resolve(part);
    if (at == impl::kNoPartSlot) {
        return true;
    }
    const bool cyclic = impl::chainReaches(forest, at, part);
    if (cyclic && !includeSelf) {
        return true;
    }
    const auto ids = forest.parts(0u).ids();
    return forEachSlot(forest, order, [&](n2io::LengthType s) {
        if (!impl::isKeyed(forest, impl::PartSlot{0u, s})) {
            return true;
        }
        if (ids[s] == part) {
            return !includeSelf || visitSlot(s);
        }
        if (cyclic || !impl::chainReaches(forest, impl::PartSlot{0u, s}, part)) {
            return true;
        }
        return visitSlot(s);
    });
}

// The non-null members of `objectType` listed on `owner`, its entries of
// the pair in stored order; whether the enumerator never stopped.
bool collectMembers(const dna3::PartMembers<dna3::ReadOnly>& members,
                    n2io::PersistentId owner,
                    n2io::ObjectType objectType,
                    MemberEnumerator& enumerator,
                    impl::Delivery& delivery) {
    return impl::forEachListing(members, owner, [&](n2io::ObjectType listed, n2io::Buffer<const n2io::PersistentId> list) {
        if (listed != objectType) {
            return true;
        }
        const auto length = list.length();
        for (n2io::LengthType i = 0; i < length; ++i) {
            if (list[i] == n2io::PersistentId{}) {
                continue;
            }
            ++delivery.delivered;
            if (!enumerator.visit(owner, list[i])) {
                return false;
            }
        }
        return true;
    });
}

}  // namespace

Result membersOf(const dna3::Fragment& fragment,
                 n2io::PersistentId part,
                 n2io::ObjectType objectType,
                 Traversal traversal,
                 Order order,
                 MemberEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (traversal == Traversal::Direct && order == Order::Tree) {
        return Result{Status::InvalidConfig, 0u};
    }
    impl::Delivery delivery;
    if (part == n2io::PersistentId{}) {
        return delivery.verdict();
    }
    const auto members = fragment.partMembers();
    if (traversal == Traversal::Direct) {
        delivery.stopped = !collectMembers(members, part, objectType, *enumerator, delivery);
        return delivery.verdict();
    }
    const impl::FragmentForest forest{fragment};
    const auto ids = fragment.parts().ids();
    delivery.stopped = !forEachSlotUnder(forest, part, true, order, [&](n2io::LengthType s) {
        return collectMembers(members, ids[s], objectType, *enumerator, delivery);
    });
    return delivery.verdict();
}

n2io::PersistentId vocabularyOf(const dna3::Fragment& fragment, av::ConstArrayView<char> name, av::ConstArrayView<char> version) {
    const auto lists = fragment.vocabularies();
    const auto ids = lists.ids();
    const auto names = lists.names();
    const auto versions = lists.versions();
    const auto length = ids.length();
    for (n2io::LengthType s = 0; s < length; ++s) {
        if (ids[s] != n2io::PersistentId{} && sameBytes(impl::rowOf(names, s), name) &&
            sameBytes(impl::rowOf(versions, s), version)) {
            return ids[s];
        }
    }
    return n2io::PersistentId{};
}

n2io::PersistentId partTypeOf(const dna3::Fragment& fragment, n2io::PersistentId vocabulary, av::ConstArrayView<char> word) {
    return wordOf(fragment.partTypes(), vocabulary, word);
}

n2io::PersistentId partRoleOf(const dna3::Fragment& fragment, n2io::PersistentId vocabulary, av::ConstArrayView<char> word) {
    return wordOf(fragment.partRoles(), vocabulary, word);
}

n2io::PersistentId partRoleOf(const dna3::Fragment& fragment, n2io::PersistentId vocabulary, dna3::PartRoleType type) {
    if (vocabulary == n2io::PersistentId{} || type == dna3::PartRoleType::Invalid) {
        return n2io::PersistentId{};
    }
    const auto roles = fragment.partRoles();
    const auto ids = roles.ids();
    const auto lists = roles.vocabularyIds();
    const auto types = roles.types();
    const auto numEntries = ids.length() < lists.length() ? ids.length() : lists.length();
    const auto typed = numEntries < types.length() ? numEntries : types.length();
    for (n2io::LengthType s = 0; s < typed; ++s) {
        if (ids[s] != n2io::PersistentId{} && lists[s] == vocabulary && types[s] == type) {
            return ids[s];
        }
    }
    return n2io::PersistentId{};
}

Result partsTyped(const dna3::Fragment& fragment, n2io::PersistentId type, Order order, ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (type == n2io::PersistentId{}) {
        return Result{Status::Ok, 0u};
    }
    const impl::FragmentForest forest{fragment};
    const auto parts = fragment.parts();
    const auto ids = parts.ids();
    const auto types = parts.partTypeIds();
    impl::Delivery delivery;
    delivery.stopped = !forEachSlot(forest, order, [&](n2io::LengthType s) {
        if (ids[s] == n2io::PersistentId{} || s >= types.length() || types[s] != type) {
            return true;
        }
        ++delivery.delivered;
        return enumerator->visit(ids[s], ObjectSlot{0u, s});
    });
    return delivery.verdict();
}

Result partsOf(const dna3::Fragment& fragment,
               n2io::PersistentId part,
               Traversal traversal,
               Order order,
               ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (traversal == Traversal::Direct && order == Order::Tree) {
        return Result{Status::InvalidConfig, 0u};
    }
    impl::Delivery delivery;
    if (part == n2io::PersistentId{}) {
        return delivery.verdict();
    }
    const impl::FragmentForest forest{fragment};
    const auto ids = fragment.parts().ids();
    delivery.stopped = !forEachSlotUnder(forest, part, false, order, [&](n2io::LengthType s) {
        if (traversal == Traversal::Direct && impl::parentIdOf(forest, impl::PartSlot{0u, s}) != part) {
            return true;
        }
        ++delivery.delivered;
        return enumerator->visit(ids[s], ObjectSlot{0u, s});
    });
    return delivery.verdict();
}

Result rolesOf(const dna3::Fragment& fragment, n2io::PersistentId part, n2io::ObjectType objectType, RoleEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    delivery.stopped = !impl::forEachRole(fragment, part, objectType, [&](n2io::PersistentId member, n2io::PersistentId role) {
        ++delivery.delivered;
        return enumerator->visit(member, role);
    });
    return delivery.verdict();
}

n2io::PersistentId memberInRole(const dna3::Fragment& fragment,
                                n2io::PersistentId part,
                                n2io::ObjectType objectType,
                                n2io::PersistentId role) {
    n2io::PersistentId found{};
    if (role == n2io::PersistentId{}) {
        return found;
    }
    N2IO_UNUSED(impl::forEachRole(fragment, part, objectType, [&](n2io::PersistentId member, n2io::PersistentId given) {
        if (given != role) {
            return true;
        }
        found = member;
        return false;
    }));
    return found;
}

}  // namespace dna3algo
