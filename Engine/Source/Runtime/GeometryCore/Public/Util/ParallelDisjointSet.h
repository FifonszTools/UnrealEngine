// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/ParallelFor.h"
#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include <atomic>

namespace UE::Geometry
{

/**
 * Disjoint set (union-find) for building connected components in a ParallelFor. Find and Union can be called from many threads at once.
 * Find returns the lowest ID in a set, and NumberSets numbers the sets by lowest ID. Both results are the same for any order of unions and any thread timing.
 * For serial use, or to track set sizes, use FSizedDisjointSet.
 */
class FParallelDisjointSet
{
public:
	FParallelDisjointSet() = default;
	explicit FParallelDisjointSet(int32 NumIDs)
	{
		Init(NumIDs);
	}
	FParallelDisjointSet(const FParallelDisjointSet&) = delete;
	FParallelDisjointSet& operator=(const FParallelDisjointSet&) = delete;
	FParallelDisjointSet(FParallelDisjointSet&&) = default;
	FParallelDisjointSet& operator=(FParallelDisjointSet&&) = default;

	/** Makes every ID from 0 to NumIDs - 1 its own set */
	void Init(int32 NumIDs)
	{
		Parents.SetNumUninitialized(NumIDs);
		std::atomic<int32>* ParentData = Parents.GetData();
		for (int32 ID = 0; ID < NumIDs; ID++)
		{
			new (ParentData + ID) std::atomic<int32>(ID);
		}
	}

	int32 Num() const
	{
		return Parents.Num();
	}

	/**
	 * @return the lowest ID in ID's set.
	 * Safe to call during unions on other threads. The result is then an ID in the same set, not always the lowest.
	 */
	int32 Find(int32 ID)
	{
		checkSlow(ID >= 0 && ID < Parents.Num());
		std::atomic<int32>* ParentData = Parents.GetData();
		int32 Parent = ParentData[ID].load(std::memory_order_relaxed);
		while (Parent != ID)
		{
			const int32 GrandParent = ParentData[Parent].load(std::memory_order_relaxed);
			if (GrandParent == Parent)
			{
				return Parent;
			}
			// Point ID at its grandparent (path halving). OK if the exchange fails.
			ParentData[ID].compare_exchange_weak(Parent, GrandParent, std::memory_order_relaxed);
			ID = GrandParent;
			Parent = ParentData[ID].load(std::memory_order_relaxed);
		}
		return ID;
	}

	/** Merges the sets of A and B. Safe to call from many threads at once. */
	void Union(int32 A, int32 B)
	{
		for (;;)
		{
			A = Find(A);
			B = Find(B);
			if (A == B)
			{
				return;
			}
			// Hang the higher root under the lower one. A root is always its set's lowest ID.
			if (A < B)
			{
				Swap(A, B);
			}
			int32 Expected = A;
			if (Parents.GetData()[A].compare_exchange_strong(Expected, B, std::memory_order_relaxed))
			{
				return;
			}
		}
	}

	/**
	 * Numbers the sets in the order of their lowest IDs. Call after all unions. Runs in parallel.
	 * Example, for triangle components: NumberSets([&Mesh](int32 TID) { return Mesh.IsTriangle(TID); }, SetIndex)
	 * @param IsMember Returns whether an ID is a 'member', an ID to include in the numbering. Every ID passed to Union must be a member. Called from several threads at once.
	 * @param OutSetIndex Per ID, the index of its set, or INDEX_NONE for an ID that isn't a member
	 * @return the number of sets
	 */
	int32 NumberSets(TFunctionRef<bool(int32)> IsMember, TArray<int32>& OutSetIndex)
	{
		const int32 NumParents = Parents.Num();
		TArray<int32> Roots, RootsInChunk;
		Roots.SetNumUninitialized(NumParents);
		const int32 NumChunks = (NumParents + ChunkSize - 1) / ChunkSize;
		RootsInChunk.SetNumZeroed(NumChunks);
		ParallelFor(TEXT("ParallelDisjointSetFindRoots"), NumChunks, 1, [this, NumParents, &Roots, &RootsInChunk, &IsMember](int32 Chunk)
		{
			int32 NumRoots = 0;
			for (int32 ID = Chunk * ChunkSize, End = FMath::Min(NumParents, ID + ChunkSize); ID < End; ID++)
			{
				Roots[ID] = IsMember(ID) ? Find(ID) : INDEX_NONE;
				checkSlow(Roots[ID] == INDEX_NONE || IsMember(Roots[ID]));
				NumRoots += Roots[ID] == ID ? 1 : 0;
			}
			RootsInChunk[Chunk] = NumRoots;
		});
		// Replace each chunk's root count with the set index of its first root
		int32 NumSets = 0;
		for (int32& Count : RootsInChunk)
		{
			const int32 FirstSet = NumSets;
			NumSets += Count;
			Count = FirstSet;
		}
		OutSetIndex.SetNumUninitialized(NumParents);
		ParallelFor(TEXT("ParallelDisjointSetNumberRoots"), NumChunks, 1, [NumParents, &Roots, &RootsInChunk, &OutSetIndex](int32 Chunk)
		{
			int32 NextSet = RootsInChunk[Chunk];
			for (int32 ID = Chunk * ChunkSize, End = FMath::Min(NumParents, ID + ChunkSize); ID < End; ID++)
			{
				OutSetIndex[ID] = Roots[ID] == ID ? NextSet++ : INDEX_NONE;
			}
		});
		// Copy each root's index to the other members of its set
		ParallelForTemplate(TEXT("ParallelDisjointSetNumberMembers"), NumParents, ChunkSize, [&Roots, &OutSetIndex](int32 ID)
		{
			if (Roots[ID] != INDEX_NONE && Roots[ID] != ID)
			{
				OutSetIndex[ID] = OutSetIndex[Roots[ID]];
			}
		});
		return NumSets;
	}

private:
	/** IDs per parallel task */
	static constexpr int32 ChunkSize = 16384;

	TArray<std::atomic<int32>> Parents;
};

} // namespace UE::Geometry
