// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/riglogic/Compilation.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <dna3/Types.h>

#include <n2io/Image.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

enum class CompiledUnitCheck : std::uint8_t {
    Metadata,
    Content,
    Restore
};

// The RigLogic 5 extension over a fragment: alive, it is attached, and the fragment's own verbs (save, load, remap,
// compact, validate, introspect) type the compiled units through it. It dies before its fragment.
class RL5API_TYPE CompiledUnits {
public:
    // Null `base`: null.
    RL5API_MEMBER static CompiledUnits* create(Fragment* base, MemoryResource* memRes = nullptr);
    RL5API_MEMBER static void destroy(const CompiledUnits* instance);
    // Metadata: of each fragment whose compiled-metadata unit is Ready, that unit against this build (Build: a flag of
    // its `flags` this build does not know; each
    // module the unit lists and `modules` registers under its compiled unit type at its compiledFormat; a listed module
    // `modules` does not register is passed over, its units never restored, and nothing reports it: the compiled units of
    // one module depend on no other's, and a rig of fewer modules than the dump's restores the units of the ones it
    // registers; a registered module listed at a block layout other than the one its `ModuleMetadata::blockLayout` states
    // here is no finding, nor its storage type: a registered module whose compiled unit holds typed values in another
    // storage type than the rig's active one that its restore does not adapt has its units alone left to source), at most
    // as many modules
    // as the schema declares compiled unit types, each listed module once and each unitless id of a listed module, inside
    // the fragment's unit id span, in key order, with no unit of its type in the manifest and its type listed of the
    // fragment at no more than one unit version (else Damaged), `config` (null: defaults; Configuration: its rotation type
    // and GUI mapping), and the source units both ways (Source: the schema DependsOn
    // closure of each listed module `modules` registers not empty, else no edit would stale its unit; the list in key
    // order, each one in the manifest at its hash and not Dirty, and every unit of the fragment of a type the registered
    // modules' compiled unit types' schema DependsOn closures hold listed, a recorded one of a type no such closure holds
    // passed over). Reads that
    // unit by offset under its own bounds; fetches nothing; a unit at another unit version, or a padding member not zero, is
    // Damaged. Ok: `data` = units accepted. Restore: Metadata under `config`'s storage type and set read as stated, never
    // resolved on this machine (the target of a cook, or `resolved` of the machine that runs; an invalid `config`, or
    // `cpu.instructionSet` Any, is InvalidConfiguration), then of each unit it accepts, in fragment order, what the form
    // offers each module `modules` registers that names a compiled unit type, as a restore under `config` takes it: listed
    // at its compiled format, or unlisted with no unit of its type in the manifest (else Damaged) and none its compile
    // reads at an id a restore reads, which leaves it nothing to restore (else Source); its units holding typed values in the
    // storage type `config` states, or the other storage type's where its module adapts them (else Configuration, Build where
    // this build lacks the one the unit's flags state); a module laying blocks listed at a block layout its restore lays again at
    // `config`'s set's (`blockLayoutOf`) (else BlockLayout); and each id a restore reads (whose set a LOD of a rig of `config`
    // evaluates; under a composition not held, of a fragment off its axis, every id whose set holds a LOD) holding a unit
    // of its type or listed
    // unitless (else Source: that id compiles from source). Reads the form and the manifest; fetches nothing; makes no rig.
    // Ok: `data` = the modules, over the fragments, whose units a restore under `config` takes Adapted (laid again or
    // widened at every load): 0 alone states that every fragment whose compiled-metadata unit is Ready restores whole and
    // unadapted under `config` (a fragment with none is not read: a host that needs every fragment's form asks Metadata's
    // count of them too).
    // Content: Metadata, then each compiled unit Ready in `dna` of a registered module, of
    // a fragment whose compiled-metadata unit is Ready (a fragment with none is not compared, nor one whose unit records
    // other pruning thresholds than `config`'s, nor a module whose instruction set
    // the unit records otherwise than this rig runs it, whose block layout it records otherwise than the module's own, or
    // whose compiled unit holds typed values the unit's flags state in another storage type than the rig's active one: a
    // unit compiled for another instruction set, block layout or storage type is well formed, and this rig cannot compile
    // it again to compare; the floating point model is not compared, as no compile reads it), compared
    // byte for byte with the one a dump of the rig `RigLogic::create` makes of `dna` under `config` writes (a dump it refuses
    // is a finding of Content); its precondition is `create`'s; opt-in; a unit that dump writes at an id the image lists
    // unitless is a finding where the fragment is compared. Ok: `data` = the compiled units of a registered module left
    // uncompared (what was not checked, where Metadata's counts what was), the image's and those of that dump the image lists
    // none of, and the ids of one listed unitless by a unit recording other pruning thresholds, each once. The pass is Ok with
    // `data` 0 alone: every unit and unitless id compared and equal. Ok with `data` above 0 is NOT WHOLE: that many, which a
    // restore may still take, were not compared, and a host that needs the guarantee holds it as no pass. `memRes` holds the
    // module instances and, for Content, the rig and its dumps (null: the default resource). CompiledUnitRefused at the first
    // finding, `data` its CompilationStatus. NotResident: a compiled-metadata unit listed and not Ready; for Content also a
    // module's source unit listed and not Ready, or no rig made of `dna`.
    RL5API_MEMBER static Result validate(const DNA& dna,
                                         const Modules& modules,
                                         const Configuration* config,
                                         CompiledUnitCheck check,
                                         MemoryResource* memRes = nullptr);
    RL5API_MEMBER virtual ~CompiledUnits();

protected:
    CompiledUnits() = default;
    CompiledUnits(const CompiledUnits&) = default;
    CompiledUnits& operator=(const CompiledUnits&) = default;
};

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
// keeps (null: every unit; it outlives this one): each fragment of `dna` at the own LODs those LODs evaluate it at,
// paired as the rig pairs them, a LOD past the rig's LOD count pairing with none: one on the rig's LOD axis at the rig's
// LOD, a member asset of `config`'s composition at the cells of its member LOD map, each held to the fragment's last LOD;
// one off the axis of a composition no rig is made under yet (its compositions table, or a descriptor its pairing reads,
// not resident) or ever (`dna` holds none such) at the rig's LODs it declares, as its own; one of an asset the composition does
// not name at none (none of its units at a chunk whose set holds a LOD). Where the own LODs `lods` evaluate a fragment at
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
                                 LODRange lods,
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
