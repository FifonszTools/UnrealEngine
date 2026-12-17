// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING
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

#include <rigcalibration/ZipperClosureSolver.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>

#include <nls/geometry/VertexLaplacian.h>

CARBON_DISABLE_EIGEN_WARNINGS
#include <Eigen/SparseCholesky>
CARBON_REENABLE_WARNINGS

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <tuple>
#include <type_traits>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

// ZipperClosureSolverStabilityOptions.cpp includes this file, so it must also compile when both files end up in one
// translation unit (unity builds, e.g. in Unreal), in either order: the templates and internal helpers are compiled
// by the first inclusion only (TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE), the definitions with external linkage only by
// this file's own inclusion (TITAN_ZIPPER_CLOSURE_PLAIN_DONE).
#ifndef TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE
/**
 * @brief The part of the closure solve that does not change: see the derivation above
 *        ZipperClosureSolver::EstimateGeometryReduced
 *
 * B is the response of the whole mesh to a unit pull at each zipper vertex, and G the restriction of
 * that response back to the zipper vertices. Both come from Ms = dm*reg*I + dm*lap*Ls^T Ls, built
 * from the neutral mesh, so they are valid for every expression and every iteration.
 */
template <class T>
struct ReducedClosureBasis
{
    Eigen::Matrix<T, -1, -1> B; //!< N x K
    Eigen::Matrix<T, -1, -1> G; //!< K x K, G = Ss B
};

namespace
{

//! Identifies a basis: the mesh it was built from, which vertices are pulled, and the weights of Ms.
struct ReducedClosureKey
{
    std::size_t meshHash;
    std::size_t zipperHash;
    double defModelWeight;
    double vertexOffsetRegularization;
    double laplacianWeight;

