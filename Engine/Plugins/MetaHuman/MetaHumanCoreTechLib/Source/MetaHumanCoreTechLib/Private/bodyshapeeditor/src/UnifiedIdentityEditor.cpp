// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <bodyshapeeditor/UnifiedIdentityEditor.h>

#include <rig/RigGeometry.h>
#include <nrr/ICPConstraints.h>
#include <nrr/JointPatchBlendModel.h>

#include <nls/Context.h>
#include <nls/Cost.h>
#include <nls/DiffData.h>
#include <nls/DiffDataMatrix.h>
#include <nls/functions/GatherFunction.h>
#include <nls/geometry/AffineVariable.h>
#include <nls/geometry/DiffDataAffine.h>
#include <nls/geometry/QuaternionVariable.h>
#include <nls/solver/GaussNewtonSolver.h>
#include <geo/Configuration.h>

#include <trio/streams/FileStream.h>
#include <pma/ScopedPtr.h>

#include <functional>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
struct UnifiedIdentityEditor<T>::Private
{
    // The unified model carries a joint channel, so it is held through the joint-aware wrapper:
    // evaluating the bare PatchBlendModel would drop joint skinning and leave the mesh unmoved by
    // its joints. Model() is that bare model, for the calls that are pure patch-blend.
    JointPatchBlendModel<T> patchBlendModel;
    int numJoints = 0;
    int numCombined = 0;
    int combinedIdx = -1;                    // archetype mesh index of combined_lod0_mesh
    int combinedBlockOffset = 0;             // first stacked column of the combined mesh (= numJoints)
    Eigen::VectorXi combinedGatherCols;      // stacked columns of the combined mesh
    Mesh<T> combinedTopology;                // triangulated combined mesh (for normals + ICP correspondence)
};

template <class T> UnifiedIdentityEditor<T>::UnifiedIdentityEditor() : m(new Private) {}
template <class T> UnifiedIdentityEditor<T>::~UnifiedIdentityEditor() = default;
template <class T> UnifiedIdentityEditor<T>::UnifiedIdentityEditor(UnifiedIdentityEditor&&) = default;
template <class T> UnifiedIdentityEditor<T>& UnifiedIdentityEditor<T>::operator=(UnifiedIdentityEditor&&) = default;

template <class T>
void UnifiedIdentityEditor<T>::Init(const std::string& patchBlendModelPath, const dna::Reader* archetypeReader)
{
    m->patchBlendModel.LoadModelBinary(patchBlendModelPath);

    RigGeometry<T> rg;
    if (!rg.Init(archetypeReader, /*withJointScaling=*/true)) { CARBON_CRITICAL("UnifiedIdentityEditor: failed to load archetype rig"); }
    m->numJoints = (int)rg.GetJointRig().GetJointNames().size();
    m->combinedIdx = rg.GetMeshIndex("combined_lod0_mesh");
    if (m->combinedIdx < 0) { CARBON_CRITICAL("UnifiedIdentityEditor: no combined_lod0_mesh in archetype"); }
    const int combinedIdx = m->combinedIdx;
    m->numCombined = rg.GetMesh(combinedIdx).NumVertices();
    m->combinedBlockOffset = m->numJoints;
    m->combinedGatherCols.resize(m->numCombined);
    for (int v = 0; v < m->numCombined; ++v) { m->combinedGatherCols[v] = m->numJoints + v; }
    m->combinedTopology = rg.GetMesh(combinedIdx);
    m->combinedTopology.Triangulate();
}

template <class T>
typename UnifiedIdentityEditor<T>::State UnifiedIdentityEditor<T>::CreateState() const
{
    State s;
    s.patchState = m->patchBlendModel.Model()->CreateState();
    s.globalTransform = Affine<T, 3, 3>();   // identity
    s.globalScale = T(1);
    return s;
}

template <class T> int UnifiedIdentityEditor<T>::NumCombinedVertices() const { return m->numCombined; }
template <class T> int UnifiedIdentityEditor<T>::NumJoints() const { return m->numJoints; }

template <class T>
Eigen::Matrix<T, 3, -1> UnifiedIdentityEditor<T>::EvaluateStacked(const State& state) const
{
    return m->patchBlendModel.DeformedVertices(state.patchState);
}

template <class T>
Eigen::Matrix<T, 3, -1> UnifiedIdentityEditor<T>::EvaluateCombinedMesh(const State& state) const
{
    const Eigen::Matrix<T, 3, -1> stacked = EvaluateStacked(state);
    const Eigen::Matrix<T, 3, -1> combined = stacked.middleCols(m->combinedBlockOffset, m->numCombined);
    // world = globalTransform * (scale * combined)
    return (state.globalTransform.Matrix() * (state.globalScale * combined).colwise().homogeneous()).topRows(3);
}

