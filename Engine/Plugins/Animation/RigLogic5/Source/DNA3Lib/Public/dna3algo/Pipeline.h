// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The operations pipeline - explicit pass sequencing with transactional
// refusal semantics. The subject rule:
//
//   Operations live as free functions (whole-fragment, fixed semantics -
//   coordinate/unit conversion, validate, compact). The pipeline owns
//   WHICH OBJECTS (one configured Select pass per set of objects) and WHEN
//   (explicit ordering, one transaction). The object consumers (Remove,
//   Reparent) act on the run's selection and empty it - what they act on
//   IS the selection, never a parameter (Reparent's parent is a
//   destination), and the next Select starts from nothing; the remaining
//   passes are gates or thin wrappers that sequence a free
//   function under the run's policy (Compact, ConvertCoordinateSystem,
//   ConvertMeasures, TransformRig) - the wrapper buys an in-place operation
//   the refusal-mutates-nothing guarantee.
//
// Contracts every pass honors:
//   - Constructor = configuration: immutable, declarative, known at
//     pipeline-build time, MemoryResource-backed. Constructors NEVER see a
//     fragment - a pass reading the fragment at construction smuggles data
//     into config and breaks the verify/preview guarantees.
//   - Context = data: fragment, selection, analyses flow in PassContext.
//     A selection-independent pass reads neither the members nor the
//     components; a consumer honours a component selection or refuses it
//     with InvalidConfig before any edit - no pass ignores it.
//   - Refusal mutates nothing: under the default Transactional run policy
//     the passes run on a scratch copy that swaps in only on success.
//     Nothing that run calls - a pass, a predicate, a sink's callback -
//     writes or reopens the original: it is handed the scratch alone. Under
//     InPlace the passes hold the caller's own fragments, the context's
//     reference and the DNA's views of them among what they hold: a
//     predicate or a sink's callback detaches no member of the run's DNA, to
//     end it or to attach it elsewhere.
//   - A reference walk that did not complete fails the pass with
//     CommitFailed. The graph a Select consults and Remove's closure are
//     checked before any edit (so is an excluded record's InvalidConfig);
//     Remove's nulling walk is checked after the re-link and the nulls it
//     wrote - under Transactional the scratch is discarded, under InPlace
//     the fragment holds those edits and the ChangeRecords report them.
//   - A table read fails the pass before any edit: the read of the object
//     index a Select's type, invert, unreferencedBy, dependents or bare
//     refiner and Remove's closure consult, and of the names where reads.
//     A read answering dna3::Status::CorruptUnit fails the
//     pass with ValidationFailed and ends its reads; one that skipped a
//     unit (dna3::Status::UnitNotResident) ends none and fails the pass
//     with CommitFailed, nothing of it cached: a partly resident
//     fragment's resident objects are never taken for the whole.
//     ValidationFailed outranks that CommitFailed, whichever fragment of
//     the run's scope holds the skipped unit, and an incomplete reference
//     walk's; a where predicate's Refuse checked ahead of the CorruptUnit,
//     or beside a skipped unit, stands as PredicateRefused. A table that
//     read hands out whole is not refused by this rule, whatever other
//     column of it stands off its key.
//   - A fragment whose backing is not Mutable that holds a unit not loaded
//     fails a pass that edits - a Remove of components, Reparent,
//     PruneDeltas, the conversions - with CommitFailed, ahead of the pass's
//     reads of its stores and of the question whether the edit reaches it,
//     wherever the fragment stands in the DNA: its resident entries are not
//     the whole either. A Remove of whole objects answers for it through
//     its closure's reads, by the rule above.
//   - Universe rule: the run target's LOADED fragments ARE the resolvable
//     universe. run(DNA*) resolves references and reachability across
//     every loaded fragment; run(Fragment*) treats that one fragment as
//     the whole universe, sound only when it IS the entire DNA - on one
//     fragment of a split asset, "unreferenced" and closure claims are
//     local approximations (validate at DNA scope to catch what they miss).

#include "dna3algo/CoordinateSystem.h"
#include "dna3algo/Defs.h"
#include "dna3algo/Measures.h"
#include "dna3algo/Selection.h"
#include "dna3algo/TransformRig.h"
#include "dna3algo/Types.h"
#include "dna3algo/Validation.h"

#include <dna3/types/Aliases.h>

#include <n2io/PersistentId.h>

#include <pma/PolyAllocator.h>

#include <cstdint>
#include <utility>

namespace dna3 {

class Fragment;
class DNA;

}  // namespace dna3

