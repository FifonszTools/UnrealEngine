// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The object queries: which objects of a kind are active or defined and
// where they sit, which stored references name one object, and which
// controls a delta group spans. Every query reads the fragment through
// its declared tables and reference columns, allocation-free where it
// takes no memory resource, hands each finding to an enumerator in table
// order and answers a Result; the units a walk evaluates are its subject,
// and an enumerator returning false stops the delivery (Cancelled).
// Editing the fragment or evicting a unit of it from a visit of an
// enumerator of this header, whichever query hands it the findings (those
// of dna3algo/Characterization.h too), is a defect: a structural edit or
// an eviction moves what the walk holds, and a value written may be read
// again by the delivery. A walk
// over the keyed tables
// (activeObjects, definedObjects, inactiveObjects) that meets a diverged
// one refuses with ValidationFailed: the objects up to and of that table
// are delivered and counted, none behind it; a loaded unit no attached
// schema declares is passed by. The keyed units of a fragment are the units of a type the base schema
// declares with a keyed table and those of a type it does not declare, any
// of which may be an extension's table. An object is stored once and its
// activity is the LODs its unit is active at (`lodsOf`).

#include "dna3algo/Defs.h"
#include "dna3algo/Types.h"

#include <dna3/DNA.h>
#include <dna3/Introspect.h>

#include <n2io/Introspect.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>
#include <n2io/Unit.h>

#include <arrayview/ArrayView.h>

#include <cstddef>
#include <cstdint>

namespace dna3algo {

// A table position: the unit holding the table and the index within it -
// a keyed table's slot, the index every column declared parallel to the
// key shares (a column may be authored SHORT: bound-check before reading),
// or a delta block's index in its unit's table. Rig-global singleton
// tables sit at unit 0.
struct ObjectSlot {
    n2io::UnitId unit;
    n2io::LengthType slot;
};

// One object per visit - its id and the position that assigned it; a
// consumer reads what it needs of the two. Return false to stop the walk.
class DNA3ALGO_API_TYPE ObjectEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~ObjectEnumerator();

    virtual bool visit(n2io::PersistentId id, const ObjectSlot& at) = 0;
};

// One range of the LODs a unit is active at per visit, both ends inclusive.
// Return false to stop.
class DNA3ALGO_API_TYPE LODRangeEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~LODRangeEnumerator();

    virtual bool visit(const dna3::LODRange& range) = 0;
};

// Hands `enumerator` the ranges of the LODs a unit of the key `unit` is
// active at in `fragment` - whether the fragment holds it or not - the
// activity every query and check of this library derives from placement: a
// Singleton unit is active at every LOD, the one range [0, 0xFFFFFFFF]; a
// Partitioned unit's id is a chunk and it is active at the set the
// fragment's descriptor states for it (dna3::LODSets): the chunk's span but
// its gaps, the ranges between them ascending. A chunk past `lodSpans`
// states no LOD, so no Partitioned unit of a fragment stating no set is
// active anywhere. An attached extension's unit is read as its schema declares
// it.
// NullArgument for a null `enumerator`; UnknownUnit for a type no schema of
// the fragment declares; Incomplete while the descriptor is held and not
// loaded, a Singleton unit answered; ValidationFailed, a Singleton unit
// answered, where the unit's chunk's gaps cannot be read - a gap column
// shorter than `lodSpans` or empty beside the other, or the chunk's gaps
// not inside the pool, more than dna3::kMaxNumLODs or no canonical list
// (reversed, out of order, touching, not strictly inside the span); a walk of this
// library gives that verdict where any chunk's cannot.
// Refusals deliver nothing; `data` counts the ranges
// delivered, the one that stopped the walk (Cancelled) included.
// Allocation-free. unit.version is not consulted: a unit type is active at
// the same LODs at every version it declares, so a version twin answers alike.
// Each call resolves the fragment's descriptor: ask once per unit and keep
// the ranges handed.
DNA3ALGO_API Result lodsOf(const dna3::Fragment& fragment, n2io::UnitKey unit, LODRangeEnumerator* enumerator);

