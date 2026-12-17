// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"

#include <dna3/types/Objects.h>
#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>

namespace rl5 {

constexpr std::uint16_t kNoPosition = std::numeric_limits<std::uint16_t>::max();

// The control kinds a behavior row may read: every kind but GUI, whose values exist only to be
// mapped onto raw controls.
constexpr ObjectType kBehaviorInputKinds[] = {dna3::objects::RawControl,
                                              dna3::objects::PSDControl,
                                              dna3::objects::MLControl,
                                              dna3::objects::RBFControl,
                                              dna3::objects::ExtensionControl};

// Their id tables, which a Source resolving behavior inputs needs loaded.
constexpr UnitType kBehaviorInputTables[] = {dna3::units::rawControlIdTable,
                                             dna3::units::psdControlIdTable,
                                             dna3::units::mlControlIdTable,
                                             dna3::units::rbfControlIdTable,
                                             dna3::units::extensionControlIdTable};

// The ids columns of resident units of id tables, viewed for as long as the Source is: an object
// resolves to the unit whose slot map holds it, and to its slot there, through the tables' own slot
// maps; only the tables of the object's kind are probed. `units[t]` is the unit `ids[t]` was read from.
struct TrackedTables {
    Vector<n2io::Buffer<const PersistentId>> ids;
    Vector<ObjectType> kinds;
    Vector<n2io::UnitId> units;

    explicit TrackedTables(MemoryResource* memRes) :
        ids{memRes},
        kinds{memRes},
        units{memRes} {
    }

    void track(n2io::Buffer<const PersistentId> ids_, ObjectType kind, n2io::UnitId unit) {
        ids.push_back(ids_);
        kinds.push_back(kind);
        units.push_back(unit);
    }

    void reserve(std::size_t numTables) {
        ids.reserve(ids.size() + numTables);
        kinds.reserve(kinds.size() + numTables);
        units.reserve(units.size() + numTables);
    }

    // The resident units of the id table of `kind` whose set holds every LOD of chunk `unit`'s, coarsest first: a
    // dna3 object is stored at the chunk whose set is every LOD it is active at, so a row of `unit` names none a
    // unit active at fewer of its LODs holds, and such an object is unknown whether or not that unit is resident.
    void track(const Fragment& fragment, const ResidentUnits& resident, ObjectType kind, n2io::UnitId unit) {
        dna3::LODSet set{};
        if (!resident.sets().setOf(unit, &set)) {
            return;
        }
        for (const IdTable& table : kIdTables) {
            if (table.kind != kind) {
                continue;
            }
            const ResidentUnits::UnitIds tableUnits = resident.of(table.unitType, set);
            reserve(static_cast<std::size_t>(std::distance(tableUnits.begin(), tableUnits.end())));
            for (const auto unitId : tableUnits) {
                track(idsOf(fragment, kind, unitId), kind, unitId);
            }
        }
    }

    // The first table holding `object` and its slot there; `ids.size()` and kInvalidSlot when none does.
    std::size_t find(PersistentId object, n2io::LengthType* slot) const {
        const ObjectType kind = object.objectType();
        for (std::size_t t = 0ul; t < ids.size(); ++t) {
            if (kinds[t] != kind) {
                continue;
            }
            *slot = ids[t].slot(object);
            if (*slot != n2io::kInvalidSlot) {
                return t;
            }
        }
        *slot = n2io::kInvalidSlot;
        return ids.size();
    }

    // The table of `kind` read from `unit`; `ids.size()` when none was.
    std::size_t tableOf(ObjectType kind, n2io::UnitId unit) const {
        for (std::size_t t = 0ul; t < ids.size(); ++t) {
            if ((kinds[t] == kind) && (units[t] == unit)) {
                return t;
            }
        }
        return ids.size();
    }
};

// The objects of a Source's column, the list a port is declared with, and each row's position in it,
// where the row's slot stands in the port's slot list: distinct and in first-appearance order as the
// rows give them, `place` and `part` being the two that list an object otherwise.
// Positions and their count are the uint16 the kernels' tables hold: each address space's
// 65535-slot ceiling bounds the distinct objects a port resolves. An object of a tracked id table is
// found through that table's slot map and a dense mark per slot; an object of no tracked table is
// found by hash.
struct PortObjects {
    Vector<PersistentId> objects;
    Vector<std::uint16_t> positions;
    TrackedTables tables;
    Vector<Vector<std::uint16_t>> marks;
    UnorderedMap<PersistentId, std::uint16_t> lookup;

    explicit PortObjects(MemoryResource* memRes) :
        objects{memRes},
        positions{memRes},
        tables{memRes},
        marks{memRes},
        lookup{memRes} {
    }

    void track(n2io::Buffer<const PersistentId> ids, ObjectType kind, n2io::UnitId unit) {
        tables.track(ids, kind, unit);
        markTracked();
    }

    void track(const Fragment& fragment, const ResidentUnits& resident, ObjectType kind, n2io::UnitId unit) {
        tables.track(fragment, resident, kind, unit);
        markTracked();
    }

