// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Mesh.h>
#include <geo/MeshTangents.h>
#include <geo/Math.h>

#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

/**
 * UVMesh provides functionality to resample a mesh in the UV domain and create a corresponding mesh with one vertex per texture pixel.
 * @warning the uv mesh is stored using (u, v) indexing, not (v, u) indexing
 */
template <class T>
class UVMesh
{
public:
    void Create(const Mesh<T>& topology, int width, int height);

    /**
     * Set the base mesh. The mesh is resampled and the base vertices and normals are saved in the UV texture domain.
     */
    void SetBaseMesh(const Mesh<T>& mesh);

    void SetBaseVertices(const Eigen::Matrix<T, 3, -1>& vertices);

    /**
     * Evaluates the uv mesh by applying for each texel vertex = base_vertex + displacement * base_normal.
     * @param [in] withNormals  Saves the base normals in the mesh, otherwise the caller needs to explicitly calculate the vertex normals.
     */
    Mesh<T> EvaluateMesh(Eigen::Matrix<T, -1, -1> displacementImg = Eigen::Matrix<T, -1, -1>()) const;

    const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>& VertexImage() const { return m_vertexImg; }
    const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>& NormalImage() const { return m_normalImg; }
    // /* */ Eigen::Matrix<Eigen::Vector3<T>, -1, -1>& NormalImage() /* */ { return m_normalImg; }

    int Width() const { return static_cast<int>(m_triangleIndicesImg.rows()); }
    int Height() const { return static_cast<int>(m_triangleIndicesImg.cols()); }

    const std::vector<Eigen::Vector2i>& VertexToPixelMapping() const { return m_vertexToPixelMapping; }

    Eigen::Matrix<T, -1, -1> EvaluateWeights(const Eigen::VectorX<T>& baseWeights) const;

    const Eigen::Matrix<int, -1, -1>& TriangleIndicesImage() const { return m_triangleIndicesImg; }
    const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>& BarycentricsImage() const { return m_bcImg; }

    const Mesh<T>& TriangulatedBaseMesh() const { return m_triangulatedBaseMesh; }

    void Object2TangentNormals(Eigen::Ref<const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> inputObjectNormalImage,
                               Eigen::Ref<Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> outputTangentNormalImage,
                               bool flipY) const;

    void Tangent2ObjectNormals(Eigen::Ref<const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> inputTangentNormalImage,
                               Eigen::Ref<Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> outputObjectNormalImage,
                               bool flipY) const;

    Eigen::Matrix<Eigen::Vector4<T>, -1, -1> TangentImage();

private:
    Mesh<T> m_triangulatedBaseMesh;
    mutable Eigen::Matrix<T, 4, -1> m_tangents;
    Eigen::Matrix<int, -1, -1> m_triangleIndicesImg;
    Eigen::Matrix<Eigen::Vector3<T>, -1, -1> m_bcImg;
    std::vector<Eigen::Vector2i> m_vertexToPixelMapping;
    Mesh<T> m_uvMesh;

    Eigen::Matrix<Eigen::Vector3<T>, -1, -1> m_vertexImg;
    Eigen::Matrix<Eigen::Vector3<T>, -1, -1> m_normalImg;
};


CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
