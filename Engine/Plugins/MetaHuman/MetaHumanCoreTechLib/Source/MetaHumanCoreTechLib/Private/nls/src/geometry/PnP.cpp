// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Implementation of nls/geometry/PnP.h. See the note at the top of that header for why the bodies
// live here rather than inline, and why the instantiation set is closed at float and double.

#include <nls/geometry/PnP.h>

#include <carbon/common/FiniteChecks.h>

#include <nls/geometry/AxisAngle.h>
#include <nls/geometry/RotationManifold.h>
#include <geo/Math.h>

#include <algorithm>
#include <cmath>
#include <limits>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

/**
 * The five intrinsics this file reads, unpacked once per solve.
 *
 * K(1,0) and the bottom row are deliberately ignored -- see the contract at the top of PnP.h.
 */
struct CameraIntrinsics
{
    double fx = 0.0;
    double fy = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    double skew = 0.0;

    template <class T>
    explicit CameraIntrinsics(const Eigen::Matrix<T, 3, 3>& K)
        : fx(static_cast<double>(K(0, 0)))
        , fy(static_cast<double>(K(1, 1)))
        , cx(static_cast<double>(K(0, 2)))
        , cy(static_cast<double>(K(1, 2)))
        , skew(static_cast<double>(K(0, 1)))
    {
    }

    //! False for a camera matrix no pose can be recovered through.
    bool Valid() const
    {
        const double tiny = std::numeric_limits<double>::epsilon();
        return IsFinite(fx) && IsFinite(fy) && IsFinite(skew) && IsFinite(cx) && IsFinite(cy)
               && (std::abs(fx) > tiny) && (std::abs(fy) > tiny);
    }
};

/**
 * Shared input check: @p imagePoints needs one column per object point, there must be at least
 * @p minPoints of them, and every coordinate must be finite.
 *
 * The finiteness check is not belt and braces. A non-finite PIXEL reaches the arithmetic no earlier
 * than the residual `du`, downstream of every guard the projection applies, so it turns the
 * accumulated cost into a NaN that nothing later distinguishes from a large one: no LM step is ever
 * accepted, and RefinePose returns the seed pose reported as a successful solve with a NaN
 * reprojectionRMSE. The chirality test looks like it would catch a non-finite DEPTH, and under
 * /fp:precise it would, but these libs build with fast math (/fp:fast, -ffast-math) -- which lets the
 * compiler assume NaN does not arise -- so `!(pnt.z() > minDepth)` cannot be relied on to fire.
 * MSVC's std::isfinite still classifies under /fp:fast, but clang's and gcc's -ffast-math fold it,
 * and Eigen's allFinite() with it, to true. carbon's bit-based AllFinite (FiniteChecks.h) survives
 * every float model.
 *
 * Rejecting is also what makes the two seed methods agree: EstimatePoseDLT already declined
 * non-finite input on its own `AllFinite(p)` check, EPnP did not.
 *
 * @returns the correspondence count, or -1 if the inputs are unusable.
 */
template <class T>
int ValidateCorrespondences(const Eigen::Matrix<T, 3, -1>& objectPoints,
                            const Eigen::Matrix<T, 2, -1>& imagePoints,
                            int minPoints)
{
    const Eigen::Index num = objectPoints.cols();
    if ((num < Eigen::Index(minPoints)) || (imagePoints.cols() != num))
    {
        return -1;
    }
    // O(n) against a solve that is already O(n) with far larger constants.
    if (!AllFinite(objectPoints) || !AllFinite(imagePoints))
    {
        return -1;
    }
    return static_cast<int>(num);
}

//! Cost of a pose over all correspondences, and optionally the Gauss-Newton normal equations.
struct ReprojectionAccumulator
{
    //! Sum of squared pixel residuals. RMSE is sqrt(sumSquares / n).
    double sumSquares = 0.0;

    //! How many points project strictly in front of the camera.
    int numPointsInFront = 0;

    //! J^T J and J^T r for the local 6-DoF increment. Only filled when asked for.
    Eigen::Matrix<double, 6, 6> JtJ = Eigen::Matrix<double, 6, 6>::Zero();
    Eigen::Matrix<double, 6, 1> Jtr = Eigen::Matrix<double, 6, 1>::Zero();
};

/**
 * One pass over the correspondences, accumulating the reprojection cost and -- when
 * @p bWithNormalEquations is set -- the 6x6 normal equations for a local increment `[dw (3), dt (3)]`
 * applied as `R <- R * exp([dw]_x)`, `t <- t + dt`.
 *
 * The normal equations are accumulated directly rather than via a materialized 2n x 6 Jacobian: the
 * flop count is the same and the memory is O(1) instead of O(n).
 *
 * A local (manifold) increment is used rather than the global Rodrigues vector that
 * cvFindExtrinsicCameraParams2 differentiates. Both are exact first-order derivatives of the same
 * cost, so they share fixed points; the local form avoids the ill-conditioning the global Rodrigues
 * Jacobian suffers as |rvec| -> 0 and |rvec| -> pi.
 *
 * @returns false if the pose is unusable under `params.chirality`, in which case @p out carries no
 *          result at all. It holds whatever the pass reached before giving up -- under RequireAll
 *          that is a prefix of the correspondences -- which is not a quantity any caller should
 *          read, and none does. See PnPResult::bValid.
 */
