// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"

#include <cstddef>

namespace rl5 {

namespace rbf {

// One solve and its derivative, the buffers sized by `reserve` for the widest solver they serve: `weights[t]` the output
// weight of pose t, the kernel's own bits; `rows[t * numMetrics + r]` d(weights[t])/d(metric[r]), the metric's vector
// as the kernel's `solve` is handed it, before the metric's form, so a quaternion's four components are four
// independent inputs. The rest is working memory.
struct SolveJacobian {
    Vector<float> weights;
    Vector<double> rows;
    Vector<float> form;         // the metric's vector in the metric's form                   [numMetrics]
    Vector<double> formRows;    // d(form)/d(metric), a 4 x 4 block per quaternion            [numMetrics / 4 x 16]
    Vector<float> kernel;       // per pose: the kernel weight                                [numPoses]
    Vector<double> kernelRows;  // d(kernel weight of pose j)/d(form[r])                      [numPoses x numMetrics]
    Vector<double> weightRows;  // d(weights[t])/d(form[r])                                   [numPoses x numMetrics]
    Vector<double> sumRow;      // d(sum of the output weights)/d(form[r])                    [numMetrics]

    explicit SolveJacobian(MemoryResource* memRes);
    void reserve(std::size_t numPoses, std::size_t numMetrics);
};

// Solves `metric` against the solver's tables in `values` as the kernel's one-lane `solve` does, operation for
// operation in float, and differentiates what it computed, in double from those floats. Where the solve is not smooth
// the derivative is that of the arm the floats took, zero where that arm is constant; `clampSlope` Keep keeps the slope
// through the Interpolative clamp to [0, 1], through a Linear, Cubic or Quintic kernel's clip at the radius and through
// the weight threshold's cut. An arc follows the chord the kernel's min took, the pose's to the input or to its
// negation, and has no slope where its half chord is cut at a half turn's. Two points have no arm to follow and
// answer zero under either policy: a driver exactly on a pose under a Gaussian, Exponential or Linear kernel, whose
// weight is a cone there (a solver starting on a pose gets no pull from that pose and moves by the others'); and a
// normalization over a sum that is zero or no number, where the solve's weights are zero.
void
differentiateSolve(const RBFSolver& solver, const float* values, const float* metric, ClampSlope clampSlope, SolveJacobian* out);

}  // namespace rbf

}  // namespace rl5