namespace dna3algo {

// What a pipeline change did, streamed through DiagnosticSink (the
// change-reporting counterpart of validation's Issue).
// Remove itself reports, in this order and all under the pass name
// "Remove": one DerivedUnitsEvicted a fragment it evicted from, then
// JointsRelinked, ReferencesNulled, RecordsErased, ObjectsRemoved (a step
// that changed nothing reports none); the Refused record is the
// pipeline's.
enum class ChangeType : std::uint8_t {
    ObjectsRemoved,       // count = keyed entries removed - the selection's own
                          // and the owned records it closed over (object = last
                          // removed id)
    RecordsErased,        // count = entries erased with a selected object: keyless
                          // records and auxiliary rows attributed to it, OwnedList
                          // entries and ErasedWithTarget rows and list elements
                          // naming it; under a component selection, the selected
                          // joints' rows erased
    ReferencesNulled,     // count = references nulled
    JointsRelinked,       // count = joint parent links rewritten (a link already
                          // at its target is not counted); object = Reparent's
                          // target parent (a selected target's own link becomes
                          // a self-link, a root), null under Remove, where each
                          // child took its nearest unselected ancestor
    Compacted,            // count = bytes reclaimed
    DeltaRowsErased,      // count = (jointId, attribute) rows erased from
                          // delta blocks, over every unit; object null
    DeltaColumnsErased,   // count = control columns erased from delta
                          // blocks, one per block and control; object null
    TargetDeltasErased,   // count = (vertex index, delta) entries erased
                          // from blend shape target records, over every
                          // unit; object null
    ValuesConverted,      // count = conversions applied, one per converted
                          // axis per fragment (a no-op axis counts none), or
                          // the fragments a TransformRig moved; object null
    BytesChanged,         // preview: count = differing/added/removed bytes
    Refused,              // a pass (or its verify) refused; `status` carries why
    DerivedUnitsEvicted,  // count = n2io::flags::Derived units Remove evicted
                          // from the record's fragment ahead of its first
                          // edit; object null
};

// `status` is the refusal on a Refused record, the refusing status on a
// record a refused pass still reports for the edits it made (Remove's
// nulling under CommitFailed, its sweep under ResizeFailed), Ok otherwise;
// `assetId` / `fragmentId` identify the fragment for per-fragment records
// under DNA scope (zero on aggregate and Fragment-scope records).
struct ChangeRecord {
    const char* pass;
    ChangeType type;
    n2io::PersistentId object;
    n2io::SizeType count;
    Status status;
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;
};

// One sink takes both Issue reports (the IssueSink base) and pipeline
// change reporting. Either report returning false stops the walk that
// produced it; under a Pipeline run or preview the answer governs delivery
// alone: no later Issue or ChangeRecord of the run reaches the sink, while
// every walk the passes make (a ValidateGate's included) runs to completion
// and the Result is the one an unstopped sink would see - a stop cancels
// diagnostics, never an edit or a verdict.
class DNA3ALGO_API_TYPE DiagnosticSink : public IssueSink {
public:
    DNA3ALGO_API_MEMBER ~DiagnosticSink() override;

    using IssueSink::report;
    virtual bool report(const ChangeRecord& change) = 0;
};

// Ready-made sink: retains every Issue and ChangeRecord, never stops a
// walk. Storage rides the given MemoryResource; the views stay valid until
// the next report or clear().
class DNA3ALGO_API_TYPE Diagnostics : public DiagnosticSink {
public:
    DNA3ALGO_API_MEMBER explicit Diagnostics(dna3::MemoryResource* memRes = nullptr);
    DNA3ALGO_API_MEMBER ~Diagnostics() override;
    Diagnostics(const Diagnostics&) = delete;
    Diagnostics& operator=(const Diagnostics&) = delete;

    DNA3ALGO_API_MEMBER bool report(const Issue& issue) override;
    DNA3ALGO_API_MEMBER bool report(const ChangeRecord& change) override;

    DNA3ALGO_API_MEMBER av::ConstArrayView<Issue> issues() const;
    DNA3ALGO_API_MEMBER av::ConstArrayView<ChangeRecord> changes() const;
    DNA3ALGO_API_MEMBER std::uint32_t numErrors() const;
    DNA3ALGO_API_MEMBER std::uint32_t numWarnings() const;
    DNA3ALGO_API_MEMBER void clear();

private:
    struct Impl;
    dna3::ScopedPtr<Impl, dna3::PolyAllocatorDestroy<Impl>> pImpl;
};

// Lazily computed, cached analyses over the fragment(s) under a run: the
// defined-object index and the identity-to-identity reference graph.
// Library passes reach them through an internal access seam; a custom Pass
// sees only invalidate(). Invalidation is conservative: ANY mutation
// stales ALL analyses - mutating passes call invalidate().
class DNA3ALGO_API_TYPE AnalysisCache {
public:
    DNA3ALGO_API_MEMBER explicit AnalysisCache(dna3::MemoryResource* memRes = nullptr);
    DNA3ALGO_API_MEMBER ~AnalysisCache();
    AnalysisCache(const AnalysisCache&) = delete;
    AnalysisCache& operator=(const AnalysisCache&) = delete;

    DNA3ALGO_API_MEMBER void invalidate();
    // The resource the analyses allocate on: the one given, null where
    // none was - the default one.
    DNA3ALGO_API_MEMBER dna3::MemoryResource* memoryResource() const;

private:
    friend struct AnalysisAccess;
    struct Impl;
    dna3::ScopedPtr<Impl, dna3::PolyAllocatorDestroy<Impl>> pImpl;
};

// Everything that flows between passes. `fragment` is the run's SCRATCH
// during a transactional run and a preview. `dna` is non-null under
// DNA-scoped runs (the scratch DNA; `fragment` is then its first fragment
// whose backing is Mutable, its first where none is) - passes that read or
// mutate CONTENT iterate the DNA's fragments, while selection and analyses
// are computed DNA-wide either way. A fragment of a context may be on a
// backing that is not Mutable - the caller's under InPlace, a view of the
// caller's bytes in a scratch DNA: a pass asks `traits()` before it writes
// one, and a scratch fragment it detaches still reads those bytes, which
// it does not own. A library pass reads every fragment of its context and
// writes those whose backing is Mutable alone: one whose edit reaches
// another fragment refuses with ImmutableBacking before any edit, of any
// fragment, and reports EditReachesImmutableBacking through the sink,
// once, for the first such fragment; a fragment its edit does not reach is
// read and left as it is.
struct PassContext {
    dna3::Fragment& fragment;
    dna3::DNA* dna;
    Selection selection;
    AnalysisCache& analyses;
    DiagnosticSink* sink;  // may be null
};

// Config in the constructor, data through the context.
class DNA3ALGO_API_TYPE Pass {
public:
    DNA3ALGO_API_MEMBER virtual ~Pass();

