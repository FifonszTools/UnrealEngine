// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/RigCalibrationTools.h>
#include <nrr/PatchBlendModel.h>
#include <nrr/VertexWeights.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPoolUtils.h>
#include <rig/RigGeometry.h>
#include <geo/ObjFileFormat.h>

#include <numeric>
#include <filesystem>
#include <iostream>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

std::vector<int> GetMeshWithBlendshapeIndices(dna::Reader* reader)
{
    std::vector<int> output;
    for (int i = 0; i < (int)reader->getMeshCount(); ++i)
    {
        const std::uint16_t numBlendshapeTargets = reader->getBlendShapeTargetCount((uint16_t)i);
        if (numBlendshapeTargets > std::uint16_t(0))
        {
            output.push_back(i);
        }
    }
    return output;
}

/**
 * @brief Decodes expression model data into joint deltas and blendshape deltas
 *
 * The evaluated data is organized in the following manner:
 * (joint translations deltas, joint rotations deltas, blendshape deltas)
 *
 * Method unpacks this and puts the joints deltas in the following order:
 * (joint_0 trans delta, joint_0 rot delta, joint_1 trans delta, joint_1 rot delta, ...)
 *
 * Expression model blendshape deltas correspond to the head mesh. Blendshape deltas are packed
 * into a vector of matrices, where the first matrix is for the head mesh, and there are 3 additional
 * empty matrices. This empty matrices correspond to the deltas of 2 eyes and the teeth, but we do not use them
 *
 * @param[in] input - blendshape delta matrices to be converted
 *
 * @return Pair that contains the joint and blendshape deltas
 */
std::pair<Eigen::VectorXf, std::map<std::string, Eigen::Matrix<float, 3, -1>>> DecodeExpressionModelData(const Eigen::Matrix3Xf& evaluatedModelData,
                                                                                                         int jointCount,
                                                                                                         std::vector<std::pair<std::string,
                                                                                                                               int>> perMeshVtxCount)
{
    const int dofPerJoint = 9;
    const int jointTransformTypeCount = 3;
    Eigen::VectorXf jointDeltasVec = Eigen::VectorXf::Zero(jointCount * dofPerJoint);
    std::vector<int> spVec;

    const int modelDim = (int)evaluatedModelData.cols();

    bool isJointsOnly = modelDim == jointTransformTypeCount * jointCount ? true : false;

    // separation for joint behavior per expression
    for (int i = 0; i < jointTransformTypeCount; ++i)
    {
        spVec.push_back(jointCount);
    }
    if (!isJointsOnly)
    {
        for (int i = 0; i < (int)perMeshVtxCount.size(); ++i)
        {
            spVec.push_back(perMeshVtxCount[i].second);
        }
    }

    const auto splitedVertices = geoutils::SplitVertices<float>(evaluatedModelData, spVec);
    Eigen::Matrix<float, 3, -1> tMatrix = splitedVertices[0];
    Eigen::Matrix<float, 3, -1> rMatrix = splitedVertices[1];
    Eigen::Matrix<float, 3, -1> sMatrix = splitedVertices[2];
    constexpr float degToRad = float(CARBON_PI / 180.0);
    for (int jointId = 0; jointId < jointCount; ++jointId)
    {
        const Eigen::Vector3f& translation = tMatrix.col(jointId);
        const Eigen::Vector3f& rotation = degToRad * rMatrix.col(jointId);
        const Eigen::Vector3f& scale = sMatrix.col(jointId);

        jointDeltasVec(dofPerJoint * jointId + 0) = translation[0];
        jointDeltasVec(dofPerJoint * jointId + 1) = translation[1];
        jointDeltasVec(dofPerJoint * jointId + 2) = translation[2];
        jointDeltasVec(dofPerJoint * jointId + 3) = rotation[0];
        jointDeltasVec(dofPerJoint * jointId + 4) = rotation[1];
        jointDeltasVec(dofPerJoint * jointId + 5) = rotation[2];
        jointDeltasVec(dofPerJoint * jointId + 6) = scale[0];
        jointDeltasVec(dofPerJoint * jointId + 7) = scale[1];
        jointDeltasVec(dofPerJoint * jointId + 8) = scale[2];
    }

    // The rig contains 4 meshes that we are interested in, so we need to provide
    // blendshapes for all of them. As we only have the data for the head mesh (index 0),
    // we add empty matrices for the rest
    std::map<std::string, Eigen::Matrix<float, 3, -1>> blendshapeDeltas;
    for (int i = 0; i < (int)perMeshVtxCount.size(); ++i)
    {
        if (isJointsOnly)
        {
            blendshapeDeltas[perMeshVtxCount[i].first] = Eigen::Matrix<float, 3, -1>::Zero(3, perMeshVtxCount[i].second);
        }
        else
        {
            blendshapeDeltas[perMeshVtxCount[i].first] = splitedVertices[i + jointTransformTypeCount];
        }
    }

    return { jointDeltasVec, blendshapeDeltas };
}