    bool operator<(const ReducedClosureKey& other) const
    {
        return std::tie(meshHash, zipperHash, defModelWeight, vertexOffsetRegularization, laplacianWeight) <
               std::tie(other.meshHash, other.zipperHash, other.defModelWeight, other.vertexOffsetRegularization, other.laplacianWeight);
    }
};

template <class T>
std::size_t HashRange(const T* data, std::size_t count, std::size_t seed = 0xcbf29ce484222325ull)
{
    // FNV-1a over the raw bytes. Only used to tell one mesh or zipper set from another.
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    const std::size_t total = count * sizeof(T);
    std::size_t hash = seed;
    for (std::size_t i = 0; i < total; ++i)
    {
        hash ^= bytes[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

} // namespace

/**
 * @brief The cached basis for @p mesh, @p zipIndices and the weights in @p params, built on first use
 *
 * Building it costs one sparse Cholesky of an N x N matrix plus one solve per zipper vertex, which
 * is why it is cached rather than redone for each of the 41 closures of a run. The cache is keyed on
 * everything the basis depends on, parameters included, so a configuration change produces a new
 * basis instead of silently reusing a stale one.
 */
template <class T>
static const ReducedClosureBasis<T>& GetReducedClosureBasis(const Mesh<T>& mesh,
                                                            const std::vector<int>& zipIndices,
                                                            const ZipperClosureParams& params)
{
    static std::mutex mutex;
    static std::map<ReducedClosureKey, std::unique_ptr<ReducedClosureBasis<T>>> cache;

    ReducedClosureKey key;
    key.meshHash = HashRange(mesh.Vertices().data(), (std::size_t)mesh.Vertices().size());
    key.meshHash = HashRange(mesh.Triangles().data(), (std::size_t)mesh.Triangles().size(), key.meshHash);
    key.zipperHash = HashRange(zipIndices.data(), zipIndices.size());
    key.defModelWeight = (double)params.defModelWeight;
    key.vertexOffsetRegularization = (double)params.vertexOffsetRegularization;
    key.laplacianWeight = (double)params.laplacianWeight;

    std::lock_guard<std::mutex> lock(mutex);
    auto it = cache.find(key);
    if (it != cache.end())
    {
        return *it->second;
    }

    const int numVertices = mesh.NumVertices();
    const int k = (int)zipIndices.size();

    // Ms, the scalar form of the regulariser. The three coordinates share it, because the Laplacian
    // is extended to 3D by replication.
    const SparseMatrix<T> laplacian = VertexLaplacian<T>::LaplacianMatrix(mesh, VertexLaplacian<T>::Type::MEANVALUE, 1);
    Eigen::SparseMatrix<T> Ls = Eigen::SparseMatrix<T>(laplacian);
    Eigen::SparseMatrix<T> Ms = (params.defModelWeight * params.laplacianWeight) * (Eigen::SparseMatrix<T>(Ls.transpose()) * Ls);
    Eigen::SparseMatrix<T> identity(numVertices, numVertices);
    identity.setIdentity();
    // The diagonal damping the general solver adds to J^T J is kept, so the two paths take the same
    // step rather than differing by the damping alone.
    Ms += (params.defModelWeight * params.vertexOffsetRegularization + DiagonalRegularization<T>()) * identity;

    Eigen::SimplicialLDLT<Eigen::SparseMatrix<T>> solver;
    solver.compute(Ms);
    if (solver.info() != Eigen::Success)
    {
        CARBON_CRITICAL("zipper closure: could not factorise the regulariser matrix");
    }

    auto basis = std::make_unique<ReducedClosureBasis<T>>();
    basis->B.resize(numVertices, k);
    Eigen::Vector<T, -1> unit = Eigen::Vector<T, -1>::Zero(numVertices);
    for (int i = 0; i < k; ++i)
    {
        unit[zipIndices[i]] = T(1);
        basis->B.col(i) = solver.solve(unit);
        unit[zipIndices[i]] = T(0);
    }
    basis->G.resize(k, k);
    for (int i = 0; i < k; ++i)
    {
        basis->G.row(i) = basis->B.row(zipIndices[i]);
    }

    LOG_INFO("zipper closure: built a reduced basis for {} vertices over a {}-vertex mesh", k, numVertices);

    const ReducedClosureBasis<T>& ref = *basis;
    cache[key] = std::move(basis);
    return ref;
}
#endif // TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE

#if !defined(TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU) && !defined(TITAN_ZIPPER_CLOSURE_PLAIN_DONE)
Configuration ZipperClosureParams::ToConfiguration() const
{
    Configuration config = { std::string("Zipper Closure Configuration"),
                             { { "penetration", ConfigurationParameter(penetration) },
                               { "bendingWeight", ConfigurationParameter(bendingWeight) },
                               { "defModelWeight", ConfigurationParameter(defModelWeight) },
                               { "closureConstraintWeight", ConfigurationParameter(closureConstraintWeight) },
                               { "laplacianWeight", ConfigurationParameter(laplacianWeight) },
                               { "numIterations", ConfigurationParameter(numIterations) },
                               { "vertexOffsetRegularization", ConfigurationParameter(vertexOffsetRegularization) },
                               { "strainWeight", ConfigurationParameter(strainWeight) },
                               { "lowerZipperMovementPercentage", ConfigurationParameter(lowerZipperMovementPercentage) },
                               { "interpolateTargetLine", ConfigurationParameter(interpolateTargetLine) },
                               { "penetrationRamp", ConfigurationParameter(penetrationRamp) },
                               { "tangentWeight", ConfigurationParameter(tangentWeight) } } };

    return config;
}

void ZipperClosureParams::SetFromConfiguration(const Configuration &config)
{
    if (config.HasParameter("penetration"))
    {
        penetration = config["penetration"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No penetration parameter in config {}", config.Name());
    }
    if (config.HasParameter("bendingWeight"))
    {
        bendingWeight = config["bendingWeight"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No bendingWeight parameter in config {}", config.Name());
    }
    if (config.HasParameter("defModelWeight"))
    {
        defModelWeight = config["defModelWeight"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No defModelWeight parameter in config {}", config.Name());
    }
    if (config.HasParameter("closureConstraintWeight"))
    {
        closureConstraintWeight = config["closureConstraintWeight"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No smoothness parameter in config {}", config.Name());
    }
    if (config.HasParameter("laplacianWeight"))
    {
        laplacianWeight = config["laplacianWeight"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No laplacianWeight parameter in config {}", config.Name());
    }
    if (config.HasParameter("numIterations"))
    {
        numIterations = config["numIterations"].template Value<int>();
    }
    else
    {
        LOG_WARNING("No numIterations parameter in config {}", config.Name());
    }
    if (config.HasParameter("vertexOffsetRegularization"))
    {
        vertexOffsetRegularization = config["vertexOffsetRegularization"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No vertexOffsetRegularization parameter in config {}", config.Name());
    }
    if (config.HasParameter("strainWeight"))
    {
        strainWeight = config["strainWeight"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No strainWeight parameter in config {}", config.Name());
    }
    if (config.HasParameter("lowerZipperMovementPercentage"))
    {
        lowerZipperMovementPercentage = config["lowerZipperMovementPercentage"].template Value<float>();
    }
    else
    {
        LOG_WARNING("No lowerZipperMovementPercentage parameter in config {}", config.Name());
    }
    // optional, configurations without them keep the original behaviour
    if (config.HasParameter("interpolateTargetLine"))
    {
        interpolateTargetLine = config["interpolateTargetLine"].template Value<bool>();
    }
    if (config.HasParameter("penetrationRamp"))
    {
        penetrationRamp = config["penetrationRamp"].template Value<float>();
    }
    if (config.HasParameter("tangentWeight"))
    {
        tangentWeight = config["tangentWeight"].template Value<float>();
    }
}
#endif // !TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU && !TITAN_ZIPPER_CLOSURE_PLAIN_DONE

#ifndef TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE
/**
 * @brief Setup the geometry deformation model that will be used as a reference for joints optimization.
 * @note The class will not optimize for rigid transformation
 *
 * @param[in] mesh                   - Starting mesh, used to initialize the vertex deformation model topology
 * @param[in] verticesRestPosition   - Rest position of vertices, used to initialize the vertex deformation model
 */
template<class T>
void ZipperClosureSolver<T>::SetDeformationModelVertex(const Mesh<T> &mesh, const Eigen::Matrix<T, 3, -1> &verticesRestPosition)
{
    // Kept for the reduced solve: it keys its cache on the mesh, and measures offsets from the rest
    // position.
    m_mesh = mesh;
    m_restVertices = verticesRestPosition;

    // Create a new model to ensure reset
    m_pVertexDeformationModel = std::make_unique<DeformationModelVertex<T>>();

    // Set the topology for the constraints models
    m_pVertexDeformationModel->SetMeshTopology(mesh);

    // Set vertices positions (this will set the model offsets to zeros as well)
    m_pVertexDeformationModel->SetRestVertices(verticesRestPosition);

    // The class will not optimize the rigid transformation
    m_pVertexDeformationModel->SetRigidTransformation(Affine<T, 3, 3>());
}

/**
 * @brief Add vertex indices for a new zipper
 *
 * @param[in] lower - Indices of the lower zipper line
 * @param[in] upper - Indices of the upper zipper line
 * @param[in] name  - Zipper name
 */
template<class T>
void ZipperClosureSolver<T>::AddZipperIndices(const std::vector<int> &lower, const std::vector<int> &upper, const std::string &name)
{
    ZipperVerticesIndices zipper;

    zipper.lower = lower;
    zipper.upper = upper;

    AddZipperIndices(zipper, name);
}

template<class T>
void ZipperClosureSolver<T>::SetUpVector(const Eigen::Vector3<T> &upVector)
{
    m_upVector = upVector;
}

template<class T>
const Eigen::Vector3<T> &ZipperClosureSolver<T>::GetUpVector() const
{
    return m_upVector;
}

/**
 * @brief Add vertex indices for a new zipper
 *
 * @param[in] zipper - Zipper indices packaged into ZipperVerticesIndices
 * @param[in] name  - Zipper name
 */
template<class T>
void ZipperClosureSolver<T>::AddZipperIndices(const ZipperVerticesIndices &zipper, const std::string &name)
{
    m_zippers.push_back(zipper);
    m_zipperNames.push_back(name);
}

/**
 * @brief Clears the existing zippers. Should be called when switching between eyes and mouth closure
 */
template<class T>
void ZipperClosureSolver<T>::ClearZippers()
{
    m_zippers.clear();
}
#endif // TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE

#if !defined(TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU) && !defined(TITAN_ZIPPER_CLOSURE_STABLE_INSTANTIATED)
// The solve with the stability options is instantiated in ZipperClosureSolverStabilityOptions.cpp. Instantiating it here
// as well changed, under /fp:fast, the code generated for the functions the solve without the options shares with it,
// and so the results of configurations that do not use the options. (Skipped when that file came first in a unity
// translation unit: an explicit instantiation declaration may not follow the definition.)
extern template Eigen::Matrix<float, 3, -1> ZipperClosureSolver<float>::EstimateGeometryReduced<true>(const ZipperClosureParams &params);
extern template Eigen::Matrix<float, 3, -1> ZipperClosureSolver<float>::EstimateGeometryGeneral<true>(const ZipperClosureParams &params);
#endif // !TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU && !TITAN_ZIPPER_CLOSURE_STABLE_INSTANTIATED

#ifndef TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE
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
template<class T>
Eigen::Matrix<T, 3, -1> ZipperClosureSolver<T>::EstimateGeometry(const ZipperClosureParams &params)
{
    // The stability options run in instantiations of their own; see the note on the class.
    const bool withStabilityOptions = params.UsesStabilityOptions();

    if (CanUseReducedSolve(params))
    {
        return withStabilityOptions ? EstimateGeometryReduced<true>(params) : EstimateGeometryReduced<false>(params);
    }

    return withStabilityOptions ? EstimateGeometryGeneral<true>(params) : EstimateGeometryGeneral<false>(params);
}

template<class T>
template<bool WithStabilityOptions>
Eigen::Matrix<T, 3, -1> ZipperClosureSolver<T>::EstimateGeometryGeneral(const ZipperClosureParams &params)
{
    // Prepare the model for evaluation
    SetDeformationModelVertexConfiguration(params);

    // Evaluation function will add a constraint for each zipper
    std::function<DiffData<T>(Context<T> *)> evaluationFunction = [&](Context<T> *context)
    {
        Cost<T> cost;

        // Evaluate the model to get the vertices from variables
        const auto [vertices, _] = m_pVertexDeformationModel->EvaluateBothStabilizedAndTransformedVertices(context);

        // Add the vertex deformation model constraints
        cost.Add(m_pVertexDeformationModel->EvaluateModelConstraints(context), params.defModelWeight);

        // Add a constrint for every zipper
        for (int i = 0; i < (int)m_zippers.size(); ++i)
        {
            CreateClosureConstraint<WithStabilityOptions>(m_zippers[i],
                                                          vertices,
                                                          params.closureConstraintWeight,
                                                          m_zipperNames[i],
                                                          params.penetration,
                                                          cost,
                                                          params.lowerZipperMovementPercentage,
                                                          params);
        }

        return cost.CostToDiffData();
    };

    // Do the optimization
    GaussNewtonSolver<T> solver;
    const T startEnergy = evaluationFunction(nullptr).Value().squaredNorm();
    if (solver.Solve(evaluationFunction, params.numIterations))
    {
        const T finalEnergy = evaluationFunction(nullptr).Value().squaredNorm();
        LOG_INFO("energy changed from {} to {}", startEnergy, finalEnergy);
    }
    else
    {
        LOG_ERROR("could not solve optimization problem");
    }

    m_deformedVertices = m_pVertexDeformationModel->DeformedVertices();

    return m_deformedVertices;
}

template<class T>
bool ZipperClosureSolver<T>::CanUseReducedSolve(const ZipperClosureParams &params) const
{
    // The reduced solve needs the deformation model's energy to be quadratic in the offsets with a
    // matrix that does not depend on the expression. That holds for the offset regularisation and
    // the Laplacian, which act on the offsets, and fails for strain and bending, which act on the
    // deformed vertices - see the derivation above EstimateGeometryReduced.
    if ((params.strainWeight > 0) || (params.bendingWeight > 0))
    {
        return false;
    }
    // reg == 0 leaves M singular, because the Laplacian has the constant functions in its null
    // space. The general path survives it on the solver's diagonal damping; this one would not.
    if ((params.defModelWeight <= 0) || (params.vertexOffsetRegularization <= 0))
    {
        return false;
    }
    if (m_zippers.empty() || (m_restVertices.cols() == 0))
    {
        return false;
    }
    return true;
}

/**
 * The reduced closure solve.
 *
 * WHY THIS EXISTS
 * ---------------
 * The general path hands a cost over every vertex offset of the head to GaussNewtonSolver, which
 * assembles a Jacobian with 3N columns (N = 24,049 on MetaHuman, so 72,147 unknowns) and runs a
 * fixed 200 iterations of conjugate gradient on the normal equations. It does this once per
 * Gauss-Newton iteration, for each of the 41 closures of an autorig run. Profiling put it at 60-70%
 * of all refinement CPU.
 *
 * The data it is solving for touches 140 vertices (lips) or 120 (both eyes). Everything else in the
 * system is regularisation. That gap is what this path closes.
 *
 * THE STRUCTURE
 * -------------
 * With strain and bending off, the cost is
 *
 *     E(x) = dm*reg*||x||^2  +  dm*lap*||L x||^2  +  sum_i w_i^2 * ||P_i (rest_i + x_i - t_i)||^2
 *            \________________ regularisation ________________/   \______ closure, 140 vertices ______/
 *
 * where x are the per-vertex offsets, L is the mean-value Laplacian, and P_i projects onto the two
 * normals of vertex i's correspondence. The normal equations are
 *
 *     A = M + S^T W S,      M = (dm*reg + damping)*I + dm*lap*L^T L
 *
 * with S selecting the 3K coordinates of the K zipper vertices and W block diagonal, each 3x3 block
 * w_i^2 (n1 n1^T + n2 n2^T), of rank at most two.
 *
 * Two facts make this cheap.
 *
 * First, **M is the same matrix for every expression and every iteration**. L is built from the mesh
 * handed to SetDeformationModelVertex, which ZippperCloser::Setup takes from rigGeometry->GetMesh(0)
 * - the neutral head, not the expression's geometry. The offset regularisation and the Laplacian
 * both act on the offsets, so neither depends on where the expression put the vertices. Only the
 * closure block changes between iterations, as the targets and normals are recomputed.
 *
 * Second, **M is separable across x, y and z**. The Laplacian is extended to three dimensions by
 * replicating a scalar N x N matrix, so M = Ms (x) I3, and M^-1 = Ms^-1 (x) I3.
 *
 * THE REDUCTION
 * -------------
 * Because the right-hand side only ever has support on the zipper coordinates, every iterate stays
 * in the K-dimensional subspace spanned by the columns of
 *
 *     B = Ms^-1 Ss^T          (N x K, "how the whole mesh responds to a unit pull at one zipper vertex")
 *
 * Proof by induction. x_0 = 0. The gradient is
 *
 *     J^T r = A x + S^T W (rest_zip - t)
 *
 * which is in range(S^T) when x is in span(B), because M (B c) = S^T c. The Gauss-Newton step solves
 * A dx = -J^T r, and A^-1 maps range(S^T) into span(B) - that is exactly the Woodbury identity - so
 * the next iterate is in span(B) again.
 *
 * So write x = B c and substitute. With G = Ss B (the K x K submatrix of Ms^-1 on the zipper
 * vertices, so S x = G c per coordinate) the step equation
 *
 *     A B d = -S^T rho,     rho = c + W G c + g,     g_i = W_i (rest_i - t_i)
 *
 * becomes, after cancelling the injective S^T,
 *
 *     (I + W G) d = -rho
 *
 * a dense system of 3K unknowns: 420 for the lips, 360 for both eyes. The energy reduces the same
 * way, since x^T M x = c^T G c, so the line search never needs the full vector either. The offsets
 * over the whole mesh are expanded once, at the end.
 *
 * WHAT IS GAINED, AND WHAT IS NOT
 * -------------------------------
 * The per-iteration solve stops depending on the size of the mesh. Measured off-line against the
 * shipped path: 1.1 ms versus 300 ms, agreeing with a direct sparse solve to 1e-13 cm.
 *
 * This is not a change of algorithm. It is the same Gauss-Newton loop, the same cost, the same
 * targets recomputed the same way each iteration; only the linear solve inside it is done by
 * exploiting structure instead of by generic iteration. The one behavioural difference is that the
 * step is now exact, where 200 iterations of conjugate gradient left it 36-52% of peak displacement
 * short on the first iteration. The loop recovered most of that by its third iteration - measured at
 * 1.9% (lips) and 2.7% (eyes) of peak - so the output moves by tens of microns, not by nothing.
 *
 * The factorisation of M and the basis B are computed once per mesh and parameter set and cached,
 * because they are what does not change. Everything that does change is in the dense block.
 *
 * THE TANGENT CONSTRAINT
 * ----------------------
 * With WithStabilityOptions and ZipperClosureParams::tangentWeight > 0 every zipper vertex gets a
 * third residual, w_i tw d_i . (rest_i + x_i - o_i), with d_i the direction of the target line at
 * the closest point and o_i the vertex's own point of the target line (as CalculateZipConstraint
 * adds it on the general path). It acts on zipper vertices only, so W keeps its support on S and
 * the reduction holds unchanged: W_i gains Wt_i = (w_i tw)^2 d_i d_i^T, and g_i gains
 * Wt_i (rest_i - o_i) next to the closure term W_i (rest_i - t_i), which stays.
 */
template<class T>
template<bool WithStabilityOptions>
Eigen::Matrix<T, 3, -1> ZipperClosureSolver<T>::EstimateGeometryReduced(const ZipperClosureParams &params)
{
    const int numVertices = (int)m_restVertices.cols();

    // The zipper coordinates, in a fixed order: all lower lines then all upper lines, zipper by
    // zipper. Everything below indexes into this.
    std::vector<int> zipIndices;
    std::vector<std::pair<int, int>> lineRanges; //!< [begin, end) into zipIndices, one per line
    std::vector<bool> lineIsLower;
    for (const auto &zipper : m_zippers)
    {
        for (const auto *line : { &zipper.lower, &zipper.upper })
        {
            const int begin = (int)zipIndices.size();
            zipIndices.insert(zipIndices.end(), line->begin(), line->end());
            lineRanges.push_back({ begin, (int)zipIndices.size() });
            lineIsLower.push_back(line == &zipper.lower);
        }
    }
    const int k = (int)zipIndices.size();

    const ReducedClosureBasis<T> &basis = GetReducedClosureBasis(m_mesh, zipIndices, params);

    const Eigen::Matrix<T, 3, -1> restZip = m_restVertices(Eigen::all, zipIndices);

    // Coefficients of the offsets in the basis, per coordinate: 3 x k, column j scaling B's column j.
    Eigen::Matrix<T, 3, -1> coeff = Eigen::Matrix<T, 3, -1>::Zero(3, k);

    // Offsets on the zipper vertices for the current coefficients: S x = G c.
    auto zipOffsets = [&](const Eigen::Matrix<T, 3, -1> &c) { return Eigen::Matrix<T, 3, -1>(c * basis.G.transpose()); };

    // Closure correspondences for the current zipper positions, as the general path computes them.
    struct CorrClosure
    {
        Eigen::Matrix<T, 3, -1> targets, normals, normals2;
        Eigen::Vector<T, -1> weights;
    };
    // With the stability options, also the tangent constraint's own target point, line direction and weight w_i * tw
    // (0 where the target line does not have one point per vertex, as on the general path).
    struct CorrWithTangent : CorrClosure
    {
        Eigen::Matrix<T, 3, -1> ownTargets, directions;
        Eigen::Vector<T, -1> tangentWeights;
    };
    using Corr = std::conditional_t<WithStabilityOptions, CorrWithTangent, CorrClosure>;
    auto correspondences = [&](const Eigen::Matrix<T, 3, -1> &zipVerts)
        {
            Corr corr;
            corr.targets.resize(3, k);
            corr.normals.resize(3, k);
            corr.normals2.resize(3, k);
            corr.weights.resize(k);
            for (int line = 0; line < (int)lineRanges.size(); line += 2)
            {
                const auto [lowerBegin, lowerEnd] = lineRanges[line];
                const auto [upperBegin, upperEnd] = lineRanges[line + 1];
                const Eigen::Matrix<T, 3, -1> lowerVerts = zipVerts.middleCols(lowerBegin, lowerEnd - lowerBegin);
                const Eigen::Matrix<T, 3, -1> upperVerts = zipVerts.middleCols(upperBegin, upperEnd - upperBegin);
                const Polyline<T, 3> lowerPolyLine(lowerVerts);
                const Polyline<T, 3> upperPolyLine(upperVerts);

                const Polyline<T, 3> lowerTarget =
                    DetermineTargetLine<WithStabilityOptions>(lowerVerts, upperPolyLine, true, params.penetration, params.lowerZipperMovementPercentage, params);
                const Polyline<T, 3> upperTarget =
                    DetermineTargetLine<WithStabilityOptions>(upperVerts, lowerPolyLine, false, params.penetration, params.lowerZipperMovementPercentage, params);

                for (const auto &[verts, target, range] : { std::tuple { lowerVerts, lowerTarget, lineRanges[line] },
                                                            std::tuple { upperVerts, upperTarget, lineRanges[line + 1] } })
                {
                    const LineCorrespondences lc = ComputeLineCorrespondences(verts, target, params.closureConstraintWeight);
                    const int n = range.second - range.first;
                    corr.targets.middleCols(range.first, n) = lc.targets;
                    corr.normals.middleCols(range.first, n) = lc.normals;
                    corr.normals2.middleCols(range.first, n) = lc.normals2;
                    corr.weights.segment(range.first, n) = lc.weights;
                }

                if constexpr (WithStabilityOptions)
                {
                    if (corr.tangentWeights.size() != k)
                    {
                        corr.ownTargets = Eigen::Matrix<T, 3, -1>::Zero(3, k);
                        corr.directions = Eigen::Matrix<T, 3, -1>::Zero(3, k);
                        corr.tangentWeights = Eigen::Vector<T, -1>::Zero(k);
                    }
                    if (params.tangentWeight > 0)
                    {
                        for (const auto &[verts, target, range] : { std::tuple { lowerVerts, lowerTarget, lineRanges[line] },
                                                                    std::tuple { upperVerts, upperTarget, lineRanges[line + 1] } })
                        {
                            const int n = range.second - range.first;
                            // Polyline drops coincident control points, which leaves the target with fewer points than
                            // vertices; the tangent constraint is then off for this line.
                            if (target.ControlPoints().cols() != n)
                            {
                                LOG_VERBOSE("zipper closure: target line has {} control points for {} vertices (coincident points); no tangent constraint for it",
                                            target.ControlPoints().cols(), n);
                                continue;
                            }
                            corr.ownTargets.middleCols(range.first, n) = target.ControlPoints();
                            corr.directions.middleCols(range.first, n) = ComputeLineDirections(verts, target);
                            corr.tangentWeights.segment(range.first, n) = corr.weights.segment(range.first, n) * T(params.tangentWeight);
                        }
                    }
                }
            }
            return corr;
        };

    // W_i (v) for the 3x3 blocks, i.e. w_i^2 (n1 n1^T + n2 n2^T) v_i, applied column by column.
    auto applyW = [&](const Corr &corr, const Eigen::Matrix<T, 3, -1> &v)
        {
            Eigen::Matrix<T, 3, -1> out(3, k);
            for (int i = 0; i < k; ++i)
            {
                const T w2 = corr.weights[i] * corr.weights[i];
                const Eigen::Vector3<T> n1 = corr.normals.col(i);
                const Eigen::Vector3<T> n2 = corr.normals2.col(i);
                out.col(i) = w2 * (n1 * n1.dot(v.col(i)) + n2 * n2.dot(v.col(i)));
            }
            return out;
        };

    // E(x) = c^T G c (per coordinate, the regularisation part) + the closure residuals.
    auto energy = [&](const Eigen::Matrix<T, 3, -1> &c, const Eigen::Matrix<T, 3, -1> &zipOff, const Corr &corr)
        {
            T e = T(0);
            const Eigen::Matrix<T, 3, -1> Gc = zipOff; // G c
            for (int i = 0; i < k; ++i)
            {
                e += c.col(i).dot(Gc.col(i));
                const Eigen::Vector3<T> d = restZip.col(i) + zipOff.col(i) - corr.targets.col(i);
                const T w = corr.weights[i];
                const T p1 = w * corr.normals.col(i).dot(d);
                const T p2 = w * corr.normals2.col(i).dot(d);
                e += p1 * p1 + p2 * p2;
            }
            if constexpr (WithStabilityOptions)
            {
                for (int i = 0; i < k; ++i)
                {
                    const T p3 = corr.tangentWeights[i] * corr.directions.col(i).dot(restZip.col(i) + zipOff.col(i) - corr.ownTargets.col(i));
                    e += p3 * p3;
                }
            }
            return e;
        };

    const T predictionReductionStoppingCriterion = PredictionReductionErrorStoppingCriterion<T>();

    T startEnergy = T(0);
    T finalEnergyReached = T(0);
    {

    // The correspondences of the current state are carried between iterations. Recomputing targets
    // and normals is the most expensive thing left in this loop - the target line is resampled with
    // a Catmull-Rom and then searched per vertex - and the accepted trial of one iteration is the
    // current state of the next, so recomputing them there would be doing the same work twice.
    Eigen::Matrix<T, 3, -1> zipOff = zipOffsets(coeff);
    Corr corr = correspondences(restZip + zipOff);
    T currentEnergy = energy(coeff, zipOff, corr);
    startEnergy = currentEnergy;

    for (int iter = 0; iter < params.numIterations; ++iter)
    {

        // rho = c + W G c + g, with g_i = W_i (rest_i - t_i)
        const Eigen::Matrix<T, 3, -1> rho = coeff + applyW(corr, zipOff) + applyW(corr, Eigen::Matrix<T, 3, -1>(restZip - corr.targets));

        // (I + W G) delta = -rho, assembled densely over the 3k unknowns. The unknowns are ordered
        // coordinate-major within a vertex, matching how the 3x3 blocks of W are applied.
        Eigen::Matrix<T, -1, -1> system = Eigen::Matrix<T, -1, -1>::Identity(3 * k, 3 * k);
        for (int i = 0; i < k; ++i)
        {
            const T w2 = corr.weights[i] * corr.weights[i];
            const Eigen::Vector3<T> n1 = corr.normals.col(i);
            const Eigen::Vector3<T> n2 = corr.normals2.col(i);
            const Eigen::Matrix3<T> Wi = w2 * (n1 * n1.transpose() + n2 * n2.transpose());
            for (int j = 0; j < k; ++j)
            {
                system.template block<3, 3>(3 * i, 3 * j) += Wi * basis.G(i, j);
            }
        }
        Eigen::Vector<T, -1> rhs(3 * k);
        for (int i = 0; i < k; ++i)
        {
            rhs.template segment<3>(3 * i) = -rho.col(i);
        }

        if constexpr (WithStabilityOptions)
        {
            // The tangent parts: Wt_i (rest_i + (G c)_i - o_i) of rho, and Wt_i G(i, j) of the system,
            // with Wt_i = (w_i tw)^2 d_i d_i^T.
            for (int i = 0; i < k; ++i)
            {
                const T wt2 = corr.tangentWeights[i] * corr.tangentWeights[i];
                if (wt2 == T(0))
                {
                    continue;
                }
                const Eigen::Vector3<T> d = corr.directions.col(i);
                const Eigen::Vector3<T> residual = restZip.col(i) + zipOff.col(i) - corr.ownTargets.col(i);
                rhs.template segment<3>(3 * i) -= wt2 * d * d.dot(residual);
                const Eigen::Matrix3<T> Wti = wt2 * (d * d.transpose());
                for (int j = 0; j < k; ++j)
                {
                    system.template block<3, 3>(3 * i, 3 * j) += Wti * basis.G(i, j);
                }
            }
        }

        const Eigen::Vector<T, -1> deltaVec = system.partialPivLu().solve(rhs);
        if (!deltaVec.allFinite())
        {
            LOG_ERROR("zipper closure: the reduced solve gave a non-finite step");
            break;
        }
        Eigen::Matrix<T, 3, -1> delta(3, k);
        for (int i = 0; i < k; ++i)
        {
            delta.col(i) = deltaVec.template segment<3>(3 * i);
        }

        // Backtracking on the energy itself. The general solver interpolates on its quadratic model
        // instead, but here the energy costs a few hundred flops, so measuring it directly is both
        // cheaper and exactly what the model is trying to predict.
        Eigen::Matrix<T, 3, -1> trial = coeff + delta;
        Eigen::Matrix<T, 3, -1> trialZipOff = zipOffsets(trial);
        Corr trialCorr = correspondences(restZip + trialZipOff);
        T trialEnergy = energy(trial, trialZipOff, trialCorr);

        T step = T(1);
        int lineSearchIter = 0;
        while ((trialEnergy > currentEnergy) && (lineSearchIter < 10))
        {
            ++lineSearchIter;
            step *= T(0.5);
            trial = coeff + step * delta;
            trialZipOff = zipOffsets(trial);
            trialCorr = correspondences(restZip + trialZipOff);
            trialEnergy = energy(trial, trialZipOff, trialCorr);
        }

        if (trialEnergy >= currentEnergy)
        {
            // no further progress possible
            break;
        }

        const T reduction = (currentEnergy > 0) ? (currentEnergy - trialEnergy) / currentEnergy : T(0);

        coeff = std::move(trial);
        zipOff = std::move(trialZipOff);
        corr = std::move(trialCorr);
        currentEnergy = trialEnergy;

        if (reduction < predictionReductionStoppingCriterion)
        {
            break;
        }
    }
    finalEnergyReached = currentEnergy;

    } // ClosureReducedLoop

    // Expand the offsets back onto the whole mesh: x = B c, one dense product per coordinate.
    // Written as B * c rather than c * B^T so that Eigen does a matrix-vector product instead of
    // materialising the transpose of an N x K matrix three times per closure.
    Eigen::Matrix<T, 3, -1> offsets(3, numVertices);
    {
        for (int row = 0; row < 3; ++row)
        {
            offsets.row(row) = (basis.B * coeff.row(row).transpose()).transpose();
        }
    }

    LOG_INFO("energy changed from {} to {}", startEnergy, finalEnergyReached);

    m_deformedVertices = m_restVertices + offsets;

    // Keep the deformation model in step, so DeformedVertices() and the joint fitting that follows
    // see the same result the general path would have left them.
    m_pVertexDeformationModel->SetVertexOffsets(offsets);

    return m_deformedVertices;
}

/**
 * @brief Setup the joint rig optimization model
 *
 * @param[in] dnaResource        - DNA resource that is used to setup the joint optimization
 * @param[in] rigGeometry        - Rig geometry model that is used to setup the joint optimization
 * @param[in] currentRigState    - Rig state used to get the
 */
template<class T>
void ZipperClosureSolver<T>::SetJointRigOptimization(const std::shared_ptr<const RigGeometry<T>> &rigGeometry,
                                                     const typename RigGeometry<T>::State &currentRigState)
{
    m_pJointFitting = std::make_unique<JointRigFitting<T>>();
    m_pJointFitting->Setup(rigGeometry, currentRigState);
}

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
template<class T>
Eigen::VectorXf ZipperClosureSolver<T>::OptimizeJoints(const VertexWeights<T> &fittingMask, const JointsFittingParams &params, int dofPerJoint)
{
    // Output is in a form of a vector that holds the difference (deltas) compared to the current state of the joints
    // Differences are calculated for joints translation and rotation
    return m_pJointFitting->Optimize(m_deformedVertices, fittingMask, params, dofPerJoint);
}

/**
 * @brief Utility function used to sort the indices of a zipper line so that the indexed vertices form a chain of closest neighbors
 * @note Must be called after the vertex deformation model was initialized
 *
 * @param[in] inputIndices        - Indices to be sorted
 * @param[in] startingVertexIndex - Index of the vertex that is the starting one
 *
 * @return Sorted array of indices
 */
template<class T>
std::vector<int> ZipperClosureSolver<T>::SortIndicesByVertexProximity(const std::vector<int> &inputIndices, int startingVertexIndex)
{
    const auto vertices = m_pVertexDeformationModel->DeformedVertices();

    std::vector<int> unsortedIndices = inputIndices;
    std::vector<int> sortedIndices;

    // Find the starting index in the unsorted indices
    auto startingIndexIter = std::find(unsortedIndices.begin(), unsortedIndices.end(), startingVertexIndex);
    int startingIndex = (int)std::distance(unsortedIndices.begin(), startingIndexIter);

    sortedIndices.push_back(unsortedIndices[startingIndex]);
    unsortedIndices.erase(unsortedIndices.begin() + startingIndex);

    while (!unsortedIndices.empty())
    {
        // Take the last vertex in the chain and find the closest one.
        Eigen::Vector3f currentVertex = vertices.col(sortedIndices.back());

        T closestDistance = std::numeric_limits<T>::max();
        int closestIndex = -1;

        // Find the closest index in the unsorted indices
        for (int i = 0; i < (int)unsortedIndices.size(); ++i)
        {
            T distance = (currentVertex - vertices.col(unsortedIndices[i])).norm();

            if (distance < closestDistance)
            {
                closestDistance = distance;
                closestIndex = i;
            }
        }

        sortedIndices.push_back(unsortedIndices[closestIndex]);
        unsortedIndices.erase(unsortedIndices.begin() + closestIndex);
    }

    return sortedIndices;
}

/**
 * @brief Used to set the parameters of vertex deformation model
 *
 * @param[in] params Parameters used for model deformation
 */
template<class T>
void ZipperClosureSolver<T>::SetDeformationModelVertexConfiguration(const ZipperClosureParams &params)
{
    // Set the DeformationModelVertex configuration
    Configuration config = m_pVertexDeformationModel->GetConfiguration();

    config["optimizePose"].Set(false);
    config["vertexOffsetRegularization"] = params.vertexOffsetRegularization;
    config["projectiveStrain"] = params.strainWeight;
    config["greenStrain"] = params.strainWeight;
    config["quadraticBending"] = params.bendingWeight;
    config["dihedralBending"] = params.bendingWeight;
    config["vertexLaplacian"] = params.laplacianWeight;

    m_pVertexDeformationModel->SetConfiguration(config);
}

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
 * @param[in] lowerZipperMovementPercentage          - Percentage of movement done by lower zipper when evaluating closure geometry
 * @param[in]  params        - Closure parameters; only the stability options are read, and only with WithStabilityOptions
 */
template<class T>
template<bool WithStabilityOptions>
void ZipperClosureSolver<T>::CreateClosureConstraint(const ZipperVerticesIndices &zipperIndices,
                                                     const DiffDataMatrix<T, 3, -1> &vertices,
                                                     const T weight,
                                                     const std::string &name,
                                                     const T penetration,
                                                     Cost<T> &cost,
                                                     T lowerZipperMovementPercentage,
                                                     const ZipperClosureParams &params)
{
    const T tangentWeight = WithStabilityOptions ? T(params.tangentWeight) : T(0);

    // To make the code easier to read
    // using GatherColumns = GatherFunction<T>::template GatherColumns<3, -1, -1>();

    // Extract vertices that form a zipper line
    const DiffDataMatrix<T, 3, -1> lowerZipVerticesDiffData = GatherFunction<T>::template GatherColumns<3, -1, -1>(vertices, zipperIndices.lower);
    const Eigen::Matrix<T, 3, -1> lowerZipVertices = lowerZipVerticesDiffData.Matrix();

    const DiffDataMatrix<T, 3, -1> upperZipVerticesDiffData = GatherFunction<T>::template GatherColumns<3, -1, -1>(vertices, zipperIndices.upper);
    const Eigen::Matrix<T, 3, -1> upperZipVertices = upperZipVerticesDiffData.Matrix();

    // Polylines created from vertices are used to create target lines for the opposite zipper.
    // Target line is in the middle of the upper and lower zipper
    Polyline<T, 3> lowerZipPolyLine(lowerZipVertices);
    Polyline<T, 3> upperZipPolyLine(upperZipVertices);

    Polyline<T, 3> lowerZipTarget =
        DetermineTargetLine<WithStabilityOptions>(lowerZipVertices, upperZipPolyLine, true, penetration, lowerZipperMovementPercentage, params);
    CalculateZipConstraint<WithStabilityOptions>(lowerZipVerticesDiffData, lowerZipTarget, weight, "lower_" + name, cost, tangentWeight);

    Polyline<T, 3> upperZipTarget =
        DetermineTargetLine<WithStabilityOptions>(upperZipVertices, lowerZipPolyLine, false, penetration, lowerZipperMovementPercentage, params);
    CalculateZipConstraint<WithStabilityOptions>(upperZipVerticesDiffData, upperZipTarget, weight, "upper_" + name, cost, tangentWeight);
}

/**
 * @brief Find, for every source vertex, the closest point on the target line and the two directions
 *        the distance to it is measured along
 *
 * Both solve paths go through here, so the closure geometry is defined once.
 *
 * @param[in] src     - Source vertices to be moved to the target line
 * @param[in] target  - Target line
 * @param[in] weight  - Constraint cost, scaled per vertex by the closest-point confidence
 */
template<class T>
typename ZipperClosureSolver<T>::LineCorrespondences ZipperClosureSolver<T>::ComputeLineCorrespondences(const Eigen::Matrix<T, 3, -1> &src,
                                                                                                        const Polyline<T, 3> &target,
                                                                                                        T weight) const
{
    // To determine a distance cost from a vertex to a line two normals are needed. Firstly, we need to find
    // a line point that is closest to the vertex. Than the vector connecting the vertex and the closest line
    // lies in a plane determined by the normal to the line point and another normal (lets call it normal2)
    // that is perpendicular to the line normal and the line direction in the closest point. Lets name the
    // vector connecting the closest point and the vertex the distance vector. Then, the cost
    // for the distance of the vertex to the line can be calculated as the sum of the squared projections
    // of the distance vector to the normal and normal2

    // For every target point (line point closes to the src vertex) save the:
    // position, normal, normal2 that is orthogonal to normal, and the correspondence weight (based on closes point confidence)
    LineCorrespondences out;
    out.targets.resize(3, src.cols());
    out.normals.resize(3, src.cols());
    out.normals2.resize(3, src.cols());
    out.weights.resize(src.cols());

    for (int i = 0; i < (int)src.cols(); ++i)
    {
        Eigen::Vector3<T> closestPoint;
        Eigen::Vector3<T> directionOfLineSegment;
        Eigen::Vector3<T> normalToLine; // a random normal

        // Find closest point, normal, direction of the line segment that contains the point, and the confidence
        T confidence;
        target.ClosestPointAndNormal(src.col(i), closestPoint, normalToLine, directionOfLineSegment, confidence);

        // Save the values
        out.targets.col(i) = closestPoint;
        out.normals.col(i) = normalToLine;
        out.weights[i] = confidence * weight;

        // normal2 is orthogonal to normal
        out.normals2.col(i) = out.normals.col(i).cross(directionOfLineSegment).normalized();
    }

    return out;
}

/**
 * @brief Calculate the zipper closure constraint based on the source vertex and the target line (vertex should reach the line)
 *
 * @param[in]  src       - Source vertices to be moved to the target line
 * @param[in]  target    - Target line
 * @param[in]  weight    - Constraint cost
 * @param[in]  name      - Constraint name
 * @param[out] cost      - Cost to which the constraint will be added
 * @param[in]  tangentWeight - Weight, relative to @p weight, pulling each vertex along the line to its own target point;
 *                             only used with WithStabilityOptions
 */
template<class T>
template<bool WithStabilityOptions>
void ZipperClosureSolver<T>::CalculateZipConstraint(const DiffDataMatrix<T, 3, -1> &src,
                                                    const Polyline<T, 3> &target,
                                                    T weight,
                                                    const std::string &name,
                                                    Cost<T> &cost,
                                                    [[maybe_unused]] T tangentWeight)
{
    const LineCorrespondences corr = ComputeLineCorrespondences(src.Matrix(), target, weight);

    // Add two constraints, one for each normal
    cost.Add(PointSurfaceConstraintFunction<T, 3>::Evaluate(src, corr.targets, corr.normals, corr.weights, T(1)), T(1), name);

    cost.Add(PointSurfaceConstraintFunction<T, 3>::Evaluate(src, corr.targets, corr.normals2, corr.weights, T(1)),
             T(1),
             name + "2");

    if constexpr (WithStabilityOptions)
    {
        // The two constraints above leave a vertex free to slide along the line. The tangent constraint pulls it along the
        // line direction towards its own target point (the target line has one control point per source vertex).
        // Polyline drops coincident control points, which leaves the target with fewer points than vertices; the
        // tangent constraint is then off for this line.
        if ((tangentWeight > T(0)) && (target.ControlPoints().cols() != src.Cols()))
        {
            LOG_VERBOSE("zipper closure {}: target line has {} control points for {} vertices (coincident points); no tangent constraint for it",
                        name, target.ControlPoints().cols(), src.Cols());
        }
        else if (tangentWeight > T(0))
        {
            const Eigen::Matrix<T, 3, -1> lineDirections = ComputeLineDirections(src.Matrix(), target);
            const Eigen::Matrix<T, 3, -1> ownTargets = target.ControlPoints();
            const Eigen::Vector<T, -1> tangentWeights = corr.weights * tangentWeight;
            cost.Add(PointSurfaceConstraintFunction<T, 3>::Evaluate(src, ownTargets, lineDirections, tangentWeights, T(1)),
                     T(1),
                     name + "_tangent");
        }
    }
}

/**
 * @brief Unit direction of the target line at the point closest to each source vertex, for the tangent constraint
 *
 * @param[in] src     - Source vertices
 * @param[in] target  - Target line
 */
template<class T>
Eigen::Matrix<T, 3, -1> ZipperClosureSolver<T>::ComputeLineDirections(const Eigen::Matrix<T, 3, -1> &src, const Polyline<T, 3> &target) const
{
    Eigen::Matrix<T, 3, -1> lineDirections(3, src.cols());
    for (int i = 0; i < (int)src.cols(); ++i)
    {
        // the direction is unit length (zero for a degenerate line)
        Eigen::Vector3<T> closestPoint;
        Eigen::Vector3<T> direction;
        T confidence;
        target.ClosestPointAndDirection(src.col(i), closestPoint, direction, confidence);
        lineDirections.col(i) = direction;
    }
    return lineDirections;
}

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
template<class T>
template<bool WithStabilityOptions>
Polyline<T, 3> ZipperClosureSolver<T>::DetermineTargetLine(const Eigen::Matrix<T, 3, -1> &src,
                                                           const Polyline<T, 3> &dstIn,
                                                           bool moveUpwards,
                                                           T penetration,
                                                           T lowerZipperMovementPercentage,
                                                           [[maybe_unused]] const ZipperClosureParams &params)
{
    // Resample the input destination line
    CatmullRom<T, 3> resampler(dstIn.ControlPoints(), 100, false);
    const Polyline<T, 3> dst = resampler.SampledPoints();

    // Calculate the center line between the src and dst, star by taking half of the source (or movement percent)
    Eigen::Matrix<T, 3, -1> middleLine;
    if (moveUpwards)
    {
        middleLine = src * (1.0 - lowerZipperMovementPercentage);
    }
    else
    {
        middleLine = src * lowerZipperMovementPercentage;
    }

    // Find the point on dst that is closest to src
    for (int i = 0; i < src.cols(); ++i)
    {
        // Find the point that is above the current one
        // NOTE: it is assumed that x-direction is from right to left of the face, and that y-direction
        // is upwards
        Eigen::Vector3<T> closestPoint;
        Eigen::Vector3<T> srcVertex = src.col(i);
        int closestIndex = 0;
        T minDIst = std::numeric_limits<T>::max();
        auto points = dst.ControlPoints();
        for (int j = 0; j < points.cols(); ++j)
        {
            if (fabs(srcVertex.x() - points.col(j).x()) < minDIst)
            {
                minDIst = fabs(srcVertex.x() - points.col(j).x());
                closestIndex = j;
            }
        }
        closestPoint = points.col(closestIndex);
        if constexpr (WithStabilityOptions)
        {
            if (params.interpolateTargetLine)
            {
                // Snapping to the nearest of the resampled points moves the target in steps as the vertex moves along x.
                // Use the point of the opposite line at the vertex x instead, interpolated on the bracketing segment that is
                // closest in 3D (the line can cross the same x more than once).
                T bestDist = std::numeric_limits<T>::max();
                for (int j = 0; j + 1 < points.cols(); ++j)
                {
                    const T x0 = points(0, j) - srcVertex.x();
                    const T x1 = points(0, j + 1) - srcVertex.x();
                    if ((x0 * x1 > T(0)) || (x0 == x1))
                    {
                        continue;
                    }
                    const T t = x0 / (x0 - x1);
                    const Eigen::Vector3<T> candidate = (T(1) - t) * points.col(j) + t * points.col(j + 1);
                    const T dist = (candidate - srcVertex).norm();
                    if (dist < bestDist)
                    {
                        bestDist = dist;
                        closestPoint = candidate;
                    }
                }
            }
        }

        // Add half (or percentage) of the closest point as we already added half of src in the middleLine initialization
        if (moveUpwards)
        {
            middleLine.col(i) += closestPoint * lowerZipperMovementPercentage;
        }
        else
        {
            middleLine.col(i) += closestPoint * (1.0 - lowerZipperMovementPercentage);
        }


        // To ensure that the zipper is closed properly, we are going to add some extra offset to the target line. Offset is equal
        // to
        // m_penetation percent of the distance to the nearest neighbor point in the zipper

        // This assumes that the indices of vertices are in the order that will create a correct chain of vertices for
        // the zipper (one after the other)
        T distToPrev = (src.col(i - (i > 0 ? 1 : 0)) - srcVertex).norm();
        T distToNext = (src.col(i + (i < src.cols() - 1 ? 1 : 0)) - srcVertex).norm();
        T distToNeighbor = std::min(distToPrev, distToNext);
        T offsetIntensity = static_cast<T>(penetration) * distToNeighbor;

        // movement shows the direction of the src point towards the target
        // if the dot with the upPointingVector is negative, then the movement is downwards
        Eigen::Vector3<T> movement = closestPoint - srcVertex;
        movement.normalize();

        Eigen::Vector3<T> offset = movement * offsetIntensity;

        // If the dot with the upPointingVector is positive (movement is upwards), and we want to move upwards,
        // then add the offset to push towards intersection. If not, than move in the opposite direction to reduce the intersection
        // NOTE: we assume that up is in the positive y direction so this can be used to determine is the movement upwards or not.
        // alternative would be to use the vertex normal to determine the valid movement direction, but that proved not to be
        // robust enough as the normal can start pointing perpendicular to the movement direction (after some iterations) which leads to
        // inconsistent results over iterations. This might be remedied with adding the offset only in the final iteration, but the approach
        // with the fixed y direction vector works
        Eigen::Vector3<T> upPointingVector = m_upVector;

        // With penetrationRamp > 0 (stability options) both lines get the offset, signed by whether the vertex moves the
        // way its line should (up for the lower line, down for the upper line), and faded in over the ramp instead of
        // switched at a threshold.
        if constexpr (WithStabilityOptions)
        {
            if (params.penetrationRamp > 0)
            {
                const T signedUp = upPointingVector.dot(movement) * (moveUpwards ? T(1) : T(-1));
                middleLine.col(i) += offset * std::clamp(signedUp / T(params.penetrationRamp), T(-1), T(1));
                continue;
            }
        }

        // The offset is only applied when the movement points up (positive dot): a lower-line vertex (moveUpwards)
        // is pushed further up, an upper-line vertex that moves up is pushed back down. A vertex that moves down or
        // sideways gets no offset. Testing the magnitude of the dot instead would also offset the downward moves,
        // but that changes the closure result.
        if (upPointingVector.dot(movement) > 1e-5)
        {
            if (upPointingVector.dot(movement) * (moveUpwards ? 1 : -1) > 0)
            {
                middleLine.col(i) += offset;
            }
            else
            {
                middleLine.col(i) -= offset;
            }
        }
    }

    return Polyline<T, 3>(middleLine);
}

/**
 * @brief Setup the closer
 * @note Existing zippers will be cleared
 *
 * Method just saves the needed resources and resets the existing zippers
 *
 * @param[in] dnaResource - reader if the DNA file, used to setup the joints optimization
 * @param[in] pRigGeometry - Rig geometry, used to setup the joints optimization
 * @param[in] mesh - Mesh to be deformed, used to setup the vertices position optimization
 * @param[in] verticesRestPosition - Rest position of vertices, used to setup the vertices position optimization
 */
template<class T>
void ZippperCloser<T>::Setup(std::shared_ptr<RigGeometry<T>> pRigGeometry, const Mesh<T> &mesh, const Eigen::Matrix<T, 3, -1> &verticesRestPosition)
{
    m_spRigGeometry = pRigGeometry;
    m_mesh = mesh;
    m_verticesRestPosition = verticesRestPosition;

    ClearZippers();
}

/**
 * @brief Add a new pair of vertex indices that make a zipper
 *
 * @param[in] lowerZipperIndices - indices of vertices that make the lower part of the zipper
 * @param[in] upperZipperIndices - indices of vertices that make the upper part of the zipper
 * @param[in] zipperName         - name of the zipper
 */
template<class T>
void ZippperCloser<T>::AddZippersIndices(const std::vector<int> &lowerZipperIndices,
                                         const std::vector<int> &upperZipperIndices,
                                         std::string zipperName)
{
    ZipperVerticesIndices zipper;
    zipper.lower = lowerZipperIndices;
    zipper.upper = upperZipperIndices;

    AddZippersIndices(zipper, zipperName);
}

/**
 * @brief Add a new pair of vertex indices that make a zipper
 *
 * @param[in] zipper        - structure holding the indices of the vertices that represent a zipper
 * @param[in] zipperName    - name of the zipper
 */
template<class T>
void ZippperCloser<T>::AddZippersIndices(const ZipperVerticesIndices &zipper, std::string zipperName)
{
    m_zippers.push_back(zipper);
    m_zipperNames.push_back(zipperName);
}

/**
 * @brief Clear the existing zippers
 */
template<class T>
void ZippperCloser<T>::ClearZippers()
{
    m_zippers.clear();
    m_zipperNames.clear();
}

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
template<class T>
std::tuple<Eigen::Matrix<T, 3, -1>, Eigen::VectorXf> ZippperCloser<T>::EvaluateClosure(const ZipperClosureParams &vertexDeformationParams,
                                                                                       const JointsFittingParams &jointsMatchingParams,
                                                                                       const typename RigGeometry<T>::State &currentRigState,
                                                                                       const VertexWeights<T> &fittingMask,
                                                                                       const Eigen::Vector3<T> &upVector)
{
    // Deform the geometry to close the zippers. This call will reset the underlying ZipperClosureSolver
    Eigen::Matrix<T, 3, -1> deformedGeometry = EvaluateClosureGeometry(vertexDeformationParams, upVector);

    // Set up the joints fitting and fit
    m_upZipperClosureSolver->SetJointRigOptimization(m_spRigGeometry, currentRigState);
    Eigen::VectorXf jointDeltas = m_upZipperClosureSolver->OptimizeJoints(fittingMask, jointsMatchingParams);

    return { deformedGeometry, jointDeltas };
}

/**
 * @brief Evaluate the geometry deformation that corresponds to zippers being closed
 *
 * Resets the zipper closure solver and deforms the geometry
 *
 * @param[in] vertexDeformationParams   - parameter used to control the geometry deformation
 *
 * @return Deformed geometry
 */
template<class T>
Eigen::Matrix<T, 3, -1> ZippperCloser<T>::EvaluateClosureGeometry(const ZipperClosureParams &vertexDeformationParams,
                                                                  const Eigen::Vector3<T> &upVector)
{
    // reset the solver and set it up
    m_upZipperClosureSolver = std::make_unique<ZipperClosureSolver<T>>();

    m_upZipperClosureSolver->SetDeformationModelVertex(m_mesh, m_verticesRestPosition);
    m_upZipperClosureSolver->SetUpVector(upVector);

    // Add the zippers to the solver
    for (int i = 0; i < (int)m_zippers.size(); ++i)
    {
        m_upZipperClosureSolver->AddZipperIndices(m_zippers[i], m_zipperNames[i]);
    }

    return m_upZipperClosureSolver->EstimateGeometry(vertexDeformationParams);
}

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
template<class T>
void EyeCloser<T>::SetEyelidIndices(const std::vector<int> &rightEyeLowerZipperIndices,
                                    const std::vector<int> &rightEyeUpperZipperIndices,
                                    const std::vector<int> &leftEyeLowerZipperIndices,
                                    const std::vector<int> &leftEyeUpperZipperIndices,
                                    std::string rightEyeZipperName,
                                    std::string leftEyeZipperName)
{
    ZipperVerticesIndices rightEyeZipper;
    rightEyeZipper.lower = rightEyeLowerZipperIndices;
    rightEyeZipper.upper = rightEyeUpperZipperIndices;

    ZipperVerticesIndices leftEyeZipper;
    leftEyeZipper.lower = leftEyeLowerZipperIndices;
    leftEyeZipper.upper = leftEyeUpperZipperIndices;

    this->AddZippersIndices(rightEyeZipper, rightEyeZipperName);
    this->AddZippersIndices(leftEyeZipper, leftEyeZipperName);
}

/**
 * @brief Adds the indices of the vertices that make the zipper
 *
 * @param[in] lowerZipperIndices    - indices of the lower part of the zipper
 * @param[in] upperZipperIndices    - indices of the upper part of the zipper
 * @param[in] zipperName            - name of the zipper
 */
template<class T>
void LipsCloser<T>::SetLipsIndices(const std::vector<int> &lowerZipperIndices, const std::vector<int> &upperZipperIndices, std::string zipperName)
{
    ZipperVerticesIndices zipper;
    zipper.lower = lowerZipperIndices;
    zipper.upper = upperZipperIndices;

    this->AddZippersIndices(zipper, zipperName);
}
#endif // TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE

#if !defined(TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU) && !defined(TITAN_ZIPPER_CLOSURE_PLAIN_DONE)
/**
 * @brief Utility function for reading zipper line indices from a json file
 *
 * @param[in] pathToJson - path to json file
 * @param[in] zipperName - zipper line name
 *
 * @return Zipper indices that were read from json file
 */
std::vector<int> ReadZipperFromJson(const std::string pathToJson, const std::string zipperName)
{
    const TITAN_NAMESPACE::JsonElement json = TITAN_NAMESPACE::ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(pathToJson));

    const std::vector<JsonElement> &indicesJsonElements = json[zipperName].Array();

    std::vector<int> zipperIndices;
    zipperIndices.reserve(indicesJsonElements.size());
    for (const auto &item : indicesJsonElements)
    {
        zipperIndices.push_back(item.Get<int>());
    }

    return zipperIndices;
}

template class ZipperClosureSolver<float>;
template class ZippperCloser<float>;
template class EyeCloser<float>;
template class LipsCloser<float>;
#endif // !TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU && !TITAN_ZIPPER_CLOSURE_PLAIN_DONE

#define TITAN_ZIPPER_CLOSURE_TEMPLATES_DONE
#ifndef TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU
#define TITAN_ZIPPER_CLOSURE_PLAIN_DONE
#endif

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
