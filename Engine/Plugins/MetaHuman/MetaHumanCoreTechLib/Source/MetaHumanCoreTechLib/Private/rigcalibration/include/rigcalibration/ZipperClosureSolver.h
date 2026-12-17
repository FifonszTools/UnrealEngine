// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
/**
 * @file ZipperClosureSolver.h
 *
 * @brief Zipper closure class and the related parameters structures
 *
 * ZipperClosureSolver can be used to close the eyes or mouths after the auto rigging procedure.
 *
 * @author Vladimir Ostojic (vladimir.ostojic@3lateral.com)
 * @date 26.09.2023.
 */

#pragma once

#include <carbon/io/JsonIO.h>
#include <nrr/deformation_models/DeformationModelVertex.h>
#include <nls/functions/GatherFunction.h>
#include <nls/geometry/Polyline.h>
#include <nls/functions/PointSurfaceConstraintFunction.h>
#include <rig/RigGeometry.h>
#include <nls/geometry/CatmullRom.h>
#include <nls/solver/GaussNewtonSolver.h>
#include <nrr/VertexWeights.h>
#include <rigcalibration/JointRigOptimization.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * @brief ZipperClosureSolver class parameters for vertex deformation
 */
struct ZipperClosureParams
{
    int numIterations = 3; //!< number of iterations for the geometry fitting optimizer
    float vertexOffsetRegularization = 1.0f; //!< vertex offset regularization constraint weight
    float laplacianWeight = 150.0f; //!< Laplasian constraint weight
    float bendingWeight = 0.0f; //!< geometry bending constraint weight
    float strainWeight = 0.0f; //!< geometry strain constraint weight
    float defModelWeight = 1.0f; //!< weight for all geometry constraints cost (compared to closureConstraintWeight)
    float closureConstraintWeight = 300.0f; //!< zipper closure constraint cost weight (compared to defModelWeight)
    float penetration = 0.2f; //!< Penetration amount. Used to ensure intersection of the zipper surfaces
    float lowerZipperMovementPercentage = 0.5; //!< Ammount of movement done by the lower zipper when creating closure geometry
    //! Target on the opposite line is interpolated at the vertex x instead of snapped to the nearest of the resampled points
    bool interpolateTargetLine = false;
    //! > 0: the penetration offset of both lines scales with the signed up-component of the movement, saturating at this value;
    //! 0: original behaviour, offset only when the movement points up by more than 1e-5 (a vertex moving down gets none)
    float penetrationRamp = 0.0f;
    //! Weight, relative to the closure constraint, that keeps each vertex from sliding along the target line
    float tangentWeight = 0.0f;

    //! Whether any of interpolateTargetLine, penetrationRamp and tangentWeight is set
    bool UsesStabilityOptions() const { return interpolateTargetLine || (penetrationRamp > 0.0f) || (tangentWeight > 0.0f); }

    Configuration ToConfiguration() const;
    void SetFromConfiguration(const Configuration &configuration);
};

/**
 * @brief Structure to hold the pair of indices for the upper and lower zipper line
 */
struct ZipperVerticesIndices
{
    std::vector<int> upper;
    std::vector<int> lower;
};

/**
 * @brief Zipper closure class. Can be used to close eyes and mouth. Works only on head mesh on LOD0
 *
 * Class will firstly deform the geometry to close the zippers, and afterwards optimize the joints
 * to get the closest possible geometry.
 *
 * DefomrationModelVertex class is used to calculate the constraints of the deformed geometry (vertex offset, Laplacian, bending, ...).
 * This geometry constraints are added to the cost together with the cost of the zipper being not closed. This cost is used to calculate
 * the deformed vertices (geometry with the zipper closed). Gauss-Newton optimizer is used.
 *
 * JointRigFitting class is used to calculate the joints translations and rotations that will deform the input geometry
 * to match the deformed one. Gauss-Newton optimizer is used.
 *
 * @note Works only on head mesh on LOD0
 * @note Assumptions a zipper has to satisfy:
 *       - each line (lower, upper) is an ordered chain of at least 2 vertices; the penetration offset uses the
 *         distance to the neighbouring entries;
 *       - the zipper runs roughly along the x axis: the target on the opposite line is the point closest in x;
 *       - "lower" and "upper" are relative to the up vector, and only lines moving along it (the lower line)
 *         receive the penetration offset, unless ZipperClosureParams::penetrationRamp is set.
 *
 * The stability options of ZipperClosureParams (interpolateTargetLine, penetrationRamp, tangentWeight) are compiled
 * into separate instantiations of the solve (template argument WithStabilityOptions). Without them the closure runs
 * the WithStabilityOptions = false instantiation, whose source is the solve without the options: under /fp:fast even
 * dead or untaken new code in the shared functions changed the generated floating point code, and so the result of
 * configurations that do not use the options.
 */
