// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nrr/IdentityBlendModel.h>

#include <carbon/io/Utils.h>
#include <carbon/io/JsonIO.h>
#include "carbon/utils/StringUtils.h"
#include <carbon/utils/Timer.h>

#include <geo/Math.h>
#include <geo/Mesh.h>
#include <nls/serialization/TrioBinarySerialization.h>
#include <geo/EigenSerialization.h>
#include <Eigen/Cholesky>

#include <type_traits>

#include "resourceloader/MetaHumanResourceLoaderHub.h"
#include "resourceloader/MetaHumanFileResourceLoader.h"

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

static constexpr uint32_t IdentityBlendModelMagicNumber = 0x88770001;
// Version 2 adds an optional trailing joint channel block (numJoints, jointNames, jointRegionIndex,
// skinWeights). Version 1 models (all existing face/body .pbm) contain no such block; models without a
// joint channel are still written as version 1 so their bytes are unchanged.
static constexpr int32_t IdentityBlendModelVersion = 2;

template <class T, int D>
std::shared_ptr<IdentityBlendModel<T, D>> IdentityBlendModel<T, D>::Reduce(const std::vector<int>& vertexIds) const
{
    const int newModelDim = (int)vertexIds.size();
    const int numRegions = this->NumRegions();

    Eigen::Matrix<T, D, -1> newMean = Eigen::Matrix<T, D, -1>::Zero(m->numDimensions, newModelDim);
    std::vector<typename IdentityBlendModel<T, D>::RegionData> newRegionData(numRegions);

    for (int i = 0; i < newModelDim; ++i)
    {
        newMean.col(i) = this->Base().col(vertexIds[i]);
    }

    for (int r = 0; r < numRegions; ++r)
    {
        // modes from the input model. Size: m->numDimensions * numInputModelRegionVertices / numModes
        const auto& modes = this->RegionModes(r);
        // weights from the input model. Size: numInputModelRegionVertices
        const auto& weights = this->RegionWeights(r);
        // region vertex ids from the input model. Size: numInputModelRegionVertices
        const auto& regionVertexIds = this->RegionVertexIds(r);

        const int numRegionModes = int(modes.cols());

        std::vector<int> indicesInVerticesIds;
        indicesInVerticesIds.reserve(vertexIds.size());
        std::vector<int> indicesInRegionVertexIds;
        indicesInRegionVertexIds.reserve(vertexIds.size());

        Eigen::VectorXi globalToRegionVertexIdMap = Eigen::VectorXi::Constant(this->NumVertices(), -1);
        for (int i = 0; i < (int)regionVertexIds.size(); ++i)
        {
            globalToRegionVertexIdMap[regionVertexIds[i]] = i;
        }

        for (int globVtxIter = 0; globVtxIter < (int)vertexIds.size(); globVtxIter++)
        {
            int regVertexIdx = globalToRegionVertexIdMap[vertexIds[globVtxIter]];
            if (regVertexIdx >= 0)
            {
                indicesInVerticesIds.push_back(globVtxIter);
                indicesInRegionVertexIds.push_back(regVertexIdx);
            }
        }

        int newRegionSize;
        Eigen::VectorXi newRegionVtxIds;
        Eigen::VectorX<T> newWeights;
        Eigen::MatrixX<T> newRegionModes;

        if (indicesInVerticesIds.size() > 0)
        {
            newRegionSize = (int)indicesInVerticesIds.size();
            newRegionVtxIds = Eigen::VectorXi::Zero(newRegionSize);
            newWeights = Eigen::VectorX<T>::Zero(newRegionSize);
            newRegionModes = Eigen::MatrixX<T>::Zero(newRegionSize * m->numDimensions, numRegionModes);

            for (int i = 0; i < newRegionSize; ++i)
            {
                newRegionVtxIds[i] = indicesInVerticesIds[i];
                newWeights[i] = weights[indicesInRegionVertexIds[i]];

                for (int j = 0; j < m->numDimensions; ++j)
                {
                    newRegionModes.row(m->numDimensions * i + j) = modes.row(m->numDimensions * indicesInRegionVertexIds[i] + j);
                }
            }
        }
        else
        {
            newRegionSize = (int)0;
            newRegionVtxIds = Eigen::VectorXi::Zero(newRegionSize);
            newWeights = Eigen::VectorX<T>::Zero(newRegionSize);
            newRegionModes = Eigen::MatrixX<T>::Zero(newRegionSize * m->numDimensions, numRegionModes);
        }

        typename IdentityBlendModel<T, D>::RegionData reducedRegion;
        reducedRegion.modeNames = this->ModeNames(r);
        reducedRegion.regionName = this->RegionName(r);
        reducedRegion.modes = std::move(newRegionModes);
        reducedRegion.vertexIDs = std::move(newRegionVtxIds);
        reducedRegion.weights = std::move(newWeights);
        newRegionData[r] = std::move(reducedRegion);
    }
    auto outputModel = std::make_shared<IdentityBlendModel<T, D>>();
    outputModel->SetModel(std::move(newMean), std::move(newRegionData));
    return outputModel;
}

