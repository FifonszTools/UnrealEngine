// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/types/Status.h"

namespace rl5 {

// The Joints module's Singleton unit of `fragment` (kSingletonUnitId) into `target`: the fragment's deltaGroupIdTable as
// readDeltaGroups captures it, waiting while that is listed and not loaded; a fragment listing none keeps nothing.
Result compileJointsSingleton(const Fragment& fragment, JointsComputeUnit* target);

// Writes `source`'s delta group table into `fragment`'s compiled Joints Singleton unit at id 0.
Result dumpJointsSingleton(const JointsComputeUnit& source, Fragment* fragment);

// `target` from `fragment`'s compiled Joints Singleton unit at id 0, hostile bytes: refused (ModuleRefused) where its two
// arrays differ in length, a position is past the table or named twice, or the ids do not ascend as readDeltaGroups
// lays them.
Result restoreJointsSingleton(const Fragment& fragment, JointsComputeUnit* target);

// JointsSource::read's verdict on a block of rows naming `group`, which `fragment`'s Joints Singleton unit, `restored` or
// compiled from source, lacks: Ok where the block carries nothing. Defined apart from `read`, whose hot loops its body would
// otherwise lay out again.
Result lackedGroupVerdict(const Fragment& fragment, PersistentId group, bool restored);

}  // namespace rl5
