// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/JointRigOptimization.h>

#include <nls/Cost.h>
#include <nls/solver/GaussNewtonSolver.h>
#include <nls/functions/PointPointConstraintFunction.h>
#include <nls/functions/SubtractFunction.h>
#include <geo/Mesh.h>
#include <nls/geometry/TriangleBending.h>
#include <nls/geometry/TriangleStrain.h>
#include <geo/EulerAngles.h>
#include <rig/JointRig.h>
#include <rig/JointRigVariable.h>
#include <nls/serialization/GeometrySerialization.h>
#include <geo/MeshSerialization.h>
#include <rig/serialization/JointRigSerialization.h>
#include <carbon/io/JsonIO.h>


CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

template <class T>
void SplitMapToJson(JsonElement& j, const Eigen::Matrix<T, Eigen::Dynamic, 1>& splitMap) { j.Insert("splitMap", ToJson(splitMap)); }

template <class T>
void SplitMapFromJson(const JsonElement& j, Eigen::Matrix<T, Eigen::Dynamic, 1>& splitMap) { io::FromJson(j["splitMap"], splitMap); }

}

template <class T>
struct MeshSmoothness
{
    Mesh<T> mesh;
    // evaluates strain against the rest state of the rig
    TriangleStrain<T> triangleStrainRest;
    // evaluates bending against the rest state of the rig
    TriangleBending<T> triangleBendingRest;
    // evaluates strain against the target shape
    TriangleStrain<T> triangleStrainTarget;
    // evaluate bending against the target shape
    TriangleBending<T> triangleBendingTarget;
};

template <class T>
struct JointRigOptimization<T>::Private
{
    JointRigVariable<T> jointRig;
    std::map<std::string, Eigen::Matrix<T, 3, -1>> undeformedGeometry;
    std::map<std::string, Affine<T, 3, 3>> restStates;
    std::map<std::string, std::shared_ptr<MeshSmoothness<T>>> meshSmoothness;
};


template <class T>
JointRigOptimization<T>::JointRigOptimization() : m(new Private)
{}

template <class T> JointRigOptimization<T>::~JointRigOptimization() = default;
template <class T> JointRigOptimization<T>::JointRigOptimization(JointRigOptimization&& other) = default;
template <class T> JointRigOptimization<T>& JointRigOptimization<T>::operator=(JointRigOptimization&& other) = default;

