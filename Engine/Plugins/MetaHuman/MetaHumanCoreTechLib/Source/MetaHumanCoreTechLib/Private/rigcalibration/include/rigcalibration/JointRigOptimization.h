// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Pimpl.h>
#include <geo/Math.h>
#include <geo/Affine.h>
#include <rig/RigGeometry.h>
#include <dna/BinaryStreamReader.h>
#include <nrr/VertexWeights.h>

#include <string>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
class JointRigOptimization
{
public:
    JointRigOptimization();
    ~JointRigOptimization();
    JointRigOptimization(JointRigOptimization&& other);
    JointRigOptimization(const JointRigOptimization& other) = delete;
    JointRigOptimization& operator=(JointRigOptimization&& other);
    JointRigOptimization& operator=(const JointRigOptimization& other) = delete;

    /**
     * Set the joint rig using a json-based rig definition.
     * @param jointRigDefinitionJson  The definition of the joint rig in json format
     */
    void SetJointRigJsonBased(const std::string& jointRigDefinitionJson);

    /**
     * Set the mesh using a json-based mesh definition.
     * @param meshDefinitionJson  The definition of the mesh in json format
     */
    void SetMeshJsonBased(const std::string& meshDefinitionJson);

    /**
     * Json-IO based joint rig optimization.
     * @param deformedGeometryJson       The definition of the deformed geometry in json format
     * @param rotationRegularization     Regularization on the delta of the joint rotation relative to the rest rig state.
     * @param translationRegularization  Regularization of the delta of the joint translation relative to the rest rig state.
     * @param strainWeight               How much to regularize strain between the evaluated vertices and the target vertices
     * @param bendingWeight              How much to regularize bending between the evaluated vertices and the target vertices
     * @param numIterations              The number of iterations for the optimization
     * @param regularizeRoot             Whether to regularize the rotation and translation of the root node. Typically false as you may want to
     *                                   allow an arbitrary global transformation.
     * @return the jointRig state in json-format that best approximated the deformed geometry
     * @see JointRigSerialization, GeometrySerialization
     */
    std::string OptimizeJointsJsonBased(const std::string& deformedGeometryJson,
                                        const std::string& splitMapJson,
                                        T rotationRegularization,
                                        T translationRegularization,
                                        T strainWeight,
                                        T bendingWeight,
                                        int numIterations = 20,
                                        bool regularizeRoot = false);

    /**
     * Set the joint rig using a dna binary stream reader.
     * @param dnaStream  dna binary file stream
     */
    void SetJointRig(const RigGeometry<T>& rigGeometry);

    /**
     * Set degrees of freedom for all joints
     * @param rotation  whether to optimize rotation
     * @param translation  whether to optimize translation
     */
    void SetGlobalDegreesOfFreedom(bool rotation, bool translation);

    /**
     * Set topology
     * @param mesh  map of expected mesh topologies
     */
    void SetMesh(std::map<std::string, Mesh<T>>& mesh);

    /**
     * Runtime joint rig optimization.
     * @param deformedGeometry           The definition of the deformed geometry
     * @param rotationRegularization     Regularization on the delta of the joint rotation relative to the rest rig state.
     * @param translationRegularization  Regularization of the delta of the joint translation relative to the rest rig state.
     * @param strainWeight               How much to regularize strain between the evaluated vertices and the target vertices
     * @param bendingWeight              How much to regularize bending between the evaluated vertices and the target vertices
     * @param numIterations              The number of iterations for the optimization
     * @param regularizeRoot             Whether to regularize the rotation and translation of the root node. Typically false as you may want to
     *                                   allow an arbitrary global transformation.
     * @return the jointRig state as std::map that best approximate the deformed geometry
     */
    std::map<std::string, Affine<T, 3, 3>> OptimizeJoints(std::map<std::string, Eigen::Matrix<T, 3, -1>> deformedGeometry,
                                                          std::map<std::string, Vector<T>> splitMap,
                                                          T rotationRegularization,
                                                          T translationRegularization,
                                                          T strainWeight,
                                                          T bendingWeight,
                                                          int numIterations = 20,
                                                          bool regularizeRoot = false);

    /**
     * @return the current jointRig state in json-format
     * @see JointRigSerialization, GeometrySerialization
     */
    std::string RigStateJsonBased();

