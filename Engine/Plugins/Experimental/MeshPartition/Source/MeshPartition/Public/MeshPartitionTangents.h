// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Math/Vector.h"
#include "UObject/ObjectMacros.h"

#include "MeshPartitionTangents.generated.h"

#define UE_API MESHPARTITION_API

namespace UE::MeshPartition
{
struct IDependencyInterface;

/**
 * Tangents expected by the mesh partition material.
 * Mesh builders should get the tangents from TryComputeTangentFrame, and should not test for specific values.
 */
UENUM()
enum class EMeshPartitionTangentMode : uint8
{
	// No requirement. Each mesh builder uses its own tangents, e.g. the static mesh build's bRecomputeTangents.
	Default = 0,
	// Tangents ignore the channel UVs. On flat ground the tangent is the mesh's +X axis and the binormal is its +Y axis.
	// Use with materials that apply world-projected normal maps authored for landscape. Matches the world axes only for an unrotated partition.
	MeshAxisAligned = 1,
};

USTRUCT()
struct FMeshPartitionTangentSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Tangents")
	EMeshPartitionTangentMode Mode = EMeshPartitionTangentMode::Default;

	bool operator==(const FMeshPartitionTangentSettings& InOther) const = default;

	/** Adds the settings to a hash. Adds nothing when the settings set no per-vertex tangent. */
	UE_API void GatherDependencies(IDependencyInterface& InDependencies) const;
};

struct FMeshPartitionTangentFrame
{
	FVector3f Tangent = FVector3f::XAxisVector;
	FVector3f Binormal = FVector3f::YAxisVector;
	/** Sign of the binormal relative to the cross product of the normal and the tangent. */
	float BinormalSign = 1.0f;
};

/** @return Whether TryComputeTangentFrame sets a frame for these settings. If so, mesh builders should skip their own tangent computation. */
UE_API bool SetsPerVertexTangents(const FMeshPartitionTangentSettings& InSettings);

/**
 * Computes the tangent frame that the settings require at a vertex.
 * The return value depends only on the settings, and equals SetsPerVertexTangents(InSettings).
 * @param InPosition Vertex position, as stored in the mesh being built.
 * @param InNormal Vertex normal, as stored in the mesh being built. Does not need to be unit length.
 * @return false if the settings set no per-vertex tangent, in which case the mesh builder keeps its own tangents.
 */
UE_API bool TryComputeTangentFrame(const FMeshPartitionTangentSettings& InSettings, const FVector3f& InPosition, const FVector3f& InNormal, FMeshPartitionTangentFrame& OutFrame);

} // namespace UE::MeshPartition

#undef UE_API
