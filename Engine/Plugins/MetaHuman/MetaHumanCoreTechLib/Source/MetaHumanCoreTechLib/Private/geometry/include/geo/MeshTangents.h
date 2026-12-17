// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Math.h>
#include <geo/Mesh.h>


CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

/**
 * @brief Calculates mesh tangents matching the MikkTSpace implementation (using a single tangent per texcoord). The sign of the tangent is in the w component.
 * @warning Only works for textured triangle meshes.
 * @warning No sign support.
 */
Eigen::Matrix<float, 4, -1> CalculateMeshTangents(const Mesh<float>& mesh);

/**
 * @brief Calculates mesh tangents matching the MikkTSpace implementation (using a single tangent per texcoord). The sign of the tangent is in the w component.
 * @warning Only works for textured triangle meshes.
 * @warning No sign support.
 */
Eigen::Matrix<float, 4, -1> CalculateMeshTangents(const Mesh<float>& topology, const Eigen::Matrix<float, 3, -1>& vertices, const Eigen::Matrix<float, 3, -1>& vertexNormals);


CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