template <class T>
bool EvaluateReprojection(const Eigen::Matrix<T, 3, -1>& objectPoints,
                          const Eigen::Matrix<T, 2, -1>& imagePoints,
                          const CameraIntrinsics& camera,
                          const PnPParams<T>& params,
                          const Eigen::Matrix<double, 3, 3>& R,
                          const Eigen::Vector3<double>& t,
                          bool bWithNormalEquations,
                          ReprojectionAccumulator& out)
{
    out = ReprojectionAccumulator{};

    const int num = static_cast<int>(objectPoints.cols());
    const double minDepth = static_cast<double>(params.minDepth);
    const bool bRequireAll = (params.chirality == PnPChirality::RequireAll);
    const double penalty = static_cast<double>(params.behindPenaltyPixels);
    // du^2 + dv^2 at du = dv = penalty, not a doubled squared magnitude - the penalty is per axis.
    const double behindCost = 2.0 * penalty * penalty;

    for (int ii = 0; ii < num; ++ii)
    {
        const Eigen::Vector3<double> X = objectPoints.col(ii).template cast<double>();
        const Eigen::Vector3<double> pnt = R * X + t;

        if (!(pnt.z() > minDepth))
        {
            if (bRequireAll)
            {
                return false;
            }
            // Behind the camera the projection is undefined, so charge a bounded penalty and no
            // gradient at all. See PnPChirality::PenalizeBehind.
            out.sumSquares += behindCost;
            continue;
        }
        ++out.numPointsInFront;

        const double invZ = 1.0 / pnt.z();
        const double u = (camera.fx * pnt.x() + camera.skew * pnt.y()) * invZ + camera.cx;
        const double v = camera.fy * pnt.y() * invZ + camera.cy;
        const double du = u - static_cast<double>(imagePoints(0, ii));
        const double dv = v - static_cast<double>(imagePoints(1, ii));
        out.sumSquares += du * du + dv * dv;

        if (bWithNormalEquations)
        {
            // d(u,v) / d(p_cam)
            Eigen::Matrix<double, 2, 3> dPix;
            dPix << camera.fx * invZ, camera.skew * invZ, -(camera.fx * pnt.x() + camera.skew * pnt.y()) * invZ * invZ,
                0.0, camera.fy * invZ, -camera.fy * pnt.y() * invZ * invZ;

            // d(p_cam) / d(dw) = -R * [X]_x and d(p_cam) / d(dt) = I. Folding R in first keeps both
            // products 2x3 by 3x3.
            const Eigen::Matrix<double, 2, 3> dPixR = dPix * R;
            Eigen::Matrix<double, 2, 6> J;
            J.leftCols<3>().noalias() = -dPixR * CrossProductMatrix<double>(X);
            J.rightCols<3>() = dPix;

            const Eigen::Vector2d residual(du, dv);
            out.JtJ.noalias() += J.transpose() * J;
            out.Jtr.noalias() += J.transpose() * residual;
        }
    }

    // PenalizeBehind still declines a pose the data cannot support; RequireAll returned above.
    return bRequireAll || (out.numPointsInFront * 2 > num);
}

} // namespace

