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

enum class CollisionType
{
    STATIC,
    SELF
};

struct CollisionMetadata
{
    std::string sourceMeshName;
    std::string targetMeshName;
    std::string sourceMaskName;
    std::string targetMaskName;
    CollisionType type;

    static std::vector<CollisionMetadata> DefaultCollisionMetadata();
};

template <class T>
struct CollisionRemoverParams
{
    T vertexOffsetRegularization { T(0.01) };
    T vertexLaplacian { T(50.0) };
    T collisionWeight { T(1.0) };

    int numIterations { 3 };

    //! Self collisions only: vertices in both the source and the target mask are removed from the source mask.
    //! Otherwise such a vertex can "collide" with its own neighbourhood through the triangles it shares.
    //! If that would leave the source mask empty (source mask inside the target mask), both masks are kept and a warning is logged.
    //! The masks are set up by CollisionRemover::SetupCollisionMeshes, so this takes effect only when passed to it
    //! there (RemoveCollisions does not read it); ExpressionRefinement does so.
    bool disjointSelfCollisionMasks { false };

    //! Collisions are detected once per round (numIterations rounds) and held fixed while solving, so the Gauss-Newton
    //! iterations of a round minimise one energy. Each round runs 2 Gauss-Newton iterations, so a solve runs
    //! 2 * numIterations of them (numIterations without this option). Detections accumulate over the rounds, and a round
    //! is kept only if it lowered that round's energy.
    //! Otherwise collisions are re-detected in every evaluation and the result is kept only if the energy decreased.
    bool fixedCollisionSets { false };

    //! @set the parameters from Titan Configuration structure
    void SetFromConfiguration(const Configuration& config);

    //! @"export" the parameters to Titan Configuration structure
    Configuration ToConfiguration() const;
};

template <class T>
class CollisionRemover
{
public:
    CollisionRemover();
    ~CollisionRemover();

    CollisionRemover(CollisionRemover&&) = delete;
    CollisionRemover(CollisionRemover&) = delete;
    CollisionRemover& operator=(CollisionRemover&&) = delete;
    CollisionRemover& operator=(const CollisionRemover&) = delete;

    void SetupCollisionMeshes(const std::map<std::string, Mesh<T>>& collisionMeshes,
                              const std::string& deformableMeshName,
                              const std::vector<CollisionMetadata>& collisionData,
                              const std::map<std::string,
                                  std::map<std::string, VertexWeights<T>>>& masks,
                              bool disjointSelfCollisionMasks = false);

    Eigen::Matrix<T, 3, -1> RemoveCollisions(const CollisionRemoverParams<T>& solverParams) const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};
CARBON_NAMESPACE_END(TITAN_NAMESPACE)
