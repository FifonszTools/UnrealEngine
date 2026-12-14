// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

// One psdControlIdTable unit's controls, each the net of its own inputs and multipliers, in authored order;
// every one is active at each LOD of the set the unit's chunk states; a chunk stating no LOD reads as none. Refused
// (ModuleRefused), before any control is read, a column shorter than the unit's ids and a multipliers row
// shorter than its inputs (n2io's Buffer indexes without a bound in release, and DNA3's UnitLayout gate
// admits a declared column absent beside populated rows) and inputs listed past a 32-bit length, before a list is
// taken; more controls or positions than the uint16
// tables index (a 65536th position would alias PortObjects' kNoPosition, and reserve's slot ceiling
// refuses first). The fragment passed dna3algo::validate: no input is a PSD control active at a LOD of the control that
// reads it (PSDControlDependencyChain), and a control defined in two units is DuplicateDefinition.
struct PSDSource {
    Vector<PSDNet> nets;                  // per control, in authored order                           [{0,2,1} {2,0,0}]
    Vector<PersistentId> outputs;         // per control: its id                           (identity)  [id(p0) id(p2)]
    PortObjects inputs;                   // the controls named, first appearance; `positions` per input
    Vector<std::uint16_t> netsAt;         // per LOD to its chunk's span's end, every control, ascending [0 1 | 0 1]
    Vector<std::uint32_t> netsAtOffsets;  // per LOD: its range of netsAt, one past the last LOD       [0 2 4]

    explicit PSDSource(MemoryResource* memRes);

    // `unit` is a Ready psdControlIdTable unit of the fragment.
    Result read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit);
};

}  // namespace rl5
