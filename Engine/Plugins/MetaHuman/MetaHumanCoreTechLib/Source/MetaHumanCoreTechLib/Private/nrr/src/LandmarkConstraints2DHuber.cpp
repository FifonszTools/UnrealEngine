// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nrr/landmarks/LandmarkConstraints2DHuber.h>
#include <nrr/MeshContourPoint.h>

#include <nls/geometry/CatmullRom.h>
#include <nls/geometry/Polyline.h>

#include <cmath>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

// Each function is the function of the same name of LandmarkConstraints2D.cpp with the row scaled by the Huber factor
// of its pixel residual. Keep them in step with LandmarkConstraints2D.cpp.

namespace
{

//! sqrt of the Huber IRLS weight of a residual of r pixels: 1 up to huberPixels, sqrt(huberPixels / |r|) above (1 if off)
template <class T>
T HuberScale(T r, T huberPixels) { return (huberPixels > 0 && std::abs(r) > huberPixels) ? std::sqrt(huberPixels / std::abs(r)) : T(1); }

} // namespace

template <class T>
void LandmarkConstraints2DHuber<T>::SetupLandmarkConstraints(const LandmarkConstraints2D<T>& constraints,
                                                             const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                                             const Eigen::Matrix<T, 3, -1>& vertices,
                                                             const MeshLandmarks<T>* meshLandmarksPtr,
                                                             const MeshType meshType,
                                                             const T huberPixels,
                                                             VertexConstraints<T, 2, 3>& landmarkVertexConstraints)
{
    if (!meshLandmarksPtr) { return; }

    std::vector<std::pair<const LandmarkInstance<T, 2>*, Camera<T>>> targetLandmarks;
    for (const auto& [landmarkInstance, camera] : constraints.GetTargetLandmarks())
    {
        targetLandmarks.emplace_back(std::pair<const LandmarkInstance<T, 2>*, Camera<T>>{ &landmarkInstance, camera });
    }

    T landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
    switch (meshType)
    {
        default:
        case MeshType::Face: landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
            break;
        case MeshType::Teeth: landmarksWeight = constraints.GetConfiguration()["teethWeight"].template Value<T>();
            break;
        case MeshType::EyeLeft: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
        case MeshType::EyeRight: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
    }

    if (landmarksWeight <= 0) { return; }

    const int maxNumLandmarks = int(targetLandmarks.size() * meshLandmarksPtr->LandmarksBarycentricCoordinates().size());
    landmarkVertexConstraints.ResizeToFitAdditionalConstraints(maxNumLandmarks);

    for (const auto& [landmarkInstancePtr, camera] : targetLandmarks)
    {
        const std::shared_ptr<const LandmarkConfiguration>& landmarkConfiguration = landmarkInstancePtr->GetLandmarkConfiguration();
        const Eigen::Matrix<T, 3, 3> K = camera.Intrinsics();
        const Eigen::Matrix<T, 4, 4> totalTransform = camera.Extrinsics().Matrix() * rigidTransform.matrix();
        const Eigen::Matrix<T, 3, 3> KR = K * totalTransform.block(0, 0, 3, 3);
        const Eigen::Vector<T, 3> Kt = K * totalTransform.block(0, 3, 3, 1);

        for (const auto& [landmarkName, bc] : meshLandmarksPtr->LandmarksBarycentricCoordinates())
        {
            if (landmarkConfiguration->HasLandmark(landmarkName))
            {
                const T userDefinedWeight = constraints.UserDefinedWeight(landmarkName);
                if (userDefinedWeight > 0)
                {
                    const int landmarkIndex = landmarkConfiguration->IndexForLandmark(landmarkName);
                    const T weight = std::sqrt(userDefinedWeight * landmarksWeight * landmarkInstancePtr->Confidence()[landmarkIndex]);
                    if (weight <= 0) { continue; }
                    const Eigen::Vector2<T> targetPixelPosition = landmarkInstancePtr->Points().col(landmarkIndex);
                    const Eigen::Vector3<T> pix = KR * bc.template Evaluate<3>(vertices) + Kt;
                    const T x = pix[0];
                    const T y = pix[1];
                    const T z = pix[2];
                    const T invZ = T(1) / z;
                    const Eigen::Vector2<T> residual = weight * (invZ * pix.template head<2>() - targetPixelPosition);

                    // dpix[0] / d(x, y, z) = [1/z,   0, -x/z^2]
                    // dpix[1] / d(x, y, z) = [  0, 1/z, -y/z^2]
                    // dpix[0] / d(vx, vy, vz) = dpix[0] / d(x, y, z) * d(x, y, z) / d(vx, vy, vz)
                    // d(x, y, z) / d(vx, vy, vz) = KR
                    Eigen::Matrix<T, 2, 3> drdV;
                    drdV(0, 0) = weight * invZ * (KR(0, 0) - (x * invZ) * KR(2, 0));
                    drdV(0, 1) = weight * invZ * (KR(0, 1) - (x * invZ) * KR(2, 1));
                    drdV(0, 2) = weight * invZ * (KR(0, 2) - (x * invZ) * KR(2, 2));
                    drdV(1, 0) = weight * invZ * (KR(1, 0) - (y * invZ) * KR(2, 0));
                    drdV(1, 1) = weight * invZ * (KR(1, 1) - (y * invZ) * KR(2, 1));
                    drdV(1, 2) = weight * invZ * (KR(1, 2) - (y * invZ) * KR(2, 2));
                    const T huberScale = HuberScale((invZ * pix.template head<2>() - targetPixelPosition).norm(), huberPixels);
                    landmarkVertexConstraints.AddConstraint(bc.Indices(), bc.Weights(), huberScale * residual, huberScale * drdV);
                }
            }
        }
    }
}