template <class T>
void JointRigOptimization<T>::SetJointRig(const RigGeometry<T>& rigGeometry)
{
    m->jointRig.Clear();

    std::map<std::string, std::shared_ptr<Joint<DiffDataAffine<T, 3, 3>>>> joints;
    int numJoints = rigGeometry.GetJointRig().NumJoints();
    std::map<std::string, int> jointNameToIndexMap;

    for (int id = 0; id < numJoints; id++)
    {
        const auto jointName = rigGeometry.GetJointRig().GetJointNames()[id];
        joints[jointName] = std::make_shared<Joint<DiffDataAffine<T, 3, 3>>>(jointName);
        jointNameToIndexMap[jointName] = id;
    }

    int numRootJoints = 0;
    for (const auto& [jointName, jointId] : jointNameToIndexMap)
    {
        std::shared_ptr<Joint<DiffDataAffine<T, 3, 3>>> joint = joints[jointName];

        // set local

        Affine<T, 3, 3> aff = Affine<T, 3, 3>(rigGeometry.GetRestMatrix(jointId));
        joint->SetLocalMatrix(aff);

        // set bind
        joint->SetBindMatrix(rigGeometry.GetBindMatrix(jointId));

        int parentIndex = rigGeometry.GetJointRig().GetParentIndex(jointId);
        if (parentIndex >= 0)
        {
            const std::string parentName = rigGeometry.GetJointRig().GetJointNames()[parentIndex];
            joints[parentName]->AddChild(joint.get());
        }
        else
        {
            numRootJoints++;
            if (!joint->LocalMatrix().Matrix().isApprox(joint->WorldMatrix().Matrix(), T(1e-6)))
            {
                CARBON_CRITICAL("we only support root joints that have a consistent Local and World matrix");
            }
        }
    }

    if (numRootJoints != 1)
    {
        CARBON_CRITICAL("there is more than one root joint in the rig");
    }

    for (const auto& [name, joint] : joints)
    {
        m->jointRig.AddJoint(joint);
    }

    // One pass over each geometry's skinning matrix, bucketing the entries by joint.
    //
    // This used to call GetSkinningWeightsAsStruct(joint, geometry) for every joint-geometry pair,
    // and that function walks the *entire* non-zero set of a geometry to pick out one joint's
    // column. With 870 joints and ~50 geometries the same data was scanned 870 times per geometry,
    // which profiling put at 17.7% of all refinement CPU - this function runs once per refined
    // expression. Bucketing in a single pass produces byte-identical influence lists, because the
    // outer loop still visits vertices in increasing order so each joint's indices come out sorted
    // exactly as before.
    const auto& jointNames = rigGeometry.GetJointRig().GetJointNames();
    std::map<std::string, std::map<std::string, InfluenceWeights<T>>> allJointInfluences;
    for (const auto& geometryName : rigGeometry.GetJointRig().GetGeometryNames())
    {
        const SparseMatrix<T>& skinningWeights = rigGeometry.GetJointRig().GetSkinningWeights(geometryName);

        std::vector<std::vector<std::pair<int, T>>> weightsPerJoint(jointNames.size());
        for (int vID = 0; vID < int(skinningWeights.rows()); ++vID)
        {
            for (typename SparseMatrix<T>::InnerIterator it(skinningWeights, vID); it; ++it)
            {
                weightsPerJoint[it.col()].emplace_back(vID, it.value());
            }
        }

        for (int jointIndex = 0; jointIndex < int(jointNames.size()); ++jointIndex)
        {
            const auto& weights = weightsPerJoint[jointIndex];
            if (weights.empty())
            {
                continue;
            }
            InfluenceWeights<T> influenceWeights;
            influenceWeights.indices.resize(weights.size());
            influenceWeights.weights.resize(weights.size());
            for (int k = 0; k < int(weights.size()); ++k)
            {
                influenceWeights.indices[k] = weights[k].first;
                influenceWeights.weights[k] = weights[k].second;
            }
            allJointInfluences[geometryName][jointNames[jointIndex]] = std::move(influenceWeights);
        }
    }

    for (auto&& [geometryName, jointInfluences] : allJointInfluences)
    {
        m->jointRig.AddInfluenceWeights(geometryName, jointInfluences);
    }

    m->undeformedGeometry.clear();
    const std::vector<int>& ids = rigGeometry.GetMeshIndicesForLOD(0);
    for (const int id : ids)
    {
        const std::string meshName = rigGeometry.GetMeshName(id);
        // hardcode only for head
        if (meshName.find("head") != std::string::npos)
        {
            m->undeformedGeometry[meshName] = rigGeometry.GetMesh(id).Vertices();
        }
    }

    // create the variables for the joint rig
    m->jointRig.CreateVariables();
    m->restStates = m->jointRig.GetState();

    // make sure the joint rig is set up correctly
    m->jointRig.CheckValidity();
}

template <class T>
void JointRigOptimization<T>::SetGlobalDegreesOfFreedom(bool rotation, bool translation)
{
    const auto joints = m->jointRig.GetJoints();
    for (const auto& [name, joint] : joints)
    {
        m->jointRig.SetDegreesOfFreedom(name, rotation, translation);
    }
}

template <class T>
void JointRigOptimization<T>::SetJointRigJsonBased(const std::string& jointRigDefinitionJson)
{
    const JsonElement jJointRig = ReadJson(jointRigDefinitionJson);

    // deserialize joint rig
    m->jointRig.Clear();
    JointRigFromJson(jJointRig, m->jointRig);

    // deserialize the undeformed geometry
    m->undeformedGeometry.clear();
    MultiGeometryFromJson(jJointRig, m->undeformedGeometry);

    // verify that all geometry is mapped
    const std::vector<std::string>& names = GetGeometryNames();
    for (auto&& [name, _] : m->undeformedGeometry)
    {
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            CARBON_CRITICAL("undeformed geometry contains {}, but it is not part of the rig", name);
        }
    }
    for (const std::string& name : names)
    {
        if (m->undeformedGeometry.count(name) == 0)
        {
            CARBON_CRITICAL("rig contains {}, but it is not part of the undeformed geometry", name);
        }
    }

    // create the variables for the joint rig
    m->jointRig.CreateVariables();
    m->restStates = m->jointRig.GetState();

    LOG_INFO("num joints: {}", int(m->jointRig.GetJoints().size()));

    // verify the validity of the rig
    m->jointRig.CheckValidity();
}

