// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Camera.h>
#include <geo/Math.h>

#include <Eigen/SVD>

#include <limits>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

/**
 * Class to do mutli camera triangulation. Requires at least two points.
 * Supports triangulation via DLT as well as the more accurate nonlinear variant (which should be initialized by the linear version).
 * The nonlinear variant minimizes sum_i confidence_i * || project_i(X) - pixel_i ||^2 with Gauss-Newton steps (analytic Jacobian of the
 * pinhole projection), without a solver framework.
 */
template <class T>
class MultiCameraTriangulation
{
public:
    void SetCameras(const std::vector<Camera<T>>& cameras)
    {
        if (cameras.size() < 2)
        {
            CARBON_CRITICAL("multi camera triangulation requires at least 2 cameras");
        }
        m_cameras = cameras;
        m_Ps.clear();
        for (const Camera<T>& cam : cameras)
        {
            m_Ps.push_back(cam.Intrinsics() * cam.Extrinsics().Matrix().block(0, 0, 3, 4));
        }
    }

    Eigen::Vector3<T> Triangulate(const std::vector<Eigen::Vector2<T>>& pixels) const
    {
        if (pixels.size() != m_Ps.size())
        {
            CARBON_CRITICAL("size of pixels/confidences need to match the number of cameras in multicamera triangulation");
        }

        // solve with DLT
        Eigen::Matrix<T, -1, -1> A(2 * m_Ps.size(), 4);
        A.setZero();
        for (int i = 0; i < int(m_Ps.size()); i++)
        {
            A.row(2 * i + 0) = pixels[i][1] * m_Ps[i].row(2) - m_Ps[i].row(1);
            A.row(2 * i + 1) = m_Ps[i].row(0) - pixels[i][0] * m_Ps[i].row(2);
        }
        const Eigen::JacobiSVD<Eigen::MatrixX<T>> svd(A, Eigen::ComputeThinU | Eigen::ComputeThinV);
        Eigen::Vector4<T> result = svd.matrixV().col(3);
        return result.template head<3>() / result[3];
    }

    Eigen::Vector3<T> TriangulateNonlinear(const Eigen::Vector3<T>& initial, const std::vector<Eigen::Vector2<T>>& pixels,
                                           const std::vector<T>& confidences) const
    {
        if ((pixels.size() != confidences.size()) || (pixels.size() != m_cameras.size()))
        {
            CARBON_CRITICAL("size of pixels/confidences need to match the number of cameras in multicamera triangulation");
        }

        constexpr int maxIterations = 30;
        const T stepTolerance = std::numeric_limits<T>::epsilon() * T(16);
        Eigen::Vector3<T> X = initial;
        T currentCost = Cost(X, pixels, confidences);
        for (int iter = 0; iter < maxIterations; ++iter)
        {
            Eigen::Matrix<T, 3, 3> JtJ = Eigen::Matrix<T, 3, 3>::Zero();
            Eigen::Vector3<T> Jtr = Eigen::Vector3<T>::Zero();
            for (int i = 0; i < int(m_cameras.size()); ++i)
            {
                if (!(confidences[i] > 0)) { continue; }
                const Camera<T>& cam = m_cameras[i];
                const Eigen::Vector3<T> p = cam.Intrinsics() * cam.Extrinsics().Transform(X);
                const T invZ = T(1) / p[2];
                // d(p.xy / p.z) / dp
                Eigen::Matrix<T, 2, 3> dUVdp;
                dUVdp << invZ, T(0), -p[0] * invZ * invZ,
                         T(0), invZ, -p[1] * invZ * invZ;
                const Eigen::Matrix<T, 2, 3> J = dUVdp * cam.Intrinsics() * cam.Extrinsics().Linear();
                const Eigen::Vector2<T> r = p.template head<2>() * invZ - pixels[i];
                JtJ.noalias() += confidences[i] * J.transpose() * J;
                Jtr.noalias() += confidences[i] * J.transpose() * r;
            }
            // damp the step (Levenberg style) if a full Gauss-Newton step does not reduce the cost
            T lambda = T(0);
            bool continueIterating = false;
            for (int attempt = 0; attempt < 10; ++attempt)
            {
                Eigen::Matrix<T, 3, 3> A = JtJ;
                A.diagonal().array() += lambda * (JtJ.diagonal().array() + std::numeric_limits<T>::min());
                const Eigen::Vector3<T> delta = A.ldlt().solve(-Jtr);
                const Eigen::Vector3<T> candidate = X + delta;
                if (delta.allFinite())
                {
                    const T candidateCost = Cost(candidate, pixels, confidences);
                    if (candidateCost <= currentCost)
                    {
                        continueIterating = delta.norm() > stepTolerance * (T(1) + X.norm());
                        X = candidate;
                        currentCost = candidateCost;
                        break;
                    }
                }
                lambda = (lambda == T(0)) ? T(1e-3) : lambda * T(10);
            }
            if (!continueIterating) { break; }
        }
        return X;
    }

private:
    T Cost(const Eigen::Vector3<T>& X, const std::vector<Eigen::Vector2<T>>& pixels, const std::vector<T>& confidences) const
    {
        T cost = T(0);
        for (int i = 0; i < int(m_cameras.size()); ++i)
        {
            if (!(confidences[i] > 0)) { continue; }
            cost += confidences[i] * (m_cameras[i].Project(X, /*withExtrinsics=*/true) - pixels[i]).squaredNorm();
        }
        return cost;
    }

    std::vector<Camera<T>> m_cameras;
    std::vector<Eigen::Matrix<T, 3, 4>> m_Ps;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)

// The nls copy of this header was removed; these keep the TITAN_NAMESPACE names working.
CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

using geo::MultiCameraTriangulation;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
