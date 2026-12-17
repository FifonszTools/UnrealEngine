// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The characterisation queries, in two families. An enumerating query of
// either hands each finding to an enumerator and answers a Result; a
// refusal delivers nothing. Every query but affectedJointsOf,
// affectedJoints and bindingsOf is allocation-free; their scratch is the
// caller's `memRes`.
//
// The labels-in / PersistentIds-out queries over the characterisation part
// forest and the part-type lists, one per relation: vocabularyOf, the list
// of a name and version; partTypeOf and partRoleOf, the type and the role
// of a word within a list, or the role of a role type; partsTyped, the
// parts of one type; membersOf, the members of one object type a part
// lists; partsOf, the parts under one part; rolesOf, the role entries of a
// (part, object type) pair; memberInRole, the member a part gives a role;
// affectedJointsOf and affectedJoints, the joints a phase may move.
//
// Being under a part is one rule over the `parentIds` chains: a candidate
// is under the part iff its chain reaches it, a null or unresolvable
// parent or a parent cycle short of the part ending the walk as not
// under. Traversal::Direct is the
// part alone for a listing query and its child parts for a parts query,
// Traversal::Transitive the part and every part under it. A listing query
// matches Direct against the listings' partIds as stored, with no
// parts-table gate, and resolves Transitive in the parts table, so an id
// of another kind or fragment, or a Part id the table does not hold, has
// no members; a parts query resolves the part under either traversal; a
// null part has nothing under either.

#include "dna3algo/Defs.h"
#include "dna3algo/Objects.h"
#include "dna3algo/Types.h"

#include <dna3/Types.h>
#include <dna3/types/Aliases.h>

#include <n2io/Filter.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>

#include <cstdint>

namespace dna3 {

class DNA;
class Fragment;

}  // namespace dna3

namespace dna3algo {

// The sequence parts are delivered in - a Transitive member query's
// owners included. Slot is the parts table's stored order. Tree is the
// forest's preorder, the roots in slot order, then the parts no root
// reaches in slot order. Order chooses the sequence alone, never the set.
// A Direct relation has the one order it is stored in: Traversal::Direct
// with Tree is refused (InvalidConfig).
enum class Order : std::uint8_t {
    Slot,
    Tree,
};

// One member per visit, with the part whose listing names it. Return
// false to stop the walk.
class DNA3ALGO_API_TYPE MemberEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~MemberEnumerator();

    virtual bool visit(n2io::PersistentId owner, n2io::PersistentId member) = 0;
};

// Hands `enumerator` every non-null member of `objectType` listed on the
// parts `traversal` selects from `part`, owner by owner in `order`, each
// owner's entries of the pair concatenated in stored order. A member two
// owners list is delivered once per owner: nothing is deduplicated, so
// the walk needs no scratch set, and a consumer wanting the set folds the
// owners itself.
DNA3ALGO_API Result membersOf(const dna3::Fragment& fragment,
                              n2io::PersistentId part,
                              n2io::ObjectType objectType,
                              Traversal traversal,
                              Order order,
                              MemberEnumerator* enumerator);

// The list of the fragment's table whose name and version equal `name` and
// `version` byte for byte, the first in slot order where the pair repeats;
// null when none does.
DNA3ALGO_API n2io::PersistentId vocabularyOf(const dna3::Fragment& fragment,
                                             av::ConstArrayView<char> name,
                                             av::ConstArrayView<char> version);

// The part type, or the role, of the fragment's table that names list
// `vocabulary` and whose word equals `word` byte for byte, the first in
// slot order where the word repeats; null when none does. A null
// `vocabulary` has no types and no roles.
DNA3ALGO_API n2io::PersistentId partTypeOf(const dna3::Fragment& fragment,
                                           n2io::PersistentId vocabulary,
                                           av::ConstArrayView<char> word);
DNA3ALGO_API n2io::PersistentId partRoleOf(const dna3::Fragment& fragment,
                                           n2io::PersistentId vocabulary,
                                           av::ConstArrayView<char> word);

