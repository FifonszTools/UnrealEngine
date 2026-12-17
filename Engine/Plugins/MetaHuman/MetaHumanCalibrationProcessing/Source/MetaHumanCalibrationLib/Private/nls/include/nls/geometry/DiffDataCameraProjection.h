// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Camera.h>
#include <geo/Math.h>
#include <nls/DiffDataMatrix.h>
#include <nls/geometry/DiffDataAffine.h>

#include <type_traits>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * Projects the input points into the image of \p camera and also calculates the Jacobian (automatic differentiation). These were
 * member functions of the old solver library's Camera; the camera type is now the geometry module's, which does not know DiffData.
 *
 * px = (K(0,0) * p[0] + K(0, 1) * p[1] + K(0,2)) / p[2]
 * py = (K(1,1) * p[1] + K(1,2)) / p[2]
 */
template <bool withExtrinsics, class T>
DiffDataMatrix<T, 2, -1> Project(const geo::Camera<T>& camera, const DiffDataMatrix<std::type_identity_t<T>, 3, -1>& pts)
{
    if constexpr (withExtrinsics)
    {
        return Project<false>(camera, DiffDataAffine<T, 3, 3>(camera.Extrinsics()).Transform(pts));
    }
    else
    {
        const int numPts = pts.Cols();
        JacobianConstPtr<T> Jacobian;
        Vector<T> values(numPts * 2);
        Eigen::Map<Eigen::Matrix<T, 2, -1>> pixs(values.data(), 2, numPts);

        std::vector<Eigen::Triplet<T>> triplets;

        const auto& fx = camera.Intrinsics()(0, 0);
        const auto& skew = camera.Intrinsics()(0, 1);
        const auto& cx = camera.Intrinsics()(0, 2);
        const auto& fy = camera.Intrinsics()(1, 1);
        const auto& cy = camera.Intrinsics()(1, 2);

        for (int i = 0; i < numPts; i++)
        {
            const T x = pts.Matrix()(0, i);
            const T y = pts.Matrix()(1, i);
            const T z = pts.Matrix()(2, i);
            const T invZ = T(1) / z;
            const T xn = x * invZ;
            const T yn = y * invZ;
            pixs(0, i) = fx * xn + skew * yn + cx;
            pixs(1, i) = fy * yn + cy;
            if (pts.HasJacobian())
            {
                triplets.push_back(Eigen::Triplet<T>(2 * i + 0, 3 * i + 0, fx * invZ));
                triplets.push_back(Eigen::Triplet<T>(2 * i + 0, 3 * i + 1, skew * invZ));
                triplets.push_back(Eigen::Triplet<T>(2 * i + 0, 3 * i + 2, (-fx * xn - skew * yn) * invZ));
                triplets.push_back(Eigen::Triplet<T>(2 * i + 1, 3 * i + 1, fy * invZ));
                triplets.push_back(Eigen::Triplet<T>(2 * i + 1, 3 * i + 2, -fy * yn * invZ));
            }
        }

        if (pts.HasJacobian())
        {
            SparseMatrix<T> localJacobian(2 * numPts, 3 * numPts);
            localJacobian.setFromTriplets(triplets.begin(), triplets.end());
            Jacobian = pts.Jacobian().Premultiply(localJacobian);
        }

        return DiffDataMatrix<T, 2, -1>(2, numPts, DiffData<T>(std::move(values), Jacobian));
    }
}

//! see Project<withExtrinsics>(camera, pts)
template <class T>
DiffDataMatrix<T, 2, -1> Project(const geo::Camera<T>& camera, const DiffDataMatrix<std::type_identity_t<T>, 3, -1>& pts, bool withExtrinsics)
{
    if (withExtrinsics)
    {
        return Project<true>(camera, pts);
    }
    else
    {
        return Project<false>(camera, pts);
    }
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
