// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <cstdint>
#include <rigcalibration/RigCalibrationDnaInterface.h>
#include <rigcalibration/RigCalibrationTools.h>
#include <rigcalibration/ExpressionRefinement.h>
#include <geo/GeometryHelpers.h>
#include <nls/geometry/BarycentricCoordinates.h>
#include <nls/geometry/AffineVariable.h>
#include <nls/geometry/QuaternionVariable.h>
#include <rig/RigUtils.h>
#include <nrr/GridDeformation.h>
#include <dnacalib/rig/Rig.h>

#include <carbon/io/Utils.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPool.h>
#include <carbon/utils/TaskThreadPoolUtils.h>

#include "RigCalibrationUtils.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <numeric>
#include <algorithm>
#include <fstream>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
std::vector<T> rlToVec(const dna::ConstArrayView<T>& view) { return std::vector<T>(view.begin(), view.end()); }

template <class T>
std::vector<T> Apply(const dna::ConstArrayView<T>& a, const dna::ConstArrayView<T>& b, DnaOperations::Type operation)
{
    std::vector<T> output(a.size());

    for (int i = 0; i < (int)output.size(); ++i)
    {
        if (operation == DnaOperations::Type::Add)
        {
            output[i] = a[i] + b[i];
        }
        else if (operation == DnaOperations::Type::Subtract)
        {
            output[i] = a[i] - b[i];
        }
        else
        {
            CARBON_CRITICAL("Operation not supported.");
        }
    }

    return output;
}

std::pair<std::vector<uint32_t>, std::vector<tdm::fvec3>> Apply(const dna::ConstArrayView<uint32_t>& idcsA,
                                                                const dna::ConstArrayView<uint32_t>& idcsB,
                                                                const dna::ConstArrayView<tdm::fvec3>& a,
                                                                const dna::ConstArrayView<tdm::fvec3>& b,
                                                                const DnaOperations::Type& operation)
{
    const auto vertexIndicesDna1 = rlToVec<uint32_t>(idcsA);
    const auto vertexIndicesDna2 = rlToVec<uint32_t>(idcsB);

    const auto numDeltas = a.size();
    const auto numDeltas2 = b.size();
    std::vector<uint32_t> foundIds;
    std::vector<tdm::fvec3> resultDeltas;

    for (int deltaIndex = 0; deltaIndex < int(numDeltas); deltaIndex++)
    {
        const tdm::fvec3 delta = a[deltaIndex];
        const auto vID = vertexIndicesDna1[deltaIndex];

        auto it = std::find(vertexIndicesDna2.begin(), vertexIndicesDna2.end(), vID);
        if (it != vertexIndicesDna2.end())
        {
            auto dId2 = std::distance(vertexIndicesDna2.begin(), it);
            const tdm::fvec3 delta2 = b[dId2];

            if (operation == DnaOperations::Type::Add)
            {
                tdm::fvec3 res = delta + delta2;
                resultDeltas.push_back(res);
            }
            else if (operation == DnaOperations::Type::Subtract)
            {
                tdm::fvec3 res = delta - delta2;
                resultDeltas.push_back(res);
            }
            foundIds.push_back(vID);
        }
    }
    for (int deltaIndex = 0; deltaIndex < int(numDeltas); deltaIndex++)
    {
        const int vID = (int)vertexIndicesDna1[deltaIndex];
        auto it = std::find(foundIds.begin(), foundIds.end(), uint32_t(vID));
        if (it == foundIds.end())
        {
            const tdm::fvec3 delta = a[deltaIndex];
            resultDeltas.push_back(delta);
            foundIds.push_back(vID);
        }
    }
    for (int deltaIndex = 0; deltaIndex < int(numDeltas2); deltaIndex++)
    {
        const int vID = (int)vertexIndicesDna2[deltaIndex];
        auto it = std::find(foundIds.begin(), foundIds.end(), uint32_t(vID));
        if (it == foundIds.end())
        {
            if (operation == DnaOperations::Type::Add)
            {
                const tdm::fvec3 delta2 = b[deltaIndex];
                resultDeltas.push_back(delta2);
            }
            else if (operation == DnaOperations::Type::Subtract)
            {
                const tdm::fvec3 delta2 = -b[deltaIndex];
                resultDeltas.push_back(delta2);
            }
            foundIds.push_back(vID);
        }
    }

    return std::make_pair(foundIds, resultDeltas);
}

void DnaOperations::Transform(float scale, const Affine<float, 3, 3>& transform, dna::Reader* inputReader, dna::Writer* outputWriter)
{
    auto dnaReader = dnac2::makeScoped<dnac2::DNACalibDNAReader>(inputReader);

    if (scale != 1.0f)
    {
        dnac2::ScaleCommand scaleCommand;
        scaleCommand.setScale(scale);
        scaleCommand.run(dnaReader.get());
    }

    Affine<float, 3, 3> identity;
    if (transform.Matrix() != identity.Matrix())
    {
        Eigen::Vector3f rot = RotationMatrixToEulerXYZ(transform.Linear());
        dnac2::Vector3 degrees;
        degrees.x = rad2degree(rot[0]);
        degrees.y = rad2degree(rot[1]);
        degrees.z = rad2degree(rot[2]);

        dnac2::Vector3 translation;
        translation.x = scale * transform.Translation()[0];
        translation.y = scale * transform.Translation()[1];
        translation.z = scale * transform.Translation()[2];

        dnac2::RotateCommand rotateCommand;
        rotateCommand.setRotation(degrees);
        rotateCommand.run(dnaReader.get());

        dnac2::TranslateCommand translateCommand;
        translateCommand.setTranslation(translation);
        translateCommand.run(dnaReader.get());
    }

    outputWriter->setFrom(dnaReader.get());
    rigutils::SetLatestFileFormatVersion(outputWriter);
}

