// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Pimpl.h>
#include <geo/Affine.h>
#include <geo/Mesh.h>
#include <nrr/PatchBlendModel.h>

#include <dna/Reader.h>
#include <dna/Writer.h>

#include <memory>
#include <string>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * UnifiedIdentityEditor — the differentiable, single-model successor to BodyShapeEditor.
 *
 * BodyShapeEditor carries a lot of machinery (Head/Body/Combined mesh slots, body<->combined index
 * mapping, neck-seam reconciliation, a separately-injected face PatchBlendModel, dual-model scale
 * coordination). Almost all of that exists only to stitch two SEPARATE models (body + face) together at
 * runtime. This class is built on ONE merged body+face identity model (a single PatchBlendModel over the
 * combined mesh + all joints, per the unified-DNA work), so that machinery disappears. What remains is the
 * core: fit the single identity to an arbitrary target mesh (global rigid + uniform scale + per-region
 * procrustes/scale + identity-PCA ICP, all in one differentiable Gauss-Newton), evaluate, and emit a DNA.
 *
 * All layers are linear in the identity coefficients (PatchBlendModel + behavior PCA), so the whole
 * evaluate/fit path is differentiable by construction.
 */
template <class T>
class UnifiedIdentityEditor
{
public:
    struct Settings
    {
        int iterations = 15;          //!< outer Gauss-Newton iterations (correspondences refreshed each iter)
        T icpWeight = T(70);          //!< ICP (point-to-surface) geometry weight
        T icpTol = T(50);             //!< ICP correspondence distance threshold (cm)
        T normalCompat = T(0.8);      //!< ICP normal-compatibility threshold
        T modelReg = T(0.1);          //!< identity PCA regularization
        T patchSmoothness = T(0.2);   //!< inter-patch smoothness
        bool optimizeScale = true;    //!< solve a global uniform scale
        bool optimizeRigid = true;    //!< solve a global rigid transform
    };

    //! The editable identity: PCA identity coefficients (per-region) + a global similarity transform.
    class State
    {
    public:
        typename PatchBlendModel<T>::State patchState;   //!< per-region identity (PCA weights + procrustes/scale)
        Affine<T, 3, 3> globalTransform;                 //!< global rigid transform (world placement)
        T globalScale = T(1);                            //!< global uniform scale
    };

    UnifiedIdentityEditor();
    ~UnifiedIdentityEditor();
    UnifiedIdentityEditor(UnifiedIdentityEditor&&);
    UnifiedIdentityEditor& operator=(UnifiedIdentityEditor&&);
    UnifiedIdentityEditor(const UnifiedIdentityEditor&) = delete;
    UnifiedIdentityEditor& operator=(const UnifiedIdentityEditor&) = delete;

    //! Load the merged model: the combined PatchBlendModel binary + the unified archetype DNA (topology,
    //! joints, mesh triangulation for ICP) and, optionally, the behavior binaries (skin/jointmatrix/blendshape).
    void Init(const std::string& patchBlendModelPath, const dna::Reader* archetypeReader);

    //! Fresh state = mean identity, identity transform, unit scale.
    State CreateState() const;

    //! Fit the identity to an arbitrary target mesh (no correspondence). One differentiable Gauss-Newton:
    //! global rigid+scale + per-region procrustes/scale + identity PCA, minimising point-to-surface ICP +
    //! regularization. Correspondences are refreshed each iteration.
    void FitToArbitraryMesh(State& state, const Mesh<T>& targetMesh, const Settings& settings) const;

    //! Evaluate the combined mesh (world space: identity mesh with the global transform + scale applied).
    Eigen::Matrix<T, 3, -1> EvaluateCombinedMesh(const State& state) const;

    //! Evaluate the full stacked point cloud [joints | combined | extra meshes] for this identity.
    Eigen::Matrix<T, 3, -1> EvaluateStacked(const State& state) const;

    //! Number of combined-mesh vertices / joints / stacked points.
    int NumCombinedVertices() const;
    int NumJoints() const;

    //! Emit an animatable DNA for the fitted identity (geometry + skin from the model, behavior via setFrom).
    void StateToDna(const State& state, const dna::Reader* archetypeReader, dna::Writer* writer) const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
