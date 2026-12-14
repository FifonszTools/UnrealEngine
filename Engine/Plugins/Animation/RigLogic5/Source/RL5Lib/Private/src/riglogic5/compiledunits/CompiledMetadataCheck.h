// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/compiledunits/SchemaClosures.h"
#include "riglogic5/riglogic/CompiledUnits.h"
#include "riglogic5/riglogic/ModuleTable.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/FixedList.h"

#include <n2io/Flags.h>
#include <n2io/Insert.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace impl {

// The modules a table runs, made under `config` and alive as long as this: what a module states of itself is read
// from a module, and its unit type list is valid while the module lives.
class CompiledModuleSet {
public:
    CompiledModuleSet(const Modules& table, const Configuration& config, MemoryResource* memRes);
    ~CompiledModuleSet();
    CompiledModuleSet(const CompiledModuleSet&) = delete;
    CompiledModuleSet& operator=(const CompiledModuleSet&) = delete;

    ConstArrayView<ModuleInstance> instances() const;

private:
    MemoryResource* memRes;
    Vector<ModuleInstance> modules;
};

// The compiled unit types the compiled units declare beside DNA3's: one place each in a module set's CompiledSources,
// and one bit each in a set of them.
using CompiledUnitTypes = UnitGraph<CompiledUnitsDelta::Units>;

// The flags this build has. A build restores units whose recorded flags it has.
format::CompiledMetadataFlags compiledMetadataFlags();

// A compiled unit in its fragment's manifest: the compiled-metadata unit, or a module's compiled unit at an id.
enum class CompiledUnitResidence : std::uint8_t {
    Unlisted,
    NotReady,
    Ready
};

// The fragment's compiled-metadata unit at id 0: `*bytes` its manifest entry's bytes where Ready, empty where Ready at
// another unit version (Damaged to the check), untouched otherwise.
CompiledUnitResidence compiledMetadataOf(const Fragment& fragment, ConstArrayView<char>* bytes);

// The residence of the unit of `compiledUnitType` at `id` in `fragment`'s manifest.
CompiledUnitResidence compiledUnitOf(const Fragment& fragment, UnitType compiledUnitType, n2io::UnitId id);

// In `*version` the unit version of `type` the file version `fileVersion` selects among TSchema's declarations; false
// where TSchema declares none at it.
template<class TSchema>
bool selectedUnitVersion(n2io::UnitType type, n2io::VersionType fileVersion, n2io::VersionType* version) {
    const n2io::impl::HighestSupportedVersion selected = n2io::impl::highestSupportedVersionOf<TSchema>(type, fileVersion);
    *version = selected.highestUnitVersion;
    return selected.found;
}

// The key of the id table `table` names in its fragment, at the unit version the file version `fileVersion` selects
// of the table's type: of type `UnitType{}` where no id table of DNA3's schema holds its object type and space, or none
// is declared at that file version.
n2io::UnitKey slotTableKeyOf(const format::CompiledSlotTable& table, n2io::VersionType fileVersion);

// The unit graph of format::CompiledUnitsSchema. A source that names its closures' members completes them, the
// costliest constants of the library to compile: what a header names of them is spelled from this graph.
using CompiledUnitsGraph = UnitGraph<format::CompiledUnitsSchema::Units>;

using CompiledUnitsClosures = ClosuresOf<CompiledUnitsGraph>;

using SourceTypes = CompiledUnitsGraph::Types;

// compiledSourceTypesOf format::CompiledUnitsSchema.
SourceTypes compiledSourceTypes(UnitType compiled);

// Whether units of `type` assign an object type's ids in the compiled units' schema or DNA3's; false where neither
// declares a unit of it.
bool compiledKeyedTable(UnitType type);

// Whether the compiled unit the schema declares of `type` holds values in the storage type of the compile that dumped
// it (a field tagged ValuesOf); false where the schema declares none of it.
bool compiledTypedValues(UnitType type);

// What a module set's compiled unit types are made from, formed by compiledSources from the closures of
// format::CompiledUnitsSchema: it depends on the modules alone. Held in place, with no allocation: formed once by the
// verb that reads it, on its stack (the filter alone keeps one, read after its constructor).
struct CompiledSources {
    // A module that names a compiled unit type: CompiledUnitsClosures' closures of that type and of its Singleton unit's,
    // where it names one, joined.
    struct Module {
        UnitType compiledUnitType;
        UnitType compiledSingletonUnitType;
        std::uint32_t numSourceTypes;
        CompiledUnitsGraph::Bits closure;

