// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Pipeline.h"

#include "dna3algo/Analysis.h"

namespace dna3algo {

// A translation unit of their own, so the Pipeline and pass constructors
// are out-of-line calls here in any build but a unity one: gcc 6 and 7
// null-check the placement new inside one, and gcc 7 reports
// -Wnull-dereference where it inlines one ahead of the object's first use
// with no branch between.
Result remove(dna3::Fragment* fragment,
              const Select& select,
              OnEmpty onEmpty,
              DiagnosticSink* sink,
              dna3::MemoryResource* memRes) {
    Pipeline p{memRes};
    p.add(Select{select}).add(Remove{onEmpty});
    return p.run(fragment, sink);
}

Result reparent(dna3::Fragment* fragment,
                const Select& select,
                n2io::PersistentId parent,
                OnEmpty onEmpty,
                DiagnosticSink* sink,
                dna3::MemoryResource* memRes) {
    Pipeline p{memRes};
    p.add(Select{select}).add(Reparent{parent, onEmpty});
    return p.run(fragment, sink);
}

Result keepOnly(dna3::Fragment* fragment,
                n2io::ObjectType type,
                av::ConstArrayView<n2io::PersistentId> keepIds,
                DiagnosticSink* sink,
                dna3::MemoryResource* memRes) {
    return remove(fragment, Select{memRes}.type(type).excluding(keepIds), OnEmpty::Ignore, sink, memRes);
}

Result removeUnreachable(dna3::Fragment* fragment,
                         av::ConstArrayView<n2io::PersistentId> roots,
                         DiagnosticSink* sink,
                         dna3::MemoryResource* memRes) {
    return remove(fragment, Select{memRes}.unreferencedBy(roots), OnEmpty::Ignore, sink, memRes);
}

Result pruneDeltas(dna3::Fragment* fragment,
                   const DeltaPruningThresholds* thresholds,
                   DiagnosticSink* sink,
                   dna3::MemoryResource* memRes) {
    Pipeline p{memRes};
    p.add(PruneDeltas{thresholds});
    return p.run(fragment, sink);
}

Result removeObject(dna3::Fragment* fragment, n2io::PersistentId id, DiagnosticSink* sink, dna3::MemoryResource* memRes) {
    if (impl::isNull(id)) {
        return Result{Status::NullArgument, 0};
    }
    return remove(fragment, Select{memRes}.ids(av::ConstArrayView<n2io::PersistentId>{&id, 1u}), OnEmpty::Refuse, sink, memRes);
}

Result reparentJoints(dna3::Fragment* fragment,
                      av::ConstArrayView<n2io::PersistentId> joints,
                      n2io::PersistentId parent,
                      DiagnosticSink* sink,
                      dna3::MemoryResource* memRes) {
    return reparent(fragment, Select{memRes}.ids(joints), parent, OnEmpty::Ignore, sink, memRes);
}

}  // namespace dna3algo
