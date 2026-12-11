// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"

#define UE_API GAUSSIANSPLAT_API

namespace GaussianSplat::EditMasks
{
	static constexpr uint32 SplatsPerMask = 64;

	/** Returns true if bit Index of Mask is set. Bits past the end of Mask read as 0. */
	inline bool TestBit(TConstArrayView<uint64> Mask, uint32 Index)
	{
		const uint32 MaskIndex = Index / SplatsPerMask;
		return MaskIndex < uint32(Mask.Num()) && ((Mask[MaskIndex] >> (Index % SplatsPerMask)) & 1) != 0;
	}
}

#if WITH_EDITORONLY_DATA

struct FGaussianSplatCluster;
class UGaussianSplat;
class UGaussianSplatEditSession;

/** Indicates how a selection query combines with the existing selection. */
enum class EGaussianSplatSelectionMode : uint8
{
	Replace,
	Add,
	Subtract
};

/** Edit state of 64 consecutive editor splats; bit N of entry W is editor splat W * 64 + N. */
struct FGaussianSplatEditMask
{
	uint64 WorkingHidden = 0;
	uint64 Selected = 0;
};

namespace GaussianSplat::EditMasks
{
	/** Returns a mask with the lowest Count bits set. Count is clamped to 64. */
	UE_API uint64 CreateBitMask(uint32 Count);

	/**
	 * Returns the LOD0 runtime clusters of InSplat, or an empty view if it has no runtime data, an invalid cluster hierarchy,
	 * or LOD0 splats that are not every editor splat in order.
	 */
	UE_API TConstArrayView<FGaussianSplatCluster> GetEditableLOD0Clusters(const UGaussianSplat& InSplat);

	/**
	 * Fills OutMask with one entry per 64 editor splats of Session's source asset. OutMask is empty if the session has no
	 * source asset or source preview, GetEditableLOD0Clusters returns no clusters for the source preview, or no bit is set.
	 */
	UE_API void BuildEditMask(const UGaussianSplatEditSession& Session, TArray<FGaussianSplatEditMask>& OutMask);
}

#endif // WITH_EDITORONLY_DATA

#undef UE_API