template <class T, int D>
struct IdentityBlendModel<T, D>::Private
{
    Eigen::Matrix<T, D, -1> base;
    std::vector<RegionData> regionsData;
    SparseMatrixConstPtr<T> identityBlendModelMatrix;
    std::vector<std::pair<int, int>> regionRanges;
    int numDimensions;

    // optional joint channel (body/unified models only; jointRegionIndex == -1 means none)
    int numJoints = 0;
    std::vector<std::string> jointNames;
    int jointRegionIndex = -1;
    Eigen::SparseMatrix<T> skinWeights; //!< mesh x joints skinning operator (column-major)

    bool buildSparseMatrix = true;
};


template <class T, int D>
IdentityBlendModel<T, D>::IdentityBlendModel()
    : m(std::make_unique<Private>())
{}

template <class T, int D> IdentityBlendModel<T, D>::~IdentityBlendModel() = default;
template <class T, int D> IdentityBlendModel<T, D>::IdentityBlendModel(IdentityBlendModel&&) = default;
template <class T, int D>
IdentityBlendModel<T, D>& IdentityBlendModel<T, D>::operator=(IdentityBlendModel&&) = default;

template <class T, int D>
void IdentityBlendModel<T, D>::SetModel(Eigen::Matrix<T, D, -1>&& mean, std::vector<RegionData>&& regionsData,
                                         bool buildSparseMatrix)
{
    m->base = std::move(mean);
    m->regionsData = std::move(regionsData);
    m->numDimensions = (int)m->base.rows();
    m->buildSparseMatrix = buildSparseMatrix;
    if (buildSparseMatrix)
    {
        UpdateBlendModelMatrix();
    }
    else
    {
        // Build regionRanges even without the sparse matrix, since they are
        // needed by RegionRanges() and the per-region Evaluate fallback.
        std::vector<std::pair<int, int>> regionRanges;
        int totalModes = 0;
        for (auto& regionData : m->regionsData)
        {
            const int numRegionModes = int(regionData.modes.cols());
            regionRanges.push_back({ totalModes, totalModes + numRegionModes });
            totalModes += numRegionModes;

            if (int(regionData.modeNames.size()) != numRegionModes)
            {
                regionData.modeNames.clear();
                for (int k = 0; k < numRegionModes; ++k)
                {
                    regionData.modeNames.push_back("mode " + std::to_string(k));
                }
            }
        }
        m->regionRanges = std::move(regionRanges);
    }
}

template <class T, int D>
void IdentityBlendModel<T, D>::SetBuildSparseMatrix(bool build)
{
    m->buildSparseMatrix = build;
}