    // A string with static storage duration (a literal): ChangeRecords keep
    // the pointer past the pass's, and the pipeline's, life.
    virtual const char* name() const = 0;
    // Config-only preflight; MUST NOT touch a fragment. Pipeline::run calls
    // verify on every pass before the scratch copy is made.
    DNA3ALGO_API_MEMBER virtual Result verify() const;  // default Ok
    // The pipeline hands every pass a context; a library pass run directly
    // with a null one refuses with NullArgument.
    virtual Result run(PassContext* ctx) = 0;
};

// Explicit ordering, no scheduler. Passes transfer ownership into the
// pipeline (allocation and destruction both ride the pipeline's
// MemoryResource through thunks compiled in the caller's module, so the
// transfer is DLL-safe). Select::where's ObjectPredicate stays caller-owned.
class DNA3ALGO_API_TYPE Pipeline {
public:
    // Transactional (default): verify all -> copy the fragment
    // (`Fragment::create` over it) -> run passes on the copy -> swap on
    // success. Any refusal (verify or run) leaves the original untouched;
    // the Result carries the failing pass's status; the sink received
    // whatever was reported up to the refusal. A run publishes - swaps -
    // where its passes left the copy's header, its index entries' keys,
    // sizes or persistent flags or its units' bytes other than the
    // original's, or where the copy's image differs in extent from the
    // original's: a copy holds none of the image-level waste its source
    // does (the gap an eviction leaves, a tail), so a run leaves its
    // original holding none. A copy a pass left holding a unit not fetched
    // differs and does not serialize: the run, and its preview, refuse
    // with PipelineRefused.
    // Any other run publishes nothing: the original keeps its bytes, its
    // generation, the handles taken from it and its Dirty flags, so a run
    // that only refreshes its copy's hashes does not clean a dirty original.
    // The scratch is a Verbatim save, so refusal is byte-neutral regardless
    // of the target's dirty state. InPlace skips the scratch copy: refusal
    // granularity degrades to pass boundaries (a Remove whose later
    // fragment's diverged block refuses leaves an earlier fragment's rows
    // erased), a pass whose own restore fails reports SwapFailed over the
    // caller's own fragment, and preview is unavailable - for
    // memory-constrained batch runs whose failure story is "discard the
    // file". A pass with a transaction of its
    // own - ConvertMeasures over both axes, and the DNA-scoped conversions,
    // which checkpoint the set they convert - checkpoints its subjects under
    // either policy: a pass's edits cannot see the policy.
    enum class RunPolicy : std::uint8_t {
        Transactional,
        InPlace,
    };

    // Type-erased pass owner: the per-type destruction thunk (instantiated
    // by add(), in the module that allocated the pass) travels as VALUE
    // state, so one PassPtr type owns any concrete pass DLL-safely.
    using PassPtr = dna3::ScopedPtr<Pass, dna3::PolyAllocatorDynamicDestroy<Pass>>;

    DNA3ALGO_API_MEMBER explicit Pipeline(dna3::MemoryResource* memRes = nullptr);
    DNA3ALGO_API_MEMBER Pipeline(Pipeline&& other) noexcept;
    DNA3ALGO_API_MEMBER Pipeline& operator=(Pipeline&& other) noexcept;
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;
    DNA3ALGO_API_MEMBER ~Pipeline();

    template<class TPass>
    Pipeline& add(TPass pass) {
        pma::PolyAllocator<TPass> alloc{memoryResource()};
        return add(
            PassPtr{alloc.newObject(std::move(pass)), dna3::PolyAllocatorDynamicDestroy<Pass>::bound<TPass>(memoryResource())});
    }

    DNA3ALGO_API_MEMBER Pipeline& add(PassPtr pass);

    // A null fragment or DNA refuses with NullArgument; a fragment whose
    // backing is not Mutable refuses the run with ImmutableBacking before
    // any pass is verified or run, under both policies: the one fragment
    // is all the run writes. Result.data = the ChangeRecords produced.
    DNA3ALGO_API_MEMBER Result run(dna3::Fragment* fragment,
                                   DiagnosticSink* sink = nullptr,
                                   RunPolicy policy = RunPolicy::Transactional);