template <class T>
bool RefinePose(const Eigen::Matrix<T, 3, -1>& objectPoints,
                const Eigen::Matrix<T, 2, -1>& imagePoints,
                const Eigen::Matrix<T, 3, 3>& intrinsics,
                const PnPParams<T>& params,
                PnPResult<T>& inOut)
{
    inOut.iterations = 0;
    inOut.numPointsInFront = 0;

    const int n = ValidateCorrespondences<T>(objectPoints, imagePoints, 3);
    const CameraIntrinsics camera(intrinsics);
    if ((n < 0) || !camera.Valid())
    {
        inOut.bValid = false;
        return false;
    }

    Eigen::Matrix<double, 3, 3> R = inOut.R.template cast<double>();
    Eigen::Vector3<double> t = inOut.t.template cast<double>();

    ReprojectionAccumulator current;
    if (!EvaluateReprojection<T>(objectPoints, imagePoints, camera, params, R, t, true, current))
    {
        // The seed puts points behind the camera
        inOut.bValid = false;
        return false;
    }
    double error = current.sumSquares;
    int numPointsInFront = current.numPointsInFront;

    // The BOUNDS are clamped, not just the value between them. That is not tidiness: the schedule
    // below is multiplicative and the inner loop's only exit is damping reaching maxDamping, so a
    // floor of zero would stall it (0 * 10 == 0) and a negative floor would escalate away from
    // maxDamping forever. Either is a hang rather than a declined solve, and both are reachable
    // through the public params struct.
    //
    // The trusted value goes FIRST in each std::max so that a NaN bound is replaced rather than
    // propagated: std::max(a, b) is `a < b ? b : a`, which returns a when b is NaN.
    const double minDamping = std::max(std::numeric_limits<double>::min(), static_cast<double>(params.minDamping));
    const double maxDamping = std::max(minDamping, static_cast<double>(params.maxDamping));
    const double epsilon = static_cast<double>(params.epsilon);
    // Clamped rather than trusted: a zero or negative initialDamping would leave the normal matrix
    // undamped or, worse, drive its diagonal through zero. A value at maxDamping is honoured as
    // "no room to step", which returns the seed with iterations == 0.
    double damping = std::min(std::max(minDamping, static_cast<double>(params.initialDamping)), maxDamping);

    ReprojectionAccumulator candidate;

    for (int iter = 0; iter < params.maxIterations; ++iter)
    {
        // Multiplicative damping cannot lift a diagonal entry off zero, which is what a direction
        // the correspondences say nothing about looks like (every point on the optical axis, say).
        // LDLT of the resulting singular matrix is undefined, so floor the diagonal. The floor is
        // ~1e-16 of the largest entry at the starting damping, so on any well-posed input it never
        // binds and the CvLevMarq schedule above is reproduced exactly.
        const double diagonalFloor = current.JtJ.diagonal().maxCoeff() * std::numeric_limits<double>::epsilon();

        bool bStepAccepted = false;
        Eigen::Matrix<double, 3, 3> newR = R;
        Eigen::Vector3<double> newT = t;
        double stepNorm = 0.0;

        while (damping < maxDamping)
        {
            Eigen::Matrix<double, 6, 6> damped = current.JtJ;
            damped.diagonal() *= (1.0 + damping);
            damped.diagonal() = damped.diagonal().cwiseMax(damping * diagonalFloor);

            const Eigen::Matrix<double, 6, 1> dx = damped.ldlt().solve(-current.Jtr);
            if (!AllFinite(dx))
            {
                damping *= 10.0;
                continue;
            }

            newR = R * RotationVectorToMatrix<double>(Eigen::Vector3<double>(dx.head<3>()));
            newT = t + dx.tail<3>();

            if (EvaluateReprojection<T>(objectPoints, imagePoints, camera, params, newR, newT, false, candidate)
                && (candidate.sumSquares < error))
            {
                stepNorm = dx.norm();
                bStepAccepted = true;
                break;
            }
            damping *= 10.0;
        }

        if (!bStepAccepted)
        {
            break;
        }

        R = newR;
        t = newT;
        error = candidate.sumSquares;
        numPointsInFront = candidate.numPointsInFront;
        damping = std::max(minDamping, damping / 10.0);
        ++inOut.iterations;

        // CvLevMarq's convergence test: the parameter change has become negligible relative to the
        // parameters themselves.
        Eigen::Matrix<double, 6, 1> state;
        state << RotationMatrixToVector<double>(R), t;
        if (stepNorm <= epsilon * std::max(1.0, state.norm()))
        {
            break;
        }

        // Cannot fail -- this is the pose the inner loop just evaluated -- but the normal equations
        // at it are still needed.
        if (!EvaluateReprojection<T>(objectPoints, imagePoints, camera, params, R, t, true, current))
        {
            break;
        }
    }

    inOut.R = R.template cast<T>();
    inOut.t = t.template cast<T>();
    // `error` is the cost at the pose above, so no extra pass is needed to report it.
    inOut.reprojectionRMSE = static_cast<T>(std::sqrt(error / static_cast<double>(n)));
    inOut.numPointsInFront = numPointsInFront;
    inOut.bValid = true;
    return true;
}

