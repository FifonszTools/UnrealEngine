// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Pimpl.h>
#include <carbon/utils/TaskThreadPool.h>
#include <geo/Mesh.h>
#include <nrr/VertexWeights.h>

#include <geo/Math.h>
#include <geo/Configuration.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

struct TemplateConstraintsMetadata
{
    std::string sourceMeshName;
    std::string targetMeshName;
    std::string sourceMaskName;
    std::string targetMaskName;

    static std::vector<TemplateConstraintsMetadata> DefaultTemplateConstraintsMetadata();
};

template <class T>
struct TemplateConstraintsParams
{
    T vertexOffsetRegularization { T(0.01) };
    T vertexLaplacian { T(50.0) };
    T weight { T(1.0) };

    int numIterations { 3 };

    //! @set the parameters from Titan Configuration structure
    void SetFromConfiguration(const Configuration& config);

    //! @"export" the parameters to Titan Configuration structure
    Configuration ToConfiguration() const;
};

template <class T>
class TemplateConstraintsWrapper
{
public:
    TemplateConstraintsWrapper();
    ~TemplateConstraintsWrapper();

    TemplateConstraintsWrapper(TemplateConstraintsWrapper&&) = delete;
    TemplateConstraintsWrapper(TemplateConstraintsWrapper&) = delete;
    TemplateConstraintsWrapper& operator=(TemplateConstraintsWrapper&&) = delete;
    TemplateConstraintsWrapper& operator=(const TemplateConstraintsWrapper&) = delete;

    void Init(const std::map<std::string, Mesh<T>>& currentMeshes,
              const std::map<std::string, Mesh<T>>& templateMeshes,
              const std::string& deformableMeshName,
              const std::vector<TemplateConstraintsMetadata>& metadata,
              const std::map<std::string,
                  std::map<std::string, VertexWeights<T>>>& masks);

    Eigen::Matrix<T, 3, -1> Evaluate(const TemplateConstraintsParams<T>& solverParams) const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};
CARBON_NAMESPACE_END(TITAN_NAMESPACE)
