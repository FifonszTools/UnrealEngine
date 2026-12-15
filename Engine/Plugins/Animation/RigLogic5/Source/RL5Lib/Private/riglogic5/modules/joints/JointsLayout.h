// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/JointsComputeModule.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/FloatArray.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// The block height `kernels` lay a group of `record`'s type and rows at.
std::uint32_t laidHeightOf(const format::CompiledJointGroup& record, const JointKernels& kernels);

// Places `laid`'s groups as their compile lays them under `kernels`: each record at laidHeightOf, its values from its
// walk's half block on, behind the group before it; the length of the values, the kernels' slack behind them. Zero,
// the records partly placed, where a group's walk outgrows JointTypes::SizeType or the values 32 bits. Each record's
// rows, columns, type and pairs are set.
std::size_t placeGroups(ArrayView<format::CompiledJointGroup> laid, const JointKernels& kernels);

// Whether every record of `laid` (bounded) is at the block height `kernels` lay it at: then a unit of the rig's storage
// type holding them is the compile's, byte for byte, its pairs merging as the height merges them.
bool laidAsRun(ConstArrayView<format::CompiledJointGroup> laid, const JointKernels& kernels);

// A cooked unit's groups (bounded) and their values, read in place: `floats` or `halves`, the array the unit
// populates. Its Quaternion groups' last blocks pad to the running kernels' rows (`validate` holds it).
struct CookedValues {
    ConstArrayView<format::CompiledJointGroup> groups;
    const float* floats;
    const std::uint16_t* halves;
};

// The groups `laid` placed by placeGroups for `kernels`, their values of the storage type `valueType`; the scratch
// of a lay-out from `memRes`.
struct RunningLayout {
    ConstArrayView<format::CompiledJointGroup> laid;
    JointKernels kernels;
    FloatingPointType valueType;
    MemoryResource* memRes;
};

// Lays `cooked`'s values again into `values`, sized and zeroed for `running`: each group read out of the cooked unit
// into row-major values as long as the largest group, halves where the cook and the rig hold halves, else floats (a
// half widened under a Float rig), its pairs' second columns doubled from their first or dropped where `running`'s
// height merges them otherwise (mergedPairsOf; confirmPairs held them equal bit for bit), then laid in the rig's storage
// type by the kernels' writer of the row-major type (BlockWriters; a float narrowed under Half Float, as the compile
// narrows): every group's type has one (recordBounded holds it). `values` is written, never null.
void layAgain(const CookedValues& cooked, const RunningLayout& running, FloatArray* values);

}  // namespace rl5