        // Whether `type` is one of the two compiled unit types the module names.
        bool names(UnitType type) const {
            return (type == compiledUnitType) ||
                   ((compiledSingletonUnitType != UnitType{}) && (type == compiledSingletonUnitType));
        }
    };

    CompiledSources();

    // Whether `type` is a source type of `sourceModule`.
    bool madeFrom(const Module& sourceModule, UnitType type) const;

    // Set by compiledSources.
    bool formed;
    // One a compiled unit type CompiledUnitTypes declares, for the first module that names it, in module order.
    FixedList<Module, CompiledUnitTypes::kNumTypes> modules;
    // The modules' source types rising, each once: the types whose units the compiled-metadata unit lists.
    SourceTypes types;
};

CompiledSources compiledSources(ConstArrayView<ModuleInstance> modules);

// The module of `modules` whose compiled unit type, or Singleton unit's, is `compiledUnitType`, the first that names it,
// as compiledSources takes it; null where none is.
const ModuleInstance* compiledModuleOf(ConstArrayView<ModuleInstance> modules, UnitType compiledUnitType);

inline Result compiledUnitRefused(CompilationStatus reason) {
    return Result{Status::CompiledUnitRefused, static_cast<std::size_t>(reason)};
}

// The verdict of checkCompiledMetadata: Ok, `view` the unit as the check read it, or CompiledUnitRefused at the first
// finding, `view` unspecified.
struct CheckedCompiledMetadata {
    Result result;
    CompiledMetadataView view;
};

// The Metadata check of `bytes`, the fragment's compiled-metadata unit, as CompiledUnits::validate states it, for a rig
// made of `modules`, whose compiledSources are `sources`.
CheckedCompiledMetadata checkCompiledMetadata(const Fragment& fragment,
                                              ConstArrayView<char> bytes,
                                              ConstArrayView<ModuleInstance> modules,
                                              const CompiledSources& sources,
                                              const Configuration& config);

// The first record of `view` at the compiled unit type and compiledFormat `stated` states, the one every reader of a
// module's record takes: a form no Metadata check accepted may list a type twice. Null where it lists none.
const format::CompiledModule* listedCompiledModule(const CompiledMetadataView& view, const ModuleMetadata& stated);

// Of `computeModule`, listed in `view`, a unit the Metadata check accepted, at its compiled unit type and
// compiledFormat: what its `validate` states of that record under `config`. Damaged where it is not listed so.
CompilationStatus listedModuleStatus(const CompiledMetadataView& view,
                                     const ComputeModule& computeModule,
                                     const Configuration& config);

// Whether a module's `validate` stating `listed` of its listing restores the units it lists: Ok or Adapted.
inline bool listingRestores(CompilationStatus listed) {
    return (listed == CompilationStatus::Ok) || (listed == CompilationStatus::Adapted);
}

// What a fragment's compiled form offers one module of a rig, in the words a unit that module compiles of it states
// (`Compilation::representation`, `Compilation::status`). Compiled: its units the manifest lists restore, the status
// Ok or Adapted. Source: each compiles from source, the status BlockLayout, Build or Configuration (its
// typed values in another storage type: ComputeModule::validate), the Metadata check's finding
// (the whole form refused), Damaged (a unit of its compiled type in a manifest whose form does not list it), Source
// (unlisted, while a compile of it reads the fragment at an id a restore reads) or Ok (nothing of it to restore).
struct ListedForm {
    UnitRepresentation representation;
    CompilationStatus status;
};

// What the form of `fragment` offers `computeModule` under `config`, its compiled-metadata unit Ready where `read` and
// then checked as `checked`: what a compile asks a restore by and what RigUnitsFilter keeps the module's compiled units by.
// A refused form states its finding only where the manifest lists a unit of the module's compiled type at an id a
// restore reads (numCompiledIdsOf). `compiles`: whether a compile of the module reads the fragment at an id a restore
// reads (compileReads).
ListedForm listedModule(const Fragment& fragment,
                        bool read,
                        const CheckedCompiledMetadata& checked,
                        const ComputeModule& computeModule,
                        const Configuration& config,
                        bool compiles);

// The LOD maps a rig made over `dna` under the composition `composition` evaluates its fragments by, paired as its boot
// pairs them (lodPairingsOf, pairingOf).
class RigLODMaps {
public:
    RigLODMaps(const DNA& dna, PersistentId composition, MemoryResource* memRes);

    // The map of a fragment of `asset` declaring `numDeclaredLODs` LODs.
    FragmentLODMap of(AssetId asset, std::uint32_t numDeclaredLODs) const;

private:
    PersistentId composition;
    std::uint32_t numLODs;
    // Whether the composition, where one is named, is held: its members and their LOD maps known.
    bool held;
    Vector<LODPairing> pairings;
};