    // The tables another PortObjects tracks, in its order: what it found, without asking the fragment again.
    void track(const TrackedTables& tracked) {
        tables.reserve(tracked.ids.size());
        marks.reserve(marks.size() + tracked.ids.size());
        for (std::size_t t = 0ul; t < tracked.ids.size(); ++t) {
            tables.track(tracked.ids[t], tracked.kinds[t], tracked.units[t]);
        }
        markTracked();
    }

    // A mark per slot of every table tracked and not marked yet.
    void markTracked() {
        // n2io lengths are 64-bit where size_t may not be.
        N2IO_IGNORE_USELESS_CAST_PUSH
        for (std::size_t table = marks.size(); table < tables.ids.size(); ++table) {
            marks.push_back(Vector<std::uint16_t>{static_cast<std::size_t>(tables.ids[table].length()),
                                                  kNoPosition,
                                                  objects.get_allocator().getMemoryResource()});
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    void trackBehaviorInputs(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
        for (const ObjectType kind : kBehaviorInputKinds) {
            track(fragment, resident, kind, unit);
        }
    }

    // Every object of the tracked table `table` not placed yet, in slot order, as no row's: a port
    // lists it whether or not a row names it. `table` is one of `tables`; the caller bounds the
    // positions below kNoPosition.
    void place(std::size_t table) {
        const n2io::Buffer<const PersistentId>& ids = tables.ids[table];
        Vector<std::uint16_t>& tableMarks = marks[table];
        objects.reserve(objects.size() + tableMarks.size());
        N2IO_IGNORE_USELESS_CAST_PUSH
        for (std::size_t slot = 0ul; slot < tableMarks.size(); ++slot) {
            if (tableMarks[slot] != kNoPosition) {
                continue;
            }
            tableMarks[slot] = static_cast<std::uint16_t>(objects.size());
            objects.push_back(ids[static_cast<n2io::LengthType>(slot)]);
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // A further position for `object`, placed already: the rows from here read it through this one. The
    // caller bounds the positions below kNoPosition.
    void part(PersistentId object) {
        n2io::LengthType slot = n2io::kInvalidSlot;
        const std::size_t table = tables.find(object, &slot);
        const auto position = static_cast<std::uint16_t>(objects.size());
        if (table < marks.size()) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            marks[table][static_cast<std::size_t>(slot)] = position;
            N2IO_IGNORE_USELESS_CAST_POP
        } else {
            lookup[object] = position;
        }
        objects.push_back(object);
        positions.push_back(position);
    }

    void clear() {
        objects.clear();
        positions.clear();
        for (auto& tableMarks : marks) {
            std::fill(tableMarks.begin(), tableMarks.end(), kNoPosition);
        }
        lookup.clear();
    }

    std::uint16_t positionOf(PersistentId object) const {
        n2io::LengthType slot = n2io::kInvalidSlot;
        const std::size_t table = tables.find(object, &slot);
        if (table < marks.size()) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            return marks[table][static_cast<std::size_t>(slot)];
            N2IO_IGNORE_USELESS_CAST_POP
        }
        const auto found = lookup.find(object);
        return (found == lookup.end()) ? kNoPosition : found->second;
    }

    void add(PersistentId object) {
        // Consecutive rows usually share an object (a joint's attributes).
        if (!objects.empty() && (objects.back() == object)) {
            positions.push_back(static_cast<std::uint16_t>(objects.size() - 1ul));
            return;
        }
        n2io::LengthType slot = n2io::kInvalidSlot;
        const std::size_t table = tables.find(object, &slot);
        add(object, table, slot);
    }

    // `object` at the table position an enumeration reported, or at `tables.ids.size()` for one of no
    // tracked table: no lookup.
    void add(PersistentId object, std::size_t table, n2io::LengthType slot) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        std::uint16_t* mark = (table < marks.size()) ? &marks[table][static_cast<std::size_t>(slot)] : nullptr;
        N2IO_IGNORE_USELESS_CAST_POP
        if (mark != nullptr) {
            if (*mark != kNoPosition) {
                positions.push_back(*mark);
                return;
            }
        } else {
            const auto found = lookup.find(object);
            if (found != lookup.end()) {
                positions.push_back(found->second);
                return;
            }
        }
        const auto position = static_cast<std::uint16_t>(objects.size());
        if (mark != nullptr) {
            *mark = position;
        } else {
            lookup.emplace(object, position);
        }
        objects.push_back(object);
        positions.push_back(position);
    }
};

namespace impl {

// The chunk `chunk` over `lods` reads the controls `inputs` and writes `outputs` of `outputSpace`, every one stored on
// every evaluate.
template<typename TPort>
Result declareChunk(Ports* ports,
                    std::uint32_t chunk,
                    dna3::LODRange lods,
                    AddressSpace outputSpace,
                    ConstArrayView<TPort> inputs,
                    ConstArrayView<TPort> outputs) {
    Result declared = ports->read(chunk, AddressSpace::Control, inputs);
    if (declared) {
        declared = ports->write(chunk, outputSpace, outputs);
    }
    if (declared) {
        ChunkConfig chunkConfig{lods};
        chunkConfig.store = StorePolicy::OverwriteIfExclusive;
        declared = ports->configure(chunk, chunkConfig);
    }
    return declared;
}

}  // namespace impl

}  // namespace rl5
