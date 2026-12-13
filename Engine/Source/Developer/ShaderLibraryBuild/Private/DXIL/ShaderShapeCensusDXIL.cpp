// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderShapeCensusDXIL.h"
#include "D3D/ShaderRuntimeClusteringDXIL.h"
#include "Hash/xxhash.h"
#include "ShaderClusteringBuilderDXIL.h"
#include "ShaderClusterTilingDXIL.h"
#include "ShaderRuntimeCommon.h"

#if WITH_EDITORONLY_DATA

inline constexpr uint32 GCensusBigramShift = 32;
inline constexpr uint32 GCensusSlotKeyRankShift = 16;
inline constexpr uint32 GCensusSlotKeySlotShift = 8;
inline constexpr uint32 GCensusKilobyte = 1024;
inline constexpr uint32 GCensusShapeEntryBytes = sizeof(FLLVMClusterShape);
inline constexpr uint32 GCensusSuccessorRankBytes = sizeof(uint16);
inline constexpr uint32 GCensusSuccessorCountBytes = 1;

struct FCensusTemplateCapture
{
	void operator()(uint32 Rank, TConstArrayView<uint8> Key) const
	{
		// First sighting wins
		if (!Worker.Templates.Contains(Rank))
		{
			Worker.Templates.Add(Rank, TArray<uint8>(Key.GetData(), Key.Num()));
		}
	}

	/** Destination census */
	FLLVMClusterCensus& Worker;
};

struct FCensusShapeCandidate
{
	/** Template hash */
	uint64 Hash = 0;

	/** Estimated bytes saved across the sample */
	int64 Saved = 0;

	/** Occurrences */
	uint32 Count = 0;

	/** Resident cost, template bytes plus the shape entry and its successor reserve */
	uint32 Cost = 0;
};

struct FCensusPartCandidate
{
	/** Part hash */
	uint64 Hash = 0;

	/** Estimated bytes saved across the sample */
	int64 Saved = 0;

	/** Part stats */
	const FClusterCensusPart* Part = nullptr;
};

struct FCensusSuccessor
{
	/** Following rank */
	uint32 Rank = 0;

	/** Occurrences */
	uint32 Count = 0;
};

static void CountWindows(const FClusterFunction& Function, FLLVMClusterCensus& Worker)
{
	FClusterWindow Window;

	// Every window at every start
	for (int32 Start = 0; Start < Function.Instructions.Num(); Start++)
	{
		Window.Reset(Function, Start);

		for (int32 Length = GClusterWindowMin; Length <= GClusterWindowMax && Window.Extend(); Length++)
		{
			FClusterCensusShape& Stat = Worker.Shapes.FindOrAdd(Window.Hash());
			Stat.Count++;
			Stat.InlineBytesTotal += Window.Bits / 8;

			// Shape metrics on first sight
			if (Stat.Count == 1)
			{
				Stat.Cost = Window.Key.Num();
				Stat.Externals = static_cast<uint8>(FMath::Min<int32>(Window.ExternalLocals.Num(), MAX_uint8));
				Stat.Length = static_cast<uint8>(Length);
			}
		}
	}
}