    // DNA scope: selection, closure and reachability span every loaded
    // fragment; the run writes the fragments whose backing is Mutable and
    // reads the others where they stand. Transactional runs work on
    // `DNA::create` over the DNA - PipelineRefused where it gives none -
    // and publish only on success, all or none: each result a pass changed,
    // as the file a Canonical save of it writes, is a giver ahead of the one
    // DNA::load(DNA*) into the DNA, which writes no other fragment; a result
    // that gives no file, or one that load refuses, refuses the run with
    // PipelineRefused, every fragment of the DNA byte for byte as before the
    // run and a handle over one the load restored stale. Aggregate MEMBERSHIP is not
    // publishable: the scratch DNA's fragments are checked as the passes
    // leave them, and another number of them than the originals, an
    // original whose (asset id, fragment id) none of them holds, one of
    // them whose pair no original holds, or two originals under one pair,
    // refuses the whole run (PipelineRefused) with nothing published - use
    // RunPolicy::InPlace for membership edits; the pairs alone are checked,
    // so fragments whose pairs the passes exchanged publish each into the
    // other's original, and refuse the run (PipelineRefused, nothing
    // published) where one carries an extension declaring a unit none
    // attached to that original declares.
    // A scratch fragment standing, under the identity of a fragment the run
    // does not write, for other bytes than that fragment's refuses the run
    // with ImmutableBacking, nothing published.
    // The caller keeps the bytes of a fragment the run does not write as
    // they are and where they are until the call returns, the sink's
    // callbacks included.
    DNA3ALGO_API_MEMBER Result run(dna3::DNA* dna, DiagnosticSink* sink = nullptr, RunPolicy policy = RunPolicy::Transactional);

    // Same as a Transactional run, refusing where it refuses before its
    // swap, but never swaps and NEVER MUTATES: the sink receives the run's
    // records, then for each fragment the run writes the byte-diff between
    // the fragment as a Canonical save writes it now and as one writes it
    // after the run, 0 for a fragment the run does not publish; Result.data
    // = the differing bytes. A run may publish a fragment that counts 0: it
    // closes image-level waste, or slack inside a unit, and the Canonical
    // file is the same file. A fragment that is not dirty stands for its
    // saved form by its live bytes, so one loaded from bytes no Canonical
    // save wrote (padding not zeroed, a tail) counts, where the run
    // publishes it, what a save changes in them beside what the passes do.
    // A null sink refuses with NullArgument.
    DNA3ALGO_API_MEMBER Result preview(const dna3::Fragment& fragment, DiagnosticSink* sink) const;
    DNA3ALGO_API_MEMBER Result preview(const dna3::DNA& dna, DiagnosticSink* sink) const;

    // The resource the pipeline, its passes and the scratch of its runs
    // allocate on: the one given, null where none was - the default one.
    DNA3ALGO_API_MEMBER dna3::MemoryResource* memoryResource() const;

private:
    struct Impl;
    dna3::ScopedPtr<Impl, dna3::PolyAllocatorDestroy<Impl>> pImpl;
};

// The ONE virtual escape hatch for custom selection logic, shaped so a
// language binding can trampoline it. Caller-owned: the pipeline stores
// the pointer only; the predicate must outlive every run.
class DNA3ALGO_API_TYPE ObjectPredicate {
public:
    enum class Verdict : std::uint8_t {
        Skip,
        Select,
        Refuse,
    };

    DNA3ALGO_API_MEMBER virtual ~ObjectPredicate();

    // Asked once per member id of the set as it stands, never per entry:
    // for an id two entries define, the first in walk order supplies the
    // name, and a member a producer listed that no table defines is asked
    // too, with an empty name. `name` points at the stored bytes of the
    // whole name, a NUL inside it a byte like any other, and is good for
    // the length of the call and no longer (no NUL termination is promised;
    // an empty or absent name is an empty view whose data() is not null). A
    // predicate edits no fragment under the run: an edit makes the view
    // dangle at once, and a Debug build asserts behind each call for a
    // member holding a name entry that the table's id and name columns
    // still read their lengths. Refuse: the Select pass edits nothing and
    // the run is refused with PredicateRefused - under a Transactional run
    // the scratch is discarded, under InPlace the edits of earlier passes
    // stay - the channel of a predicate that cannot decide (a binding whose
    // host callback failed), in place of a verdict it would have to invent.
    virtual Verdict isObjectSelected(n2io::PersistentId id, av::ConstArrayView<char> name) const = 0;
};

// The one selection pass: a configured set of objects, added to the run's
// selection (passes union; the components are untouched). The chain is
// the configuration: steps apply in the order they were called, each setter
// at most once (a repeat refuses at verify() with InvalidConfig), and each
// setter copies its list into the Select's own storage; add() moves a
// temporary Select and deep-copies a chained one (the setters return an
// lvalue), lists included. A null id in any list is no object and
// is dropped at the setter: it selects, excludes and roots nothing.
//
//   type | ids | unreferencedBy   producers: add their objects to the set
//                                  as it is; a Select with none starts from
//                                  every defined object, which a refiner
//                                  must then narrow
//   where, excluding               refiners: narrow the set as it is - where
//                                  filters it, excluding drops its ids
//                                  from it
//   dependents(traversal)          adds the referrers of the set as it is
//   invert                         complements the set as it is within the
//                                  defined universe
//
// So, with `temps` a predicate selecting by name,
// type(Joint).where(&temps).dependents(Transitive) is the temps and all
// their dependents, type(Joint).dependents(Transitive).where(&temps) the
// temps and only the temp-named dependents.
// Producers come first: a producer chained after any other step refuses at
// verify() with InvalidConfig (it would add to a set that step already
// shaped, so the chain would not read as written). Producers add:
// type(T).unreferencedBy(roots) is every T plus
// everything unreachable, of any kind; to select the unreachable T alone,
// run one producer per Select.
//
// Never "everything" by accident. A Select with neither a producer nor a
// refiner - a bare Select, invert or dependents alone - refuses at verify()
// with InvalidConfig; a refiner alone is accepted and narrows the defined
// universe (a non-empty excluding alone: every object, minus the listed),
// but a refiner that would narrow nothing is not: an invert whose only base
// is an ids list that is empty (or all null), and an excluding whose list
// is empty (or all null) with no producer and no other refiner, refuse at
// verify() with InvalidConfig. For the same reason an invert whose base
// selected nothing in the fragment - a stale id, a kind with no objects, a
// predicate selecting no member - refuses at run with EmptySelection: the
// complement of nothing is everything. Whole kinds are selected by type,
// several kinds by several Select passes. A moved-from Select may only be
// destroyed or copied from: copying it yields a bare Select.
class DNA3ALGO_API_TYPE Select : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit Select(dna3::MemoryResource* memRes = nullptr);
    DNA3ALGO_API_MEMBER Select(const Select& other);
    DNA3ALGO_API_MEMBER Select(Select&& other) noexcept;
    DNA3ALGO_API_MEMBER ~Select() override;
    Select& operator=(const Select&) = delete;
    Select& operator=(Select&&) = delete;

