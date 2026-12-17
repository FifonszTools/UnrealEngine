// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration_utils/RigCalibrationSettings.h>

#include <carbon/Common.h>
#include <carbon/io/JsonIO.h>
#include <carbon/io/NpyFileFormat.h>
#include <carbon/io/Utils.h>
#include <geo/ObjFileFormat.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>

#include <filesystem>

using namespace TITAN_NAMESPACE;

bool CheckExist(const std::string& key, const std::vector<std::string>& vec)
{
    const auto& it = std::find(vec.begin(), vec.end(), key);
    if (it != vec.end())
    {
        return true;
    }
    return false;
}

bool AutoriggingTargets::Load(const std::string& filename)
{
    try
    {
        const std::string filedata = ReadFile(filename);
        const JsonElement j = ReadJson(filedata);

        const std::string descriptionDirectory = std::filesystem::absolute(std::filesystem::path(filename)).parent_path().string();
        auto makeAbsolute = [&](const std::string& filename) {
                if (std::filesystem::path(filename).is_relative())
                {
                    return descriptionDirectory + "/" + filename;
                }
                else
                {
                    return filename;
                }
            };

        auto loadMeshes = [&](const std::map<std::string, std::string>& targetMeshesPath) {
            for (const auto& [key, value] : targetMeshesPath)
            {
                const std::string absPath = makeAbsolute(value);

                Mesh<float> mesh;
                ObjFileReader<float> objfr;
                if (!objfr.readObj(absPath, mesh))
                {
                    LOG_ERROR("Failed to load mesh on path {}", absPath);
                    return false;
                }
                m_targetMeshes[key] = mesh;
            }
            return true;
        };

        if (j.Contains("target"))
        {
            if (j["target"].Contains("meshes"))
            {
                const auto targetMeshesPath = j["target"]["meshes"].Get<std::map<std::string, std::string>>();
                loadMeshes(targetMeshesPath);

                if (j["target"].Contains("bind_pose"))
                {
                    Eigen::Matrix<float, 3, -1> bindPose;
                    const std::string bindPoseFilename = j["target"]["bind_pose"].Get<std::string>();
                    TITAN_NAMESPACE::npy::LoadMatrixFromNpy(makeAbsolute(bindPoseFilename), bindPose);

                    m_bindPose = std::make_shared<Eigen::Matrix<float, 3, -1>>(bindPose);
                }

                if (j["target"].Contains("hf_id"))
                {
                    int hfid = j["target"]["hf_id"].Get<int>();
                    m_highFrequencyId = hfid;
                }
                if (j["target"].Contains("scale"))
                {
                    float scale = j["target"]["scale"].Get<float>();
                    m_scale = scale;
                }
                if (j["target"].Contains("params"))
                {
                    Eigen::VectorXf params;
                    const std::string paramsFilename = j["target"]["params"].Get<std::string>();
                    TITAN_NAMESPACE::npy::LoadMatrixFromNpy(makeAbsolute(paramsFilename), params);

                    m_parameters = std::make_shared<Eigen::VectorX<float>>(params);
                }
                if (j["target"].Contains("export_rbf_layer"))
                {
                    m_rbfLayer = j["target"]["export_rbf_layer"].Boolean();
                }
                if (j["target"].Contains("model_version_identifier"))
                {
                    m_modelVersionIdentifier = j["target"]["model_version_identifier"].Get<std::string>();
                }
                else
                {
                    CARBON_CRITICAL("File does not contain model_version_identifier {}.", filename);
                    return false;
                }
            }
            else
            {
                const auto targetMeshesPath = j["target"].Get<std::map<std::string, std::string>>();
                loadMeshes(targetMeshesPath);
            }

        }
        else
        {
            LOG_ERROR("File does not contain target {}.", filename);
            return false;
        }
    }
    catch (const std::exception& e)
    {
        LOG_ERROR("failure to load autorigging targets {}: {}", filename, e.what());
        return false;
    }

    return true;
}

