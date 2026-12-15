// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/DNAImpl.h"
#include "dna3/FragmentImpl.h"
#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"

#include <n2io/Buffer.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>

namespace dna3 {

namespace {

const Fragment* pickFragment(const pma::Vector<Fragment*>& fragments,
                             n2io::UnitType type,
                             n2io::UnitId id,
                             ResolvePolicy policy) {
    const Fragment* chosen = nullptr;
    for (const auto* frag : fragments) {
        if (!frag->unit(type, id)) {
            continue;
        }
        switch (policy) {
        case ResolvePolicy::FindFirst:
            if (chosen == nullptr) {
                chosen = frag;
            }
            break;
        case ResolvePolicy::FindLast:
            chosen = frag;
            break;
        }
    }
    return chosen;
}

}  // namespace

const Fragment* DNA::resolve(n2io::UnitType type, n2io::UnitId id, ResolvePolicy policy) const {
    return pickFragment(pImpl->fragments, type, id, policy);
}

}  // namespace dna3
