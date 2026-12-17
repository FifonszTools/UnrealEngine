// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <geo/UVMesh.h>
#include <carbon/utils/TaskThreadPool.h>
#include <geo/Rasterizer.h>

#include <utility>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

template <class T>
void UVMesh<T>::Create(const Mesh<T>& topology, int width, int height)
{
    m_triangulatedBaseMesh = topology;
    m_triangulatedBaseMesh.Triangulate();
    if (m_triangulatedBaseMesh.Triangles().cols() != m_triangulatedBaseMesh.TexTriangles().cols()) {
        CARBON_CRITICAL("topology mesh requires triangles and texture triangles");
    }

    m_triangleIndicesImg = Eigen::Matrix<int, -1, -1>::Constant(width, height, -1);
    m_bcImg = Eigen::Matrix<Eigen::Vector3<T>, -1, -1>::Constant(width, height, Eigen::Vector3<T>::Zero());

    const Eigen::Array2<T> texScale((T)width, (T)height);
    const Eigen::Array2<T> texOffset(-0.5, -0.5);

    Eigen::Matrix<T, 4, 3> barycentricCoordinates;
    barycentricCoordinates.setIdentity();
    barycentricCoordinates.row(3).setOnes();

    // render the mesh in the UV domain and record the triangle coordinates and the barycentric coordinates. The
    // rasterizer draws one winding only, so triangles of mirrored UV islands are flipped; they come second and take
    // only the texels no unflipped triangle has, as an overlapping texel can record one surface only
    Eigen::Matrix<bool, -1, -1> flippedImg = Eigen::Matrix<bool, -1, -1>::Constant(width, height, false);
    for (const bool bFlippedPass : { false, true }) {
        for (int i = 0; i < m_triangulatedBaseMesh.NumTriangles(); ++i) {
            Eigen::Matrix<T, 3, 3> vertices;
            vertices.block(0, 0, 2, 1) = texScale * m_triangulatedBaseMesh.Texcoords().col(m_triangulatedBaseMesh.TexTriangles()(0,i)).array() + texOffset;
            vertices.block(0, 1, 2, 1) = texScale * m_triangulatedBaseMesh.Texcoords().col(m_triangulatedBaseMesh.TexTriangles()(1,i)).array() + texOffset;
            vertices.block(0, 2, 2, 1) = texScale * m_triangulatedBaseMesh.Texcoords().col(m_triangulatedBaseMesh.TexTriangles()(2,i)).array() + texOffset;
            vertices.row(2).setConstant(0.5f);

            const bool bFlipped = OrientedArea2<T>(vertices.col(0).template head<2>(), vertices.col(1).template head<2>(), vertices.col(2).template head<2>()) < 0;
            if (bFlipped != bFlippedPass) {
                continue;
            }

            // swapping the barycentric columns with the corners keeps the output relative to the triangle's own corner order
            Eigen::Matrix<T, 4, 3> triangleBarycentricCoordinates = barycentricCoordinates;
            if (bFlipped) {
                vertices.col(1).swap(vertices.col(2));
                triangleBarycentricCoordinates.col(1).swap(triangleBarycentricCoordinates.col(2));
            }

            RasterizeTriangleInsideOut<T>(vertices, triangleBarycentricCoordinates, width, height, [&](int x, int y, T /*depth*/, const Eigen::Vector3<T>& bc){
                if (bFlipped && m_triangleIndicesImg(x, y) >= 0 && !flippedImg(x, y)) {
                    return;
                }
                m_triangleIndicesImg(x, y) = i;
                m_bcImg(x, y) = bc;
                flippedImg(x, y) = bFlipped;
            });
        }
    }

    // record what vertices are valid
    m_vertexToPixelMapping.clear();
    Eigen::Matrix<int, -1, -1> pixelToVertexMapping = Eigen::Matrix<int, -1, -1>::Constant(width, height, -1);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (m_triangleIndicesImg(x, y) >= 0) {
                pixelToVertexMapping(x, y) = static_cast<int>(m_vertexToPixelMapping.size());
                m_vertexToPixelMapping.push_back(Eigen::Vector2i(x, y));
            }
        }
    }

    // faces between neighboring texels, in the order that faces the surface's way for unflipped triangles and reversed
    // for flipped ones. No face joins corners of both kinds, which lie on either side of the border between a mirrored
    // island and another: a cell with three corners of one kind keeps their triangle, and drops the fourth corner
    std::vector<Eigen::Vector3i> triangles;
    std::vector<Eigen::Vector4i> quads;
    for (int y = 0; y < height - 1; ++y) {
        for (int x = 0; x < width - 1; ++x) {
            const Eigen::Vector2i corners[4] = { Eigen::Vector2i(x, y), Eigen::Vector2i(x + 1, y), Eigen::Vector2i(x, y + 1), Eigen::Vector2i(x + 1, y + 1) };
            int numFlipped = 0;
            int numUnflipped = 0;
            for (const Eigen::Vector2i& corner : corners) {
                if (pixelToVertexMapping(corner[0], corner[1]) >= 0) {
                    (flippedImg(corner[0], corner[1]) ? numFlipped : numUnflipped) += 1;
                }
            }
            if (numFlipped > 0 && numUnflipped > 0 && numFlipped != 3 && numUnflipped != 3) {
                continue;
            }
            // the face takes the corners of the kind most of them are, the others count as uncovered
            const bool bReverse = (numFlipped > numUnflipped);
            int vIDs[4];
            for (int k = 0; k < 4; ++k) {
                const int vID = pixelToVertexMapping(corners[k][0], corners[k][1]);
                vIDs[k] = (vID >= 0 && flippedImg(corners[k][0], corners[k][1]) == bReverse) ? vID : -1;
            }
            const int vID00 = vIDs[0];
            const int vID10 = vIDs[1];
            const int vID01 = vIDs[2];
            const int vID11 = vIDs[3];
            Eigen::Vector3i triangle(-1, -1, -1);
            if (vID00 >= 0 && vID01 >= 0 && vID10 >= 0 && vID11 >= 0) {
                quads.push_back(bReverse ? Eigen::Vector4i(vID00, vID10, vID11, vID01) : Eigen::Vector4i(vID00, vID01, vID11, vID10));
            } else if (vID00 >= 0 && vID01 >= 0 && vID10 >= 0) {
                triangle = Eigen::Vector3i(vID00, vID01, vID10);
            } else if (vID00 >= 0 && vID01 >= 0 && vID11 >= 0) {
                triangle = Eigen::Vector3i(vID00, vID01, vID11);
            } else if (vID00 >= 0 && vID11 >= 0 && vID10 >= 0) {
                triangle = Eigen::Vector3i(vID00, vID11, vID10);
            } else if (vID01 >= 0 && vID11 >= 0 && vID10 >= 0) {
                triangle = Eigen::Vector3i(vID01, vID11, vID10);
            }
            if (triangle[0] >= 0) {
                if (bReverse) {
                    std::swap(triangle[1], triangle[2]);
                }
                triangles.push_back(triangle);
            }
        }
    }

    m_uvMesh.SetTriangles(Eigen::Map<const Eigen::Matrix<int, 3, -1>>((const int*)triangles.data(), 3, triangles.size()));
    m_uvMesh.SetQuads(Eigen::Map<const Eigen::Matrix<int, 4, -1>>((const int*)quads.data(), 4, quads.size()));

    m_tangents.resize(4, 0);
}

