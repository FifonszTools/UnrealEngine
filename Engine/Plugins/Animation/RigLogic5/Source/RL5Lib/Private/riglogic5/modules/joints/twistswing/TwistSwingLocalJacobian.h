// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Status.h"

namespace rl5 {

struct TwistSwingChunk;
class TwistComputeUnit;
class SwingComputeUnit;

namespace twistswing {

// One arm of the local Jacobian over one rotation family: the twist and the swing law's rows over one chunk's entries
// for the lane `lane`, read from the Transform values `transforms`, the lanes `stride` apart.
struct JacobianKernels {
    Result (*twist)(const TwistComputeUnit& unit,
                    const TwistSwingChunk& chunk,
                    const float* transforms,
                    Lane stride,
                    Lane lane,
                    LocalJacobian* out);
    Result (*swing)(const SwingComputeUnit& unit,
                    const TwistSwingChunk& chunk,
                    const float* transforms,
                    Lane stride,
                    Lane lane,
                    LocalJacobian* out);
};

JacobianKernels jacobianKernelsPrecise(RotationType rotationType);
JacobianKernels jacobianKernelsFast(RotationType rotationType);

}  // namespace twistswing

// The arm the module's features resolved, over the rotation family the Transform space holds.
class TwistSwingLocalJacobian : public LocalJacobian {
public:
    TwistSwingLocalJacobian(const twistswing::JacobianKernels& kernels_, MemoryResource* memRes);
    ~TwistSwingLocalJacobian() override;

    twistswing::JacobianKernels kernels;
};

}  // namespace rl5
