// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <rigcalibration/ModelData.h>

#include <nrr/RigFitting.h>
#include <geo/GeometryHelpers.h>
#include <nls/serialization/TrioBinarySerialization.h>

#include <rig/Rig.h>
#include <rig/RigUtils.h>

#include <dna/BinaryStreamReader.h>
#include <pma/ScopedPtr.h>

#include <carbon/io/JsonIO.h>
#include <carbon/io/Utils.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPool.h>
#include <carbon/utils/Timer.h>
#include "carbon/utils/StringUtils.h"

#include "resourceloader/MetaHumanFileResourceLoader.h"

#include <algorithm>
#include <filesystem>
#include <mutex>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

static void ReconstructDroppedJointRegions(
    std::shared_ptr<IdentityBlendModel<float, -1>>& model,
    const SymmetricModelConfig& config,
    const std::vector<int>& symJoints,
    int numJoints,
    bool buildSparseMatrix = true)
{
    const int axis = config.mirrorAxis;
    const std::string& keptSuffix = config.keptSideSuffix;
    const std::string droppedSuffix = config.DroppedSideSuffix();

    // If the model already contains a dropped-side region, it was not built
    // with symmetry filtering and does not need reconstruction (e.g. neutral model).
    for (int r = 0; r < model->NumRegions(); ++r)
    {
        const auto& rname = model->RegionName(r);
        if (rname.size() >= droppedSuffix.size() &&
            rname.substr(rname.size() - droppedSuffix.size()) == droppedSuffix)
        {
            return;
        }
    }

    std::vector<IdentityBlendModel<float, -1>::RegionData> allRegions;

    for (int r = 0; r < model->NumRegions(); ++r)
    {
        IdentityBlendModel<float, -1>::RegionData original;
        original.regionName = model->RegionName(r);
        original.modes = model->RegionModes(r);
        original.vertexIDs = model->RegionVertexIds(r);
        original.weights = model->RegionWeights(r);
        original.modeNames = model->ModeNames(r);
        allRegions.push_back(std::move(original));

        const auto& name = model->RegionName(r);
        if (name.size() >= keptSuffix.size() &&
            name.substr(name.size() - keptSuffix.size()) == keptSuffix)
        {
            const auto& lVertexIDs = model->RegionVertexIds(r);
            const auto& lModes = model->RegionModes(r);

            IdentityBlendModel<float, -1>::RegionData mirrored;
            mirrored.regionName = name.substr(0, name.size() - keptSuffix.size()) + droppedSuffix;
            mirrored.modeNames = model->ModeNames(r);
            mirrored.weights = model->RegionWeights(r);
            mirrored.vertexIDs.resize(lVertexIDs.size());
            mirrored.modes = lModes;

            if (lVertexIDs.size() > 0)
            {
                const int D = (int)lModes.rows() / (int)lVertexIDs.size();
                for (int i = 0; i < (int)lVertexIDs.size(); ++i)
                {
                    const int v = lVertexIDs[i];
                    const int block = v / numJoints;
                    const int jointIdx = v % numJoints;
                    const int symJointIdx = symJoints[jointIdx];
                    mirrored.vertexIDs[i] = block * numJoints + symJointIdx;

                    // Translation block: negate the component along the mirror axis
                    if (block == 0)
                    {
                        mirrored.modes.row(D * i + axis) *= -1;
                    }
                    // Rotation block (Euler XYZ): negate the two axes perpendicular to mirror axis
                    else if (block == 1)
                    {
                        for (int a = 0; a < D; ++a)
                        {
                            if (a != axis)
                            {
                                mirrored.modes.row(D * i + a) *= -1;
                            }
                        }
                    }
                    // Scale block: no change
                }
            }

            allRegions.push_back(std::move(mirrored));
        }
    }

    auto reconstructed = std::make_shared<IdentityBlendModel<float, -1>>();
    Eigen::MatrixXf base = model->Base();
    reconstructed->SetModel(std::move(base), std::move(allRegions), buildSparseMatrix);
    model = reconstructed;
}