static void CollectPredictorStats(const FClusterFunction& Function, const TArray<FClusterTile>& Tiles, FLLVMClusterCensus& Worker)
{
	// Value homes by item and port, as the writer addresses them
	TArray<FClusterValueHome> Homes;
	Homes.SetNum(Function.LocalValues);

	TArray<int32> TileAtStart;
	TileAtStart.Init(INDEX_NONE, Function.Instructions.Num());
	for (int32 TileIndex = 0; TileIndex < Tiles.Num(); TileIndex++)
	{
		TileAtStart[Tiles[TileIndex].Start] = TileIndex;
	}

	// Items in order, tiles and plain instructions alike
	int32 Item = 0;
	uint32 PreviousShape = ~0u;

	for (int32 i = 0; i < Function.Instructions.Num();)
	{
		const int32 TileIndex = TileAtStart[i];
		const int32 Length = TileIndex != INDEX_NONE ? Tiles[TileIndex].Length : 1;

		if (TileIndex != INDEX_NONE)
		{
			const FClusterTile& Tile = Tiles[TileIndex];
			const int64 TileValuesBefore = Function.Instructions[Tile.Start].ValuesBefore;

			// Bigram with the previous tile
			if (PreviousShape != ~0u)
			{
				Worker.Bigrams.FindOrAdd((static_cast<uint64>(PreviousShape) << GCensusBigramShift) | Tile.Rank)++;
			}
			PreviousShape = Tile.Rank;

			// Address code per argument slot
			for (int32 ArgIndex = 0; ArgIndex < Tile.Locals.Num() && ArgIndex < GLLVMClusterSlotModeCount; ArgIndex++)
			{
				const int64 Local = Tile.Locals[ArgIndex];
				if (Local < 0 || Local >= TileValuesBefore)
				{
					continue;
				}

				const FClusterValueHome& Home = Homes[static_cast<int32>(Local)];
				const uint32 Code = ClusterTileAddressCode(Item, Home.Item, Home.Port);
				if (Code != GClusterInvalidAddressCode)
				{
					Worker.SlotCodes.FindOrAdd((static_cast<uint64>(Tile.Rank) << GCensusSlotKeyRankShift) | (static_cast<uint64>(ArgIndex) << GCensusSlotKeySlotShift) | Code)++;
				}
			}

			// Coverage
			Worker.TiledInstructions += Length;
		}

		// Values produced by the item take its ports in order
		uint32 Port = 0;
		for (int32 j = i; j < i + Length; j++)
		{
			if (Function.Instructions[j].HasValue())
			{
				Homes[Function.Instructions[j].ValuesBefore] = FClusterValueHome{ Item, Port++ };
			}
		}

		Item++;
		i += Length;
	}
}

void FShaderRuntimeShapeCensusDXIL::SurveyFunction(const LLVMBlock& Block, const FLLVMClusterTable& Committed, FLLVMClusterCensus& Worker, const FClusterNumbering& Numbering, bool bByteAlignedRecords)
{
	FClusterFunction Function;
	if (!Function.Collect(Block, Numbering, bByteAlignedRecords))
	{
		return;
	}

	// Sample size for the report
	Worker.InstructionCount += Function.Instructions.Num();

	// Counting pass before selection, tiling pass after
	if (!Committed.bSelected)
	{
		CountWindows(Function, Worker);
		return;
	}

	// Tile against the selected shapes, learning the predictors

	TArray<FClusterTile> Tiles;
	ClusterTileFunction(Function, Committed, Tiles, FCensusTemplateCapture{ Worker });

	CollectPredictorStats(Function, Tiles, Worker);
}

void FShaderRuntimeShapeCensusDXIL::SurveyParts(DXBCPhysicalBlockScan& Scan, FLLVMClusterCensus& Worker)
{
	for (uint32 i = 0; i < Scan.GetSectionCount(); i++)
	{
		const DXBCPhysicalBlock& Block = Scan.GetPhysicalBlock(i);
		if (Scan.GetSectionType(i) == DXBCPhysicalBlockType::DXIL || Block.length < GClusterMinPartBytes)
		{
			continue;
		}

		// Non DXIL parts of some size
		FClusterCensusPart& Part = Worker.Parts.FindOrAdd(FShaderClusteringBuilderDXIL::HashPart(Block));
		Part.Count++;

		// Bytes kept on first sight
		if (Part.Count == 1)
		{
			Part.FourCC = static_cast<uint32>(Scan.GetSectionType(i));
			Part.Bytes.Append(Block.ptr, Block.length);
		}
	}
}

void FShaderRuntimeShapeCensusDXIL::Merge(FLLVMClusterCensus& Dest, const FLLVMClusterCensus& Source)
{
	Dest.ModuleCount += Source.ModuleCount;
	Dest.InstructionCount += Source.InstructionCount;
	Dest.TiledInstructions += Source.TiledInstructions;

	// Shapes, parts, templates, bigrams, slot codes
	for (const TPair<uint64, FClusterCensusShape>& Pair : Source.Shapes)
	{
		FClusterCensusShape& Stat = Dest.Shapes.FindOrAdd(Pair.Key);
		if (Stat.Count == 0)
		{
			Stat = Pair.Value;
		}
		else
		{
			Stat.Count += Pair.Value.Count;
			Stat.InlineBytesTotal += Pair.Value.InlineBytesTotal;
		}
	}

	// Part bytes travel with the first sighting
	for (const TPair<uint64, FClusterCensusPart>& Pair : Source.Parts)
	{
		FClusterCensusPart& Part = Dest.Parts.FindOrAdd(Pair.Key);
		if (Part.Count == 0)
		{
			Part = Pair.Value;
		}
		else
		{
			Part.Count += Pair.Value.Count;
		}
	}

	for (const TPair<uint32, TArray<uint8>>& Pair : Source.Templates)
	{
		if (!Dest.Templates.Contains(Pair.Key))
		{
			Dest.Templates.Add(Pair.Key, Pair.Value);
		}
	}

	// Counts add up
	for (const TPair<uint64, uint32>& Pair : Source.Bigrams)
	{
		Dest.Bigrams.FindOrAdd(Pair.Key) += Pair.Value;
	}

	for (const TPair<uint64, uint32>& Pair : Source.SlotCodes)
	{
		Dest.SlotCodes.FindOrAdd(Pair.Key) += Pair.Value;
	}
}

