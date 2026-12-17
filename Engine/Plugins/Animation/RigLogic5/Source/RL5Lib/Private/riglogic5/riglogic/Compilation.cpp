// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Compilation.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <algorithm>
#include <cstddef>

namespace rl5 {

bool tablePending(const TableListing& at, std::uint32_t chunk) {
    const ConstArrayView<ResidentUnits::Entry> listed = at.loaded.listedAt(chunk);
    const bool listsPending = std::any_of(listed.begin(), listed.end(), [&](const ResidentUnits::Entry& entry) {
        const IdTable* table = (entry.id == chunk) ? idTableOf(entry.unitType) : nullptr;
        if (table == nullptr) {
            return false;
        }
        const SlotBase* held = reservedTable(at.bases, at.fragment, chunk, table->kind, table->space);
        return (held == nullptr) || held->pending;
    });
    const dna3::LODSet set = at.loaded.setOf(chunk);
    return listsPending && holdsALOD(set) && (impl::layoutLodOf(at.lods, set) != UINT32_MAX);
}

bool CompileFrame::awaits(FragmentKey of) const {
    if (shownPending == nullptr) {
        return false;
    }
    if (std::find(shownPending->begin(), shownPending->end(), of) != shownPending->end()) {
        return true;
    }
    if (of != fragment) {
        return false;
    }
    const TableListing at{*bases, fragment, *loaded, lods};
    const auto idSpan = static_cast<std::uint32_t>(loaded->ready().size());
    for (std::uint32_t chunk = 0u; chunk < idSpan; ++chunk) {
        if (tablePending(at, chunk) && holdsEvery(loaded->setOf(chunk), set)) {
            return true;
        }
    }
    return false;
}

bool CompileFrame::awaitsTable(std::uint32_t chunk) const {
    return (loaded != nullptr) && (impl::layoutLodOf(lods, loaded->setOf(chunk)) != UINT32_MAX);
}

Reservation::Reservation(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Reservation::~Reservation() = default;

Reservation* Reservation::create(MemoryResource* memRes) {
    AlignedDefaultAllocator<Reservation> alloc{memRes};
    Reservation* instance = alloc.allocateObject(1);
    new (instance) Reservation(alloc.getMemoryResource());
    return instance;
}

void Reservation::destroy(const Reservation* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<Reservation*>(instance);
    AlignedDefaultAllocator<Reservation> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

ConstArrayView<CompilationId> Reservation::ids() const {
    return ConstArrayView<CompilationId>{pImpl->ids};
}

Compilation::Compilation(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Compilation::~Compilation() = default;

Compilation* Compilation::create(MemoryResource* memRes) {
    AlignedDefaultAllocator<Compilation> alloc{memRes};
    Compilation* instance = alloc.allocateObject(1);
    new (instance) Compilation(alloc.getMemoryResource());
    return instance;
}

void Compilation::destroy(const Compilation* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<Compilation*>(instance);
    AlignedDefaultAllocator<Compilation> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

std::size_t Compilation::length() const {
    return pImpl->entries.size();
}

CompilationId Compilation::id(std::size_t entry) const {
    return (entry < pImpl->entries.size()) ? pImpl->entries[entry].identity : CompilationId{};
}

Result Compilation::result(std::size_t entry) const {
    return (entry < pImpl->entries.size()) ? pImpl->entries[entry].result : Result{};
}

UnitRepresentation Compilation::representation(std::size_t entry) const {
    return (entry < pImpl->entries.size()) ? pImpl->entries[entry].representation : UnitRepresentation::Source;
}

CompilationStatus Compilation::status(std::size_t entry) const {
    return (entry < pImpl->entries.size()) ? pImpl->entries[entry].status : CompilationStatus::Ok;
}

void Compilation::force(CompilationId id) {
    if (!pImpl->forces(id)) {
        pImpl->forced.push_back(id);
    }
}

}  // namespace rl5
