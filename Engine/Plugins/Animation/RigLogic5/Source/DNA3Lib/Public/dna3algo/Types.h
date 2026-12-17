// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Mirrors the dna3::Status / dna3::Result pattern with library-local codes:
// refusal reasons here are operation semantics, not format-level failures.

#include "dna3algo/Defs.h"

#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>

#include <cstdint>

namespace dna3algo {

// Returned in `Result` by value (no thread-local errno).
enum class Status : std::uint16_t {
    Ok = 0,
    // A required pointer is null - an enumerator, a sink, a run target:
    // nothing delivered, nothing edited.
    NullArgument,
    // An enumerator returned false: the walk stopped short, `data` the
    // findings delivered, the stopping one included. Neither a refusal
    // nor success (`operator bool` is Ok-only): test `status == Cancelled`.
    // Outranks Incomplete.
    Cancelled,
    // The delivery does not cover the walk's subject: a unit the walk
    // evaluates is not resident, or one it passed by unloaded has landed
    // since; the scope keeps no listing of its objects; or a fragment a
    // composition needs - its own, a cell's, a
    // listed object's, a joint bindingsOf reads - is not loaded. What
    // the walk found is delivered and `data` counts it; a caller that
    // binds only a whole character never binds a partial one unawares.
    // Not a refusal.
    Incomplete,
    // An entry point that writes its one fragment, or previews that
    // write, on a non-Mutable backing; an edit of a set that reaches a
    // fragment on one; a run over a DNA that would publish over a fragment
    // on one. No fragment written.
    ImmutableBacking,
    // The requested target is invalid: an Invalid unit / coordinate-system
    // target, an unknown target winding, a commit/staging value the
    // operation cannot encode or
    // resolve (a mirrored/sheared matrix, a staged joint absent from the
    // target), a Reparent parent that is not a defined joint,
    // unreferencedBy roots none of which names a defined object, or a
    // psdLayerOf phase no PSD definition lists as its corrective.
    InvalidTarget,
    // The requested rotation sequence is not the source sequence relabelled
    // through the axis change (detectRotationSequence names that one):
    // under any other sequence Euler angles would no longer map linearly.
    // Fragment untouched.
    InvalidRotationSequence,
    // A consumer under OnEmpty::Refuse met an empty selection. Fix the
    // Select passes, not the target.
    EmptySelection,
    // Nothing sound to convert or compose from: the Descriptor declares no
    // unit a unit conversion scales, or a transform scatter op writing a row
    // of the converted measure names none; the fragment holds data a
    // coordinate conversion rewrites or refuses under a Descriptor whose
    // coordinate system, rotation sequence or rotation signs is not a valid
    // one, or a coordinate conversion changes the coordinate system of the
    // fragment's Descriptor beside a transform scatter op of that fragment
    // naming none, or its rotation sequence, or its rotation signs, beside
    // one that writes a Euler row and does not name that field; or a joint
    // transform commit rests on an unreadable stored record.
    InvalidSource,
    // A delta block or RBF driver row carries a tag outside TranslationX ..
    // ScaleZ, a delta block holding a row names no group of the table, a
    // table's jointIds / attributes / deltas are not one row per entry with
    // a numRows * numColumns matrix, a Euclidean RBF solver's rows span
    // more than one unit space, or - under a coordinate conversion that
    // reverses faces - a mesh's face columns disagree on their length or a
    // face spans past its layout indices. Fragment untouched.
    InvalidDeltaRow,
    // validate() found at least one Error-severity issue, or a pass met one
    // in the tables it reads through (a joint defined in more than one
    // chunk: DuplicateDefinition) and refused before any edit, or the
    // table read of a pass or of an object walk (activeObjects,
    // definedObjects) answered dna3::Status::CorruptUnit, or
    // bindingsOf read a composition whose edge, pair or LOD-map
    // columns are not one length (validation's RequiredColumnAbsent or
    // StructuralInvalid), whose edge parent or Role pair part gives a joint a role whose types cell
    // names no role type - Invalid or outside the enumerators
    // (PartRoleTypeInvalid), or not held by the role table - or whose composing
    // asset declares a numLODs past dna3::kMaxNumLODs (the UnitLayout
    // gate's refusal), checked by bindingsOf's own read; or psdLayerOf /
    // psdLayers read a phase table whose stated length is past what the
    // build addresses.
    ValidationFailed,
    // Pipeline infrastructure refusal - a scratch copy, a save or a
    // checkpoint the run needs failed, its passes left a DNA's scratch
    // another membership than the originals' or two originals under one
    // pair, or the one DNA::load(DNA*) publishing a DNA run's results
    // refused them - with nothing of the refusing step written to the run
    // target: a DNA's fragments byte for byte as before the run, a handle
    // over one that load restored stale.
    // A refusing PASS returns its own status instead - PipelineRefused too
    // where a caller's pass answers it, and what such a pass wrote to an
    // InPlace target stays; a null run target returns NullArgument.
    PipelineRefused,
    // The transactional swap-back of a run over one fragment (or a restore
    // after a refused write) was refused by Fragment::load, which leaves the
    // target's bytes as before that load - the swap-back's original content,
    // a restore's half-written state - with every view handle over it stale.
    SwapFailed,
    // A pass or operation configuration is unusable: empty
    // unreferencedBy roots, a repeated Select setter, a component mask
    // with a bit of no component, a component selection under Reparent.
    // Config errors, not data errors - fix the configuration, not the rig.
    InvalidConfig,
    // A commit-style write could not establish its snapshot or apply a
    // column write; that write's target was restored (or never touched),
    // while a pass's earlier edits (Remove's relink, the fragments it nulled
    // before the refusing one) stay under an in-place run. Or a unit the
    // pass reads is not resident. The pass's table read, or the reference
    // walk of a Select or of Remove's closure, skipped it ahead of any
    // edit: the pass has edited nothing, and that read refuses no longer
    // once the unit is fetched - fetch and run again. An infrastructure
    // failure, not a data refusal.
    CommitFailed,
    // A structural storage edit (resize, or a propagated group edit such
    // as a diverged auxiliary group in Remove) refused mid-write: the
    // target may be PARTIALLY converted and should be discarded. In-place
    // runs are not transactional; run through a Pipeline for
    // restore-on-refusal semantics.
    ResizeFailed,
    // A Select::where predicate returned Verdict::Refuse (its own failure,
    // or a binding carrying a raised host error): the pass refuses, nothing
    // edited.
    PredicateRefused,
    // A context fragment holds a resident unit this build's schema does not
    // know: the pass's reference sweep could not be complete, so it refuses
    // before any edit. Fragment untouched.
    UnknownUnit,
    // Remove's selection holds an ML operation whose removal would leave an
    // unselected operation that cannot be evaluated. An operation other
    // than a weighted sum or a gather lists it in dependencyOperationIds: a
    // scatter reads exactly one producer, and a network's later producers
    // would slide into the removed one's first-layer columns. Or a weighted
    // sum is left without a named term - each of its terms null, selected
    // or such a sum - and such an operation lists that sum, or a weighted
    // sum lists it beside a term that stays named: a sum's terms are of one
    // width. A producer of no width and a scatter of no position are
    // checked as any other. Select the dependent too, or keep the operation. Nothing
    // edited. Otherwise the operation goes and each element naming it is
    // nulled in place.
    DependencyOperationRefused,
    // Remove's selection holds a GUI control or a raw control whose
    // GUI-to-raw entries stand between two runs of an unselected pair, a
    // band of the later adding other than 0 at an input the earlier holds
    // - checked of that band alone, whichever band of its own run stands
    // before it there: erased, the two runs would be one and the band
    // would add nothing there. Select the pair's controls too, or author
    // its bands as one run. Nothing edited; the sink receives the
    // GUIToRawRunSplit finding of the first such entry, `subIndex` the
    // earliest entry of the runs the erase would join ahead of its own
    // holding such an input.
    GUIToRawRunRefused,
    // bindingsOf's refusals; each delivers nothing. A parent part
    // names no endpoint: two of its role entries give a joint a ChainEnd
    // role, or none does while it lists other than exactly one non-null
    // joint. Short of two ChainEnd entries, a parent giving a joint a role
    // of a fragment not loaded is not checked: its edge is pending.
    EndpointUndecided,
    // A follower part and its provider cannot be paired under the pair's
    // declared mode: Positional with joint listings of two lengths; Role
    // with a side giving no Plain role, a Plain role repeated within one
    // side or one with no match on the other; or one follower joint would
    // copy two providers. Short of a repeated Plain role, a Role pair with
    // a side giving a joint a role of a fragment not loaded is not checked:
    // it is pending.
    FollowerCorrespondence,
    // A part of an attachment child's subtree follows the part the child
    // attaches under - that edge's parent part, not an authored ancestor of
    // it: the provider's motion would reach those joints twice.
    DoubleTransform,
    // The follower -> provider graph over the pairs' parts is cyclic, a
    // part following itself included.
    FollowerCycle,
    // A cell names a part, or a joint or a role bindingsOf reads - a
    // pair part's listed joint, the parent part's endpoint, a subtree entry
    // of a child part, the role of a role entry - that a RESIDENT fragment
    // does not hold: permanently unresolvable, a broken listing (an unheld
    // entry cannot be checked a root of its fragment), never a joint that
    // binds nothing. Only a joint or a role whose fragment is NOT resident
    // is pending.
    MemberNotHeld,
    // Checked on the character's axis - the composing asset's declared
    // numLODs, each LOD paired with a member LOD per asset by
    // memberLodOf: at some character LOD a binding's destination
    // joint (an attached root, a follower) is active at its asset's LOD
    // while the source joint (the endpoint, the provider) is not at its
    // own asset's. A composing asset declaring no numLODs has no LOD to
    // check.
    InactiveAtLOD,
    // A value derived along a fragment's phase graph has none: nothing
    // delivered. psdLayerOf / psdLayers: a definition the walk reaches
    // names a complex phase the fragment does not key, or names none, or
    // the walk over the definitions below returns to a complex phase
    // already on it. affectedJointsOf / affectedJoints: a set the query
    // needs.
    CorrectiveChainBroken,
    // A whole-rig transform would have to rewrite data whose stored form
    // cannot carry the transformed meaning: nothing edited.
    Unrepresentable,