template <class T>
void JointRigOptimization<T>::SetMesh(std::map<std::string, Mesh<T>>& geometry)
{
    m->meshSmoothness.clear();

    for (const auto& [geometryName, mesh] : geometry)
    {
        std::shared_ptr<MeshSmoothness<T>> meshSmoothnessData = std::make_shared<MeshSmoothness<T>>();

        meshSmoothnessData->mesh = mesh;
        meshSmoothnessData->mesh.Triangulate();
        meshSmoothnessData->triangleStrainRest.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleBendingRest.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleStrainTarget.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleBendingTarget.SetTopology(meshSmoothnessData->mesh.Triangles());
        m->meshSmoothness[geometryName] = meshSmoothnessData;
    }
}

template <class T>
void JointRigOptimization<T>::SetMeshJsonBased(const std::string& meshDefinitionJson)
{
    m->meshSmoothness.clear();

    const JsonElement j = ReadJson(meshDefinitionJson);
    for (const auto& [geometryName, meshDict] : j.Map())
    {
        std::shared_ptr<MeshSmoothness<T>> meshSmoothnessData = std::make_shared<MeshSmoothness<T>>();
        MeshFromJson(meshDict, meshSmoothnessData->mesh);
        meshSmoothnessData->mesh.Triangulate();
        meshSmoothnessData->triangleStrainRest.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleBendingRest.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleStrainTarget.SetTopology(meshSmoothnessData->mesh.Triangles());
        meshSmoothnessData->triangleBendingTarget.SetTopology(meshSmoothnessData->mesh.Triangles());
        m->meshSmoothness[geometryName] = meshSmoothnessData;
    }

    // verify that all geometry is mapped
    const std::vector<std::string>& names = GetGeometryNames();
    for (auto&& [name, _] : m->meshSmoothness)
    {
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            CARBON_CRITICAL("mesh data contains {}, but it is not part of the rig", name);
        }
    }
    for (const std::string& name : names)
    {
        if (m->meshSmoothness.count(name) == 0)
        {
            CARBON_CRITICAL("rig contains {}, but it is not part of the mesh data", name);
        }
    }
}

