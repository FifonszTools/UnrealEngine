// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Perspective-n-Point: recover a camera pose from 2D-3D correspondences. A replacement for
// cv::solvePnP, mirroring the pipeline its callers typically chain:
//
//     EstimatePose(..., PnPMethod::EPnP, out);   // non-iterative seed  (cv::SOLVEPNP_EPNP)
//     RefinePose  (..., params, out);            // LM on reprojection  (cv::SOLVEPNP_ITERATIVE)
//
// SolvePnP() does both, and is the drop-in for that pair.
//
// Contract:
//   - Points are UNDISTORTED. Undistortion is a camera-model concern the libs already own
//     (carbon/data/CameraModelOpenCV.h, MetaShapeCamera::Undistort), so there is deliberately no
//     distortion argument here.
//   - The camera matrix is upper triangular with K(2,2) == 1: only K(0,0), K(0,1), K(0,2), K(1,1)
//     and K(1,2) are read. That is the invariant Camera<T>::SetIntrinsics enforces, and the
//     convention Camera<T>::Project projects under (geo/Camera.h). Note that Camera<T>
//     puts the image origin at the CORNER of the top-left pixel where OpenCV puts it at the centre,
//     so a caller bridging the two owes a half-pixel shift.
//   - This is plain least squares with NO outlier rejection -- there is no cv::solvePnPRansac
//     equivalent here, so a single gross mismatch pulls the pose. Wrap it in your own RANSAC if the
//     correspondences are not already trusted.
//   - Everything internal runs in double regardless of T. The 12x12 eigenproblems and the quadratic
//     beta system are badly conditioned in single precision, and OpenCV's epnp.cpp is likewise
//     double-only.
//   - T is float or double, and ONLY those. See below.
//
// The implementation lives in src/geometry/PnP.cpp rather than inline. 
// The bodies instantiate a lot of Eigen and MSVC gives every instantiated function its own COMDAT 
// section. Header-only, that cost landed in EVERY translation unit that called SolvePnP, once per T. 
// Measured: a TU that does nothing but call the three entry points for float and double emitted 
// 49,278 sections and a 25 MB object, against MSVC's 65,279-section COFF limit.
// Anything else sharing that TU tipped it into C1128 ("number of sections exceeded object file
// format limit"), forcing /bigobj on every consumer. The same TU against this header emits 356
// sections and 106 KB.
//
// The instantiation set is explicitly instantiated for float and double at the bottom of PnP.cpp

#include <carbon/Common.h>
#include <geo/Math.h>

#include <limits>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! Algorithm used to produce the non-iterative pose seed.
enum class PnPMethod
{
    /**
     * Direct Linear Transform. Cheap, but requires >= 6 points in a NON-degenerate (non-planar,
     * non-collinear) configuration and minimizes an algebraic error with no geometric meaning, so
     * it degrades quickly with pixel noise. Adequate as a seed for a well-conditioned dense
     * correspondence set; prefer EPnP otherwise.
     */
    DLT,

    /**
     * Lepetit et al., "EPnP: An Accurate O(n) Solution to the PnP Problem" (IJCV 2009) -- the
     * algorithm behind cv::SOLVEPNP_EPNP. Handles planar configurations and is near-maximum-
     * likelihood at moderate noise, so it is the better general-purpose choice.
     *
     * Needs >= 5 points to be RELIABLE, not the >= 4 the formulation nominally allows. At exactly
     * 4 the 2n x 12 system supplies only 8 equations, leaving a genuinely 4-dimensional null space
     * in which the betas are underdetermined and the three linearized approximations below all
     * break down. This is a property of EPnP rather than of this implementation -- cv::SOLVEPNP_EPNP
     * is measurably wrong at n = 4 too (tens of degrees), and only recovers because the subsequent
     * iterative refinement happens to start inside the right basin. For the genuinely minimal case
     * use a dedicated P3P solver; this header does not provide one.
     */
    EPnP
};

//! What to do with correspondences that fall on or behind the camera plane, where the pinhole
//! projection is undefined.
enum class PnPChirality
{
    /**
     * A pose counts as usable only if EVERY point projects in front of the camera. The default, and
     * the strictest reading: one bad correspondence declines the whole solve, so a caller that
     * cannot vet its inputs may want PenalizeBehind instead. Note that cv::solvePnP applies no
     * chirality test at all -- it projects through the singularity and lets LM sort it out.
     */
    RequireAll,