// The role of the fragment's table that names list `vocabulary` and whose
// types cell is `type`, the first in slot order where two are of the type;
// null when none is. A null `vocabulary` has no roles and Invalid is no
// role's type: a role whose types cell is Invalid, or is not held by the
// table, is found by no type.
DNA3ALGO_API n2io::PersistentId partRoleOf(const dna3::Fragment& fragment,
                                           n2io::PersistentId vocabulary,
                                           dna3::PartRoleType type);

// Hands `enumerator` every part whose partTypeIds cell is `type`, in `order`,
// each with the ObjectSlot that assigned it; a null id slot is no part.
// Ids are compared, so the fragment holding the list need not be loaded.
// A null `type` has no parts: the untyped parts are the null cells of the
// partTypeIds column.
DNA3ALGO_API Result partsTyped(const dna3::Fragment& fragment,
                               n2io::PersistentId type,
                               Order order,
                               ObjectEnumerator* enumerator);

// Hands `enumerator` the parts `traversal` selects under `part` - its child
// parts, or every part under it, the part itself never among them - in
// `order`, each with the ObjectSlot that assigned it.
DNA3ALGO_API Result
partsOf(const dna3::Fragment& fragment, n2io::PersistentId part, Traversal traversal, Order order, ObjectEnumerator* enumerator);

// One role entry per visit: the member and the role its part gives it.
// Return false to stop the walk.
class DNA3ALGO_API_TYPE RoleEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~RoleEnumerator();

    virtual bool visit(n2io::PersistentId member, n2io::PersistentId role) = 0;
};

// Hands `enumerator` every entry of the fragment's part-member-roles table
// that gives a role to a member of `objectType` in `part`, in stored order
// - the entries every column of the table holds. A null part has no roles;
// any other id is matched against the entries' partIds as stored, and a
// member's object type is its id's (a null member has none). The member
// and the role are the entry's own cells: neither the part's listings nor
// the role table is consulted, and a null role is delivered as stored.
DNA3ALGO_API Result rolesOf(const dna3::Fragment& fragment,
                            n2io::PersistentId part,
                            n2io::ObjectType objectType,
                            RoleEnumerator* enumerator);

// The member of `objectType` that `part` gives the role `role`: the first
// member rolesOf delivers in that role. Null when no entry carries the
// role; a null `role` is the role of no entry.
DNA3ALGO_API n2io::PersistentId memberInRole(const dna3::Fragment& fragment,
                                             n2io::PersistentId part,
                                             n2io::ObjectType objectType,
                                             n2io::PersistentId role);

// One phase per visit with the joints it may move, in ascending id
// order (hi, then lo), each once; the view is the walk's memory, valid for
// the visit alone. Return false to stop the walk.
class DNA3ALGO_API_TYPE AffectedJointsEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~AffectedJointsEnumerator();

    virtual bool visit(n2io::PersistentId phase, av::ConstArrayView<n2io::PersistentId> joints) = 0;
};