template<class T>
class ZipperClosureSolver
{
private:
    std::unique_ptr<DeformationModelVertex<T>> m_pVertexDeformationModel; //!< Model used to calculate the mesh's vertex
                                                                          // deformation constraints
    std::unique_ptr<JointRigFitting<T>> m_pJointFitting; //!< Model used to optimize the joints with the goal of minimizing
                                                         // the difference compared
                                                         //!< to the geometry that closes the zipper

    std::vector<ZipperVerticesIndices> m_zippers; //!< Vector that holds the indices of the zippers
    std::vector<std::string> m_zipperNames; //!< Names of the zippers

    Eigen::Matrix<T, 3, -1> m_deformedVertices; //!< Vertices obtained after deforming the geometry to close the zipper

    Mesh<T> m_mesh; //!< Mesh the deformation model was built on; the reduced solve keys its cache on it
    Eigen::Matrix<T, 3, -1> m_restVertices; //!< Rest position the offsets are measured from

    dna::Reader *m_pDNAResource; //!< DNA file used to initialize the joints optimization
    std::shared_ptr<const RigGeometry<T>> m_pRigGeometry; //!< Rig geometry used to initialize the joints optimization

    Eigen::Vector3<T> m_upVector = Eigen::Vector3<T>(T(0), T(1), T(0)); //!< By default Y is the UP vector


public:
    ZipperClosureSolver() = default;
    ~ZipperClosureSolver() = default;

    ZipperClosureSolver(ZipperClosureSolver &&) = delete;
    ZipperClosureSolver(ZipperClosureSolver &) = delete;
    ZipperClosureSolver &operator=(ZipperClosureSolver &&) = delete;
    ZipperClosureSolver &operator=(const ZipperClosureSolver &) = delete;

    /**
     * @brief Setup the geometry deformation model that will be used as a reference for joints optimization.
     * @note The class will not optimize for rigid transformation
     *
     * @param[in] mesh                   - Starting mesh, used to initialize the vertex deformation model topology
     * @param[in] verticesRestPosition   - Rest position of vertices, used to initialize the vertex deformation model
     */
    void SetDeformationModelVertex(const Mesh<T> &mesh, const Eigen::Matrix<T, 3, -1> &verticesRestPosition);

    /**
     * @brief Change the up vector if the rig is not in default Y orientation
     *
     * @param[in] upVector   - up vector
     */
    void SetUpVector(const Eigen::Vector3<T> &upVector);

    /**
     * @brief Get the current UP vector. By default it should be Y up.
     *
     * @return upVector
     */
    const Eigen::Vector3<T> &GetUpVector() const;

    /**
     * @brief Add vertex indices for a new zipper
     *
     * @param[in] lower - Indices of the lower zipper line
     * @param[in] upper - Indices of the upper zipper line
     * @param[in] name  - Zipper name
     */
    void AddZipperIndices(const std::vector<int> &lower, const std::vector<int> &upper, const std::string &name);

    /**
     * @brief Add vertex indices for a new zipper
     *
     * @param[in] zipper - Zipper indices packed into ZipperVerticesIndices
     * @param[in] name  - Zipper name
     */
    void AddZipperIndices(const ZipperVerticesIndices &zipper, const std::string &name);

    /**
     * @brief Clears the existing zippers. Should be called when switching between eyes and mouth closure
     */
    void ClearZippers();

    /**
     * @brief Estimates the deformed geometry that fits the mesh with the closed zippers
     *
     * Vertex deformation model will be used internally to produce deformation constraint (vertex offset, strain, bending, Laplacian),
     * and the zipper closure constraint will be added to this. Zipper closure constraint should have larger weight than the
     * vertex deformation (e.g. 300 to 1). GaussNewtonSolver is used for optimization
     *
     * @param[in] params - Parameters used to setup the geometry deformation constraints
     * *
     * @return Deformed geometry with closed zippers
     */
    Eigen::Matrix<T, 3, -1> EstimateGeometry(const ZipperClosureParams &params);