template <class T>
void LandmarkConstraints2DHuber<T>::SetupCurveConstraints(const LandmarkConstraints2D<T>& constraints,
                                                          const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                                          const Eigen::Matrix<T, 3, -1>& vertices,
                                                          const MeshLandmarks<T>* meshLandmarksPtr,
                                                          const MeshType meshType,
                                                          const T huberPixels,
                                                          VertexConstraints<T, 1, 3>& curveVertexConstraints)
{
    if (!meshLandmarksPtr) { return; }

    std::vector<std::pair<const LandmarkInstance<T, 2>*, Camera<T>>> targetLandmarks;
    for (const auto& [landmarkInstance, camera] : constraints.GetTargetLandmarks())
    {
        targetLandmarks.emplace_back(std::pair<const LandmarkInstance<T, 2>*, Camera<T>>{ &landmarkInstance, camera });
    }

    T landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
    switch (meshType)
    {
        default:
        case MeshType::Face: landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
            break;
        case MeshType::Teeth: landmarksWeight = constraints.GetConfiguration()["teethWeight"].template Value<T>();
            break;
        case MeshType::EyeLeft: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
        case MeshType::EyeRight: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
    }
    const int curveResampling = constraints.GetConfiguration()["curveResampling"].template Value<int>();

    if (landmarksWeight <= 0) { return; }

    int maxNumCurveConstraintsPerCamera = 0;
    for (auto&& [_, bcs] : meshLandmarksPtr->MeshCurvesBarycentricCoordinates())
    {
        maxNumCurveConstraintsPerCamera += int(bcs.size());
    }
    curveVertexConstraints.ResizeToFitAdditionalConstraints(targetLandmarks.size() * maxNumCurveConstraintsPerCamera);

    for (const auto& [landmarkInstancePtr, camera] : targetLandmarks)
    {
        const std::shared_ptr<const LandmarkConfiguration>& landmarkConfiguration = landmarkInstancePtr->GetLandmarkConfiguration();
        const Eigen::Matrix<T, 3, 3> K = camera.Intrinsics();
        const Eigen::Matrix<T, 4, 4> totalTransform = camera.Extrinsics().Matrix() * rigidTransform.matrix();
        const Eigen::Matrix<T, 3, 3> KR = K * totalTransform.block(0, 0, 3, 3);
        const Eigen::Vector<T, 3> Kt = K * totalTransform.block(0, 3, 3, 1);

        for (auto&& [curveName, bcs] : meshLandmarksPtr->MeshCurvesBarycentricCoordinates())
        {
            if (landmarkConfiguration->HasCurve(curveName))
            {
                const T userDefinedWeight = constraints.UserDefinedWeight(curveName);
                if (userDefinedWeight > 0)
                {
                    const int numConstraintsForCurve = int(bcs.size());

                    const std::vector<int>& indices = landmarkConfiguration->IndicesForCurve(curveName);
                    Polyline<T, 2> polyline(landmarkInstancePtr->Points(indices));
                    Eigen::VectorX<T> confidences = landmarkInstancePtr->Confidences(indices);

                    // Special handling of loop curves: we discard curve correspondences where the correspondence is looking at the "wrong" side of the loop.
                    // In order to not rely on the specific ordering of the landmarks or the mesh landmarks we can use the center of gravity of both
                    // the model and landmark points and compare direction this way.
                    const bool isLoop = meshLandmarksPtr->IsLoop(curveName);
                    Eigen::Vector2<T> gravityOfCurve(0, 0);
                    Eigen::Vector2<T> gravityOfModel(0, 0);
                    if (isLoop && (numConstraintsForCurve > 0))
                    {
                        gravityOfCurve = polyline.ControlPoints().rowwise().mean();
                        for (int i = 0; i < numConstraintsForCurve; ++i)
                        {
                            const Eigen::Vector3<T> pix = KR * bcs[i].template Evaluate<3>(vertices) + Kt;
                            gravityOfModel += pix.template head<2>() / pix[2];
                        }
                        gravityOfModel /= T(numConstraintsForCurve);
                    }

                    if (curveResampling > 1)
                    {
                        CatmullRom<T, 2> catmullRom(polyline.ControlPoints(), curveResampling, /*closed=*/false);
                        polyline = catmullRom.SampledPoints();
                        confidences = catmullRom.LinearResampling(confidences);
                    }
                    for (int i = 0; i < numConstraintsForCurve; i++)
                    {
                        const Eigen::Vector3<T> pix = KR * bcs[i].template Evaluate<3>(vertices) + Kt;
                        const T x = pix[0];
                        const T y = pix[1];
                        const T z = pix[2];
                        const T invZ = T(1) / z;
                        const Eigen::Vector2<T> p = pix.template head<2>() * invZ;
                        Eigen::Vector2<T> target;
                        Eigen::Vector2<T> normal;
                        T confidence;
                        polyline.ClosestPointAndNormal(p, target, normal, confidence, &confidences);

                        const T weight = std::sqrt(userDefinedWeight * landmarksWeight * confidence);
                        if (weight <= 0) { continue; }
                        if (isLoop && ((p - gravityOfModel).dot(target - gravityOfCurve) < 0)) { continue; }

                        const T residual = weight * normal.dot(invZ * pix.template head<2>() - target);

                        Eigen::Matrix<T, 1, 3> drdV;
                        drdV(0, 0) = weight * invZ * (normal[0] * (KR(0, 0) - (x * invZ) * KR(2, 0)) + normal[1] * (KR(1, 0) - (y * invZ) * KR(2, 0)));
                        drdV(0, 1) = weight * invZ * (normal[0] * (KR(0, 1) - (x * invZ) * KR(2, 1)) + normal[1] * (KR(1, 1) - (y * invZ) * KR(2, 1)));
                        drdV(0, 2) = weight * invZ * (normal[0] * (KR(0, 2) - (x * invZ) * KR(2, 2)) + normal[1] * (KR(1, 2) - (y * invZ) * KR(2, 2)));
                        const T huberScale = HuberScale(normal.dot(invZ * pix.template head<2>() - target), huberPixels);
                        curveVertexConstraints.AddConstraint(bcs[i].Indices(), bcs[i].Weights(), Eigen::Vector<T, 1>(huberScale * residual), huberScale * drdV);
                    }
                }
            }
        }
    }
}