template <class T, int D>
void IdentityBlendModel<T, D>::TruncateModes(int maxModesPerRegion)
{
    if (maxModesPerRegion <= 0) { return; }
    bool changed = false;
    for (auto& region : m->regionsData)
    {
        const int n = (int)region.modes.cols();
        if (n <= maxModesPerRegion) { continue; }
        region.modes = region.modes.leftCols(maxModesPerRegion).eval();   // keep the leading (highest-variance) modes
        if ((int)region.modeNames.size() > maxModesPerRegion) { region.modeNames.resize(maxModesPerRegion); }
        changed = true;
    }
    if (changed) { UpdateBlendModelMatrix(); }
}

template <class T, int D>
void IdentityBlendModel<T, D>::UpdateBlendModelMatrix()
{
    const int numVertices = int(m->base.cols());

    std::vector<std::pair<int, int>> regionRanges;
    int totalModes = 0;

    Eigen::VectorXi entriesPerVertex = Eigen::VectorXi::Zero(numVertices);
    for (auto& regionData : m->regionsData)
    {
        const int numRegionModes = int(regionData.modes.cols());
        totalModes += numRegionModes;
        for (int i = 0; i < int(regionData.vertexIDs.size()); i++)
        {
            const int vID = regionData.vertexIDs[i];
            entriesPerVertex[vID] += numRegionModes;
        }
    }

    SparseMatrixPtr<T> identityBlendModelMatrix = std::make_shared<SparseMatrix<T>>(m->numDimensions * numVertices, totalModes);
    identityBlendModelMatrix->resizeNonZeros(entriesPerVertex.sum() * m->numDimensions);

    int* rowIndices = identityBlendModelMatrix->outerIndexPtr();
    int* colIndices = identityBlendModelMatrix->innerIndexPtr();
    T* values = identityBlendModelMatrix->valuePtr();
    Eigen::VectorXi currentInnerIndex = Eigen::VectorXi::Zero(numVertices * m->numDimensions);
    {
        int total = 0;
        for (int vID = 0; vID < numVertices; ++vID)
        {
            for (int k = 0; k < m->numDimensions; ++k)
            {
                rowIndices[m->numDimensions * vID + k] = total;
                currentInnerIndex[m->numDimensions * vID + k] = total;
                total += entriesPerVertex[vID];
            }
        }
        rowIndices[m->numDimensions * numVertices] = total;
    }

    totalModes = 0;
    for (auto& regionData : m->regionsData)
    {
        const int numRegionModes = int(regionData.modes.cols());

        if (regionData.vertexIDs.size() != int(regionData.modes.rows()) / m->numDimensions)
        {
            CARBON_CRITICAL("vertex_ids and modes matrix for region {} do not match", regionData.regionName);
        }
        if (regionData.weights.size() != int(regionData.modes.rows()) / m->numDimensions)
        {
            CARBON_CRITICAL("weights and modes matrix for region {} do not match", regionData.regionName);
        }

        for (int i = 0; i < int(regionData.vertexIDs.size()); i++)
        {
            const int vID = regionData.vertexIDs[i];
            for (int j = 0; j < numRegionModes; j++)
            {
                for (int k = 0; k < m->numDimensions; k++)
                {
                    const int idx = m->numDimensions * vID + k;
                    values[currentInnerIndex[idx]] = regionData.weights[i] * regionData.modes(m->numDimensions * i + k, j);
                    colIndices[currentInnerIndex[idx]] = totalModes + j;
                    currentInnerIndex[idx]++;
                }
            }
        }

        regionRanges.push_back({ totalModes, totalModes + numRegionModes });
        totalModes += numRegionModes;

        // verify that we have names for each mode
        if (int(regionData.modeNames.size()) != numRegionModes)
        {
            regionData.modeNames.clear();
            for (int k = 0; k < numRegionModes; ++k)
            {
                regionData.modeNames.push_back("mode " + std::to_string(k));
            }
        }
    }

    m->regionRanges = std::move(regionRanges);
    m->identityBlendModelMatrix = identityBlendModelMatrix;
}

