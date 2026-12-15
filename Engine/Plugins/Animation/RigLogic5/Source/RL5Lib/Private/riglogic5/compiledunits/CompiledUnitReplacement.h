// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/types/Aliases.h"

#include <n2io/Checkpoint.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>

namespace rl5 {

namespace impl {

// One dump's replacement of a fragment's compiled set, all or nothing. `begin` refuses, writing nothing, unless every
// unit the dump writes is one the writers write: one held Ready at its declaration's unit version, no shorter than its
// head, its arrays inside its bytes and declared by an extension attached to the fragment, or one not held, or held at another
// unit version than its declaration's, of a type the compiled units' schema declares at the fragment's file version; it takes
// n2io's checkpoint of the image, evicts each one held at another unit version unread, and inserts the others as one list; a
// refusal past the checkpoint restores it. `end` evicts every compiled unit the fragment holds that the dump does not write; the
// units' contents may be written after it. `revert` after a refusal, `end` run or not, restores the checkpoint: the image
// holds, byte for byte, what it held before `begin`.
// One a fragment a dump writes, on its thread.
class CompiledUnitReplacement {
public:
    CompiledUnitReplacement(Fragment* fragment, MemoryResource* memRes);
    ~CompiledUnitReplacement();
    CompiledUnitReplacement(const CompiledUnitReplacement&) = delete;
    CompiledUnitReplacement(CompiledUnitReplacement&&) = default;
    CompiledUnitReplacement& operator=(const CompiledUnitReplacement&) = delete;

    // `keys` the units the dump writes, `version` not read: the type and id of each, each once.
    bool begin(ConstArrayView<n2io::UnitKey> keys);
    void revert();
    void end();

private:
    Fragment* fragment;
    Vector<n2io::UnitKey> written;
    n2io::impl::ImageCheckpoint<PolyAllocator<char>> checkpoint;
};

}  // namespace impl

}  // namespace rl5