void DnaOperations::ApplyDnaExpressionsOnly(dna::Reader* dna1,
                                            dna::Reader* dna2,
                                            const DnaOperations::Type& operation,
                                            dnac2::RigDefinitionReader* rdf1,
                                            dnac2::RigDefinitionReader* rdf2,
                                            dna::Writer* writer,
                                            const std::shared_ptr<TaskThreadPool>& taskThreadPool)
{
    if (rdf1->getExpressionCount() != rdf2->getExpressionCount())
    {
        LOG_ERROR("Failed to apply dna as rig definitions are not compatible. Expression count {} vs {}", rdf1->getExpressionCount(),
                  rdf2->getExpressionCount());
        return;
    }

    for (uint16_t i = 0; i < rdf1->getExpressionCount(); ++i)
    {
        if (rdf1->getExpressionName(i) != rdf2->getExpressionName(i))
        {
            LOG_ERROR("Failed to apply dna as rig definitions are not compatible. Expression name on index {} - {} vs {}",
                      i,
                      rdf1->getExpressionName(i),
                      rdf2->getExpressionName(i));
            return;
        }
    }

    auto r1 = pma::makeScoped<dnac2::Rig>(rdf1, dna1);
    auto r2 = pma::makeScoped<dnac2::Rig>(rdf2, dna2);

    std::vector<uint16_t> blendshapeMeshIndices;
    for (uint16_t m = 0; m < dna1->getMeshCount(); ++m)
    {
        const std::uint16_t numBlendshapeTargets = dna1->getBlendShapeTargetCount(m);
        if (numBlendshapeTargets > std::uint16_t(0))
        {
            blendshapeMeshIndices.push_back(m);
        }
    }

    // Per-rig mutexes for thread-safe getJointsDelta calls inside the parallel
    // section. See GetJointsDeltaSafe for the race description.
    std::mutex r1JointsDeltaMutex;
    std::mutex r2JointsDeltaMutex;

    auto updateExpressions = [&](int start, int end)
        {
            for (uint16_t e = static_cast<uint16_t>(start); e < static_cast<uint16_t>(end); ++e)
            {
                const auto phaseCount = rdf1->getExpressionPhaseCount(e);
                for (uint16_t p = 0; p < phaseCount; ++p)
                {
                    const std::vector<float> jointsR1 = GetJointsDeltaSafe(r1.get(), e, p, r1JointsDeltaMutex);
                    const std::vector<float> jointsR2 = GetJointsDeltaSafe(r2.get(), e, p, r2JointsDeltaMutex);

                    auto result = Apply(dna::ConstArrayView<float>{jointsR1}, dna::ConstArrayView<float>{jointsR2}, operation);
                    r1->setJointsDelta(e, p, result);

                    for (uint16_t mLocal = 0; mLocal < (uint16_t)blendshapeMeshIndices.size(); ++mLocal)
                    {
                        // dnac2 stores corrective BS keyed by *global* mesh index (the value
                        // the writer at RigCalibration.cpp ~line 3912 passes). The BS-list-local
                        // loop variable only coincides with the global index when
                        // blendshapeMeshIndices == [0, 1, ..., n-1]. For DNAs that skip non-BS
                        // meshes in the BS list (e.g. our test rig: [0,1,3,4,8]) passing mLocal
                        // would silently read/write the wrong storage slot.
                        const uint16_t m = blendshapeMeshIndices[mLocal];

                        // The BS getters return views into the same mutable per-rig cache the
                        // joint getters above use, so they need the same serialization; reading
                        // them raw here let one thread's views be clobbered by another's fill.
                        const std::vector<tdm::fvec3> correctiveBsR1 =
                            GetCorrectiveBlendShapeDeltasSafe(r1.get(), e, p, m, r1JointsDeltaMutex);
                        const std::vector<tdm::fvec3> correctiveBsR2 =
                            GetCorrectiveBlendShapeDeltasSafe(r2.get(), e, p, m, r2JointsDeltaMutex);
                        const std::vector<std::uint32_t> indicesBsR1 =
                            GetCorrectiveBlendShapeVertexIndicesSafe(r1.get(), e, p, m, r1JointsDeltaMutex);
                        const std::vector<std::uint32_t> indicesBsR2 =
                            GetCorrectiveBlendShapeVertexIndicesSafe(r2.get(), e, p, m, r2JointsDeltaMutex);

                        auto [resIds, resVal] = Apply(dna::ConstArrayView<std::uint32_t>{indicesBsR1},
                                                      dna::ConstArrayView<std::uint32_t>{indicesBsR2},
                                                      dna::ConstArrayView<tdm::fvec3>{correctiveBsR1},
                                                      dna::ConstArrayView<tdm::fvec3>{correctiveBsR2},
                                                      operation);
                        r1->setCorrectiveBlendShape(e, p, m, resIds, resVal);
                    }
                }
            }
        };

    if (taskThreadPool)
    {
        taskThreadPool->AddTaskRangeAndWait(static_cast<int>(rdf1->getExpressionCount()), updateExpressions);
    }
    else
    {
        updateExpressions(0, rdf1->getExpressionCount());
    }

    auto output = dnac2::makeScoped<dnac2::DNACalibDNAReader>();

    r1->setCorrectiveBlendShapePruningThreshold(1e-3f);
    r1->exportDNA(output.get());
    writer->setFrom(output.get());
    rigutils::SetLatestFileFormatVersion(writer);
}