template <class T, int D>
void IdentityBlendModel<T, D>::LoadModelJson(const std::string& identityModelFile)
{
	LoadModelJson(FMetaHumanFileResourceLoader::GetJsonElementForFile(identityModelFile));
}

template <class T, int D>
bool IdentityBlendModel<T, D>::LoadModelBinary(const std::string& identityModelFile)
{
    try
    {
        auto ModelData = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(identityModelFile);

        if (!ModelData)
        {
            return false;
        }

        ModelData->open();
        bool success = true;
        int readNumOfRegions = 0;
        int32_t currVersion = -1;

        bool hasVersion = io::ReadAndCheckOrRevertFromBoundedIOStream(ModelData.get(), IdentityBlendModelMagicNumber);
        if (hasVersion)
        {
            success &= io::FromBinaryFile(ModelData.get(), currVersion);
            // Accept any known-or-older version, so v1 models keep loading after the version constant
            // was bumped to 2. Still reject anything below 1: the previous check was an equality test,
            // which rejected a zero or negative version, and loosening it to an upper bound alone
            // would let a corrupt header through into the field reads below.
            if ((currVersion < 1) || (currVersion > IdentityBlendModelVersion))
            {
                CARBON_CRITICAL("Version not supported {}", currVersion);
            }
        }
        if (!io::FromBinaryFile(ModelData.get(), readNumOfRegions))
        {
            CARBON_CRITICAL("Failed to read binary file {}", identityModelFile);
        }
        Eigen::Matrix<T, D, -1> mean;
        if (!io::FromBinaryFile(ModelData.get(), mean))
        {
            CARBON_CRITICAL("Failed to read binary file {}", identityModelFile);
        }
        std::vector<RegionData> regionsData(readNumOfRegions);
        for (int i = 0; i < readNumOfRegions; i++)
        {
            RegionData regionData;
            success &= io::FromBinaryFile(ModelData.get(), regionData.regionName);
            success &= io::FromBinaryFile(ModelData.get(), regionData.modes);
            success &= io::FromBinaryFile(ModelData.get(), regionData.vertexIDs);
            success &= io::FromBinaryFile(ModelData.get(), regionData.weights);
            if (currVersion >= 1)
            {
                io::FromBinaryFile(ModelData.get(), regionData.modeNames);
            }

            if (!success)
            {
                CARBON_CRITICAL("Failed to load {}", identityModelFile);
            }
            regionsData[i] = std::move(regionData);
        }

        // optional joint channel (version >= 2)
        int32_t jNumJoints = 0;
        std::vector<std::string> jJointNames;
        int32_t jJointRegionIndex = -1;
        Eigen::SparseMatrix<T> jSkinWeights;
        if (currVersion >= 2)
        {
            success &= io::FromBinaryFile(ModelData.get(), jNumJoints);
            success &= io::FromBinaryFile(ModelData.get(), jJointNames);
            success &= io::FromBinaryFile(ModelData.get(), jJointRegionIndex);
            success &= io::FromBinaryFile(ModelData.get(), jSkinWeights);
            if (!success)
            {
                CARBON_CRITICAL("Failed to load joint channel from {}", identityModelFile);
            }
        }

        SetModel(std::move(mean), std::move(regionsData), m->buildSparseMatrix);

        if (currVersion >= 2)
        {
            m->numJoints = jNumJoints;
            m->jointNames = std::move(jJointNames);
            m->jointRegionIndex = jJointRegionIndex;
            m->skinWeights = std::move(jSkinWeights);
        }
        else
        {
            // A version-1 file carries no joint channel. Reset rather than leave the previous one in
            // place: loading a v1 model into an instance that already held a v2 one would otherwise
            // leave HasJointChannel() and SkinWeights() describing the old model's joints while the
            // base and regions describe the new one.
            m->numJoints = 0;
            m->jointNames.clear();
            m->jointRegionIndex = -1;
            m->skinWeights.resize(0, 0);
        }

        return success;
    }
    catch (const std::exception&)
    {}

    return false;
}

