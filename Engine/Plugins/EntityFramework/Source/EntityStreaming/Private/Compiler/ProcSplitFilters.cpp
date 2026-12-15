// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ProcSplitFilters.h"

#if WITH_EDITOR
#include "EntityStreamingLog.h"
#include "Misc/Paths.h"

namespace UE::EntityStreaming::Private
{
	/** Path of the entity that owns the given entity: the same path without its last object name. */
	static FSoftObjectPath GetParentEntityPath(const FSoftObjectPath& InEntityPath)
	{
		const FString& SubPath = InEntityPath.GetSubPathString();
		int32 LastDelimiter = INDEX_NONE;
		if (!SubPath.FindLastChar(TEXT('.'), LastDelimiter))
		{
			return FSoftObjectPath();
		}
		return FSoftObjectPath(InEntityPath.GetAssetPath(), SubPath.Left(LastDelimiter));
	}

	static bool IsMixingFilters(const FGraphCompiler::FCellNode& InCell)
	{
		const TArray<FEntityStreamingFilterGroup>* Filters = nullptr;
		for (const TArray<FGraphCompiler::FCellNode::FEntity>* Entities : { &InCell.Entities, &InCell.InnerEntities })
		{
			for (const FGraphCompiler::FCellNode::FEntity& Entity : *Entities)
			{
				if (!Filters)
				{
					Filters = &Entity.Filters;
				}
				else if (*Filters != Entity.Filters)
				{
					return true;
				}
			}
		}
		return false;
	}
}