    // Every defined object whose PersistentId carries `type`.
    DNA3ALGO_API_MEMBER Select& type(n2io::ObjectType type_);
    // The given ids, verbatim (ids absent from the fragment are harmless
    // here - every consumer resolves against the actual tables). An empty
    // list is a producer that produces nothing, not an absent producer.
    DNA3ALGO_API_MEMBER Select& ids(av::ConstArrayView<n2io::PersistentId> ids_);
    // Every defined object NOT reachable from `roots` by following stored
    // references (identity-to-identity edges only). The reachability graph
    // carries an ownership link in both directions - an owner reaches what
    // it owns and a record reaches its owner - and a PART's parent link both
    // ways (a kept part keeps its subtree and its ancestors), so a reachable
    // set is closed over ownership; a joint's parent is a plain reference,
    // so a kept joint keeps its ancestors and never its children; the
    // dependents expansion walks referrers only. Never "everything" by
    // accident: an empty roots list refuses at verify() with InvalidConfig,
    // and roots none of which names a defined object of the run's universe
    // refuse at run with InvalidTarget; a root set that resolves in part
    // reaches from the roots it resolves.
    DNA3ALGO_API_MEMBER Select& unreferencedBy(av::ConstArrayView<n2io::PersistentId> roots);
    // Keep the objects the predicate selects. A null predicate refuses
    // verify() and a direct run() with NullArgument. Of the refiners, this
    // one filters and excludes nothing; excluding excludes what it drops,
    // as an invert excludes its base (Selection::exclude). A repeat leaves
    // the first predicate in place.
    DNA3ALGO_API_MEMBER Select& where(const ObjectPredicate* predicate);
    // The configured where() predicate; null when none.
    DNA3ALGO_API_MEMBER const ObjectPredicate* predicate() const;
    // Add the objects that reference the members (their dependents), one
    // hop or to the fixpoint, over stored identity-to-identity references;
    // an ownership or parent link reads owner-ward - a keyed owned record is
    // its owner's dependent (a phase its expression's, an op its graph's, a
    // child part its parent's), never the reverse. Entries without their
    // own identity confer no edge, a delta block's columns its group's.
    DNA3ALGO_API_MEMBER Select& dependents(Traversal traversal);
    // Drop the given ids from the set as it is.
    DNA3ALGO_API_MEMBER Select& excluding(av::ConstArrayView<n2io::PersistentId> ids_);
    // Replace the set with its complement within the defined object universe.
    DNA3ALGO_API_MEMBER Select& invert();

    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    struct Impl;
    dna3::ScopedPtr<Impl, dna3::PolyAllocatorDestroy<Impl>> pImpl;
};

// What a consumer does when it can act on nothing - for Remove, when the
// selection would change nothing (an id the fragment holds no entry, record
// or reference for contributes nothing); for Reparent, when no selected id
// is a defined joint: Refuse fails the run with EmptySelection (a batch
// configuration that selected nothing is a mistake, not a no-op); Ignore is the
// interactive no-op.
enum class OnEmpty : std::uint8_t {
    Refuse,
    Ignore,
};