static void ReconstructDroppedBsRegions(
    std::shared_ptr<IdentityBlendModel<float, -1>>& model,
    const SymmetricModelConfig& config,
    const std::map<std::string, std::vector<int>>& meshVertexSymmetries,
    const std::vector<std::string>& bsMeshNames,
    const std::vector<int>& bsMeshVertexCounts,
    const std::vector<int>& bsMeshOffsets,
    const RigGeometry<float>& rigGeo,
    bool buildSparseMatrix = true)
{
    const int axis = config.mirrorAxis;
    const std::string& keptSuffix = config.keptSideSuffix;
    const std::string droppedSuffix = config.DroppedSideSuffix();

    // If the model already contains a dropped-side region, it was not built
    // with symmetry filtering and does not need reconstruction.
    for (int r = 0; r < model->NumRegions(); ++r)
    {
        const auto& rname = model->RegionName(r);
        if (rname.size() >= droppedSuffix.size() &&
            rname.substr(rname.size() - droppedSuffix.size()) == droppedSuffix)
        {
            return;
        }
    }

    std::vector<IdentityBlendModel<float, -1>::RegionData> allRegions;

    for (int r = 0; r < model->NumRegions(); ++r)
    {
        IdentityBlendModel<float, -1>::RegionData original;
        original.regionName = model->RegionName(r);
        original.modes = model->RegionModes(r);
        original.vertexIDs = model->RegionVertexIds(r);
        original.weights = model->RegionWeights(r);
        original.modeNames = model->ModeNames(r);
        allRegions.push_back(std::move(original));

        const auto& name = model->RegionName(r);
        if (name.size() >= keptSuffix.size() &&
            name.substr(name.size() - keptSuffix.size()) == keptSuffix)
        {
            const auto& lVertexIDs = model->RegionVertexIds(r);
            const auto& lModes = model->RegionModes(r);

            IdentityBlendModel<float, -1>::RegionData mirrored;
            mirrored.regionName = name.substr(0, name.size() - keptSuffix.size()) + droppedSuffix;
            mirrored.modeNames = model->ModeNames(r);
            mirrored.weights = model->RegionWeights(r);
            mirrored.vertexIDs.resize(lVertexIDs.size());
            mirrored.modes = lModes;

            if (lVertexIDs.size() > 0)
            {
                const int D = (int)lModes.rows() / (int)lVertexIDs.size();
                for (int i = 0; i < (int)lVertexIDs.size(); ++i)
                {
                    const int v = lVertexIDs[i];

                    // Determine which mesh this vertex belongs to by offset ranges
                    int meshLocalIdx = -1;
                    int localVtx = -1;
                    for (int m = 0; m < (int)bsMeshOffsets.size(); ++m)
                    {
                        if (v >= bsMeshOffsets[m] && v < bsMeshOffsets[m] + bsMeshVertexCounts[m])
                        {
                            meshLocalIdx = m;
                            localVtx = v - bsMeshOffsets[m];
                            break;
                        }
                    }
                    if (meshLocalIdx < 0)
                    {
                        CARBON_CRITICAL("BS vertex ID {} does not belong to any known mesh", v);
                    }

                    const std::string& meshName = bsMeshNames[meshLocalIdx];
                    const std::string symMeshName = rigGeo.GetSymmetricMeshName(meshName);

                    // Find target mesh index (different for cross-symmetric meshes like eyeLeft/eyeRight)
                    int targetMeshIdx = meshLocalIdx;
                    if (symMeshName != meshName)
                    {
                        bool found = false;
                        for (int m = 0; m < (int)bsMeshNames.size(); ++m)
                        {
                            if (bsMeshNames[m] == symMeshName)
                            {
                                targetMeshIdx = m;
                                found = true;
                                break;
                            }
                        }
                        if (!found)
                        {
                            CARBON_CRITICAL("Cross-symmetric mesh '{}' (partner of '{}') not found in BS mesh list",
                                            symMeshName, meshName);
                        }
                    }

                    const int symLocalVtx = meshVertexSymmetries.at(meshName)[localVtx];
                    mirrored.vertexIDs[i] = bsMeshOffsets[targetMeshIdx] + symLocalVtx;

                    // BS vertex deltas: negate the component along the mirror axis
                    mirrored.modes.row(D * i + axis) *= -1;
                }
            }

            allRegions.push_back(std::move(mirrored));
        }
    }

    auto reconstructed = std::make_shared<IdentityBlendModel<float, -1>>();
    Eigen::MatrixXf base = model->Base();
    reconstructed->SetModel(std::move(base), std::move(allRegions), buildSparseMatrix);
    model = reconstructed;
}