template <class T>
void UnifiedIdentityEditor<T>::FitToArbitraryMesh(State& state, const Mesh<T>& targetMesh, const Settings& settings) const
{
    // ICP against the target (pure point-to-surface, matching BodyShapeEditor's config).
    ICPConstraints<T> icp;
    icp.SetTargetMesh(targetMesh);
    {
        Configuration cfg = icp.GetConfiguration();
        cfg["geometryWeight"] = (float)settings.icpWeight;
        cfg["point2point"] = 0.0f;
        cfg["minimumDistanceThreshold"] = (float)settings.icpTol;
        icp.SetConfiguration(cfg, /*ignoreUnknownKeys=*/true);
    }

    typename PatchBlendModel<T>::OptimizationState modelState = m->patchBlendModel.Model()->CreateOptimizationState();
    modelState.CopyFromState(state.patchState);

    // Global rigid transform as a differentiable variable in the SAME Gauss-Newton system (per-region
    // procrustes/scale from the patch model handles local shape; this establishes world placement).
    AffineVariable<QuaternionVariable<T>> rigidVar;
    rigidVar.SetAffine(state.globalTransform);
    if (!settings.optimizeRigid) { rigidVar.MakeConstant(/*linear=*/true, /*translation=*/true); }

    Mesh<T> modelMesh = m->combinedTopology;   // triangulated topology; verts refreshed each iter for normals

    // NOTE: the objective below is rigid * combined, while EvaluateCombinedMesh is
    // globalTransform * (globalScale * combined). Nothing currently assigns globalScale, so the two
    // agree at its default of 1. Anything that starts driving globalScale has to fold it into this
    // objective too, or the solve will optimize against a differently-scaled model than it evaluates.

    std::function<DiffData<T>(Context<T>*)> evaluationFunction = [&](Context<T>* context) {
        Cost<T> cost;
        auto [stacked, modelConstraints] = m->patchBlendModel.Model()->EvaluateVerticesAndConstraints(
            context, modelState, settings.modelReg, settings.patchSmoothness);
        DiffDataMatrix<T, 3, -1> combined = GatherFunction<T>::template GatherColumns<3, -1, -1>(stacked, m->combinedGatherCols);
        DiffDataAffine<T, 3, 3> rigid = rigidVar.EvaluateAffine(context);
        DiffDataMatrix<T, 3, -1> worldVerts = rigid.Transform(combined);
        // normals from current world vertices for correspondence search
        Eigen::Matrix<T, 3, -1> mv = worldVerts.Matrix();
        modelMesh.SetVertices(mv);
        const Eigen::Matrix<T, 3, -1> normals = modelMesh.CalculateVertexNormals(/*recompute=*/true);
        cost.Add(icp.EvaluateICP(worldVerts, normals, /*searchCorrespondences=*/true), T(1));
        cost.Add(std::move(modelConstraints), T(1));
        return cost.CostToDiffData();
    };

    GaussNewtonSolver<T> solver;
    solver.Solve(evaluationFunction, settings.iterations);

    modelState.CopyToState(state.patchState);
    state.globalTransform = rigidVar.Affine();
}

template <class T>
void UnifiedIdentityEditor<T>::StateToDna(const State& state, const dna::Reader* archetypeReader, dna::Writer* writer) const
{
    // Behavior + definition cloned from the archetype; geometry (combined mesh) from the fitted identity.
    writer->setFrom(archetypeReader, dna::DataLayer::All);
    const Eigen::Matrix<T, 3, -1> combined = EvaluateCombinedMesh(state);
    // Index resolved and validated in Init. Re-deriving it here would reload the whole rig, and an
    // unchecked -1 would reach the writer as mesh index 65535.
    if (m->combinedIdx < 0) { CARBON_CRITICAL("UnifiedIdentityEditor::StateToDna: Init has not run"); }
    const int combinedIdx = m->combinedIdx;
    std::vector<dna::Position> pos(m->numCombined);
    for (int v = 0; v < m->numCombined; ++v) { pos[v] = dna::Position{ (float)combined(0, v), (float)combined(1, v), (float)combined(2, v) }; }
    writer->setVertexPositions((std::uint16_t)combinedIdx, pos.data(), (std::uint32_t)m->numCombined);
}

template class UnifiedIdentityEditor<float>;
template class UnifiedIdentityEditor<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