void DnaOperations::ApplyDna(dna::Reader* dna1,
                             dna::Reader* dna2,
                             const DnaOperations::Type& operation,
                             dnac2::RigDefinitionReader* rdf1,
                             dnac2::RigDefinitionReader* rdf2,
                             dna::Writer* writer,
                             const std::shared_ptr<TaskThreadPool>& taskThreadPool)
{
    if (rdf1->getExpressionCount() != rdf2->getExpressionCount())
    {
        LOG_ERROR("Failed to apply dna as rig definitions are not compatible. Expression count {} vs {}", rdf1->getExpressionCount(),
                  rdf2->getExpressionCount());
        return;
    }

    for (uint16_t i = 0; i < rdf1->getExpressionCount(); ++i)
    {
        if (rdf1->getExpressionName(i) != rdf2->getExpressionName(i))
        {
            LOG_ERROR("Failed to apply dna as rig definitions are not compatible. Expression name on index {} - {} vs {}",
                      i,
                      rdf1->getExpressionName(i),
                      rdf2->getExpressionName(i));
            return;
        }
    }
    auto r1 = pma::makeScoped<dnac2::Rig>(rdf1, dna1);
    auto r2 = pma::makeScoped<dnac2::Rig>(rdf2, dna2);

    for (int m = 0; m < (int)rdf1->getMeshCount(); ++m)
    {
        auto meshVerticesR1 = r1->getNeutralMesh((uint16_t)m);
        auto meshVerticesR2 = r2->getNeutralMesh((uint16_t)m);
        auto result = Apply<tdm::fvec3>(meshVerticesR1, meshVerticesR2, operation);

        r1->setNeutralMesh((uint16_t)m, dna::ConstArrayView<tdm::fvec3>(result));
    }

    auto neutralJointsR1 = r1->getNeutralJoints();
    auto neutralJointsR2 = r2->getNeutralJoints();

    auto result = Apply<float>(neutralJointsR1, neutralJointsR2, operation);
    r1->setNeutralJoints(result);

    std::vector<uint16_t> blendshapeMeshIndices;
    for (uint16_t m = 0; m < dna1->getMeshCount(); ++m)
    {
        const std::uint16_t numBlendshapeTargets = dna1->getBlendShapeTargetCount(m);
        if (numBlendshapeTargets > std::uint16_t(0))
        {
            blendshapeMeshIndices.push_back(m);
        }
    }

    // Per-rig mutexes for thread-safe getJointsDelta calls inside the parallel
    // section. See GetJointsDeltaSafe for the race description.
    std::mutex r1JointsDeltaMutex;
    std::mutex r2JointsDeltaMutex;

    auto updateExpressions = [&](int start, int end)
        {
            for (uint16_t e = static_cast<uint16_t>(start); e < static_cast<uint16_t>(end); ++e)
            {
                const auto phaseCount = rdf1->getExpressionPhaseCount(e);
                for (uint16_t p = 0; p < phaseCount; ++p)
                {
                    const std::vector<float> jointsR1 = GetJointsDeltaSafe(r1.get(), e, p, r1JointsDeltaMutex);
                    const std::vector<float> jointsR2 = GetJointsDeltaSafe(r2.get(), e, p, r2JointsDeltaMutex);

                    auto result = Apply(dna::ConstArrayView<float>{jointsR1}, dna::ConstArrayView<float>{jointsR2}, operation);
                    r1->setJointsDelta(e, p, result);

                    for (uint16_t mLocal = 0; mLocal < (uint16_t)blendshapeMeshIndices.size(); ++mLocal)
                    {
                        // See comment on the equivalent loop in CombineDna above: dnac2 stores
                        // corrective BS keyed by global mesh index, so we must translate
                        // BS-list-local -> global before calling the getters / setter.
                        const uint16_t m = blendshapeMeshIndices[mLocal];

                        // Same cache-serialization requirement as the joint getters above.
                        const std::vector<tdm::fvec3> correctiveBsR1 =
                            GetCorrectiveBlendShapeDeltasSafe(r1.get(), e, p, m, r1JointsDeltaMutex);
                        const std::vector<tdm::fvec3> correctiveBsR2 =
                            GetCorrectiveBlendShapeDeltasSafe(r2.get(), e, p, m, r2JointsDeltaMutex);
                        const std::vector<std::uint32_t> indicesBsR1 =
                            GetCorrectiveBlendShapeVertexIndicesSafe(r1.get(), e, p, m, r1JointsDeltaMutex);
                        const std::vector<std::uint32_t> indicesBsR2 =
                            GetCorrectiveBlendShapeVertexIndicesSafe(r2.get(), e, p, m, r2JointsDeltaMutex);

                        auto [resIds, resVal] = Apply(dna::ConstArrayView<std::uint32_t>{indicesBsR1},
                                                      dna::ConstArrayView<std::uint32_t>{indicesBsR2},
                                                      dna::ConstArrayView<tdm::fvec3>{correctiveBsR1},
                                                      dna::ConstArrayView<tdm::fvec3>{correctiveBsR2},
                                                      operation);
                        r1->setCorrectiveBlendShape(e, p, m, resIds, resVal);
                    }
                }
            }
        };

    if (taskThreadPool)
    {
        taskThreadPool->AddTaskRangeAndWait(rdf1->getExpressionCount(), updateExpressions);
    }
    else
    {
        updateExpressions(0, rdf1->getExpressionCount());
    }
    auto output = dnac2::makeScoped<dnac2::DNACalibDNAReader>();

    r1->setCorrectiveBlendShapePruningThreshold(1e-3f);
    r1->exportDNA(output.get());
    writer->setFrom(output.get());
    rigutils::SetLatestFileFormatVersion(writer);
}

