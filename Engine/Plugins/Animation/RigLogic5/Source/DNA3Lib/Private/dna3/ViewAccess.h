// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3/Access.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>

namespace dna3 {

namespace impl {

inline bool mutableBacking(const n2io::ResidentImage* image) {
    return image != nullptr && (image->traitsCached() & n2io::traits::Mutable) != 0u;
}

// The read-write forms create the unit on a whole-chain miss over a Mutable
// backing and read EMPTY over a non-Mutable one (the n2io mutation
// tripwire: a read-write handle there is valid and writes nothing); the
// read-only forms never create or dirty - a miss is an empty Buffer.
// Overloads mirror n2io::bufferOf: plain member, slot-mapped column.
template<typename TElement, typename TMember, typename... TRest>
n2io::Buffer<TElement> bufferOf(ReadWrite, n2io::ResidentImage* image, n2io::UnitId id) {
    if (!mutableBacking(image)) {
        return {};
    }
    return n2io::bufferOf<TElement, TMember, TRest...>(image, id, image->traitsCached());
}

template<typename TElement, typename TMember, typename... TRest>
n2io::Buffer<dna3::AccessAs<TElement, ReadOnly>> bufferOf(ReadOnly, n2io::ResidentImage* image, n2io::UnitId id) {
    if (image == nullptr) {
        return {};
    }
    const n2io::ResidentImage* readOnly = image;
    return n2io::bufferOf<TElement, TMember, TRest...>(readOnly, id);
}

template<typename TElement, typename TPack, typename... TRest>
n2io::Buffer<TElement> bufferOf(ReadWrite, n2io::ResidentImage* image, n2io::UnitId id, n2io::ObjectType ot) {
    if (!mutableBacking(image)) {
        return {};
    }
    return n2io::bufferOf<TElement, TPack, TRest...>(image, id, ot, image->traitsCached());
}

template<typename TElement, typename TPack, typename... TRest>
n2io::Buffer<dna3::AccessAs<TElement, ReadOnly>> bufferOf(ReadOnly,
                                                          n2io::ResidentImage* image,
                                                          n2io::UnitId id,
                                                          n2io::ObjectType ot) {
    if (image == nullptr) {
        return {};
    }
    const n2io::ResidentImage* readOnly = image;
    return n2io::bufferOf<TElement, TPack, TRest...>(readOnly, id, ot);
}

}  // namespace impl

}  // namespace dna3
