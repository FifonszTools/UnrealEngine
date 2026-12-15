// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/ByteStore.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Macros.h"
#include "n2io/TypeDefs.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// Recoverable image state = the byte image PLUS the identity caches a
// successful remap layer may have restamped before a later layer fails;
// a byte restore alone leaves the caches divergent (filters, assigned ids
// and save's foreign-entry scope key off them). Restore never rewinds
// generations: handles issued before the capture are checked by the
// ordinary staleness rules, and the restore's whole-image advance retires
// them.
//
// In-memory rollback for multi-step operations only: image bytes and
// image-level identity, never extension-private state. Restoring into a
// different image than the one captured is the caller's error.
template<class TAllocator = std::allocator<char>>
class ImageCheckpoint {
public:
    explicit ImageCheckpoint(const TAllocator& allocator) :
        bytes_(allocator),
        databaseId_{},
        assetId_{},
        fragmentId_{} {
    }

    // A backing that is not Mutable is captured by its identity alone: it
    // takes no restore.
    void capture(const ResidentImage* view) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto size =
            (view->traitsCached() & traits::Mutable) != 0u ? static_cast<std::size_t>(view->size()) : std::size_t{0};
        N2IO_IGNORE_USELESS_CAST_POP
        // Emptied first: a growth would carry the previous capture's bytes
        // into the fresh block.
        bytes_.resize(0u);
        if (size != 0u) {  // an empty image has no source block to copy from
            bytes_.resize(size);
            std::memcpy(bytes_.data(), view->get(0), size);
        }
        databaseId_ = view->databaseId();
        assetId_ = view->assetId();
        fragmentId_ = view->fragmentId();
    }

    // Into the image captured, a Mutable one. A restore answers no verdict
    // to refuse with, so a backing that is not Mutable trips this guard
    // and, where asserts are off, is left as it is: what it holds is not a
    // store to write a capture over.
    void restore(ResidentImage* image) const {
        const bool restorable = (image->traitsCached() & traits::Mutable) != 0u;
        assert(restorable && "ImageCheckpoint::restore into a backing that is not Mutable");
        if (!restorable) {
            return;
        }
        const impl::OperationScope scope{image};
        image->resize(static_cast<SizeType>(bytes_.size()));
        if (!bytes_.empty()) {  // an empty capture has no source block to copy from
            std::memcpy(image->get(0), bytes_.data(), bytes_.size());
        }
        // Units may sit at other offsets than when a handle was acquired.
        image->nextUnitGenerations(0u, std::numeric_limits<AbsOffType>::max());
        auto* impl = static_cast<ImageImpl*>(image);
        impl->setDatabaseId(databaseId_);
        impl->setAssetId(assetId_);
        impl->setFragmentId(fragmentId_);
    }

private:
    ByteStore<TAllocator> bytes_;
    DatabaseId databaseId_;
    AssetId assetId_;
    FragmentId fragmentId_;
};

}  // namespace impl
}  // namespace n2io