std::map<std::string, int> DnaCalibExpressionNameToIndexMap(const dnac2::RigDefinitionBinaryStreamReader* rigDefReader)
{
    std::map<std::string, int> mapping;

    uint16_t numExpressions = rigDefReader->getExpressionCount();

    for (uint16_t i = 0; i < numExpressions; ++i)
    {
        std::string expressionName = (std::string)rigDefReader->getExpressionName(i);
        mapping[expressionName] = i;
    }
    return mapping;
}

struct RigCalibrationDnaInterface::Private
{
    dna::Reader* dnaResource;
    dnac2::RigDefinitionBinaryStreamReader* rdfReader;
    std::shared_ptr<RigGeometry<float>> rigGeometry;
    pma::ScopedPtr<dnac2::Rig> dnaCalibRig;

    float prunningThreshold = 1e-3f;

    Eigen::VectorXf jointScaleMultipler;

    std::map<int, Eigen::VectorXf> blendshapeScaleMultiplier;

    std::map<std::string, Eigen::VectorXf> jointDeltas;
    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> blendshapeDeltas;
    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> sculptDeltas;

    std::map<std::string, std::vector<std::string>>* predefinedInfluencedExpressionsUpstream;
    std::map<std::string, std::vector<std::string>>* predefinedInfluencedExpressionsDownstream;

    std::shared_ptr<TaskThreadPool> threadPool;

    std::vector<std::string> outputMeshNames;
};

RigCalibrationDnaInterface::RigCalibrationDnaInterface()
    : m(new Private)
{}

RigCalibrationDnaInterface::~RigCalibrationDnaInterface()
{}

bool RigCalibrationDnaInterface::Init(dna::Reader* dnaReader, dnac2::RigDefinitionBinaryStreamReader* rdfReader, const std::shared_ptr<TaskThreadPool>& taskThreadPool)
{
    m->dnaResource = dnaReader;
    m->jointScaleMultipler = Eigen::VectorXf::Ones(dnaReader->getJointCount());
    m->threadPool = taskThreadPool;

    m->rigGeometry = std::make_shared<RigGeometry<float>>();
    if (!m->rigGeometry->Init(m->dnaResource, /*withJointScaling=*/true))
    {
        return false;
    }

    const auto& blendshapeMeshIds = m->rigGeometry->GetBlendshapeMeshIndices();

    for (const auto& meshId : blendshapeMeshIds)
    {
        m->blendshapeScaleMultiplier[meshId] = Eigen::VectorXf::Ones(m->rigGeometry->GetMesh(meshId).NumVertices());
    }

    m->rdfReader = rdfReader;

    if (!m->dnaResource || !m->rdfReader)
    {
        return false;
    }

    m->dnaCalibRig = pma::makeScoped<dnac2::Rig>(m->rdfReader, m->dnaResource);

    if (!m->dnaCalibRig)
    {
        CARBON_CRITICAL("RigCalibrationDnaInterface: could not init dnaCalibRig: {}", sc::Status::get().message);
    }

    m->sculptDeltas.clear();

    return true;
}

void RigCalibrationDnaInterface::SetPerRegionJointAndBlendshapeScale(const std::vector<VertexWeights<float>>& perRegionJointWeights,
                                                                     const std::map<int,
                                                                                    std::vector<VertexWeights<float>>>& perRegionBlendshapeWeights,
                                                                     const std::vector<float>& perRegionScale)
{
    m->jointScaleMultipler = Eigen::VectorXf::Zero(m->dnaResource->getJointCount());

    for (int r = 0; r < (int)perRegionJointWeights.size(); ++r)
    {
        const auto& regionWeights = perRegionJointWeights[r];
        const auto& regionScale = perRegionScale[r];

        for (const auto& [jointId, weight] : regionWeights.NonzeroVerticesAndWeights())
        {
            m->jointScaleMultipler[jointId] += weight * regionScale;
        }
    }

    for (const auto& [meshId, blendshapeWeights] : perRegionBlendshapeWeights)
    {
        auto&& bsIt = m->blendshapeScaleMultiplier.find(meshId);
        if (bsIt == m->blendshapeScaleMultiplier.end())
        {
            CARBON_CRITICAL("No mesh with blendshapes with ID {}", meshId);
        }

        auto&& currentBsMultiplier = bsIt->second;

        currentBsMultiplier = Eigen::VectorXf::Zero(m->rigGeometry->GetMesh(meshId).NumVertices());

        for (int r = 0; r < (int)blendshapeWeights.size(); ++r)
        {
            const auto& regionWeights = blendshapeWeights[r];
            const auto& regionScale = perRegionScale[r];

            for (const auto& [vertexId, weight] : regionWeights.NonzeroVerticesAndWeights())
            {
                currentBsMultiplier[vertexId] += weight * regionScale;
            }
        }
    }
}