// The joints phase `phase` may move, derived from the fragment's parts,
// phase table, split joints and PSD definitions; delivered in one visit,
// or not at all when the phase is not characterised. The first rule that
// applies decides:
//   - parts keyed by the parts table list the phase: the Joint members,
//     Traversal::Transitive, of each such part;
//   - the phase is the complex, target or corrective phase of PSD
//     triplets: over each, the union of the sets of the complex phase's
//     inputs that are no corrective - an input whose Split chain ends in a
//     triplet's corrective - a null input adding nothing;
//   - the phase is a Split: its source's set, of which it keeps the
//     joints of its split joints with a multiplier other than 0, less
//     those of the ones with multiplier 0, a split joint's joints being
//     the Joint members, Transitive, of every part listing it; a split
//     joint the table does not key, or whose multiplier the column does
//     not hold, adds nothing;
//   - otherwise the phase is not characterised: nothing restricts it.
// A phase whose set needs one that is not characterised is not
// characterised either, and one whose set needs one with no value has
// none, whatever else it needs. So on a fragment with no parts every set a
// phase is characterised with is empty. Ok, `data` 1 with the phase delivered, 0 when it is not
// characterised; NullArgument for a null `enumerator`; InvalidTarget for a
// phase the phase table does not key, null included;
// CorrectiveChainBroken, nothing delivered, when a set the query needs
// has no value: a Split with no source or a source the table does not
// key, a triplet whose complex phase or non-null input the table does
// not key, a set needing itself; ValidationFailed when a table's stated
// length is past what this build addresses, the phase table's at half;
// Incomplete, nothing read past the residency check, while a table it
// reads is held unfetched; Cancelled when the enumerator stops. Reads this
// fragment's tables alone. It allocates: `memRes` (nullptr = the pma
// default) backs a few entries per phase, part and split joint slot, an
// index of the part and PSD definition listings, and the sets it settles,
// all freed before the call returns; a refusal ahead of the walk allocates
// nothing. Its cost: the index reads the part members, the PSD definitions,
// the expression lists and the phase table once; a phase's roles by
// position are read at each of its places in a list of two phases or more
// against every definition stating a phase of that list, and at a list's
// last place over each such definition's later offsets - N definitions
// stating phases of one L-phase list cost up to N x L, on a fragment that
// passed validate too: kMaxNumPSDStepsByPosition bounds the later offsets
// alone; then
// each phase, complex phase's inputs, part
// and split joint the query reaches is settled once - a phase or a
// complex phase's inputs by one union over the sets it needs, a Split
// chain walked once, a part's joints by one membersOf walk of it,
// Transitive, which reads every part's parent chain and, per part under
// it, the part members - so a complex phase's inputs are read once however
// many triplets name it. Every settled set is held until the call
// returns, none larger than the joints the parts list: time grows with the
// parts reached times the parts' chains and the part members, memory with
// the sets settled times the joints listed. A caller wanting every phase
// calls affectedJoints.
DNA3ALGO_API Result affectedJointsOf(const dna3::Fragment& fragment,
                                     n2io::PersistentId phase,
                                     AffectedJointsEnumerator* enumerator,
                                     dna3::MemoryResource* memRes = nullptr);

// Every phase affectedJointsOf characterises, with its set, in table
// order, a slot the table does not key its own id at - one holding no id
// included - and a phase not characterised passed by.
// Refused before anything is delivered: NullArgument, Incomplete,
// ValidationFailed and CorrectiveChainBroken, the last when any phase's
// set has no value. Then Cancelled when the enumerator stops the delivery,
// else Ok; `data` the phases delivered. Allocates and steps as one
// affectedJointsOf call does, for every phase: every phase's set is held
// until it returns.
DNA3ALGO_API Result affectedJoints(const dna3::Fragment& fragment,
                                   AffectedJointsEnumerator* enumerator,
                                   dna3::MemoryResource* memRes = nullptr);

// The derived facts of a composition over the RESIDENT fragments of a
// DNA: the members of one kind it is made of, the resident fragments it
// names, whether the resident set holds all of them, the member LOD each
// of its LODs evaluates, the objects of its fragments active at none of
// a list of its LODs, and the joint bindings that assemble the
// character. A resident fragment's unfetched singleton (parts, part
// members, roles, compositions) reads as empty where a composition is
// resolved: its residency is the loader's, never Incomplete here but for
// memberLodOf's compositions table.
//
// The closure of a composition is each resident attachment child with its
// authored subtree over the resident set, a parent resolved in the
// fragment its id names: a null child, a child of another database
// (memberLodOf's rule: it names no member), a child no resident fragment
// holds and a composition none holds contribute nothing; a part of a fragment not resident hides
// the chain below it until loaded.