std::shared_ptr<IdentityBlendModel<float, -1>> ConcatenateModels(const std::shared_ptr<IdentityBlendModel<float, -1>>& a,
                                                                 const std::shared_ptr<IdentityBlendModel<float, -1>>& b,
                                                                 bool buildSparseMatrix = true)
{
    const int newModelDim = a->NumVertices() + b->NumVertices();
    const int numRegions = a->NumRegions();

    Eigen::Matrix<float, -1, -1> newMean = Eigen::Matrix<float, -1, -1>::Zero(a->Base().rows(), newModelDim);
    std::vector<typename IdentityBlendModel<float, -1>::RegionData> newRegionData(numRegions);

    newMean.leftCols(a->NumVertices()) = a->Base();
    newMean.rightCols(b->NumVertices()) = b->Base();

    for (int r = 0; r < numRegions; ++r)
    {
        const int numModesA = (int)a->RegionModes(r).cols();
        const int numModesB = (int)b->RegionModes(r).cols();

        if (numModesA < numModesB)
        {
            CARBON_CRITICAL("ConcatenateModels: joints model (a) has {} modes but blendshapes model (b) has {} modes "
                            "for region {}. The joints model must have >= modes than the blendshapes model.",
                            numModesA, numModesB, a->RegionName(r));
        }

        // When b has fewer modes than a (separate BS variance), extra columns are zero-padded.
        // Those parameters will have no effect on blendshape reconstruction.
        Eigen::Matrix<float, -1, -1> concatenatedModes = Eigen::Matrix<float, -1, -1>::Zero(a->RegionModes(r).rows() + b->RegionModes(r).rows(), numModesA);
        concatenatedModes.topRows(a->RegionModes(r).rows()) = a->RegionModes(r);
        concatenatedModes.bottomLeftCorner(b->RegionModes(r).rows(), numModesB) = b->RegionModes(r);

        auto fixedVtxIds = a->RegionVertexIds(r);
        auto updatedVtxIds = b->RegionVertexIds(r).array() + a->NumVertices();

        Eigen::VectorXi concatenatedIds(fixedVtxIds.size() + updatedVtxIds.size());
        concatenatedIds << fixedVtxIds, updatedVtxIds;

        Eigen::VectorXf concatenatedWeights(a->RegionWeights(r).size() + b->RegionWeights(r).size());
        concatenatedWeights << a->RegionWeights(r), b->RegionWeights(r);

        typename IdentityBlendModel<float, -1>::RegionData concatenatedRegion;
        concatenatedRegion.modeNames = a->ModeNames(r);
        concatenatedRegion.regionName = a->RegionName(r);
        concatenatedRegion.modes = std::move(concatenatedModes);
        concatenatedRegion.vertexIDs = std::move(concatenatedIds);
        concatenatedRegion.weights = std::move(concatenatedWeights);
        newRegionData[r] = std::move(concatenatedRegion);
    }
    auto outputModel = std::make_shared<IdentityBlendModel<float, -1>>();
    outputModel->SetModel(std::move(newMean), std::move(newRegionData), buildSparseMatrix);
    return outputModel;
}

bool LoadSkinningModelBinary(const std::string& filename,
    std::map<std::string, SkinningRegionData>& skinningModel,
    std::vector<std::string>& regionsIncluded)
{
    if (filename.empty())
    {
        CARBON_CRITICAL("Missing file {}. Check your database.", filename);
    }

    skinningModel.clear();
    regionsIncluded.clear();

    auto ModelData = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(filename);

    if (!ModelData)
    {
        return false;
    }

    ModelData->open();

    int readNumOfRegions = 0;
    if (!io::FromBinaryFile(ModelData.get(), readNumOfRegions))
    {
        return false;
    }

    bool success = true;
    for (int r = 0; r < readNumOfRegions; r++)
    {
        SkinningRegionData regionData;
        success &= io::FromBinaryFile(ModelData.get(), regionData.name);
        success &= io::FromBinaryFile(ModelData.get(), regionData.mean);
        success &= io::FromBinaryFile(ModelData.get(), regionData.modes);
        success &= io::FromBinaryFile(ModelData.get(), regionData.weights);
        success &= io::FromBinaryFile(ModelData.get(), regionData.combinedVertexMapping);
        success &= io::FromBinaryFile(ModelData.get(), regionData.jointsMapping);

        skinningModel[regionData.name] = regionData;
        regionsIncluded.push_back(regionData.name);
    }

    return success;
}