void RigCalibrationDnaInterface::SetPrunningThreshold(float threshold) { m->prunningThreshold = threshold; }

void RigCalibrationDnaInterface::SetOutputMeshNames(const std::vector<std::string>& meshNames) { m->outputMeshNames = meshNames; }

void RigCalibrationDnaInterface::SetExpression(const std::string& expressionName,
                                               const Eigen::VectorXf& jointDeltas,
                                               const std::map<std::string,
                                                              Eigen::Matrix3Xf>& blendshapeDeltas,
                                               const std::map<std::string, Eigen::Matrix3Xf>& sculptDeltas)
{
    m->jointDeltas[expressionName] = jointDeltas;
    m->blendshapeDeltas[expressionName] = blendshapeDeltas;
    if (!sculptDeltas.empty())
    {
        m->sculptDeltas[expressionName] = sculptDeltas;
    }
}

void RigCalibrationDnaInterface::SetSculptDeltas(const std::string& expressionName, const std::map<std::string, Eigen::Matrix3Xf>& sculptDeltas)
{
    if (!sculptDeltas.empty())
    {
        m->sculptDeltas[expressionName] = sculptDeltas;
    }
}

void RigCalibrationDnaInterface::RemoveExpression(const std::string& expressionName)
{
    m->jointDeltas.erase(expressionName);
    m->blendshapeDeltas.erase(expressionName);
    if (!m->sculptDeltas.empty())
    {
        m->sculptDeltas.erase(expressionName);
    }
}

void RigCalibrationDnaInterfaceTools::AddRBFControlsFromReference(dna::Reader* referenceDnaReader, dna::Reader* currentDnaReader, dna::Writer* writer)
{
    rigutils::AddRBFLayerToDnaStream(currentDnaReader,
                                     referenceDnaReader,
                                     writer);
}

void RigCalibrationDnaInterfaceTools::UpdateBindPoseJointsFromReference(dna::Reader* referenceDnaReader, dna::Reader* currentDnaReader,
                                                                        const std::vector<std::string>& jointNames, dna::Writer* writer)
{
    auto rigGeometryCurrent = std::make_shared<RigGeometry<float>>();
    rigGeometryCurrent->Init(currentDnaReader);

    auto rigGeometryReferent = std::make_shared<RigGeometry<float>>();
    rigGeometryReferent->Init(referenceDnaReader);

    const int numJoints = rigGeometryCurrent->GetJointRig().NumJoints();

    std::vector<Affine<float, 3, 3>> jointWorldTransforms;
    for (int i = 0; i < numJoints; ++i)
    {
        Affine<float, 3, 3> jointWorldTransform(rigGeometryCurrent->GetBindMatrix(i));
        const auto& jointName = rigGeometryCurrent->GetJointRig().GetJointNames()[i];
        auto jointIt = std::find(jointNames.begin(), jointNames.end(), jointName);

        // copy both translation and rotation from the reference DNA
        if (jointIt != jointNames.end())
        {
            jointWorldTransform = Affine<float, 3, 3>(rigGeometryReferent->GetBindMatrix(i));
        }
        jointWorldTransforms.push_back(jointWorldTransform);
    }

    auto [localRotations, localTranslations] = rigutils::CalculateLocalJointRotationAndTranslation(*rigGeometryCurrent, jointWorldTransforms);

    writer->setNeutralJointTranslations((dna::Vector3*)localTranslations.data(), currentDnaReader->getJointCount());
    writer->setNeutralJointRotations((dna::Vector3*)localRotations.data(), currentDnaReader->getJointCount());
}

