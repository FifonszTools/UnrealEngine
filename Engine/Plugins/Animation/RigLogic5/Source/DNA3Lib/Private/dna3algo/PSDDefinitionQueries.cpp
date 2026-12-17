// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/PhaseGraph.h"

#include <dna3/views/ExpressionPhases.h>

namespace dna3algo {
namespace impl {

Result deliverControlDefinitions(const dna3::Fragment& fragment,
                                 PSDDefinitionEnumerator* enumerator,
                                 const pma::PolyAllocator<char>& alloc) {
    PhaseGraph graph{fragment, alloc};
    const auto phases = fragment.expressionPhases();
    const auto ids = phases.ids();
    const auto driving = phases.drivingControlIds();
    const n2io::LengthType numEntries = ids.length() < driving.length() ? ids.length() : driving.length();
    const IdColumn& definitions = graph.definitions().ids;
    Delivery delivery;
    for (n2io::LengthType p = 0; p < numEntries && !delivery.stopped; ++p) {
        if (isNull(ids[p]) || isNull(driving[p])) {
            continue;
        }
        const n2io::LengthType definition = graph.definitionThrough(p).definition;
        if (definition != n2io::kInvalidSlot) {
            ++delivery.delivered;
            delivery.stopped = !enumerator->visit(driving[p], definitions[definition]);
        }
    }
    return delivery.verdict();
}

}  // namespace impl
}  // namespace dna3algo