    /**
     * A point at or behind the camera plane contributes a bounded penalty to the cost and NOTHING
     * to the gradient, so the pose is determined entirely by the points that are visible. A step
     * that pushes a currently-visible point behind the camera is therefore strongly penalized and
     * rejected, while a handful of bad correspondences among many good ones costs nothing. The pose
     * is declined only if fewer than half the points end up in front.
     *
     * `reprojectionRMSE` includes the penalty, so it stays exactly the quantity being minimized,
     * but a result with `numPointsInFront < n` has an inflated RMSE that is only comparable with
     * another pose scored on the same data. Read `numPointsInFront` alongside it.
     */
    PenalizeBehind
};

//! Estimated pose, mapping world points into the camera frame as `p_cam = R * p_world + t`.
template <class T>
struct PnPResult
{
	//! Camera from world rotation
    Eigen::Matrix<T, 3, 3> R = Eigen::Matrix<T, 3, 3>::Identity();

	//! Camera from world translation
    Eigen::Vector3<T> t = Eigen::Vector3<T>::Zero();

    //! Root-mean-square 2D reprojection error in pixels: sqrt(sum_i ||proj(X_i) - x_i||^2 / n).
    T reprojectionRMSE = std::numeric_limits<T>::max();

    //! Refinement iterations actually consumed. Zero for a seed that was never refined.
    int iterations = 0;

    //! How many of the n points project in front of the camera at this pose. Zero unless `bValid`.
    int numPointsInFront = 0;

    /**
     * False if the inputs were degenerate or the estimate failed chirality.
     *
     * When this is false NO other field carries a result
     * A declined solve reports the failure and nothing more.
     */
    bool bValid = false;
};

/**
 * Controls shared by the seed and the refinement pass.
 *
 * Every entry point takes one, and each reads only the fields that apply to it -- the damping and
 * termination controls mean nothing to a non-iterative seed, and `planarityTolerance` means nothing
 * to anything but PnPMethod::DLT. The chirality policy is the reason this is one struct rather than
 * two: the seed has to score its candidates under the same rule the refinement will hold them to,
 * or SolvePnP would be choosing between candidates on a different basis than it judges them by.
 */
template <class T>
struct PnPParams
{
    int maxIterations = 20;

    /**
     * Relative step size below which the refinement stops. NOT OpenCV's value: cv::SOLVEPNP_ITERATIVE
     * runs CvLevMarq with TermCriteria(COUNT+EPS, 20, FLT_EPSILON), which is ~5e8 times looser at
     * T = double. It halves the iteration count and moves the answer by less than 1e-9 degrees,
     * because the LM converges in 1-4 iterations either way and the 20-iteration cap is never the
     * binding constraint.
     */
    T epsilon = std::numeric_limits<T>::epsilon();

    /**
     * Initial Levenberg-Marquardt damping. OpenCV's CvLevMarq starts at 1e-3 (lambdaLg10 = -3).
     * Clamped into [minDamping, maxDamping] on entry, so a nonsensical value cannot produce an
     * undamped or negatively-damped normal matrix. A value AT maxDamping leaves no room for a step,
     * in which case RefinePose returns the seed unchanged with `iterations == 0`.
     */
    T initialDamping = T(1e-3);

    /**
     * Give up once damping exceeds this. CvLevMarq clamps lambdaLg10 to [-16, 16].
     *
     * Raised to minDamping on entry if it is below it, or NaN. Below leaves no room for a step, so
     * the seed comes back with `iterations == 0` rather than the solve being declined.
     */
    T maxDamping = T(1e16);

    /**
     * Damping floor, mirroring the same clamp from the other end.
     *
     * Floored at the smallest positive normal on entry, so it stays strictly positive whatever the
     * caller passes. The escalation schedule is multiplicative, so a floor of zero or below is not
     * merely a bad choice -- it is one the schedule cannot climb out of. See RefinePose.
     */
    T minDamping = T(1e-16);

    PnPChirality chirality = PnPChirality::RequireAll;

    /**
     * Smallest camera-frame depth at which a point still counts as in front of the camera, in the
     * caller's world units -- so the useful value is scale dependent, and the default suits the
     * "tens of units away" scenes this was written for.
     */
    T minDepth = T(1e-8);