template <class T>
std::map<std::string, Affine<T, 3, 3>> JointRigOptimization<T>::OptimizeJoints(std::map<std::string, Eigen::Matrix<T, 3,
                                                                                                                   -1>> deformedGeometry,
                                                                               std::map<std::string,
                                                                                        Vector<T>> splitMap,
                                                                               T rotationRegularization,
                                                                               T translationRegularization,
                                                                               T strainWeight,
                                                                               T bendingWeight,
                                                                               int numIterations,
                                                                               bool regularizeRoot)
{
    // verify that all geometry is mapped
    const std::vector<std::string>& names = GetGeometryNames();
    for (auto&& [name, _] : deformedGeometry)
    {
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            CARBON_CRITICAL("deformed geometry contains {}, but it is not part of the rig", name);
        }
    }


    // The weights the smoothness terms are evaluated with, hoisted out of the evaluation lambda so
    // that the rest poses below and the cost terms further down are driven by one set of values
    // rather than two copies that can disagree.
    //
    // A rest pose costs a pass over every triangle of the mesh, and the bending one additionally
    // builds a half-edge map - on the head that is 48,004 triangles and ~144,000 map insertions. All
    // four were computed unconditionally, which profiling put at 4.4% of refinement CPU, and the
    // four "Rest" weights are compile-time zero so two of them could never be read at all.
    const T projectiveStrainRest = T(0);
    const T greenStrainRest = T(0);
    const T quadraticBendingRest = T(0);
    const T dihedralBendingRest = T(0);

    const T projectiveStrainTarget = T(0);
    const T greenStrainTarget = strainWeight;
    const T quadraticBendingTarget = T(0);
    const T dihedralBendingTarget = bendingWeight;

    const bool needsStrainRest = (projectiveStrainRest > 0) || (greenStrainRest > 0);
    const bool needsBendingRest = (quadraticBendingRest > 0) || (dihedralBendingRest > 0);
    const bool needsStrainTarget = (projectiveStrainTarget > 0) || (greenStrainTarget > 0);
    const bool needsBendingTarget = (quadraticBendingTarget > 0) || (dihedralBendingTarget > 0);

    {
        for (auto&& [name, meshSmoothnessData] : m->meshSmoothness)
        {
            if (needsStrainRest) { meshSmoothnessData->triangleStrainRest.SetRestPose(m->undeformedGeometry[name]); }
            if (needsBendingRest) { meshSmoothnessData->triangleBendingRest.SetRestPose(m->undeformedGeometry[name]); }
            if (needsStrainTarget) { meshSmoothnessData->triangleStrainTarget.SetRestPose(deformedGeometry[name]); }
            if (needsBendingTarget) { meshSmoothnessData->triangleBendingTarget.SetRestPose(deformedGeometry[name]); }
        }
    }

    std::function<DiffData<T>(Context<T>*)> evaluationFunction = [&](Context<T>* context) {
            m->jointRig.EvaluateVariables(context);
            Cost<T> cost;
            for (auto&& [name, undeformedVerticesMatrix] : m->undeformedGeometry)
            {
                DiffDataMatrix<T, 3, -1> undeformedVertices = undeformedVerticesMatrix;
                Eigen::Matrix<T, 3, -1> deformedVertices = deformedGeometry[name];
                DiffDataMatrix<T, 3, -1> calculatedDeformedVertices = m->jointRig.EvaluateGeometry(name, undeformedVertices);
                auto itMap = splitMap.find(name);
                if (itMap == splitMap.end())
                {
                    LOG_WARNING("No splitmap for geometry {}", name);
                    continue;
                }
                const auto splitMapForGeo = itMap->second;
                if (splitMapForGeo.size() != calculatedDeformedVertices.Cols())
                {
                    CARBON_CRITICAL("split map size does not match number of vertices");
                }
                {
                    DiffData<T> residual = PointPointConstraintFunction<T, 3>::Evaluate(calculatedDeformedVertices,
                                                                                        deformedVertices,
                                                                                        splitMapForGeo,
                                                                                        T(1));
                    cost.Add(std::move(residual), T(1));
                }

                auto it = m->meshSmoothness.find(name);
                if (it != m->meshSmoothness.end())
                {
                    std::shared_ptr<MeshSmoothness<T>> meshSmoothnessData = it->second;

                    if (projectiveStrainRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainRest.EvaluateProjectiveStrain(calculatedDeformedVertices,
                                                                                                 projectiveStrainRest), T(1));
                    }
                    if (greenStrainRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainRest.EvaluateGreenStrain(calculatedDeformedVertices,
                                                                                            greenStrainRest), T(1));
                    }
                    if (quadraticBendingRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingRest.EvaluateQuadratic(calculatedDeformedVertices,
                                                                                           quadraticBendingRest), T(1));
                    }
                    if (dihedralBendingRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingRest.EvaluateDihedral(calculatedDeformedVertices,
                                                                                          dihedralBendingRest), T(1));
                    }

                    if (projectiveStrainTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainTarget.EvaluateProjectiveStrain(calculatedDeformedVertices,
                                                                                                   projectiveStrainTarget), T(1));
                    }
                    if (greenStrainTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainTarget.EvaluateGreenStrain(calculatedDeformedVertices,
                                                                                              greenStrainTarget), T(1));
                    }
                    if (quadraticBendingTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingTarget.EvaluateQuadratic(calculatedDeformedVertices,
                                                                                             quadraticBendingTarget), T(1));
                    }
                    if (dihedralBendingTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingTarget.EvaluateDihedral(calculatedDeformedVertices,
                                                                                            dihedralBendingTarget), T(1));
                    }
                }
            }
            if ((rotationRegularization > 0) || (translationRegularization > 0))
            {
                DiffData<T> reg = m->jointRig.EvaluateRegularization(rotationRegularization,
                                                                     translationRegularization,
                                                                     m->restStates,
                                                                     regularizeRoot);
                cost.Add(std::move(reg), T(1));
            }
            return cost.CostToDiffData();
        };

    {
        GaussNewtonSolver<T> solver;
        const T startEnergy = evaluationFunction(nullptr).Value().norm();
        if (!solver.Solve(evaluationFunction, numIterations))
        {
            LOG_INFO("could not solve optimization problem");
        }
        const T finalEnergy = evaluationFunction(nullptr).Value().norm();
        LOG_INFO("energy reduced from {} to {}", double(startEnergy), double(finalEnergy));
    }

    return GetRigState();
}

