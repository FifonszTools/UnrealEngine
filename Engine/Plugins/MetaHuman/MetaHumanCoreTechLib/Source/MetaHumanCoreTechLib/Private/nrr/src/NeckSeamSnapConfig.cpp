// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nrr/NeckSeamSnapConfig.h>
#include <carbon/io/Utils.h>
#include <carbon/utils/StringReplace.h>
#include <nrr/VertexWeights.h>
#include <filesystem>
#include <set>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
bool NeckSeamSnapConfig<T>::Init(const std::string neckSeamPath, const RigGeometry<T>& rigGeometry)
{
    m_neckBodySnapConfig.clear();
    try
    {  
        JsonElement json = TITAN_NAMESPACE::ReadJson(ReadFile(neckSeamPath));

        // the first lod of every mesh: a mesh shared by lods is updated, and so configured, at its first lod
        std::vector<int> firstLods(size_t(rigGeometry.NumMeshes()), -1);
        for (int lod = 0; lod < rigGeometry.NumLODs(); ++lod)
        {
            for (int meshIndex : rigGeometry.GetMeshIndicesForLOD(lod))
            {
                if (firstLods[size_t(meshIndex)] < 0)
                {
                    firstLods[size_t(meshIndex)] = lod;
                }
            }
        }
        // the meshes of lod with neck seam data whose first lod is lod, or also the lod before it for a mesh that has no
        // config yet
        auto seamMeshesFirstAt = [this, &rigGeometry, &json, &firstLods](int lod, bool bOrBeforeUnconfigured) {
            std::vector<int> meshIndices;
            for (int meshIndex : rigGeometry.GetMeshIndicesForLOD(lod))
            {
                const std::string meshName = rigGeometry.GetMeshName(meshIndex);
                const int firstLod = firstLods[size_t(meshIndex)];
                const bool bFirstHere = (firstLod == lod) ||
                                        (bOrBeforeUnconfigured && (firstLod == lod - 1) && (m_neckBodySnapConfig.find(meshName) == m_neckBodySnapConfig.end()));
                if (bFirstHere && json.Contains(meshName))
                {
                    meshIndices.push_back(meshIndex);
                }
            }
            return meshIndices;
        };

        // body lods match every second face lod with the body mesh vertices starting with the corresponding face vertices:
        // an even lod's mesh takes the seam as it is, and the odd lod above it maps that seam onto its own mesh. A mesh first
        // used at an odd lod that the lod below does not map (no seam mesh there, or seams of different sizes) takes its
        // own seam at the even lod that shares it, so the update finds a config where it can run
        for (int lod = 0; lod < rigGeometry.NumLODs(); lod += 2)
        {
            const int bodyLod = lod / 2;
            const std::vector<int> nextMeshIndices = (lod + 1 < rigGeometry.NumLODs()) ? seamMeshesFirstAt(lod + 1, false) : std::vector<int>();
            for (int meshIndex : seamMeshesFirstAt(lod, true))
            {
                const std::string meshName = rigGeometry.GetMeshName(meshIndex);
                VertexWeights<T> weights;
                weights.Load(json[meshName], "neck_seam", rigGeometry.GetMesh(meshIndex).NumVertices());

                SnapConfig<T> snapConfig;
                snapConfig.sourceMesh = std::to_string(bodyLod);
                snapConfig.sourceVertexIndices = weights.NonzeroVertices();
                snapConfig.targetVertexIndices = weights.NonzeroVertices();
                m_neckBodySnapConfig[meshName] = { bodyLod, snapConfig };

                // the next lod's mesh: the only one with seam data first used there, or, among several, the one named like
                // this one with the next lod (head_lod<n>_mesh to head_lod<n+1>_mesh)
                int nextMeshIndex = -1;
                if (nextMeshIndices.size() == 1)
                {
                    nextMeshIndex = nextMeshIndices.front();
                }
                else
                {
                    const std::string lodName = "lod" + std::to_string(lod);
                    if (meshName.find(lodName) != std::string::npos)
                    {
                        const std::string nextName = ReplaceSubstring(meshName, lodName, "lod" + std::to_string(lod + 1));
                        for (int candidate : nextMeshIndices)
                        {
                            if (rigGeometry.GetMeshName(candidate) == nextName)
                            {
                                nextMeshIndex = candidate;
                            }
                        }
                    }
                }
                if (nextMeshIndex >= 0)
                {
                    const std::string nextMeshName = rigGeometry.GetMeshName(nextMeshIndex);
                    VertexWeights<T> nextWeights;
                    nextWeights.Load(json[nextMeshName], "neck_seam", rigGeometry.GetMesh(nextMeshIndex).NumVertices());
                    if (nextWeights.NonzeroVertices().size() == weights.NonzeroVertices().size())
                    {
                        SnapConfig<T> nextSnapConfig = snapConfig;
                        const Mesh<T>& mesh = rigGeometry.GetMesh(meshIndex);
                        const Mesh<T>& nextMesh = rigGeometry.GetMesh(nextMeshIndex);
                        nextSnapConfig.targetVertexIndices.clear();
                        for (int idx = 0; idx < (int)snapConfig.targetVertexIndices.size(); ++idx)
                        {
                            Eigen::Vector<T, 3> vertex = mesh.Vertices().col(snapConfig.targetVertexIndices[idx]);
                            int bestvID = nextWeights.NonzeroVertices().front();
                            for (int nextvID : nextWeights.NonzeroVertices())
                            {
                                if ((nextMesh.Vertices().col(nextvID) - vertex).squaredNorm() <= (nextMesh.Vertices().col(bestvID) - vertex).squaredNorm())
                                {
                                    bestvID = nextvID;
                                }
                            }
                            nextSnapConfig.targetVertexIndices.push_back(bestvID);
                        }
                        m_neckBodySnapConfig[nextMeshName] = { bodyLod, nextSnapConfig };
                    }
                }
            }
        }
    }
    catch (const std::exception& e)
    {
        LOG_ERROR("Failed to parse neck seam snap config with error: {}", e.what());
        return false;
    }
    return true;
}

