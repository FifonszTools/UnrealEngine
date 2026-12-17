// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledTables.h"

#include "riglogic5/compiledunits/CompiledMetadataCheck.h"

#include <dna3/ExtensionImpl.h>
#include <dna3/Fragment.h>

#include <n2io/Manifest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace impl {

bool slotTableBefore(const format::CompiledSlotTable& a, const format::CompiledSlotTable& b) {
    if (a.space != b.space) {
        return a.space < b.space;
    }
    if (a.unitId != b.unitId) {
        return a.unitId < b.unitId;
    }
    return a.objectType.value < b.objectType.value;
}

namespace {

bool objectBefore(const format::CompiledSlotObject& a, const format::CompiledSlotObject& b) {
    if (a.space != b.space) {
        return a.space < b.space;
    }
    return (a.object.hi != b.object.hi) ? (a.object.hi < b.object.hi) : (a.object.lo < b.object.lo);
}

bool sameTable(const format::CompiledSlotTable& a, const format::CompiledSlotTable& b) {
    return !slotTableBefore(a, b) && !slotTableBefore(b, a);
}

bool sameObject(const format::CompiledSlotObject& a, const format::CompiledSlotObject& b) {
    return (a.space == b.space) && (a.object == b.object);
}

bool spaceDeclared(std::uint32_t spaces, AddressSpace space) {
    return (spaceIndex(space) < kNumAddressSpaces) && ((spaces & (1u << spaceIndex(space))) != 0u);
}

}  // namespace

UnitSlotLayout::UnitSlotLayout(MemoryResource* memRes) :
    tables{memRes},
    objects{memRes},
    segments{memRes},
    rigSlots{memRes},
    rigSlotsFirst{} {
}

bool UnitSlotLayout::note(AddressSpace space, Slot slot, const CompileFrame& reserved, FragmentKey fragment) {
    for (const SlotBase& base : *reserved.bases) {
        if ((base.fragment != fragment) || (base.space != space) || (slot < base.base) || (slot - base.base >= base.length)) {
            continue;
        }
        const format::CompiledSlotTable table{base.lod, base.kind, space, 0u, base.length, 0u};
        if (std::none_of(tables.begin(), tables.end(), [&table](const format::CompiledSlotTable& held) {
                return sameTable(held, table);
            })) {
            tables.push_back(table);
        }
        return true;
    }
    return noteObject(space, slot, reserved, fragment);
}

bool UnitSlotLayout::noteObject(AddressSpace space, Slot slot, const CompileFrame& reserved, FragmentKey fragment) {
    const PersistentId object = reserved.slots->objectAt(space, slot);
    if ((object == PersistentId{}) || ((object.assetId() == fragment.assetId) && (object.fragmentId() == fragment.fragmentId))) {
        return false;
    }
    const SlotRange span = reserved.slots->spanOf(space, object);
    if (span.first == kInvalidSlot) {
        return false;
    }
    const auto width = static_cast<Slot>(span.last - span.first);
    const format::CompiledSlotObject held{object, space, 0u, width, 0u};
    if (std::none_of(objects.begin(), objects.end(), [&held](const format::CompiledSlotObject& at) {
            return sameObject(at, held);
        })) {
        objects.push_back(held);
    }
    return true;
}

bool UnitSlotLayout::collect(const CompiledArrays& arrays, const CompileFrame& reserved, FragmentKey fragment) {
    tables.clear();
    objects.clear();
    segments.clear();
    for (std::size_t i = 0u; i < arrays.length; ++i) {
        const CompiledArrays::Held& held = arrays.arrays[i];
        const bool noted = forEachSlot(held, held.data, [&](AddressSpace space, Slot slot, const char* /*at*/) {
            return note(space, slot, reserved, fragment);
        });
        if (!noted) {
            return false;
        }
    }
    std::sort(tables.begin(), tables.end(), slotTableBefore);
    std::sort(objects.begin(), objects.end(), objectBefore);
    return number(reserved, fragment).status == Status::Ok;
}