template <class T, int D>
void IdentityBlendModel<T, D>::LoadModelJson(const TITAN_NAMESPACE::JsonElement& identityJson)
{
    Eigen::Matrix<T, D, -1> mean;
    io::FromJson(identityJson["mean"], mean);

    std::vector<RegionData> regionsData;
    const JsonElement& jRegions = identityJson["regions"];
    for (auto&& [regionName, regionJsonData] : jRegions.Map())
    {
        RegionData regionData;
        regionData.regionName = regionName;

        io::FromJson(regionJsonData["vertex_ids"], regionData.vertexIDs);
        io::FromJson(regionJsonData["weights"], regionData.weights);
        io::FromJson(regionJsonData["modes"], regionData.modes);

        if (regionJsonData.Contains("mode names") && regionJsonData["mode names"].IsArray())
        {
            regionData.modeNames = regionJsonData["mode names"].template Get<std::vector<std::string>>();
        }

        regionsData.emplace_back(std::move(regionData));
    }

    SetModel(std::move(mean), std::move(regionsData));
}

template <class T, int D>
void IdentityBlendModel<T, D>::SaveModelBinary(const std::string& filename) const
{
    FILE* pFile = OpenUtf8File(filename, "wb");
    if (pFile)
    {
        // only bump to the joint-channel format when a joint channel is present; otherwise write the
        // exact v1 byte layout so existing (face/body) models round-trip unchanged.
        const bool hasJoints = (m->jointRegionIndex >= 0);
        io::ToBinaryFile<uint32_t>(pFile, IdentityBlendModelMagicNumber);
        io::ToBinaryFile<int32_t>(pFile, hasJoints ? IdentityBlendModelVersion : int32_t(1));
        const int numOfRegions = (int)m->regionsData.size();
        io::ToBinaryFile<int>(pFile, numOfRegions);
        io::ToBinaryFile(pFile, m->base);

        for (const auto& regionData : m->regionsData)
        {
            io::ToBinaryFile(pFile, regionData.regionName);
            io::ToBinaryFile(pFile, regionData.modes);
            io::ToBinaryFile(pFile, regionData.vertexIDs);
            io::ToBinaryFile(pFile, regionData.weights);
            io::ToBinaryFile(pFile, regionData.modeNames);
        }

        if (hasJoints)
        {
            io::ToBinaryFile<int32_t>(pFile, (int32_t)m->numJoints);
            io::ToBinaryFile(pFile, m->jointNames);
            io::ToBinaryFile<int32_t>(pFile, (int32_t)m->jointRegionIndex);
            io::ToBinaryFile(pFile, m->skinWeights);
        }

        fclose(pFile);
    }
}

template <class T, int D>
TITAN_NAMESPACE::JsonElement IdentityBlendModel<T, D>::SaveModelJson() const
{
    using namespace TITAN_NAMESPACE;

    JsonElement regionsJson(JsonElement::JsonType::Object);

    for (const auto& regionData : m->regionsData)
    {
        JsonElement regionJson(JsonElement::JsonType::Object);
        regionJson.Insert("modes", io::ToJson(regionData.modes));
        regionJson.Insert("vertex_ids", io::ToJson(regionData.vertexIDs));
        regionJson.Insert("weights", io::ToJson(regionData.weights));
        regionJson.Insert("mode names", JsonElement(regionData.modeNames));
        regionsJson.Insert(regionData.regionName, std::move(regionJson));
    }

    JsonElement json(JsonElement::JsonType::Object);
    json.Insert("mean", io::ToJson(m->base));
    json.Insert("regions", std::move(regionsJson));

    return json;
}