Eigen::VectorXf RigCalibrationTools::GetBlendshapesFromGeneCode(const Eigen::VectorXf &jointsParams,
                                                                const std::shared_ptr<IdentityBlendModel<float, -1>> jointsModel,
                                                                const std::string expressionName,
                                                                const std::shared_ptr<ModelData> &data,
                                                                float lambda)
{
    auto geneCodeMatrices = data->GetRegionGeneCodeMatrices();
    auto geneCodeRanges = data->GetRegionGeneCodeExprRanges();

    std::vector<Eigen::VectorXf> outputParams;
    int outputParamsLen = 0;

    for (int r = 0; r < jointsModel->NumRegions(); ++r)
    {
        const auto &regionName = jointsModel->RegionName(r);
        const auto regionGeneCodeMatrixIt = geneCodeMatrices.find(regionName);
        if (regionGeneCodeMatrixIt == geneCodeMatrices.end())
        {
            CARBON_CRITICAL("No region {} in the character code matrix.", regionName);
        }

        const auto expressionRegionRangeIt = geneCodeRanges.find(regionName);
        if (expressionRegionRangeIt == geneCodeRanges.end())
        {
            CARBON_CRITICAL("No region {} in the character code matrix.", regionName);
        }

        const auto &[regionMean, regionModes] = regionGeneCodeMatrixIt->second;
        const auto &expressionRangesForRegion = expressionRegionRangeIt->second;

        // extract parameters for the current region and the corresponding modes and mean from gene code mat
        const auto &[regionStart, regionEnd] = jointsModel->RegionRanges()[r];
        const auto regionJointParams = jointsParams.segment(regionStart, regionEnd - regionStart);

        const auto expressionRangeForRegionIt = expressionRangesForRegion.find(expressionName);
        if (expressionRangeForRegionIt == expressionRangesForRegion.end())
        {
            CARBON_CRITICAL("No model {} for region.", expressionName);
        }

        // extract modes and mean from gene code that corresponds to the expressions
        const int numRows = (int)regionJointParams.size();
        const int numCols = (int)regionModes.rows();
        Eigen::MatrixXf A = Eigen::MatrixXf::Zero(numRows, numCols);
        Eigen::VectorXf b = Eigen::VectorXf::Zero(numRows);
        Eigen::VectorXf regMean = Eigen::VectorXf::Zero(numRows);

        const auto [start, end] = expressionRangeForRegionIt->second;
        for (int j = start, rowIter = 0; j < start + regionJointParams.size(); ++j, ++rowIter)
        {
            A.row(rowIter) = regionModes.col(j);
            regMean[rowIter] = regionMean[j];
        }

        b = regionJointParams;

        b -= regMean;

        Eigen::Matrix<float, -1, -1> E = Eigen::Matrix<float, -1, -1>::Identity(A.cols(), A.cols());
        const Eigen::VectorXf x = (A.transpose() * A + lambda * E).inverse() * A.transpose() * b;

        const Eigen::VectorXf reconstruction = (regionModes.transpose() * x);
        Eigen::VectorXf allWeights = regionMean + reconstruction;

        Eigen::VectorXf outputRegionParams = allWeights.segment(start, end - start);

        // use joint parameters from fitting
        outputRegionParams.segment(0, regionJointParams.size()) = regionJointParams;

        outputParams.push_back(outputRegionParams);
        outputParamsLen += (int)outputRegionParams.size();
    }

    Eigen::VectorXf output = Eigen::VectorXf::Zero(outputParamsLen);
    int iter = 0;
    for (int i = 0; i < (int)outputParams.size(); ++i)
    {
        output.segment(iter, outputParams[i].size()) = outputParams[i];
        iter += (int)outputParams[i].size();
    }
    return output;
}