namespace
{

/**
 * Hartley normalization for a 2 x n or 3 x n point set: translate the centroid to the origin and
 * scale so the mean distance from it is sqrt(dimension). Returns the (d+1) x (d+1) similarity that
 * maps the input to the normalized set, in homogeneous coordinates.
 */
template <int D>
bool NormalizePoints(const Eigen::Matrix<double, D, -1>& points,
                     Eigen::Matrix<double, D, -1>& normalized,
                     Eigen::Matrix<double, D + 1, D + 1>& transform)
{
    const double num = static_cast<double>(points.cols());
    const Eigen::Vector<double, D> centroid = points.rowwise().mean();

    normalized = points.colwise() - centroid;
    const double meanDistance = normalized.colwise().norm().sum() / num;
    if (!(meanDistance > std::numeric_limits<double>::epsilon()))
    {
        return false; // all points coincident
    }
    const double scale = std::sqrt(static_cast<double>(D)) / meanDistance;

    normalized *= scale;
    transform.setIdentity();
    transform.template topLeftCorner<D, D>() = Eigen::Matrix<double, D, D>::Identity() * scale;
    transform.template topRightCorner<D, 1>() = -scale * centroid;
    return true;
}

/**
 * Ratio of the smallest to largest principal extent of the 3D point cloud, i.e. the ratio of the
 * smallest to largest singular value of the centered points. ~0 means planar (or collinear, where
 * two of the three collapse).
 */
double PlanarityRatio(const Eigen::Matrix<double, 3, -1>& objectPoints)
{
    // Accumulated point by point rather than as centered * centered.transpose(), which would
    // materialize a second 3 x n copy of the cloud for a 3 x 3 answer.
    const Eigen::Vector3d centroid = objectPoints.rowwise().mean();
    Eigen::Matrix3d covariance = Eigen::Matrix3d::Zero();
    for (Eigen::Index ii = 0; ii < objectPoints.cols(); ++ii)
    {
        const Eigen::Vector3d d = objectPoints.col(ii) - centroid;
        covariance.noalias() += d * d.transpose();
    }
    // Eigenvalues of the covariance are the squared singular values, and come out sorted ascending.
    const Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> solver(covariance, Eigen::EigenvaluesOnly);
    const Eigen::Vector3d eigenvalues = solver.eigenvalues().cwiseMax(0.0);
    if (!(eigenvalues(2) > std::numeric_limits<double>::epsilon()))
    {
        return 0.0;
    }
    return std::sqrt(eigenvalues(0) / eigenvalues(2));
}

//! Direct Linear Transform seed. Requires >= 6 points that are neither planar nor collinear.
template <class T>
bool EstimatePoseDLT(const Eigen::Matrix<T, 3, -1>& objectPoints,
                     const Eigen::Matrix<T, 2, -1>& imagePoints,
                     const CameraIntrinsics& camera,
                     const PnPParams<T>& params,
                     PnPResult<T>& out)
{
    const int num = static_cast<int>(objectPoints.cols());
    if (num < 6)
    {
        return false;
    }

    const Eigen::Matrix<double, 3, -1> pw = objectPoints.template cast<double>();
    if (PlanarityRatio(pw) < static_cast<double>(params.planarityTolerance))
    {
        return false; // planar or collinear -- use EPnP instead
    }

    const Eigen::Matrix<double, 2, -1> pi = imagePoints.template cast<double>();
    Eigen::Matrix<double, 3, -1> normObj;
    Eigen::Matrix4d U;
    Eigen::Matrix<double, 2, -1> normImg;
    Eigen::Matrix3d Tn;
    if (!NormalizePoints<3>(pw, normObj, U) || !NormalizePoints<2>(pi, normImg, Tn))
    {
        return false;
    }

    // Normal matrix of the 2n x 12 system from x cross (P X) = 0, with x = (u, v, 1), accumulated
    // rather than materialized -- the same shape EPnPCandidates uses for its own 12x12 below. Its
    // smallest eigenvector is the least-squares P.
    Eigen::Matrix<double, 12, 12> AtA = Eigen::Matrix<double, 12, 12>::Zero();
    for (int ii = 0; ii < num; ++ii)
    {
        const Eigen::Vector3d X = normObj.col(ii);
        const double u = normImg(0, ii);
        const double v = normImg(1, ii);

        Eigen::Matrix<double, 2, 12> rows = Eigen::Matrix<double, 2, 12>::Zero();
        rows.row(0).segment<3>(4) = -X.transpose();
        rows(0, 7) = -1.0;
        rows.row(0).segment<3>(8) = v * X.transpose();
        rows(0, 11) = v;

        rows.row(1).segment<3>(0) = X.transpose();
        rows(1, 3) = 1.0;
        rows.row(1).segment<3>(8) = -u * X.transpose();
        rows(1, 11) = -u;

        AtA.noalias() += rows.transpose() * rows;
    }

    const Eigen::SelfAdjointEigenSolver<Eigen::Matrix<double, 12, 12>> nullSpace(AtA);
    if (nullSpace.info() != Eigen::Success)
    {
        return false;
    }
    // Ascending order, so column 0 is the smallest.
    const Eigen::Matrix<double, 12, 1> p = nullSpace.eigenvectors().col(0);
    if (!AllFinite(p))
    {
        return false;
    }

    Eigen::Matrix<double, 3, 4> Pnorm;
    Pnorm << p(0), p(1), p(2), p(3),
        p(4), p(5), p(6), p(7),
        p(8), p(9), p(10), p(11);

    // Undo both normalizations: x = Tn^-1 * Pnorm * U * X.
    const Eigen::Matrix<double, 3, 4> P = Tn.inverse() * Pnorm * U;

    // Strip the known intrinsics, leaving scale * [R | t].
    Eigen::Matrix3d K;
    K << camera.fx, camera.skew, camera.cx,
        0.0, camera.fy, camera.cy,
        0.0, 0.0, 1.0;
    const Eigen::Matrix<double, 3, 4> M = K.inverse() * P;
    const Eigen::Matrix3d M3 = M.leftCols<3>();

    const Eigen::JacobiSVD<Eigen::Matrix3d> svdM(M3, Eigen::ComputeFullU | Eigen::ComputeFullV);
    const double scaleMagnitude = svdM.singularValues().mean();
    if (!(scaleMagnitude > std::numeric_limits<double>::epsilon()))
    {
        return false;
    }
    // M3 = s * R with det(R) = +1, so det(M3) = s^3 fixes the sign of s -- and sign(det M3) is
    // sign(det U * det V), the very reflection a polar decomposition has to undo. The overall sign
    // of the eigenvector is arbitrary but harmless: flipping it flips s and the fourth column
    // together, leaving R and t = M.col(3) / s unchanged.
    const bool bReflected = (svdM.matrixU().determinant() * svdM.matrixV().determinant() < 0.0);
    const double scale = bReflected ? -scaleMagnitude : scaleMagnitude;

    // Closest rotation to M3 / scale, from the decomposition already computed. A positive scale
    // leaves a polar decomposition alone, and negating M3 negates U while leaving V, so this is
    // just +/- U * V^T -- the usual diag(1, 1, -1) branch cannot arise.
    Eigen::Matrix3d R = svdM.matrixU() * svdM.matrixV().transpose();
    if (bReflected)
    {
        R = -R;
    }
    const Eigen::Vector3d t = M.col(3) / scale;

    // Chirality, and the reprojection error in one pass: a mirrored solution puts the points
    // behind the camera, and LM cannot recover from it because the cost is undefined there.
    ReprojectionAccumulator eval;
    if (!EvaluateReprojection<T>(objectPoints, imagePoints, camera, params, R, t, false, eval))
    {
        return false;
    }

    out.R = R.cast<T>();
    out.t = t.cast<T>();
    out.reprojectionRMSE = static_cast<T>(std::sqrt(eval.sumSquares / static_cast<double>(num)));
    out.numPointsInFront = eval.numPointsInFront;
    out.iterations = 0;
    out.bValid = true;
    return true;
}

//! Most seed candidates any method here produces: EPnP's three beta approximations, times the two
//! signs of the null-space combination.
constexpr int kMaxSeedCandidates = 6;

/**
 * EPnP: Lepetit, Moreno-Noguer and Fua, "EPnP: An Accurate O(n) Solution to the PnP Problem"
 * (IJCV 81(2), 2009) -- the algorithm behind cv::SOLVEPNP_EPNP, and a faithful port of it.
 *
 * The 3D points are expressed in barycentric coordinates over four control points; the projection
 * constraints then make the control points' camera-frame coordinates the null space of a 2n x 12
 * matrix. That null space is up to four dimensional, so the four smallest eigenvectors are combined
 * with weights (the "betas") recovered from the six known inter-control-point distances. Three
 * approximations of the betas are tried, each polished by Gauss-Newton.
 *
 * All of them are returned, in both signs, rather than just the best-reprojecting one: the best
 * SEED is not always the one that refines into the best POSE. See SolvePnP.
 *
 * Handles planar configurations, where the control points degenerate and the pseudo-inverse below
 * picks up the slack. Accepts n = 4 but is not reliable there -- see PnPMethod::EPnP.
 *
 * @returns the number of candidates written to @p outCandidates, 0 if none could be formed.
 */
template <class T>
int EPnPCandidates(const Eigen::Matrix<T, 3, -1>& objectPoints,
                   const Eigen::Matrix<T, 2, -1>& imagePoints,
                   const CameraIntrinsics& camera,
                   const PnPParams<T>& params,
                   PnPResult<T> (&outCandidates)[kMaxSeedCandidates])
{
    const int num = static_cast<int>(objectPoints.cols());
    if (num < 4)
    {
        return 0;
    }

    const Eigen::Matrix<double, 3, -1> pw = objectPoints.template cast<double>();

    // EPnP has no skew term. Remove it exactly rather than ignoring it: substituting
    // u' = u - skew * (v - cy) / fy into u = (fx*x + skew*y)/z + cx leaves u' = fx*x/z + cx, so the
    // reduced problem is the same pose with a skew-free camera.
    Eigen::Matrix<double, 2, -1> uv(2, num);
    for (int ii = 0; ii < num; ++ii)
    {
        const double v = static_cast<double>(imagePoints(1, ii));
        uv(0, ii) = static_cast<double>(imagePoints(0, ii)) - camera.skew * (v - camera.cy) / camera.fy;
        uv(1, ii) = v;
    }

    // 1. Control points: the centroid, plus one along each principal axis of the point cloud.
    Eigen::Matrix<double, 3, 4> cw;
    cw.col(0) = pw.rowwise().mean();
    const Eigen::Matrix<double, 3, -1> centered = pw.colwise() - cw.col(0);
    const Eigen::SelfAdjointEigenSolver<Eigen::Matrix3d> pca(centered * centered.transpose());
    for (int axis = 0; axis < 3; ++axis)
    {
        // SelfAdjointEigenSolver sorts ascending; EPnP wants the principal axes strongest-first.
        const int k = 2 - axis;
        const double lambda = std::max(pca.eigenvalues()(k), 0.0);
        cw.col(1 + axis) = cw.col(0) + std::sqrt(lambda / static_cast<double>(num)) * pca.eigenvectors().col(k);
    }

    // 2. Barycentric coordinates of every point over those control points. The pseudo-inverse is
    // what lets a planar (or collinear) cloud through: there the control points collapse and an
    // exact inverse would not exist.
    Eigen::Matrix3d controlBasis;
    controlBasis.col(0) = cw.col(1) - cw.col(0);
    controlBasis.col(1) = cw.col(2) - cw.col(0);
    controlBasis.col(2) = cw.col(3) - cw.col(0);
    const Eigen::Matrix3d controlBasisInv = controlBasis.completeOrthogonalDecomposition().pseudoInverse();

    Eigen::Matrix<double, 4, -1> alphas(4, num);
    for (int ii = 0; ii < num; ++ii)
    {
        const Eigen::Vector3d a = controlBasisInv * centered.col(ii);
        alphas(1, ii) = a(0);
        alphas(2, ii) = a(1);
        alphas(3, ii) = a(2);
        alphas(0, ii) = 1.0 - a.sum();
    }

    // 3. The 2n x 12 projection system, accumulated as its 12x12 normal matrix so the cost stays
    // O(n) in memory. Its four smallest eigenvectors span the candidate null space.
    Eigen::Matrix<double, 12, 12> MtM = Eigen::Matrix<double, 12, 12>::Zero();
    for (int ii = 0; ii < num; ++ii)
    {
        Eigen::Matrix<double, 2, 12> rows = Eigen::Matrix<double, 2, 12>::Zero();
        for (int jj = 0; jj < 4; ++jj)
        {
            const double a = alphas(jj, ii);
            rows(0, 3 * jj + 0) = a * camera.fx;
            rows(0, 3 * jj + 2) = a * (camera.cx - uv(0, ii));
            rows(1, 3 * jj + 1) = a * camera.fy;
            rows(1, 3 * jj + 2) = a * (camera.cy - uv(1, ii));
        }
        MtM.noalias() += rows.transpose() * rows;
    }
    const Eigen::SelfAdjointEigenSolver<Eigen::Matrix<double, 12, 12>> nullSpace(MtM);
    if (nullSpace.info() != Eigen::Success)
    {
        return 0;
    }
    // Ascending order, so columns 0..3 are the four smallest -- OpenCV's v[0..3].
    const Eigen::Matrix<double, 12, 4> V = nullSpace.eigenvectors().leftCols(4);

    // 4. The six inter-control-point distance constraints, quadratic in the betas. Column order is
    // [b11 b12 b22 b13 b23 b33 b14 b24 b34 b44], and the pairs run (0,1)(0,2)(0,3)(1,2)(1,3)(2,3),
    // matching OpenCV's compute_L_6x10 so the beta approximations below can use its column picks.
    constexpr int kPairA[6] = { 0, 0, 0, 1, 1, 2 };
    constexpr int kPairB[6] = { 1, 2, 3, 2, 3, 3 };

    Eigen::Matrix<double, 6, 10> L;
    Eigen::Matrix<double, 6, 1> rho;
    for (int rr = 0; rr < 6; ++rr)
    {
        const int i = kPairA[rr];
        const int j = kPairB[rr];
        rho(rr) = (cw.col(i) - cw.col(j)).squaredNorm();

        Eigen::Vector3d dv[4];
        for (int kk = 0; kk < 4; ++kk)
        {
            dv[kk] = V.col(kk).segment<3>(3 * i) - V.col(kk).segment<3>(3 * j);
        }
        L(rr, 0) = dv[0].dot(dv[0]);
        L(rr, 1) = 2.0 * dv[0].dot(dv[1]);
        L(rr, 2) = dv[1].dot(dv[1]);
        L(rr, 3) = 2.0 * dv[0].dot(dv[2]);
        L(rr, 4) = 2.0 * dv[1].dot(dv[2]);
        L(rr, 5) = dv[2].dot(dv[2]);
        L(rr, 6) = 2.0 * dv[0].dot(dv[3]);
        L(rr, 7) = 2.0 * dv[1].dot(dv[3]);
        L(rr, 8) = 2.0 * dv[2].dot(dv[3]);
        L(rr, 9) = dv[3].dot(dv[3]);
    }

    // 5. Three linear approximations of the betas, one per assumed null-space dimension N. Each
    // keeps a different subset of L's columns, and none of them is the same count as N.
    const double kTiny = std::numeric_limits<double>::epsilon();
    Eigen::Vector4d candidates[3];

    {
        // N = 4: solve for the 4 products [b11 b12 b13 b14].
        Eigen::Matrix<double, 6, 4> L4;
        L4 << L.col(0), L.col(1), L.col(3), L.col(6);
        const Eigen::Vector4d b = L4.completeOrthogonalDecomposition().solve(rho);
        Eigen::Vector4d betas = Eigen::Vector4d::Zero();
        const double scale = std::sqrt(std::abs(b(0)));
        if (scale > kTiny)
        {
            const double sign = (b(0) < 0.0) ? -1.0 : 1.0;
            betas(0) = scale;
            betas(1) = sign * b(1) / scale;
            betas(2) = sign * b(2) / scale;
            betas(3) = sign * b(3) / scale;
        }
        candidates[0] = betas;
    }
    {
        // N = 2: solve for the 3 products [b11 b12 b22].
        const Eigen::Matrix<double, 6, 3> L3 = L.leftCols(3);
        const Eigen::Vector3d b = L3.completeOrthogonalDecomposition().solve(rho);
        Eigen::Vector4d betas = Eigen::Vector4d::Zero();
        if (b(0) < 0.0)
        {
            betas(0) = std::sqrt(-b(0));
            betas(1) = (b(2) < 0.0) ? std::sqrt(-b(2)) : 0.0;
        }
        else
        {
            betas(0) = std::sqrt(b(0));
            betas(1) = (b(2) > 0.0) ? std::sqrt(b(2)) : 0.0;
        }
        if (b(1) < 0.0)
        {
            betas(0) = -betas(0);
        }
        candidates[1] = betas;
    }
    {
        // N = 3: solve for the 5 products [b11 b12 b22 b13 b23].
        const Eigen::Matrix<double, 6, 5> L5 = L.leftCols(5);
        const Eigen::Matrix<double, 5, 1> b = L5.completeOrthogonalDecomposition().solve(rho);
        Eigen::Vector4d betas = Eigen::Vector4d::Zero();
        if (b(0) < 0.0)
        {
            betas(0) = std::sqrt(-b(0));
            betas(1) = (b(2) < 0.0) ? std::sqrt(-b(2)) : 0.0;
        }
        else
        {
            betas(0) = std::sqrt(b(0));
            betas(1) = (b(2) > 0.0) ? std::sqrt(b(2)) : 0.0;
        }
        if (b(1) < 0.0)
        {
            betas(0) = -betas(0);
        }
        betas(2) = (std::abs(betas(0)) > kTiny) ? (b(3) / betas(0)) : 0.0;
        candidates[2] = betas;
    }

    // Gauss-Newton on the betas against the same six distance constraints. Five iterations, as in
    // the reference implementation -- this is polishing a near-solution, not searching.
    auto PolishBetas = [&L, &rho](Eigen::Vector4d& betas)
    {
        for (int iteration = 0; iteration < 5; ++iteration)
        {
            Eigen::Matrix<double, 6, 4> A;
            Eigen::Matrix<double, 6, 1> residual;
            const double b1 = betas(0);
            const double b2 = betas(1);
            const double b3 = betas(2);
            const double b4 = betas(3);

            for (int rr = 0; rr < 6; ++rr)
            {
                const auto l = L.row(rr);
                A(rr, 0) = 2.0 * b1 * l(0) + b2 * l(1) + b3 * l(3) + b4 * l(6);
                A(rr, 1) = b1 * l(1) + 2.0 * b2 * l(2) + b3 * l(4) + b4 * l(7);
                A(rr, 2) = b1 * l(3) + b2 * l(4) + 2.0 * b3 * l(5) + b4 * l(8);
                A(rr, 3) = b1 * l(6) + b2 * l(7) + b3 * l(8) + 2.0 * b4 * l(9);
                residual(rr) = rho(rr)
                    - (l(0) * b1 * b1 + l(1) * b1 * b2 + l(2) * b2 * b2 + l(3) * b1 * b3 + l(4) * b2 * b3
                       + l(5) * b3 * b3 + l(6) * b1 * b4 + l(7) * b2 * b4 + l(8) * b3 * b4 + l(9) * b4 * b4);
            }

            const Eigen::Vector4d step = A.colPivHouseholderQr().solve(residual);
            if (!AllFinite(step))
            {
                return;
            }
            betas += step;
        }
    };

    // Recover the pose implied by a set of betas: rebuild the control points in the camera frame,
    // then align the world points onto their camera-frame counterparts. `pc` is hoisted so the six
    // candidates share one buffer.
    Eigen::Matrix<double, 3, -1> pc(3, num);
    auto PoseFromBetas = [&](const Eigen::Vector4d& betas, bool bMirrored, Eigen::Matrix3d& R, Eigen::Vector3d& t)
    {
        Eigen::Matrix<double, 3, 4> cc = Eigen::Matrix<double, 3, 4>::Zero();
        for (int kk = 0; kk < 4; ++kk)
        {
            for (int jj = 0; jj < 4; ++jj)
            {
                cc.col(jj) += betas(kk) * V.col(kk).segment<3>(3 * jj);
            }
        }
        pc.noalias() = cc * alphas;

        // The distance constraints are quadratic in the betas, so they fix the null-space
        // combination only up to an overall sign. The usual disambiguation is chirality on a
        // single point, which is a guess when the null space is genuinely high-dimensional -- so
        // emit both and let the reprojection error decide. The wrong one normally puts every point
        // behind the camera and is discarded for free.
        const bool bNegative = pc(2, 0) < 0.0;
        if (bNegative != bMirrored)
        {
            pc = -pc;
        }

        // Absolute orientation, world -> camera, reusing the world centroid and centering step 1
        // already computed (cw.col(0) and `centered`).
        //
        // Procrustes<double, 3>::AlignRigid computes exactly this, and folding into it was considered.
        // It is not used, for a measured reason rather than a stylistic one: it moves the answer. It
        // re-derives the centroid and passes the centering as a lazy expression rather than the
        // materialized `centered`, and Eigen picks a different product path for an expression operand
        // than for a concrete matrix, so the sums land in a different order. That is a ~1e-16 change
        // in the seed, which is enough to trip the refinement's relative-step test at a different
        // iteration and show up as ~1e-9 in the final R and t (168 of 260 parity trials moved; RMSE
        // moved by 5e-14, i.e. both land on the same minimum). Substituting the lazy expression alone,
        // with everything else untouched, reproduces it in 246 trials -- so it is the expression shape,
        // not AlignRigid's arithmetic.
        //
        // Nothing here duplicates AlignRigid's substance: the SVD and its reflection guard come from
        // ProjectToClosestRotationMatrix, and what remains is a mean, a product and a translate.
        const Eigen::Vector3d meanCamera = pc.rowwise().mean();
        R = ProjectToClosestRotationMatrix<double, 3>((pc.colwise() - meanCamera) * centered.transpose());
        t = meanCamera - R * cw.col(0);
    };

    // 6. Emit every candidate that yields a usable pose, best-reprojecting first.
    int count = 0;
    ReprojectionAccumulator eval;
    for (Eigen::Vector4d& betas : candidates)
    {
        PolishBetas(betas);
        if (!AllFinite(betas))
        {
            continue;
        }

        for (const bool bMirrored : { false, true })
        {
            Eigen::Matrix3d R;
            Eigen::Vector3d t;
            PoseFromBetas(betas, bMirrored, R, t);
            if (!AllFinite(R) || !AllFinite(t))
            {
                continue;
            }

            // Scored against the caller's ORIGINAL pixels and full intrinsics, so the number is
            // comparable with what RefinePose reports.
            if (!EvaluateReprojection<T>(objectPoints, imagePoints, camera, params, R, t, false, eval))
            {
                continue; // puts points behind the camera
            }

            // Unreachable now that the correspondences are checked for finiteness on entry, but the
            // sort below compares these scores, and a NaN comparator is not a strict weak ordering --
            // which is undefined behaviour rather than a bad ordering. Cheap to make impossible.
            const double rmse = std::sqrt(eval.sumSquares / static_cast<double>(num));
            if (!IsFinite(rmse))
            {
                continue;
            }

            PnPResult<T>& candidate = outCandidates[count++];
            candidate.R = R.cast<T>();
            candidate.t = t.cast<T>();
            candidate.reprojectionRMSE = static_cast<T>(rmse);
            candidate.numPointsInFront = eval.numPointsInFront;
            candidate.iterations = 0;
            candidate.bValid = true;
        }
    }

    std::sort(outCandidates, outCandidates + count,
              [](const PnPResult<T>& a, const PnPResult<T>& b) { return a.reprojectionRMSE < b.reprojectionRMSE; });
    return count;
}

/**
 * Seed candidates for @p method, ordered best-reprojecting first.
 * @returns the number written, 0 if the inputs are degenerate for that method.
 */
template <class T>
int SeedCandidates(const Eigen::Matrix<T, 3, -1>& objectPoints,
                   const Eigen::Matrix<T, 2, -1>& imagePoints,
                   const CameraIntrinsics& camera,
                   PnPMethod method,
                   const PnPParams<T>& params,
                   PnPResult<T> (&outCandidates)[kMaxSeedCandidates])
{
    switch (method)
    {
        case PnPMethod::DLT:
            // Algebraic least squares has a single solution; there is nothing to choose between.
            return EstimatePoseDLT<T>(objectPoints, imagePoints, camera, params, outCandidates[0]) ? 1 : 0;
        case PnPMethod::EPnP:
            return EPnPCandidates<T>(objectPoints, imagePoints, camera, params, outCandidates);
    }
    return 0;
}

} // namespace