// The Fragment form's relation over the composition's closure: owner by
// owner, the children in edge order and each child's subtree in
// Order::Tree's sequence. One rule over membersOf, fragmentsOf,
// inactiveObjects and bindingsOf: a fragment the composition needs that
// is not resident - its own, an attachment child's, a named fragment's, a
// joint's or a role's bindingsOf reads - makes the verdict Incomplete over
// what the resident members deliver; a composition its resident fragment
// does not key lists nothing here, in fragmentsOf and in inactiveObjects,
// as a null id does, and is bindingsOf's InvalidTarget.
DNA3ALGO_API Result membersOf(const dna3::DNA& dna,
                              n2io::PersistentId composition,
                              n2io::ObjectType objectType,
                              MemberEnumerator* enumerator);

// One fragment of a database, the (asset, fragment) identity a composition's
// cells name and a FragmentFilter keeps.
struct Partition {
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;
};

inline bool operator==(const Partition& a, const Partition& b) {
    return a.assetId == b.assetId && a.fragmentId == b.fragmentId;
}

inline bool operator!=(const Partition& a, const Partition& b) {
    return !(a == b);
}

// One resident fragment per visit. Return false to stop the walk.
class DNA3ALGO_API_TYPE FragmentEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~FragmentEnumerator();

    virtual bool visit(const Partition& partition) = 0;
};

// Hands `enumerator` every RESIDENT fragment of an asset the composition is
// made of (memberLodOf's member assets), in the DNA's load order, each once.
// A fragment the composition needs that is not resident - its own, that of
// a cell of its four id columns naming a member, of a closure part, of an
// object a closure part lists, of any kind, or of a joint or a role
// bindingsOf reads - leaves the verdict Incomplete over the resident ones
// delivered.
// Cost: one membership read per resident fragment.
DNA3ALGO_API Result fragmentsOf(const dna3::DNA& dna, n2io::PersistentId composition, FragmentEnumerator* enumerator);

// Keeps every unit of the assets one composition is made of (memberLodOf's
// member assets), read once at construction from `owner`, the fragment
// holding the composition (one `owner` does not key keeps nothing). Assets
// are the unit of selection because a part forest and its listings never
// leave their asset - validation's ReferenceForeignAsset - so for a
// validated database the member set is exactly every fragment of those
// assets. `inner` chains a further filter (the LOD window) over the kept
// assets and must outlive this one; a kept asset's units of a type
// dna3::filters::presets::required() lists are never delegated to it. Two
// steps, since the cells live in the composition's fragment: load that
// fragment first (dna3::filters::FragmentFilter, or AssetIdListFilter over
// its asset), construct this filter from it, then load the database
// through it. `memRes` (nullptr = the pma default) backs the kept assets.
class DNA3ALGO_API_TYPE CompositionFilter : public n2io::ImageFilter {
public:
    DNA3ALGO_API_MEMBER CompositionFilter(const dna3::Fragment& owner,
                                          n2io::PersistentId composition,
                                          const n2io::ImageFilter* inner = nullptr,
                                          dna3::MemoryResource* memRes = nullptr);
    DNA3ALGO_API_MEMBER CompositionFilter(CompositionFilter&&) noexcept;
    DNA3ALGO_API_MEMBER CompositionFilter& operator=(CompositionFilter&&) noexcept;
    CompositionFilter(const CompositionFilter&) = delete;
    CompositionFilter& operator=(const CompositionFilter&) = delete;
    DNA3ALGO_API_MEMBER ~CompositionFilter() override;
    DNA3ALGO_API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    DNA3ALGO_API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range,
                                               const n2io::FilterContext* context) const override;

private:
    struct Impl;
    dna3::ScopedPtr<Impl, dna3::PolyAllocatorDestroy<Impl>> pImpl;
};

