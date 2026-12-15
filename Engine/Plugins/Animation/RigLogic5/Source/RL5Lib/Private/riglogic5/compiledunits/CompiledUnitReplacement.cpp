// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledUnitReplacement.h"

#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"

#include <dna3/ExtensionImpl.h>
#include <dna3/Fragment.h>

#include <n2io/Flags.h>
#include <n2io/Insert.h>
#include <n2io/Manifest.h>
#include <n2io/Unit.h>

#include <cassert>

namespace rl5 {

namespace impl {

namespace {

struct IsCompiledType {
    n2io::UnitType type;
    bool found;

    template<class TUnit>
    void operator()() {
        found = found || (TUnit::type() == type);
    }
};

bool isCompiledType(n2io::UnitType type) {
    IsCompiledType compiled{type, false};
    CompiledUnitsDelta::forEachUnit(compiled);
    return compiled.found;
}

struct WritableHeld {
    const n2io::ResidentImage* image;
    const n2io::Index* entry;
    bool writable;

    template<class TUnit>
    void operator()() {
        writable = heldUnitLaidOut<TUnit>(image, *entry);
    }
};

// Stops at a unit of the fragment that `isHeld` names and no schema the fragment walks declares (the enumeration's
// Unknown overlay): one no attached extension declares, which no writer resizes.
template<class TIsHeld>
class UndeclaredHeld : public n2io::Enumerator {
public:
    explicit UndeclaredHeld(TIsHeld isHeld_) :
        isHeld{isHeld_},
        found{false} {
    }

    bool visit(n2io::Unit unit) override {
        found = ((unit.flags() & n2io::flags::Unknown) != 0u) && isHeld(unit.type(), unit.id());
        return !found;
    }

    TIsHeld isHeld;
    bool found;
};

// Whether a unit `held` names is one no schema `fragment` walks declares, or the walk fails: no writer resizes it.
bool anyHeldUndeclared(Fragment* fragment, ConstArrayView<n2io::UnitKey> held) {
    const auto isHeld = [held](n2io::UnitType type, n2io::UnitId id) {
        for (const n2io::UnitKey& one : held) {
            if ((one.type == type) && (one.id == id)) {
                return true;
            }
        }
        return false;
    };
    UndeclaredHeld<decltype(isHeld)> undeclared{isHeld};
    return (held.size() != 0u) && (!fragment->enumerate(&undeclared) || undeclared.found);
}

// Evicts `superseded` from `fragment`, then inserts `inserted`: whether each that is not empty passed.
bool evictAndInsert(Fragment* fragment, ConstArrayView<n2io::UnitKey> superseded, av::ArrayView<n2io::UnitKey> inserted) {
    return ((superseded.size() == 0u) || (fragment->evict(superseded).status == dna3::Status::Ok)) &&
           ((inserted.size() == 0u) || (fragment->insert(inserted).status == dna3::Status::Ok));
}

}  // namespace

CompiledUnitReplacement::CompiledUnitReplacement(Fragment* fragment_, MemoryResource* memRes) :
    fragment{fragment_},
    written{memRes},
    checkpoint{PolyAllocator<char>{memRes}} {
}

CompiledUnitReplacement::~CompiledUnitReplacement() = default;

bool CompiledUnitReplacement::begin(ConstArrayView<n2io::UnitKey> keys) {
    n2io::ResidentImage* image = dna3::ext::image(fragment);
    if (!writableCompiledImage(image)) {
        return false;
    }
    const n2io::IndexTable* table = n2io::indexTableOf(image);
    const n2io::VersionType fileVersion = n2io::viewAs<n2io::ImageHeader>(image->get(0))->version;
    Vector<n2io::UnitKey> inserted{written.get_allocator()};
    Vector<n2io::UnitKey> superseded{written.get_allocator()};
    Vector<n2io::UnitKey> held{written.get_allocator()};
    for (const n2io::UnitKey& key : keys) {
        n2io::VersionType version{};
        if (!selectedUnitVersion<CompiledUnitsDelta>(key.type, fileVersion, &version)) {
            return false;
        }
        const n2io::Index* entry = table->get(key.type, key.id, fragment->assetId(), fragment->fragmentId());
        written.push_back(n2io::UnitKey{key.type, version, key.id});
        const bool supersedes = (entry != nullptr) && (entry->version != version);
        if (supersedes) {
            superseded.push_back(n2io::UnitKey{key.type, entry->version, key.id});
        }
        if ((entry == nullptr) || supersedes) {
            inserted.push_back(n2io::UnitKey{key.type, fileVersion, key.id});
            continue;
        }
        WritableHeld writable{image, entry, false};
        if (!CompiledUnitsDelta::forUnit(key.type, version, writable) || !writable.writable) {
            return false;
        }
        held.push_back(key);
    }
    if (anyHeldUndeclared(fragment, ConstArrayView<n2io::UnitKey>{held.data(), held.size()})) {
        return false;
    }
    checkpoint.capture(image);
    const bool begun = evictAndInsert(fragment,
                                      ConstArrayView<n2io::UnitKey>{superseded.data(), superseded.size()},
                                      av::ArrayView<n2io::UnitKey>{inserted.data(), inserted.size()});
    if (!begun) {
        revert();
    }
    return begun;
}

void CompiledUnitReplacement::revert() {
    checkpoint.restore(dna3::ext::image(fragment));
}

void CompiledUnitReplacement::end() {
    const n2io::IndexTable* table = n2io::indexTableOf(dna3::ext::image(fragment));
    Vector<n2io::UnitKey> stale{written.get_allocator()};
    for (n2io::LengthType i = 0u; i < table->indices.length(); ++i) {
        const n2io::Index& entry = table->indices[i];
        if ((entry.assetId != fragment->assetId()) || (entry.fragmentId != fragment->fragmentId()) ||
            !isCompiledType(entry.type)) {
            continue;
        }
        bool kept = false;
        for (const n2io::UnitKey& key : written) {
            kept = kept || ((key.type == entry.type) && (key.id == entry.id));
        }
        if (!kept) {
            stale.push_back(n2io::UnitKey{entry.type, entry.version, entry.id});
        }
    }
    if (!stale.empty()) {
        // A Mutable backing evicts every unit but a Required one, and no compiled unit is Required.
        const dna3::Result evicted = fragment->evict(av::ConstArrayView<n2io::UnitKey>{stale.data(), stale.size()});
        assert((evicted.status == dna3::Status::Ok) && (evicted.data == stale.size()) && "a stale compiled unit is evicted");
        static_cast<void>(evicted);
    }
}

}  // namespace impl

}  // namespace rl5