template <class T>
bool EstimatePose(const Eigen::Matrix<T, 3, -1>& objectPoints,
                  const Eigen::Matrix<T, 2, -1>& imagePoints,
                  const Eigen::Matrix<T, 3, 3>& intrinsics,
                  PnPMethod method,
                  PnPResult<T>& out,
                  const PnPParams<T>& params)
{
    out = PnPResult<T>{};

    const CameraIntrinsics camera(intrinsics);
    if ((ValidateCorrespondences<T>(objectPoints, imagePoints, 1) < 0) || !camera.Valid())
    {
        return false;
    }

    PnPResult<T> candidates[kMaxSeedCandidates];
    if (SeedCandidates<T>(objectPoints, imagePoints, camera, method, params, candidates) == 0)
    {
        return false;
    }
    // SeedCandidates orders them best-reprojecting first.
    out = candidates[0];
    return true;
}

template <class T>
bool SolvePnP(const Eigen::Matrix<T, 3, -1>& objectPoints,
              const Eigen::Matrix<T, 2, -1>& imagePoints,
              const Eigen::Matrix<T, 3, 3>& intrinsics,
              PnPMethod seedMethod,
              PnPResult<T>& out,
              const PnPParams<T>& params)
{
    out = PnPResult<T>{};

    const CameraIntrinsics camera(intrinsics);
    if ((ValidateCorrespondences<T>(objectPoints, imagePoints, 1) < 0) || !camera.Valid())
    {
        return false;
    }

    PnPResult<T> candidates[kMaxSeedCandidates];
    const int count = SeedCandidates<T>(objectPoints, imagePoints, camera, seedMethod, params, candidates);

    // The default reprojectionRMSE is the largest representable value, so the first success always
    // wins the comparison and no separate "found anything yet" flag is needed.
    for (int ii = 0; ii < count; ++ii)
    {
        PnPResult<T> refined = candidates[ii];
        if (RefinePose<T>(objectPoints, imagePoints, intrinsics, params, refined)
            && (refined.reprojectionRMSE < out.reprojectionRMSE))
        {
            out = refined;
        }
    }
    if (out.bValid)
    {
        return true;
    }

    // Every refinement failed. Fall back to the best seed rather than throwing away a usable pose:
    // unreachable while chirality is RequireAll (a candidate that scored must refine), but not
    // once PenalizeBehind lets a pose through that the LM can then walk the majority away from.
    if (count > 0)
    {
        out = candidates[0];
        return true;
    }
    return false;
}