struct NeutralData RigCalibrationTools::FitNeutralToTargetData(const std::shared_ptr<ModelData>& data,
                                                               const std::map<std::string, Mesh<float>>& targetMeshes,
                                                               const std::map<std::string, Eigen::VectorXf>& targetMasks,
                                                               dna::Reader* dnaTemplateReader,
                                                               NeutralPoseFittingParams<float> params,
                                                               const std::vector<int>& meshIds)
{
    // Use the model data manipulator to split the data into joints and vertices data
    auto identityModel = data->GetModel(data->GetNeutralName());
    auto fullPatchBlendModel = std::make_shared<PatchBlendModel<float>>();
    fullPatchBlendModel->LoadFromIdentityModel(identityModel);

    std::vector<Eigen::Matrix3Xf> targets;
    std::vector<Eigen::VectorXf> masks;
    std::vector<int> reductionIndices;

    int currentPosition = (int)dnaTemplateReader->getJointCount();
    for (int i = 0; i < (int)meshIds.size(); ++i)
    {
        int meshId = meshIds[i];
        int numVertices = (int)dnaTemplateReader->getVertexPositionCount((uint16_t)meshId);
        std::string meshName = (std::string)dnaTemplateReader->getMeshName((uint16_t)meshId);

        auto it = targetMeshes.find(meshName);
        if (it != targetMeshes.end())
        {
            const auto& targetMesh = it->second;
            targets.push_back(targetMesh.Vertices());
            auto maskIt = targetMasks.find(meshName);
            if (maskIt != targetMasks.end())
            {
                masks.push_back(maskIt->second);
            }
            else
            {
                masks.push_back(Eigen::VectorXf::Ones(targetMesh.NumVertices()));
            }
            int startId = currentPosition;
            int endId = currentPosition + numVertices;
            for (int id = startId; id < endId; ++id)
            {
                reductionIndices.push_back(id);
            }
        }
        currentPosition += numVertices;
    }

    auto targetMatrix = geoutils::CombinePoints(targets);
    auto targetMask = geoutils::CombinePoints(masks);

    auto reducedPatchBlendModel = fullPatchBlendModel->Reduce(reductionIndices);
    const Eigen::Matrix<float, 3, -1> reducedBaseVertices = reducedPatchBlendModel->BaseVertices();

    VertexWeights<float> weights(targetMask);

    float modelToTargetScale = 1.0f;
    Affine<float, 3, 3> modelToTargetRigid;

    if (data->GetStabilizationModel())
    {
        Eigen::VectorXf result;
        int meshId = meshIds[0];
        std::string meshName = (std::string)dnaTemplateReader->getMeshName((uint16_t)meshId);
        auto it = targetMeshes.find(meshName);
        if (it != targetMeshes.end())
        {
            const auto& targetMesh = it->second;
            const auto& mask = targetMasks.at(meshName);
            std::tie(modelToTargetScale, modelToTargetRigid) = NeutralPoseFittingOptimization<float>::RegisterPose(targetMesh.Vertices(),
                                                                                                                   data->GetStabilizationModel(),
                                                                                                                   params,
                                                                                                                   mask,
                                                                                                                   result);
        }
    }
    else
    {
        Eigen::Matrix<float, 3, -1> procrustesSrc = Eigen::Matrix<float, 3, -1>::Zero(3, weights.NonzeroVertices().size());
        Eigen::Matrix<float, 3, -1> procrustesDst = Eigen::Matrix<float, 3, -1>::Zero(3, weights.NonzeroVertices().size());

        for (int i = 0; i < (int)weights.NonzeroVertices().size(); ++i)
        {
            procrustesSrc.col(i) = reducedBaseVertices.col(weights.NonzeroVertices()[i]);
            procrustesDst.col(i) = targetMatrix.col(weights.NonzeroVertices()[i]);
        }

        if (params.rigidFitOptimizeScale)
        {
            std::tie(modelToTargetScale, modelToTargetRigid) = Procrustes<float, 3>::AlignRigidAndScale(procrustesSrc, procrustesDst);
            // TODO: added the scale to the translation as all subsequent
            //       code assumes  scale * (R * vertices + t) instead of R * scale * vertices + t
            //       I would recommend to change code to use the correct scaling instead of the change here
            modelToTargetRigid.SetTranslation(modelToTargetRigid.Translation() / modelToTargetScale);
        }
        else
        {
            modelToTargetRigid = Procrustes<float, 3>::AlignRigid(procrustesSrc, procrustesDst);
        }
    }

    // scale target to model
    const auto targetToModelScale = 1.0f / modelToTargetScale;
    targetMatrix = targetToModelScale * targetMatrix;
    modelToTargetRigid.SetTranslation(targetToModelScale * modelToTargetRigid.Translation());

    auto patchBlendModelOptimizationState = fullPatchBlendModel->CreateOptimizationState();
    std::vector<int> vtxIds(reducedBaseVertices.cols());
    std::iota(vtxIds.begin(), vtxIds.end(), 0);
    Eigen::VectorXi targetVtxIds = Eigen::Map<Eigen::VectorXi>(vtxIds.data(), vtxIds.size());

    // fit neutral
    modelToTargetRigid = NeutralPoseFittingOptimization<float>::RegisterPose(targetMatrix,
                                                                             targetVtxIds,
                                                                             modelToTargetRigid,
                                                                             reducedPatchBlendModel,
                                                                             patchBlendModelOptimizationState,
                                                                             params,
                                                                             targetMask);
    auto fullPatchBlendModelState = fullPatchBlendModel->CreateState();
    // copy optimization state from reduced model to full model
    patchBlendModelOptimizationState.CopyToState(fullPatchBlendModelState);

    NeutralData outputData;
    outputData.patchBlendModelState = fullPatchBlendModelState;

    const Eigen::Matrix3Xf evaluatedModelData = fullPatchBlendModel->DeformedVertices(fullPatchBlendModelState);

    outputData.transformToTarget = modelToTargetRigid;
    outputData.scaleToTarget = modelToTargetScale;
    outputData.jointPositions = evaluatedModelData.block(0, 0, 3, (int)dnaTemplateReader->getJointCount());
    outputData.perAssetVertices.clear();
    outputData.perAssetDeltas.clear();

    int currentGlbVtxId = (int)dnaTemplateReader->getJointCount();
    for (auto meshIndex : meshIds)
    {
        int numVertices = (int)dnaTemplateReader->getVertexPositionCount((uint16_t)meshIndex);
        std::string meshName = (std::string)dnaTemplateReader->getMeshName((uint16_t)meshIndex);

        const Eigen::Matrix<float, 3, -1> vertices = evaluatedModelData.block(0, currentGlbVtxId, 3, numVertices);
        currentGlbVtxId += numVertices;

        outputData.perAssetVertices[meshName] = vertices;
        auto targetIt = targetMeshes.find(meshName);
        if (targetIt != targetMeshes.end())
        {
            outputData.perAssetDeltas[meshName] = modelToTargetRigid.Inverse().Transform((1.0f / modelToTargetScale) * targetIt->second.Vertices()) - vertices;
        }
    }

    return outputData;
}