template <class T, int D>
void IdentityBlendModel<T, D>::SaveModelJson(const std::string& identityModelFile) const
{
    TITAN_NAMESPACE::WriteFile(identityModelFile, TITAN_NAMESPACE::WriteJson(SaveModelJson(), -1));
}

template <class T, int D>
int IdentityBlendModel<T, D>::NumParameters() const
{
    if (m->identityBlendModelMatrix)
    {
        return int(m->identityBlendModelMatrix->cols());
    }
    if (!m->regionRanges.empty())
    {
        return m->regionRanges.back().second;
    }
    return 0;
}

template <class T, int D>
int IdentityBlendModel<T, D>::NumRegions() const
{
    return int(m->regionsData.size());
}

template <class T, int D>
int IdentityBlendModel<T, D>::NumVertices() const
{
    if (m->identityBlendModelMatrix)
    {
        return int(m->identityBlendModelMatrix->rows() / m->numDimensions);
    }
    return int(m->base.cols());
}

template <class T, int D>
Vector<T> IdentityBlendModel<T, D>::DefaultParameters() const
{
    return Vector<T>::Zero(NumParameters());
}

template <class T, int D>
const Eigen::Matrix<T, D, -1>& IdentityBlendModel<T, D>::Base() const
{
    return m->base;
}

template <class T, int D>
SparseMatrixConstPtr<T> IdentityBlendModel<T, D>::ModelMatrix() const
{
    // B26: the sparse model matrix is optional - LoadModelBinary() skips building it when
    // buildSparseMatrix is false, which saves roughly 60% of per-model memory and is how the
    // autorigging pipeline loads. The header documents that this function and Evaluate(DiffData)
    // require it and "will dereference a null pointer" otherwise, and nothing checked. The
    // invariant that no autorigging-path caller reaches here does hold today, but it was
    // maintained only by that comment. Failing loudly names the cause instead of crashing at
    // whatever dereferences the returned null.
    if (!m->identityBlendModelMatrix)
    {
        CARBON_CRITICAL("IdentityBlendModel::ModelMatrix: the sparse model matrix was not built. "
                        "Load the model with buildSparseMatrix = true, or use Evaluate(Vector), "
                        "which does not need it.");
    }
    return m->identityBlendModelMatrix;
}

template <class T, int D>
Eigen::Matrix<T, D, -1> IdentityBlendModel<T, D>::Evaluate(const Vector<T>& parameters) const
{
    Eigen::Matrix<T, D, -1> mat = m->base;

    if (m->identityBlendModelMatrix)
    {
        Eigen::Map<Eigen::VectorX<T>>(mat.data(), mat.size()) += *(m->identityBlendModelMatrix) * parameters;
        return mat;
    }

    // Memory-saving fallback: per-region dense multiply + weighted scatter.
    // Used when SetBuildSparseMatrix(false) was called before loading, so the
    // sparse matrix was never constructed. Produces identical results — the
    // sparse matrix is a pre-assembled version of the same per-region modes
    // with weights baked in.
    int modeOffset = 0;
    for (const auto& region : m->regionsData)
    {
        const int numModes = int(region.modes.cols());
        if (numModes == 0)
        {
            continue;
        }

        const auto regionParams = parameters.segment(modeOffset, numModes);
        const Eigen::VectorX<T> regionResult = region.modes * regionParams;

        for (int i = 0; i < int(region.vertexIDs.size()); ++i)
        {
            const int vID = region.vertexIDs[i];
            const T w = region.weights[i];
            for (int d = 0; d < m->numDimensions; ++d)
            {
                mat(d, vID) += w * regionResult[i * m->numDimensions + d];
            }
        }

        modeOffset += numModes;
    }
    return mat;
}

