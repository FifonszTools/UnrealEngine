// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <autoriggingpipeline/AutoriggingPipeline.h>

#include <geo/Mesh.h>
#include <geo/Math.h>
#include <nls/geometry/LodGeneration.h>
#include <nrr/AssetGeneration.h>
#include <nrr/VertexWeights.h>
#include <nrr/serialization/VertexRegionsSerialization.h>
#include <nrr/TemplateDescription.h>
#include <rigcalibration/HighFrequencyDatabaseHandler.h>
#include <rigcalibration/RigCalibrationDatabaseDescription.h>
#include <rigcalibration/RigCalibrationDnaInterface.h>
#include <rigcalibration/RigCalibrationTools.h>
#include <rigcalibration/RigCalibration.h>
#include <rigcalibration/NeutralFittingConfigurationData.h>
#include <rigcalibration/RigCalibrationConfigurationData.h>
#include <rigcalibration_utils/RigCalibrationSettings.h>
#include <rigcalibration_utils/RigCalibrationUtils.h>

#include <rigmorpher/RigMorphModule.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>
#include <rig/BindPoseJointsCalculation.h>
#include <rig/Rig.h>
#include <rig/RigUtils.h>

#include <carbon/common/FiniteChecks.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPool.h>
#include <carbon/utils/Timer.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <tuple>
#include <utility>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

Eigen::Matrix3Xf ConcatenateBindPose(const std::map<std::string, Eigen::Matrix3Xf>& vertices, const Eigen::Matrix3Xf& jointsBindPose, dna::Reader* reader)
{
    std::vector<Eigen::Matrix3Xf> bindPoseVector;
    bindPoseVector.push_back(jointsBindPose);

    for (int i = 0; i < (int)reader->getMeshCount(); ++i)
    {
        const std::string& meshName = (std::string)reader->getMeshName((uint16_t)i);
        auto it = vertices.find(meshName);
        if (it == vertices.end())
        {
            CARBON_CRITICAL("Failed to find {} in vertices. In order to concatenate bind pose, all dna mesh vertices must be in the map.", meshName);
        }

        bindPoseVector.push_back(it->second);
    }

    return geoutils::CombinePoints(bindPoseVector);
}

bool UpdateTargets(const std::map<std::string, Eigen::Matrix<float, 3, -1>>& modelMeshes,
                   std::map<std::string, Eigen::Matrix<float, 3, -1>>& targetMeshes,
                   const std::vector<int>& meshIds,
                   const dna::Reader* reader)
{
    // firstly check model meshes
    for (const auto& meshId : meshIds)
    {
        const std::string& meshName = (std::string)reader->getMeshName((uint16_t)meshId);
        auto it = modelMeshes.find(meshName);
        if (it == modelMeshes.end())
        {
            return false;
        }
    }

    for (const auto& [meshName, modelVertices] : modelMeshes)
    {
        auto it = targetMeshes.find(meshName);
        if (it == targetMeshes.end())
        {
            targetMeshes[meshName] = modelVertices;
        }
    }

    return true;
}

bool ApplyAssetGeneration(const std::map<std::string, Eigen::Matrix<float, 3, -1>>& targetMeshes, dna::Reader* reader, const std::vector<int>& meshIds)
{
    const auto lod0Meshes = reader->getMeshIndicesForLOD(0);
    const auto targetsCount = (int)targetMeshes.size();
    const auto lod0MeshesCount = (int)lod0Meshes.size();

    if (targetsCount >= lod0MeshesCount)
    {
        return false;
    }

    for (auto meshId : meshIds)
    {
        const std::string meshName = (std::string)reader->getMeshName((uint16_t)meshId);
        auto it = targetMeshes.find(meshName);
        if (it == targetMeshes.end())
        {
            return false;
        }
    }

    return true;
}

bool ApplyLodGeneration(const std::map<std::string, Eigen::Matrix<float, 3, -1>>& targetMeshes, dna::Reader* reader)
{
    const auto dnaMeshCount = (int)reader->getMeshCount();
    const auto targetsCount = (int)targetMeshes.size();
    if (dnaMeshCount == targetsCount)
    {
        return false;
    }

    const auto lod0Meshes = reader->getMeshIndicesForLOD(0);

    for (auto meshId : lod0Meshes)
    {
        const std::string meshName = (std::string)reader->getMeshName(meshId);
        auto it = targetMeshes.find(meshName);
        if (it == targetMeshes.end())
        {
            return false;
        }
    }

    return true;
}

bool AutoriggingInputHandler::CheckForDegenerateTriangles(const Mesh<float>& targetMesh)
{
    Mesh<float> mesh = targetMesh;
    if (targetMesh.NumTriangles() == 0)
    {
        mesh.Triangulate();
    }

    const Eigen::Matrix3Xi triangles = mesh.Triangles();
    const Eigen::Matrix3Xf vertices = mesh.Vertices();
    int numVertices = mesh.NumVertices();

    for (int i = 0; i < (int)(mesh.Triangles().cols()); i++)
    {
        const int vID0 = triangles(0, i);
        const int vID1 = triangles(1, i);
        const int vID2 = triangles(2, i);

        if ((vID0 < 0) || (vID0 >= numVertices) || (vID1 < 0) || (vID1 >= numVertices) || (vID2 < 0) || (vID2 >= numVertices))
        {
            // Vertex index out of bounds: triangle invalid
            return true;
        }

        Eigen::Vector3<float> v0 = vertices.col(vID0).cast<float>();
        Eigen::Vector3<float> v1 = vertices.col(vID1).cast<float>();
        Eigen::Vector3<float> v2 = vertices.col(vID2).cast<float>();

        float area = (v1 - v0).cross(v2 - v0).norm();
        if (area <= float(1e-10))
        {
            // Area too small: triangle degenerate
            return true;
        }
    }

    return false;
}

struct AutoriggingPipeline::Private
{
    std::shared_ptr<ExpressionRefinementTemplate> refinementTemplate;
    std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> refinementSettings;
    std::shared_ptr<RigCalibrationParams> rigCalibrationParams;
    std::shared_ptr<HighFrequencyDatabaseHandler> hfDataHandler;
    std::shared_ptr<NeutralPoseFittingParams<float>> neutralFittingParams;
    std::shared_ptr<ModelData> modelData;
    std::array<pma::ScopedPtr<dna::BinaryStreamReader>, 2> dnaReader;
    std::array<pma::ScopedPtr<dnac2::RigDefinitionBinaryStreamReader>, 2> rdfReader;
    VertexWeights<float> neckExclusionMask;
    bool withBlendshapes;
    std::vector<int> modelIds;
    std::vector<int> skinningIds;
    std::shared_ptr<AutoriggingSettings> settings;

    //! The parameter map the most recent Solve() generated the DNA from. Mutable because
    //! Solve() is const and this is a record of what it did rather than part of the
    //! pipeline's configuration. See AutoriggingPipeline::GetLastExpressionParameters.
    mutable std::map<std::string, Eigen::VectorXf> lastExpressionParameters;

    //! The identity the most recent Solve() solved for and the regularization it used, recorded for
    //! the same reason and with the same mutability as lastExpressionParameters.
    //! See AutoriggingPipeline::GetLastNeutralGeneCode and GetLastIdentityRegularization.
    mutable Eigen::VectorXf lastNeutralGeneCode;
    mutable float lastIdentityRegularization{ 0.0f };

    std::shared_ptr<TaskThreadPool> taskThreadPool;

    void Load(const RigCalibrationDatabaseDescription& databaseDescription,
              const AutoriggingSettings& autoriggingSettings,
              const ExpressionRefinementDataDescription& refinementConfigFile,
              const HighFrequencyDatabaseDescription& highFrequencyDescription,
              bool withBlendshapes,
              int numThreads,
              bool buildSparseModelMatrix);
};