    /**
     * PnPChirality::PenalizeBehind only: the pixel error charged to a point that falls behind the
     * camera, per axis. It enters the cost the way a real residual does -- as du^2 + dv^2 with
     * du = dv = this value -- so the 2D residual it stands for is sqrt(2) times it, ~1414 px at the
     * default. Unlike the other errors which are 2D magnitudes.
     *
     * Wants to be well above any plausible real reprojection error, so that a pose keeping every
     * point visible always beats one that does not, and no larger, so the penalty does not swamp the
     * cost comparison.
     */
    T behindPenaltyPixels = T(1e3);

    /**
     * PnPMethod::DLT only: smallest permitted ratio of the 3D point cloud's smallest to largest
     * principal extent. Below it the 3x4 DLT system is rank-deficient and the seed is declined.
     */
    T planarityTolerance = T(1e-3);
};

/**
 * Levenberg-Marquardt refinement of @p inOut against the 2D reprojection error, following the
 * damping schedule cv::SOLVEPNP_ITERATIVE inherits from CvLevMarq: multiplicative damping on the
 * JtJ diagonal, lambda /= 10 on an accepted step and lambda *= 10 on a rejected one.
 *
 * @param objectPoints 3 x n world points.
 * @param imagePoints  2 x n corresponding UNDISTORTED pixels.
 * @param intrinsics   3 x 3 camera matrix (skew in (0,1) is honoured).
 * @param inOut        Seed pose in, refined pose out. Only `R` and `t` are read -- an incoming
 *                     `bValid` of false is NOT treated as a reason to decline.
 *
 *                     On success `R`, `t`, `reprojectionRMSE`, `iterations` and `numPointsInFront`
 *                     all describe the refined pose. On a decline none of them do (see
 *                     PnPResult::bValid), but `R` and `t` are left exactly as they came in rather
 *                     than cleared -- a refinement that declines does not cost the caller their
 *                     seed.
 * @returns inOut.bValid.
 */
template <class T>
bool RefinePose(const Eigen::Matrix<T, 3, -1>& objectPoints,
                const Eigen::Matrix<T, 2, -1>& imagePoints,
                const Eigen::Matrix<T, 3, 3>& intrinsics,
                const PnPParams<T>& params,
                PnPResult<T>& inOut);

/**
 * Non-iterative pose seed from 2D-3D correspondences.
 *
 * @param objectPoints 3 x n world points.
 * @param imagePoints  2 x n corresponding UNDISTORTED pixels.
 * @param intrinsics   3 x 3 camera matrix.
 * @param method       Seed algorithm; see PnPMethod for the point-count and degeneracy constraints.
 * @param out          Estimated pose. Check `out.bValid`.
 * @param params       Only the chirality fields and `planarityTolerance` are read; the damping and
 *                     termination controls are ignored because nothing here iterates.
 * @returns out.bValid.
 */
template <class T>
bool EstimatePose(const Eigen::Matrix<T, 3, -1>& objectPoints,
                  const Eigen::Matrix<T, 2, -1>& imagePoints,
                  const Eigen::Matrix<T, 3, 3>& intrinsics,
                  PnPMethod method,
                  PnPResult<T>& out,
                  const PnPParams<T>& params = PnPParams<T>{});

/**
 * Seed then refine: the drop-in for a cv::solvePnP(<method>) followed by
 * cv::solvePnP(..., useExtrinsicGuess=true, SOLVEPNP_ITERATIVE).
 *
 * Where the seed method offers several candidates (EPnP does), EVERY candidate is refined and the
 * one that ends up fitting best wins - not the one that started out fitting best. Refinement is a
 * 6-parameter problem, so the extra passes cost far less than building the seed did. See
 * modules/nls/README.md for why this systematically fits at or below OpenCV.
 */
template <class T>
bool SolvePnP(const Eigen::Matrix<T, 3, -1>& objectPoints,
              const Eigen::Matrix<T, 2, -1>& imagePoints,
              const Eigen::Matrix<T, 3, 3>& intrinsics,
              PnPMethod seedMethod,
              PnPResult<T>& out,
              const PnPParams<T>& params = PnPParams<T>{});

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