// Whether lodsOf hands a range holding `lod` for the unit of the key
// `unit` in `fragment`; false wherever lodsOf refuses, a chunk whose gaps
// are no canonical list (validate's LODSetInvalid) included, so the two
// agree on every fragment, validated or not. A caller asking one unit at
// many LODs keeps lodsOf's ranges.
DNA3ALGO_API bool activeAt(const dna3::Fragment& fragment, n2io::UnitKey unit, std::uint32_t lod);

// Hands `enumerator` every object of `type` the format declares ACTIVE at
// `lod`, no claim about what an evaluator runs, with its position, in
// table order: unit ascending, slot ascending (the order DNA3 breaks the
// ML evaluation-order ties by). Only the loaded units that may be active at
// `lod` are read: the singletons and the Partitioned units whose chunk's set
// holds `lod`. Null id slots are never reported. The walk's subject is
// every unit of the type's tables that LOD `lod` evaluates (lodsOf) -
// Incomplete when one is unfetched (the walk covered the loaded units
// alone); a fragment stating no set evaluates the singletons alone.
// Incomplete, nothing delivered, while the descriptor is held
// and not loaded, and ValidationFailed, nothing delivered, where the
// fragment's LOD sets cannot be read (lodsOf), each where a table of
// the kind is Partitioned (or the kind is placed in none). A kind the schema
// places in no table (an extension's) is walked through every keyed table
// of the fragment: image order, the verdict taken over the keyed units
// the LOD evaluates, a cold unit 0 of a type the base schema does not
// declare among them at every LOD (it may be a singleton's).
DNA3ALGO_API Result activeObjects(const dna3::Fragment& fragment,
                                  n2io::ObjectType type,
                                  std::uint32_t lod,
                                  ObjectEnumerator* enumerator);

// Hands `enumerator` every non-null object of `type` over every loaded
// unit, a chunk stating no LOD included, with its position, in table order
// (unit ascending, slot ascending). An id defined twice is reported twice
// - validation owns DuplicateDefinition. The caller sorts by ordinal for
// the DNA-format fallback order. Every unit of the type's tables is the
// walk's subject; a kind the schema places in no table is walked through
// every keyed table of the fragment, the keyed units its subject.
DNA3ALGO_API Result definedObjects(const dna3::Fragment& fragment, n2io::ObjectType type, ObjectEnumerator* enumerator);

// Hands `enumerator` every non-null object of the fragment, of every
// kind, that is active at NONE of `lods`, with its position: what the format
// declares inactive at every LOD of `lods`, no claim about what an evaluator
// runs. An id defined once is delivered here or by activeObjects at some
// LOD of `lods`, never by both - each definition of an id defined twice is
// read at its own unit - so a singleton table's object never is, and a
// Partitioned table's is when its chunk's set holds no LOD of `lods`: one
// in a chunk stating no LOD, every one of a fragment stating no set, always.
// The sets are read as stored, a range reaching past numLODs included.
// Incomplete while the descriptor is held and not loaded;
// ValidationFailed, nothing delivered, where the fragment's LOD sets
// cannot be read (lodsOf). An
// empty `lods` refuses with InvalidConfig, nothing delivered - it would
// name every object - behind NullArgument for a null `enumerator`. Table
// by table in image order, an attached extension's tables behind every
// base table, unit ascending, slot ascending. The keyed units are the
// walk's subject, Incomplete when one is unfetched.
DNA3ALGO_API Result inactiveObjects(const dna3::Fragment& fragment,
                                    av::ConstArrayView<std::uint32_t> lods,
                                    ObjectEnumerator* enumerator);

// Hands `enumerator` the ordered column set of delta group `group`: the
// join of its blocks - the loaded delta-block units walked in the order
// dna3algo::coarser gives their chunks' sets (lodsOf), a chunk stating no
// LOD last - each non-null control delivered once, with the position of
// the first block that lists it (its unit, the block's index in that
// unit's table). A group with no block loaded joins
// nothing; a null control cell is no member and is never reported. Every
// delta-block unit at the schema's version is the walk's subject.
// Incomplete, delivering nothing, while the descriptor is held and not
// loaded; ValidationFailed, delivering nothing, where the fragment's LOD
// sets cannot be read (lodsOf). A null group joins nothing and is
// answered ahead of the descriptor: Ok, or Incomplete where a delta-block
// unit is unfetched, whatever the descriptor holds.
DNA3ALGO_API Result deltaGroupControls(const dna3::Fragment& fragment, n2io::PersistentId group, ObjectEnumerator* enumerator);