template <class T>
void UVMesh<T>::SetBaseVertices(const Eigen::Matrix<T, 3, -1>& vertices)
{
    m_triangulatedBaseMesh.SetVertices(vertices);
    m_triangulatedBaseMesh.CalculateVertexNormals();
    SetBaseMesh(m_triangulatedBaseMesh);
}

template <class T>
void UVMesh<T>::SetBaseMesh(const Mesh<T>& mesh)
{
    if (mesh.VertexNormals().cols() == 0) {
        CARBON_CRITICAL("mesh sampling requires vertex normals");
    }
    const int width = int(m_triangleIndicesImg.rows());
    const int height = int(m_triangleIndicesImg.cols());
    m_vertexImg = Eigen::Matrix<Eigen::Vector3<T>, -1, -1>::Constant(width, height, Eigen::Vector3<T>::Zero());
    m_normalImg = Eigen::Matrix<Eigen::Vector3<T>, -1, -1>::Constant(width, height, Eigen::Vector3<T>::Zero());

    const int numVertices = int(m_vertexToPixelMapping.size());
    for (int i = 0; i < numVertices; ++i) {
        const Eigen::Vector2i& pixel = m_vertexToPixelMapping[i];
        const int tID = m_triangleIndicesImg(pixel[0], pixel[1]);
        const Eigen::Vector3i vIDs = m_triangulatedBaseMesh.Triangles().col(tID);
        const Eigen::Vector3<T> bc = m_bcImg(pixel[0], pixel[1]);
        const Eigen::Vector3<T> v0 = mesh.Vertices().col(vIDs[0]);
        const Eigen::Vector3<T> v1 = mesh.Vertices().col(vIDs[1]);
        const Eigen::Vector3<T> v2 = mesh.Vertices().col(vIDs[2]);
        const Eigen::Vector3<T> vertex = bc[0] * v0 + bc[1] * v1 + bc[2] * v2;
        const Eigen::Vector3<T> n0 = mesh.VertexNormals().col(vIDs[0]);
        const Eigen::Vector3<T> n1 = mesh.VertexNormals().col(vIDs[1]);
        const Eigen::Vector3<T> n2 = mesh.VertexNormals().col(vIDs[2]);
        const Eigen::Vector3<T> normal = (n0 * bc[0] + n1 * bc[1] + n2 * bc[2]).normalized();
        m_vertexImg(pixel[0], pixel[1]) = vertex;
        m_normalImg(pixel[0], pixel[1]) = normal;
    }

    m_tangents.resize(4, 0);
}