// Consumer: detach and cascade-remove the selected objects via the
// parallel-column engine (identity: tombstone, never reuse). Ownership: a
// selected owner takes its keyed owned records (an expression its phases,
// a graph its operations, a mesh its regions, a set its mix regions),
// transitively and silently; a record the chain excluded refuses with
// InvalidConfig before any edit and reports OwnedRecordExcluded through the
// sink; a selected owned record whose owner is not selected leaves its
// owner's list.
// Entries without their own identity go with the object the schema binds
// them to: auxiliary rows and keyless records with their owner, OwnedList
// entries with the record they list, ErasedWithTarget rows and list
// elements (a mapping row, a mesh's UV set entry with its pool, a texture's
// mask) with the object they name - erased whole, never left with a null
// cell. In order: the ownership closure; the dependency gate (a selected
// ML operation that an unselected ML operation lists in
// dependencyOperationIds may refuse with DependencyOperationRefused before
// any edit; one passing it that cuts the entry holding a Gather behind the
// writer of an ML control it reads goes on, and reports MLGatherAheadOfWriter
// through the sink where the pass ends Ok, and under InPlace (and a run
// directly over a caller's context) also where the nulling or a later step
// of the pass refuses (a nulling that stops part-way may leave a warned
// Gather uncut), a later pass or a
// Transactional run's publication still free to refuse the run); the run gate (a selected GUI control
// or raw control whose GUI-to-raw entries stand between two runs of an
// unselected pair may refuse with GUIToRawRunRefused before any edit); the
// hierarchy re-link (a child of
// a selected joint re-links to its nearest unselected ancestor, a child of
// a selected root becomes a root, transforms kept as authored); the nulling
// of every other stored reference to a selected object (a null id reads as
// "no reference" in every cell it nulls; an AllowUnresolved cell is never
// touched); then the sweep of the entries the schema erases with a selected
// object
// (a delta block's row with its joint and column with its control, the
// matrix following through the block's anchor cascade; a blend shape target
// record's element with its channel and the channel's span of the record's
// pools, the later spans moved down over it and the pools shortened, while
// a record off the packed shape keeps its pools as authored) and the keyed
// tables (a
// refused group edit fails the pass with ResizeFailed). A mesh's declared
// counts summarise payload no Remove changes (positions and faces name no
// object, every UV pool of a mesh shares one length, a nulled skin cell
// keeps its span). A context fragment
// holding a unit neither the schema nor an attached extension declares
// refuses with UnknownUnit before any edit; an attached extension's units
// follow their own declarations through the nulling and the sweep (a
// plain reference to a selected object nulls in place, an OwnedList or
// ErasedWithTarget entry goes with it, an AllowUnresolved cell stays, a
// selected object of the extension's own keyed table goes with its
// auxiliary rows), while the ownership closure and the gates read the
// base schema's declarations alone.
// Under a component selection (a component-scoped Remove) the pass erases
// rows instead of objects: in every store keyed by (joint, attribute) every
// row of a selected joint whose tag the selection covers goes through its
// row anchor (the attribute cell, a block's matrix row and a scatter
// output's source along), back to front, and every covered tag out of the
// attribute lists of the constraint entries on a selected joint, the entry
// going with its last tag; the joint, its
// neutrals and its rows of every other component stay, nothing is closed over,
// re-linked or nulled, and a member with no such rows contributes nothing.
// Reports one RecordsErased record; Result.data = the keyed entries
// removed, under a component selection the rows erased. The edit reaches a
// fragment that defines a selected object or holds a reference cell the
// nulling is offered for one - a cell it nulls, a child joint's parent
// link, a cell the sweep takes with its entry (the report's `object` the
// cell's owner, null for an entry without one); under a component
// selection, a fragment holding a covered row of a selected joint (the
// report's `object` null, its `reference` the joint).
class DNA3ALGO_API_TYPE Remove : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit Remove(OnEmpty onEmpty_ = OnEmpty::Refuse);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    OnEmpty onEmpty;
};

// Consumer: re-link the selected joints under `parent`, a joint defined in
// the run's set - this fragment, or any loaded fragment under DNA scope.
// A selected `parent` is re-rooted - its own link becomes a self-link - and
// the other selected joints hang under it; exclude it from the selection to
// keep its parent. Children of
// the selected joints keep their parent; neutral transforms stay as
// authored (local space). A null `parent` is configuration and refuses at
// verify() with NullArgument; an empty selection is decided by `onEmpty`
// before `parent` is resolved; then refuses InvalidTarget when `parent` is
// not a defined joint, or when it is unselected and descends from a
// selected joint (the re-link would close a cycle). Non-joint selected ids
// are ignored. A joint defined in more than one chunk refuses with
// ValidationFailed before any edit, as Remove's re-link does. A component
// selection refuses with InvalidConfig before anything else is checked: a
// joint's rows have no parent to move to. Result.data = the links
// rewritten. The edit reaches a fragment that defines a selected joint
// whose link is not `parent`.
class DNA3ALGO_API_TYPE Reparent : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit Reparent(n2io::PersistentId parent_, OnEmpty onEmpty_ = OnEmpty::Refuse);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    n2io::PersistentId parent;
    OnEmpty onEmpty;
};

// Gate: runs dna3algo::validate on the current (scratch) state - under a
// SelectionScope over the selection's members when it holds any, whole
// otherwise - and refuses the pipeline on any Error-severity issue. A
// component selection refuses with InvalidConfig before anything is
// checked: the gate checks whole objects. A null `config` is the default
// ValidationConfig.
class DNA3ALGO_API_TYPE ValidateGate : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit ValidateGate(const ValidationConfig* config = nullptr);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    ValidationConfig config;
};

// Set the selection's components - an assignment, not an intersection,
// hence not a refiner. A mask with a bit outside kEveryComponent names a
// component no store expresses and refuses at verify() with InvalidConfig.
class DNA3ALGO_API_TYPE SetComponents : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit SetComponents(AttributeComponents mask);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    AttributeComponents mask;
};