    /**
     * @brief Setup the joint rig optimization model
     *
     * @param[in] dnaResource        - DNA resource that is used to setup the joint optimization
     * @param[in] rigGeometry        - Rig geometry model that is used to setup the joint optimization
     * @param[in] currentRigState    - Rig state used to get the
     */
    void SetJointRigOptimization(const std::shared_ptr<const RigGeometry<T>> &rigGeometry, const typename RigGeometry<T>::State &currentRigState);

    /**
     * @brief Optimize the joints so that the resulting mesh is the closes (w.r.t. given constraints) to the geometry with closed zippers
     *
     * @note Only the translation and rotation of the joints can be optimized, even if there are more degrees of freedom. Deltas for DOFs
     * that are not optimized will be set to zero
     *
     * @param[in] fittingMask       - Mask that selects the vertices that can be moved by the optimization
     * @param[in] params            - Joints optimization parameters
     * @param[in] dofPerJoint       - Number of degrees of freedom for joints. Used to navigate in the output array
     *
     * @return Joint deltas compared to current state of the joints
     */
    Eigen::VectorXf OptimizeJoints(const VertexWeights<T> &fittingMask, const JointsFittingParams &params, int dofPerJoint = 6);

    /**
     * @brief Utility function used to sort the indices of a zipper line so that the indexed vertices form a chain of closest neighbors
     * @note Must be called after the vertex deformation model was initialized
     *
     * @param[in] inputIndices        - Indices to be sorted
     * @param[in] startingVertexIndex - Index of the vertex that is the starting one
     *
     * @return Sorted array of indices
     */
    std::vector<int> SortIndicesByVertexProximity(const std::vector<int> &inputIndices, int startingVertexIndex);

private:
    /**
     * @brief Used to set the parameters of vertex deformation model
     *
     * @param[in] params Parameters used for model deformation
     */
    void SetDeformationModelVertexConfiguration(const ZipperClosureParams &params);

    /**
     * @brief Correspondences for one zipper line: where each of its vertices should go, and along
     *        which two directions the distance to that target is measured.
     *
     * Shared by both solve paths so the closure geometry is defined in exactly one place. The
     * general path turns these into PointSurfaceConstraintFunction cost terms; the reduced path
     * (see EstimateGeometryReduced) uses them directly to build its small dense system.
     *
     * The two normals are orthogonal to each other and both orthogonal to the target line, so
     * together they measure the full distance from the vertex to the line.
     */
    struct LineCorrespondences
    {
        Eigen::Matrix<T, 3, -1> targets;  //!< closest point on the target line, per source vertex
        Eigen::Matrix<T, 3, -1> normals;  //!< first direction the distance is measured along
        Eigen::Matrix<T, 3, -1> normals2; //!< second direction, orthogonal to the first
        Eigen::Vector<T, -1> weights;     //!< per-vertex weight, confidence times the closure weight
    };

    /**
     * @brief Find, for every source vertex, the closest point on the target line and the two
     *        directions the distance to it is measured along
     *
     * @param[in] src     - source vertices, one per column
     * @param[in] target  - target line
     * @param[in] weight  - closure constraint weight, scaled per vertex by the closest-point confidence
     */
    LineCorrespondences ComputeLineCorrespondences(const Eigen::Matrix<T, 3, -1> &src, const Polyline<T, 3> &target, T weight) const;

    /**
     * @brief Unit direction of the target line at the point closest to each source vertex, for the
     *        tangent constraint (ZipperClosureParams::tangentWeight)
     *
     * @param[in] src     - source vertices, one per column
     * @param[in] target  - target line
     */
    Eigen::Matrix<T, 3, -1> ComputeLineDirections(const Eigen::Matrix<T, 3, -1> &src, const Polyline<T, 3> &target) const;

    /**
     * @brief Whether EstimateGeometryReduced can be used for @p params
     *
     * It can when the deformation model's energy is quadratic in the vertex offsets and its matrix
     * does not depend on the expression - see the derivation above EstimateGeometryReduced.
     */
    bool CanUseReducedSolve(const ZipperClosureParams &params) const;

