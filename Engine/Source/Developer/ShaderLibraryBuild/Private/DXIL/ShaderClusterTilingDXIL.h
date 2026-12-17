// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "D3D/Materialization/LLVMClusterCommon.h"
#include "D3D/Materialization/LLVMClusterTable.h"
#include "ShaderClusteringBuilderDXIL.h"

struct FClusterIgnoreTemplate
{
	void operator()(uint32 Rank, TConstArrayView<uint8> Key) const
	{
	}
};

inline uint32 ClusterTileAddressCode(int32 Item, int32 HomeItem, uint32 Port)
{
	constexpr uint32 MaxTilesBack = 23;

	// Tiles back in the high bits, port in the low
	const uint32 TilesBack = static_cast<uint32>(Item - HomeItem);

	return (TilesBack <= MaxTilesBack && Port <= GClusterMaxPort) ? ((TilesBack << GClusterTilesBackShift) | Port) : GClusterInvalidAddressCode;
}

struct FClusterCandidate
{
	/** Template hash */
	uint64 Hash = 0;

	/** Rank when admitted */
	uint32 Rank = 0;

	/** Whether the table admits the window */
	bool bAdmitted = false;

	/** Whether the window saves bytes */
	bool bSaves = false;

	/** Key bytes at this length */
	int32 KeyLength = 0;

	/** External ports at this length */
	int32 ExternalCount = 0;
};

template <typename FOnTemplate>
inline void CaptureTemplates(const FClusterFunction& Function, const FLLVMClusterTable& Table, int32 Start, FOnTemplate&& OnTemplate)
{
	FClusterWindow Window;
	Window.Reset(Function, Start);

	// Every admitted length at this start
	for (int32 Length = 1; Length <= GClusterWindowMax && Window.Extend(); Length++)
	{
		if (const uint32* Rank = Table.RankOfHash.Find(Window.Hash()))
		{
			OnTemplate(*Rank, TConstArrayView<uint8>(Window.Key.GetData(), Window.Key.Num()));
		}
	}
}

template <typename FOnTemplate>
inline void ClusterTileFunction(const FClusterFunction& Function, const FLLVMClusterTable& Table, TArray<FClusterTile>& OutTiles, FOnTemplate&& OnTemplate)
{
	FClusterWindow Window;
	FClusterCandidate Candidates[GClusterWindowMax];

	// Left to right, a tile or a single step at a time
	int32 Start = 0;
	while (Start < Function.Instructions.Num())
	{
		Window.Reset(Function, Start);

		// Every length at this start, shortest first so the key grows in place
		int32 Lengths = 0;
		for (int32 Length = 1; Length <= GClusterWindowMax && Window.Extend(); Length++)
		{
			FClusterCandidate& Candidate = Candidates[Length - 1];
			Candidate.Hash = Window.Hash();
			Candidate.KeyLength = Window.Key.Num();
			Candidate.ExternalCount = Window.ExternalLocals.Num();
			Candidate.bSaves = Window.SavedBytes() > 0;

			// Admitted by the table?
			const uint32* Rank = Table.RankOfHash.Find(Candidate.Hash);
			Candidate.bAdmitted = Rank != nullptr;
			Candidate.Rank = Rank ? *Rank : 0;

			if (Rank)
			{
				OnTemplate(*Rank, TConstArrayView<uint8>(Window.Key.GetData(), Candidate.KeyLength));
			}

			Lengths++;
		}

		// Greedy longest admitted window first
		bool bPlaced = false;
		for (int32 Length = Lengths; Length >= GClusterWindowMin; Length--)
		{
			const FClusterCandidate& Candidate = Candidates[Length - 1];
			if (!Candidate.bAdmitted || !Candidate.bSaves)
			{
				continue;
			}

			// Place it
			FClusterTile& Tile = OutTiles.AddDefaulted_GetRef();
			Tile.Start = Start;
			Tile.Length = Length;
			Tile.Rank = Candidate.Rank;
			Tile.Locals.Append(Window.ExternalLocals.GetData(), Candidate.ExternalCount);

			// The census still wants the templates of windows starting inside the tile
			for (int32 Inner = Start + 1; Inner < Start + Length; Inner++)
			{
				CaptureTemplates(Function, Table, Inner, OnTemplate);
			}

			Start += Length;
			bPlaced = true;
			break;
		}

		// Nothing fits, the instruction stays plain
		if (!bPlaced)
		{
			Start++;
		}
	}
}
