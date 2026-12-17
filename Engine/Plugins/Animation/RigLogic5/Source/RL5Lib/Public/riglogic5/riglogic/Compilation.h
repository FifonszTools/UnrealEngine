// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/Defs.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

enum class UnitRepresentation : std::uint8_t {
    Compiled,
    Source
};

enum class CompilationStatus : std::uint8_t {
    Ok,
    Build,
    Configuration,
    BlockLayout,
    Source,
    Damaged,
    Content,
    Adapted
};

// The enumerator's spelling, "Unknown" for a value outside the enumeration: a view of a literal, valid for the
// program's life, whose bytes end in a zero.
RL5API StringView compilationStatusName(CompilationStatus status);

// Identity of one module's unit of one (fragment, chunk) in a rig: what `RigLogic::reserve` is handed and
// `RigLogic::retire` drops. `unitId` is the id of the DNA3 units compiled, a chunk of the fragment: a step of the
// rig's LOD k names a compilation whose chunk's stated set holds the fragment's source LOD there, whatever its id; a
// chunk whose set has a gap at that LOD has no step there. `unitType` is the one the unit's module is registered under
// (`Modules::add`), not that of a DNA3 unit the module reads beside it. A module's Singleton unit of a fragment is named as
// the fragment's image names its compiled unit: `unitType` the module's `ModuleMetadata::compiledSingletonUnitType`,
// `unitId` 0; it holds what the module's compiles read of the fragment's DNA3 Singleton units
// (`ModuleMetadata::singletonUnitTypes`), the same at every LOD, declares no chunk and stands, for the plans, at every LOD
// the fragment declares.
struct CompilationId {
    AssetId assetId;
    FragmentId fragmentId;
    UnitId unitId;
    UnitType unitType;
};

inline bool operator==(CompilationId a, CompilationId b) {
    return a.assetId == b.assetId && a.fragmentId == b.fragmentId && a.unitId == b.unitId && a.unitType == b.unitType;
}

inline bool operator!=(CompilationId a, CompilationId b) {
    return !(a == b);
}

// What one `RigLogic::reserve` fills: the ids it was handed and the one picture of the rig's slot tables their
// compiles read - every address space's object-to-slot map and the slot bases of every reserved (fragment, LOD) - so a worker
// reads nothing a verb changes. Const while the units compile; the next reserve into it replaces both. Used with the rig whose
// `reserve` filled it alone and within that rig's lifetime: with another rig, one created after it ended included, it is a
// caller's defect the library does not detect, as it knows that rig by an address a later rig may take; the StaleReservation the
// verbs answer for what they tell apart by value is a help, not this rule.
class RL5API_TYPE Reservation {
private:
    explicit Reservation(MemoryResource* memRes);

public:
    RL5API_MEMBER ~Reservation();
    RL5API_MEMBER static Reservation* create(MemoryResource* memRes = nullptr);
    // Of a reservation open on a rig (`RigLogic::discard`), discards it there first, on discard's thread and terms; the
    // rig's end with one still open on it trips a guard in a Debug build. Of any other, on any thread.
    RL5API_MEMBER static void destroy(const Reservation* instance);

    RL5API_MEMBER ConstArrayView<CompilationId> ids() const;

private:
    friend class RigLogic;
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

// The units of the ids of one `RigLogic::compile` call, each one module's unit of a (fragment, LOD), their compile in
// flight: created empty by the caller, filled by `compile`, one entry an id of the call in the call's order, emptied by
// `RigLogic::amend` into a plan, reusable: one per compiling thread is reused for every arrival. The units `compile` makes live
// on the compilation's resource and are destroyed through their rig's modules. Holding a compile answered Ok, with a unit or
// none, it is amended by that rig alone and within its lifetime: by another rig, one created after it ended included, it is
// a caller's defect the library does not detect; the StaleReservation `amend` answers for what it tells apart by value is a
// help, not this rule.
class RL5API_TYPE Compilation {
private:
    explicit Compilation(MemoryResource* memRes);

public:
    RL5API_MEMBER ~Compilation();
    // An integrator's `memRes` must honour the alignment it is asked for (the units' tables are cache-line aligned);
    // null means the library's own aligned resource.
    RL5API_MEMBER static Compilation* create(MemoryResource* memRes = nullptr);
    RL5API_MEMBER static void destroy(const Compilation* instance);

