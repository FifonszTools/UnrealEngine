// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/Joints.h"
#include "riglogic5/modules/Twist.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <dna3/DNA.h>
#include <dna3/Schema.h>
#include <dna3/views/Swings.h>
#include <dna3/views/Twists.h>
#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace rl5 {

static_assert(sizeof(dna3::TwistWeight) == 2ul * sizeof(float), "TwistSwingSource reads every field of the weight record");

// The id table a weight record belongs to, its view, the unit types its outputs' write stands after and the
// axes an entry with a driver and outputs compiles under: TwistWeight the twists, float the swings.
template<typename TWeight>
struct TwistSwingTable;

template<>
struct TwistSwingTable<dna3::TwistWeight> {
    static constexpr UnitType unitType = dna3::units::twistIdTable;
    static constexpr UnitType compiledUnitType = units::compiledTwist;
    using IdTableUnit = dna3::format::TwistIdTableUnit;

    static constexpr const char* compiledUnitLabel() {
        return "compiledTwist";
    }

    static After writesAfter() {
        return after<modules::Joints>();
    }

    // The twist kernels index a rotation's slots by the axis.
    static bool admits(dna3::TwistAxis axis) {
        return (axis >= dna3::TwistAxis::X) && (axis <= dna3::TwistAxis::Z);
    }

    static dna3::Twists<dna3::ReadOnly> view(const Fragment& fragment, n2io::UnitId unit) {
        return fragment.twists(unit);
    }
};

template<>
struct TwistSwingTable<float> {
    static constexpr UnitType unitType = dna3::units::swingIdTable;
    static constexpr UnitType compiledUnitType = units::compiledSwing;
    using IdTableUnit = dna3::format::SwingIdTableUnit;

    static constexpr const char* compiledUnitLabel() {
        return "compiledSwing";
    }

    static After writesAfter() {
        return after<modules::Joints, modules::Twist>();
    }

    // The swing kernels select by the axis and index nothing.
    static bool admits(dna3::TwistAxis /*unused*/) {
        return true;
    }

    static dna3::Swings<dna3::ReadOnly> view(const Fragment& fragment, n2io::UnitId unit) {
        return fragment.swings(unit);
    }
};

// One entry as authored, the views valid inside the compile that reads them; `driver` is the first input
// joint (DNA3's NumTwistInputs and NumSwingInputs refuse a second), null where the entry has none.
struct TwistSwingEntrySource {
    PersistentId driver;
    n2io::Buffer<const PersistentId> outputs;
    dna3::TwistAxis axis;
    dna3::BlendType form;
};

// One twistIdTable or swingIdTable unit's entries in ordinal order, `weights[e]` entry e's row. `read` answers
// NotResident while the table or jointIdTable at `unit` is listed but not loaded, Ok with no entries
// where the id has no unit of its own, and refuses (ModuleRefused), before any entry is read, a column shorter
// than the unit's ids (n2io's Buffer indexes without a bound in release, and DNA3's UnitLayout gate admits a
// declared column absent beside populated rows) and a blend weights row shorter than its outputs (the outputs
// past it would be declared written and never written); longer columns and rows are read up to the ids and
// the outputs. An entry without a driver or without outputs is listed as such and compiles to nothing.
template<typename TWeight>
struct TwistSwingSource {
    Vector<TwistSwingEntrySource> entries;
    Vector<n2io::Buffer<const TWeight>> weights;

    explicit TwistSwingSource(MemoryResource* memRes);

    Result read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit);
};

using TwistSource = TwistSwingSource<dna3::TwistWeight>;
using SwingSource = TwistSwingSource<float>;

extern template struct TwistSwingSource<dna3::TwistWeight>;
extern template struct TwistSwingSource<float>;

}  // namespace rl5
