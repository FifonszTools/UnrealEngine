// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <rigcalibration/RigCalibrationDatabaseDescription.h>
#include <nrr/IdentityBlendModel.h>
#include <carbon/common/Pimpl.h>
#include <carbon/utils/TaskThreadPool.h>


#include <future>

#include <string>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

struct SkinningRegionData
{
    Eigen::VectorXf weights;
    Eigen::VectorXi combinedVertexMapping;
    Eigen::VectorXi jointsMapping;
    Eigen::MatrixXf mean;
    Eigen::SparseMatrix<float> modes;
    std::string name;
};

class ModelData
{
public:
    ModelData();
    ~ModelData();
    ModelData(ModelData&& other) = delete;
    ModelData(const ModelData& other) = delete;
    ModelData& operator=(ModelData&& other) = delete;
    ModelData& operator=(const ModelData& other) = delete;

    //! @param buildSparseModelMatrix  When false, expression models skip building
    //!   the internal sparse matrix, reducing per-model memory by ~60%. The simple
    //!   Evaluate(Vector) path uses a per-region dense fallback. The DiffData path
    //!   (used by fitting solvers) is not available without the sparse matrix.
    //!   Only set to false for pipelines that do not use DiffData evaluation on the
    //!   original loaded models (e.g. autorigging, where refinement builds its own
    //!   temporary models that do get the sparse matrix).
    bool Load(const RigCalibrationDatabaseDescription& modelHandler,
              bool loadBlendshapes = true,
              bool buildSparseModelMatrix = true);

    void Set(const std::map<std::string, std::shared_ptr<IdentityBlendModel<float, -1>>>& models,
        const std::string& neutralName,
        const std::string& skinningName,
        const std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>>& geneCode,
        const std::map<std::string, std::map<std::string, std::pair<int, int>>>& geneCodeExprRange,
        const std::map<std::string, SkinningRegionData>& skinningModel,
        const std::shared_ptr<IdentityBlendModel<float>>& stabilizationModel);

    int NumModels() const;

    const std::shared_ptr<IdentityBlendModel<float, -1>> GetModel(const std::string& modelName) const;

    const std::string& GetNeutralName() const;
    const std::string& GetSkinningName() const;
    const std::vector<std::string>& GetModelNames() const;
    const std::string& GetModelVersionIdentifier() const;

    //! The meshes the identity model covers, as declared by the database's "mesh_ids". This is the
    //! set the autorig fits the neutral against, and it is deliberately narrower than LOD 0: the
    //! MetaHuman database declares 0, 1, 3, 4 and skips mesh 2. Empty when the models came from
    //! Set() rather than Load(), or when the description omits the field.
    const std::vector<int>& GetModelMeshIds() const;

    const std::map<std::string, std::pair<Eigen::VectorXf, Eigen::MatrixXf>>& GetRegionGeneCodeMatrices() const;
    const std::map<std::string, std::map<std::string, std::pair<int, int>>>& GetRegionGeneCodeExprRanges() const;
    const std::map<std::string, SkinningRegionData>& GetSkinningModel() const;
    SkinningRegionData GetRegionSkinningModel(const std::string& region) const;
    const std::vector<std::string>& GetSkinningModelRegions() const;

    const std::shared_ptr<IdentityBlendModel<float>>& GetStabilizationModel() const;

    bool IsCorrectiveDatabase() const;

    // per region, gene code modes for given expressions
    std::vector<std::pair<Eigen::VectorXf, Eigen::MatrixXf>> GetExpressionGeneCodeModes(const std::string expressionName) const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};
CARBON_NAMESPACE_END(TITAN_NAMESPACE)