static bool SavesMorePerByte(const FCensusShapeCandidate& A, const FCensusShapeCandidate& B)
{
	// A.Saved / A.Cost against B.Saved / B.Cost without the division
	const int64 Left = A.Saved * static_cast<int64>(B.Cost);
	const int64 Right = B.Saved * static_cast<int64>(A.Cost);

	return Left != Right ? Left > Right : A.Hash < B.Hash;
}

static bool MoreFrequent(const FCensusShapeCandidate& A, const FCensusShapeCandidate& B)
{
	return A.Count != B.Count ? A.Count > B.Count : A.Hash < B.Hash;
}

static bool PartSavesMore(const FCensusPartCandidate& A, const FCensusPartCandidate& B)
{
	return A.Saved != B.Saved ? A.Saved > B.Saved : A.Hash < B.Hash;
}

static bool PartHashLess(const FCensusPartCandidate& A, const FCensusPartCandidate& B)
{
	return A.Hash < B.Hash;
}

void FShaderRuntimeShapeCensusDXIL::Select(FLLVMClusterTable& Dest, FLLVMClusterCensus& DestCensus, const FLLVMClusterCensus& Source, int64 ShapeBudgetBytes, int64 PartsBudgetBytes, float MinGain)
{
	constexpr uint32 ReservedSuccessors = 5;
	constexpr uint32 SuccessorReserveBytes = GCensusSuccessorCountBytes + ReservedSuccessors * GCensusSuccessorRankBytes;

	Dest.Reset();

	// Shapes seen at least twice that save bytes after reference and argument cost, priced at their resident bytes
	TArray<FCensusShapeCandidate> Candidates;
	Candidates.Reserve(Source.Shapes.Num());

	int32 BelowFloor = 0;

	for (const TPair<uint64, FClusterCensusShape>& Pair : Source.Shapes)
	{
		const FClusterCensusShape& Stat = Pair.Value;
		if (Stat.Count < 2)
		{
			continue;
		}

		// One copy stays inline as the template, the others become references
		const int64 ReferenceCost = static_cast<int64>(Stat.Count) * (GClusterReferenceBytes + GClusterExternalRefBytes * Stat.Externals);
		const int64 Saved = static_cast<int64>(Stat.InlineBytesTotal - Stat.InlineBytesTotal / Stat.Count) - ReferenceCost;
		if (Saved <= 0)
		{
			continue;
		}

		// Below the gain floor?
		const uint32 ResidentCost = Stat.Cost + GCensusShapeEntryBytes + SuccessorReserveBytes;
		if (static_cast<double>(Saved) < static_cast<double>(MinGain) * ResidentCost)
		{
			BelowFloor++;
			continue;
		}

		Candidates.Add(FCensusShapeCandidate{ Pair.Key, Saved, Stat.Count, ResidentCost });
	}

	// Best saving per resident byte first
	Candidates.Sort(SavesMorePerByte);

	// Single greedy pass by saving per resident byte under the budget
	TArray<FCensusShapeCandidate> Admitted;
	int64 UsedBytes = 0;
	int64 SavedBytes = 0;

	// Skip what does not fit, smaller candidates further down may
	for (const FCensusShapeCandidate& Candidate : Candidates)
	{
		if (UsedBytes + Candidate.Cost > ShapeBudgetBytes)
		{
			continue;
		}

		Admitted.Add(Candidate);
		UsedBytes += Candidate.Cost;
		SavedBytes += Candidate.Saved;
	}

	// Frequent shapes get the small ranks
	Admitted.Sort(MoreFrequent);

	// Ranks are assigned now, templates come with the tiling pass
	Dest.Shapes.SetNum(Admitted.Num());
	Dest.RankOfHash.Reserve(Admitted.Num());

	for (int32 Rank = 0; Rank < Admitted.Num(); Rank++)
	{
		Dest.Shapes[Rank].Count = Admitted[Rank].Count;
		Dest.RankOfHash.Add(Admitted[Rank].Hash, static_cast<uint32>(Rank));
	}

	// Container parts seen at least twice, the token costs eight bytes per use
	TArray<FCensusPartCandidate> PartCandidates;
	PartCandidates.Reserve(Source.Parts.Num());

	for (const TPair<uint64, FClusterCensusPart>& Pair : Source.Parts)
	{
		const FClusterCensusPart& Part = Pair.Value;
		if (Part.Count < 2)
		{
			continue;
		}

		const int64 Saved = static_cast<int64>(Part.Count - 1) * Part.Bytes.Num() - static_cast<int64>(Part.Count) * GClusterPartTokenBytes;
		if (Saved <= 0)
		{
			continue;
		}

		PartCandidates.Add(FCensusPartCandidate{ Pair.Key, Saved, &Part });
	}

	// Biggest saving first under the parts budget
	PartCandidates.Sort(PartSavesMore);

	TArray<FCensusPartCandidate> AdmittedParts;
	int64 UsedPartBytes = 0;
	int64 SavedPartBytes = 0;

	for (const FCensusPartCandidate& Candidate : PartCandidates)
	{
		if (UsedPartBytes + Candidate.Part->Bytes.Num() > PartsBudgetBytes)
		{
			continue;
		}

		AdmittedParts.Add(Candidate);
		UsedPartBytes += Candidate.Part->Bytes.Num();
		SavedPartBytes += Candidate.Saved;
	}

	// Parts are looked up by binary search
	AdmittedParts.Sort(PartHashLess);

	Dest.Parts.Reserve(AdmittedParts.Num());
	Dest.PartBytes.Reserve(static_cast<int32>(UsedPartBytes));

	// Part bytes back to back
	for (const FCensusPartCandidate& Candidate : AdmittedParts)
	{
		FLLVMClusterPart& Part = Dest.Parts.AddDefaulted_GetRef();
		Part.Hash = Candidate.Hash;
		Part.Offset = Dest.PartBytes.Num();
		Part.Length = Candidate.Part->Bytes.Num();
		Dest.PartBytes.Append(Candidate.Part->Bytes);
	}

	// Selection figures kept for the commit time report
	DestCensus = FLLVMClusterCensus();
	DestCensus.ShapeSavings.Reserve(Admitted.Num());
	for (const FCensusShapeCandidate& Candidate : Admitted)
	{
		DestCensus.ShapeSavings.Add(Candidate.Saved);
	}

	Dest.bSelected = true;
	Dest.bCommitted = false;

	// Report
	const int64 EntryBytes = static_cast<int64>(Admitted.Num()) * GCensusShapeEntryBytes;
	const int64 ReserveBytes = static_cast<int64>(Admitted.Num()) * SuccessorReserveBytes;

	UE_LOGF(
		LogShaderRuntime, Display,
		"Shape selection: %d candidates (%d below the gain floor of %.1fx), %d admitted (%lldKB resident, %lldKB of it entries, %lldKB successor reserve, %lldKB saved over %llu instructions), %d parts admitted (%lldKB, %lldKB saved)",
		Candidates.Num(), BelowFloor, MinGain, Admitted.Num(), UsedBytes / GCensusKilobyte, EntryBytes / GCensusKilobyte, ReserveBytes / GCensusKilobyte, SavedBytes / GCensusKilobyte, Source.InstructionCount,
		AdmittedParts.Num(), UsedPartBytes / GCensusKilobyte, SavedPartBytes / GCensusKilobyte
	);
}