template <class T, int D>
DiffDataMatrix<T, D, -1> IdentityBlendModel<T, D>::Evaluate(const DiffData<T>& parameters) const
{
    if (parameters.Size() != NumParameters())
    {
        throw std::runtime_error("parameters have incorrect size");
    }

    // B26: see ModelMatrix() above. This overload needs the sparse model matrix for the Jacobian,
    // and a model loaded with buildSparseMatrix = false does not have one.
    if (!m->identityBlendModelMatrix)
    {
        CARBON_CRITICAL("IdentityBlendModel::Evaluate(DiffData): the sparse model matrix was not "
                        "built, so no Jacobian can be formed. Load the model with "
                        "buildSparseMatrix = true, or use the Evaluate(Vector) overload.");
    }

    Vector<T> mat =
        Eigen::Map<const Eigen::VectorX<T>>(m->base.data(),
                                            m->base.size()) + *(m->identityBlendModelMatrix) * parameters.Value();

    JacobianConstPtr<T> Jacobian;
    if (parameters.HasJacobian())
    {
        Jacobian = parameters.Jacobian().Premultiply(*m->identityBlendModelMatrix);
    }
    return DiffDataMatrix<T, D, -1>(m->numDimensions, NumVertices(), DiffData<T>(std::move(mat), Jacobian));
}

template <class T, int D>
DiffData<T> IdentityBlendModel<T, D>::EvaluateRegularization(const DiffData<T>& parameters) const
{
    if (parameters.Size() != NumParameters())
    {
        CARBON_CRITICAL("parameters have incorrect size");
    }

    // regularization is simply the L2 norm of the parameters, so we can just return the input
    return parameters.Clone();
}

template <class T, int D>
const std::string& IdentityBlendModel<T, D>::RegionName(int regionIndex) const
{
    return m->regionsData[regionIndex].regionName;
}

template <class T, int D>
const std::vector<std::string>& IdentityBlendModel<T, D>::ModeNames(int regionIndex) const
{
    return m->regionsData[regionIndex].modeNames;
}

template <class T, int D>
const Eigen::VectorXi& IdentityBlendModel<T, D>::RegionVertexIds(int regionIndex) const
{
    return m->regionsData[regionIndex].vertexIDs;
}

template <class T, int D>
const Eigen::VectorX<T>& IdentityBlendModel<T, D>::RegionWeights(int regionIndex) const
{
    return m->regionsData[regionIndex].weights;
}

template <class T, int D>
const Eigen::Matrix<T, -1, -1>& IdentityBlendModel<T, D>::RegionModes(int regionIndex) const
{
    return m->regionsData[regionIndex].modes;
}

template <class T, int D>
const std::vector<std::pair<int, int>>& IdentityBlendModel<T, D>::RegionRanges() const
{
    return m->regionRanges;
}

template <class T, int D>
void IdentityBlendModel<T, D>::SetJointChannel(int numJoints, std::vector<std::string> jointNames, int jointRegionIndex, Eigen::SparseMatrix<T> skinWeights)
{
    m->numJoints = numJoints;
    m->jointNames = std::move(jointNames);
    m->jointRegionIndex = jointRegionIndex;
    m->skinWeights = std::move(skinWeights);
}

template <class T, int D>
bool IdentityBlendModel<T, D>::HasJointChannel() const
{
    return m->jointRegionIndex >= 0 && m->skinWeights.nonZeros() > 0;
}

template <class T, int D>
int IdentityBlendModel<T, D>::NumJoints() const
{
    return m->numJoints;
}

template <class T, int D>
const std::vector<std::string>& IdentityBlendModel<T, D>::JointNames() const
{
    return m->jointNames;
}

template <class T, int D>
int IdentityBlendModel<T, D>::JointRegionIndex() const
{
    return m->jointRegionIndex;
}

template <class T, int D>
const Eigen::SparseMatrix<T>& IdentityBlendModel<T, D>::SkinWeights() const
{
    return m->skinWeights;
}

// explicitly instantiate the IdentityBlendModel classes
template class IdentityBlendModel<float, 3>;
template class IdentityBlendModel<double, 3>;
template class IdentityBlendModel<float, -1>;
template class IdentityBlendModel<double, -1>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