template <class T>
std::string JointRigOptimization<T>::OptimizeJointsJsonBased(const std::string& deformedGeometryJson,
                                                             const std::string& splitMapJson,
                                                             T rotationRegularization,
                                                             T translationRegularization,
                                                             T strainWeight,
                                                             T bendingWeight,
                                                             int numIterations,
                                                             bool regularizeRoot)
{
    // deserialize the undeformed geometry
    const JsonElement jDeformed = ReadJson(deformedGeometryJson);

    // deserialize the split map
    const JsonElement jSplitMap = ReadJson(splitMapJson);

    std::map<std::string, Eigen::Matrix<T, 3, -1>> deformedGeometry;
    MultiGeometryFromJson(jDeformed, deformedGeometry);

    Vector<T> splitMap;
    SplitMapFromJson(jSplitMap, splitMap);

    // verify that all geometry is mapped
    const std::vector<std::string>& names = GetGeometryNames();
    for (auto&& [name, _] : deformedGeometry)
    {
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            CARBON_CRITICAL("deformed geometry contains {}, but it is not part of the rig", name);
        }
    }
    for (const std::string& name : names)
    {
        if (deformedGeometry.count(name) == 0)
        {
            CARBON_CRITICAL("rig contains {}, but it is not part of the deformed geometry", name);
        }
    }

    for (auto&& [name, meshSmoothnessData] : m->meshSmoothness)
    {
        meshSmoothnessData->triangleStrainRest.SetRestPose(m->undeformedGeometry[name]);
        meshSmoothnessData->triangleBendingRest.SetRestPose(m->undeformedGeometry[name]);
        meshSmoothnessData->triangleStrainTarget.SetRestPose(deformedGeometry[name]);
        meshSmoothnessData->triangleBendingTarget.SetRestPose(deformedGeometry[name]);
    }

    std::function<DiffData<T>(Context<T>*)> evaluationFunction = [&](Context<T>* context) {
            m->jointRig.EvaluateVariables(context);
            Cost<T> cost;
            for (auto&& [name, undeformedVerticesMatrix] : m->undeformedGeometry)
            {
                DiffDataMatrix<T, 3, -1> undeformedVertices = undeformedVerticesMatrix;
                Eigen::Matrix<T, 3, -1> deformedVertices = deformedGeometry[name];
                DiffDataMatrix<T, 3, -1> calculatedDeformedVertices = m->jointRig.EvaluateGeometry(name, undeformedVertices);
                if (splitMap.size() != calculatedDeformedVertices.Cols())
                {
                    CARBON_CRITICAL("split map size does not match number of vertices");
                }
                {
                    DiffData<T> residual = PointPointConstraintFunction<T, 3>::Evaluate(calculatedDeformedVertices,
                                                                                        deformedVertices,
                                                                                        splitMap,
                                                                                        T(1));
                    cost.Add(std::move(residual), T(1));
                }

                auto it = m->meshSmoothness.find(name);
                if (it != m->meshSmoothness.end())
                {
                    std::shared_ptr<MeshSmoothness<T>> meshSmoothnessData = it->second;
                    T projectiveStrainRest = T(0);
                    T greenStrainRest = T(0);
                    T quadraticBendingRest = T(0);
                    T dihedralBendingRest = T(0);

                    T projectiveStrainTarget = T(0);
                    T greenStrainTarget = strainWeight;
                    T quadraticBendingTarget = T(0);
                    T dihedralBendingTarget = bendingWeight;

                    if (projectiveStrainRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainRest.EvaluateProjectiveStrain(calculatedDeformedVertices,
                                                                                                 projectiveStrainRest), T(1));
                    }
                    if (greenStrainRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainRest.EvaluateGreenStrain(calculatedDeformedVertices,
                                                                                            greenStrainRest), T(1));
                    }
                    if (quadraticBendingRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingRest.EvaluateQuadratic(calculatedDeformedVertices,
                                                                                           quadraticBendingRest), T(1));
                    }
                    if (dihedralBendingRest > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingRest.EvaluateDihedral(calculatedDeformedVertices,
                                                                                          dihedralBendingRest), T(1));
                    }

                    if (projectiveStrainTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainTarget.EvaluateProjectiveStrain(calculatedDeformedVertices,
                                                                                                   projectiveStrainTarget), T(1));
                    }
                    if (greenStrainTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleStrainTarget.EvaluateGreenStrain(calculatedDeformedVertices,
                                                                                              greenStrainTarget), T(1));
                    }
                    if (quadraticBendingTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingTarget.EvaluateQuadratic(calculatedDeformedVertices,
                                                                                             quadraticBendingTarget), T(1));
                    }
                    if (dihedralBendingTarget > 0)
                    {
                        cost.Add(meshSmoothnessData->triangleBendingTarget.EvaluateDihedral(calculatedDeformedVertices,
                                                                                            dihedralBendingTarget), T(1));
                    }
                }
            }
            if ((rotationRegularization > 0) || (translationRegularization > 0))
            {
                DiffData<T> reg = m->jointRig.EvaluateRegularization(rotationRegularization,
                                                                     translationRegularization,
                                                                     m->restStates,
                                                                     regularizeRoot);
                cost.Add(std::move(reg), T(1));
            }
            return cost.CostToDiffData();
        };

    GaussNewtonSolver<T> solver;
    const T startEnergy = evaluationFunction(nullptr).Value().norm();
    if (!solver.Solve(evaluationFunction, numIterations))
    {
        printf("could not solve optimization problem\n");
        return "";
    }
    const T finalEnergy = evaluationFunction(nullptr).Value().norm();
    printf("energy reduced from %f to %f\n", double(startEnergy), double(finalEnergy));

    return RigStateJsonBased();
}