template <class T>
Mesh<T> UVMesh<T>::EvaluateMesh(Eigen::Matrix<T, -1, -1> displacementImg) const
{
    Mesh<T> newMesh = m_uvMesh;
    const bool haveDisplacementImg = (displacementImg.size() > 0);
    const int numVertices = int(m_vertexToPixelMapping.size());
    Eigen::Matrix<T, 3, -1> vertices(3, numVertices);
    Eigen::Matrix<T, 3, -1> normals(3, numVertices);
    for (int i = 0; i < numVertices; ++i) {
        const Eigen::Vector2i& pixel = m_vertexToPixelMapping[i];
        const int x = pixel[0];
        const int y = pixel[1];
        vertices.col(i) = haveDisplacementImg ? (m_vertexImg(x, y) +  (displacementImg(x, y) * m_normalImg(x, y))) : m_vertexImg(x, y);
        if (!haveDisplacementImg) {
            normals.col(i) = m_normalImg(x, y);
        }
    }
    newMesh.SetVertices(vertices);
    if (!haveDisplacementImg) {
        newMesh.SetVertexNormals(normals);
    }
    return newMesh;
}

template <class T>
Eigen::Matrix<T, -1, -1> UVMesh<T>::EvaluateWeights(const Eigen::VectorX<T>& baseWeights) const
{
    Eigen::Matrix<T, -1, -1> weights = Eigen::Matrix<T, -1, -1>::Zero(Width(), Height());
    const int numVertices = int(m_vertexToPixelMapping.size());
    for (int i = 0; i < numVertices; ++i) {
        const Eigen::Vector2i& pixel = m_vertexToPixelMapping[i];
        const int tID = m_triangleIndicesImg(pixel[0], pixel[1]);
        const Eigen::Vector3i vIDs = m_triangulatedBaseMesh.Triangles().col(tID);
        const Eigen::Vector3<T> bc = m_bcImg(pixel[0], pixel[1]);
        weights(pixel[0], pixel[1]) = bc[0] * baseWeights[vIDs[0]] +
                                      bc[1] * baseWeights[vIDs[1]] +
                                      bc[2] * baseWeights[vIDs[2]];
    }
    return weights;
}