void AutoriggingPipeline::Private::Load(const RigCalibrationDatabaseDescription& databaseDescription,
                                        const AutoriggingSettings& autoriggingSettings,
                                        const ExpressionRefinementDataDescription& refinementConfigFile,
                                        const HighFrequencyDatabaseDescription& highFrequencyDescription,
                                        bool blendshapes,
                                        int numThreads,
                                        bool buildSparseModelMatrix)
{
    withBlendshapes = blendshapes;
    taskThreadPool = TaskThreadPool::GlobalInstance(true, numThreads);
    // nothing of a previous Init stays when the new database has no high frequency set or neck exclusion mask
    hfDataHandler.reset();
    neckExclusionMask = VertexWeights<float>();
    if (!highFrequencyDescription.GetOrderedHighFrequencyDnaPaths().empty())
    {
        hfDataHandler = std::make_shared<HighFrequencyDatabaseHandler>();
        hfDataHandler->Init(highFrequencyDescription, withBlendshapes, /*preload=*/false, taskThreadPool);
    }

    settings = std::make_shared<AutoriggingSettings>(autoriggingSettings);
    modelIds = databaseDescription.GetModelMeshIds();
    skinningIds = databaseDescription.GetSkinningMeshIds();

    const auto refinementData = ExpressionRefinementData::Load(refinementConfigFile);
    neutralFittingParams = NeutralFittingConfigurationData::Load(databaseDescription);
    rigCalibrationParams = RigCalibrationConfigurationData::Load(databaseDescription);

    refinementTemplate = refinementData.first;
    refinementSettings = refinementData.second;

    // the files are read through the resource loader, so they may also be resources of a host (e.g. in a UE pak)
    auto openStream = [](const std::string& filename) {
        auto stream = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(filename);
        if (!stream)
        {
            CARBON_CRITICAL("failed to open {}", filename);
        }
        return stream;
    };

    // prepare dna stream from file
    for (int i = 0; i < (int)dnaReader.size(); ++i)
    {
        auto inputDnaStream = openStream(databaseDescription.GetArchetypeDnaFilePath(static_cast<bool>(i)));

        // read dna
        dnaReader[i] = pma::makeScoped<dnac2::BinaryStreamReader>(inputDnaStream.get(), (dna::DataLayer::All));
        dnaReader[i]->read();
        // a truncated resource or an LFS pointer opens fine and reads as nothing
        if (!dna::Status::isOk())
        {
            CARBON_CRITICAL("failed to read the archetype DNA {}: {}", databaseDescription.GetArchetypeDnaFilePath(static_cast<bool>(i)),
                            dna::Status::get().message);
        }
    }

    for (int i = 0; i < (int)rdfReader.size(); ++i)
    {
        // rig definition binary file stream
        auto inputRdfStream = openStream(databaseDescription.GetRigDefinitionFilePath(static_cast<bool>(i)));

        // read rig definition file
        rdfReader[i] = pma::makeScoped<dnac2::RigDefinitionBinaryStreamReader>(inputRdfStream.get());
        rdfReader[i]->read();
        if (!rdf::Status::isOk())
        {
            CARBON_CRITICAL("failed to read the rig definition {}: {}", databaseDescription.GetRigDefinitionFilePath(static_cast<bool>(i)),
                            rdf::Status::get().message);
        }
        WarmRdfReaderCaches(rdfReader[i].get());
    }

    // load rig calibration database
    modelData = std::make_shared<ModelData>();
    // The autorigging pipeline itself only calls Evaluate(Vector), which doesn't need
    // the sparse model matrix — skipping it saves ~60% of per-model memory. Refinement
    // creates temporary copies that build their own sparse matrices as needed.
    // FFA's RigState opts in to the sparse matrix via RigState::Setup, because the
    // geometric ingestion fit runs on the DiffData path, which needs it.
    modelData->Load(databaseDescription, withBlendshapes, buildSparseModelMatrix);

    const auto neckExclusionMaskPath = autoriggingSettings.NeckExclusionMaskPath();
    if (!neckExclusionMaskPath.empty())
    {
        if (std::filesystem::path(neckExclusionMaskPath).extension() == ".json")
        {
            neckExclusionMask = VertexWeights<float>(ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(neckExclusionMaskPath)), "dna_estimator", dnaReader[0]->getVertexPositionCount(0));
        }
        else if (std::filesystem::path(neckExclusionMaskPath).extension() == ".csv")
        {
            if (std::filesystem::path(neckExclusionMaskPath).stem().string() != "dna_estimator")
            {
                LOG_WARNING("attempting to load a csv mask using a different mask: weight name {} but file is called {}", "dna_estimator",
                            std::filesystem::path(neckExclusionMaskPath).stem().string());
            }
            neckExclusionMask.LoadCSV(FMetaHumanFileResourceLoader::ReadTextFile(neckExclusionMaskPath), dnaReader[0]->getVertexPositionCount(0));
        }
        else
        {
            neckExclusionMask.Load(neckExclusionMaskPath, "dna_estimator", dnaReader[0]->getVertexPositionCount(0));
        }
    }
}

AutoriggingPipeline::AutoriggingPipeline()
    : m(new Private)
{}

AutoriggingPipeline::~AutoriggingPipeline()
{}

bool AutoriggingPipeline::Init(const RigCalibrationDatabaseDescription& databaseDescription,
                               const AutoriggingSettings& autoriggingSettings,
                               const ExpressionRefinementDataDescription& refinementConfigFile,
                               const HighFrequencyDatabaseDescription& highFrequencyDescription,
                               bool blendshapes,
                               int numThreads,
                               bool buildSparseModelMatrix)
{
    m->Load(databaseDescription, autoriggingSettings, refinementConfigFile, highFrequencyDescription,
            blendshapes, numThreads, buildSparseModelMatrix);

    return true;
}

bool AutoriggingPipeline::Init(const std::string& databaseDescriptionFile,
                               const std::string& settingsFile,
                               const std::string& refinementConfigFile,
                               const std::string& highFrequencyDescFile,
                               bool blendshapes,
                               int numThreads,
                               bool buildSparseModelMatrix)
{
    RigCalibrationDatabaseDescription databaseDescription;
    AutoriggingSettings autoriggingSettings;
    ExpressionRefinementDataDescription refinementConfig;
    HighFrequencyDatabaseDescription highFrequencyDescription;

    // load settings
    if (!autoriggingSettings.Load(settingsFile))
    {
        LOG_ERROR("failed to load settings.");
        return false;
    }

    // create model handler instance for pca database manipulation
    if (!databaseDescription.Load(databaseDescriptionFile, blendshapes))
    {
        LOG_INFO("Failed to load autorigging version 2 database description.");
        return false;
    }

    if (!refinementConfig.Load(refinementConfigFile))
    {
        LOG_INFO("Failed to load ExpressionRefinementDataDescription.");
        return false;
    }

    if (!highFrequencyDescFile.empty())
    {
        highFrequencyDescription.Load(highFrequencyDescFile);
    }

    m->Load(databaseDescription, autoriggingSettings, refinementConfig, highFrequencyDescription,
            blendshapes, numThreads, buildSparseModelMatrix);

    return true;
}

void AutoriggingPipeline::SetNeckExclusionMask(const Eigen::VectorXf& weights) { m->neckExclusionMask = VertexWeights<float>(weights); }

const std::shared_ptr<ModelData>& AutoriggingPipeline::GetModelData() const
{
    return m->modelData;
}

int AutoriggingPipeline::NumHighFrequencyDnas() const
{
    return m->hfDataHandler ? m->hfDataHandler->NumDnas() : 0;
}

const std::map<std::string, Eigen::VectorXf>& AutoriggingPipeline::GetLastExpressionParameters() const
{
    return m->lastExpressionParameters;
}

const Eigen::VectorXf& AutoriggingPipeline::GetLastNeutralGeneCode() const
{
    return m->lastNeutralGeneCode;
}

float AutoriggingPipeline::GetLastIdentityRegularization() const
{
    return m->lastIdentityRegularization;
}

PcaParameterBlock AutoriggingPipeline::GetLastAutorigPcaBlock() const
{
    PcaParameterBlock block;
    block.source = PcaParameterSource::AutorigNeutral;
    block.geneCode = m->lastNeutralGeneCode;
    block.identityLambda = m->lastIdentityRegularization;
    if (m->modelData)
    {
        block.versionIdentifier = m->modelData->GetModelVersionIdentifier();
    }
    return block;
}

const std::map<std::string, Eigen::VectorXf> ExtractSkinningParameters(const std::map<std::string, SkinningRegionData>& skinningModel,
                                                                       const std::map<std::string, Eigen::VectorXf>& expressionAndSkinningModeParameters,
                                                                       const std::string& skinningName)
{
    std::map<std::string, Eigen::VectorXf> regionParams;

    std::map<std::string, std::pair<int, int>> skinningParamsRange;
    std::vector<std::string> regionNames;
    int currentStart = 0;
    for (const auto& [regionName, model] : skinningModel)
    {
        int currentEnd = currentStart + (int)model.modes.cols();
        skinningParamsRange[regionName] = std::make_pair(currentStart, currentEnd);
        currentStart = currentEnd;
        regionNames.push_back(regionName);
    }

    const auto& skinningParamsIt = expressionAndSkinningModeParameters.find(skinningName);
    if (skinningParamsIt != expressionAndSkinningModeParameters.end())
    {
        const auto& skinningParams = skinningParamsIt->second;

        for (const auto& regName : regionNames)
        {
            const auto& regionRangeIt = skinningParamsRange.find(regName);
            if (regionRangeIt != skinningParamsRange.end())
            {
                const auto& [start, end] = regionRangeIt->second;
                regionParams[regName] = skinningParams.segment(start, end - start);
            }
            else
            {
                CARBON_CRITICAL("No range for region {}", regName);
            }
        }
    }

    return regionParams;
}

