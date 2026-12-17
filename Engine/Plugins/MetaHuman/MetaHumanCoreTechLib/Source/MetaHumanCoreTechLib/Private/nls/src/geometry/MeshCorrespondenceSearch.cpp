// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nls/geometry/MeshCorrespondenceSearch.h>

#include <carbon/geometry/KdTree.h>
#include <carbon/utils/TaskThreadPool.h>
#include <geo/Triangle.h>

#include <memory>
#include <mutex>
#include <thread>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
struct MeshCorrespondenceSearch<T>::Private
{
    std::unique_ptr<KdTree<T>> kdTree;

    Mesh<T> mesh;
    Eigen::Vector<T, -1> targetWeights;

    std::shared_ptr<TaskThreadPool> taskThreadPool = TaskThreadPool::GlobalInstance(/*createIfNotAvailable=*/true);

    mutable std::mutex mutex;
    mutable std::vector<std::vector<int>> perVertexTriangles;
};

template <class T>
MeshCorrespondenceSearch<T>::MeshCorrespondenceSearch()
    : m(new Private)
{}

template <class T> MeshCorrespondenceSearch<T>::~MeshCorrespondenceSearch() = default;
template <class T> MeshCorrespondenceSearch<T>::MeshCorrespondenceSearch(MeshCorrespondenceSearch&& o) = default;
template <class T> MeshCorrespondenceSearch<T>& MeshCorrespondenceSearch<T>::operator=(MeshCorrespondenceSearch&& o) = default;

template <class T>
void MeshCorrespondenceSearch<T>::Init(const Mesh<T>& mesh, bool triangulate)
{
    std::unique_lock<std::mutex> lock(m->mutex);

    m->mesh = mesh;
    if (triangulate)
    {
        m->mesh.Triangulate();
    }
    m->mesh.CalculateVertexNormals();

    m->targetWeights.resize(m->mesh.NumVertices());
    for (int i = 0; i < m->mesh.NumVertices(); i++)
    {
        const Eigen::Vector3<T>& normal = m->mesh.VertexNormals().col(i);
        m->targetWeights[i] = (normal.squaredNorm() > T(0.05)) ? T(1) : T(0);
    }

    TaskFutures taskFutures;
    taskFutures.Add(m->taskThreadPool->AddTask([&](){
            // set border vertices to zero
            const std::vector<int> borderVertices = m->mesh.CalculateBorderVertices();
            for (int vID : borderVertices)
            {
                m->targetWeights[vID] = T(0);
            }
        }));

    taskFutures.Add(m->taskThreadPool->AddTask([&](){
            // calculate kd tree
            m->kdTree = std::make_unique<KdTree<T>>(m->mesh.Vertices().transpose());
        }));

    taskFutures.Wait();

    m->perVertexTriangles.clear();
}

template <class T>
const Eigen::Vector<T, -1>& MeshCorrespondenceSearch<T>::TargetWeights() const
{
    std::unique_lock<std::mutex> lock(m->mutex);
    return m->targetWeights;
}

template <class T>
void MeshCorrespondenceSearch<T>::SetTargetWeights(const Eigen::Vector<T, -1>& targetWeights)
{
    std::unique_lock<std::mutex> lock(m->mutex);
    if (targetWeights.size() != m->targetWeights.size())
    {
        CARBON_CRITICAL("size of weights vector does not match the number of target vertices");
    }
    m->targetWeights = targetWeights;
}

template <class T>
void MeshCorrespondenceSearch<T>::Search(const Mesh<T>& srcMesh, Result& result, const Eigen::VectorX<T>* weights, T normalIncompatibilityThreshold) const
{
    if (!srcMesh.HasVertexNormals())
    {
        CARBON_CRITICAL("mesh correspondence search: src mesh is missing vertex normals");
    }

    Search(srcMesh.Vertices(), srcMesh.VertexNormals(), result, weights, normalIncompatibilityThreshold);
}

template <class T>
void MeshCorrespondenceSearch<T>::Search(const Eigen::Matrix<T, 3, -1>& srcVertices,
                                         const Eigen::Matrix<T, 3, -1>& srcNormals,
                                         Result& result,
                                         const Eigen::VectorX<T>* weights,
                                         T normalIncompatibilityThreshold) const
{
    const int numVertices = int(srcVertices.cols());
    Search(srcVertices, srcNormals, Eigen::VectorXi::LinSpaced(numVertices, 0, numVertices - 1), result, weights, normalIncompatibilityThreshold);
}

