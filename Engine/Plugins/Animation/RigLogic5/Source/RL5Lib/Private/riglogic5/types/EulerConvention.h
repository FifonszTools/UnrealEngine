// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <tdm/Types.h>

namespace rl5 {

// How an Euler rig's Transform space spells a rotation: the descriptor's sequence, signs and unit.
struct EulerConvention {
    tdm::rot_seq sequence;
    tdm::rot_sign signs;
    bool degrees;
};

}  // namespace rl5
