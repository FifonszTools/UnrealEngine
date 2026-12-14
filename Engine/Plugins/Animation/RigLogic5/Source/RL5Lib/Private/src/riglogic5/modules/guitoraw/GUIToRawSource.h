// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

// The mapping set's share at one unit id of a fragment, whichever resident fragment holds the set: the
// entries of the GUIToRawMappings unit there that name the set and a control to drive (a null id drives
// nothing), in stored order, as a conditional table's columns; the inputs the GUI controls they read, one
// per control and a further one per span of one (input, output) pair that an entry of the set naming no
// control parts, so the table's interval groups are the spans the unit stores; the outputs the raw
// controls of the fragment's rawControlIdTable unit there in slot order, driven or not, then every other
// control an entry names, in first-named order. An entry names its controls by id, so they may be any
// fragment's. A raw control of another fragment that no entry names is no output and stays the host's
// input, where one of this fragment's unit is stored zero. Under a set with no entry at `unit` or at
// a chunk whose stated set holds every LOD of `unit`'s in the fragment the unit is no share of it, its raw controls the
// host's as without a set but for one an entry elsewhere names. Whether such a chunk's unit holds an entry is what the
// GUIToRaw unit `published` holds at its id kept of it, else read from the unit, NotResident where it is listed and not
// loaded; `captured`, where not null, receives it of the unit at `unit`. A chunk stating no LOD reads nothing. Refused:
// more rows or outputs than the uint16 indices (ModuleRefused).
struct GUIToRawSource {
    Vector<PersistentId> inputs;            // per table input: the GUI control                     (identity)  [g0 g3 g0]
    Vector<PersistentId> outputs;           // per table output: the raw control, driven or not     (identity)  [r2 r0]
    Vector<std::uint16_t> inputIndices;     // per row: the table input it reads                                [0 1 2]
    Vector<std::uint16_t> outputIndices;    // per row: the table output it drives                              [0 0 1]
    Vector<float> fromValues;               // per row: the band's low end                                      [0.0]
    Vector<float> toValues;                 // per row: the band's high end                                     [1.0]
    Vector<float> slopeValues;              // per row                                                          [1.0]
    Vector<float> cutValues;                // per row                                                          [0.0]
    Vector<std::uint16_t> storesAt;         // per LOD to its chunk's span's end, every output, ascending       [0 1 | 0 1]
    Vector<std::uint32_t> storesAtOffsets;  // per LOD: its range of storesAt, one past the last LOD            [0 2 4]

    explicit GUIToRawSource(MemoryResource* memRes);

    Result read(const Fragment& fragment,
                ConstArrayView<const ComputeUnit*> published,
                GUIToRawComputeUnit* captured,
                PersistentId guiMapping,
                n2io::UnitId unit);
};

// Whether `fragment` holds the configured mapping set, as data 1 or 0: what its GUIToRaw Singleton unit `singleton`
// holds; with none, 0 where the fragment lists no guiIdTable unit and NotResident where it lists one, whose Singleton
// unit is published first.
Result holdsMappingSet(const Fragment& fragment, const ComputeUnit* singleton);

}  // namespace rl5
