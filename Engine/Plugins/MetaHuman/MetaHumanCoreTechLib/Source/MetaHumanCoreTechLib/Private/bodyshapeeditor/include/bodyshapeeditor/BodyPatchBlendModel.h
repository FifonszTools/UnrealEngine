// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Defs.h>
#include <geo/Math.h>
#include <geo/Mesh.h>

#include <memory>
#include <string>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T> class PatchBlendModel;
template <class T> class PatchBlendModelDataManipulator;
template <class T, int D> class IdentityBlendModel;

/**
 * Runtime for the joint-aware patch-blend body identity model built by BodyPatchBlendModelBuilder.
 *
 * Composes a PatchBlendModel (geometry + joints packed as leading pseudo-vertices) with, optionally,
 * identity-varying skinning weights and an RBF joint matrix. The skin/RBF models are IdentityBlendModels
 * that share the geometry's patches, so they are evaluated with the geometry state's concatenated
 * per-patch PCA weights — i.e. one identity vector drives geometry, joints, skinning and RBF together,
 * blended per patch.
 *
 * A single identity is a State (the underlying PatchBlendModel::State). Evaluate a State to get the
 * mesh vertices, world joint positions, and (when the models are present) the per-identity skinning
 * weights and RBF joint matrix.
 */
class BodyPatchBlendModel
{
public:
    BodyPatchBlendModel();
    ~BodyPatchBlendModel();
    BodyPatchBlendModel(BodyPatchBlendModel&&);
    BodyPatchBlendModel& operator=(BodyPatchBlendModel&&);
    BodyPatchBlendModel(const BodyPatchBlendModel&) = delete;
    BodyPatchBlendModel& operator=(const BodyPatchBlendModel&) = delete;

    //! Load a model package directory: body.pbm (required), body_head_combined.dna (required, the
    //! archetype: topology, joint hierarchy, bind orientations, base skinning), and the optional
    //! body_skin.pbm / body_rbf.pbm identity models. Throws on missing required files.
    void LoadFromDirectory(const std::string& dir);

    bool HasSkinModel() const;
    bool HasRbfModel() const;

    int NumJoints() const;
    int NumMeshVertices() const;

    //! An identity. Wraps the geometry PatchBlendModel::State; construct via CreateState().
    struct State
    {
        State();
        ~State();
        State(State&&);
        State& operator=(State&&);
        State(const State&);
        State& operator=(const State&);
        struct Impl;
        std::unique_ptr<Impl> m;
    };

    //! the mean/archetype identity
    State CreateState() const;

    //! Fit the identity to a target [joints | mesh] point cloud (3 x (NumJoints()+NumMeshVertices())),
    //! i.e. per-region Procrustes + PCA projection. Not const: uses the internal fitter.
    State FitToStacked(const Eigen::Matrix<float, 3, -1>& targetJointsAndMesh);
    //! Fit to target mesh(0) vertices only; the joints are inferred by the model (joint rows masked out).
    State FitToMesh(const Eigen::Matrix<float, 3, -1>& targetMeshVertices);

    //! mesh(0) vertices for this identity
    Eigen::Matrix<float, 3, -1> DeformedVertices(const State& state) const;
    //! full mesh(0) for this identity: archetype topology + deformed verts + recomputed normals
    Mesh<float> EvaluateMesh(const State& state) const;

    // ── identity editing helpers (for previewing) ──
    //! set random per-patch PCA weights ~ N(0, stddev); scales/transforms left at the mean
    void RandomizeIdentity(State& state, float stddev, unsigned int seed) const;
    //! set every patch's scale to @p scale (uniform size change)
    void SetUniformScale(State& state, float scale) const;
    //! reset to the mean/archetype identity
    void ResetIdentity(State& state) const;
    //! world-space bind-pose joint positions for this identity
    Eigen::Matrix<float, 3, -1> JointPositions(const State& state) const;
    //! identity skinning weights (mesh0); the archetype weights when no skin model is present.
    //! Blended per patch, pruned to maxInfluences and renormalised to sum to 1 per vertex.
    SparseMatrix<float> SkinWeights(const State& state, int maxInfluences = 8) const;
    //! identity RBF joint matrix; the archetype matrix when no RBF model is present.
    SparseMatrix<float> RbfJointMatrix(const State& state) const;

    //! access the underlying geometry patch model / manipulator (e.g. for fitting)
    const PatchBlendModel<float>& Patch() const;
    const PatchBlendModelDataManipulator<float>& Manipulator() const;

private:
    struct Private;
    std::unique_ptr<Private> m;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