// Whether the resident set holds everything the composition names. Every
// id it names - its own, each cell naming a member (a cell of another
// database names none and asks for nothing, whatever is resident), each
// object a closure part lists, each
// joint and each role bindingsOf reads - is in exactly one of three
// states, and the verdict is the worst over them: Broken when a RESIDENT
// fragment does not hold a part it names (the composition's own id, a
// cell) or a joint or a role bindingsOf reads (permanently unresolvable,
// nothing to load);
// else Partial when an id names a fragment that is not resident (load
// it); else Complete. A child's own `parentIds` cell is read as
// bindingsOf reads it: a root by the cell rule, a non-null cell being
// validation's CompositionChildNotRoot, never a missing member. A joint
// or a role bindingsOf reads is checked as bindingsOf checks it, so
// MemberNotHeld and Broken, Incomplete and Partial, make the same reading
// of it, validated or not; any other listed object is checked by
// its fragment's residency alone (an object its resident fragment does
// not hold is the references family's DanglingReference). A fragment
// nothing resident names is invisible, so the verdict is exact for a set
// loaded through dna3algo::CompositionFilter.
enum class Completeness : std::uint8_t {
    Complete,
    Partial,
    Broken,
};

DNA3ALGO_API Completeness compositionComplete(const dna3::DNA& dna, n2io::PersistentId composition);

// The LOD of `asset` a rig made under `composition` evaluates at the rig's
// LOD `lod`. The composition is made of its composing asset (that of its
// id) and of the asset of every non-null cell of its four part columns,
// each of the composition's database: a cell of another database names no
// member, and memberAssetIds names none of its own (an asset it lists that
// no cell names is validation's CompositionLodMapInvalid). An asset's
// numLODs is the one its first resident fragment of the composition's
// database declaring one declares. Ok, `data` the LOD: `lod` on the rig's
// own axis (a null composition, any asset; or the composing asset, whose
// own memberLods entry is not read), else the composition's stored cell for
// the asset at `lod`, else `lod` clamped to the asset's last LOD, `lod`
// itself where its resident fragments, their descriptors loaded, declare
// none. InvalidTarget, data 0: an asset the composition is not made of, a
// composition its resident fragment does not key, or `lod` at or past the
// composing asset's numLODs (every LOD where it declares none).
// Incomplete, data 0, where the answer is not known yet: the fragment
// holding `composition` is not resident (as for the other queries: no
// resident fact tells it not loaded yet from absent); its compositions
// table is listed and not resident; the composing asset declares no numLODs while a
// fragment of it holds its descriptor not loaded; or the composition
// stores no cell for the member at `lod` while no resident fragment of the
// member declares a numLODs and either none is resident or one holds its
// descriptor not loaded. Runs no validation; a stored cell is returned as
// stored (one at or past the asset's axis is validation's
// CompositionLodMapInvalid).
DNA3ALGO_API Result memberLodOf(const dna3::DNA& dna, n2io::PersistentId composition, n2io::AssetId asset, std::uint32_t lod);

// The Fragment form over the fragments fragmentsOf names, in load order,
// `lods` being the COMPOSITION's: each fragment is checked by the LODs its
// units are active at as lodsOf hands them - a fragment of an asset declaring
// no numLODs delivers nothing - at the LODs memberLodOf pairs with them under
// its asset's axis, so
// a member with a shorter axis is held to its last LOD, and its keyed
// units are the walk's subject. A LOD at or past the composing asset's
// LOD span is no LOD of the character and keeps nothing in any member; a
// composing asset declaring none declares no axis and nothing is
// delivered. An asset read as declaring none may declare one in a
// descriptor a resident fragment of it holds unfetched: Incomplete then
// for the composing asset, and under a declared composing axis for the
// asset of a fragment named. Under a declared composing axis,
// ValidationFailed, nothing delivered, where the LOD statement of a
// fragment named cannot be read (lodsOf); Incomplete where its descriptor
// lands so during the walk. A refusal or a stop ends the walk across the
// remaining fragments.
DNA3ALGO_API Result inactiveObjects(const dna3::DNA& dna,
                                    n2io::PersistentId composition,
                                    av::ConstArrayView<std::uint32_t> lods,
                                    ObjectEnumerator* enumerator);