static void MeasureTemplate(TConstArrayView<uint8> Template, FLLVMClusterShape& Shape)
{
	const uint8* Ptr = Template.GetData();
	const uint8* End = Ptr + Template.Num();

	Shape.InstructionCount = 0;
	Shape.ExternalCount = 0;
	Shape.ProducedCount = 0;

	// Instructions, values and the highest external port
	while (Ptr < End)
	{
		const uint64 Head = ClusterReadVarUInt(Ptr);
		const uint32 OperandCount = static_cast<uint32>(ClusterReadVarUInt(Ptr));

		// Head flags carry the value bit
		Shape.InstructionCount++;
		Shape.ProducedCount += (Head & GClusterInstructionHasValue) != 0;

		for (uint32 OpIndex = 0; OpIndex < OperandCount; OpIndex++)
		{
			const uint64 Packed = ClusterReadVarUInt(Ptr);
			if (static_cast<EClusterOperandKind>(Packed & GClusterOperandKindMask) == EClusterOperandKind::External)
			{
				Shape.ExternalCount = static_cast<uint8>(FMath::Max<uint32>(Shape.ExternalCount, static_cast<uint32>(Packed >> GClusterOperandKindBits) + 1));
			}
		}
	}
}

static bool SucceedsMore(const FCensusSuccessor& A, const FCensusSuccessor& B)
{
	return A.Count != B.Count ? A.Count > B.Count : A.Rank < B.Rank;
}