bool LoadGeneCodeBinary(const std::string& filename,
    std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>>& geneCodeMatrix,
    std::map<std::string,
        std::map<std::string,
            std::pair<int,
                int>>>& expressionRanges)
{
    expressionRanges.clear();
    if (filename.empty())
    {
        CARBON_CRITICAL("Missing file {}. Check your database.", filename);
    }

    auto ModelData = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(filename);

    if (!ModelData)
    {
        return false;
    }

    ModelData->open();

    int readNumOfRegions = 0;
    if (!io::FromBinaryFile(ModelData.get(), readNumOfRegions))
    {
        return false;
    }

    bool fileRead = true;
    for (int r = 0; r < readNumOfRegions; r++)
    {
        int readNumOfExpressions = 0;
        fileRead &= io::FromBinaryFile(ModelData.get(), readNumOfExpressions);

        std::string regionName;
        fileRead &= io::FromBinaryFile(ModelData.get(), regionName);
        fileRead &= io::FromBinaryFile(ModelData.get(), geneCodeMatrix[regionName].first);
        fileRead &= io::FromBinaryFile(ModelData.get(), geneCodeMatrix[regionName].second);
        for (int e = 0; e < readNumOfExpressions; e++)
        {
            std::string expressionName;
            fileRead &= io::FromBinaryFile(ModelData.get(), expressionName);
            Eigen::Vector2i range;
            fileRead &= io::FromBinaryFile(ModelData.get(), range);
            expressionRanges[regionName][expressionName] = std::pair<int, int>(range[0], range[1]);
        }
    }

    return fileRead;
}

struct ModelData::Private
{
    std::map<std::string, std::shared_ptr<IdentityBlendModel<float, -1>>> models;
    std::shared_ptr<IdentityBlendModel<float>> stabilizationModel;
    std::string neutralName;
    std::string skinningName;
    std::vector<std::string> expressionNames;
    std::string modelVersionIdentifier;
    std::vector<int> modelMeshIds;

    std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>> geneCodeMatrix;
    std::map<std::string, std::map<std::string, std::pair<int, int>>> geneCodeExprRanges;
    std::map<std::string, SkinningRegionData> skinningModel;
    std::vector<std::string> skinningRegions;

    bool correctiveModels = false;

    //! flag whether to cancel initialization
    bool cancelInitialization = false;

    bool initializationFirstPhaseCompleted = false;

    //! future for asynchronous initialization
    mutable TITAN_NAMESPACE::TaskFutures initializationFutures;
    mutable std::mutex mutex;

    std::shared_ptr<TITAN_NAMESPACE::TaskThreadPool> taskThreadPool = TITAN_NAMESPACE::TaskThreadPool::GlobalInstance(true);

    //! wait for initialization to finish i.e. all dnas have been loaded (can be slow)
    void WaitForInitialization() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        initializationFutures.Wait();
    }
};

ModelData::ModelData()
    : m(new Private)
{
}

ModelData::~ModelData()
{
    m->cancelInitialization = true;
    m->WaitForInitialization();
}

void ModelData::Set(const std::map<std::string, std::shared_ptr<IdentityBlendModel<float, -1>>>& models,
    const std::string& neutralName,
    const std::string& skinningName,
    const std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>>& geneCode,
    const std::map<std::string, std::map<std::string, std::pair<int, int>>>& geneCodeExprRange,
    const std::map<std::string, SkinningRegionData>& skinningModel,
    const std::shared_ptr<IdentityBlendModel<float>>& stabilizationModel)
{
    m->models = models;
    m->neutralName = neutralName;
    m->skinningName = skinningName;

    if (stabilizationModel)
    {
        m->stabilizationModel = stabilizationModel;
    }

    for (const auto& [name, model] : models)
    {
        m->expressionNames.push_back(name);
    }

    m->geneCodeExprRanges = geneCodeExprRange;
    m->geneCodeMatrix = geneCode;
    m->skinningModel = skinningModel;

    m->initializationFirstPhaseCompleted = true;
}