// Wrapper over dna3::Fragment::compact - byte-level, semantics-preserving
// BY CONTRACT; never content-changing. Reports Compacted with the
// reclaimed byte count, Result.data: under InPlace all that the fragment
// held, under Transactional what the copy still holds - the image-level
// waste the copy left behind is closed by the publish and reported by no
// record. Selection-independent. Its edit
// reaches no fragment whose backing is not Mutable: such a fragment has
// nothing to reclaim.
class DNA3ALGO_API_TYPE Compact : public Pass {
public:
    DNA3ALGO_API_MEMBER Compact();
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;
};

// A delta cell is live when its magnitude EXCEEDS the threshold of its
// row's attribute family (Euler and QuaternionX..Z rows are rotation, a
// quaternion component compared raw, unconverted from the rotation
// measure; a QuaternionW cell exceeds no threshold); a blend
// shape target delta is live when its length EXCEEDS `position`, checked
// squared in double; a non-finite cell or delta is live - pruning never
// masks corruption.
struct DeltaPruningThresholds {
    float translation;
    float rotation;
    float scale;
    float position;

    // Zero thresholds: a cell or delta is live unless it is exactly zero.
    DeltaPruningThresholds() :
        translation(0.0f),
        rotation(0.0f),
        scale(0.0f),
        position(0.0f) {
    }
    DeltaPruningThresholds(float translation_, float rotation_, float scale_, float position_) :
        translation(translation_),
        rotation(rotation_),
        scale(scale_),
        position(position_) {
    }
};

// Erases from every delta block the rows and columns whose deltas are all
// within `thresholds`: a row (a (jointId, attribute) entry, its attribute
// and matrix row along) of a translation, Euler or scale family when no
// cell of it is live; a joint's quaternion rows whole when no cell of them
// is live - under a non-zero rotation threshold too, a rotation is judged
// by its x, y and z together, w following its joint - and
// of a joint kept an x, y or z row zero in every kept column (an absent
// component reads zero); a column (a controlIds entry, its matrix column
// along) when no cell of it is live - checked per block, blocks of one
// group independent of each other. Erases from every
// blend shape target record, at every unit, the (vertex index, delta)
// entries whose delta is not live, the kept entries packed in order; a
// target keeps its element and its channel, emptied when nothing of it is
// live, and a record off the packed shape is left as it is.
// Selection-independent; the group and its blocks stay, emptied when
// nothing is live. A threshold that is negative or not finite refuses at
// verify() with InvalidConfig; a block holding a row and naming no group
// of the table, a block whose jointIds / attributes / deltas are not one
// row per entry with a numRows x numColumns matrix, or a block carrying a
// tag outside TranslationX .. ScaleZ refuses with InvalidDeltaRow before
// any edit (a column naming a control twice prunes by its own cells like
// any other; validation reports it), every fragment of the run checked
// before the first rewrite; a refused shrink fails the pass with
// ResizeFailed, a refusing block restored, a refusing target record's kept
// entries packed under a pool tail no target names, what was rewritten
// before it kept and the records reporting what was erased before it.
// Reports DeltaRowsErased, then
// DeltaColumnsErased, then TargetDeltasErased (a step that erased nothing
// reports none); Result.data is their sum. Null `thresholds` are the zero
// thresholds. The edit reaches a fragment holding a row, a column or a
// target delta the thresholds erase, every fragment's records checked
// first.
class DNA3ALGO_API_TYPE PruneDeltas : public Pass {
public:
    DNA3ALGO_API_MEMBER explicit PruneDeltas(const DeltaPruningThresholds* thresholds_ = nullptr);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    DeltaPruningThresholds thresholds;
};

// Wrapper over dna3algo::convertCoordinateSystem. Selection-independent.
// Config mirrors the free function's target tuple; an invalid target
// coordinate system or an unknown target sequence, sign or winding refuses
// at verify() with InvalidConfig - the target is pass CONFIG here, so the
// free function's InvalidTarget never surfaces. A sequence that is not the
// source sequence's image refuses at run() with InvalidRotationSequence:
// the source frame is known only then.
// A failed conversion returns its status and reports no record: the free
// function mutates nothing on refusal and the DNA overload restores the
// set, so no half-converted value goes unreported - except under SwapFailed
// (that restore failed): the set is then to be discarded, and the status
// is its report. Result.data = the conversions applied, one per converted
// fragment. The edit reaches a fragment the conversion would rewrite.
class DNA3ALGO_API_TYPE ConvertCoordinateSystem : public Pass {
public:
    DNA3ALGO_API_MEMBER ConvertCoordinateSystem(tdm::coord_sys target,
                                                tdm::rot_seq targetSequence,
                                                tdm::rot_sign targetSigns,
                                                dna3::FaceWinding targetWinding);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    tdm::coord_sys target;
    tdm::rot_seq targetSequence;
    tdm::rot_sign targetSigns;
    dna3::FaceWinding targetWinding;
};

// Wrapper over dna3algo::convertTranslationMeasure / convertRotationMeasure.
// Selection-independent. `Invalid` on either axis means "leave that unit
// as is"; both Invalid is an empty configuration and refuses at verify() with
// InvalidConfig. The edit reaches a fragment either axis would rescale,
// both asked before the first converts. A single axis runs as the
// conversion's own atomic call, no checkpoint taken. Both axes run as one
// transaction: every subject fragment - a Mutable one - is checkpointed
// before the first conversion under both run
// policies - a pass's edits cannot see the policy, so under Transactional this is
// a second copy beside the pipeline's scratch - (a checkpoint that cannot
// be taken is the pipeline's own infrastructure refusal, PipelineRefused,
// nothing converted); a failure of the first axis, atomic in its own call,
// leaves nothing to restore, a failure of the second restores it, and
// either returns that failure with no record (SwapFailed when that restore
// fails); success reports one ValuesConverted record with the summed
// count, Result.data.
class DNA3ALGO_API_TYPE ConvertMeasures : public Pass {
public:
    DNA3ALGO_API_MEMBER ConvertMeasures(dna3::TranslationMeasure translationTarget, dna3::RotationMeasure rotationTarget);
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    dna3::TranslationMeasure translationTarget;
    dna3::RotationMeasure rotationTarget;
};