SkinningData RigCalibrationTools::DecodeSkinningData(const std::map<std::string, SkinningRegionData>& model,
                                                     const std::map<std::string, Eigen::VectorXf>& currentParams,
                                                     dna::Reader* dnaReader,
                                                     const std::vector<int>& meshIds)
{
    SkinningData output;

    RigGeometry<float> rigGeometry;
    rigGeometry.Init(dnaReader);

    for (int m = 0; m < (int)meshIds.size(); ++m)
    {
        int meshId = meshIds[m];
        const auto& meshName = rigGeometry.GetMeshName(meshId);
        const auto& skinning = rigGeometry.VertexInfluenceWeights(meshName);

        output.skinningWeights[meshName] = Eigen::MatrixXf::Zero(skinning.rows(), skinning.cols());
    }

    for (const auto &[regionName, regionModel] : model)
    {
        const auto regionParams = currentParams.at(regionName);

        Eigen::VectorXf flatResult = regionModel.mean + regionModel.modes * regionParams;
        Eigen::MatrixXf skinningBlock = Eigen::Map<Eigen::MatrixXf>(flatResult.data(),
                                                                    regionModel.combinedVertexMapping.size(),
                                                                    regionModel.jointsMapping.size());

        for (int i = 0; i < regionModel.combinedVertexMapping.size(); ++i)
        {
            int globalVertexPos = regionModel.combinedVertexMapping[i];
            int meshId = -1;
            int accVtxCount = 0;
            int currentStartVertex = 0;
            for (int m = 0; m < (int)meshIds.size(); ++m)
            {
                const int vertexCount = rigGeometry.GetMesh(meshIds[m]).NumVertices();
                accVtxCount += vertexCount;

                if (globalVertexPos >= 0 && globalVertexPos < accVtxCount)
                {
                   meshId = meshIds[m];
                   break;
                }

                currentStartVertex += vertexCount;
            }

            int jointIt = 0;
            int localVertexPos = globalVertexPos - currentStartVertex;
            for (int jointIndex : regionModel.jointsMapping)
            {
                float newSkinningValue = skinningBlock(i, jointIt);
                output.skinningWeights[rigGeometry.GetMeshName(meshId)](localVertexPos, jointIndex) += newSkinningValue;
                jointIt++;
            }
        }
    }

    return output;
}