void RigCalibrationDnaInterfaceTools::UpdateExpressionJointsFromReference(dna::Reader *transformedRigDnaReader,
                                                                          dna::Reader *transformedRigDnaReaderWithChangedBindPose,
                                                                          const std::vector<std::string> &fixedJointNames,
                                                                          const std::vector<std::string> &expressionNames,
                                                                          dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                                          dna::Writer *writer)
{
    auto rigGeometryTransformed = std::make_shared<RigGeometry<float>>();
    rigGeometryTransformed->Init(transformedRigDnaReader);

    auto rigGeometryTransformedWithChangedBindPose = std::make_shared<RigGeometry<float>>();
    rigGeometryTransformedWithChangedBindPose->Init(transformedRigDnaReaderWithChangedBindPose);

    pma::ScopedPtr<dnac2::Rig> transformedDnaCalibRig = pma::makeScoped<dnac2::Rig>(rdfReader, transformedRigDnaReader);
    pma::ScopedPtr<dnac2::Rig> transformedWithChangedBindPoseDnaCalibRig = pma::makeScoped<dnac2::Rig>(rdfReader, transformedRigDnaReaderWithChangedBindPose);

    const int numJoints = rigGeometryTransformed->GetJointRig().NumJoints();

    const auto dnaCalibMapping = RigCalibration::ExpressionNameToRdfIndexMap(expressionNames, rdfReader);

    auto updateJointDeltasForExpression = [&](int start, int end)
    {
        for (int expressionIndex = start; expressionIndex < end; ++expressionIndex)
        {
            const auto &expressionName = expressionNames[expressionIndex];

            auto it = dnaCalibMapping.find(expressionName);

            if ((it != dnaCalibMapping.end()))
            {

                int expressionId = it->second.first;
                int phase = it->second.second;

                // calculate local ang world joints transforms
                auto jointsWorldTransforms = RigCalibration::CalculateJointsWorldTransformForExpression(expressionId,
                                                                                                        phase,
                                                                                                        transformedDnaCalibRig,
                                                                                                        rigGeometryTransformed);

                // replace world transforms for fixed joints (can be replaced directly with bind pose from rig geometry as the joints are fixed)
                for (int jointIdx = 0; jointIdx < numJoints; ++jointIdx)
                {
                    const auto &jointName = rigGeometryTransformed->GetJointRig().GetJointNames()[jointIdx];
                    auto jointIt = std::find(fixedJointNames.begin(), fixedJointNames.end(), jointName);

                    if (jointIt != fixedJointNames.end())
                    {
                        jointsWorldTransforms[jointIdx] = Affine<float, 3, 3>(rigGeometryTransformedWithChangedBindPose->GetBindMatrix(jointIdx));
                    }
                }

                // recalculate the local transforms after setting the world transforms for fixed joints
                auto jointsLocalTransforms = RigCalibration::CalculateJointsLocalTransformFromWorld(jointsWorldTransforms, rigGeometryTransformed);

                // repack joints back to a vector
                Eigen::VectorXf modifiedJointDeltas = RigCalibration::RepackJointsLocalTransformToDnaCalibVector(
                    jointsLocalTransforms,
                    rigGeometryTransformedWithChangedBindPose);


                transformedWithChangedBindPoseDnaCalibRig->setJointsDelta((uint16_t)expressionId,
                                                                          (uint16_t)phase,
                                                                          dnac2::ConstArrayView<float>(modifiedJointDeltas));
            }
        }
    };

    TaskThreadPoolUtils::RunTaskRangeAndWait((int)expressionNames.size(), updateJointDeltasForExpression);
    

    dnac2::ExpressionCalculationFilter filter;
    filter.setExpressionCalculationType(dnac2::ExpressionCalculationType::Sculpt);
    transformedWithChangedBindPoseDnaCalibRig->calculateExpressions(filter);

    filter.setExpressionCalculationType(dnac2::ExpressionCalculationType::JointAndCBS);
    transformedWithChangedBindPoseDnaCalibRig->calculateExpressions(filter);

    // write to output
    auto output = dnac2::makeScoped<dnac2::DNACalibDNAReader>();
    transformedWithChangedBindPoseDnaCalibRig->exportDNA(output.get());

    writer->setFrom(output.get());
    rigutils::SetLatestFileFormatVersion(writer);
}

void PruneAndNormalizeSkinningWeights(std::vector<float>& values, std::vector<uint16_t>& indices, size_t maxSize, float minWeightThreshold) {
    size_t size = values.size();
    if (size != indices.size()) {
        CARBON_CRITICAL("values and indices vectors must be the same size.");
    }

    if (size <= maxSize) {
        std::vector<std::pair<float, uint16_t>> paired;
        for (size_t i = 0; i < size; ++i) {
            if (values[i] >= minWeightThreshold) {
                paired.emplace_back(values[i], indices[i]);
            }
        }

        values.clear();
        indices.clear();
        for (const auto& [v, idx] : paired) {
            values.push_back(v);
            indices.push_back(idx);
        }

        float sum = std::accumulate(values.begin(), values.end(), 0.0f);
        if (sum > 0) {
            for (auto& v : values) {
                v /= sum;
            }
        }
        return;
    }

    std::vector<std::pair<float, uint16_t>> paired;
    paired.reserve(size);
    for (size_t i = 0; i < size; ++i) {
        paired.emplace_back(values[i], indices[i]);
    }

    std::sort(paired.begin(), paired.end(),
        [](const auto& a, const auto& b) {
            return a.first > b.first;
        }
    );

    paired.resize(maxSize);

    std::vector<std::pair<float, uint16_t>> filtered;
    for (const auto& [val, idx] : paired) {
        if (val >= minWeightThreshold) {
            filtered.emplace_back(val, idx);
        }
    }

    values.clear();
    indices.clear();
    for (const auto& [val, idx] : filtered) {
        values.push_back(val);
        indices.push_back(idx);
    }

    float sum = std::accumulate(values.begin(), values.end(), 0.0f);
    if (sum > 0) {
        for (auto& v : values) {
            v /= sum;
        }
    }

    return;
}

void RigCalibrationDnaInterfaceTools::UpdateSkinning(dna::Reader* dnaReader,
                                                     const std::map<std::string, Eigen::MatrixXf>& skinningPerMeshName,
                                                     dna::Writer* writer,
                                                     int maxInfluences)
{
    auto rigGeometry = std::make_shared<RigGeometry<float>>();
    rigGeometry->Init(dnaReader);

    for (const auto& [meshName, denseSkinning] : skinningPerMeshName)
    {
        for (int i = 0; i < (int)denseSkinning.rows(); ++i)
        {
            Eigen::VectorXf jointInfluencesForVertex = denseSkinning.row(i);
            std::vector<uint16_t> jointIndices;
            std::vector<float> jointValues;

            for (int j = 0; j < (int)jointInfluencesForVertex.size(); ++j)
            {
                if (abs(jointInfluencesForVertex[j]) > 0.0f)
                {
                    jointValues.push_back(jointInfluencesForVertex[j]);
                    jointIndices.push_back(uint16_t(j));
                }
            }
            const uint16_t meshIndex = (uint16_t)rigGeometry->GetMeshIndex(meshName);

            PruneAndNormalizeSkinningWeights(jointValues, jointIndices, maxInfluences, 1e-4f);

            writer->setSkinWeightsJointIndices(meshIndex, (uint16_t)i, jointIndices.data(), (uint16_t)jointIndices.size());
            writer->setSkinWeightsValues(meshIndex, (uint16_t)i, jointValues.data(), (uint16_t)jointValues.size());
        }
    }
}

