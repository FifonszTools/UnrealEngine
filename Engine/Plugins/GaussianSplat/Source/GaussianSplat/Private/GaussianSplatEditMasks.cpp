// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditMasks.h"

#if WITH_EDITORONLY_DATA

#include "GaussianSplat.h"
#include "GaussianSplatCluster.h"
#include "GaussianSplatEditSession.h"
#include "GaussianSplatFormats.h"

#include "CoreGlobals.h"
#include "Math/UnrealMathUtility.h"

namespace GaussianSplat::EditMasks
{
	uint64 CreateBitMask(uint32 Count)
	{
		return Count >= SplatsPerMask ? ~uint64(0) : (uint64(1) << Count) - 1;
	}

	TConstArrayView<FGaussianSplatCluster> GetEditableLOD0Clusters(const UGaussianSplat& InSplat)
	{
		const FGaussianSplatFormat* RuntimeFormat = InSplat.GetRuntimeData<FGaussianSplatFormat>();
		if (!RuntimeFormat)
		{
			return {};
		}

		TArray<FGaussianSplatFormat::FDataRange> LevelTable;
		if (!RuntimeFormat->BuildLevelTable(LevelTable))
		{
			return {};
		}

		// Masks map LOD0 runtime splat N to editor splat N, so LOD0 must hold every editor splat
		const FGaussianSplatFormat::FDataRange& LOD0 = LevelTable[0];
		if (int64(LOD0.SplatCount) != int64(InSplat.GetNumSplats()))
		{
			return {};
		}

		const TConstArrayView<FGaussianSplatCluster> Clusters = MakeConstArrayView(RuntimeFormat->Clusters).Slice(int32(LOD0.ClusterOffset), int32(LOD0.ClusterCount));
		uint32 NextSplatOffset = LOD0.SplatOffset;
		for (const FGaussianSplatCluster& Cluster : Clusters)
		{
			if (Cluster.SplatOffset != NextSplatOffset)
			{
				return {};
			}
			NextSplatOffset += Cluster.SplatCount;
		}

		return Clusters;
	}

	void BuildEditMask(const UGaussianSplatEditSession& Session, TArray<FGaussianSplatEditMask>& OutMask)
	{
		OutMask.Reset();

		const UGaussianSplat* Asset = Session.GetSourceAsset();
		const UGaussianSplat* SourcePreview = Session.GetSourcePreview();
		if (!Asset || !SourcePreview || Session.GetEditableClusters().IsEmpty())
		{
			return;
		}

		const TConstArrayView<uint64> WorkingHidden = Session.GetWorkingHiddenMask();
		const TConstArrayView<uint64> Selected = Session.GetSelectedMask();
		auto GetMask = [](TConstArrayView<uint64> Masks, int32 MaskIndex)
		{
			return Masks.IsValidIndex(MaskIndex) ? Masks[MaskIndex] : 0;
		};

		bool bAnyBitSet = false;
		const int32 NumMasks = FMath::DivideAndRoundUp(Asset->GetNumSplats(), int32(SplatsPerMask));
		OutMask.SetNumUninitialized(NumMasks);
		for (int32 MaskIndex = 0; MaskIndex < NumMasks; ++MaskIndex)
		{
			FGaussianSplatEditMask& Mask = OutMask[MaskIndex];
			Mask.WorkingHidden = GetMask(WorkingHidden, MaskIndex);
			Mask.Selected = GetMask(Selected, MaskIndex);
			bAnyBitSet |= (Mask.WorkingHidden | Mask.Selected) != 0;
		}

		if (!bAnyBitSet)
		{
			OutMask.Reset();
		}
	}
}

#endif // WITH_EDITORONLY_DATA
