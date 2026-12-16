// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "MeshPartitionMeshData.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Math/Box.h"
#include "Math/Box2D.h"
#include "Math/IntPoint.h"
#include "Math/Transform.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

/** Rasterizes the per vertex channel weights of mesh terrain meshes looking straight down in world space. The meshes only exist in the editor. */
namespace UE::MeshPartition::PCGMeshTerrainChannelWeightRasterizer
{
	/** How the size of the texture is chosen. Texels are square in world space either way. */
	enum class ESizeMode : uint8
	{
		// Texels have a given world size, and the texture gets as many of them as it takes to cover the bounds.
		TexelSize,
		// The longest side of the bounds gets a given number of texels.
		Resolution
	};

	/** A mesh to rasterize, with the transform that takes it to world space. */
	struct FRasterMesh
	{
		TSharedPtr<const FMeshData> Mesh;
		FTransform Transform = FTransform::Identity;
	};

	struct FRasterParams
	{
		// World bounds to rasterize. Only their X and Y extents are used.
		FBox Bounds = FBox(ForceInit);

		ESizeMode SizeMode = ESizeMode::TexelSize;

		// World size of the side of a texel. Used in the texel size mode.
		double TexelSize = 100.0;

		// Number of texels along the longest side of the bounds. Used in the resolution mode.
		int32 Resolution = 1024;

		// One output slice per entry, in this order.
		TArray<FName> Channels;
	};

	/** Texture layout of a rasterization. */
	struct FRasterLayout
	{
		// Zero when the bounds have no area to rasterize, or the texel size or the resolution is not positive. Not limited to what a texture can hold.
		FIntPoint Size = FIntPoint::ZeroValue;

		// World size of the side of a texel.
		double TexelSize = 0.0;

		// World rectangle the texture covers. It is centered on the bounds, and reaches up to one texel past them on the sides that are not a whole number of texels.
		FBox2D CoveredRect = FBox2D(ForceInit);
	};

	struct FRasterResult
	{
		FRasterLayout Layout;

		// One slice per channel of the params. Row major, with row 0 on the minimum Y of the covered rectangle and column 0 on its minimum X.
		// A texel with no terrain under its center is zero on every slice.
		TArray<TArray<float>> Slices;

		// Channels that none of the meshes has. Their slices hold zero.
		TArray<FName> MissingChannels;

		// Number of texels with terrain under their center.
		int64 NumCoveredTexels = 0;

		// The rasterization was cancelled, and the slices are not usable.
		bool bCancelled = false;
	};

	/** Gets the texture layout the params give. Only their bounds and size settings are used. */
	FRasterLayout ComputeLayout(const FRasterParams& InParams);

	/** Rasterizes the channels of the meshes looking straight down in world space. Each texel takes the topmost surface under its center. */
	FRasterResult Rasterize(TConstArrayView<FRasterMesh> InMeshes, const FRasterParams& InParams, TFunctionRef<bool()> InShouldCancel);
}

#endif // WITH_EDITOR
