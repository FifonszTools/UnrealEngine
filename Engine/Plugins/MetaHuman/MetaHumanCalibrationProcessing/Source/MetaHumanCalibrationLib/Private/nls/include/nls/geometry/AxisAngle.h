// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Axis-angle <-> rotation matrix, the exp and log maps of SO(3). Exactly equivalent to 
// the cv::Rodrigues pair for any input that IS a rotation.
// See RotationMatrixToVector for the off-SO(3) case where cv::Rodrigues is more forgiving.

#include <carbon/Common.h>
#include <geo/Math.h>

CARBON_DISABLE_EIGEN_WARNINGS
#include <Eigen/Geometry>
CARBON_REENABLE_WARNINGS

#include <limits>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * Rotation vector (axis * angle) to rotation matrix -- the cv::Rodrigues forward direction.
 *
 * Below kSmallestAngle the result is identity, which is both the correctly rounded answer and what
 * cvRodrigues2 returns at the same threshold. There is no axis to normalize at exactly zero, and
 * just above it the rotation is smaller than the matrix can carry.
 *
 * A NaN rotation vector returns identity rather than propagating. That is not a guarantee so much
 * as a consequence: these libs build with /fp:fast, which licenses the compiler to assume NaN does
 * not occur, so `theta <= k` and `!(theta > k)` compile to the same thing and no formulation here
 * can decide the question. Screen for non-finite input before calling if it matters.
 */
template <class T>
Eigen::Matrix<T, 3, 3> RotationVectorToMatrix(const Eigen::Vector3<T>& rotationVector)
{
    /**
     * DBL_EPSILON regardless of T, which is cvRodrigues2's own constant -- it compares against
     * DBL_EPSILON whether the data is CV_32F or CV_64F.
     *
     * std::numeric_limits<T>::epsilon() would read more naturally and would be wrong at T = float:
     * 1.19e-7, nine orders of magnitude wider than OpenCV's, wide enough to collapse rotations whose
     * off-diagonal terms are perfectly representable in float and which cv::Rodrigues resolves.
     */
    constexpr T kSmallestAngle = T(std::numeric_limits<double>::epsilon());

    const T theta = rotationVector.norm();
    if (!(theta > kSmallestAngle))
    {
        return Eigen::Matrix<T, 3, 3>::Identity();
    }
    return Eigen::AngleAxis<T>(theta, rotationVector / theta).toRotationMatrix();
}

/**
 * Rotation matrix to rotation vector (axis * angle) -- the cv::Rodrigues inverse direction.
 *
 * @p rotationMatrix is assumed to BE a rotation. cv::Rodrigues is more forgiving here: it
 * SVD-orthonormalizes its input first, so it accepts a matrix that has drifted off SO(3). Project
 * with ProjectToClosestRotationMatrix (nls/geometry/RotationManifold.h) beforehand if that matters.
 */
template <class T>
Eigen::Vector3<T> RotationMatrixToVector(const Eigen::Matrix<T, 3, 3>& rotationMatrix)
{
    const Eigen::AngleAxis<T> angleAxis(rotationMatrix);
    return angleAxis.axis() * angleAxis.angle();
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