ExpressionData RigCalibrationTools::DecodeExpressionData(const std::shared_ptr<IdentityBlendModel<float, -1>>& model,
                                                         const Eigen::VectorXf& currentParams,
                                                         dna::Reader* dnaReader)
{
    ExpressionData output;

    std::vector<int> blendshapeMeshesIndices = GetMeshWithBlendshapeIndices(dnaReader);
    std::vector<std::pair<std::string, int>> perMeshVertexCount;
    for (auto& meshId : blendshapeMeshesIndices)
    {
        perMeshVertexCount.push_back(std::pair<std::string, int>((std::string)dnaReader->getMeshName((uint16_t)meshId),
                                                                 (int)dnaReader->getVertexPositionCount((uint16_t)meshId)));
    }

    auto evaluatedData = model->Evaluate(currentParams);
    auto jointsAndBlendshapesPair = DecodeExpressionModelData(evaluatedData, dnaReader->getJointCount(), perMeshVertexCount);

    output.jointDeltas = jointsAndBlendshapesPair.first;
    output.blendshapeDeltas = jointsAndBlendshapesPair.second;

    return output;
}

ExpressionData RigCalibrationTools::DecodeExpressionData(const std::shared_ptr<RigLogic<float>> rigLogic,
                                                         const SparseMatrix<float>& currJointMatrix,
                                                         const std::map<std::string, float>& controls)
{
    ExpressionData output;

    const int dofPerJoint = 9;
    const int jointCount = rigLogic->NumJoints();

    // Construct input controls from mapping
    Eigen::VectorXf guiControls(rigLogic->NumGUIControls());
    guiControls.setZero();
    for (auto [name, value] : controls)
    {
        guiControls[rigLogic->GuiControlIndex(name.c_str())] = value;
    }

    // Evaluate RigLogic to get joint deltas
    DiffData<float> diffGuiControls(guiControls);
    DiffData<float> diffRawControls = rigLogic->EvaluateRawControls(diffGuiControls);
    DiffData<float> diffPsd = rigLogic->EvaluatePSD(diffRawControls);
    DiffDataSparseMatrix<float> diffJointMatrix(currJointMatrix);
    DiffData<float> diffJoints = rigLogic->EvaluateJoints(diffPsd, diffJointMatrix);

    Eigen::VectorXf jointDeltasVec = diffJoints.Value();
    if (jointDeltasVec.size() != dofPerJoint * jointCount) {
        CARBON_CRITICAL("JointDeltasVec from RigLogic size {} does not match expected joint size {}", jointDeltasVec.size(), dofPerJoint * jointCount);
    }

    output.jointDeltas = jointDeltasVec;
    // As we only optimized for joints, don't add blendshape information

    return output;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