    Count,  // sentinel - keep last
};

// `data` is op-specific; each entry point states what it counts.
struct Result {
    Status status;
    n2io::SizeType data;

    Result() :
        status(Status::Ok),
        data(0) {
    }
    Result(Status s, n2io::SizeType d) :
        status(s),
        data(d) {
    }

    explicit operator bool() const {
        return status == Status::Ok;
    }
};

// Enumerator spelling of a Status.
DNA3ALGO_API const char* statusName(Status status);

// How far a relation query reaches: Direct, the relation applied once
// (one hop); Transitive, its closure (to the fixpoint).
enum class Traversal : std::uint8_t {
    Direct,
    Transitive,
};

// A dense result - one computed value per entry of an axis whose length
// the data fixes, such as a mesh's vertices - one span of consecutive
// values per visit, `offset` the index of its first value. The spans come
// in index order, never empty, and tile the result without gap or overlap,
// each of a length the walk chooses. The view is the walk's memory, valid
// for the visit alone. Return true to be handed the next span, false to
// stop the walk: no span follows, so the consumer holds the result up to
// the end of the stopping span alone. Header-only, unlike the exported
// enumerators: the value type is the consumer's.
template<typename T>
class SpanEnumerator {
public:
    virtual ~SpanEnumerator() = default;

    virtual bool visit(n2io::LengthType offset, av::ConstArrayView<T> values) = 0;
};

}  // namespace dna3algo