// One control per visit, with the PSD definition it derives. Return false
// to stop the walk.
class DNA3ALGO_API_TYPE PSDDefinitionEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~PSDDefinitionEnumerator();

    virtual bool visit(n2io::PersistentId control, n2io::PersistentId definition) = 0;
};

// Every control that drives a PSD corrective, one visit a control with the
// definition it derives, in the phase table's order, whatever table holds
// the control. A control is read at the phase holding an id whose
// drivingControlIds cell names it; that phase, a Split's source chain followed to its end, is the
// corrective of the first triplet holding it, whose definition the control
// derives. A control is passed by where its chain breaks (a Split with no
// input, a source the phase table does not key, a cycle) or ends at a
// phase no triplet holds as corrective. Checked before anything is
// delivered: NullArgument for a null `enumerator`, Incomplete and
// ValidationFailed as psdLayers'. Then Cancelled when the enumerator stops
// the delivery, else Ok; `data` the pairs delivered. Reads this fragment's
// phase, expression and definition tables alone. Allocates on `memRes`
// (nullptr = the pma default) the phase graph psdLayers' walk reads, freed
// before the call returns; besides the graph, a pass over the phase table
// and each Split chain walked once.
DNA3ALGO_API Result psdDefinitions(const dna3::Fragment& fragment,
                                   PSDDefinitionEnumerator* enumerator,
                                   dna3::MemoryResource* memRes = nullptr);

// The nesting layer of the first PSD triplet holding `correctivePhase` as
// its corrective; the target is matched by id, where an input stands for a
// triplet only through a corrective the phase table keys. Ok with the
// layer in `data`; InvalidTarget when no triplet holds `correctivePhase`
// (null included); CorrectiveChainBroken; ValidationFailed when the phase
// or the definition table's or the expression lists' stated length is
// past what this build addresses; Incomplete, nothing checked, while the phase, the expression
// or the definition table is held unfetched. Reads this fragment's phase,
// expression and definition tables alone.
// Unlike the queries that take no memory resource it allocates: `memRes`
// (nullptr = the pma default) backs memory freed before the call
// returns: a bounded number of entries per phase and per distinct base
// input of each complex phase, one per complex phase each complex phase
// the walk reaches contains through no other it contains, and, for each
// complex phase on the walk's path at once, one per complex phase listed
// or so contained below it - over nested input sets up to a quadratic
// count of complex phases. Its search for the triplet is a scan of the
// definitions and of the lists' entries; for a phase no definition states
// as its corrective, at each place ahead of its last in an expression list
// of two phases or more holding it, a scan of the definitions, and where a
// definition states the phase there as its corrective, a scan of that list
// and a pass over the lists - P such places cost P x (definitions + the
// list's length + the lists' entries), on a fragment that passed validate
// too: no finding bounds it. A call that reaches the
// walk passes over both tables, steps every offset NumPSDStepsByPosition
// counts - N definitions stating phase 0 of one L-phase list, N x (L -
// 1), held to kMaxNumPSDStepsByPosition only on a fragment that passed
// validate - and, for each complex phase the walk reaches, passes over
// the complex phases whose rarest base input it holds, searching its base
// inputs for those of the shorter ones, and over those contained in each
// it keeps; asked of M correctives it builds M walks, psdLayers one: a
// caller wanting every layer calls psdLayers.
DNA3ALGO_API Result psdLayerOf(const dna3::Fragment& fragment,
                               n2io::PersistentId correctivePhase,
                               dna3::MemoryResource* memRes = nullptr);

// One PSD definition per visit, with its layer. Return false to stop the
// walk.
class DNA3ALGO_API_TYPE PSDLayerEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~PSDLayerEnumerator();

    virtual bool visit(n2io::PersistentId definition, std::uint32_t layer) = 0;
};

