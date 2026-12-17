// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include <carbon/io/JsonIO.h>
#include <nrr/VertexWeights.h>
#include <geo/Mesh.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

enum class AutoriggingComplexity
{
    GENE_SPLICER,
    DMT,
    FULL
};

enum class AutoriggingResultCoordinates
{
    DEFAULT,
    DATA,
    DATA_WITH_FIXED_BODY_JOINTS,
    //! Like DATA, but the result keeps the up axis declared in the archetype DNA descriptor, and every joint keeps the
    //! archetype's orient: joint positions and expressions follow the fit, the joint orientations do not. Targets turned more
    //! than 5 degrees from the archetype are an error, as combinations of expressions would then move by millimetres
    DATA_ARCHETYPE_UP
};

class AutoriggingTargets
{
public:
    AutoriggingTargets() = default;

    bool Load(const std::string& filename);

    const std::map<std::string, Mesh<float>>& GetTargetMeshes() const { return m_targetMeshes; }

    const std::shared_ptr<Eigen::Matrix<float, 3, -1>>& GetBindPose() const { return m_bindPose; }

    const std::shared_ptr<Eigen::VectorX<float>>& GetParameters() const { return m_parameters; }

    const std::string& GetModelVersionIdentifier() const { return m_modelVersionIdentifier; }

    int GetHighFrequencyId() const { return m_highFrequencyId; }

    bool ApplyRbfLayer() const { return m_rbfLayer; }

    float GetTargetScale() const { return m_scale; }

private:
    std::map<std::string, Mesh<float>> m_targetMeshes;

    std::shared_ptr<Eigen::Matrix<float, 3, -1>> m_bindPose;

    std::shared_ptr<Eigen::VectorX<float>> m_parameters;

    std::string m_modelVersionIdentifier;

    int m_highFrequencyId = -1;

    bool m_rbfLayer = true;

    float m_scale = 1.0f;
};

class AutoriggingSettings
{
public:
    AutoriggingSettings() = default;

    bool Load(const std::string& filename);

    const std::string& NeckExclusionMaskPath() const { return m_neckExclusionMaskPath; }

    AutoriggingComplexity GetComplexity() const { return m_complexity; }

    AutoriggingResultCoordinates GetResultCoordinateSpace() const { return m_coordinateSpace; }

    float GetPrunningThreshold() const { return m_pruningThreshold; }

    bool GetWithoutBlendshapesFlag() const { return m_withoutBlendshapes; }

    bool GetSkipSpliceSkinWeights() const { return m_skipSpliceSkinWeights; }

    const std::string& GetLoadedTeethFittingControlsJson() const { return m_loadedTeethFittingControlsJson; }

    const std::vector<std::string>& GetDrivingMeshes() const { return m_drivingMeshes; }

    const std::vector<std::string>& GetJointsToOptimize() const { return m_jointsToOptimize; }

    const std::map<std::string, std::vector<std::string>>& GetProjectionMeshes() const { return m_projectionMeshes; }

    const std::map<std::string, std::vector<std::string>>& GetDeltaTransferMeshes() const { return m_deltaTransferMeshes; }

    const std::map<std::string, std::vector<std::string>>& GetRigidTransformMeshes() const { return m_rigidTransformMeshes; }

    const std::map<std::string, std::vector<std::string>>& GetDrivenJoints() const { return m_drivenJoints; }

    const std::map<std::string, std::vector<std::string>>& GetDependentJoints() const { return m_dependentJoints; }

    const std::vector<std::string>& GetInactiveJoints() const { return m_inactiveJoints; }

    int GetMaxInfluencesPerVertex() const { return m_maxInfluencesPerVertex; }

    const std::string& GetLodGenerationPath() const { return m_lodGenerationPath; }

    const std::string& GetAssetGenerationPath() const { return m_assetGenerationPath; }

    const std::string& GetSurfaceJointsConfigPath() const { return m_surfaceJointsPath; }

    const std::string& GetVolumetricJointsConfigPath() const { return m_volumetricJointsPath; }

    const std::string& GetRegionAffiliationFilePath() const { return m_regionAffiliationFilePath; }

private:
    AutoriggingComplexity m_complexity;
    AutoriggingResultCoordinates m_coordinateSpace;
    std::string m_neckExclusionMaskPath;
    std::string m_lodGenerationPath;
    std::string m_assetGenerationPath;
    std::string m_surfaceJointsPath;
    std::string m_volumetricJointsPath;
    std::string m_regionAffiliationFilePath;
    float m_pruningThreshold { 1e-4f };
    bool m_withoutBlendshapes { true };
    bool m_skipSpliceSkinWeights { false };
    int m_maxInfluencesPerVertex { -1 };
    std::string m_loadedTeethFittingControlsJson;
    std::map<std::string, std::vector<std::string>> m_drivenJoints;
    std::map<std::string, std::vector<std::string>> m_dependentJoints;
    std::vector<std::string> m_jointsToOptimize;
    std::vector<std::string> m_drivingMeshes;
    std::vector<std::string> m_inactiveJoints;
    std::map<std::string, std::vector<std::string>> m_projectionMeshes;
    std::map<std::string, std::vector<std::string>> m_deltaTransferMeshes;
    std::map<std::string, std::vector<std::string>> m_rigidTransformMeshes;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