//! @returns the up axis declared in the DNA descriptor, or nullopt if no axis is declared up or down
static std::optional<Eigen::Vector3f> DescriptorUpAxis(const dna::Reader* reader)
{
    const dna::CoordinateSystem coordinateSystem = reader->getCoordinateSystem();
    const dna::Direction directions[3] = { coordinateSystem.x, coordinateSystem.y, coordinateSystem.z };
    for (int i = 0; i < 3; ++i)
    {
        if (directions[i] == dna::Direction::up)
        {
            return Eigen::Vector3f::Unit(i);
        }
        if (directions[i] == dna::Direction::down)
        {
            return -Eigen::Vector3f::Unit(i);
        }
    }
    return std::nullopt;
}

//! The rotation taking coordinate axis @p from to coordinate axis @p to (both signed unit axes), built exactly: a signed
//! permutation matrix. For opposite axes it is the 180 degree rotation about the next coordinate axis.
static Eigen::Matrix3f AxisToAxisRotation(const Eigen::Vector3f& from, const Eigen::Vector3f& to)
{
    const float cosine = from.dot(to);
    if (cosine > 0.5f)
    {
        return Eigen::Matrix3f::Identity();
    }
    if (cosine < -0.5f)
    {
        int axis = 0;
        from.cwiseAbs().maxCoeff(&axis);
        const Eigen::Vector3f k = Eigen::Vector3f::Unit((axis + 1) % 3);
        return 2.0f * k * k.transpose() - Eigen::Matrix3f::Identity();
    }
    // 90 degrees about k = from x to (Rodrigues with sin = 1, cos = 0): I + K + K^2
    const Eigen::Vector3f k = from.cross(to);
    Eigen::Matrix3f K;
    K << 0.0f, -k.z(), k.y(),
         k.z(), 0.0f, -k.x(),
        -k.y(), k.x(), 0.0f;
    return Eigen::Matrix3f::Identity() + K + K * K;
}

/**
 * Changes the model-to-target transform so that it keeps the model's up axis. The target up axis is the coordinate axis
 * closest to where the transform maps the model up axis; the result is the transform followed by the axis rotation taking
 * the target up axis back to the model up axis (AxisToAxisRotation). The result's tilt and heading relative to the targets
 * are those of the fit, but it lies in the targets' frame turned by that axis rotation, so unlike "data" it does not
 * overlay the targets. For targets upside down relative to the model the turn is 180 degrees about a fixed axis.
 * Uses the same convention as the rest of the pipeline: target = scale * (transform * model).
 */
static Affine<float, 3, 3> KeepUpAxis(const Affine<float, 3, 3>& modelToTarget, const Eigen::Vector3f& up)
{
    const Eigen::Vector3f targetUp = modelToTarget.Linear() * up;
    int axis = 0;
    targetUp.cwiseAbs().maxCoeff(&axis);
    const Eigen::Vector3f targetUpAxis = (targetUp[axis] > 0 ? 1.0f : -1.0f) * Eigen::Vector3f::Unit(axis);

    const float tilt = rad2degree(std::acos(std::clamp(targetUp.dot(targetUpAxis), -1.0f, 1.0f)));
    if (tilt > 30.0f)
    {
        LOG_WARNING("targets are tilted {} degrees from their closest axis, the target up axis may be misidentified", tilt);
    }
    if (targetUpAxis.dot(up) < 0)
    {
        LOG_WARNING("targets are upside down relative to the archetype, the result is turned 180 degrees to keep the archetype up axis");
    }

    const Eigen::Matrix3f toModelUp = AxisToAxisRotation(targetUpAxis, up);

    Affine<float, 3, 3> result;
    result.SetLinear(toModelUp * modelToTarget.Linear());
    result.SetTranslation(toModelUp * modelToTarget.Translation());
    return result;
}

//! The largest turn (in degrees) of the result from the archetype that "data_archetype_up" accepts. Keeping the archetype's
//! joint orients changes partial weights and combinations of expressions more the larger the turn; on the autorigging test
//! rig, random combinations of all expressions move up to about 1 mm at 5 degrees, and about 7 mm at 90 degrees.
constexpr float maxDataArchetypeUpTurn = 5.0f;

/**
 * Errors if @p transform, which places joints of a "data_archetype_up" result (@p what), turns more than maxDataArchetypeUpTurn
 * (@p remedy says what to change):
 * the result keeps the archetype's joint orients (KeepArchetypeJointOrients), which keeps the neutral and every expression at
 * full weight exactly, but partial weights and combinations only approximately, worse the more the joints are turned, so fail
 * early rather than give a rig whose combinations are millimetres off.
 */
static void CheckDataArchetypeUpTurn(const Affine<float, 3, 3>& transform, const char* what, const char* remedy)
{
    const float turn = rad2degree(Eigen::AngleAxisf(transform.Linear()).angle());
    if (turn > maxDataArchetypeUpTurn)
    {
        CARBON_CRITICAL("\"data_archetype_up\": {} turned {} degrees from the archetype (more than {}), so the rig with the "
                        "archetype's joint orients would not keep combinations of expressions; {}, or use \"data\"",
                        what, turn, maxDataArchetypeUpTurn, remedy);
    }
}

/**
 * The scale and transform the result gets for the result coordinates @p coordinates, given the model-to-target
 * @p modelToTargetScale and @p modelToTarget of the neutral fit: unchanged for "data", the archetype up axis kept for
 * "data_archetype_up" (KeepUpAxis; turned at most maxDataArchetypeUpTurn), none for the other coordinates.
 */
static std::pair<float, Affine<float, 3, 3>> ResultTransform(AutoriggingResultCoordinates coordinates,
                                                      float modelToTargetScale,
                                                      const Affine<float, 3, 3>& modelToTarget,
                                                      const dna::Reader* archetypeReader)
{
    if ((coordinates == AutoriggingResultCoordinates::DATA) || (coordinates == AutoriggingResultCoordinates::DATA_WITH_FIXED_BODY_JOINTS))
    {
        return { modelToTargetScale, modelToTarget };
    }
    if (coordinates == AutoriggingResultCoordinates::DATA_ARCHETYPE_UP)
    {
        const auto up = DescriptorUpAxis(archetypeReader);
        if (!up)
        {
            // cannot happen for a valid archetype: DNACalib2 requires a valid coordinate system, which has an up axis
            CARBON_CRITICAL("\"data_archetype_up\" needs an archetype whose descriptor declares an up axis");
        }
        const Affine<float, 3, 3> transform = KeepUpAxis(modelToTarget, *up);
        CheckDataArchetypeUpTurn(transform, "the targets are", "align the targets with the archetype");
        return { modelToTargetScale, transform };
    }
    return { 1.0f, Affine<float, 3, 3>() };
}

//! @returns @p first followed by @p second, for transforms in the convention target = scale * (transform * model)
static std::pair<float, Affine<float, 3, 3>> Compose(const std::pair<float, Affine<float, 3, 3>>& second, const std::pair<float, Affine<float, 3, 3>>& first)
{
    // s2 * (R2 * (s1 * (R1 * x + t1)) + t2) = (s2 * s1) * (R2 * R1 * x + R2 * t1 + t2 / s1)
    Affine<float, 3, 3> transform;
    transform.SetLinear(second.second.Linear() * first.second.Linear());
    transform.SetTranslation(second.second.Linear() * first.second.Translation() + second.second.Translation() / first.first);
    return { second.first * first.first, transform };
}

//! @returns the inverse of @p scaleAndTransform, in the convention target = scale * (transform * model)
static std::pair<float, Affine<float, 3, 3>> Inverse(const std::pair<float, Affine<float, 3, 3>>& scaleAndTransform)
{
    // x = R^T * (y / s - t) = (1 / s) * (R^T * y - s * R^T * t)
    const auto& [scale, transform] = scaleAndTransform;
    Affine<float, 3, 3> inverse;
    inverse.SetLinear(transform.Linear().transpose());
    inverse.SetTranslation(-scale * (transform.Linear().transpose() * transform.Translation()));
    return { 1.0f / scale, inverse };
}

