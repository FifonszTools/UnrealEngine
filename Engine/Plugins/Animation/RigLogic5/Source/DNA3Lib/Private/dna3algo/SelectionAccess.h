// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Selection.h"

#include "dna3algo/Common.h"

#include <n2io/PersistentId.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

namespace dna3algo {

struct Selection::Impl {
    dna3::MemoryResource* memRes;
    pma::PolyAllocator<char> alloc;
    pma::UnorderedSet<n2io::PersistentId> members;
    pma::UnorderedSet<n2io::PersistentId> excludedIds;
    AttributeComponents mask = attributes::kWholeObject;

    explicit Impl(dna3::MemoryResource* memRes_) :
        memRes{memRes_},
        alloc{memRes_},
        members{impl::makeHashed<pma::UnorderedSet<n2io::PersistentId>>(alloc)},
        excludedIds{impl::makeHashed<pma::UnorderedSet<n2io::PersistentId>>(alloc)} {
    }
};

// The library's own passes read and narrow a selection where it is stored:
// the enumerators are the consumer's surface, a virtual call per id.
struct SelectionAccess {
    // Erases every member not in `passing`, in place; the excluded marks stay.
    static void eraseMembersNotIn(Selection& selection, const Selection& passing) {
        auto& members = selection.pImpl->members;
        for (auto it = members.begin(); it != members.end();) {
            if (passing.contains(*it)) {
                ++it;
            } else {
                it = members.erase(it);
            }
        }
    }

    static const pma::UnorderedSet<n2io::PersistentId>& members(const Selection& selection) {
        return selection.pImpl->members;
    }

    static const pma::UnorderedSet<n2io::PersistentId>& excluded(const Selection& selection) {
        return selection.pImpl->excludedIds;
    }
};

}  // namespace dna3algo