    // The number of ids of the call that filled it, zero for an empty compilation.
    RL5API_MEMBER std::size_t length() const;
    // The id at `entry`, the call's order; the null id at and past `length()`.
    RL5API_MEMBER CompilationId id(std::size_t entry) const;
    // What the compile answered for the id at `entry`: the Result a call of that id alone answers. Ok at and past
    // `length()`.
    RL5API_MEMBER Result result(std::size_t entry) const;
    // How the compile made the unit of the id at `entry`: Compiled, restored from the fragment's compiled unit; Source,
    // compiled from source. Source at and past `length()`, and for an id whose compile asked a module and did not
    // answer Ok.
    RL5API_MEMBER UnitRepresentation representation(std::size_t entry) const;
    // Of the id at `entry`, its compile answering Ok: Adapted where it restored a unit from a listing its module's
    // `validate` states Adapted (laid at another block layout or stored in another storage type than the rig's, laid
    // again or widened by the restore); Ok where it restored one laid and stored as the rig's own compile lays it, and where it
    // compiled from source with no compiled unit refused (the manifest lists none at its id, or lists one not Ready under a form
    // that stands and a module whose restores the rig refuses not: the host did not fetch it); else why it compiled from source a
    // unit whose compiled unit the manifest lists, Ready or not: the finding of the Metadata check of `CompiledUnits::validate`
    // that refused the whole form; BlockLayout, its module listed at a block layout its restore does not lay again;
    // Configuration, its module's compiled unit holding typed values in another storage type than the rig's active one (Build
    // where this build lacks the one the form states); Damaged, its module not listed at its compiled format, or a restore the
    // module or the rig refused, or a compile `force`d from source. Of an id whose compile answered NotResident: that status
    // where the compiled unit is Ready, and the compile waits for its module's source: the host fetches under the Source
    // representation, which brings it; a fetch under the Compiled representation never does; Ok for any other wait. Ok at and
    // past `length()`, and for an id whose compile from source was refused, but Damaged for a chunk refused over its
    // module's restored Singleton unit, which lacks what the chunk names (`ComputeModule::compile`).
    RL5API_MEMBER CompilationStatus status(std::size_t entry) const;
    // Every compile into this compilation, for its life and whatever `RigLogic::amend` empties, compiles the unit `id` names
    // from source, its compiled unit refused (Damaged where the manifest lists it under a form that stands); an id a compile
    // is not handed is untouched. A second call of one id changes nothing. A chunk stated Damaged over its module's restored
    // Singleton unit (`status`) is answered by forcing that Singleton unit's id and naming it, reserved, in the next call
    // beside the chunk: a chunk compiled over that restored unit while this compilation forces it waits (NotResident, status
    // Ok) for its compile from source, and that compile's refusal is final.
    RL5API_MEMBER void force(CompilationId id);

private:
    friend class RigLogic;
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

}  // namespace rl5

namespace pma {

template<>
struct DefaultInstanceCreator<rl5::Reservation> {
    using type = FactoryCreate<rl5::Reservation>;
};

template<>
struct DefaultInstanceDestroyer<rl5::Reservation> {
    using type = FactoryDestroy<rl5::Reservation>;
};

template<>
struct DefaultInstanceCreator<rl5::Compilation> {
    using type = FactoryCreate<rl5::Compilation>;
};

template<>
struct DefaultInstanceDestroyer<rl5::Compilation> {
    using type = FactoryDestroy<rl5::Compilation>;
};

}  // namespace pma