/**
 * Writes @p rigReader to @p writer with the joint orients (bind orientations) of @p archetypeReader, keeping every joint
 * position. The joint deltas of every control (raw controls and correctives) are updated so that each one alone at full weight
 * gives the same joint world transforms as before (Rig::UpdateRestOrientationEuler), so the neutral and every raw control stay
 * as solved. Several controls at once (combinations, or an expression that also fires correctives) are close, not exact.
 * Outputs defined in joint frames (twist/swing, RBF, the neck/head quaternion controls) are not rewritten: they now act in the
 * archetype's joint frames, for which they are authored.
 * Used by "data_archetype_up", whose transform otherwise turns the whole skeleton by the tilt and heading of the fit.
 */
void KeepArchetypeJointOrients(const dna::Reader* archetypeReader, const dna::Reader* rigReader, dna::Writer* writer)
{
    // the archetype orients (in degrees, as RigGeometry keeps them), read directly from the archetype
    const std::uint16_t numJoints = archetypeReader->getJointCount();
    if (rigReader->getJointCount() != numJoints)
    {
        CARBON_CRITICAL("the autorigged rig has {} joints and the archetype {}", rigReader->getJointCount(), numJoints);
    }
    Eigen::Matrix<double, 3, -1> archetypeOrients(3, numJoints);
    for (std::uint16_t jointIndex = 0; jointIndex < numJoints; ++jointIndex)
    {
        const std::string archetypeJointName = archetypeReader->getJointName(jointIndex).c_str();
        const std::string rigJointName = rigReader->getJointName(jointIndex).c_str();
        if (archetypeJointName != rigJointName)
        {
            CARBON_CRITICAL("joint {} is \"{}\" in the autorigged rig and \"{}\" in the archetype", jointIndex, rigJointName, archetypeJointName);
        }
        const dna::Vector3 rotation = archetypeReader->getNeutralJointRotation(jointIndex);
        archetypeOrients.col(jointIndex) = Eigen::Vector3d(rotation.x, rotation.y, rotation.z);
    }

    // RigGeometry and RigLogic read the joint rotations (orients and deltas) as XYZ euler angles in degrees, with positive signs
    const auto xyzDegrees = [](const dna::Reader* reader) {
        const dna::RotationSign sign = reader->getRotationSign();
        return (reader->getRotationUnit() == dna::RotationUnit::degrees) && (reader->getRotationSequence() == dna::RotationSequence::xyz) &&
               (sign.x == dna::RotationDirection::positive) && (sign.y == dna::RotationDirection::positive) &&
               (sign.z == dna::RotationDirection::positive);
    };
    if (!xyzDegrees(archetypeReader) || !xyzDegrees(rigReader))
    {
        CARBON_CRITICAL("\"data_archetype_up\": the joint rotations of the archetype and of the autorigged rig must be XYZ euler angles "
                        "in degrees with positive rotation signs");
    }
    if (rigReader->getLODCount() == 0)
    {
        CARBON_CRITICAL("\"data_archetype_up\": the autorigged rig has no LOD");
    }

    // the joint deltas are saved with each joint in the first joint group that drives it (RigLogic::SaveJointDeltas), so a joint
    // driven by several joint groups could not be saved after the update: reject it here, before the update
    {
        std::vector<int> jointGroupOfJoint(numJoints, -1);
        for (std::uint16_t jointGroupIndex = 0; jointGroupIndex < rigReader->getJointGroupCount(); ++jointGroupIndex)
        {
            for (const std::uint16_t outputIndex : rigReader->getJointGroupOutputIndices(jointGroupIndex))
            {
                const int jointIndex = outputIndex / 9;
                if (jointIndex >= numJoints)
                {
                    CARBON_CRITICAL("\"data_archetype_up\": joint group {} of the autorigged rig drives joint {}, but the rig has {} joints",
                                    jointGroupIndex, jointIndex, numJoints);
                }
                if ((jointGroupOfJoint[jointIndex] >= 0) && (jointGroupOfJoint[jointIndex] != jointGroupIndex))
                {
                    CARBON_CRITICAL("\"data_archetype_up\": joint \"{}\" is driven by joint groups {} and {}; changing the joint orients "
                                    "needs each joint in one joint group",
                                    rigReader->getJointName((std::uint16_t)jointIndex).c_str(), jointGroupOfJoint[jointIndex], jointGroupIndex);
                }
                jointGroupOfJoint[jointIndex] = jointGroupIndex;
            }
        }
    }

    // a rule of the rig (definition layer): joints belonging to an LOD must be a part of LOD0 (joints in no LOD, such as the
    // body joints of a head rig, are fine)
    {
        std::vector<bool> inLod0(numJoints, false);
        for (const std::uint16_t jointIndex : rigReader->getJointIndicesForLOD(0))
        {
            if (jointIndex >= numJoints)
            {
                CARBON_CRITICAL("\"data_archetype_up\": LOD0 of the autorigged rig lists joint {}, but the rig has {} joints", jointIndex, numJoints);
            }
            inLod0[jointIndex] = true;
        }
        for (std::uint16_t lod = 1; lod < rigReader->getLODCount(); ++lod)
        {
            for (const std::uint16_t jointIndex : rigReader->getJointIndicesForLOD(lod))
            {
                if ((jointIndex >= numJoints) || !inLod0[jointIndex])
                {
                    CARBON_CRITICAL("\"data_archetype_up\": joint {} belongs to LOD {} but not to LOD0; joints belonging to an LOD "
                                    "must be a part of LOD0",
                                    (jointIndex < numJoints) ? "\"" + std::string(rigReader->getJointName(jointIndex).c_str()) + "\""
                                                             : std::to_string(jointIndex),
                                    lod);
                }
            }
        }
    }

    // the orient update needs the joints, the joint deltas and the skin weights, not the blendshapes: load the rig without
    // them (RigLogic needs every behavior layer, as the psd controls can take RBF and ML controls as inputs)
    pma::ScopedPtr<dna::MemoryStream> jointsStream = pma::makeScoped<dna::MemoryStream>();
    {
        pma::ScopedPtr<dna::BinaryStreamWriter> jointsWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(jointsStream.get());
        jointsWriter->setFrom(rigReader, dna::DataLayer::RBFBehavior | dna::DataLayer::MachineLearnedBehavior |
                                             dna::DataLayer::JointBehaviorMetadata | dna::DataLayer::TwistSwingBehavior |
                                             dna::DataLayer::GeometryWithoutBlendShapes);
        jointsWriter->write();
    }
    pma::ScopedPtr<dna::BinaryStreamReader> jointsReader = pma::makeScoped<dnac2::BinaryStreamReader>(jointsStream.get());
    jointsReader->read();
    Rig<double> rig;
    if (!rig.LoadRig(jointsReader.get(), /*withJointScaling=*/true))
    {
        CARBON_CRITICAL("failed to load the autorigged rig");
    }

    // a uniform scale (the pupils) commutes with the rotation of the orients, so it stays exact
    rig.UpdateRestOrientationEuler(archetypeOrients, /*allowUniformScale=*/true);

    // the rows a lower LOD keeps are saved with the values of LOD0, so after the update each of them must be the same as in
    // LOD0, for every control; it is not when an LOD keeps only a part of the rows of a joint (e.g. one rotation axis), as the
    // update mixes the rows of each joint. Values at the threshold of the update (1e-4) may be dropped in one LOD only.
    // A row an LOD keeps is also saved in every LOD of more detail (the rows of each LOD are a prefix of those of LOD0), so
    // each LOD is checked on the rows it or any LOD of less detail keeps, from the LOD of least detail up.
    const RigLogic<double>& rigLogic = *rig.GetRigLogic();
    const SparseMatrix<double>& lod0JointMatrix = rigLogic.JointMatrix(0);
    const int entriesPerJoint = rigLogic.WithJointScaling() ? 9 : 6;
    std::vector<bool> savedRow((size_t)lod0JointMatrix.rows(), false);
    for (int lod = rigLogic.NumLODs() - 1; lod >= 1; --lod)
    {
        const SparseMatrix<double>& lodJointMatrix = rigLogic.JointMatrix(lod);
        for (int row = 0; row < (int)lodJointMatrix.outerSize(); ++row)
        {
            savedRow[row] = savedRow[row] || (lodJointMatrix.row(row).nonZeros() > 0);
            if (!savedRow[row])
            {
                continue;
            }
            const Eigen::RowVectorXd lodRow = lodJointMatrix.row(row).toDense();
            const Eigen::RowVectorXd lod0Row = lod0JointMatrix.row(row).toDense();
            for (int col = 0; col < (int)lodRow.size(); ++col)
            {
                const double difference = std::abs(lod0Row[col] - lodRow[col]);
                const double largest = std::max(std::abs(lod0Row[col]), std::abs(lodRow[col]));
                if ((difference > 1e-6) && (largest > 1e-4 + 1e-6))
                {
                    // the row of the joint: translation (rig units), rotation (radians, shown in degrees), scale (factor - 1)
                    static const char* rowNames[9] = { "tx", "ty", "tz", "rx", "ry", "rz", "sx", "sy", "sz" };
                    const int jointRow = row % entriesPerJoint;
                    const bool isRotation = (jointRow >= 3) && (jointRow < 6);
                    const double toUnit = isRotation ? rad2degreeScale<double>() : 1.0;
                    const std::vector<std::string>& controlNames = rigLogic.GetAllControlNames();
                    CARBON_CRITICAL("\"data_archetype_up\": joint \"{}\", control \"{}\": {} is {}{} in LOD {} and {}{} in LOD0, but the joint "
                                    "deltas are saved from LOD0; the LOD likely keeps only a part of the rows of the joint",
                                    rigReader->getJointName((std::uint16_t)(row / entriesPerJoint)).c_str(),
                                    (col < (int)controlNames.size()) ? controlNames[col] : std::to_string(col), rowNames[jointRow],
                                    lodRow[col] * toUnit, isRotation ? " degrees" : "", lod, lod0Row[col] * toUnit, isRotation ? " degrees" : "");
                }
            }
        }
    }

    writer->setFrom(rigReader);
    rigutils::SetLatestFileFormatVersion(writer);
    rig.GetRigGeometry()->SaveBindPoseToDna(writer);
    rig.GetRigLogic()->SaveJointDeltas(writer);
}

