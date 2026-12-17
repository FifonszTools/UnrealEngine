// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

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

}  // namespace rl5