void RigCalibrationDnaInterfaceTools::UpdateBindPose(dna::Reader* dnaReader,
                                                     const std::map<std::string, Eigen::Matrix3Xf>& verticesPerMeshName,
                                                     const Eigen::Matrix3Xf bindPoseJointPositions,
                                                     const std::vector<std::string>& inactiveJoints,
                                                     dna::Writer* writer)
{
    auto rigGeometry = std::make_shared<RigGeometry<float>>();
    rigGeometry->Init(dnaReader);

    for (auto [meshName, vertices] : verticesPerMeshName)
    {
        auto meshId = rigGeometry->GetMeshIndex(meshName);
        writer->setVertexPositions((uint16_t)meshId, (dna::Position*)vertices.data(), (int)dnaReader->getVertexPositionCount((uint16_t)meshId));
    }

    std::vector<Affine<float, 3, 3>> jointWorldTransforms;
    for (int i = 0; i < bindPoseJointPositions.cols(); ++i)
    {
        Affine<float, 3, 3> jointWorldTransform(rigGeometry->GetBindMatrix(i));
        const auto& jointName = rigGeometry->GetJointRig().GetJointNames()[i];
        auto jointIt = std::find(inactiveJoints.begin(), inactiveJoints.end(), jointName);
        if (jointIt == inactiveJoints.end())
        {
            jointWorldTransform.SetTranslation(bindPoseJointPositions.col(i));
        }
        jointWorldTransforms.push_back(jointWorldTransform);
    }
    auto [localRotations, localTranslations] = rigutils::CalculateLocalJointRotationAndTranslation(*rigGeometry,
                                                                                                   jointWorldTransforms);
    writer->setNeutralJointTranslations((dna::Vector3*)localTranslations.data(),
                                        dnaReader->getJointCount());
}

bool RigCalibrationDnaInterface::WriteToDna(dna::Writer* writer)
{
    if (m->dnaCalibRig)
    {
        auto output = dnac2::makeScoped<dnac2::DNACalibDNAReader>();

        m->dnaCalibRig->setCorrectiveBlendShapePruningThreshold(m->prunningThreshold);
        m->dnaCalibRig->exportDNA(output.get());

        writer->setFrom(output.get());
        rigutils::SetLatestFileFormatVersion(writer);

        return true;
    }
    else
    {
        return false;
    }
}

bool RigCalibrationDnaInterface::WriteToDna(dna::Writer* writer, float scale, const Affine<float, 3, 3>& transform)
{
    if (m->dnaCalibRig)
    {
        auto output = dnac2::makeScoped<dnac2::DNACalibDNAReader>();

        m->dnaCalibRig->setCorrectiveBlendShapePruningThreshold(m->prunningThreshold);
        m->dnaCalibRig->exportDNA(output.get());

        if (scale != 1.0f)
        {
            dnac2::ScaleCommand scaleCommand;
            scaleCommand.setScale(scale);
            scaleCommand.run(output.get());
        }

        Affine<float, 3, 3> identity;
        if (transform.Matrix() != identity.Matrix())
        {
            Eigen::Vector3f rot = RotationMatrixToEulerXYZ(transform.Linear());
            dnac2::Vector3 degrees;
            degrees.x = rad2degree(rot[0]);
            degrees.y = rad2degree(rot[1]);
            degrees.z = rad2degree(rot[2]);

            dnac2::Vector3 translation;
            translation.x = scale * transform.Translation()[0];
            translation.y = scale * transform.Translation()[1];
            translation.z = scale * transform.Translation()[2];

            dnac2::RotateCommand rotateCommand;
            rotateCommand.setRotation(degrees);
            rotateCommand.run(output.get());

            dnac2::TranslateCommand translateCommand;
            translateCommand.setTranslation(translation);
            translateCommand.run(output.get());
        }

        writer->setFrom(output.get());
        rigutils::SetLatestFileFormatVersion(writer);

        return true;
    }
    else
    {
        return false;
    }
}

void RigCalibrationDnaInterface::SetPredefinedInfluencedExpressions(std::map<std::string, std::vector<std::string>>* upstream,
                                                                    std::map<std::string,
                                                                             std::vector<std::string>>* downstream)
{
    m->predefinedInfluencedExpressionsUpstream = upstream;
    m->predefinedInfluencedExpressionsDownstream = downstream;
}