// One joint binding of each kind bindingsOf derives, each end the id of
// a joint of the character. The transfer rule is a fixed fact of the kind,
// neither stored nor parameterised:
//   Attachment - `childJoint`, a root joint of its own fragment, is
//   parented under `parentJoint`; its stored neutral transform is read as
//   parent-local under the new parent.
//   Following - `followerJoint` copies `providerJoint`'s parent-local
//   transform at every evaluation.
struct Attachment {
    n2io::PersistentId childJoint;
    n2io::PersistentId parentJoint;
};

struct Following {
    n2io::PersistentId followerJoint;
    n2io::PersistentId providerJoint;
};

inline bool operator==(const Attachment& a, const Attachment& b) {
    return a.childJoint == b.childJoint && a.parentJoint == b.parentJoint;
}

inline bool operator==(const Following& a, const Following& b) {
    return a.followerJoint == b.followerJoint && a.providerJoint == b.providerJoint;
}

// One binding per visit, the attachments first and then the followings,
// each kind in the order bindingsOf derives it. Return false to stop
// the walk.
class DNA3ALGO_API_TYPE BindingEnumerator {
public:
    DNA3ALGO_API_MEMBER virtual ~BindingEnumerator();

    virtual bool visit(const Attachment& attachment) = 0;
    virtual bool visit(const Following& following) = 0;
};

// Derives the joint bindings of the composition over the RESIDENT members
// and hands them to `enumerator`; an edge or a pair is read where each of
// its two cells names a member (memberLodOf's rule) a resident fragment
// holds, so a cell of another database is bound in no load state.
// Attachments, edge by edge: for an edge so read, every joint of
// the child's closure subtree (its parts' direct Joint listings in
// membersOf's order, a joint attached once) whose own `parentIds` cell is
// itself - a root of its fragment - attaches under the parent part's
// endpoint: the joint its role entries give a ChainEnd role, or its only
// non-null listed joint when it lists exactly one. Followings, pair by
// pair so read, as the pair's stored correspondenceModes cell says
// (dna3::CorrespondenceMode): under Positional over the two parts' direct
// Joint listings (the entries concatenated in stored order, placeholders
// counted), a position holding a placeholder binding nothing; under Role
// the follower's joint in a role copies the provider's joint in that
// role, each read from its part's role entries as stored and the role's
// word and type from its own entry, and a role that is not Plain pairs
// where both sides give it while one side's alone is ignored. A joint or
// a role bindingsOf reads is checked as a cell is - one its resident
// fragment does not key refuses MemberNotHeld, one of a fragment not
// loaded - or holding its descriptor not loaded, its
// activity then unread and InactiveAtLOD not checked - leaves its binding
// pending (EndpointUndecided and
// FollowerCorrespondence each state what refuses beside one) - whether or
// not the joint's part is in the closure or lists it. The
// verdicts, each checked over the resident members before anything is
// delivered, in this order: Incomplete (a composition of a fragment not
// loaded, nothing delivered), InvalidTarget (one its resident fragment
// does not key), ValidationFailed, MemberNotHeld, EndpointUndecided,
// FollowerCycle, FollowerCorrespondence, DoubleTransform, then pair by
// pair ValidationFailed where the LOD statement of a fragment holding one
// of its joints cannot be read (lodsOf) and InactiveAtLOD, each joint's
// activity read from its own fragment as lodsOf answers it, a pair with a
// joint of an asset the composition is not made of not checked;
// then the delivery, Cancelled when the enumerator stops it, else
// Incomplete while a binding is pending or Ok, `data` the bindings
// delivered. Runs no
// validation: call dna3algo::validate with the compositions family first;
// bindingsOf refuses by name what it cannot resolve safely and reads
// everything else as it finds it. It
// mutates nothing; `memRes` backs its scratch (nullptr = the pma
// default), and nothing allocated outlives the call.
DNA3ALGO_API Result bindingsOf(const dna3::DNA& dna,
                               n2io::PersistentId composition,
                               BindingEnumerator* enumerator,
                               dna3::MemoryResource* memRes = nullptr);

}  // namespace dna3algo