    /**
     * @brief Closure solve that exploits the structure of the problem; see the derivation in the .cpp
     *
     * Equivalent to EstimateGeometry's general path, to solver precision, but solves a dense system
     * of a few hundred unknowns per iteration instead of a sparse one over every vertex of the mesh.
     *
     * @param[in] params - same parameters as EstimateGeometry
     *
     * @tparam WithStabilityOptions - whether the stability options of @p params are applied (see the class note)
     *
     * @return Deformed geometry with closed zippers
     */
    template <bool WithStabilityOptions>
    Eigen::Matrix<T, 3, -1> EstimateGeometryReduced(const ZipperClosureParams &params);

    /**
     * @brief The original closure solve: a Gauss-Newton over every vertex offset of the mesh
     *
     * Used whenever CanUseReducedSolve says the reduced path does not apply.
     *
     * @tparam WithStabilityOptions - whether the stability options of @p params are applied (see the class note)
     */
    template <bool WithStabilityOptions>
    Eigen::Matrix<T, 3, -1> EstimateGeometryGeneral(const ZipperClosureParams &params);

    /**
     * @brief Create a constraint for the input zipper and add it to existing cost
     *
     * Method is used to create a constraint for the zipper closure. It will add the constraint to the input cost.
     * To construct the constraints, zipper lines are modeled as polylines. Target for one zipper line is the middle way
     * from its control points to the closest points in the opposite polyline (this target points are packed into polylines as well)
     * Finally, the cost is created in CalculateZipConstraint (distance from control points to closest points on the target polyline)
     *
     * @param[in]  zipperIndices - Indices of vertices that form the zipper (both lower and upper zipper line)
     * @param[in]  vertices      - Position of vertices (each column is one vertex)
     * @param[in]  weight        - Constraint weight
     * @param[in]  name          - Constraint name
     * @param[out] cost          - Cost to which the constraint will be added
     * @param[in] upperZipperMovenment          - Percentage of movement done by lower zipper when evaluating closure geometry
     * @param[in]  params        - Closure parameters; only the stability options are read, and only with WithStabilityOptions
     */
    template <bool WithStabilityOptions>
    void CreateClosureConstraint(const ZipperVerticesIndices &zipperIndices,
                                 const DiffDataMatrix<T, 3, -1> &vertices,
                                 const T weight,
                                 const std::string &name,
                                 const T penetration,
                                 Cost<T> &cost,
                                 T lowerZipperMovementPercentage,
                                 const ZipperClosureParams &params);

    /**
     * @brief Calculate the zipper closure constrint based on the source vertex and the target line (vertex should reach the line)
     *
     * @param[in]  src       - Surce vertices to be moved to the target line
     * @param[in]  target    - Target line
     * @param[in]  weight    - Constraint cost
     * @param[in]  name      - Constraint name
     * @param[out] cost      - Cost to wich the constraint will be added
     * @param[in]  tangentWeight - Weight, relative to @p weight, pulling each vertex along the line to its own target point
     *                             (one target line point per source vertex); only used with WithStabilityOptions
     */
    template <bool WithStabilityOptions>
    void CalculateZipConstraint(const DiffDataMatrix<T, 3, -1> &src, const Polyline<T, 3> &target, T weight, const std::string &name, Cost<T> &cost,
                                T tangentWeight);

    /**
     * @brief: Determine the target line that is in the middle of the source vertices and the destination polyline, with added penetration
     *
     * @note: It is assumed that x-direction is from the right to the left of the face, and that y-direction is upwards
     *
     * The closest point on a line to a given vertex should be above him, not the exact closest point to avoid bending to the sides.
     * Thus, to find the closest point on the polyline, the polyline is re-sampled (Catmull-Rom) and the point that is closes in
     * the x-direction to the current vertex is chosen (we know that the x-direction point form right to the left side of the face),
     * thus the closest point above the vertex.
     * To achieve better closure, a small penetration is added. This penetration is proportional to the distance to the closest zipper
     * neighbor of the vertex. Amount of penetration is dictated by m_penetration. The penetration should be in the desired movement
     * direction of the zipper (e.g. upwards for the lower zipper line), and as the function is not aware which zipper line is processed,
     * the moveUpwards (true for lower zipper) indicates the direction of the penetration
     *
     * @param[in] src            - Position of the vertices to be fitted to destination line
     * @param[in] dstIn          - Destination line
     * @param[in] moveUpwards    - Should the vertices move upwards or not (true for lower lip and lower eyelids)
     * @param[in] penetration          - Penetration of one zipper into another in cm (to ensure intersection)
     * @param[in] lowerZipperMovementPercentage          - Percentage of movement done by lower zipper when evaluating closure geometry
     * @param[in] params         - Closure parameters; interpolateTargetLine and penetrationRamp are read, only with WithStabilityOptions
     *
     * @return target line which is the middle between the source vertices and the destination line (with added penetration)
     */
    template <bool WithStabilityOptions>
    Polyline<T, 3> DetermineTargetLine(const Eigen::Matrix<T, 3, -1> &src,
                                       const Polyline<T, 3> &dstIn,
                                       bool moveUpwards,
                                       T penetration,
                                       T lowerZipperMovementPercentage,
                                       const ZipperClosureParams &params);
};