std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> RigCalibrationDnaInterface::UpdateExpressions(
    const std::shared_ptr<ModelData> &rigCalibData,
    const std::map<std::string, Eigen::VectorXf> &currentParams,
    const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> &refinementSettings,
    const std::shared_ptr<ExpressionRefinementTemplate> &refinementTemplate,
    bool forceUpdate,
    std::shared_ptr<std::vector<std::string>> fittedExpressions,
    const RigCalibration::RigCalibrationMode rigCalibMode,
    std::map<std::string, bool> *refineFittedExpressions,
    std::map<std::string, Eigen::VectorXf> *allTargetFittingMasks)
{
    int numInputs = (int)currentParams.size();
    int numModels = rigCalibData->NumModels();

    bool hasSkinningModel = !rigCalibData->GetSkinningModel().empty();

    if (numInputs != (hasSkinningModel ? numModels + 1 : numModels))
    {
        CARBON_CRITICAL("Input parameters must be the same as number of models.");
    }

    // Evaluate pca models with current parameters to get joint and BS deltas
    RigCalibration::EvaluateModels(rigCalibData,
                                   currentParams,
                                   m->dnaResource,
                                   m->jointDeltas,
                                   m->blendshapeDeltas,
                                   forceUpdate,
                                   /*useExternThreadPool = */ true,
                                   m->threadPool,
                                   rigCalibData->IsCorrectiveDatabase(),
                                   rigCalibData->IsCorrectiveDatabase() ? m->rdfReader : nullptr);

    return UpdateExpressions(rigCalibData,
                             m->jointDeltas,
                             m->blendshapeDeltas,
                             m->sculptDeltas,
                             refinementSettings,
                             refinementTemplate,
                             *fittedExpressions,
                             rigCalibMode,
                             refineFittedExpressions,
                             allTargetFittingMasks);
}

void RigCalibrationDnaInterface::UpdateExpressions(const std::shared_ptr<ModelData>& rigCalibData,
                                                   const std::map<std::string, Eigen::VectorXf>& currentParams,
                                                   const SparseMatrix<float>& currJointMatrix,
                                                   const std::map<std::string, std::map<std::string, float>>& expressionToControlsMap,
                                                   const std::shared_ptr<RigLogic<float>> rigLogic,
                                                   const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>& refinementSettings,
                                                   const std::shared_ptr<ExpressionRefinementTemplate>& refinementTemplate)
{
    std::map<std::string, Eigen::VectorXf> jointDeltas;
    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> blendshapeDeltas;

    std::vector<std::string> expressionNames;
    for (const auto& mapPair : expressionToControlsMap)
    {
        if (currentParams.find(mapPair.first) != currentParams.end())
        {
            expressionNames.push_back(mapPair.first);
        }
        else
        {
            LOG_INFO("Skipping {} due to no model", mapPair.first);
        }
    }

    for (const auto& exprName : expressionNames)
    {
        auto currentModel = rigCalibData->GetModel(exprName);
        auto expressionDataFromPca = RigCalibrationTools::DecodeExpressionData(currentModel,
                                                                               currentParams.at(exprName),
                                                                               m->dnaResource);

        auto controls = expressionToControlsMap.at(exprName);
        auto expressionData = RigCalibrationTools::DecodeExpressionData(rigLogic,
                                                                        currJointMatrix,
                                                                        controls);

        jointDeltas[exprName] = expressionData.jointDeltas;
        blendshapeDeltas[exprName] = expressionDataFromPca.blendshapeDeltas;
    }

    UpdateExpressions(rigCalibData,
                      jointDeltas,
                      blendshapeDeltas,
                      m->sculptDeltas,
                      refinementSettings,
                      refinementTemplate,
                      {});
}

std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> RigCalibrationDnaInterface::UpdateExpressions(
    const std::shared_ptr<ModelData> &rigCalibData,
    const std::map<std::string, Eigen::VectorXf> &jointDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &blendshapeDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &sculptDeltas,
    const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> &refinementSettings,
    const std::shared_ptr<ExpressionRefinementTemplate> &refinementTemplate,
    const std::vector<std::string> &fittedExpressions,
    RigCalibration::RigCalibrationMode calibrationMode,
    std::map<std::string, bool> *refineFittedExpressions,
    std::map<std::string, Eigen::VectorXf> *allTargetFittingMasks)
{
    if (fittedExpressions.empty())
    {
        // this is the old way of calling the function, this means "calibrate all expressions"
        calibrationMode = RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS;
    }

    // m->dnaCalibRig = pma::makeScoped<dnac2::Rig>(m->rdfReader, m->dnaResource);

    std::map<std::string, Eigen::VectorXf> dummy_jointDeltasForDnaCalib;
    std::map<std::string, std::vector<RigCalibration::CBSTuple>> dummy_CBSForDnaCalib;

    return RigCalibration::CalculateExpressionsAddSculptDeltasAndRefine(jointDeltas,
                                                                        blendshapeDeltas,
                                                                        sculptDeltas,
                                                                        fittedExpressions,
                                                                        rigCalibData,
                                                                        m->dnaCalibRig,
                                                                        m->rdfReader,
                                                                        m->predefinedInfluencedExpressionsUpstream,
                                                                        m->predefinedInfluencedExpressionsDownstream,
                                                                        calibrationMode,
                                                                        refinementSettings,
                                                                        /*lipsCloserLowerMovementPercentage = */ 0.5,
                                                                        /*eyesCloserLowerMovementPercentage = */ 0.5,
                                                                        /*lipsCloserJointsFittingIterations = */ 0,
                                                                        allTargetFittingMasks,
                                                                        refineFittedExpressions,
                                                                        refinementTemplate,
                                                                        m->rigGeometry,
                                                                        m->jointScaleMultipler,
                                                                        m->blendshapeScaleMultiplier,
                                                                        dummy_jointDeltasForDnaCalib,
                                                                        dummy_CBSForDnaCalib,
                                                                        /*useExternalThreadPool = */ true,
                                                                        m->threadPool,
                                                                        m->outputMeshNames.empty() ? nullptr : &m->outputMeshNames);
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
