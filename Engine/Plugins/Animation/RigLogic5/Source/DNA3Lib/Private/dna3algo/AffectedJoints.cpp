// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Analysis.h"
#include "dna3algo/Characterization.h"
#include "dna3algo/Common.h"
#include "dna3algo/PartForest.h"
#include "dna3algo/PhaseChains.h"
#include "dna3algo/PhaseGraph.h"
#include "dna3algo/SlotLists.h"

#include <dna3/Fragment.h>
#include <dna3/types/Objects.h>
#include <dna3/views/ExpressionPhases.h>
#include <dna3/views/PSDDefinitions.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/Parts.h>
#include <dna3/views/SplitJoints.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace dna3algo {

AffectedJointsEnumerator::~AffectedJointsEnumerator() = default;

namespace {

using impl::IdColumn;
using impl::idLess;
using IdSet = pma::Vector<n2io::PersistentId>;

constexpr n2io::UnitType kTables[] = {dna3::units::expressionPhaseIdTable,
                                      dna3::units::expressionIdTable,
                                      dna3::units::psdDefinitionIdTable,
                                      dna3::units::splitJointIdTable,
                                      dna3::units::partIdTable,
                                      dna3::units::partMembers};

// Sorts `set` into a set: ascending by idLess, each id once.
void settleSet(IdSet* set) {
    std::sort(set->begin(), set->end(), idLess);
    set->erase(std::unique(set->begin(), set->end()), set->end());
}

// `into` becomes its union with `from`, both sets; `scratch` is reused.
void unite(IdSet* into, const IdSet& from, IdSet* scratch) {
    scratch->clear();
    std::set_union(into->begin(), into->end(), from.begin(), from.end(), std::back_inserter(*scratch), idLess);
    into->swap(*scratch);
}

struct JointCollector : MemberEnumerator {
    IdSet* joints;

    explicit JointCollector(IdSet* joints_) :
        joints{joints_} {
    }