/**
 * @brief Class that is used to close zippers. It wraps the zipper closer solver
 */
template<class T>
class ZippperCloser
{
    std::unique_ptr<ZipperClosureSolver<T>> m_upZipperClosureSolver; //!< Solver for closing the zippers

    std::vector<ZipperVerticesIndices> m_zippers; //!< Vector that holds the indices of the zippers
    std::vector<std::string> m_zipperNames; //!< Names of the zippers

    dna::Reader *m_pDNAResource; //!< DNA file used to initialize the joints optimization in ZipperClosureSolver
    std::shared_ptr<const RigGeometry<T>> m_spRigGeometry; //!< Rig geometry used to initialize the joints optimization in
                                                           // ZipperClosureSolver

    Mesh<T> m_mesh; //!< Mesh used to initialize the vertex deformation in ZipperClosureSolver
    Eigen::Matrix<T, 3, -1> m_verticesRestPosition; //!< Vertices rest position used to initialize the vertex deformation in
    // ZipperClosureSolver

public:
    ZippperCloser() = default;
    ~ZippperCloser() = default;

    ZippperCloser(ZippperCloser &&) = delete;
    ZippperCloser(ZippperCloser &) = delete;
    ZippperCloser &operator=(ZippperCloser &&) = delete;
    ZippperCloser &operator=(const ZippperCloser &) = delete;

    /**
     * @brief Setup the closer
     * @note Existing zippers will be cleared
     *
     * Method just saves the needed resources and resets the existing zippers
     *
     * @param[in] pRigGeometry - Rig geometry, used to setup the joints optimization
     * @param[in] mesh - Mesh to be deformed, used to setup the vertices position optimization
     * @param[in] verticesRestPosition - Rest position of vertices, used to setup the vertices position optimization
     */
    void Setup(std::shared_ptr<RigGeometry<T>> pRigGeometry, const Mesh<T> &mesh, const Eigen::Matrix<T, 3, -1> &verticesRestPosition);

    /**
     * @brief Add a new pair of vertex indices that make a zipper
     *
     * @param[in] lowerZipperIndices - indices of vertices that make the lower part of the zipper
     * @param[in] upperZipperIndices - indices of vertices that make the upper part of the zipper
     * @param[in] zipperName         - name of the zipper
     */
    void AddZippersIndices(const std::vector<int> &lowerZipperIndices, const std::vector<int> &upperZipperIndices, std::string zipperName);

    /**
     * @brief Add a new pair of vertex indices that make a zipper
     *
     * @param[in] zipper        - structure holding the indices of the vertices that represent a zipper
     * @param[in] zipperName    - name of the zipper
     */
    void AddZippersIndices(const ZipperVerticesIndices &zipper, std::string zipperName);

    /**
     * @brief Clear the existing zippers
     */
    void ClearZippers();

    /**
     * @brief Evaluate the joint deltas and geometry deformation that corresponds to zippers being closed
     *
     * Firstly the geometry will be deformed to close the zippers, afterwards the joints will be
     * fitted to this target geometry
     *
     * @param[in] vertexDeformationParams   - parameter used to control the geometry deformation
     * @param[in] jointsMatchingParams      - parameter used to control the joints deformation
     * @param[in] currentRigState           - current rig state used for joints deformation
     * @param[in] fittingMask               - mask used to select/unselect vertices for joints fitting
     *
     * @return Tuple that contains the joint deltas and the deformed geometry
     */
    std::tuple<Eigen::Matrix<T, 3, -1>, Eigen::VectorXf> EvaluateClosure(const ZipperClosureParams &vertexDeformationParams,
                                                                         const JointsFittingParams &jointsMatchingParams,
                                                                         const typename RigGeometry<T>::State &currentRigState,
                                                                         const VertexWeights<T> &fittingMask,
                                                                         const Eigen::Vector3<T> &upVector);