template <class T>
void LandmarkConstraints2DHuber<T>::SetupContourConstraints(const LandmarkConstraints2D<T>& constraints,
                                                            const Eigen::Transform<T, 3, Eigen::Affine>& rigidTransform,
                                                            const Eigen::Matrix<T, 3, -1>& vertices,
                                                            const Eigen::Matrix<T, 3, -1>& normals,
                                                            const MeshLandmarks<T>* meshLandmarksPtr,
                                                            const MeshType meshType,
                                                            const T huberPixels,
                                                            VertexConstraints<T, 1, 2>& contourVertexConstraints)
{
    if (!meshLandmarksPtr) { return; }

    std::vector<std::pair<const LandmarkInstance<T, 2>*, Camera<T>>> targetLandmarks;
    for (const auto& [landmarkInstance, camera] : constraints.GetTargetLandmarks())
    {
        targetLandmarks.emplace_back(std::pair<const LandmarkInstance<T, 2>*, Camera<T>>{ &landmarkInstance, camera });
    }

    T landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
    switch (meshType)
    {
        default:
        case MeshType::Face: landmarksWeight = constraints.GetConfiguration()["landmarksWeight"].template Value<T>();
            break;
        case MeshType::Teeth: landmarksWeight = constraints.GetConfiguration()["teethWeight"].template Value<T>();
            break;
        case MeshType::EyeLeft: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
        case MeshType::EyeRight: landmarksWeight = constraints.GetConfiguration()["eyesWeight"].template Value<T>();
            break;
    }

    if (landmarksWeight <= 0) { return; }

    const int curveResampling = constraints.GetConfiguration()["curveResampling"].template Value<int>();
    const bool constrainContourBorder = constraints.GetConfiguration()["constrainContourBorder"].template Value<bool>();

    int numContourConstraints = 0;
    for (const auto& [landmarkInstancePtr, camera] : targetLandmarks)
    {
        const std::shared_ptr<const LandmarkConfiguration>& landmarkConfiguration = landmarkInstancePtr->GetLandmarkConfiguration();
        for (auto&& [contourName, contourVertexIDs] : meshLandmarksPtr->Contours())
        {
            if (!landmarkConfiguration->HasCurve(contourName)) { continue; }
            numContourConstraints += int(contourVertexIDs.size());
        }
    }


    contourVertexConstraints.ResizeToFitAdditionalConstraints(numContourConstraints);

    for (const auto& [landmarkInstancePtr, camera] : targetLandmarks)
    {
        const std::shared_ptr<const LandmarkConfiguration>& landmarkConfiguration = landmarkInstancePtr->GetLandmarkConfiguration();
        const Eigen::Matrix<T, 3, 3> K = camera.Intrinsics();
        const Eigen::Matrix<T, 4, 4> totalTransform = camera.Extrinsics().Matrix() * rigidTransform.matrix();
        const Eigen::Matrix<T, 3, 3> KR = K * totalTransform.block(0, 0, 3, 3);
        const Eigen::Vector<T, 3> Kt = K * totalTransform.block(0, 3, 3, 1);
        Camera<T> viewCamera = camera;
        viewCamera.SetExtrinsics(Affine<T, 3, 3>(totalTransform.matrix()));


        for (auto&& [contourName, contourVertexIDs] : meshLandmarksPtr->Contours())
        {
            if (!landmarkConfiguration->HasCurve(contourName)) { continue; }

            const T userDefinedWeight = constraints.UserDefinedWeight(contourName);
            if (userDefinedWeight <= 0) { continue; }

            // get the contour points
            const std::vector<MeshContourPoint<T>>& meshContourPoints =
                MeshContourPoint<T>::FindContourChanges(contourVertexIDs, vertices, normals, viewCamera);

            // get the corresponding landmark curve
            const Eigen::Matrix<T, 2, -1> curvePts = landmarkInstancePtr->Points(landmarkConfiguration->IndicesForCurve(contourName));

            if ((meshContourPoints.size() > 0) && (curvePts.cols() > 0))
            {
                Polyline<T, 2> polyline(curvePts);
                if (curveResampling > 1)
                {
                    polyline = CatmullRom<T, 2>(polyline.ControlPoints(), curveResampling, /*closed=*/false).SampledPoints();
                }
                for (size_t i = 0; i < meshContourPoints.size(); i++)
                {
                    const int vID1 = meshContourPoints[i].vID1;
                    const int vID2 = meshContourPoints[i].vID2;
                    const T w1 = meshContourPoints[i].w1;
                    const T w2 = T(1) - w1;

                    const Eigen::Vector3<T> pix = KR * (vertices.col(vID1) * w1 + vertices.col(vID2) * w2) + Kt;
                    const T x = pix[0];
                    const T y = pix[1];
                    const T z = pix[2];
                    const T invZ = T(1) / z;
                    Eigen::Vector2<T> target;
                    Eigen::Vector2<T> normal;
                    T confidence;
                    polyline.ClosestPointAndNormal(pix.template head<2>() * invZ, target, normal, confidence);

                    const T weight = std::sqrt(userDefinedWeight * landmarksWeight * confidence);
                    const bool isValid = (meshContourPoints[i].type == MeshContourPoint<T>::Type::CONTOUR ||
                                          (constrainContourBorder && meshContourPoints[i].type == MeshContourPoint<T>::Type::BORDER_BACK));
                    if ((weight <= 0) || !isValid) { continue; }

                    const T residual = weight * normal.dot(invZ * pix.template head<2>() - target);

                    Eigen::Matrix<T, 1, 3> drdV;
                    drdV(0, 0) = weight * invZ * (normal[0] * (KR(0, 0) - (x * invZ) * KR(2, 0)) + normal[1] * (KR(1, 0) - (y * invZ) * KR(2, 0)));
                    drdV(0, 1) = weight * invZ * (normal[0] * (KR(0, 1) - (x * invZ) * KR(2, 1)) + normal[1] * (KR(1, 1) - (y * invZ) * KR(2, 1)));
                    drdV(0, 2) = weight * invZ * (normal[0] * (KR(0, 2) - (x * invZ) * KR(2, 2)) + normal[1] * (KR(1, 2) - (y * invZ) * KR(2, 2)));
                    const T huberScale = HuberScale(normal.dot(invZ * pix.template head<2>() - target), huberPixels);
                    contourVertexConstraints.AddConstraint(Eigen::Vector2i(vID1, vID2), Eigen::Vector2<T>(w1, w2), Eigen::Vector<T, 1>(huberScale * residual), huberScale * drdV);
                }
            }
        }
    }
}

template class LandmarkConstraints2DHuber<float>;
template class LandmarkConstraints2DHuber<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