    bool visit(n2io::PersistentId /*owner*/, n2io::PersistentId member) override {
        joints->push_back(member);
        return true;
    }
};

N2IO_IGNORE_USELESS_CAST_PUSH

// The sets of one fragment's phases, settled on demand by a depth-first
// walk over the sets each needs. A node is a phase slot, or - past the
// phase slots - the inputs of a complex phase: the union of the sets of
// its non-corrective inputs, which every role of every definition naming
// that complex phase needs.
class AffectedJointsWalk {
public:
    AffectedJointsWalk(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

    const IdColumn& phases() const {
        return graph.phases();
    }

    // Settles the set of the phase at `slot` and every set it needs; false
    // when one has no value.
    bool settle(n2io::LengthType slot);

    // Delivers the phase at `slot` when its set is settled and
    // characterised: a slot not keying its own id, which no settle reaches,
    // is passed by.
    void deliver(n2io::LengthType slot, AffectedJointsEnumerator* enumerator, impl::Delivery* delivery) const {
        if (states[static_cast<std::size_t>(slot)] != State::Characterised) {
            return;
        }
        const IdSet& set = sets[static_cast<std::size_t>(slot)];
        ++delivery->delivered;
        delivery->stopped = !enumerator->visit(phases()[slot], {set.data(), set.size()});
    }

private:
    enum class State : std::uint8_t {
        Open,
        OnPath,
        Characterised,
        Unrestricted
    };

    enum class Kind : std::uint8_t {
        Listed,
        PSD,
        Split,
        Inputs,
        None
    };

    // A node on the path reads the sets it needs one at a time, uniting
    // each into its own as it settles: the path holds no list of needs, a
    // number no stored entry bounds where roles by position reach a
    // distinct complex at each offset.
    struct Frame {
        n2io::LengthType node;
        Kind kind;
        bool unrestricted;
        // The next stated complex (PSD) or input (Inputs, Split) to read.
        std::size_t next;
        impl::PhaseGraph::RoleByPositionCursor byPosition;
    };

    enum class Step : std::uint8_t {
        Need,
        Done,
        Refused
    };

    // A frame's next need: `node` when `step` is Need; Refused when a need
    // has no value.
    struct NextNeed {
        Step step;
        n2io::LengthType node;
    };

    void indexParts(const dna3::Fragment& fragment);
    Kind kindOf(n2io::LengthType node) const;
    void enter(n2io::LengthType node);
    void indexDefinitions();
    NextNeed nextNeed(Frame* frame);
    NextNeed nextNeedOfDefinitions(Frame* frame);
    NextNeed nextNeedOfInputs(Frame* frame);
    NextNeed nextNeedOfSplit(Frame* frame);
    Step needOfComplex(n2io::LengthType slot, n2io::LengthType complex);
    Step needOf(n2io::LengthType needer, n2io::LengthType phase);
    void absorb(Frame* frame, n2io::LengthType need);
    void finish();
    const IdSet& partJoints(n2io::LengthType part);
    const IdSet& splitJointJoints(n2io::LengthType splitJoint);
    void unitePartsOf(av::ConstArrayView<n2io::LengthType> parts, IdSet* into);
    void filterSplit(n2io::LengthType slot, const IdSet& base, IdSet* into);

    const dna3::Fragment* fragment;
    impl::PhaseGraph graph;
    n2io::LengthType numPhases;
    impl::IdListColumn splitJointLists;
    IdColumn splitJointIds;
    n2io::Buffer<const float> multipliers;
    IdColumn partIds;
    impl::SlotLists listingParts;
    impl::SlotLists splitJointParts;
    impl::SlotLists statedComplexes;
    pma::Vector<State> states;
    pma::Vector<IdSet> sets;
    pma::Vector<std::uint8_t> partSettled;
    pma::Vector<IdSet> partSets;
    pma::Vector<std::uint8_t> splitJointSettled;
    pma::Vector<IdSet> splitJointSets;
    // By phase slot: the node whose needs last took the phase (an inputs
    // node's needs) or its inputs node (a phase's needs). The needers of the
    // two are apart, a phase against an inputs node, so a mark one wrote
    // never passes the other by.
    pma::Vector<n2io::LengthType> neededBy;
    pma::Vector<Frame> path;
    IdSet scratch;
    IdSet keep;
    IdSet drop;
};

AffectedJointsWalk::AffectedJointsWalk(const dna3::Fragment& fragment_, const pma::PolyAllocator<char>& alloc_) :
    fragment{&fragment_},
    graph{fragment_, alloc_},
    numPhases{graph.phases().length()},
    splitJointLists{fragment_.expressionPhases().splitJointIds()},
    splitJointIds{fragment_.splitJoints().ids()},
    multipliers{fragment_.splitJoints().multipliers()},
    partIds{fragment_.parts().ids()},
    listingParts{alloc_},
    splitJointParts{alloc_},
    statedComplexes{alloc_},
    states{impl::makeVec<State>(alloc_)},
    sets{impl::makeVec<IdSet>(alloc_)},
    partSettled{impl::makeVec<std::uint8_t>(alloc_)},
    partSets{impl::makeVec<IdSet>(alloc_)},
    splitJointSettled{impl::makeVec<std::uint8_t>(alloc_)},
    splitJointSets{impl::makeVec<IdSet>(alloc_)},
    neededBy{impl::makeVec<n2io::LengthType>(alloc_)},
    path{impl::makeVec<Frame>(alloc_)},
    scratch{impl::makeVec<n2io::PersistentId>(alloc_)},
    keep{impl::makeVec<n2io::PersistentId>(alloc_)},
    drop{impl::makeVec<n2io::PersistentId>(alloc_)} {
    const std::size_t numNodes = static_cast<std::size_t>(numPhases) * 2u;
    states.assign(numNodes, State::Open);
    neededBy.assign(static_cast<std::size_t>(numPhases), n2io::kInvalidSlot);
    sets.assign(numNodes, impl::makeVec<n2io::PersistentId>(alloc_));
    partSettled.assign(static_cast<std::size_t>(partIds.length()), std::uint8_t{0});
    partSets.assign(static_cast<std::size_t>(partIds.length()), impl::makeVec<n2io::PersistentId>(alloc_));
    splitJointSettled.assign(static_cast<std::size_t>(splitJointIds.length()), std::uint8_t{0});
    splitJointSets.assign(static_cast<std::size_t>(splitJointIds.length()), impl::makeVec<n2io::PersistentId>(alloc_));
    indexParts(fragment_);
    indexDefinitions();
}

// The phases and split joints each keyed part lists, by phase and split
// joint slot.
void AffectedJointsWalk::indexParts(const dna3::Fragment& fragment_) {
    const auto members = fragment_.partMembers();
    const auto owners = members.partIds();
    const auto objectTypes = members.objectTypes();
    const auto lists = members.memberIds();
    const n2io::LengthType numEntries = impl::listingLength(owners, objectTypes, lists);
    for (n2io::LengthType e = 0; e < numEntries; ++e) {
        const n2io::LengthType part = impl::keyedSlot(partIds, owners[e]);
        const bool phase = objectTypes[e] == dna3::objects::ExpressionPhase;
        if (part == n2io::kInvalidSlot || (!phase && objectTypes[e] != dna3::objects::SplitJoint)) {
            continue;
        }
        const IdColumn listed = lists[e];
        for (n2io::LengthType i = 0; i < listed.length(); ++i) {
            const n2io::LengthType member = impl::keyedSlot(phase ? graph.phases() : splitJointIds, listed[i]);
            if (member != n2io::kInvalidSlot) {
                (phase ? listingParts : splitJointParts).add(member, part);
            }
        }
    }
    listingParts.settle(numPhases);
    splitJointParts.settle(splitJointIds.length());
}

// The complex phase slot of each stated triplet every phase is the complex,
// target or corrective phase of, by phase slot; a triplet naming a complex
// phase the table does not key is listed as kInvalidSlot.
void AffectedJointsWalk::indexDefinitions() {
    N2IO_UNUSED(impl::forEachStatedTriplet(graph.definitions(), [this](const impl::Triplet& triplet) {
        const n2io::LengthType complex = impl::keyedSlot(graph.phases(), triplet.complex);
        const n2io::PersistentId roles[impl::kNumDefinitionRoles] = {triplet.complex, triplet.target, triplet.corrective};
        for (const n2io::PersistentId phase : roles) {
            const n2io::LengthType slot = impl::keyedSlot(graph.phases(), phase);
            if (slot != n2io::kInvalidSlot) {
                statedComplexes.add(slot, complex);
            }
        }
        return true;
    }));
    statedComplexes.settle(numPhases);
}

AffectedJointsWalk::Kind AffectedJointsWalk::kindOf(n2io::LengthType node) const {
    if (node >= numPhases) {
        return Kind::Inputs;
    }
    if (listingParts.of(node).size() != 0u) {
        return Kind::Listed;
    }
    if (statedComplexes.of(node).size() != 0u || graph.takesRoleByPosition(node)) {
        return Kind::PSD;
    }
    return graph.isSplit(node) ? Kind::Split : Kind::None;
}

bool AffectedJointsWalk::settle(n2io::LengthType slot) {
    if (states[static_cast<std::size_t>(slot)] != State::Open) {
        return true;
    }
    enter(slot);
    while (!path.empty()) {
        const std::size_t top = path.size() - 1u;
        const NextNeed need = nextNeed(&path[top]);
        if (need.step == Step::Refused) {
            return false;
        }
        if (need.step == Step::Done) {
            finish();
            continue;
        }
        const State state = states[static_cast<std::size_t>(need.node)];
        if (state == State::OnPath) {
            return false;
        }
        if (state == State::Open) {
            enter(need.node);
        }
        if (states[static_cast<std::size_t>(need.node)] != State::OnPath) {
            absorb(&path[top], need.node);
        }
    }
    return true;
}

// Settles a node that needs no other set; otherwise pushes its frame.
void AffectedJointsWalk::enter(n2io::LengthType node) {
    const Kind kind = kindOf(node);
    State& state = states[static_cast<std::size_t>(node)];
    if (kind == Kind::Listed) {
        unitePartsOf(listingParts.of(node), &sets[static_cast<std::size_t>(node)]);
        state = State::Characterised;
        return;
    }
    if (kind == Kind::None) {
        state = State::Unrestricted;
        return;
    }
    state = State::OnPath;
    const auto byPosition =
        kind == Kind::PSD ? impl::PhaseGraph::RoleByPositionCursor{graph, node} : impl::PhaseGraph::RoleByPositionCursor{};
    path.push_back(Frame{node, kind, false, 0u, byPosition});
}

AffectedJointsWalk::NextNeed AffectedJointsWalk::nextNeed(Frame* frame) {
    if (frame->kind == Kind::PSD) {
        return nextNeedOfDefinitions(frame);
    }
    return frame->kind == Kind::Inputs ? nextNeedOfInputs(frame) : nextNeedOfSplit(frame);
}

// The inputs node of the complex phase of every triplet the phase is in,
// the stated ones first: a complex the phase's needs gave last is passed by
// (a frame entered between them can take it back, and reads it again).
AffectedJointsWalk::NextNeed AffectedJointsWalk::nextNeedOfDefinitions(Frame* frame) {
    const auto stated = statedComplexes.of(frame->node);
    while (frame->next < stated.size()) {
        const n2io::LengthType complex = stated[frame->next++];
        const Step step = needOfComplex(frame->node, complex);
        if (step != Step::Done) {
            return NextNeed{step, step == Step::Need ? numPhases + complex : 0u};
        }
    }
    while (frame->byPosition.next()) {
        const n2io::LengthType complex = frame->byPosition.complex();
        const Step step = needOfComplex(frame->node, complex);
        if (step != Step::Done) {
            return NextNeed{step, step == Step::Need ? numPhases + complex : 0u};
        }
    }
    return NextNeed{Step::Done, 0u};
}

// needOf the phase at `slot` for the inputs node of `complex`; Refused for
// kInvalidSlot.
AffectedJointsWalk::Step AffectedJointsWalk::needOfComplex(n2io::LengthType slot, n2io::LengthType complex) {
    return complex == n2io::kInvalidSlot ? Step::Refused : needOf(slot, complex);
}

// Need when `needer` takes the node of `phase` now, Done when its needs gave
// that node last: its set is in `needer`'s already.
AffectedJointsWalk::Step AffectedJointsWalk::needOf(n2io::LengthType needer, n2io::LengthType phase) {
    n2io::LengthType& by = neededBy[static_cast<std::size_t>(phase)];
    if (by == needer) {
        return Step::Done;
    }
    by = needer;
    return Step::Need;
}

// The inputs of the complex phase that are no corrective - whose Split
// chain ends in no definition's corrective; an input its needs gave last
// is passed by.
AffectedJointsWalk::NextNeed AffectedJointsWalk::nextNeedOfInputs(Frame* frame) {
    const IdColumn inputs = graph.inputsOf(frame->node - numPhases);
    while (frame->next < inputs.length()) {
        const n2io::PersistentId id = inputs[frame->next++];
        const n2io::LengthType input = impl::keyedSlot(graph.phases(), id);
        if (input == n2io::kInvalidSlot && !impl::isNull(id)) {
            return NextNeed{Step::Refused, 0u};
        }
        if (input != n2io::kInvalidSlot && graph.definitionThrough(input).definition == n2io::kInvalidSlot &&
            needOf(frame->node, input) == Step::Need) {
            return NextNeed{Step::Need, input};
        }
    }
    return NextNeed{Step::Done, 0u};
}

AffectedJointsWalk::NextNeed AffectedJointsWalk::nextNeedOfSplit(Frame* frame) {
    if (frame->next != 0u) {
        return NextNeed{Step::Done, 0u};
    }
    frame->next = 1u;
    const IdColumn inputs = graph.inputsOf(frame->node);
    const n2io::LengthType source = inputs.length() != 0u ? impl::keyedSlot(graph.phases(), inputs[0]) : n2io::kInvalidSlot;
    return source == n2io::kInvalidSlot ? NextNeed{Step::Refused, 0u} : NextNeed{Step::Need, source};
}

// Unites the settled set of `need` into the frame's; an unrestricted need
// leaves the frame's node unrestricted.
void AffectedJointsWalk::absorb(Frame* frame, n2io::LengthType need) {
    if (states[static_cast<std::size_t>(need)] == State::Unrestricted) {
        frame->unrestricted = true;
    }
    if (frame->unrestricted) {
        return;
    }
    IdSet& set = sets[static_cast<std::size_t>(frame->node)];
    const IdSet& from = sets[static_cast<std::size_t>(need)];
    if (frame->kind == Kind::Split) {
        filterSplit(frame->node, from, &set);
    } else {
        unite(&set, from, &scratch);
    }
}

// Settles the node of the frame at the path's end, every need read, into
// the frame below it.
void AffectedJointsWalk::finish() {
    const Frame done = path.back();
    path.pop_back();
    states[static_cast<std::size_t>(done.node)] = done.unrestricted ? State::Unrestricted : State::Characterised;
    if (!path.empty()) {
        absorb(&path.back(), done.node);
    }
}

// membersOf refuses nothing here: the enumerator is given, Transitive with
// Slot is a valid configuration and the part is keyed.
const IdSet& AffectedJointsWalk::partJoints(n2io::LengthType part) {
    IdSet& joints = partSets[static_cast<std::size_t>(part)];
    if (partSettled[static_cast<std::size_t>(part)] == 0u) {
        JointCollector collector{&joints};
        N2IO_UNUSED(membersOf(*fragment, partIds[part], dna3::objects::Joint, Traversal::Transitive, Order::Slot, &collector));
        settleSet(&joints);
        partSettled[static_cast<std::size_t>(part)] = 1u;
    }
    return joints;
}

// The joints of every part listing the split joint at `splitJoint`.
const IdSet& AffectedJointsWalk::splitJointJoints(n2io::LengthType splitJoint) {
    IdSet& joints = splitJointSets[static_cast<std::size_t>(splitJoint)];
    if (splitJointSettled[static_cast<std::size_t>(splitJoint)] == 0u) {
        unitePartsOf(splitJointParts.of(splitJoint), &joints);
        splitJointSettled[static_cast<std::size_t>(splitJoint)] = 1u;
    }
    return joints;
}

void AffectedJointsWalk::unitePartsOf(av::ConstArrayView<n2io::LengthType> parts, IdSet* into) {
    for (const n2io::LengthType part : parts) {
        unite(into, partJoints(part), &scratch);
    }
}

// `base` less what the Split at `slot` does not keep, into `into`.
void AffectedJointsWalk::filterSplit(n2io::LengthType slot, const IdSet& base, IdSet* into) {
    keep.clear();
    drop.clear();
    const IdColumn listed = slot < splitJointLists.length() ? splitJointLists[slot] : IdColumn{};
    for (n2io::LengthType i = 0; i < listed.length(); ++i) {
        const n2io::LengthType s = impl::keyedSlot(splitJointIds, listed[i]);
        if (s == n2io::kInvalidSlot || s >= multipliers.length()) {
            continue;
        }
        unite(multipliers[s] != 0.0f ? &keep : &drop, splitJointJoints(s), &scratch);
    }
    scratch.clear();
    std::set_difference(keep.begin(), keep.end(), drop.begin(), drop.end(), std::back_inserter(scratch), idLess);
    into->clear();
    std::set_intersection(scratch.begin(), scratch.end(), base.begin(), base.end(), std::back_inserter(*into), idLess);
}

N2IO_IGNORE_USELESS_CAST_POP

// Whether a scratch per entry of every table the walk reads is addressable.
// The phase table sizes two nodes a slot.
bool scratchesHold(const dna3::Fragment& fragment) {
    const IdColumn phases = fragment.expressionPhases().ids();
    return phases.length() <= SIZE_MAX / 2u && impl::scratchHolds(fragment.parts().ids()) &&
           impl::scratchHolds(fragment.splitJoints().ids()) && impl::scratchHolds(fragment.psdDefinitions().ids()) &&
           impl::scratchHolds(fragment.expressions().expressionPhaseIds());
}

// The verdict both forms reach before the walk: Ok to walk.
Status walkVerdict(const dna3::Fragment& fragment, const AffectedJointsEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Status::NullArgument;
    }
    if (impl::unitsUnfetched(fragment, kTables)) {
        return Status::Incomplete;
    }
    return Status::Ok;
}

}  // namespace

