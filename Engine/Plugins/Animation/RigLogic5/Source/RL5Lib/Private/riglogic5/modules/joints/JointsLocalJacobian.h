// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"

namespace rl5 {

class JointsLocalJacobian;

namespace joints {

// One arm of the local Jacobian, a group's rows from the lane's inputs in `out`'s scratch: `linear` a Linear group's
// that converts rotations, `quaternion` a Quaternion group's, under an Euler or a quaternion rig; each states every
// quad it holds, stored or composed: a writer behind a chunk that stores composes onto it.
struct JacobianKernels {
    Result (*linear)(const JointsComputeUnit& unit, const JointGroup& group, JointsLocalJacobian* out);
    Result (*quaternion)(const JointsComputeUnit& unit, const JointGroup& group, bool quaternionRig, JointsLocalJacobian* out);
};

JacobianKernels jacobianKernelsPrecise();
JacobianKernels jacobianKernelsFast();

}  // namespace joints

// The arm the module's features resolved and what one group of the unit is differentiated through, each as long as the
// unit's group needing the most of it: a Linear group's column read through its kernel and, where its rotations
// convert, the lane's rows and each quad's slopes over its Euler triple; a Quaternion group's deltas and one joint's
// blends, column by column.
class JointsLocalJacobian : public LocalJacobian {
public:
    JointsLocalJacobian(const JointsComputeUnit& unit, const joints::JacobianKernels& kernels_, MemoryResource* memRes);
    ~JointsLocalJacobian() override;

    Vector<float> ones;           // per gathered column: the input every column reads  [1 1 1]
    Vector<float> weights;        // per scratch row: the weight of the column in flight  [0.5 0 -2]
    AlignedVector<float> inputs;  // per gathered column: the lane's value of its control  [0.25 0 1]
    AlignedVector<float> values;  // per scratch row: the lane's row, the quads past the rows  [0.1 0 -0.3 | x y z w]
    Vector<float> quadSlopes;     // per converted rotation: d(x y z w) / d(its Euler x y z), a component a row  [12 floats]
    Vector<float> deltas;         // per column, per joint: the stored delta  [x y z w | x y z w]
    Vector<float> blends;   // per column: one joint's blend, then its slope over the column's weight  [x y z w | dx dy dz dw]
    Vector<float> blended;  // per column: one joint's product of the blends of the columns before it  [x y z w]
    // Declared last: ahead of the scratch it costs a converting group an instruction a column (measured, gcc-11).
    joints::JacobianKernels kernels;
};

}  // namespace rl5
