// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The referrer kernel: the one reading of a scope's declared reference
// cells as references to queried objects. It rides the engine's edge
// projection and admits the cells whose value `targets` contains; the
// public `referrers` query reads through it, Remove's detach edits through
// it, and Remove asks through it which cells of a fragment it may not write
// the detach would be offered.

#include <n2io/Introspect.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

namespace dna3algo {
namespace impl {

// The verdict an engine capability takes back from onEdge, and the one
// that passes a cell by.
template<class TCapability>
struct EdgeVerdict;

template<>
struct EdgeVerdict<n2io::ReferenceVisitor> {
    using type = bool;

    static bool pass() {
        return true;
    }
};

template<>
struct EdgeVerdict<n2io::ReferenceEditor> {
    using type = n2io::ReferenceAction;

    static n2io::ReferenceAction pass() {
        return n2io::ReferenceAction::Keep;
    }
};

// Whether the edit capability is offered a cell of the column: the engine
// passes an AllowUnresolved one by, which the read capability delivers. A
// read standing in for an edit asks this of each cell.
inline bool offeredToEdit(const n2io::ReferenceMetadata& metadata) {
    return !n2io::anyOf(metadata.flags, n2io::RefFlags::AllowUnresolved);
}

// A single queried object. `contains` is the walk's per-cell predicate:
// by reference, since a copy per visited cell costs the referrers query a
// measured fifth on a suite rig.
struct OneTarget {
    n2io::PersistentId id;

    bool contains(const n2io::PersistentId& ref) const {
        return ref == id;
    }
};

// The capability's edge event on the walk TDerived: the read kind's
// onReference checks the topology inline, one virtual call per cell, the
// editor's onEdge is the engine's own; both reach TDerived::edge.
template<class TCapability, class TDerived>
struct EdgeCells;

template<class TDerived>
struct EdgeCells<n2io::ReferenceVisitor, TDerived> : n2io::ReferenceVisitor {
    bool onReference(const n2io::PersistentId& owner,
                     const n2io::PersistentId& ref,
                     n2io::ReferenceTopology topology,
                     const n2io::ReferenceMetadata& metadata) override {
        return topology != n2io::ReferenceTopology::Edge || static_cast<TDerived*>(this)->edge(owner, ref, metadata);
    }
};

template<class TDerived>
struct EdgeCells<n2io::ReferenceEditor, TDerived> : n2io::ReferenceEditor {
    n2io::ReferenceAction onEdge(const n2io::PersistentId& owner,
                                 const n2io::PersistentId& ref,
                                 const n2io::ReferenceMetadata& metadata) override {
        return static_cast<TDerived*>(this)->edge(owner, ref, metadata);
    }
};

// The walk over every declared reference edge of a scope, on the engine
// capability TCapability (ReferenceVisitor reads, ReferenceEditor
// edits): an edge whose value `targets->contains` reaches
// `(*onReferrer)(owner, ref, metadata, unit)`, which answers the
// capability's verdict; every other cell passes. `unit` is the key of the
// unit being walked. Both collaborators outlive the walk: the caller owns
// them.
template<class TCapability, class TTargets, class TOnReferrer>
struct ReferrerWalk : EdgeCells<TCapability, ReferrerWalk<TCapability, TTargets, TOnReferrer>> {
    const TTargets* targets;
    TOnReferrer* onReferrer;
    n2io::UnitKey unit;

    ReferrerWalk(const TTargets* targets_, TOnReferrer* onReferrer_) :
        targets{targets_},
        onReferrer{onReferrer_},
        unit{} {
    }

    void onUnitBegin(n2io::UnitKey key) override {
        unit = key;
    }

    typename EdgeVerdict<TCapability>::type edge(const n2io::PersistentId& owner,
                                                 const n2io::PersistentId& ref,
                                                 const n2io::ReferenceMetadata& metadata) {
        if (!targets->contains(ref)) {
            return EdgeVerdict<TCapability>::pass();
        }
        return (*onReferrer)(owner, ref, metadata, unit);
    }
};

}  // namespace impl
}  // namespace dna3algo