template <class T>
std::string JointRigOptimization<T>::RigStateJsonBased() { return WriteJson(JointRigStateToJson(m->jointRig)); }

template <class T>
void JointRigOptimization<T>::SetRigStateJsonBased(const std::string& rigStateJson) { JointRigStateFromJson(ReadJson(rigStateJson), m->jointRig); }

template <class T>
void JointRigOptimization<T>::RestoreRigState() { m->jointRig.SetState(m->restStates); }

template <class T>
void JointRigOptimization<T>::SetRigState(const std::map<std::string, Affine<T, 3, 3>>& rigState) { m->jointRig.SetState(rigState); }

template <class T>
std::map<std::string, Affine<T, 3, 3>> JointRigOptimization<T>::GetRigState() { return m->jointRig.GetState(); }

template <class T>
void JointRigOptimization<T>::SetJointDegreesOfFreedom(const std::string& jointName, bool rotation, bool translation) {
    m->jointRig.SetDegreesOfFreedom(jointName, rotation, translation);
}

template <class T>
std::vector<std::string> JointRigOptimization<T>::GetJointNames() const
{
    return m->jointRig.GetJointNames();
}

template <class T>
std::vector<std::string> JointRigOptimization<T>::GetGeometryNames() const
{
    return m->jointRig.GetGeometryNames();
}

/**
 * @brief Setup the joint rig optimization model
 *
 * @param[in] dnaResource        - DNA resource that is used to setup the joint optimization
 * @param[in] rigGeometry        - Rig geometry model that is used to setup the joint optimization
 * @param[in] currentRigState    - Rig state used to get the
 */
template <class T>
void JointRigFitting<T>::Setup(const std::shared_ptr<const RigGeometry<T>>& rigGeometry,
                               const typename RigGeometry<T>::State& currentRigState)
{
    m_pRigGeometry = rigGeometry;

    // Create new to ensure reset
    m_pJointOptimization = std::make_unique<JointRigOptimization<T>>();

    // Init the joint optimization rig
    m_pJointOptimization->SetJointRig(*rigGeometry);

    // Create a mapping of joint names to their current local matrices (current state)
    std::map<std::string, Affine<T, 3, 3>> jointMatrices;
    const auto jointNames = m_pRigGeometry->GetJointRig().GetJointNames();
    for (const auto& jointName : jointNames)
    {
        const int jointId = m_pRigGeometry->GetJointRig().GetJointIndex(jointName);

        Affine<T, 3, 3> aff;
        aff.SetMatrix(currentRigState.GetLocalMatrix(jointId));
        jointMatrices[jointName] = aff;
    }

    // use the mapping to set the rig state
    m_pJointOptimization->SetRigState(jointMatrices);

    // Set the meshes to be optimized
    // We use only the head mesh on LOD0
    std::map<std::string, Mesh<T>> rigMeshes;
    rigMeshes[m_pRigGeometry->GetMeshName(0)] = m_pRigGeometry->GetMesh(0);
    m_pJointOptimization->SetMesh(rigMeshes);
}