Result affectedJointsOf(const dna3::Fragment& fragment,
                        n2io::PersistentId phase,
                        AffectedJointsEnumerator* enumerator,
                        dna3::MemoryResource* memRes) {
    const Status gate = walkVerdict(fragment, enumerator);
    if (gate != Status::Ok) {
        return Result{gate, 0u};
    }
    const n2io::LengthType slot = impl::keyedSlot(fragment.expressionPhases().ids(), phase);
    if (slot == n2io::kInvalidSlot) {
        return Result{Status::InvalidTarget, 0u};
    }
    if (!scratchesHold(fragment)) {
        return Result{Status::ValidationFailed, 0u};
    }
    AffectedJointsWalk walk{fragment, pma::PolyAllocator<char>{memRes}};
    if (!walk.settle(slot)) {
        return Result{Status::CorrectiveChainBroken, 0u};
    }
    impl::Delivery delivery;
    walk.deliver(slot, enumerator, &delivery);
    return delivery.verdict();
}

Result affectedJoints(const dna3::Fragment& fragment, AffectedJointsEnumerator* enumerator, dna3::MemoryResource* memRes) {
    const Status gate = walkVerdict(fragment, enumerator);
    if (gate != Status::Ok) {
        return Result{gate, 0u};
    }
    if (!scratchesHold(fragment)) {
        return Result{Status::ValidationFailed, 0u};
    }
    AffectedJointsWalk walk{fragment, pma::PolyAllocator<char>{memRes}};
    const IdColumn& ids = walk.phases();
    for (n2io::LengthType p = 0; p < ids.length(); ++p) {
        if (impl::keyedSlot(ids, ids[p]) == p && !walk.settle(p)) {
            return Result{Status::CorrectiveChainBroken, 0u};
        }
    }
    impl::Delivery delivery;
    for (n2io::LengthType p = 0; p < ids.length() && !delivery.stopped; ++p) {
        walk.deliver(p, enumerator, &delivery);
    }
    return delivery.verdict();
}

}  // namespace dna3algo