Result UnitSlotLayout::read(const CompiledArrays& arrays, const Fragment& fragment, const CompileFrame& reserved) {
    tables.clear();
    objects.clear();
    segments.clear();
    std::uint32_t spaces = 0u;
    for (std::size_t i = 0u; i < arrays.length; ++i) {
        for (std::size_t f = 0u; f < arrays.arrays[i].numSlotFields; ++f) {
            spaces |= 1u << spaceIndex(arrays.arrays[i].slotFields[f].space);
        }
    }
    // Each entry is read once, into the copy every check and use below reads.
    tables.assign(arrays.slotTables.begin(), arrays.slotTables.end());
    objects.assign(arrays.slotObjects.begin(), arrays.slotObjects.end());
    for (std::size_t i = 0u; i < tables.size(); ++i) {
        const format::CompiledSlotTable& table = tables[i];
        if ((table.padding != 0u) || (table.tailPadding != 0u) || (table.length == 0u) || !spaceDeclared(spaces, table.space) ||
            ((i != 0u) && !slotTableBefore(tables[i - 1u], table))) {
            return Status::ModuleRefused;
        }
    }
    for (std::size_t i = 0u; i < objects.size(); ++i) {
        const format::CompiledSlotObject& object = objects[i];
        if ((object.padding != 0u) || (object.tailPadding != 0u) || (object.length == 0u) ||
            !spaceDeclared(spaces, object.space) || ((i != 0u) && !objectBefore(objects[i - 1u], object)) ||
            (object.object.databaseId() != fragment.databaseId()) ||
            ((object.object.assetId() == fragment.assetId()) && (object.object.fragmentId() == fragment.fragmentId()))) {
            return Status::ModuleRefused;
        }
    }
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    const n2io::IndexTable* manifest = n2io::indexTableOf(image);
    const n2io::VersionType fileVersion = n2io::viewAs<n2io::ImageHeader>(image->get(0))->version;
    for (const format::CompiledSlotTable& table : tables) {
        const n2io::UnitKey key = slotTableKeyOf(table, fileVersion);
        if ((key.type == UnitType{}) || (manifest->get(key, fragment.assetId(), fragment.fragmentId()) == nullptr)) {
            return Status::ModuleRefused;
        }
    }
    const Result numbered = number(reserved, FragmentKey{fragment.assetId(), fragment.fragmentId()});
    if (numbered.status == Status::Ok) {
        layOutRigSlots();
    }
    return numbered;
}

// A space's segments number its unit slots from 0 in list order, so each segment's rig slots follow the one before's; a
// segment the reservation does not hold takes kInvalidSlot at each.
void UnitSlotLayout::layOutRigSlots() {
    std::size_t length = 0u;
    for (const Segment& segment : segments) {
        length += segment.length;
    }
    rigSlots.clear();
    rigSlots.resize(length);
    Slot* rigSlot = rigSlots.data();
    std::size_t s = 0u;
    for (const Segment& segment : segments) {
        for (; s <= spaceIndex(segment.space); ++s) {
            rigSlotsFirst[s] = static_cast<std::uint32_t>(rigSlot - rigSlots.data());
        }
        if (segment.base == kInvalidSlot) {
            std::fill_n(rigSlot, segment.length, kInvalidSlot);
        } else {
            for (std::uint32_t k = 0u; k < segment.length; ++k) {
                rigSlot[k] = static_cast<Slot>(segment.base + k);
            }
        }
        rigSlot += segment.length;
    }
    for (; s <= kNumAddressSpaces; ++s) {
        rigSlotsFirst[s] = static_cast<std::uint32_t>(rigSlots.size());
    }
}

Result UnitSlotLayout::number(const CompileFrame& reserved, FragmentKey fragment) {
    bool waits = false;
    std::size_t t = 0u;
    std::size_t o = 0u;
    for (std::size_t space = 0u; space < kNumAddressSpaces; ++space) {
        std::uint32_t next = 0u;
        for (; (t < tables.size()) && (spaceIndex(tables[t].space) == space); ++t) {
            const format::CompiledSlotTable& table = tables[t];
            const SlotBase* held = reservedTable(*reserved.bases, fragment, table.unitId, table.objectType, table.space);
            // Bounded at each entry: a sum of lengths not compared with the reservation's would wrap past 65537 of them.
            if (((held != nullptr) && (held->length != table.length)) ||
                ((held == nullptr) && !reserved.awaitsTable(table.unitId)) || (next + table.length > kInvalidSlot)) {
                return Status::ModuleRefused;
            }
            Slot base = kInvalidSlot;
            if (held == nullptr) {
                waits = true;
            } else {
                base = held->base;
            }
            segments.push_back(Segment{table.space, static_cast<Slot>(next), table.length, base});
            next += table.length;
        }
        for (; (o < objects.size()) && (spaceIndex(objects[o].space) == space); ++o) {
            const format::CompiledSlotObject& object = objects[o];
            const SlotRange span = reserved.slots->spanOf(object.space, object.object);
            if (span.first == kInvalidSlot) {
                if (!reserved.awaits(FragmentKey{object.object.assetId(), object.object.fragmentId()})) {
                    return Status::ModuleRefused;
                }
                waits = true;
            } else if (span.last - span.first != object.length) {
                return Status::ModuleRefused;
            }
            if (next + object.length > kInvalidSlot) {
                return Status::ModuleRefused;
            }
            segments.push_back(Segment{object.space, static_cast<Slot>(next), object.length, span.first});
            next += object.length;
        }
    }
    if ((t != tables.size()) || (o != objects.size())) {
        return Status::ModuleRefused;
    }
    return waits ? Status::NotResident : Status::Ok;
}

Slot UnitSlotLayout::unitSlotOf(AddressSpace space, Slot rigSlot) const {
    for (const Segment& segment : segments) {
        if ((segment.space == space) && (rigSlot >= segment.base) && (rigSlot - segment.base < segment.length)) {
            return static_cast<Slot>(segment.offset + (rigSlot - segment.base));
        }
    }
    return kInvalidSlot;
}

}  // namespace impl

}  // namespace rl5