/**
 * @brief Optimize the joints so that the resulting mesh is the closes (w.r.t. given constrints) to the target geometry
 *
 * @note Only the translation and rotaiton of the joints can be optimized, even if there are more degrees of freedom.
 * Deltas for DOFs that are not optimized will be set to zero
 *
 * @param[in] fittingMask       - Mask that selects the vertices that can be moved by the optimization
 * @param[in] params            - Joints optimization parameters
 * @param[in] dofPerJoint       - Number of degrees of freedom for joints. Used to navigate in the output array
 *
 * @return Joint deltas compared to current state of the joints
 */
template <class T>
Eigen::VectorXf JointRigFitting<T>::Optimize(const Eigen::Matrix<T, 3, -1>& targetGeometry,
                                             const VertexWeights<T>& fittingMask,
                                             const JointsFittingParams& params,
                                             int dofPerJoint)
{
    // Pack the target to a map as this is given to the optimization function
    std::map<std::string, Eigen::Matrix3Xf> target;
    target[m_pRigGeometry->GetMeshName(0)] = targetGeometry;


    std::map<std::string, Eigen::VectorXf> splitMap;
    splitMap[m_pRigGeometry->GetMeshName(0)] = fittingMask.Weights();

    // Oputput of the optimization are the joints local matrices
    std::map<std::string, Affine<T, 3, 3>> optimizedJointMatrices;

    // Set the optimization parameters and run it
    m_pJointOptimization->SetGlobalDegreesOfFreedom(
        /*bool rotation = */!params.m_fixRotation,
        /*bool translation = */!params.m_fixTranslation);

    for (auto& [jointName, lockRotTrans] : params.m_individualJointDegreesOfFreedom)
    {
        auto& [rot, trans] = lockRotTrans;
        m_pJointOptimization->SetJointDegreesOfFreedom(jointName, static_cast<bool>(rot), static_cast<bool>(trans));
    }

    optimizedJointMatrices = m_pJointOptimization->OptimizeJoints(target,
                                                                  splitMap,
                                                                  params.m_rotationRegularization,
                                                                  params.m_translationRegularization,
                                                                  params.m_strainWeight,
                                                                  params.m_bendingWeight,
                                                                  params.m_numIterations,
                                                                  false);

    // Output is in a form of a vector that holds the difference (deltas) compared to the current state of the joints
    // Differences are calculated for joints translation and rotation
    Eigen::VectorXf jointDeltasVec = Eigen::VectorXf::Zero(m_pRigGeometry->GetJointRig().NumJoints() * dofPerJoint);

    const auto jointNames = m_pRigGeometry->GetJointRig().GetJointNames();
    for (const auto& jointName : jointNames)
    {
        const int jointId = m_pRigGeometry->GetJointRig().GetJointIndex(jointName);
        Affine<float, 3, 3> jointLocalTransformMat = optimizedJointMatrices.find(jointName)->second;

        // Extract rotation and translation from the joint
        const auto transaltion = jointLocalTransformMat.Translation();
        const auto rotation = jointLocalTransformMat.Linear();

        // repack the neutral translation to Vector3f
        Affine<T, 3, 3> restMatrix = m_pRigGeometry->GetRestMatrix(jointId);
        const Eigen::Vector3f neutralJointTranslation = restMatrix.Translation();

        // Repack the neutral rotation to a matrix
        const Eigen::Matrix3f neutralRotationMatrix = restMatrix.Linear();

        // Calculate delta translation
        const Eigen::Vector3f deltaTranslation = transaltion - neutralJointTranslation;

        // Calculate delta rotation
        const Eigen::Matrix3f deltaRotationMatrix = neutralRotationMatrix.transpose() * rotation;
        const Eigen::Vector3f deltaRotation = RotationMatrixToEulerXYZ(deltaRotationMatrix);


        // Stack deltas for each joint, first delta translation, then delta angles
        jointDeltasVec(dofPerJoint * jointId + 0) = deltaTranslation[0];
        jointDeltasVec(dofPerJoint * jointId + 1) = deltaTranslation[1];
        jointDeltasVec(dofPerJoint * jointId + 2) = deltaTranslation[2];
        jointDeltasVec(dofPerJoint * jointId + 3) = deltaRotation[0];
        jointDeltasVec(dofPerJoint * jointId + 4) = deltaRotation[1];
        jointDeltasVec(dofPerJoint * jointId + 5) = deltaRotation[2];
    }

    return jointDeltasVec;
}