// Every PSD definition with the nesting layer of its stated triplet, read
// as psdLayerOf reads a triplet's complex phase, in table order, a slot
// holding no id passed by; the layer of a triplet by position is
// psdLayerOf's alone. Checked before anything is delivered: NullArgument for a null
// `enumerator`, Incomplete and ValidationFailed as psdLayerOf's,
// CorrectiveChainBroken when any definition has no layer. Then Cancelled
// when the enumerator stops the delivery, else Ok; `data` the definitions
// delivered. Allocates and steps as one psdLayerOf call's walk does, once
// for all the definitions.
DNA3ALGO_API Result psdLayers(const dna3::Fragment& fragment,
                              PSDLayerEnumerator* enumerator,
                              dna3::MemoryResource* memRes = nullptr);

// The position of the keyed-table entry that assigned `id`, searched over
// every loaded unit, a chunk stating no LOD included; slot == n2io::kInvalidSlot
// when `id` is undefined here - null, of another fragment, an unassigned
// ordinal, a tombstoned slot or an unfetched unit's - and when the search
// ended at a diverged keyed table ahead of the id's own: one of its kind,
// or any table for a kind the schema places in none. The slot carries no
// verdict. The `units` overload searches those units only, in table order
// (unit ascending) whatever the order of the list, and reports the first
// that holds the id. Cost: the kind's unit list (one IndexTable pass) and
// one key lookup per loaded unit of it; the `units` overload one lookup per
// listed unit.
DNA3ALGO_API ObjectSlot objectSlot(const dna3::Fragment& fragment, n2io::PersistentId id);
DNA3ALGO_API ObjectSlot objectSlot(const dna3::Fragment& fragment, n2io::PersistentId id, av::ConstArrayView<n2io::UnitId> units);

// One stored reference to the queried object - a cell of a declared
// reference column, as the engine attributes it. `owner` is the referring
// entry's object: a keyed entry's own id for its key-parallel columns and
// inner lists, the object an auxiliary row is attributed to (its anchor
// group's OwnerRef cell) for the row's other columns, null for an entry
// with neither (an OwnerRef cell itself, a pool element). `unit` is the
// type of the unit holding the cell; `metadata` is the column - its field,
// unit id, declared RefFlags and target kind, and the cell's path - valid
// for the visit alone; `subscripts` are the cell's report coordinates,
// projected from that path.
struct Referrer {
    const dna3::Fragment* fragment;
    n2io::PersistentId owner;
    n2io::UnitType unit;
    const n2io::ReferenceMetadata* metadata;
    dna3::PathSubscripts subscripts;
};

// One reference per visit, valid for the visit alone. Return false to stop
// the walk.
class DNA3ALGO_API_TYPE ReferrerEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~ReferrerEnumerator();

    virtual bool visit(const Referrer& referrer) = 0;
};

// Hands `enumerator` every stored reference to `id` over every loaded unit
// of the fragment, in walk order (unit by unit, column by column, cell by
// cell). A null cell names nothing and is never reported. A SelfEdgeIsRoot
// column's self-reference (a root joint's parentIds cell) is a root mark,
// not a reference, and is not reported either - `id`'s own included; a
// cell of `id`'s own entry naming `id` on any other column is a referrer
// like any other (owner == id). Every other declared reference is
// reported with its flags - the OwnerRef cell of a record or auxiliary
// row `id` owns, the OwnedList cell of the owner listing `id`, a Pairing
// peer, an AllowUnresolved placeholder - so the caller reads what the
// reference means before acting on it. Every unit of the fragment is the
// walk's subject: an unfetched one may hold references this walk cannot
// see. An attached extension's units are walked after the base schema's,
// their references reported with the extension's declared facts; a
// resident unit no schema declares is passed by, as a read walk passes a
// foreign unit. A null `id` reports nothing and carries the residency
// verdict alone.
DNA3ALGO_API Result referrers(const dna3::Fragment& fragment, n2io::PersistentId id, ReferrerEnumerator* enumerator);

// The same over every loaded fragment of `dna`, in load order - a
// reference crosses fragments (a part listing another fragment's joints),
// so `id` need not be defined in the fragment holding the referrer, nor in
// any loaded one. A stop ends the walk across the remaining fragments;
// Incomplete is checked over every fragment.
DNA3ALGO_API Result referrers(const dna3::DNA& dna, n2io::PersistentId id, ReferrerEnumerator* enumerator);

}  // namespace dna3algo