bool FProcSplitFilters::Execute(const FGraphCompiler& InCompiler, FGraphCompiler::FIntermediateGraphTree& InOutIGT)
{
	using namespace UE::EntityStreaming::Private;
	using FCellNode = FGraphCompiler::FCellNode;
	using FEntity = FCellNode::FEntity;

	TBitArray<> MixedCells(false, InOutIGT.Num());
	bool bHasMixedCells = false;
	for (int32 CellIndex = 0; CellIndex < InOutIGT.Num(); CellIndex++)
	{
		if (IsMixingFilters(InOutIGT[CellIndex]))
		{
			MixedCells[CellIndex] = true;
			bHasMixedCells = true;
		}
	}

	// A cell is filtered by the filters of its entities, which are the same for all of them once mixed cells are split.
	auto SetCellFilters = [](FGraphCompiler::FIntermediateGraphTree& InIGT)
	{
		for (FCellNode& Cell : InIGT)
		{
			Cell.Filters = Cell.Entities.Num() ? Cell.Entities[0].Filters : TArray<FEntityStreamingFilterGroup>();
		}
	};

	if (!bHasMixedCells)
	{
		SetCellFilters(InOutIGT);
		return true;
	}

	// Lay out the new cells: a mixed cell is replaced, in place, by one cell per set of filter groups.
	// The entities of the new cells of a mixed cell are kept aside until every entity has its new cell.
	TArray<FCellNode> NewCells;
	TArray<TArray<int32>> OldToNew;
	TMap<int32, TArray<FEntity>> SplitCellEntities;
	TMap<FSoftObjectPath, int32> EntityCells;

	OldToNew.SetNum(InOutIGT.Num());
	for (int32 CellIndex = 0; CellIndex < InOutIGT.Num(); CellIndex++)
	{
		const FCellNode& Cell = InOutIGT[CellIndex];

		if (!MixedCells[CellIndex])
		{
			const int32 NewCellIndex = NewCells.Add(Cell);
			OldToNew[CellIndex].Add(NewCellIndex);

			// Edges are rebuilt below
			NewCells[NewCellIndex].Dependents.Reset();
			NewCells[NewCellIndex].Prerequisites.Reset();

			for (const TArray<FEntity>* Entities : { &Cell.Entities, &Cell.InnerEntities })
			{
				for (const FEntity& Entity : *Entities)
				{
					EntityCells.Add(Entity.Path, NewCellIndex);
				}
			}
			continue;
		}

		TArray<const TArray<FEntityStreamingFilterGroup>*> CellFilters;
		for (const TArray<FEntity>* Entities : { &Cell.Entities, &Cell.InnerEntities })
		{
			for (const FEntity& Entity : *Entities)
			{
				int32 GroupIndex = CellFilters.IndexOfByPredicate([&Entity](const TArray<FEntityStreamingFilterGroup>* Filters) { return *Filters == Entity.Filters; });
				if (GroupIndex == INDEX_NONE)
				{
					GroupIndex = CellFilters.Add(&Entity.Filters);

					// The bounds of the mixed cell are kept: the graph has no bounds per entity.
					const int32 NewCellIndex = NewCells.Add(
					{
						.Bounds = Cell.Bounds,
						.bIsSpatial = Cell.bIsSpatial,
						.StreamingDistance = Cell.StreamingDistance
					});
					OldToNew[CellIndex].Add(NewCellIndex);
				}

				const int32 NewCellIndex = OldToNew[CellIndex][GroupIndex];
				SplitCellEntities.FindOrAdd(NewCellIndex).Add(Entity);
				EntityCells.Add(Entity.Path, NewCellIndex);
			}
		}
	}

	auto FindParentCell = [&EntityCells](const FEntity& InEntity)
	{
		const int32* ParentCellIndex = EntityCells.Find(GetParentEntityPath(InEntity.Path));
		return ParentCellIndex ? *ParentCellIndex : INDEX_NONE;
	};

	// Fill the new cells of the mixed cells. An entity is a root entity of its cell when its parent is in another cell,
	// and that other cell is then a prerequisite: this is how the cells of the grid got their root entities and edges.
	for (TPair<int32, TArray<FEntity>>& SplitCell : SplitCellEntities)
	{
		const int32 NewCellIndex = SplitCell.Key;
		FCellNode& NewCell = NewCells[NewCellIndex];

		for (FEntity& Entity : SplitCell.Value)
		{
			for (const FTopLevelAssetPath& Asset : Entity.Assets)
			{
				NewCell.Assets.AddUnique(Asset);
			}

			const int32 ParentCellIndex = FindParentCell(Entity);
			if (ParentCellIndex == NewCellIndex)
			{
				NewCell.InnerEntities.Add(MoveTemp(Entity));
			}
			else
			{
				if (ParentCellIndex != INDEX_NONE)
				{
					NewCell.Prerequisites.AddUnique(ParentCellIndex);
				}
				NewCell.Entities.Add(MoveTemp(Entity));
			}
		}
	}

	// Rebuild the prerequisites that came from the graph
	for (int32 CellIndex = 0; CellIndex < InOutIGT.Num(); CellIndex++)
	{
		const FCellNode& Cell = InOutIGT[CellIndex];
		const TArray<int32>& CellNewIndices = OldToNew[CellIndex];

		for (int32 PrerequisiteIndex : Cell.Prerequisites)
		{
			const TArray<int32>& PrerequisiteNewIndices = OldToNew[PrerequisiteIndex];

			if (!MixedCells[CellIndex] && !MixedCells[PrerequisiteIndex])
			{
				NewCells[CellNewIndices[0]].Prerequisites.AddUnique(PrerequisiteNewIndices[0]);
				continue;
			}

			// One side was split: the prerequisite goes from the cell of a root entity to the cell of its parent.
			bool bFoundPrerequisite = false;
			for (int32 NewCellIndex : CellNewIndices)
			{
				FCellNode& NewCell = NewCells[NewCellIndex];
				for (const FEntity& Entity : NewCell.Entities)
				{
					const int32 ParentCellIndex = FindParentCell(Entity);
					if (PrerequisiteNewIndices.Contains(ParentCellIndex))
					{
						NewCell.Prerequisites.AddUnique(ParentCellIndex);
						bFoundPrerequisite = true;
					}
				}
			}

			// Never drop an edge of the graph: keep it for every new cell when no entity explains it.
			if (!bFoundPrerequisite)
			{
				UE_LOGF(LogEntityStreaming, Warning, "Filter split: no entity of cell %d (%ls...) has its parent in prerequisite cell %d (%ls...), the prerequisite is kept for every cell they were split into",
					CellIndex, Cell.Entities.Num() ? *Cell.Entities[0].Path.ToString() : TEXT(""),
					PrerequisiteIndex, InOutIGT[PrerequisiteIndex].Entities.Num() ? *InOutIGT[PrerequisiteIndex].Entities[0].Path.ToString() : TEXT(""));

				for (int32 NewCellIndex : CellNewIndices)
				{
					for (int32 PrerequisiteNewIndex : PrerequisiteNewIndices)
					{
						NewCells[NewCellIndex].Prerequisites.AddUnique(PrerequisiteNewIndex);
					}
				}
			}
		}
	}

	// Dependents mirror prerequisites
	for (int32 NewCellIndex = 0; NewCellIndex < NewCells.Num(); NewCellIndex++)
	{
		NewCells[NewCellIndex].Prerequisites.Sort();
		for (int32 PrerequisiteIndex : NewCells[NewCellIndex].Prerequisites)
		{
			NewCells[PrerequisiteIndex].Dependents.Add(NewCellIndex);
		}
	}

	UE_LOGF(LogEntityStreaming, Log, "Filter split: %d cells mixed streaming filters, %d cells became %d", MixedCells.CountSetBits(), InOutIGT.Num(), NewCells.Num());

	InOutIGT = MoveTemp(NewCells);
	SetCellFilters(InOutIGT);

	return true;
}

#endif // WITH_EDITOR