template <class T>
void MeshCorrespondenceSearch<T>::Search(const Eigen::Matrix<T, 3, -1>& srcVertices,
                                         const Eigen::Matrix<T, 3, -1>& srcNormals,
                                         const Eigen::VectorXi& srcIndices,
                                         Result& result,
                                         const Eigen::VectorX<T>* weights,
                                         T normalIncompatibilityThreshold) const
{
    std::unique_lock<std::mutex> lock(m->mutex);

    if (srcVertices.cols() != srcNormals.cols())
    {
        CARBON_CRITICAL("mesh correspondence search: sizes of vertices and normals do not match");
    }
    if (!m->kdTree)
    {
        CARBON_CRITICAL("search structure is not set up");
    }

    const int numQueries = int(srcIndices.size());
    if (numQueries > 0)
    {
        if ((srcIndices.minCoeff() < 0) || (srcIndices.maxCoeff() >= int(srcVertices.cols())))
        {
            CARBON_CRITICAL("mesh correspondence search: source indices out of range");
        }
        if (weights && (srcIndices.maxCoeff() >= int(weights->size())))
        {
            CARBON_CRITICAL("mesh correspondence search: weights do not cover the source indices");
        }
    }
    Eigen::Matrix<T, 3, -1> queries(3, numQueries);
    for (int i = 0; i < numQueries; i++)
    {
        queries.col(i) = srcVertices.col(srcIndices[i]);
    }

    // single-threaded queries to the kd tree
    // const Eigen::VectorXi indices = m->kdTree->Search(queries.data(), numQueries);

    // multi-threaded queries to the kd tree
    Eigen::VectorXi indices(numQueries);
    m->taskThreadPool->AddTaskRangeAndWait(numQueries, [&](int start, int end){
            m->kdTree->Search(queries.data() + 3 * start, end - start, indices.data() + start);
        });

    const T normalIncompatibilityMultiplier = T(1.0) / std::max<T>(T(1e-6), (T(1) - normalIncompatibilityThreshold));

    result.srcIndices = srcIndices;
    result.targetVertices.resize(3, numQueries);
    result.targetNormals.resize(3, numQueries);
    result.weights.resize(numQueries);
    for (int i = 0; i < numQueries; i++)
    {
        const int vID = srcIndices[i];
        const Eigen::Vector3<T>& targetNormal = m->mesh.VertexNormals().col(indices[i]);
        const T normalCompatibilityWeight = std::max<T>(0,
                                                        (srcNormals.col(vID).dot(targetNormal) - normalIncompatibilityThreshold) *
                                                        normalIncompatibilityMultiplier);

        result.targetVertices.col(i) = m->mesh.Vertices().col(indices[i]);
        result.targetNormals.col(i) = m->mesh.VertexNormals().col(indices[i]);
        result.weights[i] = normalCompatibilityWeight * normalCompatibilityWeight * m->targetWeights[indices[i]];
        if (weights)
        {
            result.weights[i] *= (*weights)[vID];
        }
    }
}

template <class T>
BarycentricCoordinates<T, 3> MeshCorrespondenceSearch<T>::Search(const Eigen::Vector3<T>& pt) const
{
    std::unique_lock<std::mutex> lock(m->mutex);

    if (!m->kdTree)
    {
        CARBON_CRITICAL("search structure is not set up");
    }

    if (m->perVertexTriangles.empty())
    {
        m->perVertexTriangles.resize(m->mesh.NumVertices());
        for (int i = 0; i < m->mesh.NumTriangles(); ++i)
        {
            for (int k = 0; k < 3; ++k)
            {
                const int vID = m->mesh.Triangles()(k, i);
                m->perVertexTriangles[vID].push_back(i);
            }
        }
    }

    auto [vID, bestSquaredDistance] = m->kdTree->getClosestPoint(pt.transpose(), std::numeric_limits<T>::max());

    // check neighboring triangles
    BarycentricCoordinates<T, 3> bcOut = BarycentricCoordinates<T, 3>::SingleVertex(int(vID));
    for (int tID : m->perVertexTriangles[vID])
    {
        const Eigen::Vector3i triangle = m->mesh.Triangles().col(tID);
        const Eigen::Vector3<T> v0 = m->mesh.Vertices().col(triangle[0]);
        const Eigen::Vector3<T> v1 = m->mesh.Vertices().col(triangle[1]);
        const Eigen::Vector3<T> v2 = m->mesh.Vertices().col(triangle[2]);
        const Eigen::Vector3<T> bc = ClosestPtPointTriangle(pt, v0, v1, v2);
        const Eigen::Vector3<T> pt_projected = bc[0] * v0 + bc[1] * v1 + bc[2] * v2;
        const T squaredDistance = (pt - pt_projected).squaredNorm();
        if (squaredDistance < bestSquaredDistance)
        {
            bcOut = BarycentricCoordinates<T, 3>(triangle, bc);
            bestSquaredDistance = squaredDistance;
        }
    }
    return bcOut;
}

template class MeshCorrespondenceSearch<float>;
template class MeshCorrespondenceSearch<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