pma::ScopedPtr<dna::MemoryStream> AutoriggingPipeline::Solve(const std::map<std::string, Mesh<float>>& targets,
                                                             const std::optional<Eigen::Matrix<float, 3, -1>>& maybeBindPose,
                                                             const std::optional<Eigen::VectorX<float>>& maybeParamsVector,
                                                             const std::optional<float>& maybeToTargetScale,
                                                             int hfId,
                                                             bool refinement,
                                                             bool rbf,
                                                             const std::optional<std::pair<float, Affine<float, 3, 3>>>& maybeModelToTarget,
                                                             const std::optional<Eigen::Matrix<float, 3, -1>>& maybeFixedJointPositions,
                                                             const std::optional<std::string>& maybeSuppliedModelVersion) const
{
    const int rigId = rbf ? 0 : 1;

    std::map<std::string, int> dnaNameToIndex;
    for (int i = 0; i < (int)m->dnaReader[rigId]->getMeshCount(); ++i)
    {
        dnaNameToIndex[(std::string)m->dnaReader[rigId]->getMeshName(uint16_t(i))] = i;
    }

    // the solve, from the neutral fit on, indexes the targets by the dna's vertices
    for (const auto& [name, target] : targets)
    {
        auto nameIt = dnaNameToIndex.find(name);
        if (nameIt == dnaNameToIndex.end())
        {
            CARBON_CRITICAL("Target mesh {} does not exist in the dna file", name);
        }
        if (target.NumVertices() != (int)m->dnaReader[rigId]->getVertexPositionCount((uint16_t)nameIt->second))
        {
            CARBON_CRITICAL("Target mesh {} has {} vertices but the dna mesh has {}", name, target.NumVertices(),
                            m->dnaReader[rigId]->getVertexPositionCount((uint16_t)nameIt->second));
        }
    }

    auto localRefinementTemplate = refinement ? m->refinementTemplate : nullptr;
    auto localRefinementSettings = refinement ? m->refinementSettings : std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>{};

    std::map<std::string, Eigen::VectorXf> masks;

    if (m->neckExclusionMask.NumVertices() != 0)
    {
        masks[(std::string)m->dnaReader[rigId]->getMeshName(0)] = m->neckExclusionMask.Weights();
    }

    float scaleToTarget = 1.0;
    Affine<float, 3, 3> transformToTarget;
    //! the model-to-target scale and transform of the neutral fit (cold start)
    std::pair<float, Affine<float, 3, 3>> neutralFitToTarget { 1.0f, Affine<float, 3, 3>() };
    // the transform of the fixed joints' reference, set with the neutral fit (fixed joints need a cold start)
    std::optional<std::pair<float, Affine<float, 3, 3>>> fixedJointsReferenceToTarget;

    // the result transforms divide by the scale
    if (maybeModelToTarget.has_value() && !(IsFinite(maybeModelToTarget->first) && (maybeModelToTarget->first > 0)))
    {
        CARBON_CRITICAL("the model to target scale must be positive and finite, not {}", maybeModelToTarget->first);
    }

    // the warm start takes both; with only one of them the solve would fit its own neutral, but the result coordinates
    // (and the inactive joints) would still treat it as a warm start
    if (maybeBindPose.has_value() != maybeParamsVector.has_value())
    {
        CARBON_CRITICAL("a warm start needs both the bind pose and the parameters, not only the {}",
                        maybeBindPose.has_value() ? "bind pose" : "parameters");
    }

    if (maybeFixedJointPositions.has_value())
    {
        if (maybeBindPose.has_value() && maybeParamsVector.has_value())
        {
            CARBON_CRITICAL("fixed joint positions are only supported without warm start (warm start uses the given bind pose)");
        }
        if (m->settings->GetResultCoordinateSpace() == AutoriggingResultCoordinates::DATA_WITH_FIXED_BODY_JOINTS)
        {
            CARBON_CRITICAL("fixed joint positions cannot be combined with \"data_with_fixed_body_joints\" result coordinates");
        }
        if (m->settings->GetInactiveJoints().empty())
        {
            CARBON_CRITICAL("fixed joint positions need the inactive joints of the autorigging configuration");
        }
        if (maybeFixedJointPositions->cols() != (int)m->dnaReader[rigId]->getJointCount())
        {
            CARBON_CRITICAL("{} fixed joint positions instead of {}", maybeFixedJointPositions->cols(), m->dnaReader[rigId]->getJointCount());
        }
    }

    PatchBlendModel<float>::State state;
    std::map<std::string, Eigen::VectorXf> neutralModeParameters;
    std::map<std::string, Eigen::Matrix<float, 3, -1>> modelVertices, tgtVertices;
    Eigen::Matrix<float, 3, -1> bindPose;

    // The authority for "did the caller's neutral survive", used here and at every later site that
    // used to ask maybeBindPose/maybeParamsVector directly. Those four sites decide fixed body
    // joints, surface joints and region affiliation, so leaving them on the raw optionals would make
    // a discarded neutral still steer the rest of the run.
    bool useSuppliedNeutral = maybeBindPose.has_value() && maybeParamsVector.has_value();

    if (useSuppliedNeutral)
    {
        const std::string& databaseModelVersion = m->modelData->GetModelVersionIdentifier();
        if (!maybeSuppliedModelVersion.has_value())
        {
            LOG_INFO("supplied bind pose and PCA parameters are used without a version check: the caller "
                     "stated no model version. The loaded PCA database is '{}'.", databaseModelVersion);
        }
        else if (maybeSuppliedModelVersion.value() != databaseModelVersion)
        {
            // Falling through to the neutral fit changes more than the neutral. This branch leaves
            // transformToTarget at identity and takes the scale from the caller; the fitted branch
            // takes both from the fit, gated on GetResultCoordinateSpace(), and moves the targets
            // into model space. The warning says so because that difference reaches the output DNA.
            LOG_WARNING("supplied bind pose and PCA parameters were built against model version '{}' but the "
                        "loaded PCA database is '{}'; discarding them and fitting the neutral from the target "
                        "meshes instead. The output coordinate frame may differ as a result.",
                        maybeSuppliedModelVersion.value(), databaseModelVersion);
            useSuppliedNeutral = false;
        }
    }

    if (useSuppliedNeutral)
    {
        state.DeserializeFromVector(maybeParamsVector.value());

        if (state.NumPatches() != m->modelData->GetModel(m->modelData->GetNeutralName())->NumRegions())
        {
            CARBON_CRITICAL("loaded patch model state does not have the same number of regions as the loaded model {} vs {}",
                            state.NumPatches(),
                            m->modelData->GetModel(m->modelData->GetNeutralName())->NumRegions());
        }

        if (maybeToTargetScale.has_value())
        {
            // only the warm start uses the scale (a cold start fits its own), so only it rejects one it cannot divide by
            if (!(IsFinite(*maybeToTargetScale) && (*maybeToTargetScale > 0)))
            {
                CARBON_CRITICAL("the target scale must be positive and finite, not {}", *maybeToTargetScale);
            }
            scaleToTarget = maybeToTargetScale.value();
        }

        for (auto [name, mesh] : targets)
        {
            tgtVertices[name] = (1.0f / scaleToTarget) * mesh.Vertices();
        }

        bindPose = (1.0f / scaleToTarget) * maybeBindPose.value();

        // with "default" (model space) coordinates the result keeps the scale of the state
        if (maybeModelToTarget.has_value() && (m->settings->GetResultCoordinateSpace() != AutoriggingResultCoordinates::DEFAULT))
        {
            // the targets are the state, so the placement comes from the fit of the state to its own targets
            std::tie(scaleToTarget, transformToTarget) = ResultTransform(m->settings->GetResultCoordinateSpace(),
                                                                         maybeModelToTarget->first,
                                                                         maybeModelToTarget->second,
                                                                         m->dnaReader[rigId].get());
        }

        auto fullPatchBlendModel = std::make_shared<PatchBlendModel<float>>();
        fullPatchBlendModel->LoadFromIdentityModel(m->modelData->GetModel(m->modelData->GetNeutralName()));

        const Eigen::Matrix3Xf evaluatedModelData = fullPatchBlendModel->DeformedVertices(state);

        int currentGlbVtxId = (int)m->dnaReader[rigId]->getJointCount();
        for (auto meshIndex : m->modelIds)
        {
            int numVertices = (int)m->dnaReader[rigId]->getVertexPositionCount((uint16_t)meshIndex);
            std::string meshName = (std::string)m->dnaReader[rigId]->getMeshName((uint16_t)meshIndex);

            const Eigen::Matrix<float, 3, -1> vertices = evaluatedModelData.block(0, currentGlbVtxId, 3, numVertices);
            currentGlbVtxId += numVertices;

            modelVertices[meshName] = vertices;
        }
    }
    else
    {
        auto neutralOutputData = RigCalibrationTools::FitNeutralToTargetData(m->modelData,
                                                                             targets,
                                                                             masks,
                                                                             m->dnaReader[rigId].get(),
                                                                             *m->neutralFittingParams,
                                                                             m->modelIds);
        for (auto [name, mesh] : targets)
        {
            // transform targets to model space for rig morph
            tgtVertices[name] = neutralOutputData.transformToTarget.Inverse().Transform((1.0f / neutralOutputData.scaleToTarget) * mesh.Vertices());
        }
        state = neutralOutputData.patchBlendModelState;
        bindPose = neutralOutputData.jointPositions;
        modelVertices = neutralOutputData.perAssetVertices;
        neutralFitToTarget = { neutralOutputData.scaleToTarget, neutralOutputData.transformToTarget };

        std::tie(scaleToTarget, transformToTarget) = ResultTransform(m->settings->GetResultCoordinateSpace(),
                                                                     neutralOutputData.scaleToTarget,
                                                                     neutralOutputData.transformToTarget,
                                                                     m->dnaReader[rigId].get());

        if (maybeFixedJointPositions.has_value())
        {
            // the fixed joints' reference (the archetype with the state's joint positions) is placed like the result, i.e.
            // from the state's model onto the targets, from there into the model of the neutral fit and from there as the
            // result coordinates say; with "data_archetype_up" its joints get the archetype's orients too, so the same
            // turn limit holds for it (the state can be placed differently from the neutral fit)
            const std::pair<float, Affine<float, 3, 3>> stateToTargets = maybeModelToTarget.value_or(std::make_pair(1.0f, Affine<float, 3, 3>()));
            fixedJointsReferenceToTarget = Compose(std::make_pair(scaleToTarget, transformToTarget), Compose(Inverse(neutralFitToTarget), stateToTargets));
            if (m->settings->GetResultCoordinateSpace() == AutoriggingResultCoordinates::DATA_ARCHETYPE_UP)
            {
                CheckDataArchetypeUpTurn(fixedJointsReferenceToTarget->second, "the fixed joints of the state are",
                                         "give the state a model to target turned at most that much from the archetype "
                                         "(measured as for the targets)");
            }
        }
    }

    if (!UpdateTargets(modelVertices, tgtVertices, m->modelIds, m->dnaReader[rigId].get()))
    {
        CARBON_CRITICAL("Failed to update target vertices from model. ");
    }

    // we do this as on the service we only get vertices, so mesh contains empty containers for triangles and quads
    for (const auto& [name, target] : tgtVertices)
    {
        auto nameIt = dnaNameToIndex.find(name);
        if (nameIt == dnaNameToIndex.end())
        {
            CARBON_CRITICAL("Target mesh {} does not exist in the dna file", name);
        }
        int meshId = nameIt->second;
        // as for the targets above, for the meshes UpdateTargets took from the model
        if (target.cols() != (int)m->dnaReader[rigId]->getVertexPositionCount((uint16_t)meshId))
        {
            CARBON_CRITICAL("Target mesh {} has {} vertices but the dna mesh has {}", name, target.cols(), m->dnaReader[rigId]->getVertexPositionCount((uint16_t)meshId));
        }
        // we currently do this only for head mesh
        if (meshId == /*head mesh id:*/ 0)
        {
            auto dnaTopologyTargetMesh = RigGeometry<float>::ReadMesh(m->dnaReader[rigId].get(), meshId, true);
            dnaTopologyTargetMesh.SetVertices(target);
            if (AutoriggingInputHandler::CheckForDegenerateTriangles(dnaTopologyTargetMesh))
            {
                CARBON_CRITICAL("Target mesh {} has degenerate triangles", name);
            }
        }

    }


    if (!m->settings->GetAssetGenerationPath().empty() && ApplyAssetGeneration(tgtVertices, m->dnaReader[rigId].get(), m->modelIds))
    {
        std::shared_ptr<AssetGeneration<float>> assetGenerationData = std::make_shared<AssetGeneration<float>>();
        // a model that fails to load is not applied, as a partly read model may lack the meshes its deformers need, and a
        // model that does not fit the targets generates nothing; either way the rig is made without the generated assets
        if (!assetGenerationData->LoadModelBinary(m->settings->GetAssetGenerationPath()))
        {
            LOG_WARNING("failed to load the asset generation model {}; no assets generated", m->settings->GetAssetGenerationPath());
        }
        else
        {
            std::map<std::string, Eigen::Matrix<float, 3, -1>> assetTgtVertices;
            if (!assetGenerationData->Apply(tgtVertices, assetTgtVertices))
            {
                LOG_WARNING("no assets generated from the target meshes");
            }
            tgtVertices.insert(assetTgtVertices.begin(), assetTgtVertices.end());
        }
    }

    if (!m->settings->GetLodGenerationPath().empty() && ApplyLodGeneration(tgtVertices, m->dnaReader[rigId].get()))
    {
        std::shared_ptr<LodGeneration<float>> lodGenerationData = std::make_shared<LodGeneration<float>>();
        // as for asset generation: not applied, and the rig made without the generated lods (a rig that needs every lod
        // mesh, as the surface joints of FULL complexity do, then fails with the name of the missing mesh)
        if (!lodGenerationData->LoadModelBinary(m->settings->GetLodGenerationPath()))
        {
            LOG_WARNING("failed to load the lod generation model {}; no higher lods generated", m->settings->GetLodGenerationPath());
        }
        else
        {
            std::map<std::string, Eigen::Matrix<float, 3, -1>> higherLodTgtVertices;
            if (!lodGenerationData->Apply(tgtVertices, higherLodTgtVertices))
            {
                LOG_WARNING("no higher lods generated from the target meshes");
            }
            tgtVertices.insert(higherLodTgtVertices.begin(), higherLodTgtVertices.end());
        }
    }

    // and for the generated meshes: a generation model made for another archetype would give other counts
    for (const auto& [name, vertices] : tgtVertices)
    {
        const auto nameIt = dnaNameToIndex.find(name);
        if (nameIt == dnaNameToIndex.end())
        {
            CARBON_CRITICAL("Generated mesh {} does not exist in the dna file", name);
        }
        if (vertices.cols() != (int)m->dnaReader[rigId]->getVertexPositionCount((uint16_t)nameIt->second))
        {
            CARBON_CRITICAL("Generated mesh {} has {} vertices but the dna mesh has {}", name, vertices.cols(),
                            m->dnaReader[rigId]->getVertexPositionCount((uint16_t)nameIt->second));
        }
    }

    // prepare dna memory stream
    pma::ScopedPtr<dna::MemoryStream> memoryStream = pma::makeScoped<dna::MemoryStream>();
    pma::ScopedPtr<dna::BinaryStreamWriter> memoryDnaWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(memoryStream.get());
    pma::ScopedPtr<dna::BinaryStreamReader> memoryDnaReader = pma::makeScoped<dnac2::BinaryStreamReader>(memoryStream.get());

    neutralModeParameters[m->modelData->GetNeutralName()] = state.ConcatenatePatchPcaWeights();

    // perform calibration and get parameters for each expression
    auto expressionAndSkinningModeParameters = RigCalibration::CalibrateExpressionsAndSkinning(m->modelData, neutralModeParameters, *m->rigCalibrationParams);

    // Record what this run chose, before anything downstream refines the geometry it produces.
    // GetLastExpressionParameters() hands this to rig calibration so ingestion can use the
    // autorig's own identity instead of re-deriving it. See the getter's documentation.
    m->lastExpressionParameters = expressionAndSkinningModeParameters;
    m->lastNeutralGeneCode = neutralModeParameters.at(m->modelData->GetNeutralName());
    m->lastIdentityRegularization = m->rigCalibrationParams->regularization;

    auto fittedExpressions = std::make_shared<std::vector<std::string>>();
    memoryDnaWriter->setFrom(m->dnaReader[rigId].get());
    rigutils::SetLatestFileFormatVersion(memoryDnaWriter.get());

    std::vector<std::string> inactiveJoints;
        if ((m->settings->GetResultCoordinateSpace() == AutoriggingResultCoordinates::DATA_WITH_FIXED_BODY_JOINTS) && !useSuppliedNeutral)
    {
        inactiveJoints = m->settings->GetInactiveJoints();
    }

    // update bind pose with the result from neutral fitting
    RigCalibrationDnaInterfaceTools::UpdateBindPose(m->dnaReader[rigId].get(),
                                                    tgtVertices,
                                                    bindPose,
                                                    inactiveJoints,
                                                    memoryDnaWriter.get());

    const auto& skinningModel = m->modelData->GetSkinningModel();
    const auto& skinningName = m->modelData->GetSkinningName();
    if (!m->settings->GetSkipSpliceSkinWeights() && !skinningModel.empty() && !skinningName.empty())
    {
        auto regionParams = ExtractSkinningParameters(skinningModel, expressionAndSkinningModeParameters, skinningName);
        auto skinningModelData = RigCalibrationTools::DecodeSkinningData(skinningModel,
                                                                         regionParams,
                                                                         m->dnaReader[rigId].get(),
                                                                         m->skinningIds);
        RigCalibrationDnaInterfaceTools::UpdateSkinning(m->dnaReader[rigId].get(), skinningModelData.skinningWeights, memoryDnaWriter.get(), m->settings->GetMaxInfluencesPerVertex());
    }

    memoryDnaWriter->write();
    memoryDnaReader->read();

    if (localRefinementTemplate)
    {
        auto checkTemplateExpr = [&](const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>& settings)
            {
                for (const auto& [name, exprSettings] : settings)
                {
                    if (exprSettings->applyTemplateConstraints)
                    {
                        return true;
                    }
                }

                return false;
            };

        if (!localRefinementTemplate->templateData.empty() && checkTemplateExpr(localRefinementSettings))
        {
            auto templateRcDnaInterface = std::make_unique<RigCalibrationDnaInterface>();
            templateRcDnaInterface->Init(memoryDnaReader.get(), m->rdfReader[rigId].get(), m->taskThreadPool);
            templateRcDnaInterface->UpdateExpressions(m->modelData,
                                                      expressionAndSkinningModeParameters,
                                                      {},
                                                      {},
                                                      /*forceUpdate =*/true,
                                                      fittedExpressions,
                                                      RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS);
            templateRcDnaInterface->WriteToDna(memoryDnaWriter.get(), 1.0f, Affine<float, 3, 3>());
            memoryDnaWriter->write();
            memoryDnaReader->read();
        }
    }
    if ((m->settings->GetComplexity() == AutoriggingComplexity::FULL) && !useSuppliedNeutral)
    {
        if (m->settings->GetSurfaceJointsConfigPath().empty())
        {
            pma::ScopedPtr<dna::MemoryStream> localMemoryStream = pma::makeScoped<dna::MemoryStream>();
            pma::ScopedPtr<dna::BinaryStreamWriter> localMemoryDnaWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(localMemoryStream.get());
            pma::ScopedPtr<dna::BinaryStreamReader> localMemoryDnaReader = pma::makeScoped<dnac2::BinaryStreamReader>(localMemoryStream.get());

            localMemoryDnaWriter->setFrom(memoryDnaReader.get());
            rigutils::SetLatestFileFormatVersion(localMemoryDnaWriter.get());
            RigCalibrationDnaInterfaceTools::UpdateBindPose(m->dnaReader[rigId].get(),
                                                            modelVertices,
                                                            bindPose,
                                                            inactiveJoints,
                                                            localMemoryDnaWriter.get());
            localMemoryDnaWriter->write();
            localMemoryDnaReader->read();

            VertexWeights<float> gridDeformationMask = VertexWeights<float>((int)m->dnaReader[rigId]->getVertexPositionCount(0), 1.0f);
            RigMorphModule<float>::Morph(localMemoryDnaReader.get(),
                                         memoryDnaWriter.get(),
                                         tgtVertices,
                                         m->settings->GetDrivingMeshes(),
                                         m->settings->GetInactiveJoints(),
                                         m->settings->GetDrivenJoints(),
                                         m->settings->GetDependentJoints(),
                                         m->settings->GetJointsToOptimize(),
                                         m->settings->GetDeltaTransferMeshes(),
                                         m->settings->GetRigidTransformMeshes(),
                                         m->settings->GetProjectionMeshes(),
                                         gridDeformationMask);

            memoryDnaWriter->write();
            memoryDnaReader->read();
        }
        else
        {
            std::shared_ptr<BindPoseJointsCalculation> bindPoseJointsCalculation = std::make_shared<BindPoseJointsCalculation>();
            // through the resource loader; as with LoadVolumetricConfig and LoadSurfaceConfig, a missing volumetric
            // configuration is skipped and a missing surface one reported
            const std::string& volumetricJointsPath = m->settings->GetVolumetricJointsConfigPath();
            // a configuration that exists but does not load would update only the joints read before the error
            if (FMetaHumanFileResourceLoader::ResourceExists(volumetricJointsPath) &&
                !bindPoseJointsCalculation->LoadVolumetricJointsJson(ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(volumetricJointsPath))))
            {
                CARBON_CRITICAL("failed to load the volumetric joints configuration {}", volumetricJointsPath);
            }
            const std::string& surfaceJointsPath = m->settings->GetSurfaceJointsConfigPath();
            if (FMetaHumanFileResourceLoader::ResourceExists(surfaceJointsPath))
            {
                if (!bindPoseJointsCalculation->LoadSurfaceJointsMapFromJson(ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(surfaceJointsPath))))
                {
                    CARBON_CRITICAL("failed to load the surface joints configuration {}", surfaceJointsPath);
                }
            }
            else
            {
                LOG_ERROR("File {} does not exist.", surfaceJointsPath);
            }

            PatchBlendModelDataManipulator<float> patchBlendModelDataManipulator(m->dnaReader[rigId].get());

            std::map<std::string, std::pair<int, int>> meshRanges;
            for (const auto& meshId : m->dnaReader[rigId]->getMeshIndicesForLOD(0))
            {
                meshRanges[(std::string)m->dnaReader[rigId]->getMeshName(meshId)] = patchBlendModelDataManipulator.GetRangeForMeshIndex(meshId);
            }

            auto combinedBindPose = ConcatenateBindPose(tgtVertices, bindPose, m->dnaReader[rigId].get());

            auto jointNameToIndex = rigutils::JointNameToIndexMap(m->dnaReader[rigId].get());
            bindPoseJointsCalculation->UpdateVolumetric(combinedBindPose, meshRanges, jointNameToIndex);
            bindPoseJointsCalculation->UpdateSurface(combinedBindPose, patchBlendModelDataManipulator.NumJoints(), jointNameToIndex);

            RigCalibrationDnaInterfaceTools::UpdateBindPose(m->dnaReader[rigId].get(),
                                                            tgtVertices,
                                                            combinedBindPose.leftCols(m->dnaReader[rigId]->getJointCount()),
                                                            inactiveJoints,
                                                            memoryDnaWriter.get());
        }

        memoryDnaWriter->write();
        memoryDnaReader->read();
    }

    if (localRefinementTemplate)
    {
        const auto& deltaCorrespondence = RigMorphModule<float>::CollectDeltaTransferCorrespondences(memoryDnaReader.get(),
                                                                                                     m->settings->GetDeltaTransferMeshes());
        localRefinementTemplate->deltaTransferData = deltaCorrespondence;
    }

    pma::ScopedPtr<dna::MemoryStream> outputMemoryStream = pma::makeScoped<dna::MemoryStream>();
    pma::ScopedPtr<dna::BinaryStreamWriter> outputDnaWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(outputMemoryStream.get());
    pma::ScopedPtr<dna::BinaryStreamReader> outputDnaReader = pma::makeScoped<dnac2::BinaryStreamReader>(outputMemoryStream.get());

    // using all expressions params, apply the expressions to morphed bind pose dna
    auto rcDnaInterface = std::make_unique<RigCalibrationDnaInterface>();
    rcDnaInterface->Init(memoryDnaReader.get(),
                         m->rdfReader[rigId].get(),
                         m->taskThreadPool);

    if ((m->neutralFittingParams->modelFitOptimizeScale || useSuppliedNeutral) && !m->settings->GetRegionAffiliationFilePath().empty())
    {
        const std::string& rafPath = m->settings->GetRegionAffiliationFilePath();
        auto rafStream = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(rafPath);
        if (!rafStream)
        {
            CARBON_CRITICAL("failed to open region affiliation file {}", rafPath);
        }
        auto raf = pma::makeScoped<raf::RegionAffiliationBinaryStreamReader>(rafStream.get());
        raf->read();
        if (!raf::Status::isOk())
        {
            CARBON_CRITICAL("failed to read region affiliation file {}: {}", rafPath, raf::Status::get().message);
        }

        std::vector<VertexWeights<float>> jointWeights;
        std::map<int, std::vector<VertexWeights<float>>> vertexWeightsPerMesh;
        for (uint16_t i = 0; i < m->dnaReader[rigId]->getMeshCount(); ++i)
        {
            auto blendshapeCount = m->dnaReader[rigId]->getBlendShapeTargetCount(i);
            if (blendshapeCount > 0)
            {
                std::vector<VertexWeights<float>> vertexWeights;
                LoadVertexWeightsFromRaf<float>(raf.get(), i, vertexWeights);
                vertexWeightsPerMesh[i] = vertexWeights;
            }
        }

        std::vector<std::string> regionNames;
        LoadJointWeightsFromRaf<float>(raf.get(), jointWeights, regionNames);
        rcDnaInterface->SetPerRegionJointAndBlendshapeScale(jointWeights, vertexWeightsPerMesh, state.PatchScales());
    }

    rcDnaInterface->UpdateExpressions(m->modelData,
                                      expressionAndSkinningModeParameters,
                                      localRefinementSettings,
                                      localRefinementTemplate,
                                      /*forceUpdate =*/true,
                                      fittedExpressions,
                                      RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS);

    rcDnaInterface->WriteToDna(outputDnaWriter.get());
    outputDnaWriter->write();
    outputDnaReader->read();
    if ((hfId >= 0) && m->hfDataHandler)
    {
        auto hfReader = m->hfDataHandler->GetDnaReader(hfId);
        DnaOperations::ApplyDnaExpressionsOnly(outputDnaReader.get(),
                                               hfReader,
                                               DnaOperations::Type::Add,
                                               m->rdfReader[rigId].get(),
                                               m->rdfReader[0].get(),
                                               outputDnaWriter.get(),
                                               m->taskThreadPool);
        outputDnaWriter->write();
        outputDnaReader->read();
    }

    // apply transform at the end
    DnaOperations::Transform(scaleToTarget, transformToTarget, outputDnaReader.get(), outputDnaWriter.get());
    outputDnaWriter->write();
    outputDnaReader->read();

    // the inactive joints take the bind pose of @p referenceDnaReader, the expressions are updated to stay the same in world space
    auto fixJointsFromReference = [&](dna::Reader* referenceDnaReader)
    {
        // create copy of the transformed rig before the bind pose is modified
        pma::ScopedPtr<dna::MemoryStream> copyMemoryStream = pma::makeScoped<dna::MemoryStream>();
        pma::ScopedPtr<dna::BinaryStreamWriter> transformedRigDnaWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(copyMemoryStream.get());
        pma::ScopedPtr<dna::BinaryStreamReader> transformedRigDnaReader = pma::makeScoped<dnac2::BinaryStreamReader>(copyMemoryStream.get());

        transformedRigDnaWriter->setFrom(outputDnaReader.get());
        rigutils::SetLatestFileFormatVersion(transformedRigDnaWriter.get());
        transformedRigDnaWriter->write();
        transformedRigDnaReader->read();

        // change the bind pose for fixed joints
        RigCalibrationDnaInterfaceTools::UpdateBindPoseJointsFromReference(referenceDnaReader,
                                                                           outputDnaReader.get(),
                                                                           m->settings->GetInactiveJoints(),
                                                                           outputDnaWriter.get());
        outputDnaWriter->write();
        outputDnaReader->read();


        // we get the expression names as we want to update the joint deltas for expressions (neutral and skinning excluded)
        std::vector<std::string> expressionModelNames = m->modelData->GetModelNames();

        // exclude neutral
        auto neutralIt = std::find(expressionModelNames.begin(), expressionModelNames.end(), m->modelData->GetNeutralName());
        if (neutralIt != expressionModelNames.end())
        {
            expressionModelNames.erase(neutralIt);
        }

        // exclude skinning
        auto skinningIt = std::find(expressionModelNames.begin(), expressionModelNames.end(), m->modelData->GetSkinningName());
        if (skinningIt != expressionModelNames.end())
        {
            expressionModelNames.erase(skinningIt);
        }

        RigCalibrationDnaInterfaceTools::UpdateExpressionJointsFromReference(transformedRigDnaReader.get(),
                                                                             outputDnaReader.get(),
                                                                             m->settings->GetInactiveJoints(),
                                                                             expressionModelNames,
                                                                             m->rdfReader[rigId].get(),
                                                                             outputDnaWriter.get());

        outputDnaWriter->write();
        outputDnaReader->read();
    };

    // whether a transform with a rotation placed any joint of the result (compared exactly as DnaOperations::Transform does)
    bool jointsTurned = (transformToTarget.Linear() != Eigen::Matrix3f::Identity());

    // !useSuppliedNeutral rather than !maybeBindPose.has_value(): a supplied bind pose whose model version does not
    // match the database is discarded and the neutral fitted instead, and this branch has to follow that decision.
    if ((m->settings->GetResultCoordinateSpace() == AutoriggingResultCoordinates::DATA_WITH_FIXED_BODY_JOINTS) && !useSuppliedNeutral)
    {
        // the archetype's
        fixJointsFromReference(m->dnaReader[rigId].get());
    }
    else if (maybeFixedJointPositions.has_value())
    {
        // the bind pose a warm start gives the state: the archetype with the state's joint positions, placed by
        // fixedJointsReferenceToTarget (set with the neutral fit)
        if (!fixedJointsReferenceToTarget.has_value())
        {
            CARBON_CRITICAL("fixed joint positions need the neutral fit");
        }
        const auto [referenceScale, referenceTransform] = *fixedJointsReferenceToTarget;
        pma::ScopedPtr<dna::MemoryStream> referenceMemoryStream = pma::makeScoped<dna::MemoryStream>();
        pma::ScopedPtr<dna::BinaryStreamWriter> referenceDnaWriter = pma::makeScoped<dnac2::BinaryStreamWriter>(referenceMemoryStream.get());
        pma::ScopedPtr<dna::BinaryStreamReader> referenceDnaReader = pma::makeScoped<dnac2::BinaryStreamReader>(referenceMemoryStream.get());
        referenceDnaWriter->setFrom(m->dnaReader[rigId].get());
        rigutils::SetLatestFileFormatVersion(referenceDnaWriter.get());
        RigCalibrationDnaInterfaceTools::UpdateBindPose(m->dnaReader[rigId].get(), {}, maybeFixedJointPositions.value(), {}, referenceDnaWriter.get());
        referenceDnaWriter->write();
        referenceDnaReader->read();
        DnaOperations::Transform(referenceScale, referenceTransform, referenceDnaReader.get(), referenceDnaWriter.get());
        referenceDnaWriter->write();
        referenceDnaReader->read();
        jointsTurned = jointsTurned || (referenceTransform.Linear() != Eigen::Matrix3f::Identity());

        fixJointsFromReference(referenceDnaReader.get());
    }

    // "data_archetype_up" keeps the archetype's orientation for the joints too: the transform turned the skeleton by the
    // tilt and heading of the fit, so give every joint back the archetype's orient, keeping the joint positions and the
    // expressions. After the joints fixed from a reference, whose bind pose (a warm start's) is turned in the same way.
    if ((m->settings->GetResultCoordinateSpace() == AutoriggingResultCoordinates::DATA_ARCHETYPE_UP) && jointsTurned)
    {
        KeepArchetypeJointOrients(m->dnaReader[rigId].get(), outputDnaReader.get(), outputDnaWriter.get());
        outputDnaWriter->write();
        outputDnaReader->read();
    }

    return outputMemoryStream;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
