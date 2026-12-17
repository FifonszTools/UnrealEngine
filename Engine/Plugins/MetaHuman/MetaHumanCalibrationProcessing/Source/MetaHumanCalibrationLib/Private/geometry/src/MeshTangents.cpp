// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <geo/MeshTangents.h>

#include <cmath>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

Eigen::Matrix<float, 4, -1> CalculateMeshTangents(const Mesh<float>& mesh)
{
    return CalculateMeshTangents(mesh, mesh.Vertices(), mesh.VertexNormals());
}

Eigen::Matrix<float, 4, -1> CalculateMeshTangents(const Mesh<float>& topology, const Eigen::Matrix<float, 3, -1>& vertices, const Eigen::Matrix<float, 3, -1>& normals)
{
    if (topology.NumQuads() > 0) {
        CARBON_CRITICAL("only triangulated meshes are supported in order to ensure that triangulation is consistent");
    }
    if (topology.NumTexcoords() == 0 || (topology.NumTriangles() != topology.NumTexTriangles())) {
        CARBON_CRITICAL("only meshes with texture coordinates can be used for tangents calculations");
    }
    if (normals.size() == 0)
    {
        CARBON_CRITICAL("missing normals for mesh tangents calulations");
    }


    auto removeNormalComponentAndNormalize = [](const Eigen::Vector3f& vec, const Eigen::Vector3f& normal) -> Eigen::Vector3f {
        return (vec - vec.dot(normal) * normal).normalized();
    };

    const float detThreshold = 0.0f; // 0.000001f //(value in UE deformer shader)
    int numDiscardedTriangles = 0;
    // int numNegative = 0;

    Eigen::Matrix<float, 4, -1> tangents = Eigen::Matrix<float, 4, -1>::Zero(4, topology.NumTexcoords());
    for (int i = 0; i < topology.NumTriangles(); ++i) {
        const Eigen::Vector3i face = topology.Triangles().col(i);
        const Eigen::Vector3f v0 = vertices.col(face[0]);
        const Eigen::Vector3f v1 = vertices.col(face[1]);
        const Eigen::Vector3f v2 = vertices.col(face[2]);
        const Eigen::Vector3i texFace = topology.TexTriangles().col(i);
        Eigen::Vector2f texcoord0 = topology.Texcoords().col(texFace[0]);
        Eigen::Vector2f texcoord1 = topology.Texcoords().col(texFace[1]);
        Eigen::Vector2f texcoord2 = topology.Texcoords().col(texFace[2]);
        const Eigen::Vector3f Q1 = v1 - v0;
        const Eigen::Vector3f Q2 = v2 - v0;
        const Eigen::Vector2f st1 = texcoord1 - texcoord0;
        const Eigen::Vector2f st2 = texcoord2 - texcoord0;
        const float det = st1.x() * st2.y() - st1.y() * st2.x();
        if (fabs(det) < detThreshold) {
            numDiscardedTriangles++;
        }
        Eigen::Vector3f tangent = st2[1] * Q1 - st1[1] * Q2;
        Eigen::Vector3f bitangent = - st2[0] * Q1 + st1[0] * Q2;

        if (det < 0) {
            tangent = -tangent;
            bitangent = -bitangent;
            // numNegative++;
        }
        for (int k = 0; k < 3; ++k) {
            const Eigen::Vector3f normal = normals.col(face[k]);
            const Eigen::Vector3f projectedTangent = removeNormalComponentAndNormalize(tangent, normal);
            // const Eigen::Vector3f projectedBitangent = removeNormalComponentAndNormalize(bitangent, normal);
            // project the tangent onto the normal
            const Eigen::Vector3f vNext = vertices.col(face[k < 2 ? k + 1 : 0]);
            const Eigen::Vector3f vPrev = vertices.col(face[k > 0 ? k - 1 : 2]);
            const Eigen::Vector3f v = vertices.col(face[k]);
            const Eigen::Vector3f edge0 = removeNormalComponentAndNormalize(vNext - v, normal);
            const Eigen::Vector3f edge1 = removeNormalComponentAndNormalize(vPrev - v, normal);
            const float fCos = edge0.dot(edge1);
            const float fAngle = acos(std::clamp(fCos, -1.0f, 1.0f));
            tangents.block(0, texFace[k], 3, 1) += fAngle * projectedTangent;
            tangents(3, texFace[k]) += std::copysign(1.0f, det);
            // bitangents.col(texFace[k]) += fAngle * projectedBitangent;

        }
    }
    for (int i = 0; i < (int)tangents.cols(); ++i) {
        tangents.block(0, i, 3, 1).normalize();
        tangents(3, i) = tangents(3, i) <= 0 ? -1.0f : 1.0f;
        // bitangents.col(i).normalize();
    }
    if (numDiscardedTriangles > 0) {
        LOG_WARNING("num discarded triangles: {} of {}", numDiscardedTriangles, topology.NumTriangles());
    }
    // if (numNegative > 0)
    // {
    //     LOG_WARNING("num negative triangles: {} of {}", numNegative, topology.NumTriangles());
    // }

    return tangents;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