    /**
     * @brief Evaluate the geometry deformation that corresponds to zippers being closed
     *
     * Resets the zipper closure solver and deforms the geometry
     *
     * @param[in] vertexDeformationParams   - parameter used to control the geometry deformation
     *
     * @return Deformed geometry
     */
    Eigen::Matrix<T, 3, -1> EvaluateClosureGeometry(const ZipperClosureParams &vertexDeformationParams, const Eigen::Vector3<T> &upVector);
};


/**
 * @brief Convenience class that is used to close eye zippers
 *
 * @deprecated Refinement no longer uses it; use ZippperCloser with the zippers of a ClosureDefinition.
 *
 * To use the class:
 *      1) Call Setup to setup the class
 *      2) Call SetEyelidIndices to provide the indices of the vertices that make the zipper
 *      3) Call EvaluateClosureGeometry to get the deformed geometry, or EvaluateClosure
 *         to get both the joint deltas and the deformed geometry
 */
template<class T>
class EyeCloser : public ZippperCloser<T>
{
public:
    EyeCloser() = default;
    ~EyeCloser() = default;

    EyeCloser(EyeCloser &&) = delete;
    EyeCloser(EyeCloser &) = delete;
    EyeCloser &operator=(EyeCloser &&) = delete;
    EyeCloser &operator=(const EyeCloser &) = delete;

    /**
     * @brief Adds the indices of the vertices that make the zipper
     *
     * @param[in] rightEyeLowerZipperIndices - indices of the lower part of the right eye zipper
     * @param[in] rightEyeUpperZipperIndices - indices of the upper part of the right eye zipper
     * @param[in] leftEyeLowerZipperIndices  - indices of the lower part of the left eye zipper
     * @param[in] leftEyeUpperZipperIndices  - indices of the upper part of the left eye zipper
     * @param[in] rightEyeZipperName         - right eye zipper name
     * @param[in] leftEyeZipperName          - left eye zipper name
     */
    void SetEyelidIndices(const std::vector<int> &rightEyeLowerZipperIndices,
                          const std::vector<int> &rightEyeUpperZipperIndices,
                          const std::vector<int> &leftEyeLowerZipperIndices,
                          const std::vector<int> &leftEyeUpperZipperIndices,
                          std::string rightEyeZipperName = "right_eye_zipper",
                          std::string leftEyeZipperName = "left_eye_zipper");
};

/**
 * @brief Convenience class that is used to close the lips zipper
 *
 * @deprecated Refinement no longer uses it; use ZippperCloser with the zippers of a ClosureDefinition.
 *
 * To use the class:
 *      1) Call Setup to setup the class
 *      2) Call SetLipsIndices to provide the indices of the vertices that make the zipper
 *      3) Call EvaluateClosureGeometry to get the deformed geometry, or EvaluateClosure
 *         to get both the joint deltas and the deformed geometry
 */
template<class T>
class LipsCloser : public ZippperCloser<T>
{
public:
    LipsCloser() = default;
    ~LipsCloser() = default;

    LipsCloser(LipsCloser &&) = delete;
    LipsCloser(LipsCloser &) = delete;
    LipsCloser &operator=(LipsCloser &&) = delete;
    LipsCloser &operator=(const LipsCloser &) = delete;

    /**
     * @brief Adds the indices of the vertices that make the zipper
     *
     * @param[in] lowerZipperIndices    - indices of the lower part of the zipper
     * @param[in] upperZipperIndices    - indices of the upper part of the zipper
     * @param[in] zipperName            - name of the zipper
     */
    void SetLipsIndices(const std::vector<int> &lowerZipperIndices,
                        const std::vector<int> &upperZipperIndices,
                        std::string zipperName = "lips_zipper");
};

/**
 * @brief Utility function for reading zipper line indices from a json file
 *
 * @param[in] pathToJson - path to json file
 * @param[in] zipperName - zipper line name
 *
 * @return Zipper indices that were read from json file
 */
std::vector<int> ReadZipperFromJson(const std::string pathToJson, const std::string zipperName);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