template <class T>
void UVMesh<T>::Object2TangentNormals(
    Eigen::Ref<const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> inputObjectNormalImage,
    Eigen::Ref<Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> outputTangentNormalImage,
    bool flipY
) const
{
    if (m_tangents.size() == 0)
    {
        m_tangents = CalculateMeshTangents(m_triangulatedBaseMesh);
    }

    if (inputObjectNormalImage.rows() != outputTangentNormalImage.rows() ||
        inputObjectNormalImage.cols() != outputTangentNormalImage.cols() ||
        inputObjectNormalImage.rows() != m_triangleIndicesImg.rows() ||
        inputObjectNormalImage.cols() != m_triangleIndicesImg.cols())
    {
        CARBON_CRITICAL("invalid image sizes");
    }

    const int width = (int)inputObjectNormalImage.rows();
    const int height = (int)inputObjectNormalImage.cols();
    const auto& mesh = m_triangulatedBaseMesh;

    TaskThreadPool::ParallelFor(height, [&](int y) {
        for (int x = 0; x < width; ++x)
        {
            Eigen::Vector3<T> normal = inputObjectNormalImage(x, y).normalized();
            Eigen::Vector3<T> bc = BarycentricsImage()(x, y);
            int tID = TriangleIndicesImage()(x, y);
            if (tID >= 0)
            {
                const Eigen::Vector3i tri = mesh.Triangles().col(tID);
                const Eigen::Vector3i texTri = mesh.TexTriangles().col(tID);
                Eigen::Vector3<T> interpolatedNormal = bc[0] * mesh.VertexNormals().col(tri[0]) +
                                                        bc[1] * mesh.VertexNormals().col(tri[1]) +
                                                        bc[2] * mesh.VertexNormals().col(tri[2]);
                Eigen::Vector4<T> interpolatedTangent = bc[0] * m_tangents.col(texTri[0]) +
                                                        bc[1] * m_tangents.col(texTri[1]) +
                                                        bc[2] * m_tangents.col(texTri[2]);
                Eigen::Vector3<T> interpolatedBitangent = interpolatedTangent[3] * interpolatedNormal.cross(interpolatedTangent.template head<3>());

                Eigen::Vector3<T> tangentNormal;
                tangentNormal[0] = normal.dot(interpolatedTangent.template head<3>()) / 2.0f + 0.5f;
                tangentNormal[1] = normal.dot(interpolatedBitangent) / 2.0f + 0.5f;
                tangentNormal[2] = normal.dot(interpolatedNormal);
                if (flipY)
                {
                    tangentNormal[1] = T(1) - tangentNormal[1];
                }
                normal = tangentNormal;
            }
            else
            {
                normal = Eigen::Vector3<T>(T(0.5), T(0.5), T(1.0));
            }
            outputTangentNormalImage(x, y) = normal;
        }
    });
}