// The ids of a fragment its compiled form is read at (numCompiledIdsOf) that a rig of `maps` evaluates (lodsOf): the
// ids its restores ask. Counted once, with the span the ids it does not evaluate lie in: `evaluates` reads the set of an
// id inside that span alone. Reads `maps`' cells: it does not outlive them.
class EvaluatedIds {
public:
    EvaluatedIds(const Fragment& fragment, const RigLODMaps& maps);
    // Under the map `lods` a rig holds of the fragment.
    EvaluatedIds(const Fragment& fragment, const FragmentLODMap& lods);

    const Fragment& fragment() const {
        return *evaluatedFragment;
    }

    // The stated sets of the fragment.
    const dna3::LODSets& sets() const {
        return lodSets;
    }

    const FragmentLODMap& lodMap() const {
        return lods;
    }

    // numCompiledIdsOf the fragment.
    std::uint32_t numIds() const {
        return numCompiledIds;
    }

    std::uint32_t numEvaluated() const {
        return numEvaluatedIds;
    }

    bool evaluates(n2io::UnitId id) const {
        return (id < numCompiledIds) &&
               ((id < firstUnevaluated) || (id > lastUnevaluated) || (lodsOf(lods, setAt(lodSets, id)) != 0u));
    }

private:
    const Fragment* evaluatedFragment;
    dna3::LODSets lodSets;
    FragmentLODMap lods;
    std::uint32_t numCompiledIds;
    std::uint32_t numEvaluatedIds;
    // The first and last id not evaluated, the first past the last where every id is.
    n2io::UnitId firstUnevaluated;
    n2io::UnitId lastUnevaluated;
};

// The Restore check of the fragment of `ids`, whose form the Metadata check accepted as `checked`, for a rig made of
// `modules` and the Configuration `stated` read as stated, evaluating `ids`, as CompiledUnits::validate states it; Ok:
// `data` = the modules whose form it takes Adapted.
Result checkRestoredWhole(const CheckedCompiledMetadata& checked,
                          ConstArrayView<ModuleInstance> modules,
                          const Configuration& stated,
                          const EvaluatedIds& ids);

// Whether `view`, a unit the Metadata check accepted, lists `id` among the unitless ids of `compiledUnitType`.
bool listsUnitless(const CompiledMetadataView& view, UnitType compiledUnitType, n2io::UnitId id);

// The slot table `view`, a unit the Metadata check accepted, lists of `objectType` in `space` at `unitId`; null where it
// lists none.
const format::CompiledSlotTable* listedSlotTable(const CompiledMetadataView& view,
                                                 n2io::UnitId unitId,
                                                 n2io::ObjectType objectType,
                                                 AddressSpace space);

// The ids a fragment's compiled form is dumped at and read at: below both the `numChunks` its stated sets name and its
// unit id span. A dump asks it of the image the Restore check reads: its compiled units inserted and the stale ones evicted.
std::uint32_t numCompiledIdsOf(std::size_t numChunks, const Fragment& fragment);

// Whether a compile of a module compiling from `unitTypes` (its ModuleMetadata::unitTypes) reads the fragment of `ids` at
// an id a restore reads: the fragment lists a unit of one of those types, at any unit version, at an id `ids` evaluates.
// A rig compiles no unit at an id none of its LODs evaluates, and so restores none there.
bool compileReads(const EvaluatedIds& ids, ConstArrayView<UnitType> unitTypes);

// Of `compiledUnitType` at the ids of the fragment of `ids` below `ids.numIds()`: `lists`, the index lists a unit at one (the
// Metadata check's reading of it); `whole`, each id `ids` evaluates holds a unit or is listed unitless in `view` (null: none is).
struct CompiledIdCoverage {
    bool lists;
    bool whole;
};

// Read from the index entries of the type and the unitless ids, with no lookup an entry: a unit or a unitless id at an id
// `ids` does not evaluate counts for nothing, a unit at a forged high id costs its entry alone, and a type the index lists
// of the fragment at two unit versions, a version twin no dump writes, holds no id; another fragment's entries count for
// nothing. `view`, where given, passed the Metadata check: its unitless ids are ordered and at no id the index lists a
// unit at, so the two numbers add.
CompiledIdCoverage compiledIdCoverage(const CompiledMetadataView* view, UnitType compiledUnitType, const EvaluatedIds& ids);

}  // namespace impl

}  // namespace rl5