bool AutoriggingSettings::Load(const std::string& filename)
{
    try
    {

        // the directory, read as UTF-8 as the resource loader reads paths ("." for a bare file name: the resolver makes the
        // base absolute, and absolute("") throws with libstdc++)
        const std::filesystem::path settingsPath(reinterpret_cast<const char8_t*>(filename.c_str()));
        const std::u8string descriptionDirectoryUtf8 = settingsPath.has_parent_path() ? settingsPath.parent_path().u8string() : std::u8string(u8".");
        const std::string descriptionDirectory(descriptionDirectoryUtf8.begin(), descriptionDirectoryUtf8.end());
        // absolute names too, which a host loader may map (e.g. a plugin's logical Content path); the default resolver
        // keeps them as they are
        auto makeAbsolute = [&](const std::string& filename) {
                return FMetaHumanFileResourceLoader::GetResolvedPathForFile(descriptionDirectory, filename);
            };

        const std::string filedata = FMetaHumanFileResourceLoader::ReadTextFile(filename);
        const JsonElement j = ReadJson(filedata);

        if (j.Contains("driving_meshes"))
        {
            m_drivingMeshes = j["driving_meshes"].Get<std::vector<std::string>>();
        }
        if (j.Contains("inactive_joints"))
        {
            m_inactiveJoints = j["inactive_joints"].Get<std::vector<std::string>>();
        }
        if (j.Contains("lod_generation"))
        {
            m_lodGenerationPath = makeAbsolute(j["lod_generation"].Get<std::string>());
        }
        if (j.Contains("asset_generation"))
        {
            m_assetGenerationPath = makeAbsolute(j["asset_generation"].Get<std::string>());
        }
        if (j.Contains("surface_joints"))
        {
            m_surfaceJointsPath = makeAbsolute(j["surface_joints"].Get<std::string>());
        }
        if (j.Contains("volumetric_joints"))
        {
            m_volumetricJointsPath = makeAbsolute(j["volumetric_joints"].Get<std::string>());
        }
        if (j.Contains("raf"))
        {
            m_regionAffiliationFilePath = makeAbsolute(j["raf"].Get<std::string>());
        }
        if (j.Contains("max_influences_per_vertex"))
        {
            m_maxInfluencesPerVertex = j["max_influences_per_vertex"].Get<int>();
        }
        if (j.Contains("lod0_uv_projection_meshes"))
        {
            for (const auto& key : m_drivingMeshes)
            {
                if (j["lod0_uv_projection_meshes"].Contains(key))
                {
                    const auto& drivenMeshesArray = j["lod0_uv_projection_meshes"][key];
                    std::vector<std::string> drivenMeshesVector;
                    for (const auto& item : drivenMeshesArray.Array())
                    {
                        drivenMeshesVector.push_back(item.Get<std::string>());
                    }
                    m_projectionMeshes[key] = drivenMeshesVector;
                }
            }
        }

        if (j.Contains("delta_transfer_meshes"))
        {
            for (const auto& key : m_drivingMeshes)
            {
                if (j["delta_transfer_meshes"].Contains(key))
                {
                    const auto& drivenMeshesArray = j["delta_transfer_meshes"][key];
                    std::vector<std::string> drivenMeshesVector;
                    for (const auto& item : drivenMeshesArray.Array())
                    {
                        drivenMeshesVector.push_back(item.Get<std::string>());
                    }
                    m_deltaTransferMeshes[key] = drivenMeshesVector;
                }
            }
        }

        if (j.Contains("rigid_transform_meshes"))
        {
            for (const auto& key : m_drivingMeshes)
            {
                if (j["rigid_transform_meshes"].Contains(key))
                {
                    const auto& drivenMeshesArray = j["rigid_transform_meshes"][key];
                    std::vector<std::string> drivenMeshesVector;
                    for (const auto& item : drivenMeshesArray.Array())
                    {
                        drivenMeshesVector.push_back(item.Get<std::string>());
                    }
                    m_rigidTransformMeshes[key] = drivenMeshesVector;
                }
            }
        }

        if (j.Contains("complexity"))
        {
            const std::string complexityString = j["complexity"].Get<std::string>();
            if (complexityString == "dmt")
            {
                m_complexity = AutoriggingComplexity::DMT;
            }
            else if (complexityString == "gene_splicer")
            {
                m_complexity = AutoriggingComplexity::GENE_SPLICER;
            }
            else if (complexityString == "full")
            {
                m_complexity = AutoriggingComplexity::FULL;
            }
            else
            {
                LOG_ERROR("Unsupported autorig complexity \"{}\" in {}.", complexityString, filename);
                return false;
            }
        }
        else
        {
            LOG_ERROR("File {} does not contain complexity.", filename);
            return false;
        }

        if (j.Contains("driven_joints"))
        {
            for (const auto& key : m_drivingMeshes)
            {
                if (j["driven_joints"].Contains(key))
                {
                    const auto& drivenJointsArray = j["driven_joints"][key];
                    std::vector<std::string> drivenJointsVector;
                    for (const auto& item : drivenJointsArray.Array())
                    {
                        drivenJointsVector.push_back(item.Get<std::string>());
                    }
                    m_drivenJoints[key] = drivenJointsVector;
                }
            }
        }

        if (j.Contains("dependent_joints"))
        {
            for (auto& [baseJointName, depJointNames] : j["dependent_joints"].Map())
            {
                std::vector<std::string> depJointsVector;
                for (const auto& item : depJointNames.Array())
                {
                    depJointsVector.push_back(item.Get<std::string>());
                }
                m_dependentJoints[baseJointName] = depJointsVector;
            }
        }
        if (j.Contains("neck_exclusion_mask"))
        {
            m_neckExclusionMaskPath = makeAbsolute(j["neck_exclusion_mask"].String());
        }
        if (j.Contains("joints_to_optimize"))
        {
            for (auto& jointName : j["joints_to_optimize"].Array())
            {
                m_jointsToOptimize.push_back(jointName.Get<std::string>());
            }
        }

        if (j.Contains("driven_joints"))
        {
            if (m_complexity != AutoriggingComplexity::FULL)
            {
                LOG_WARNING("File contains morphed_joints but will be ignored since autorig complexity is not full.");
            }
        }
        else
        {
            if (m_complexity == AutoriggingComplexity::FULL)
            {
                LOG_ERROR("File does not contain morphed_joints which is required for full complexity autorigging.");
                return false;
            }
        }

        if (j.Contains("coordinates"))
        {
            const std::string coordinatesString = j["coordinates"].Get<std::string>();
            if (coordinatesString == "default")
            {
                m_coordinateSpace = AutoriggingResultCoordinates::DEFAULT;
            }
            else if (coordinatesString == "data")
            {
                m_coordinateSpace = AutoriggingResultCoordinates::DATA;
            }
            else if (coordinatesString == "data_with_fixed_body_joints")
            {
                m_coordinateSpace = AutoriggingResultCoordinates::DATA_WITH_FIXED_BODY_JOINTS;
            }
            else if (coordinatesString == "data_archetype_up")
            {
                m_coordinateSpace = AutoriggingResultCoordinates::DATA_ARCHETYPE_UP;
            }
            else
            {
                LOG_ERROR("Unsupported autorig coordinate space input.");
                return false;
            }
        }
        else
        {
            LOG_ERROR("File does not contain coordinate space input.");
            return false;
        }

        if (j.Contains("teeth_refinement_controls"))
        {
            // relative to the configuration, as the other files are; relative to the working directory as before when
            // only that exists
            const std::string configuredControlsFile = j["teeth_refinement_controls"].Get<std::string>();
            const std::string resolvedControlsFile = makeAbsolute(configuredControlsFile);
            const std::string controlsFile = (FMetaHumanFileResourceLoader::ResourceExists(resolvedControlsFile) || !FMetaHumanFileResourceLoader::ResourceExists(configuredControlsFile))
                ? resolvedControlsFile : configuredControlsFile;
            m_loadedTeethFittingControlsJson = FMetaHumanFileResourceLoader::ReadTextFile(controlsFile);
        }
    }
    catch (const std::exception& e)
    {
        LOG_ERROR("failure to load autorigging settings {}: {}", filename, e.what());
        return false;
    }

    return true;
}

#endif // TITAN_WITH_AUTORIGGING