bool ModelData::Load(const RigCalibrationDatabaseDescription& pcaDatabaseModelHandler, bool loadBlendshapes,
                     bool buildSparseModelMatrix)
{
    std::vector<std::string> expressionNames = pcaDatabaseModelHandler.GetExpressionModelNames();

    m->modelVersionIdentifier = pcaDatabaseModelHandler.GetModelVersionIdentifer();
    m->correctiveModels = pcaDatabaseModelHandler.IsCorrectiveDatabase();
    m->modelMeshIds = pcaDatabaseModelHandler.GetModelMeshIds();

    std::lock_guard<std::mutex> lock(m->mutex);
    m->cancelInitialization = true;
    m->initializationFutures.Wait();

    if (pcaDatabaseModelHandler.GetIdentityModelName().empty())
    {
        CARBON_CRITICAL("Model Handler not initialized.");
    }
    LOG_INFO("RigCalibrationData::Load() started.");

    if (!pcaDatabaseModelHandler.GetGeneCodeMatrixFilePath().empty())
    {
        std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>> geneCodeMatrix;
        std::map<std::string, std::map<std::string, std::pair<int, int>>> geneCodeRanges;
        bool genecodeLoaded = LoadGeneCodeBinary(pcaDatabaseModelHandler.GetGeneCodeMatrixFilePath(), geneCodeMatrix, geneCodeRanges);
        if (genecodeLoaded)
        {
            m->geneCodeMatrix = geneCodeMatrix;
            m->geneCodeExprRanges = geneCodeRanges;
        }
        else
        {
            LOG_ERROR("GeneCode model {} failed to load", pcaDatabaseModelHandler.GetGeneCodeMatrixFilePath());
        }
    }

    m->neutralName = pcaDatabaseModelHandler.GetIdentityModelName();

    if (!pcaDatabaseModelHandler.GetSkinningModelName().empty())
    {
        std::map<std::string, SkinningRegionData> skinningModel;
        std::vector<std::string> skinningRegions;

        bool skinningLoaded = LoadSkinningModelBinary(pcaDatabaseModelHandler.GetSkinningModelFilePath(), skinningModel, skinningRegions);
        if (skinningLoaded)
        {
            m->skinningName = pcaDatabaseModelHandler.GetSkinningModelName();
            m->skinningModel = skinningModel;
            m->skinningRegions = skinningRegions;
        }
        else
        {
            LOG_ERROR("Skinning model {} failed to load", pcaDatabaseModelHandler.GetSkinningModelFilePath());
        }
    }

    if (!pcaDatabaseModelHandler.GetStabilizationModelFilePath().empty())
    {
        m->stabilizationModel = std::make_shared<IdentityBlendModel<float>>();
        m->stabilizationModel->LoadModelBinary(pcaDatabaseModelHandler.GetStabilizationModelFilePath());
    }

    const int expressionModelsCount = (int)expressionNames.size();
    m->expressionNames.resize(expressionModelsCount);

    for (int i = 0; i < expressionModelsCount; ++i)
    {
        const std::string modelName = expressionNames[i];
        m->expressionNames[i] = modelName;
        m->models[modelName] = std::make_shared<IdentityBlendModel<float, -1>>();
    }

    m->initializationFirstPhaseCompleted = true;
    m->cancelInitialization = false;

    // load all dna data asynchronously
    for (int i = 0; i < expressionModelsCount; ++i)
    {
        const std::string modelPath = pcaDatabaseModelHandler.GetExpressionModelPath(i);
        const std::string modelName = m->expressionNames[i];

        if (m->models[modelName] == nullptr)
        {
            CARBON_CRITICAL("Allocation failed for model {}", modelName);
        }

        m->models[modelName]->SetBuildSparseMatrix(buildSparseModelMatrix);

        m->initializationFutures.Add(m->taskThreadPool->AddTask(
            [&, modelName, modelPath]()
            {
                if (m->cancelInitialization)
                    return;

                if (m->models[modelName] == nullptr)
                {
                    CARBON_CRITICAL("Allocation failed for model {}", modelName);
                }
                if (!m->models[modelName]->LoadModelBinary(modelPath))
                {
                    CARBON_CRITICAL("Failed to load file {}", modelPath);
                }
            }));
    }

    m->initializationFutures.Wait();
    LOG_INFO("All {} expression models loaded from disk.", expressionModelsCount);

    // Symmetric model reconstruction: load archetype + symmetry data, reconstruct dropped-side regions
    const bool isSymmetric = pcaDatabaseModelHandler.IsSymmetricModels();
    LOG_INFO("isSymmetric = {}", isSymmetric);
    std::vector<int> symJointIndices;
    int numJointsForSym = 0;
    std::vector<std::string> symBsMeshNames;
    std::vector<int> symBsMeshVertexCounts;
    std::vector<int> symBsMeshOffsets;
    std::map<std::string, std::vector<int>> symMeshVertexMap;
    std::shared_ptr<const RigGeometry<float>> symRigGeo;

    if (isSymmetric)
    {
        const auto& symConfig = pcaDatabaseModelHandler.GetSymmetricConfig();
        LOG_INFO("Symmetric models detected. Loading archetype for reconstruction...");

        Rig<float> archetypeRig;
        auto archetypeStream = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(pcaDatabaseModelHandler.GetArchetypeDnaFilePath(/*withoutRbf=*/false));
        pma::ScopedPtr<dna::BinaryStreamReader> archetypeReader;
        if (archetypeStream)
        {
            archetypeReader = pma::makeScoped<dna::BinaryStreamReader>(archetypeStream.get(), dna::DataLayer::All);
            archetypeReader->read();
            if (!dna::Status::isOk())
            {
                CARBON_CRITICAL("Failed to read archetype dna {} for symmetry reconstruction: {}",
                                pcaDatabaseModelHandler.GetArchetypeDnaFilePath(false), dna::Status::get().message);
            }
        }
        if (!archetypeReader || !archetypeRig.LoadRig(archetypeReader.get(), /*withJointScaling=*/true))
        {
            CARBON_CRITICAL("Failed to load archetype rig for symmetry reconstruction: {}",
                            pcaDatabaseModelHandler.GetArchetypeDnaFilePath(false));
        }
        symRigGeo = archetypeRig.GetRigGeometry();
        const auto& jointRig = symRigGeo->GetJointRig();
        symJointIndices = jointRig.GetSymmetricJointIndices();
        numJointsForSym = jointRig.NumJoints();
        LOG_INFO("Joint symmetry map loaded: {} joints", numJointsForSym);

        if (loadBlendshapes && !symConfig.meshSymmetryFile.empty())
        {
            const auto& bsMeshIndices = symRigGeo->GetBlendshapeMeshIndices();
            int offset = 0;
            for (const int meshIdx : bsMeshIndices)
            {
                const std::string& meshName = symRigGeo->GetMeshName(meshIdx);
                const int numVerts = symRigGeo->GetMesh(meshName).NumVertices();
                symBsMeshNames.push_back(meshName);
                symBsMeshVertexCounts.push_back(numVerts);
                symBsMeshOffsets.push_back(offset);
                offset += numVerts;
            }

            LOG_INFO("Loading mesh vertex symmetries from: {}", symConfig.meshSymmetryFile);
            const auto meshSymJson = ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(symConfig.meshSymmetryFile));
            for (const auto& [key, value] : meshSymJson.Map())
            {
                symMeshVertexMap[key] = value.Get<std::vector<int>>();
            }

            // Validate mesh symmetry data
            for (int mi = 0; mi < (int)symBsMeshNames.size(); ++mi)
            {
                const auto it = symMeshVertexMap.find(symBsMeshNames[mi]);
                if (it == symMeshVertexMap.end())
                {
                    CARBON_CRITICAL("BS mesh '{}' not found in mesh_symmetry.json", symBsMeshNames[mi]);
                }
                if ((int)it->second.size() != symBsMeshVertexCounts[mi])
                {
                    CARBON_CRITICAL("Symmetry map size mismatch for mesh '{}': map has {} entries, mesh has {} vertices",
                                    symBsMeshNames[mi], it->second.size(), symBsMeshVertexCounts[mi]);
                }
                // each vertex maps to its mirrored vertex in the symmetric mesh: the mesh itself, or its partner for
                // cross-symmetric meshes (e.g. the left and right eye), whose offset the reconstruction adds
                const std::string symMeshName = symRigGeo->GetSymmetricMeshName(symBsMeshNames[mi]);
                const auto partnerIt = std::find(symBsMeshNames.begin(), symBsMeshNames.end(), symMeshName);
                if (partnerIt == symBsMeshNames.end())
                {
                    CARBON_CRITICAL("Cross-symmetric mesh '{}' (partner of '{}') not found in BS mesh list", symMeshName,
                                    symBsMeshNames[mi]);
                }
                const int symMeshVertexCount = symBsMeshVertexCounts[size_t(partnerIt - symBsMeshNames.begin())];
                for (const int symmetricVertex : it->second)
                {
                    if ((symmetricVertex < 0) || (symmetricVertex >= symMeshVertexCount))
                    {
                        CARBON_CRITICAL("Symmetry map of mesh '{}' maps to vertex {}, but its symmetric mesh '{}' has {} vertices",
                                        symBsMeshNames[mi], symmetricVertex, symMeshName, symMeshVertexCount);
                    }
                }
            }
        }

        // Reconstruct dropped-side joint regions for all loaded expression models
        LOG_INFO("Reconstructing dropped-side joint regions...");
        for (int i = 0; i < expressionModelsCount; ++i)
        {
            const std::string modelName = m->expressionNames[i];
            ReconstructDroppedJointRegions(m->models[modelName], symConfig, symJointIndices, numJointsForSym,
                                             buildSparseModelMatrix);
        }
        LOG_INFO("Joint region reconstruction complete.");
    }

    if (loadBlendshapes)
    {
        // The description carries no joints-only marker, so a blendshape path is derived for every
        // expression whether or not the database ships one. Without this the per-file failures are
        // raised from worker threads, one for each expression, burying the cause.
        int expectedBlendshapeModels = 0;
        int missingBlendshapeModels = 0;
        std::string firstMissingBlendshapeModel;
        for (int i = 0; i < expressionModelsCount; ++i)
        {
            const std::string modelPath = pcaDatabaseModelHandler.GetExpressionBlendshapeModelPath(i);
            if (modelPath.empty())
            {
                continue;
            }
            ++expectedBlendshapeModels;
            // through the resource loader, as the models are loaded (they may be resources of a host, e.g. in a UE pak)
            if (!FMetaHumanFileResourceLoader::ResourceExists(modelPath))
            {
                ++missingBlendshapeModels;
                if (firstMissingBlendshapeModel.empty())
                {
                    firstMissingBlendshapeModel = modelPath;
                }
            }
        }

        if ((expectedBlendshapeModels > 0) && (missingBlendshapeModels == expectedBlendshapeModels))
        {
            CARBON_CRITICAL("This database ships no blendshape models: none of the {} expected \"{}\" files exist, "
                            "starting with {}. It is a joints-only database and must be loaded as one - run with "
                            "blendshapes disabled (AutoriggingCmdApp: --with_blendshapes=false). Refinement is a "
                            "separate setting and still works.",
                            expectedBlendshapeModels,
                            pcaDatabaseModelHandler.GetBlendshapeModelSuffix(),
                            firstMissingBlendshapeModel);
        }

        if (missingBlendshapeModels > 0)
        {
            CARBON_CRITICAL("This database is missing {} of its {} blendshape models, starting with {}. A partial set "
                            "cannot be loaded: every expression must have one, or the database must be loaded as "
                            "joints-only.",
                            missingBlendshapeModels,
                            expectedBlendshapeModels,
                            firstMissingBlendshapeModel);
        }

        const auto* symConfigPtr = (isSymmetric && !symMeshVertexMap.empty())
            ? &pcaDatabaseModelHandler.GetSymmetricConfig()
            : nullptr;

        for (int i = 0; i < expressionModelsCount; ++i)
        {
            const std::string modelName = m->expressionNames[i];
            const std::string modelPath = pcaDatabaseModelHandler.GetExpressionBlendshapeModelPath(i);
            if (!modelPath.empty())
            {
                m->initializationFutures.Add(m->taskThreadPool->AddTask(
                    [&, modelName, modelPath, symConfigPtr, buildSparseModelMatrix]()
                    {
                        if (m->cancelInitialization)
                        {
                            return;
                        }
                        auto blendshapeModel = std::make_shared<IdentityBlendModel<float, -1>>();
                        blendshapeModel->SetBuildSparseMatrix(buildSparseModelMatrix);

                        if (!blendshapeModel->LoadModelBinary(modelPath))
                        {
                            CARBON_CRITICAL("Failed to load file {}", modelPath);
                        }

                        if (symConfigPtr != nullptr)
                        {
                            ReconstructDroppedBsRegions(blendshapeModel, *symConfigPtr,
                                                        symMeshVertexMap, symBsMeshNames,
                                                        symBsMeshVertexCounts, symBsMeshOffsets,
                                                        *symRigGeo, buildSparseModelMatrix);
                        }

                        // The combined model replaces the joints-only one in m->models[modelName].
                        m->models[modelName] = ConcatenateModels(m->models[modelName], blendshapeModel,
                                                                 buildSparseModelMatrix);
                    }));
            }
        }
    }

    m->initializationFutures.Wait();

    // check if region count is the same between expressions
    for (int i = 1; i < expressionModelsCount; ++i)
    {
        if (m->models[m->expressionNames[i]]->NumRegions() != m->models[m->expressionNames[0]]->NumRegions())
        {
            CARBON_CRITICAL("Expression \"{}\" has different number of regions: {} vs {}",
                m->expressionNames[i],
                m->models[m->expressionNames[i]]->NumRegions(),
                m->models[m->expressionNames[0]]->NumRegions());
        }
    }

    LOG_INFO("RigCalibrationData::Load() finished.");
    return true;
}