template <class T>
bool NeckSeamSnapConfig<T>::IsValidForCombinedBodyAndFaceRigs(const RigGeometry<T>& combinedBodyRigGeometry, const RigGeometry<T>& faceRigGeometry) const
{
    std::vector<std::string> headMeshNames(faceRigGeometry.NumLODs());
    for (int lod = 0; lod < faceRigGeometry.NumLODs(); ++lod)
    {
        headMeshNames[size_t(lod)] = faceRigGeometry.HeadMeshName(lod);
    }
    
    if (m_neckBodySnapConfig.size() != headMeshNames.size())
    {
        return false;
    }

    for (const auto & name : headMeshNames)
    {
        if (faceRigGeometry.GetMeshIndex(name) == -1)
        {
            return false;
        }
    }

    // check all lods of body are covered and that each snap config is valid
    std::set<int> lods;
    for (const auto& pair : m_neckBodySnapConfig)
    {
        lods.insert(pair.second.first);
        if (!pair.second.second.IsValid(combinedBodyRigGeometry.GetMesh(pair.second.first).Vertices(), faceRigGeometry.GetMesh(pair.first).Vertices()))
        {
            return false;
        }
    }

    if (*lods.begin() != 0 || *lods.rbegin() != combinedBodyRigGeometry.NumLODs() - 1 || int(lods.size()) != combinedBodyRigGeometry.NumLODs())
    {
        return false;
    }

    return true;
}


template <class T>
bool NeckSeamSnapConfig<T>::ReadJson(const JsonElement& json)
{
    const auto& snapConfigsMapJson = json.Object();

    m_neckBodySnapConfig.clear();

    for (const auto & lodMappingJson : snapConfigsMapJson)
    {
        std::pair<int, SnapConfig<T>> curMapping;

        if (lodMappingJson.second.IsObject())
        {
            if (lodMappingJson.second.Object().size() != 1)
            {
                LOG_ERROR("Failure parsing SnapConfig for head mesh {}, lod mapping should contain only one lod identifier per neck seam", lodMappingJson.first);
                return false;
            }
            else
            {
                // get first (and only) element of map
                for (const auto& pair : lodMappingJson.second.Object())
                {
                    if (pair.second.Contains("snap_config") && pair.second["snap_config"].IsObject())
                    {
                        bool bReadSnapConfig = curMapping.second.ReadJson(pair.second["snap_config"]);
                        if (!bReadSnapConfig)
                        {
                            LOG_ERROR("Failure parsing SnapConfig for head mesh {}, failed to parse SnapConfig", pair.first);
                            return false;
                        }

                        try
                        {
                            curMapping.first = std::stoi(pair.first);
                        }
                        catch (const std::invalid_argument&)
                        {
                            LOG_ERROR("Failure parsing SnapConfig for head mesh {}, body lod is not an integer", pair.first);
                            return false;
                        }
                    }
                    else
                    {
                        LOG_ERROR("Failure parsing SnapConfig for head mesh {}, snap_config field does not exist or is not an object", lodMappingJson.first);
                        return false;
                    }
                }
            }
        }
        else
        {
            LOG_ERROR("Failure parsing SnapConfig for head mesh {}", lodMappingJson.first);
            return false;
        }
        m_neckBodySnapConfig[lodMappingJson.first] = curMapping;
    }

    return true;
}

template <class T>
void NeckSeamSnapConfig<T>::WriteJson(JsonElement& json) const
{
    JsonElement snapConfigsMapJson(JsonElement::JsonType::Object);

    for (const auto & lodMapping : m_neckBodySnapConfig)
    {
        JsonElement curLodMappingJson(JsonElement::JsonType::Object);
        JsonElement snapConfigJson(JsonElement::JsonType::Object);
        lodMapping.second.second.WriteJson(snapConfigJson);
        curLodMappingJson.Insert(std::to_string(lodMapping.second.first), std::move(snapConfigJson));
        snapConfigsMapJson.Insert(lodMapping.first, std::move(curLodMappingJson));
    }

    json.Insert("neck_seam_snap_config", std::move(snapConfigsMapJson));
}


template <class T>
const std::map<std::string, std::pair<int, SnapConfig<T>>>& NeckSeamSnapConfig<T>::GetLodNeckSeamSnapConfigs() const
{
    return m_neckBodySnapConfig;
}


template class NeckSeamSnapConfig<float>;
template class NeckSeamSnapConfig<double>;


CARBON_NAMESPACE_END(TITAN_NAMESPACE)