    //! Set the jointRig state in json format
    void SetRigStateJsonBased(const std::string& rigStateJson);

    //! Restore the rig state to the rest state
    void RestoreRigState();

    //! Set the jointRig state
    void SetRigState(const std::map<std::string, Affine<T, 3, 3>>& rigState);

    //! Get the jointRig state
    std::map<std::string, Affine<T, 3, 3>> GetRigState();

    //! Sets the degrees of freedom of the joint i.e. whether to optimize rotation, translation, both, or none when calling
    // optimizeJointsJsonBased().
    void SetJointDegreesOfFreedom(const std::string& jointName, bool rotation, bool translation);

    //! @return the names of all the joints that are part of the rig
    std::vector<std::string> GetJointNames() const;

    //! @returns the names of the geometries that are influenced by the rig
    std::vector<std::string> GetGeometryNames() const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};


/**
 * @brief JointRigFitting class parameters for joints fitting
 */
struct JointsFittingParams
{
    bool m_fixRotation = true; //!< bool to indicate should the joints optimization fix the joints rotation
    bool m_fixTranslation = false; //!< bool to indicate should the joints optimization fix the joints translation
    float m_rotationRegularization = 0.0f; //!< rotation regularization weight
    float m_translationRegularization = 0.0f; //!< translation regularization weight
    int m_numIterations = 2; //!< number of iterations for the joints fitting optimizer
    float m_bendingWeight = 0.0f; //!< joints bending constraint weight
    float m_strainWeight = 0.0f; //!< joints strain constraint weight
    std::map<std::string, std::pair<int, int>> m_individualJointDegreesOfFreedom; //!< optional - explicitly set joint degrees
                                                                                  // of freedom
};

/**
 * @brief Joint rig fitting class. Can be used to calculate joint deltas needed to fit a geometry. Works only on head mesh on LOD0
 *
 * JointRigOptimizer class is used to calculate the joints translations and rotations that will deform the input geometry
 * to match the deformed one. Gauss-Newton optimizer is used.
 *
 * @note Works only on head mesh on LOD0
 */
template <class T>
class JointRigFitting
{
private:
    std::unique_ptr<JointRigOptimization<T>> m_pJointOptimization; //!< Model used to optimize the joints with the goal of
                                                                   // minimizing the difference
                                                                   //!< compared to the target geometry
    std::shared_ptr<const RigGeometry<T>> m_pRigGeometry; //!< Rig geometry used to initialize the joints optimization

public:
    JointRigFitting() = default;
    ~JointRigFitting() = default;

    JointRigFitting(JointRigFitting&&) = delete;
    JointRigFitting(JointRigFitting&) = delete;
    JointRigFitting& operator=(JointRigFitting&&) = delete;
    JointRigFitting& operator=(const JointRigFitting&) = delete;

    /**
     * @brief Setup the joint rig optimization model
     *
     * @param[in] dnaResource        - DNA resource that is used to setup the joint optimization
     * @param[in] rigGeometry        - Rig geometry model that is used to setup the joint optimization
     * @param[in] currentRigState    - Rig state used to get the
     */
    void Setup(const std::shared_ptr<const RigGeometry<T>>& rigGeometry,
               const typename RigGeometry<T>::State& currentRigState);

    /**
     * @brief Optimize the joints so that the resulting mesh is the closes (w.r.t. given constraints) to the target geometry
     *
     * @note Only the translation and rotation of the joints can be optimized, even if there are more degrees of freedom.
     * Deltas for DOFs that are not optimized will be set to zero
     *
     * @param[in] fittingMask       - Mask that selects the vertices that can be moved by the optimization
     * @param[in] params            - Joints optimization parameters
     * @param[in] dofPerJoint       - Number of degrees of freedom for joints. Used to navigate in the output array
     *
     * @return Joint deltas compared to current state of the joints
     */
    Eigen::VectorXf Optimize(const Eigen::Matrix<T, 3, -1>& targetGeometry,
                             const VertexWeights<T>& fittingMask,
                             const JointsFittingParams& params,
                             int dofPerJoint = 6);
};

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
                                                      const SparseMatrix<float>& vertexInfluenceWeights);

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
                                                                                   const RigGeometry<float>* rigGeometry);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