int ModelData::NumModels() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return (int)m->models.size();
}

const std::shared_ptr<IdentityBlendModel<float, -1>> ModelData::GetModel(const std::string& modelName) const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }

    if (modelName != m->neutralName)
    {
        m->WaitForInitialization();
    }

    auto result = m->models.find(modelName);
    if (result != m->models.end())
    {
        return result->second;
    }
    else
    {
        return nullptr;
    }
}

const std::string& ModelData::GetNeutralName() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->neutralName;
}

const std::string& ModelData::GetSkinningName() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->skinningName;
}

const std::vector<int>& ModelData::GetModelMeshIds() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->modelMeshIds;
}

const std::string& ModelData::GetModelVersionIdentifier() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->modelVersionIdentifier;
}

const std::vector<std::string>& ModelData::GetModelNames() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->expressionNames;
}

const std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>>& ModelData::GetRegionGeneCodeMatrices() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->geneCodeMatrix;
}

const std::map<std::string, std::map<std::string, std::pair<int, int>>>& ModelData::GetRegionGeneCodeExprRanges() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->geneCodeExprRanges;
}

const std::map<std::string, SkinningRegionData>& ModelData::GetSkinningModel() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->skinningModel;
}

SkinningRegionData ModelData::GetRegionSkinningModel(const std::string& region) const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }

    auto it = m->skinningModel.find(region);
    if (it != m->skinningModel.end())
    {
        return it->second;
    }

    return {};
}

