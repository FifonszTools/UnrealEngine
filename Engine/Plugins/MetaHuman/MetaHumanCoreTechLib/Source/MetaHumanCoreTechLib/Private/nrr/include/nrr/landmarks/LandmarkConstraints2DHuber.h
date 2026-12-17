// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <nrr/landmarks/LandmarkConstraints2D.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * The rows of LandmarkConstraints2D::SetupLandmarkConstraints(), SetupCurveConstraints() and SetupContourConstraints() for
 * the target landmarks of a LandmarkConstraints2D, with an IRLS Huber: a row with a pixel residual above huberPixels is
 * down-weighted to the Huber loss (huberPixels 0: the rows as LandmarkConstraints2D gives them).
 *
 * The rows are separate functions in their own source file, and not an option of LandmarkConstraints2D, on purpose: a
 * statement added to the row functions of LandmarkConstraints2D changes the code the compiler generates for them (fast
 * floating point), and with it the results of every fit that uses them.
 */
template <class T>
class LandmarkConstraints2DHuber
{
public:
    using MeshType = typename LandmarkConstraintsBase<T>::MeshType;

    //! @see LandmarkConstraints2D::SetupLandmarkConstraints
    static void SetupLandmarkConstraints(const LandmarkConstraints2D<T>& constraints,
                                         const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                         const Eigen::Matrix<T, 3, -1>& vertices,
                                         const MeshLandmarks<T>* meshLandmarks,
                                         const MeshType meshType,
                                         const T huberPixels,
                                         VertexConstraints<T, 2, 3>& landmarkVertexConstraints);

    //! @see LandmarkConstraints2D::SetupCurveConstraints
    static void SetupCurveConstraints(const LandmarkConstraints2D<T>& constraints,
                                      const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                      const Eigen::Matrix<T, 3, -1>& vertices,
                                      const MeshLandmarks<T>* meshLandmarks,
                                      const MeshType meshType,
                                      const T huberPixels,
                                      VertexConstraints<T, 1, 3>& curveVertexConstraints);

    //! @see LandmarkConstraints2D::SetupContourConstraints
    static void SetupContourConstraints(const LandmarkConstraints2D<T>& constraints,
                                        const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                        const Eigen::Matrix<T, 3, -1>& vertices,
                                        const Eigen::Matrix<T, 3, -1>& normals,
                                        const MeshLandmarks<T>* meshLandmarks,
                                        const MeshType meshType,
                                        const T huberPixels,
                                        VertexConstraints<T, 1, 2>& contourVertexConstraints);
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
