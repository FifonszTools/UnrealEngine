// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "CoreTypes.h"
#include "HAL/IConsoleManager.h"
#include "Rendering/PositionVertexBuffer.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "Rendering/SkeletalMeshLODModel.h"

// Index buffer cache optimization (CacheOptimizeIndexBuffer) is in MeshBuild's IndexBufferOptimization.h.
namespace BuildOptimizationThirdParty
{
	/*------------------------------------------------------------------------------
	NVIDIA tessellation library adjacency index buffers.
	------------------------------------------------------------------------------*/

	namespace NvTriStripHelper
	{
		/*****************************
		 * Skeletal mesh helpers
		 */
		MESHBUILDERCOMMON_API void BuildStaticAdjacencyIndexBuffer(
			const FPositionVertexBuffer& PositionVertexBuffer,
			const FStaticMeshVertexBuffer& VertexBuffer,
			const TArray<uint32>& Indices,
			TArray<uint32>& OutPnAenIndices
		);

		MESHBUILDERCOMMON_API void BuildSkeletalAdjacencyIndexBuffer(
			const TArray<FSoftSkinVertex>& VertexBuffer,
			const uint32 TexCoordCount,
			const TArray<uint32>& Indices,
			TArray<uint32>& OutPnAenIndices
		);
	}
}
