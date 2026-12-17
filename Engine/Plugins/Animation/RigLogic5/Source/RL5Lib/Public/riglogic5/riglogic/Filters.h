// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/riglogic/Compilation.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"

#include <n2io/Image.h>
#include <n2io/TypeDefs.h>

namespace rl5 {

// DNA3's Required units and the compiled-metadata unit: what a host holds in memory ahead of any fetch. By unit type
// alone: it reads no context, and is asked bare.
class RL5API_TYPE InlineUnitsFilter : public n2io::ImageFilter {
public:
    RL5API_MEMBER InlineUnitsFilter();
    RL5API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    RL5API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override;
    RL5API_MEMBER n2io::UnitKeyRange keyRange() const override;
};

// The units a rig of `modules` under `config` (null: defaults) is made from at the rig's LODs `lods`, of the units `inner`
// keeps (null: every unit; it outlives this one): each fragment of `dna` at the source LODs those LODs evaluate it at,
// paired as the rig pairs them, a LOD past the rig's LOD count pairing with none: one on the rig's LOD axis at the rig's
// LOD, a member asset of `config`'s composition at the cells of its member LOD map, each held to the fragment's last LOD;
// one off the axis of a composition no rig is made under yet (its compositions table, or a descriptor its pairing reads,
// not resident) or ever (`dna` holds none such) at the rig's LODs it declares, as its own; one of an asset the composition does
// not name at none (none of its units at a chunk whose set holds a LOD). Where the source LODs `lods` evaluate a fragment at
// are those of `lods` it declares, or are none with `lods` starting at or past its number of LODs, `lods` select as given, and a
// unit at a chunk whose set states a LOD past the fragment's or the rig's number of LODs, a set the rig refuses, is kept where
// `lods` hold that LOD. Read once, here: each fragment's compiled-metadata
// unit, and where it is Ready the Metadata check of `CompiledUnits::validate`, Compiled where that unit is listed and not Ready;
// where it is Ready, a fragment's verdict holds for every module of it but one the unit does not list at its compiled format,
// lists at a block layout the rig's restore does not lay again, or whose compiled unit holds typed values the unit's flags
// state in another storage type than the rig's active one and its restore does not adapt, which stands in for no id and keeps
// none of its compiled units. A unit of a type the
// DependsOn closure of a registered module's compiled unit type holds, neither a keyed table (a type the schema declares keyed,
// its units assigning an object type's ids: kept whoever's closure names it, as a restoring create reads no source unit but the
// ids of the tables the rig assigns slots from, and a compile from source behind a refused restore reads the others, as
// GUIToRaw's mapping-set check reads guiIdTable; a unit an id table's widths are read from is not kept for them, the
// compiled-metadata unit listing that table's length) nor Required, is left out where its fragment's verdict is Compiled and
// every such module whose closure holds that type lists one unit of its compiled type at least and stands in for each id (a
// module the unit does not list stands in for none, and its compiled units are left out): where the compiled-metadata unit is
// Ready, at each id below both the number of chunks its stated sets name and its unit id span that a rig of `config` evaluates,
// by a unit of its compiled type listed there or by that unit listing the id unitless; where it is listed and not Ready, by any
// one unit of its compiled type the fragment lists, for every id. An id table the rig assigns slots from at a chunk whose stated
// set holds no LOD (read once, here, where the descriptor holds its LOD columns within its bytes) is kept whatever `lods` pair it
// with: a rig lays those tables out at its coarsest LOD. No unit of a fragment `dna` does not hold is kept. An ask reads none of
// the image but what the LOD rule reads through `context`. Beside index facts no fetch moves (the listing, hashes, Dirty flags,
// unit versions, the unit id span), what it keeps rests on the residence and bytes of two units of each fragment, the descriptor
// (dna3::units::descriptor) and the compiled-metadata unit (units::compiledMetadata), and under a composition on the compositions
// of the fragment holding it. Made while those were Ready, the compiled-metadata unit Ready or unlisted, it keeps behind any
// later fetch the units one made anew would. Made while one was listed and not Ready, it is stale behind any fetch that brings
// that unit; any filter is stale behind an unload of the compiled-metadata unit (no evict unloads the descriptor, a Required
// unit) and behind an edit of `dna`, a compact among them; a stale one is made anew. Movable, not copyable; a moved-from one is
// only destroyed or assigned. `memRes` holds its tables (null: the default resource).
class RL5API_TYPE RigUnitsFilter : public n2io::ImageFilter {
public:
    RL5API_MEMBER RigUnitsFilter(const DNA& dna,
                                 const Modules& modules,
                                 const Configuration* config,
                                 dna3::LODRange lods,
                                 UnitRepresentation representation,
                                 const n2io::ImageFilter* inner = nullptr,
                                 MemoryResource* memRes = nullptr);
    RL5API_MEMBER RigUnitsFilter(RigUnitsFilter&& other) noexcept;
    RL5API_MEMBER RigUnitsFilter& operator=(RigUnitsFilter&& other) noexcept;
    RigUnitsFilter(const RigUnitsFilter&) = delete;
    RigUnitsFilter& operator=(const RigUnitsFilter&) = delete;
    RL5API_MEMBER ~RigUnitsFilter() override;

    RL5API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    RL5API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override;

private:
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

}  // namespace rl5