void FShaderRuntimeShapeCensusDXIL::Commit(FLLVMClusterTable& Table, const FLLVMClusterCensus* Census, int64 ShapeBudgetBytes)
{
	constexpr int32 MaxSuccessors = 64;
	constexpr uint32 MaxSuccessorRank = MAX_uint16;
	constexpr uint32 MinSuccessorCount = 2;

	// Selected and not yet sealed?
	if (!Table.bSelected || Table.bCommitted)
	{
		return;
	}

	// Without a tiling pass there are no templates
	if (!Census || Census->Templates.IsEmpty())
	{
		UE_LOGF(LogShaderRuntime, Warning, "Committing shape table without a tiling pass, no shape is usable");
	}

	// Templates recorded by the tiling pass, shapes never seen again stay empty and unusable
	Table.Templates.Reset();
	int32 UsableShapes = 0;

	// Templates back to back, measured as they land
	for (int32 Rank = 0; Rank < Table.Shapes.Num(); Rank++)
	{
		FLLVMClusterShape& Shape = Table.Shapes[Rank];
		const TArray<uint8>* Template = Census ? Census->Templates.Find(static_cast<uint32>(Rank)) : nullptr;
		if (!Template)
		{
			Shape.TemplateOffset = 0;
			Shape.TemplateLength = 0;
			continue;
		}

		Shape.TemplateOffset = Table.Templates.Num();
		Shape.TemplateLength = static_cast<uint16>(Template->Num());
		Table.Templates.Append(*Template);
		MeasureTemplate(*Template, Shape);
		UsableShapes++;
	}

	// Successor lists, followers seen at least twice, two byte ranks only
	TArray<TArray<FCensusSuccessor>> Lists;
	Lists.SetNum(Table.Shapes.Num());

	// Followers from the bigrams
	if (Census)
	{
		for (const TPair<uint64, uint32>& Pair : Census->Bigrams)
		{
			const uint32 Previous = static_cast<uint32>(Pair.Key >> GCensusBigramShift);
			const uint32 Next = static_cast<uint32>(Pair.Key & MAX_uint32);
			if (Lists.IsValidIndex(Previous) && Next <= MaxSuccessorRank && Pair.Value >= MinSuccessorCount)
			{
				Lists[Previous].Add(FCensusSuccessor{ Next, Pair.Value });
			}
		}
	}

	// Most frequent followers first, a byte of them at most
	for (TArray<FCensusSuccessor>& List : Lists)
	{
		List.Sort(SucceedsMore);
		List.SetNum(FMath::Min(MaxSuccessors, List.Num()));
	}

	// Successor lists are priced at commit, the least frequent shapes lose theirs until the table fits the budget
	int64 ResidentBytes = static_cast<int64>(Table.Templates.Num()) + static_cast<int64>(Table.Shapes.Num()) * (GCensusShapeEntryBytes + GCensusSuccessorCountBytes);
	for (const TArray<FCensusSuccessor>& List : Lists)
	{
		ResidentBytes += static_cast<int64>(List.Num()) * GCensusSuccessorRankBytes;
	}

	int32 TrimmedLists = 0;
	for (int32 Rank = Table.Shapes.Num() - 1; Rank >= 0 && ResidentBytes > ShapeBudgetBytes; Rank--)
	{
		if (Lists[Rank].IsEmpty())
		{
			continue;
		}

		ResidentBytes -= static_cast<int64>(Lists[Rank].Num()) * GCensusSuccessorRankBytes;
		Lists[Rank].Reset();
		TrimmedLists++;
	}

	// Flatten the lists
	Table.Successors.Reset();
	for (int32 Rank = 0; Rank < Table.Shapes.Num(); Rank++)
	{
		const TArray<FCensusSuccessor>& List = Lists[Rank];

		FLLVMClusterShape& Shape = Table.Shapes[Rank];
		Shape.SuccessorOffset = Table.Successors.Num();
		Shape.SuccessorCount = static_cast<uint8>(List.Num());

		for (const FCensusSuccessor& Successor : List)
		{
			Table.Successors.Add(static_cast<uint16>(Successor.Rank));
		}
	}

	// Slot modes, a code predicted only when it is right most of the time
	const int32 SlotCount = Table.Shapes.Num() * GLLVMClusterSlotModeCount;

	TArray<uint32> SlotTotal;
	TArray<uint32> SlotBestCount;
	TArray<uint8> SlotBestCode;
	SlotTotal.Init(0, SlotCount);
	SlotBestCount.Init(0, SlotCount);
	SlotBestCode.Init(0, SlotCount);

	// Best code per slot
	if (Census)
	{
		for (const TPair<uint64, uint32>& Pair : Census->SlotCodes)
		{
			const uint32 Rank = static_cast<uint32>(Pair.Key >> GCensusSlotKeyRankShift);
			const uint32 Slot = static_cast<uint32>((Pair.Key >> GCensusSlotKeySlotShift) & MAX_uint8);
			const uint8 Code = static_cast<uint8>(Pair.Key & MAX_uint8);
			if (!Table.Shapes.IsValidIndex(Rank) || Slot >= static_cast<uint32>(GLLVMClusterSlotModeCount))
			{
				continue;
			}

			const int32 Index = Rank * GLLVMClusterSlotModeCount + Slot;
			SlotTotal[Index] += Pair.Value;

			if (Pair.Value > SlotBestCount[Index] || (Pair.Value == SlotBestCount[Index] && Code < SlotBestCode[Index]))
			{
				SlotBestCount[Index] = Pair.Value;
				SlotBestCode[Index] = Code;
			}
		}
	}

	// A slot predicts when its best code wins the majority
	int32 PredictedSlots = 0;
	for (int32 Rank = 0; Rank < Table.Shapes.Num(); Rank++)
	{
		for (int32 Slot = 0; Slot < GLLVMClusterSlotModeCount; Slot++)
		{
			const int32 Index = Rank * GLLVMClusterSlotModeCount + Slot;
			const bool bPredict = SlotBestCount[Index] * 2 > SlotTotal[Index];
			Table.Shapes[Rank].SlotModes[Slot] = bPredict ? SlotBestCode[Index] : 0;
			PredictedSlots += bPredict;
		}
	}

	// Seal
	Table.bCommitted = true;

	// Report
	const int32 EntryBytes = Table.Shapes.Num() * static_cast<int32>(GCensusShapeEntryBytes + GCensusSuccessorCountBytes);
	const int32 SuccessorBytes = Table.Successors.Num() * static_cast<int32>(GCensusSuccessorRankBytes);

	int32 ListsKept = 0;
	for (const FLLVMClusterShape& Shape : Table.Shapes)
	{
		ListsKept += Shape.SuccessorCount > 0;
	}

	UE_LOGF(
		LogShaderRuntime, Display,
		"Shape table committed: %d shapes (%d usable), %dKB templates, %dKB entries with slot modes (%d predicted slots), %dKB successor ranks (%d lists kept, %d trimmed to fit), %lldKB resident of %lldKB budget, %d parts (%dKB)",
		Table.Shapes.Num(), UsableShapes, Table.Templates.Num() / GCensusKilobyte, EntryBytes / GCensusKilobyte, PredictedSlots,
		SuccessorBytes / GCensusKilobyte, ListsKept, TrimmedLists, ResidentBytes / GCensusKilobyte, ShapeBudgetBytes / GCensusKilobyte, Table.Parts.Num(), Table.PartBytes.Num() / GCensusKilobyte
	);
}

#endif // WITH_EDITORONLY_DATA