const std::vector<std::string>& ModelData::GetSkinningModelRegions() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->skinningRegions;
}

const std::shared_ptr<IdentityBlendModel<float>>& ModelData::GetStabilizationModel() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }

    return m->stabilizationModel;
}

bool ModelData::IsCorrectiveDatabase() const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    return m->correctiveModels;
}

std::vector<std::pair<Eigen::VectorXf, Eigen::MatrixXf>> ModelData::GetExpressionGeneCodeModes(const std::string expressionName) const
{
    if (!m->initializationFirstPhaseCompleted)
    {
        CARBON_CRITICAL("RigCalibrationData not initialized");
    }
    auto geneCodeMatrices = GetRegionGeneCodeMatrices();
    auto geneCodeRanges = GetRegionGeneCodeExprRanges();

    const auto& neutralModel = m->models.at(m->neutralName);

    int numRegions = (int)geneCodeMatrices.size();

    std::vector<std::pair<Eigen::VectorXf, Eigen::MatrixXf>> perRegionMeansAndModes;

    for (int r = 0; r < numRegions; ++r)
    {
        const auto& regionName = neutralModel->RegionName(r);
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

        const auto& expressionRangesForRegion = expressionRegionRangeIt->second;
        const auto expressionRangeForRegionIt = expressionRangesForRegion.find(expressionName);
        if (expressionRangeForRegionIt == expressionRangesForRegion.end())
        {
            CARBON_CRITICAL("No model {} for region.", expressionName);
        }

        const auto [start, end] = expressionRangeForRegionIt->second;
        const auto& [regionMean, regionModes] = regionGeneCodeMatrixIt->second;

        // extract modes and mean from gene code that corresponds to the expressions
        const int numRows = end - start;
        const int numCols = (int)regionModes.rows();
        Eigen::MatrixXf expressionModes = Eigen::MatrixXf::Zero(numRows, numCols);
        Eigen::VectorXf expressionMean = Eigen::VectorXf::Zero(numRows);

        for (int j = start, rowIter = 0; j < end; ++j, ++rowIter)
        {
            expressionModes.row(rowIter) = regionModes.col(j);
            expressionMean[rowIter] = regionMean[j];
        }

        perRegionMeansAndModes.push_back({ expressionMean, expressionModes });
    }

    return perRegionMeansAndModes;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