// The closed instantiation set promised by PnP.h. Everything internal runs in double regardless of
// T, so float and double are the only T that were ever meaningful. Note the default argument on
// `params` is NOT repeated here -- a default may only appear on the declaration.

template bool EstimatePose<float>(const Eigen::Matrix<float, 3, -1>& objectPoints,
                                  const Eigen::Matrix<float, 2, -1>& imagePoints,
                                  const Eigen::Matrix<float, 3, 3>& intrinsics,
                                  PnPMethod method,
                                  PnPResult<float>& out,
                                  const PnPParams<float>& params);
template bool EstimatePose<double>(const Eigen::Matrix<double, 3, -1>& objectPoints,
                                   const Eigen::Matrix<double, 2, -1>& imagePoints,
                                   const Eigen::Matrix<double, 3, 3>& intrinsics,
                                   PnPMethod method,
                                   PnPResult<double>& out,
                                   const PnPParams<double>& params);

template bool RefinePose<float>(const Eigen::Matrix<float, 3, -1>& objectPoints,
                                const Eigen::Matrix<float, 2, -1>& imagePoints,
                                const Eigen::Matrix<float, 3, 3>& intrinsics,
                                const PnPParams<float>& params,
                                PnPResult<float>& inOut);
template bool RefinePose<double>(const Eigen::Matrix<double, 3, -1>& objectPoints,
                                 const Eigen::Matrix<double, 2, -1>& imagePoints,
                                 const Eigen::Matrix<double, 3, 3>& intrinsics,
                                 const PnPParams<double>& params,
                                 PnPResult<double>& inOut);

template bool SolvePnP<float>(const Eigen::Matrix<float, 3, -1>& objectPoints,
                              const Eigen::Matrix<float, 2, -1>& imagePoints,
                              const Eigen::Matrix<float, 3, 3>& intrinsics,
                              PnPMethod seedMethod,
                              PnPResult<float>& out,
                              const PnPParams<float>& params);
template bool SolvePnP<double>(const Eigen::Matrix<double, 3, -1>& objectPoints,
                               const Eigen::Matrix<double, 2, -1>& imagePoints,
                               const Eigen::Matrix<double, 3, 3>& intrinsics,
                               PnPMethod seedMethod,
                               PnPResult<double>& out,
                               const PnPParams<double>& params);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