/**
 * @brief Calculates the blendshape deltas
 *
 * Blendshape deltas are determined as the value that needs to be added to the vertices before they are transformed by the skinning matrix.
 * Here is the derivation:
 *
 * t - target
 * S_i - skinning matrix for joint "i"
 * w_i - vertex influence from joint "i"
 * x - vertex
 * delta - blendshape delta
 *
 * t = sum_over_all_influencing_joints(w_i * S_i * (x - delta))
 * t = sum_over_all_influencing_joints(w_i * S_i) * (x - delta)  // as the x and delta are not dependent on "i"
 * sum_over_all_influencing_joints(w_i * S_i)^(-1) * t = x - delta
 * delta = sum_over_all_influencing_joints(w_i * S_i)^(-1) * t - x
 *
 * @param targetVertices             - target vertices
 * @param sourceVertices             - geometry vertices (source)
 * @param skinningMatrices           - skinning matrices for the joints
 * @param vertexInfluenceWeights     - joint influences towards vertices
 *
 * @return Eigen::Matrix<float, 3, -1>
 */
Eigen::Matrix<float, 3, -1> CalculateBlendshapeDeltas(const Eigen::Matrix<float, 3, -1>& targetVertices,
                                                      const Eigen::Matrix<float, 3, -1>& sourceVertices,
                                                      const std::vector<Eigen::Matrix<float, 4, 4>>& skinningMatrices,
                                                      const SparseMatrix<float>& vertexInfluenceWeights)
{
    // Init the blendshapes
    Eigen::Matrix<float, 3, -1> blendshapeDeltas;
    blendshapeDeltas.resize(3, targetVertices.cols());
    blendshapeDeltas.setZero();

    // Calculate the delta for every vertex
    for (int vID = 0; vID < targetVertices.cols(); ++vID)
    {
        // Accumulate skinning matrices multiplied with skinning weights for current vertex
        Eigen::Matrix<float, 4, 4> accumulator = Eigen::Matrix4f::Zero();
        for (typename SparseMatrix<float>::InnerIterator it(vertexInfluenceWeights, vID); it; ++it)
        {
            accumulator += it.value() * skinningMatrices[it.col()];
        }

        // Calculate the result
        Affine<float, 3, 3> skinningWithWeight = accumulator;

        blendshapeDeltas.col(vID) = skinningWithWeight.Inverse().Transform(targetVertices.col(vID)) - sourceVertices.col(vID);
    }

    return blendshapeDeltas;
}

/**
 * @brief Function to calculate the blendshape for the head. It is hard coded for the mesh "head_lod0_mesh"
 *
 * Blendshapes are determined as the difference towards the target geometry, after the joints have been fitted.
 * Function will extract the needed info from the rigGeometry and call CalculateBlendshapeDeltas to do the calculation
 *
 * @param target        - target geometry
 * @param jointDeltas   - joint deltas
 * @param rigGeometry   - rig geometry used to evaluate the deltas
 *
 * @return Eigen::Matrix<float, 3, -1>
 */
std::map<std::string, Eigen::Matrix<float, 3, -1>> CalculateBlendshapesFromSculpt(const std::map<std::string, Eigen::Matrix<float, 3, -1>>& target,
                                                                                  const Eigen::VectorXf& jointDeltas,
                                                                                  const RigGeometry<float>* rigGeometry)
{
    std::map<std::string, Eigen::Matrix<float, 3, -1>> outputDeltas;
    // Get the rig state to extract the skinning matrices
    auto rigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                DiffData<float>(jointDeltas),
                                                                std::vector<DiffDataMatrix<float, 3, -1>>(),
                                                                std::vector<int>{});

    const std::vector<Eigen::Matrix<float, 4, 4>> skinningMatrices = rigState.GetAllSkinningMatrices();

    for (const auto& [name, sculptVertices] : target)
    {
        Eigen::Matrix<float, 3, -1> vertices = rigGeometry->GetMesh(name).Vertices();
        // Get the vertex influences. Rows are for vertices, columns for joints
        const SparseMatrix<float>& vertexInfluenceWeights = rigGeometry->VertexInfluenceWeights(name);

        outputDeltas[name] = CalculateBlendshapeDeltas(sculptVertices, vertices, skinningMatrices, vertexInfluenceWeights);
    }

    return outputDeltas;
}

// explicitly instantiate the joint rig optimization classes
template class JointRigOptimization<float>;
template class JointRigOptimization<double>;
template class JointRigFitting<float>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