template <class T>
void UVMesh<T>::Tangent2ObjectNormals(
    Eigen::Ref<const Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> inputTangentNormalImage,
    Eigen::Ref<Eigen::Matrix<Eigen::Vector3<T>, -1, -1>> outputObjectNormalImage,
    bool flipY
) const
{
    if (m_tangents.size() == 0)
    {
        m_tangents = CalculateMeshTangents(m_triangulatedBaseMesh);
    }

    if (inputTangentNormalImage.rows() != outputObjectNormalImage.rows() ||
        inputTangentNormalImage.cols() != outputObjectNormalImage.cols() ||
        inputTangentNormalImage.rows() != m_triangleIndicesImg.rows() ||
        inputTangentNormalImage.cols() != m_triangleIndicesImg.cols())
    {
        CARBON_CRITICAL("invalid image sizes");
    }

    const int width = (int)inputTangentNormalImage.rows();
    const int height = (int)inputTangentNormalImage.cols();
    const auto& mesh = m_triangulatedBaseMesh;

    TaskThreadPool::ParallelFor(height, [&](int y) {
        for (int x = 0; x < width; ++x)
        {
            Eigen::Vector3<T> normal = Eigen::Vector3<T>(T(0), T(0), T(0.0));
            Eigen::Vector3<T> bc = BarycentricsImage()(x, y);
            int tID = TriangleIndicesImage()(x, y);
            if (tID >= 0)
            {
                Eigen::Vector3<T> tangentNormal = inputTangentNormalImage(x, y);
                tangentNormal[0] = (tangentNormal[0] - T(0.5)) * T(2);
                tangentNormal[1] = (tangentNormal[1] - T(0.5)) * T(2);
                const Eigen::Vector3i tri = mesh.Triangles().col(tID);
                const Eigen::Vector3i texTri = mesh.TexTriangles().col(tID);
                Eigen::Vector3<T> interpolatedNormal = bc[0] * mesh.VertexNormals().col(tri[0]) +
                                                        bc[1] * mesh.VertexNormals().col(tri[1]) +
                                                        bc[2] * mesh.VertexNormals().col(tri[2]);
                Eigen::Vector4<T> interpolatedTangent = bc[0] * m_tangents.col(texTri[0]) +
                                                        bc[1] * m_tangents.col(texTri[1]) +
                                                        bc[2] * m_tangents.col(texTri[2]);
                Eigen::Vector3<T> interpolatedBitangent = interpolatedTangent[3] * interpolatedNormal.cross(interpolatedTangent.template head<3>());

                Eigen::Vector3<T> objectNormal = interpolatedTangent.template head<3>() * tangentNormal[0]
                                               + interpolatedBitangent * tangentNormal[1]
                                               + interpolatedNormal * tangentNormal[2];
                if (flipY)
                {
                    objectNormal[1] = T(1) - objectNormal[1];
                }
                normal = objectNormal;
            }
            outputObjectNormalImage(x, y) = normal;
        }
    });
}

template <class T>
Eigen::Matrix<Eigen::Vector4<T>, -1, -1> UVMesh<T>::TangentImage()
{
    const int width = (int)m_normalImg.rows();
    const int height = (int)m_normalImg.cols();

    Eigen::Matrix<Eigen::Vector4<T>, -1, -1> tangentImage = Eigen::Matrix<Eigen::Vector4<T>, -1, -1>::Constant(width, height, Eigen::Vector4<T>::Zero());

    if (m_tangents.size() == 0)
    {
        m_tangents = CalculateMeshTangents(m_triangulatedBaseMesh);
    }
    
    const auto& mesh = m_triangulatedBaseMesh;

    TITAN_NAMESPACE::TaskThreadPool::ParallelFor(height, [&](int y) {
        for (int x = 0; x < width; ++x)
        {
            Eigen::Vector3<T> bc = BarycentricsImage()(x, y);
            int tID = TriangleIndicesImage()(x, y);
            if (tID >= 0)
            {
                const Eigen::Vector3i texTri = mesh.TexTriangles().col(tID);
                Eigen::Vector4<T> interpolatedTangent = bc[0] * m_tangents.col(texTri[0]) +
                                                        bc[1] * m_tangents.col(texTri[1]) +
                                                        bc[2] * m_tangents.col(texTri[2]);
                interpolatedTangent.head(3).normalize();
                tangentImage(x, y) = interpolatedTangent;
            }
        }
    });

    return tangentImage;
}

template class UVMesh<float>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