// Wrapper over dna3algo::transformRig. Selection-independent. Values
// transformRig refuses with InvalidConfig refuse at verify(). A failed
// transform returns its status and reports no record. Result.data = the
// fragments transformed, reported as one ValuesConverted record. The edit
// reaches a fragment the transform would rewrite.
class DNA3ALGO_API_TYPE TransformRig : public Pass {
public:
    DNA3ALGO_API_MEMBER TransformRig(tdm::fvec3 translation_, tdm::fvec4 rotation_, tdm::fvec3 scale_, tdm::fvec3 pivot_ = {});
    DNA3ALGO_API_MEMBER const char* name() const override;
    DNA3ALGO_API_MEMBER Result verify() const override;
    DNA3ALGO_API_MEMBER Result run(PassContext* ctx) override;

private:
    tdm::fvec3 translation;
    tdm::fvec4 rotation;
    tdm::fvec3 scale;
    tdm::fvec3 pivot;
};

// Each builds its Select-then-consumer transactional pipeline internally
// (memRes backs the pipeline and its scratch copies), so
// refusal-mutates-nothing holds; the Result is the run's. A null fragment
// is a refused call, NullArgument.
DNA3ALGO_API Result remove(dna3::Fragment* fragment,
                           const Select& select,
                           OnEmpty onEmpty = OnEmpty::Refuse,
                           DiagnosticSink* sink = nullptr,
                           dna3::MemoryResource* memRes = nullptr);

DNA3ALGO_API Result reparent(dna3::Fragment* fragment,
                             const Select& select,
                             n2io::PersistentId parent,
                             OnEmpty onEmpty = OnEmpty::Refuse,
                             DiagnosticSink* sink = nullptr,
                             dna3::MemoryResource* memRes = nullptr);

// The shorthands over remove / reparent; OnEmpty::Ignore where a shorthand
// that matches nothing is a legitimate no-op.

// Remove every object of `type` EXCEPT `keepIds` (keeping them all is a
// no-op): Select{}.type(type).excluding(keepIds) under OnEmpty::Ignore. The
// keepIds are excluded (Selection::exclude): naming an owned record
// whose owner `type` selects (keepOnly(Expression, {aPhase})) refuses with
// InvalidConfig and reports OwnedRecordExcluded.
DNA3ALGO_API Result keepOnly(dna3::Fragment* fragment,
                             n2io::ObjectType type,
                             av::ConstArrayView<n2io::PersistentId> keepIds,
                             DiagnosticSink* sink = nullptr,
                             dna3::MemoryResource* memRes = nullptr);

// Remove every object unreachable from `roots` by stored references
// (nothing unreachable is a no-op): Select{}.unreferencedBy(roots) under
// OnEmpty::Ignore. A kept owner keeps the keyed records it owns (a mesh
// its regions, a set its mix regions, an expression its phases); keyless
// entries confer no edge of their own - a delta block's columns confer
// its group's (a control a block names is reachable through the group) -
// so their references to the removed objects are detached rather than
// kept dangling - an entry bound to a removed object (its OwnerRef or
// ErasedWithTarget cell) erased with its group, every other cell nulled.
DNA3ALGO_API Result removeUnreachable(dna3::Fragment* fragment,
                                      av::ConstArrayView<n2io::PersistentId> roots,
                                      DiagnosticSink* sink = nullptr,
                                      dna3::MemoryResource* memRes = nullptr);

// PruneDeltas alone under a transactional pipeline; nothing within the
// thresholds is a no-op.
DNA3ALGO_API Result pruneDeltas(dna3::Fragment* fragment,
                                const DeltaPruningThresholds* thresholds = nullptr,
                                DiagnosticSink* sink = nullptr,
                                dna3::MemoryResource* memRes = nullptr);

// Detach and remove one object: Select{}.ids({id}) under OnEmpty::Refuse. A
// null id is this shorthand's own argument error, NullArgument before any
// Select is built; an id the fragment knows nothing of refuses with
// EmptySelection.
DNA3ALGO_API Result removeObject(dna3::Fragment* fragment,
                                 n2io::PersistentId id,
                                 DiagnosticSink* sink = nullptr,
                                 dna3::MemoryResource* memRes = nullptr);

// Re-link `joints` under `parent` (an empty list is a no-op; a null parent
// refuses at verify with NullArgument before the list is looked at):
// Select{}.ids(joints), reparent under OnEmpty::Ignore.
DNA3ALGO_API Result reparentJoints(dna3::Fragment* fragment,
                                   av::ConstArrayView<n2io::PersistentId> joints,
                                   n2io::PersistentId parent,
                                   DiagnosticSink* sink = nullptr,
                                   dna3::MemoryResource* memRes = nullptr);

}  // namespace dna3algo
