// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderLibrary/DXIL/ShaderMaterializerBuilderDXIL.h"
#include "Compression/OodleDataCompression.h"
#include "D3D/DXBCShaderFormatHelper.h"
#include "D3D/Materialization/LLVMTableHandler.h"
#include "D3D/Materialization/LLVMUtils.h"
#include "D3D/ShaderRuntimeClusteringDXIL.h"
#include "D3D/ShaderRuntimeMaterializerDXILInternal.h"
#include "GPUReshape/DXBC/DXBCHeader.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"
#include "GPUReshape/DXILPhysicalBlockScan.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LLVM/LLVMBlockMetadata.h"
#include "GPUReshape/LLVM/LLVMRecordReader.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"
#include "HAL/IConsoleManager.h"
#include "Hash/xxhash.h"
#include "ShaderClusteringBuilderDXIL.h"
#include "ShaderMaterializerBuilderDXILPrivate.h"
#include "ShaderRuntimeCommon.h"
#include "ShaderRuntimeStats.h"
#include "ShaderShapeCensusDXIL.h"

/**
 * LLVM-DXIL Module De-Materialization through Canonicalization
 * 
 * LLVM-IR is functionally an interop format, which, by definition, needs to re-contextualize operations, typing, etc.
 * at code boundaries. While standard, it unfortunately means that we functionally duplicate the near-exact same context
 * across a multitude of shaders for no real good reason. So, the basic idea is to extract (de-materialize) this information
 * and share (canonicalize) it across a wealth of shaders. Each shader should only store what it itself does uniquely,
 * the rest can be inferred.
 *	  
 *   ? De-Materialization saves between 20-30% of typical shader byte-sizes, with a mean re-materialization cost of ~0.264ms. 
 * 
 * The idea itself is rather simple. Find all records that are likely to be summarized, move their contents to a shared table,
 * canonicalize their indices, and patch remaining references. Done!
 * 
 *   ... But, as usual, practice is always a bit more difficult, though doable.
 *
 * The single most important implementation detail is that we rely on LLVMs *implicit* references to said canonicalized records,
 * i.e., any particular type record, value record, etc. may not exist alone, nor do they carry semantic weight by themselves. But instead
 * they are referenced by function instructions, root metadata nodes, etc. i.e., if we keep the top-most references, the rest of the 
 * acyclic graph can be pulled in. With this, we can de-materialize most blocks and completely throw away any form of ordering information.
 *
 * Now, the downside to this is that the reconstructed module is not a 1:1 representation. Semantically they are identical by definition,
 * but the bit-code may be re-ordered slightly as the DAG references may not follow the same order. The memory wins are so good that this
 * is a no-brainer. Modules are instead validated by identical (DXIL, not BC) dissasembly.
 * 
 * The rest is mechanical, but important nonetheless:
 *
 *   1. Symmetric Canonical-Bias VBR Encoding
 *   
 *      The single most important thing is how we differentiate implicit references, i.e., is this index a canonical index? or something
 *      already in the module? And, the way we differentiate this has to be careful to not affect the variable bit rate encoding by too much.
 *      
 *      If we just encode a high bit somewhere it would result in excessive VBR chunking and waste considerable space. So, naturally, the best place
 *      to put such indices is right after the smallest possible numeric window. i.e.,
 *         0 | Reserved Value Space | Canonical Value Space | N
 *                                  ^
 *                                  - Canonical Bias
 *                                  
 *      The great thing is that we can determine what the smallest possible value space is, just iterate whichever block we are in,
 *      collect the value allocations, and there we go. We refer to this reserved space offset as the canonical bias. This bias
 *      is in fact serialized with the de-materialized module for safety.
 *      
 *      One very important bit is that this is efficient for another reason. Any canonical value index would logically appear before the
 *      block that is referencing it (* unless inlined), especially in case the of function references. As function local references are
 *      relative value indices, by putting such indices *after* the reserved range they are in practice symmetric in terms of overall VBR-chunk
 *      "overhead". This is assuming that the function block is uniformly referencing canonicals, which is likely true. But key point is, this
 *      indexing mechanism keeps the modified VBR operand overhead manageable.
 * 
 *   2. Two-pass materialization
 *   
 *      When a LLVM module is materialized, we of course need to patch the value indexing mechanisms to the *new* module. Within a
 *      single pass this is rather non-trivial, so we instead opt for a two-pass approach.
 *       - The first pass uses absolute indexing for materialized constructs, and leaves the existing *inline* indices intact
 *       - The second pass allocates the new indexing, properly accounting for the mix of old records and newly inserted records
 *       
 *      By carefully managing the indexing spaces (two in practice) instead of typical pointer chasing, we keep materialization fast.
 *
 *   3. Parallelism
 *   
 *		To enable parallelism typical canonical table building actually duplicate tables per-worker, with each de-materializing a unique
 *      set. Later, all tables are merged, each canonical form is merged by their structural type identity instead of any kind of indexing.
 *      
 *   4. Budgeting and Pruning
 *   
 *      Each canonical table is allowed a certain budget in MBs. After the canonical table has been built, it's pruned by selecting the most
 *      impactful records (i.e., how much they save in practice), te rest are thrown out.
 *      With this, we need to apply dematerialization once more to account for the *actual* accepted canonical forms. This is trivial.
 *
 * Pending items:
 *   - TODO: Canonical RID is huge, reduce it
 *   - TODO: Redundant canonical bias header emitting
 *   - TODO: Remove dead blocks?
 *   - TODO: Pre-stitch pass during archival?
 *   - TODO: Wasteful SetType handling
 *   - TODO: Do a pass on preallocations
 *   - TODO: Actual ordinality
 */

static TAutoConsoleVariable<float> CVarDXILMaterializerBudgetMB(
	TEXT("r.ShaderRuntime.Materializer.DXIL.BudgetMB"),
	1.0f,
	TEXT("Memory budget in MB for the canonical materialization table. ")
	TEXT("Entries that don't fit within the budget are left inline per-shader."),
	ECVF_Default
);

static TAutoConsoleVariable<bool> CVarDXILMaterializerClusteringVerify(
	TEXT("r.ShaderRuntime.Materializer.DXIL.ClusteringVerify"),
	false,
	TEXT("Expand every clustered function block on dematerialization and compare it with the original records"),
	ECVF_Default
);

static TAutoConsoleVariable<float> CVarDXILMaterializerShapeBudgetMB(
	TEXT("r.ShaderRuntime.Materializer.DXIL.ShapeBudgetMB"),
	4.0f,
	TEXT("Budget in MB for the clustering shape table"),
	ECVF_Default
);

static TAutoConsoleVariable<float> CVarDXILMaterializerShapeMinGain(
	TEXT("r.ShaderRuntime.Materializer.DXIL.ShapeMinGain"),
	4.0f,
	TEXT("Bytes a shape must save over the sample per resident table byte to be admitted"),
	ECVF_Default
);

static TAutoConsoleVariable<float> CVarDXILMaterializerPartsBudgetMB(
	TEXT("r.ShaderRuntime.Materializer.DXIL.PartsBudgetMB"),
	4.0f,
	TEXT("Budget in MB for the deduplicated DXBC container parts table"),
	ECVF_Default
);

struct FDematerializationValueHeads
{
	/** Local head of the inline values, i.e., not de-materialized */
	uint32 LinearDematerializedValueAllocator = 0;
	
	/** The current bias used to differentiate local value indexing from canonical value indexing */
	uint32 CanonicalBias = 0;
};

struct FDematerializationTableContext
{
	/** Assigned block for emitting */
	LLVMBlock* Block = nullptr;
	
	/** All linearly allocated values */
	TArray<FMaterializationValue> Values;
	
	/** All operands pending resolving */
	TArray<FMaterializationUnresolvedOperand> UnresolvedOperands;
	
	/** All heads used for indexing */
	FDematerializationValueHeads ValueHeads;
};

struct FDematerializationTypeTableContext : FDematerializationTableContext
{
	/** Name pending assignment */
	FAnsiString PendingName;
	
	/** Mask representing which types that "value carry", i.e., whose dependent records will conditionally allocate a value from */
	TBitArray<> TypeValueCarryMask;

	/** Parameter count per type */
	TArray<uint32> TypeParameterCounts;
};

struct FDematerializationMetaTableContext : FDematerializationTableContext
{
	/** Name pending assignment */
	FAnsiString PendingName;
};

struct FModuleDematerializationContext
{
	/** Canonical table being de-materialized to */
	FShaderRuntimeMaterializerDXIL::FCanonicalTable* Table = nullptr;
    
	/** Shared allocator for records */
	LinearBlockAllocator<sizeof(uint64_t) * 1024u> RecordAllocator{FBitcodeArena::Get()};
	
	/** Child tables */
	FDematerializationTypeTableContext TypeTable;
	FDematerializationTableContext     ValueTable;
	FDematerializationMetaTableContext MetaTable;
	FDematerializationTableContext     KindTable;

	/** Parameter count per function body */
	TArray<uint32> FunctionBodyParameterCounts;

	/** Function bodies dematerialized so far */
	int32 DematerializedFunctionBodies = 0;

	/** Values of the migrated constants per function body */
	TMap<LLVMBlock*, TArray<FMaterializationValue>> FunctionConstantValues;
};

static void PackOperandRange(TConstArrayView<uint64_t> Operands, TArray<uint8>& BitRange)
{
	DXStream Stream;
	LLVMBitStreamWriter Writer(Stream);
	
	Writer.VBR<uint32>(Operands.Num(), 4);
	
	for (uint64_t Operand : Operands)
	{
		Writer.VBR<uint64_t>(Operand, 6);
	}
	
	BitRange.Append(Stream.GetMutableData(), Stream.GetByteSize());
}

namespace Indexing
{
	static uint64_t EncodeCanonicalValue(FDematerializationTableContext& Table, uint64_t Index)
	{
		// All canonical indices are effectively just v+bias, this results in roughly symmetric VBRs
		// See summary for details
		return Index + Table.ValueHeads.CanonicalBias;
	}

	static uint32_t EncodeValue(FDematerializationTableContext& Table, const FMaterializationValue& Value)
	{
		// If runtime, use the inline value index
		if (Value.Type == EMaterializationValueType::Runtime)
		{
			return Value.ValueIndex;
		}
	
		// Otherwise we need to encode it
		return EncodeCanonicalValue(Table, Value.ValueIndex);
	}

	static uint32_t EncodeValue(FDematerializationTableContext& Table, uint32_t ValueIndex)
	{
		FMaterializationValue& Value = Table.Values[ValueIndex];
		return EncodeValue(Table, Value);
	}

	static LLVMRecord CreateRecord(FModuleDematerializationContext& Context)
	{
		// Store all the canonical biases for local value indexing
		LLVMRecord HeaderRecord;
		HeaderRecord.id = CanonicalGenericHeaderRecordId;
		HeaderRecord.opCount = 3;
		HeaderRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(HeaderRecord.opCount);
		HeaderRecord.ops[0] = Context.TypeTable.ValueHeads.CanonicalBias;
		HeaderRecord.ops[1] = Context.ValueTable.ValueHeads.CanonicalBias;
		HeaderRecord.ops[2] = Context.MetaTable.ValueHeads.CanonicalBias;
		return HeaderRecord;
	}
}

namespace Dematerialize
{
	/** Standard type, absolute indexed */
	static void TypeHandler(FModuleDematerializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset)
	{
		uint32 Value = Indexing::EncodeValue(Ctx.TypeTable, Record.Op32(RecordOffset));
		Record.ops[RecordOffset] = Value;
		RecordOffset++;
	}
	
	/** Standard relative (non-signed) value, with forward reference support */
	static void RelativeValueHandler(FModuleDematerializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat, bool bWithForwardType)
	{
		uint32_t Ref = Record.Op32(RecordOffset);
	
		// Resolved?
		if (Ref <= Anchor)
		{
			uint32 AbsoluteIndex = Anchor - Ref;
		
			FMaterializationValue& Value = Ctx.ValueTable.Values[AbsoluteIndex];
			switch (Value.Type)
			{
			case EMaterializationValueType::Canonical:
				// Encode the canonical index
				Record.ops[RecordOffset] = Indexing::EncodeCanonicalValue(Ctx.ValueTable, Value.ValueIndex);
				break;
			case EMaterializationValueType::Runtime:
				// Keep the index as is, but in demat space
				Record.ops[RecordOffset] = AnchorDemat - Value.ValueIndex;
				checkSlow(AnchorDemat >= Value.ValueIndex);
				break;
			}
		
			RecordOffset++;
		}
		else
		{
			// Unresolved may only reference *forward* function locals, so keep it as is
			Record.ops[RecordOffset] = Ref;
			RecordOffset++;
		
			// Unresolved always followed by a type
			if (bWithForwardType)
			{
				TypeHandler(Ctx, Record, RecordOffset);
			}
		}
	}
	
	/** Standard absolute value */
	static void AbsoluteValueHandler(FModuleDematerializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat)
	{
		uint32_t AbsoluteIndex = Record.Op32(RecordOffset);
	
		// Resolved?
		if (AbsoluteIndex <= Anchor)
		{
			FMaterializationValue& Value = Ctx.ValueTable.Values[AbsoluteIndex];
			switch (Value.Type)
			{
			case EMaterializationValueType::Canonical:
				// Encode the canonical index
				Record.ops[RecordOffset] = Indexing::EncodeCanonicalValue(Ctx.ValueTable, Value.ValueIndex);
				break;
			case EMaterializationValueType::Runtime:
				// Keep the index as is, but in demat space
				Record.ops[RecordOffset] = Value.ValueIndex;
				break;
			}
		
			RecordOffset++;
		}
		else
		{
			// Unresolved may only reference *forward* function locals, so keep it as is in demat-space
			uint32_t Offset = AbsoluteIndex - Anchor;
			Record.ops[RecordOffset] = AnchorDemat + Offset;
			RecordOffset++;
		}
	}

	/** Standard signed (implicitly relative) value */
	static void SignedValueHandler(FModuleDematerializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat)
	{
		int64 RefSigned = DecodeSigned(Record.Op32(RecordOffset));
	
		// Always rotated from the current anchor
		uint32 AbsoluteIndex;
		if (RefSigned < 0) {
			AbsoluteIndex = Anchor + static_cast<uint32_t>(-RefSigned);
		} else {
			AbsoluteIndex = Anchor - static_cast<uint32_t>(RefSigned);
		}
	
		FMaterializationValue& Value = Ctx.ValueTable.Values[AbsoluteIndex];
		switch (Value.Type)
		{
		case EMaterializationValueType::Canonical:
			// Encode the canonical index
			// TODO: This is a bit hacky no?
			Record.ops[RecordOffset] = Indexing::EncodeCanonicalValue(Ctx.ValueTable, Value.ValueIndex) << 1;
			break;
		case EMaterializationValueType::Runtime:
			// Keep the index as is, but in demat space
			Record.ops[RecordOffset] = EncodeSigned(static_cast<int64_t>(AnchorDemat) - static_cast<int64_t>(Value.ValueIndex));
			break;
		}
	
		RecordOffset++;
	}
}

TUniquePtr<IShaderMaterializerBuilderDXIL> IShaderMaterializerBuilderDXIL::Create(IShaderRuntimeMaterializer& Materializer)
{
	// FShaderRuntimeD3D is the only shader runtime with a materializer, and it is the DXIL one. The data driven
	// shader platform info is not loaded in UnrealPak, so callers cannot check the platform for D3D first.
	return MakeUnique<FShaderMaterializerBuilderDXIL>(static_cast<FShaderRuntimeMaterializerDXIL&>(Materializer));
}

bool IShaderMaterializerBuilderDXIL::IsClusteringEnabled()
{
	return FShaderClusteringBuilderDXIL::IsEnabled();
}

FShaderMaterializerBuilderDXIL::FShaderMaterializerBuilderDXIL(FShaderRuntimeMaterializerDXIL& InRuntime)
	: Runtime(InRuntime)
{
}

FShaderMaterializerBuilderDXIL::~FShaderMaterializerBuilderDXIL() = default;

void FShaderMaterializerBuilderDXIL::Discard(FShaderRuntimeCanonicalTable* Table)
{
	{
		FScopeLock Lock(&CensusLock);
		Censuses.Remove(static_cast<const FCanonicalTable*>(Table));
	}

	static_cast<IShaderRuntimeMaterializer&>(Runtime).Discard(Table);
}

FLLVMClusterCensus* FShaderMaterializerBuilderDXIL::FindCensus(const FCanonicalTable* Table)
{
	FScopeLock Lock(&CensusLock);
	const TUniquePtr<FLLVMClusterCensus>* Census = Censuses.Find(Table);
	return Census ? Census->Get() : nullptr;
}

FLLVMClusterCensus& FShaderMaterializerBuilderDXIL::FindOrAddCensus(const FCanonicalTable* Table)
{
	FScopeLock Lock(&CensusLock);
	TUniquePtr<FLLVMClusterCensus>& Census = Censuses.FindOrAdd(Table);
	if (!Census)
	{
		Census = MakeUnique<FLLVMClusterCensus>();
	}
	return *Census;
}

void FShaderMaterializerBuilderDXIL::Merge(FShaderRuntimeCanonicalTable* Dest, TConstArrayView<FShaderRuntimeCanonicalTable*> Tables)
{
	FBitcodeArenaMark Mark(FBitcodeArena::Get());
	
	/**
	 * Merge a set of canonical tables by their identities, and re-write the referencing within
	 */
	UE_LOGF(LogShaderRuntime, Display, "Merging %u canonical tables", Tables.Num());
	
	// Just merge them serially
	for (int32 i = 0; i < Tables.Num(); i++)
	{
		// Diagnostic
		if (!(i % FMath::Max(1, Tables.Num() / 10)))
		{
			UE_LOGF(LogShaderRuntime, Display, "\tMerging %u/%u", i, Tables.Num());
		}
		
		Merge(
			static_cast<FCanonicalTable*>(Dest),
			static_cast<FCanonicalTable*>(Tables[i])
		);
	}
}

static uint32 PackMaterializationHint(SIZE_T ArenaBytes, SIZE_T OutputBytes)
{
	// Output units high, arena units low, rounded up and saturated; a nonzero output half marks the word as a hint
	const uint64 ArenaUnits = FMath::Min<uint64>((ArenaBytes + GMaterializationHintUnitBytes - 1) / GMaterializationHintUnitBytes, GMaterializationHintUnitMask);
	const uint64 OutputUnits = FMath::Clamp<uint64>((OutputBytes + GMaterializationHintUnitBytes - 1) / GMaterializationHintUnitBytes, 1, GMaterializationHintUnitMask);

	return static_cast<uint32>((OutputUnits << GMaterializationHintOutputShift) | ArenaUnits);
}

bool FShaderMaterializerBuilderDXIL::Dematerialize(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* OpaqueTable, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out)
{
	return DematerializeModule(ShaderCode, static_cast<FCanonicalTable*>(OpaqueTable), Info, Out, nullptr);
}

bool FShaderMaterializerBuilderDXIL::SurveyShapes(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* CommittedTable, FShaderRuntimeCanonicalTable* WorkerTable, const FShaderRuntimeMaterializationInfo& Info)
{
#if WITH_EDITORONLY_DATA
	// Each worker owns a census
	FLLVMClusterCensus& Census = FindOrAddCensus(static_cast<FCanonicalTable*>(WorkerTable));

	// Surveying never writes the module back
	TArray<uint8> Unused;

	return DematerializeModule(ShaderCode, static_cast<FCanonicalTable*>(CommittedTable), Info, Unused, &Census);
#else
	return false;
#endif
}

bool FShaderMaterializerBuilderDXIL::HasShapeTable(FShaderRuntimeCanonicalTable* OpaqueTable)
{
	const FCanonicalTable* Table = static_cast<const FCanonicalTable*>(OpaqueTable);

	return Table->Cluster->bCommitted && !Table->Cluster->Shapes.IsEmpty();
}

static bool FindCanonicalTypeBias(const LLVMBlock& Root, uint32& OutTypeBias)
{
	// The type table header carries the bias every function block numbers its types against
	for (const LLVMBlock* Block : Root.blocks)
	{
		if (!Block->Is(LLVMReservedBlock::Type))
		{
			continue;
		}

		for (const LLVMRecord& Record : Block->records)
		{
			if (Record.id == CanonicalGenericHeaderRecordId && Record.opCount >= 1)
			{
				OutTypeBias = static_cast<uint32>(Record.ops[0]);
				return true;
			}
		}
	}

	return false;
}

static void CollectInlineTypes(const LLVMBlock& Root, TArray<const LLVMRecord*, TArenaAllocator<>>& OutInlineTypes)
{
	// Inline type ids count the value carrying records of the dematerialized type table in order
	for (const LLVMBlock* Block : Root.blocks)
	{
		if (!Block->Is(LLVMReservedBlock::Type))
		{
			continue;
		}

		for (const LLVMRecord& Record : Block->records)
		{
			switch (Record.id)
			{
				case CanonicalGenericHeaderRecordId:
				case static_cast<uint32>(LLVMTypeRecord::StructName):
				case static_cast<uint32>(LLVMTypeRecord::NumEntry):
					break;
				default:
					OutInlineTypes.Add(&Record);
					break;
			}
		}
	}
}

static bool TypeRefIsVoid(const FShaderRuntimeMaterializerDXIL::FCanonicalTable& Table, const TArray<const LLVMRecord*, TArenaAllocator<>>& InlineTypes, uint32 TypeBias, uint32 TypeRef)
{
	// Type references in the dematerialized type table use the same bias split as the function blocks
	if (TypeRef >= TypeBias && TypeRef < UINT32_MAX / 2)
	{
		const int32 CanonicalIndex = static_cast<int32>(TypeRef - TypeBias);

		return Table.CanonicalType.Records.IsValidIndex(CanonicalIndex) && Table.CanonicalType.Records[CanonicalIndex].Id == static_cast<uint32>(LLVMTypeRecord::Void);
	}

	return InlineTypes.IsValidIndex(static_cast<int32>(TypeRef)) && InlineTypes[static_cast<int32>(TypeRef)]->id == static_cast<uint32>(LLVMTypeRecord::Void);
}

static bool InlineTypeHasValue(const FShaderRuntimeMaterializerDXIL::FCanonicalTable& Table, const TArray<const LLVMRecord*, TArenaAllocator<>>& InlineTypes, uint32 TypeBias, uint32 InlineId)
{
	if (!InlineTypes.IsValidIndex(static_cast<int32>(InlineId)))
	{
		return false;
	}

	// Non function types carry a value unless void, a function type carries its return type's
	const LLVMRecord& Type = *InlineTypes[static_cast<int32>(InlineId)];
	if (Type.id != static_cast<uint32>(LLVMTypeRecord::Function))
	{
		return Type.id != static_cast<uint32>(LLVMTypeRecord::Void);
	}

	if (Type.opCount < 2)
	{
		return false;
	}

	return !TypeRefIsVoid(Table, InlineTypes, TypeBias, Type.Op32(1));
}

static void ResolveCallValues(LLVMBlock& Function, const FShaderRuntimeMaterializerDXIL::FCanonicalTable& Table, const TArray<const LLVMRecord*, TArenaAllocator<>>& InlineTypes, uint32 TypeBias)
{
	// The scan does not know which calls return a value, answer like the materializer will
	for (LLVMRecord& Record : Function.records)
	{
		if (Record.id != static_cast<uint32>(LLVMFunctionRecord::InstCall) && Record.id != static_cast<uint32>(LLVMFunctionRecord::InstCall2))
		{
			continue;
		}

		if (Record.opCount <= GClusterCallFunctionTypeOperand)
		{
			continue;
		}

		// Canonical function types answer from the table, inline ones from the type block
		const uint32 TypeRef = Record.Op32(GClusterCallFunctionTypeOperand);
		if (TypeRef >= TypeBias && TypeRef < UINT32_MAX / 2)
		{
			const uint32 CanonicalIndex = TypeRef - TypeBias;
			Record.hasValue = Table.Cluster->FunctionTypeHasValue.IsValidIndex(static_cast<int32>(CanonicalIndex)) && Table.Cluster->FunctionTypeHasValue[static_cast<int32>(CanonicalIndex)];
		}
		else
		{
			Record.hasValue = InlineTypeHasValue(Table, InlineTypes, TypeBias, TypeRef);
		}
	}
}

bool FShaderMaterializerBuilderDXIL::Cluster(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* OpaqueTable, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out)
{
	auto* Table = static_cast<FCanonicalTable*>(OpaqueTable);

	// Clustering needs a sealed shape table
	if (!Table->Cluster->bCommitted || !FShaderClusteringBuilderDXIL::IsEnabled())
	{
		return false;
	}

	FBitcodeArena& Arena = FBitcodeArena::Get();
	FBitcodeArenaMark Mark(Arena);

	// Get the standard chunks
	FShaderFormatChunksDXBC Chunks;
	DecomposeShaderChunksDXBC(ShaderCode, Info.Frequency, Chunks);

	// Scan the DXBC container
	DXBCPhysicalBlockScan DXBCScan(Arena);
	if (!DXBCScan.Scan(Chunks.ShaderChunk.GetData(), Chunks.ShaderChunk.Num()))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, malformed DXBC chunks");
		return false;
	}

	// Must have a DXIL block
	DXBCPhysicalBlock* DXILBlock = DXBCScan.GetPhysicalBlock(DXBCPhysicalBlockType::DXIL);
	if (!DXILBlock)
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, no DXIL block");
		return false;
	}

	// Scan the dematerialized module
	DXILPhysicalBlockScan Scan(Arena);
	Scan.SetRecordByteAlignment(Info.bSourceByteAlignedRecords);
	if (!Scan.Scan(DXILBlock->ptr, DXILBlock->length))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, malformed LLVM module");
		return false;
	}

	LLVMBlock& Root = Scan.GetRoot();

	// Numbering the writer and reader share
	uint32 TypeBias = 0;
	if (!FindCanonicalTypeBias(Root, TypeBias))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, no dematerialized type table header");
		return false;
	}

	TArray<const LLVMRecord*, TArenaAllocator<>> InlineTypes;
	CollectInlineTypes(Root, InlineTypes);

	const bool bVerify = CVarDXILMaterializerClusteringVerify.GetValueOnAnyThread();

	// Cluster every function block
	for (LLVMBlock* Block : Root.blocks)
	{
		if (!Block->Is(LLVMReservedBlock::Function) || Block->records.IsEmpty())
		{
			continue;
		}

		ResolveCallValues(*Block, *Table, InlineTypes, TypeBias);

		// The function header is the last record and carries the value bias
		const LLVMRecord& Header = Block->records.Last();
		if (Header.id != CanonicalGenericHeaderRecordId || Header.opCount < 1)
		{
			UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, function block without a dematerialized header");
			return false;
		}

		const FClusterNumbering Numbering{ TypeBias, static_cast<uint32>(Header.ops[0]) };
		if (!bVerify)
		{
			FShaderClusteringBuilderDXIL::ClusterFunctionBlock(*Block, *Table->Cluster, Numbering, Info.bDestByteAlignedRecords);
			continue;
		}

		// Snapshot the plain records, cluster, then expand a copy and compare
		TArray<LLVMRecord, TArenaAllocator<>> OriginalRecords = Block->records;
		TArray<LLVMBlockElement, TArenaAllocator<>> OriginalElements = Block->elements;
		if (FShaderClusteringBuilderDXIL::ClusterFunctionBlock(*Block, *Table->Cluster, Numbering, Info.bDestByteAlignedRecords))
		{
			FShaderClusteringBuilderDXIL::VerifyFunctionBlock(OriginalRecords, OriginalElements, *Block, *Table->Cluster, TypeBias);
		}
	}

	// Container parts the table knows become tokens
	FShaderClusteringBuilderDXIL::DedupeParts(DXBCScan, *Table->Cluster);

	// Stitch back into the DXIL block
	Scan.SetRecordByteAlignment(Info.bDestByteAlignedRecords);
	Scan.Stitch(DXILBlock->stream);

	DXStream Stream;
	Stream.Reserve(ShaderCode.Num());

	// Stitch the clustered module, signing is irrelevant here
	if (!DXBCScan.Stitch(Stream, false))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to cluster, malformed DXBC container");
		return false;
	}

	Out.Empty();

	// Re-compose the shader chunks
	Chunks.ShaderChunk = TConstArrayView<uint8>(Stream.GetData(), Stream.GetByteSize());
	ComposeShaderChunksDXBC(Chunks, Info.Frequency, Out);

	return true;
}

bool FShaderMaterializerBuilderDXIL::DematerializeModule(const TConstArrayView<uint8>& ShaderCode, FCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out, FLLVMClusterCensus* SurveyCensus)
{
	FBitcodeArena& Arena = FBitcodeArena::Get();
	FBitcodeArenaMark Mark(Arena);

	// Get the standard chunks
	FShaderFormatChunksDXBC Chunks;
	DecomposeShaderChunksDXBC(ShaderCode, Info.Frequency, Chunks);

	// Setup shared context
	FModuleDematerializationContext Context;
	Context.Table = Table;

	// Try to scan the DXBC container
	DXBCPhysicalBlockScan DXBCScan(Arena);
	if (!DXBCScan.Scan(Chunks.ShaderChunk.GetData(), Chunks.ShaderChunk.Num()))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to dematerialize, malformed DXBC chunks");
		return false;
	}

	// Must have a DXIL block
	DXBCPhysicalBlock* DXILBlock = DXBCScan.GetPhysicalBlock(DXBCPhysicalBlockType::DXIL);
	if (!DXILBlock)
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to dematerialize, no DXIL block");
		return false;
	}

	// Scan the DXIL-LLVM module in its entirety
	DXILPhysicalBlockScan Scan(Arena);
	Scan.SetRecordByteAlignment(Info.bSourceByteAlignedRecords);
	if (!Scan.Scan(DXILBlock->ptr, DXILBlock->length))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to dematerialize, malformed LLVM module");
		return false;
	}

	LLVMBlock& Root = Scan.GetRoot();
	
	// Dematerialize types and sym-tabs up front for out-of-order resolves
	for (LLVMBlock* Block : Root.blocks)
	{
		switch (static_cast<LLVMReservedBlock>(Block->id))
		{
		default:
			break;
		case LLVMReservedBlock::Type:
			DematerializeTypeTableBlock(Context, Block);
			break;
		case LLVMReservedBlock::ValueSymTab:
			DematerializeSymbolTableBlock(Context, Block);
			break;
		}
	} 
	
	// Dematerialize in declaration order
	// We do this to maintain the LLVM value allocation ordering
	for (const LLVMBlockElement& Element : Root.elements)
	{
		if (Element.Is(LLVMBlockElementType::Block))
		{
			LLVMBlock* Block = Root.blocks[Element.id];
			
			switch (static_cast<LLVMReservedBlock>(Block->id))
			{
				default:
				{
					break;
				}
				case LLVMReservedBlock::Metadata:
				{
					DematerializeMetaTableBlock(Context, Block);
					break;
				}
				case LLVMReservedBlock::Function:
				{
					// Constants of all bodies migrate ahead of the first, in emission order
					if (Context.DematerializedFunctionBodies == 0)
					{
						DematerializeFunctionConstants(Context, Root);
					}

					DematerializeFunctionTableReferences(Context, Block);

#if WITH_EDITORONLY_DATA
					if (SurveyCensus)
					{
						// Surveying sees the dematerialized function in place
						const FClusterNumbering Numbering{ Context.TypeTable.ValueHeads.CanonicalBias, Context.ValueTable.ValueHeads.CanonicalBias };
						FShaderRuntimeShapeCensusDXIL::SurveyFunction(*Block, *Table->Cluster, *SurveyCensus, Numbering, Info.bDestByteAlignedRecords);
					}
#endif
					break;
				}
				case LLVMReservedBlock::Constants:
				{
					DematerializeConstantTableBlock(Context, Block);
					break;
				}
			}
		}
		else
		{
			LLVMRecord& Record = Root.records[Element.id];
			
			switch (static_cast<LLVMModuleRecord>(Record.id))
			{
				default:
				{
					break;
				}
				case LLVMModuleRecord::Function:
				{
					DematerializeModuleFunctionRecord(Context, Record);
					break;
				}
				case LLVMModuleRecord::GlobalVar:
				case LLVMModuleRecord::Alias:
				{
					// TODO: To avoid the log2 fixed encoding, just use the same repair mechanism
					Record.abbreviation.type = LLVMRecordAbbreviationType::None;
				
					// Add allocation
					Context.ValueTable.Values.Add(FMaterializationValue {
						EMaterializationValueType::Runtime,
						Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
					});
					
					uint32 RecordOffset = 0;
					Dematerialize::TypeHandler(Context, Record, RecordOffset);
					break;
				}
				case LLVMModuleRecord::DataLayout:
				{
					// TODO: To avoid the log2 fixed encoding, just use the same repair mechanism
					Record.abbreviation.type = LLVMRecordAbbreviationType::None;

					// Convert to canonical
					if (int32 CanonicalIndex = CanonicalizeSymbol(Context, RecordToAnsi(Record, 0)); CanonicalIndex != INDEX_NONE)
					{
						// No implicit reference, set as explicit
						Record.opCount = 1;
						Record.ops[0] = CanonicalIndex;
					}
					else
					{
						TerminateInlineSymbol(Context, Record);
					}
					break;
				}
			}
		}
	}
	
	// Remove the triple element, it will be re-added during materialization
	{
		int32 TripleIdx = Root.FindRecordElement(LLVMModuleRecord::Triple);
		checkf(TripleIdx != INDEX_NONE, TEXT("Missing target triple record"));

		const LLVMRecord& TripleRecord = Root.records[Root.elements[TripleIdx].id];
		checkf(RecordToAnsi(TripleRecord, 0) == LLVMDXILTargetTriple, TEXT("Unexpected target triple"));

		Root.elements.RemoveAt(TripleIdx);
	}
	
	// Deferred de-materialize globals
	for (LLVMRecord& Record : Root.records)
	{
		// Initializers are optional
		if (Record.Is(LLVMModuleRecord::GlobalVar) && Record.ops[2])
		{
			Record.ops[2] = Indexing::EncodeValue(Context.ValueTable, Record.Op32(2) - 1) + 1;
		}
	}
	
#if WITH_EDITORONLY_DATA
	// Surveying only observes, the part census runs before parts are selected
	if (SurveyCensus)
	{
		SurveyCensus->ModuleCount++;
		if (!Table->Cluster->bSelected)
		{
			FShaderRuntimeShapeCensusDXIL::SurveyParts(DXBCScan, *SurveyCensus);
		}

		return true;
	}
#endif

	// Stitch back into the DXIL block
	Scan.SetRecordByteAlignment(Info.bDestByteAlignedRecords);
	Scan.Stitch(DXILBlock->stream);

	DXStream Stream;
	Stream.Reserve(ShaderCode.Num());

	// Stitch the de-materialized module
	// Signing is irrelevant here
	if (!DXBCScan.Stitch(Stream, false))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to dematerialize, malformed DXBC container");
		return false;
	}

	Out.Empty();
	
	// Re-compose the shader chunks
	// TODO: I wonder if we can somehow stitch in place?
	Chunks.ShaderChunk = TConstArrayView<uint8>(Stream.GetData(), Stream.GetByteSize());
	ComposeShaderChunksDXBC(Chunks, Info.Frequency, Out);

	return true;
}

bool FShaderMaterializerBuilderDXIL::PrecomputeContainerHash(TArrayView<uint8> ShaderCode, FShaderRuntimeCanonicalTable* OpaqueTable, const FShaderRuntimeMaterializationInfo& Info)
{
	// Enable signing
	FShaderRuntimeMaterializationInfo SignedInfo = Info;
	SignedInfo.bSign = true;

	// Materialize with MD5 signing
	TArray<uint8> Reference;
	if (!static_cast<IShaderRuntimeMaterializer&>(Runtime).Materialize(ShaderCode, OpaqueTable, SignedInfo, Reference))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to precompute the container hash, materialization failed");
		return false;
	}

	// Get the destination chunks
	FShaderFormatChunksDXBC DestChunks;
	DecomposeShaderChunksDXBC(ShaderCode, Info.Frequency, DestChunks);

	// Get the signed chunks
	FShaderFormatChunksDXBC SignedChunks;
	DecomposeShaderChunksDXBC(Reference, Info.Frequency, SignedChunks);

	// Health check
	if (DestChunks.ShaderChunk.Num() < sizeof(DXBCHeader) || SignedChunks.ShaderChunk.Num() < sizeof(DXBCHeader))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to precompute the container hash, malformed DXBC container");
		return false;
	}

	const DXBCHeader* SignedHeader = reinterpret_cast<const DXBCHeader*>(SignedChunks.ShaderChunk.GetData());
	
	DXBCHeader* DestHeader = reinterpret_cast<DXBCHeader*>(ShaderCode.GetData() + (DestChunks.ShaderChunk.GetData() - ShaderCode.GetData()));
	if (DestHeader->identifier != SignedHeader->identifier)
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to precompute the container hash, malformed DXBC container headers");
		return false;
	}

	// Just copy over the final checksum
	FMemory::Memcpy(DestHeader->privateChecksum, SignedHeader->privateChecksum, sizeof(DestHeader->privateChecksum));

	// Arena bytes the materialization just peaked at and the bytes it produced, for the runtime to preallocate
	DestHeader->reserved = PackMaterializationHint(FBitcodeArena::Get().GetLastScopePeakBytes(), static_cast<SIZE_T>(Reference.Num()));
	return true;
}

struct FMaterializationPruneEntry
{
	/** Owning block */
	LLVMReservedBlock Block{};
	
	/** Record being considered */
	const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedHitRecord& Record;
	
	/** Originating canonical index */
	uint32 CanonicalIndex = UINT32_MAX;
	
	/** The cost to *host* this record in the table */
	int32 ResidentCost = 0;
	
	/** The benefit to having this record in the table */
	int64 Score = 0;
};

void FShaderMaterializerBuilderDXIL::Prune(FShaderRuntimeCanonicalTable* DestOpaque, FShaderRuntimeCanonicalTable* SourceOpaque)
{
	FBitcodeArenaMark Mark(FBitcodeArena::Get());
	
	// TODO: We forgot to account for the dependent byte size, original impl. had it, but got lazy
	
	auto* Dest   = static_cast<FCanonicalTable*>(DestOpaque);
	auto* Source = static_cast<FCanonicalTable*>(SourceOpaque);
	
	// The requested budget
	const float BudgetMB = CVarDXILMaterializerBudgetMB.GetValueOnAnyThread();
	const int64 BudgetBytes = static_cast<int64>(BudgetMB * 1024.0f * 1024.0f);
	
	// Bytes we're requested
	int64 UsedBytes = 0;
	
	struct
	{
		int64 InlinedBytes  = 0;
		int32 AcceptedCount = 0;
		int32 EvictedCount  = 0;
		int64 SavedBytes    = 0;
	} LocalStats;
	
	// Gather helper
	auto Gather = [](LLVMReservedBlock Block, auto& Bucket, TArray<FMaterializationPruneEntry>& OutEntries)
	{
		for (int32 CanonicalIndex = 0; CanonicalIndex < Bucket.Records.Num(); CanonicalIndex++)
		{
			const auto& Record = Bucket.Records[CanonicalIndex];
			
			// Determine the cost
			int32 Cost;
			if constexpr (std::is_same_v<std::remove_cv_t<std::remove_reference_t<decltype(Record)>>, LLVMCanonicalSymbol>)
			{
				Cost = Record.Name.Len();
			}
			else
			{
				Cost = Record.BitRange.Num();
			}
	
			// Determine the benefits and costs
			const int64 Score = static_cast<int64>(FMath::Max(0, static_cast<int32>(Record.HitCount) - 1)) * Cost;

			OutEntries.Add(FMaterializationPruneEntry{
				.Block = Block,
				.Record = Record,
				.CanonicalIndex = static_cast<uint32>(CanonicalIndex),
				.ResidentCost = Cost,
				.Score = Score
			});
		}
	};

	// Gather all canonicals
	TArray<FMaterializationPruneEntry> Entries;
	Gather(LLVMReservedBlock::Type, Source->CanonicalType, Entries);
	Gather(LLVMReservedBlock::Constants, Source->CanonicalConstant, Entries);
	Gather(LLVMReservedBlock::Metadata, Source->CanonicalMetadata, Entries);
	Gather(LLVMReservedBlock::ValueSymTab, Source->CanonicalSymbols, Entries);
	Gather(LLVMReservedBlock::Function, Source->CanonicalModuleFunctions, Entries);

	// Sort by score, we want to keep accommodating for the most impactful canonicals
	Entries.Sort([](const FMaterializationPruneEntry& A, const FMaterializationPruneEntry& B)
	{
		return A.Score > B.Score;
	});
	
	// Pruning loop, pulls in all entries deemed useful
	for (const FMaterializationPruneEntry& Entry : Entries)
	{
		bool bRequiresResidency = false;
		
		// If not, check if a good candidate to prune
		if (!bRequiresResidency)
		{
			// Single-user canonicals are useless, in fact, we typically require more canonical data for it, so it's a net negative
			if (Entry.Score <= 0)
			{
				LocalStats.EvictedCount++;
				LocalStats.InlinedBytes += static_cast<int64>(Entry.ResidentCost) * Entry.Record.HitCount;
				continue;
			}

			// May be useful, but do we have space?
			if (UsedBytes + Entry.ResidentCost > BudgetBytes)
			{
				LocalStats.EvictedCount++;
				LocalStats.InlinedBytes += static_cast<int64>(Entry.ResidentCost) * Entry.Record.HitCount;
				continue;
			}
		}
		
		// TODO: We need to accumulate dependent stats!
		switch (Entry.Block)
		{
			default:
			{
				checkNoEntry();
				break;
			}
			case LLVMReservedBlock::Type:
			{
				MergeTypeIdentity(Dest, Source, static_cast<const LLVMCanonicalizedTypeRecord&>(Entry.Record), Entry.CanonicalIndex, true);
				break;
			}
			case LLVMReservedBlock::Constants:
			{
				MergeConstantIdentity(Dest, Source, static_cast<const LLVMCanonicalizedConstantRecord&>(Entry.Record), Entry.CanonicalIndex, true);
				break;
			}
			case LLVMReservedBlock::Metadata:
			{
				MergeMetadataIdentity(Dest, Source, static_cast<const LLVMCanonicalizedMetadataRecord&>(Entry.Record), Entry.CanonicalIndex, true);
				break;
			}
			case LLVMReservedBlock::ValueSymTab:
			{
				MergeSymbolIdentity(Dest, Source, static_cast<const LLVMCanonicalSymbol&>(Entry.Record), true);
				break;
			}
			case LLVMReservedBlock::Function:
			{
				MergeModuleFunctionIdentity(Dest, Source, static_cast<const LLVMCanonicalizedRecord&>(Entry.Record), true);
				break;
			}
		}

		// Book-keeping
		UsedBytes += Entry.ResidentCost;
		LocalStats.SavedBytes += Entry.Score;
		LocalStats.AcceptedCount++;
	}

	UE_LOGF(
		LogShaderRuntime, Display,
		"Prune: budget %.1fMB, accepted %d entries (%.1fKB), evicted %d entries, %.2fMB inlined back, %.2fMB saved",
		BudgetMB, LocalStats.AcceptedCount, UsedBytes / 1024.0f, LocalStats.EvictedCount, LocalStats.InlinedBytes / (1024.0f * 1024.0f), LocalStats.SavedBytes / (1024.0f * 1024.0f)
	);

#if WITH_EDITORONLY_DATA
	// Shape and part selection under their own budgets, selection starts the destination over
	if (const FLLVMClusterCensus* SourceCensus = FindCensus(Source))
	{
		const int64 ShapeBudgetBytes = static_cast<int64>(CVarDXILMaterializerShapeBudgetMB.GetValueOnAnyThread() * 1024.0f * 1024.0f);
		const int64 PartsBudgetBytes = static_cast<int64>(CVarDXILMaterializerPartsBudgetMB.GetValueOnAnyThread() * 1024.0f * 1024.0f);
		FShaderRuntimeShapeCensusDXIL::Select(*Dest->Cluster, FindOrAddCensus(Dest), *SourceCensus, ShapeBudgetBytes, PartsBudgetBytes, CVarDXILMaterializerShapeMinGain.GetValueOnAnyThread());
	}
#endif
}

void FShaderMaterializerBuilderDXIL::Commit(FShaderRuntimeCanonicalTable* OpaqueTable)
{
	UE_LOGF(LogShaderRuntime, Display, "Committing canonical table");
	
	// Mark as committed
	auto* Table = static_cast<FCanonicalTable*>(OpaqueTable);
	Table->bCommitted = true;

	// Decode for materialization
	FShaderRuntimeMaterializerDXIL::BuildDecodedCanonicalView(Table);

#if WITH_EDITORONLY_DATA
	// Seal the shape section too
	FShaderRuntimeShapeCensusDXIL::Commit(*Table->Cluster, FindCensus(Table), static_cast<int64>(CVarDXILMaterializerShapeBudgetMB.GetValueOnAnyThread() * 1024.0f * 1024.0f));

	// A sealed shape section has no further use for its census
	if (Table->Cluster->bCommitted)
	{
		FScopeLock Lock(&CensusLock);
		Censuses.Remove(Table);
	}
#endif

	Table->BuildClusterLookups();
}

void FShaderMaterializerBuilderDXIL::BuildDematerializationTree(FShaderRuntimeCanonicalTable* OpaqueTable)
{
	UE_LOGF(LogShaderRuntime, Display, "Building canonical dematerialization tree");
	auto* Table = static_cast<FCanonicalTable*>(OpaqueTable);

	// Build helper
	auto Build = [this, Table](LLVMReservedBlock Block, auto& Bucket)
	{
		Bucket.Ids.Empty(Bucket.Records.Num());
		Bucket.MemoizedHashes.Empty(Bucket.Records.Num());

		for (int32 CanonicalIndex = 0; CanonicalIndex < Bucket.Records.Num(); CanonicalIndex++)
		{
			FStructuralIdentityHash Hash = GetIdentityHash(Table, Block, Bucket.Records[CanonicalIndex], CanonicalIndex);
			Bucket.Ids.Add(Hash, static_cast<uint32>(CanonicalIndex));
		}
	};

	// Build standard buckets
	Build(LLVMReservedBlock::Type,      Table->CanonicalType);
	Build(LLVMReservedBlock::Constants, Table->CanonicalConstant);
	Build(LLVMReservedBlock::Metadata,  Table->CanonicalMetadata);

	FShaderRuntimeMaterializerDXIL::BuildSymbolIdentities(Table);

	// Build mod-functions
	{
		Table->CanonicalModuleFunctions.Ids.Empty(Table->CanonicalModuleFunctions.Records.Num());

		for (int32 CanonicalIndex = 0; CanonicalIndex < Table->CanonicalModuleFunctions.Records.Num(); CanonicalIndex++)
		{
			FStructuralIdentityHash Hash = GetFunctionIdentityHash(Table, Table->CanonicalModuleFunctions.Records[CanonicalIndex]);
			Table->CanonicalModuleFunctions.Ids.Add(Hash, static_cast<uint32>(CanonicalIndex));
		}
	}

	Table->BuildClusterLookups();
}

template<typename T>
void FShaderMaterializerBuilderDXIL::DematerializeCanonicalTableBlock(
	FModuleDematerializationContext& Context, FDematerializationTableContext& TableContext, LLVMCanonicalizedBucket<T>& Bucket, LLVMBlock* Block,
	auto&& CanonicalizeFunctor,
	auto&& InlineStitchFunctor,
	auto&& Allocate)
{
	/**
	 * This is the meat of the canonicalization process.
	 * Iterative all the records and then have the caller decide if this particular record is deemed worthy of canonicalizing.
	 *   - If so, stitch it and create the allocation.
	 *   - Otherwise, treat it as an inline record.
	 */
	
	// Record indices we decided to keep
	TArray<TTuple<LLVMIntermediateRecord, uint32>, TArenaAllocator<>> InlineIndices;
	
	// Early out
	if (Block->records.IsEmpty())
	{
		return;
	}
	
	// Inlined records always go to a global block
	if (!TableContext.Block)
	{
		TableContext.Block = Block;
	}
	
	// Canonical biases are scoped, conservative estimation of its value range
	TableContext.ValueHeads.CanonicalBias = TableContext.ValueHeads.LinearDematerializedValueAllocator + Block->records.Num();
	
	// Create the header record that represent the biases from the point of de-materialization
	LLVMRecord HeaderRecord = Indexing::CreateRecord(Context);
	
	// Actual canonicalization loop
	for (int32 i = 0; i < Block->records.Num(); i++)
	{
		const LLVMRecord& Record = Block->records[i];
		
		// Intermediate state
		LLVMIntermediateRecord Intermediate{};
		Intermediate.Id = Record.id;
		Intermediate.Operands.Append(Record.ops, Record.opCount);

		// Canonicalize the intermediate record
		EMaterializationResult Result = CanonicalizeFunctor(
			Intermediate,
			Record
		);
		
		// For whatever reason, the entire record was skipped
		if (EnumHasAnyFlags(Result, EMaterializationResult::Skip))
		{
			continue;
		}
		
		// Valid record, move over to canonical container
		T Canonical(Intermediate);
		PackOperandRange(Intermediate.Operands, Canonical.BitRange);
		
		// Hash
		FStructuralIdentityHash Hash;
		
		// If the record isn't inlined, we need to get the identity hash
		if (!EnumHasAnyFlags(Result, EMaterializationResult::Inline))
		{
			// Bring it to identity form before hashing anything
			T IdentityCanonical = Canonical;
			ToIdentity(Context, IdentityCanonical);
			
			Hash = GetIdentityHash(Context.Table, static_cast<LLVMReservedBlock>(Block->id), IdentityCanonical, UINT32_MAX);
		}
		
		// If inlined or rejected as a not-useful canonical form, reject it
		if (EnumHasAnyFlags(Result, EMaterializationResult::Inline) || !ShouldCanonicalize(Context, Bucket, Hash))
		{
			// First, allocate the value
			Allocate(Canonical, UINT32_MAX, EnumHasAnyFlags(Result, EMaterializationResult::Value), true);
			
			// Add to inlined indices, handle later
			InlineIndices.Emplace(Intermediate, i);
			continue;
		}
		
		// Canonical was accepted, make sure it's in identity form
		ToIdentity(Context, Canonical);
		
		// New canonical?
		if (!Bucket.Ids.Contains(Hash))
		{
			checkf(!Context.Table->bCommitted, TEXT("Missing canonical record"));

			// Add it and its lookup
			uint32 CanonicalIndex = Bucket.Records.Num();
			Bucket.Records.Add(Canonical);
			Bucket.Ids.Add(Hash, CanonicalIndex);
		}
		
		// Get the index
		int32 CanonicalIndex = Bucket.Ids.FindChecked(Hash);
		if (!Context.Table->bCommitted)
		{
			Bucket.Records[CanonicalIndex].HitCount++;
		}
		
		// Identity validation
		checkf(
			Hash == GetIdentityHash(Context.Table, static_cast<LLVMReservedBlock>(Block->id), Bucket.Records[CanonicalIndex], CanonicalIndex),
			TEXT("Canonical hash collision")
		);
		
		// Allocate the value
		Allocate(Canonical, CanonicalIndex, EnumHasAnyFlags(Result, EMaterializationResult::Value), false);
	}
	
	// Remove all element addressing, but keep the records
	Block->elements.Empty();

	// Inlining
	{
		// Append bias header
		TableContext.Block->AddRecord(HeaderRecord);

		// Keep relevant indices around
		for (auto&& [Intermediate, InlineIndex] : InlineIndices)
		{
			// Copy due to TArray address check
			LLVMRecord Record = Block->records[InlineIndex];
			Record.abbreviation.type = LLVMRecordAbbreviationType::None;
	
			// As we're keeping a sub-set, we need to update the value indexing
			InlineStitchFunctor(Intermediate, Record);
	
			// Add to remote block
			TableContext.Block->AddRecord(Record);
		}
	}
}

void FShaderMaterializerBuilderDXIL::DematerializeModuleFunctionRecord(FModuleDematerializationContext& Context, LLVMRecord& Record)
{
	uint32 TypeOperand = Record.Op32(0);

	// Bodies follow the defined functions in order
	if (!Record.Op32(2))
	{
		Context.FunctionBodyParameterCounts.Add(Context.TypeTable.TypeParameterCounts[TypeOperand]);
	}

	// If the referenced type is inline, so is this
	FMaterializationValue& Value = Context.TypeTable.Values[TypeOperand];
	if (Value.Type == EMaterializationValueType::Runtime)
	{
		uint32 RecordOffset = 0;
		Dematerialize::TypeHandler(Context, Record, RecordOffset);
		
		// Allocate value
		Context.ValueTable.Values.Add(FMaterializationValue {
			EMaterializationValueType::Runtime,
			Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
		});
		
		return;
	}
	
	// Dematerialize the type
	const FMaterializationValue& TypeValue = Context.TypeTable.Values[TypeOperand];
	Record.ops[0] = TypeValue.ValueIndex;
	
	// At this point the function is pure literals or canonical indices, so just pack it down
	LLVMCanonicalizedRecord Canonical{};
	PackOperandRange(TConstArrayView<uint64_t>(Record.ops, Record.opCount), Canonical.BitRange);
	
	// Get identity hash
	FStructuralIdentityHash Hash = GetFunctionIdentityHash(Context.Table, Canonical);
	
	// New identity?
	if (!Context.Table->CanonicalModuleFunctions.Ids.Contains(Hash))
	{
		// If committed, this entry was not accepted
		// The record stays, with its potentially patched type
		if (Context.Table->bCommitted)
		{
			Record.ops[0] = TypeOperand;
			
			// Dematerialize the type
			uint32 RecordOffset = 0;
			Dematerialize::TypeHandler(Context, Record, RecordOffset);
			
			// Allocate value
			Context.ValueTable.Values.Add(FMaterializationValue {
				EMaterializationValueType::Runtime,
				Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
			});
			
			return;
		}

		// Add it
		uint32 CanonicalIndex = Context.Table->CanonicalModuleFunctions.Records.Num();
		Context.Table->CanonicalModuleFunctions.Records.Add(Canonical);
		Context.Table->CanonicalModuleFunctions.Ids.Add(Hash, CanonicalIndex);
	}
	
	// Get canonical index
	int32 CanonicalIndex = Context.Table->CanonicalModuleFunctions.Ids.FindChecked(Hash);
	if (!Context.Table->bCommitted)
	{
		Context.Table->CanonicalModuleFunctions.Records[CanonicalIndex].HitCount++;
	}
	
	// Identity check
	checkf(
		Hash == GetFunctionIdentityHash(Context.Table, Context.Table->CanonicalModuleFunctions.Records[CanonicalIndex]),
		TEXT("Canonical hash collision")
	);
	
	// Nothing technically implicitly references function records, so keep the reference inline in the record
	Record.opCount = 1;
	Record.ops[0] = CanonicalIndex;
						
	// Allocate value
	Context.ValueTable.Values.Add(FMaterializationValue {
		EMaterializationValueType::Runtime,
		Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
	});
}

void FShaderMaterializerBuilderDXIL::DematerializeFunctionConstants(FModuleDematerializationContext& Context, LLVMBlock& Root)
{
	int32 BodyIndex = 0;
	for (const LLVMBlockElement& Element : Root.elements)
	{
		if (!Element.Is(LLVMBlockElementType::Block) || Root.blocks[Element.id]->id != static_cast<uint32>(LLVMReservedBlock::Function))
		{
			continue;
		}

		LLVMBlock* Block = Root.blocks[Element.id];

		// Parameters precede the constants, constants never reference them
		const int32 ModuleBase = Context.ValueTable.Values.Num();
		const int32 ConstantBase = ModuleBase + static_cast<int32>(Context.FunctionBodyParameterCounts[BodyIndex++]);
		Context.ValueTable.Values.SetNum(ConstantBase);

		for (LLVMBlock* ChildBlock : Block->blocks)
		{
			if (ChildBlock->id == static_cast<uint32>(LLVMReservedBlock::Constants))
			{
				DematerializeConstantTableBlock(Context, ChildBlock);
			}
		}

		Context.FunctionConstantValues.Add(Block, TArray<FMaterializationValue>(Context.ValueTable.Values.GetData() + ConstantBase, Context.ValueTable.Values.Num() - ConstantBase));
		Context.ValueTable.Values.SetNum(ModuleBase);
	}
}

void FShaderMaterializerBuilderDXIL::DematerializeFunctionTableReferences(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	// Dematerialize nested blocks
	for (LLVMBlock* ChildBlock : Block->blocks)
	{
		switch (static_cast<LLVMReservedBlock>(ChildBlock->id))
		{
			default:
			{
				break;
			}
			case LLVMReservedBlock::MetadataAttachment:
			{
				DematerializeAttachmentTableReferences(Context, ChildBlock);
				break;
			}
		}
	}

	// Function locals restart at the module value count
	const int32 ModuleBase = Context.ValueTable.Values.Num();
	const uint32 ModuleDematBase = Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator;

	// Parameters, then the constants migrated up front
	const uint32 NumParameters = Context.FunctionBodyParameterCounts[Context.DematerializedFunctionBodies++];
	for (uint32 i = 0; i < NumParameters; i++)
	{
		Context.ValueTable.Values.Add(FMaterializationValue {
			EMaterializationValueType::Runtime,
			Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
		});
	}

	Context.ValueTable.Values.Append(Context.FunctionConstantValues.FindChecked(Block));

	// Set the current canonical bias base
	uint32_t AnchorBase = Context.ValueTable.Values.Num();
	Context.ValueTable.ValueHeads.CanonicalBias = AnchorBase;
	
	// Do a pre-pass that determines the actual biase
	// This is better than just assumes all records have values, to not inflate the VBRs too much
	for (LLVMRecord& Record : Block->records)
	{
		// Dummy visitor
		EMaterializationResult Result = Table::FunctionRecord(
			static_cast<LLVMFunctionRecord>(Record.id),
			Record,
			[&](uint32_t& RecordOffset) { RecordOffset++; },
			[&](uint32_t& RecordOffset, bool bWithValueSemantics) { RecordOffset++; },
			[&](uint32_t& RecordOffset) { RecordOffset++; }
		);
		
		// Assumed value?
		bool bHasValue = EnumHasAnyFlags(Result, EMaterializationResult::Value);
		
		// If function, check the carry mask
		if (static_cast<LLVMFunctionRecord>(Record.id) == LLVMFunctionRecord::InstCall ||
			static_cast<LLVMFunctionRecord>(Record.id) == LLVMFunctionRecord::InstCall2)
		{
			bHasValue = Context.TypeTable.TypeValueCarryMask[Record.Op32(2)];
			Record.hasValue = bHasValue;
		}
		
		Context.ValueTable.ValueHeads.CanonicalBias += bHasValue;
	}
	
	// Actual dematerialization pass
	for (LLVMRecord& Record : Block->records)
	{
		// We maintain two value heads, the forward scan anchor, and the dematerialization anchor
		uint32_t Anchor      = Context.ValueTable.Values.Num();
		uint32_t AnchorDemat = Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator;
		
		EMaterializationResult Result = Table::FunctionRecord(
			static_cast<LLVMFunctionRecord>(Record.id),
			Record,
			[&](uint32_t& RecordOffset)
			{
				Dematerialize::TypeHandler(Context, Record, RecordOffset);
			},
			[&](uint32_t& RecordOffset, bool bWithValueSemantics)
			{
				// Different records have slightly different sign handling
				switch (static_cast<LLVMFunctionRecord>(Record.id))
				{
					case LLVMFunctionRecord::InstPhi:
					{
						Context.ValueTable.UnresolvedOperands.Add(FMaterializationUnresolvedOperand {
							.Record = &Record,
							.RecordOffset = RecordOffset,
							.Anchor = Anchor,
							.AnchorDemat = AnchorDemat,
							.bIsSigned = true
						});
					
						RecordOffset++;
						break;
					}
					default:
					{
						Dematerialize::RelativeValueHandler(Context, Record, RecordOffset, Anchor, AnchorDemat, bWithValueSemantics);
						break;
					}
				}
			},
			[&](uint32_t& RecordOffset)
			{
				Dematerialize::AbsoluteValueHandler(Context, Record, RecordOffset, Anchor, AnchorDemat);
			}
		);
		
		// Allocate if need be
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value) || Record.hasValue)
		{
			Context.ValueTable.Values.Add({
				EMaterializationValueType::Runtime,
				Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
			});
		}
	}
	
	// Resolve pending operands
	for (FMaterializationUnresolvedOperand& UnresolvedOperand : Context.ValueTable.UnresolvedOperands)
	{
		Dematerialize::SignedValueHandler(
			Context, 
			*UnresolvedOperand.Record, UnresolvedOperand.RecordOffset,
			UnresolvedOperand.Anchor, UnresolvedOperand.AnchorDemat
		);
	}
	
	// Cleanup
	Context.ValueTable.UnresolvedOperands.Empty();
	
	// Post-fix header record, the trailing flags are set by clustering
	LLVMRecord HeaderRecord;
	HeaderRecord.id = CanonicalGenericHeaderRecordId;
	HeaderRecord.opCount = 2;
	HeaderRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(HeaderRecord.opCount);
	HeaderRecord.ops[0] = Context.ValueTable.ValueHeads.CanonicalBias;
	HeaderRecord.ops[1] = 0;
	Block->AddRecord(HeaderRecord);

	// Local symbols name values of this body, keep them in dematerialized space
	for (LLVMBlock* ChildBlock : Block->blocks)
	{
		if (ChildBlock->id != static_cast<uint32>(LLVMReservedBlock::ValueSymTab))
		{
			continue;
		}

		for (LLVMRecord& Record : ChildBlock->records)
		{
			if (Record.Is(LLVMSymTabRecord::Entry))
			{
				const FMaterializationValue& Value = Context.ValueTable.Values[Record.Op32(0)];
				checkSlow(Value.Type == EMaterializationValueType::Runtime);
				Record.ops[0] = Value.ValueIndex;
			}
		}
	}

	// Reset the value indexing for modules with multiple functions
	Context.ValueTable.Values.SetNum(ModuleBase);
	Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator = ModuleDematBase;
	
	// Make sure that existing literal and fixed abbreviation operands can accomodate
	InflateAbbreviations(Block);
}

void FShaderMaterializerBuilderDXIL::DematerializeAttachmentTableReferences(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	// Nothing implicitly references these attachment references, so we have to keep them in
	for (LLVMRecord& Record : Block->records)
	{
		uint32_t Offset = 0;
		
		// Function differentiator
		if (Record.opCount % 2 != 0)
		{
			Offset = 1;
		} 
		
		for (uint32_t i = Offset; i < Record.opCount; i += 2)
		{
			// Canonical kind
			Record.ops[i + 0] = Indexing::EncodeValue(Context.KindTable, Record.ops[i + 0]);
	
			// Canonical node
			Record.ops[i + 1] = Indexing::EncodeValue(Context.MetaTable, Record.ops[i + 1]);
		}
	}
}

void FShaderMaterializerBuilderDXIL::DematerializeMetaKindTypeTable(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	const bool bKindList = IsShaderRuntimeBitExactEnabled();
	
	TArray<uint32, TArenaAllocator<>> InlineIndices;
	TArray<FAnsiString, TInlineAllocator<32>> KindNames;
	
	for (int32 i = 0; i < Block->records.Num(); i++)
	{
		const LLVMRecord& Record = Block->records[i];
		if (bKindList)
		{
			if (static_cast<int32>(Record.Op32(0)) >= KindNames.Num())
			{
				KindNames.SetNum(Record.Op32(0) + 1);
			}

			KindNames[Record.Op32(0)] = RecordToAnsi(Record, 1);
		}
		
		// Grow on demand
		if (static_cast<int32>(Record.Op32(0)) >= Context.KindTable.Values.Num())
		{
			Context.KindTable.Values.SetNum(Record.Op32(0) + 1);
		}
		
		// Try to canonicalize
		if (uint32 CanonicalIndex = CanonicalizeSymbol(Context, RecordToAnsi(Record, 1)); CanonicalIndex != UINT32_MAX)
		{
			Context.KindTable.Values[Record.Op32(0)] = FMaterializationValue {
				EMaterializationValueType::Canonical,
				CanonicalIndex
			};
		}
		else
		{			
			InlineIndices.Add(i);
		}
	}
	
	// We encode canonical indices after inline records
	Context.KindTable.ValueHeads.CanonicalBias = InlineIndices.Num();
	
	// All implicitly referenced
	Block->elements.Empty();
	
	if (InlineIndices.IsEmpty() && !bKindList)
	{
		return;
	}
	
	// Add header record
	LLVMRecord HeaderRecord;
	HeaderRecord.id = CanonicalKindHeaderRecordId;
	HeaderRecord.opCount = 1;
	HeaderRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(HeaderRecord.opCount);
	HeaderRecord.ops[0] = Context.KindTable.ValueHeads.CanonicalBias;
	Block->AddRecord(HeaderRecord);
	
	// Add back inline records
	for (uint32 InlineIndex : InlineIndices)
	{
		// Copy due to TArray address check
		LLVMRecord Record = Block->records[InlineIndex];
		Record.abbreviation.type = LLVMRecordAbbreviationType::None;
		
		// Linearize runtime index
		uint32 Id = Context.KindTable.ValueHeads.LinearDematerializedValueAllocator++;
		
		Context.KindTable.Values[Record.Op32(0)] = FMaterializationValue {
			EMaterializationValueType::Runtime,
			Id
		};
	
		// Linearize runtime index
		Record.ops[0] = Id;
		
		// Add to remote block
		Block->AddRecord(Record);
	}

	// Combine as one symbol
	if (bKindList)
	{
		FAnsiString KindList;
		for (int32 i = 0; i < KindNames.Num(); i++)
		{
			if (i > 0)
			{
				KindList.AppendChar(KindListSeparator);
			}

			KindList += KindNames[i];
		}

		// One canonical index when the table has the list, the characters inline when pruning dropped it
		LLVMRecord ListRecord;
		ListRecord.id = CanonicalKindListRecordId;
		const int32 ListIndex = CanonicalizeSymbol(Context, KindList);
		if (ListIndex != INDEX_NONE)
		{
			ListRecord.opCount = 1;
			ListRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(1);
			ListRecord.ops[0] = ListIndex;
		}
		else
		{
			ListRecord.opCount = KindList.Len();
			ListRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(FMath::Max(1, KindList.Len()));
			AnsiToRecord(ListRecord, 0, KindList);
		}

		Block->AddRecord(ListRecord);
	}
}

int32 FShaderMaterializerBuilderDXIL::CanonicalizeSymbol(FModuleDematerializationContext& Context, const FAnsiString& Symbol)
{
	LLVMCanonicalSymbol Canonical{};
	Canonical.Name = Symbol;
		
	// Get identity hash
	FStructuralIdentityHash Hash = GetSymbolIdentityHash(Context.Table, Canonical);
		
	// New canonical?
	if (!Context.Table->CanonicalSymbols.Ids.Contains(Hash))
	{
		// If already committed, symbol isn't part of the table
		if (Context.Table->bCommitted)
		{
			return INDEX_NONE;
		}
		
		// Add it
		uint32 CanonicalIndex = Context.Table->CanonicalSymbols.Records.Num();
		Context.Table->CanonicalSymbols.Records.Add(Canonical);
		Context.Table->CanonicalSymbols.Ids.Add(Hash, CanonicalIndex);
	}
	
	int32 CanonicalIndex = Context.Table->CanonicalSymbols.Ids.FindChecked(Hash);
	if (!Context.Table->bCommitted)
	{
		Context.Table->CanonicalSymbols.Records[CanonicalIndex].HitCount++;
	}
	
	return CanonicalIndex;
}

void FShaderMaterializerBuilderDXIL::DematerializeSymbolTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	for (LLVMRecord& Record : Block->records)
	{
		switch (static_cast<LLVMSymTabRecord>(Record.id))
		{
			default:
			{
				break;
			}
			case LLVMSymTabRecord::Entry:
			{
				// TODO: Patch value indices (0)!
					
				// Try to canonicalize
				if (int32 CanonicalIndex = CanonicalizeSymbol(Context, RecordToAnsi(Record, 1)); CanonicalIndex != INDEX_NONE)
				{
					// Nothing implicitly references symbols, so we instead just keep the index around
					Record.abbreviation.type = LLVMRecordAbbreviationType::None;
					Record.opCount = 2;
					Record.ops[1] = CanonicalIndex;
				}
				else
				{
					// Write terminator to differentiate
					TerminateInlineSymbol(Context, Record);
				}
			}
		}
	}
}

template<typename T>
void FShaderMaterializerBuilderDXIL::CreateCanonicalizedNameRecord(FModuleDematerializationContext& Context, LLVMBlock* Block, T id, const FAnsiString& Name)
{
	if (int32 CanonicalNameIndex = CanonicalizeSymbol(Context, Name); CanonicalNameIndex != INDEX_NONE)
	{
		LLVMRecord NameRecord{};
		NameRecord.id = static_cast<uint32>(id);
		NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(1);
		NameRecord.opCount = 1;
		NameRecord.ops[0] = CanonicalNameIndex;
		Block->AddRecord(NameRecord);
	}
	else
	{
		LLVMRecord NameRecord{};
		NameRecord.id = static_cast<uint32>(id);
		NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(Name.Len() + 1);
		NameRecord.opCount = Name.Len() + 1;
		NameRecord.ops[0] = CanonicalNameIndex;
		
		// Copy over inline
		for (int32 i = 0; i < Name.Len(); i++)
		{
			NameRecord.ops[i] = Name[i];
		}
		
		// Write terminator to differentiate
		NameRecord.ops[Name.Len()] = SymbolInlineTerminator;
		
		Block->AddRecord(NameRecord);
	}
}

void FShaderMaterializerBuilderDXIL::TerminateInlineSymbol(FModuleDematerializationContext& Context, LLVMRecord& Record)
{
	// Copy over old operands
	uint64_t* ops = Context.RecordAllocator.AllocateArray<uint64_t>(Record.opCount + 1 );
	FMemory::Memcpy(ops, Record.ops, sizeof(uint64_t) * Record.opCount);
	
	// Write terminator
	ops[Record.opCount++] = SymbolInlineTerminator;
	Record.ops = ops;
}

void FShaderMaterializerBuilderDXIL::DematerializeTypeTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	DematerializeCanonicalTableBlock(
		Context,
		Context.TypeTable,
		Context.Table->CanonicalType,
		Block, 
		[&](
			LLVMIntermediateRecord& Canonical, 
			const LLVMRecord& Record)
		{
			// Handle naming and special records
			switch (static_cast<LLVMTypeRecord>(Canonical.Id))
			{
				default:
				{
					break;
				}
				case LLVMTypeRecord::StructNamed:
				{
					Canonical.Name = Context.TypeTable.PendingName;
					Context.TypeTable.PendingName.Empty();
					break;
				}
				case LLVMTypeRecord::StructName:
				{
					Context.TypeTable.PendingName.Empty();
			
					for (uint32 opIndex = 0; opIndex < Record.opCount; opIndex++)
					{
						Context.TypeTable.PendingName.AppendChar(static_cast<ANSICHAR>(Record.Op32(opIndex)));
					}
					break;
				}
				case LLVMTypeRecord::NumEntry:
				{
					return EMaterializationResult::Skip;
				}
			}
					
			// Is this type inlined?
			bool bAnyOperandInline = false;
					
			// Handle value carry
			switch (static_cast<LLVMTypeRecord>(Record.id))
			{
				default:
					Context.TypeTable.TypeValueCarryMask.Add(true);
					break;
				case LLVMTypeRecord::NumEntry:
				case LLVMTypeRecord::StructName:
					break;
				case LLVMTypeRecord::Void:
					Context.TypeTable.TypeValueCarryMask.Add(false);
					break;
				case LLVMTypeRecord::Function:
					bool bHasCarry = Context.TypeTable.TypeValueCarryMask[Record.Op32(1)];
					Context.TypeTable.TypeValueCarryMask.Add(bHasCarry);
					break;
			}

			// Function types list the vararg flag and return type before the parameters
			if (Context.TypeTable.TypeParameterCounts.Num() < Context.TypeTable.TypeValueCarryMask.Num())
			{
				Context.TypeTable.TypeParameterCounts.Add(Record.Is(LLVMTypeRecord::Function) ? Record.opCount - 2 : 0);
			}
				
			// Actual handler
			EMaterializationResult Result = Table::TypeRecord(
				static_cast<LLVMTypeRecord>(Canonical.Id),
				Canonical.Operands.Num(),
				[&](uint32 OpIndex)
				{
					FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
						
					// If the referenced type is runtime, so is this
					if (Value.Type == EMaterializationValueType::Runtime)
					{
						bAnyOperandInline = true;
					}
						
					Canonical.Operands[OpIndex] = Value.ValueIndex;
				},
				Table::NoHandler
			);
					
			// If any operand was inlined, ignore this entire record
			if (bAnyOperandInline)
			{
				EnumAddFlags(Result, EMaterializationResult::Inline);
			}
			else
			{
				// TODO: Hack!
				if (!Canonical.Name.IsEmpty())
				{
					(void)CanonicalizeSymbol(Context, Canonical.Name);
				}
			}

			return Result;
		},
		[&](LLVMIntermediateRecord& Canonical, LLVMRecord& Record)
		{
			// Record was inlined, add name if needed
			if (!Canonical.Name.IsEmpty())
			{
				CreateCanonicalizedNameRecord(Context, Context.TypeTable.Block, LLVMTypeRecord::StructName, Canonical.Name);
			}
				
			// Patch the type references of the inlined record
			Table::TypeRecord(
				static_cast<LLVMTypeRecord>(Record.id),
				Record.opCount,
				[&](uint32 OpIndex)
				{
					FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
					Record.ops[OpIndex] = Indexing::EncodeValue(Context.TypeTable, Value);
				},
				Table::NoHandler
			);
		},
		[&](LLVMCanonicalizedTypeRecord&, uint32 CanonicalIndex, bool bHasValue, bool bInline)
		{
			if (bHasValue)
			{
				// Value allocation
				if (bInline)
				{
					Context.TypeTable.Values.Add(FMaterializationValue {
						EMaterializationValueType::Runtime,
						Context.TypeTable.ValueHeads.LinearDematerializedValueAllocator++
					});
				}
				else
				{
					Context.TypeTable.Values.Add(FMaterializationValue {
						EMaterializationValueType::Canonical,
						CanonicalIndex
					});
				}
			}
		}
	);
}

void FShaderMaterializerBuilderDXIL::DematerializeConstantTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	// The current type
	FMaterializationValue SetTypeValue;
	
	DematerializeCanonicalTableBlock(
		Context,
		Context.ValueTable,
		Context.Table->CanonicalConstant,
		Block,
		[&](
		LLVMIntermediateRecord& Canonical,
		const LLVMRecord& Record)
	{
		// Special case
		if (Record.Is(LLVMConstantRecord::SetType))
		{
			SetTypeValue = Context.TypeTable.Values[Record.Op32(0)];
			return EMaterializationResult::Skip;
		}
				
		// If the type is inline, so is this
		bool bAnyOperandInline = SetTypeValue.Type == EMaterializationValueType::Runtime;

		EMaterializationResult Result = Table::ConstantRecord(
			static_cast<LLVMConstantRecord>(Canonical.Id),
			Record.opCount,
			[&](uint32 OpIndex)
			{
				FMaterializationValue& Value = Context.ValueTable.Values[Record.Op32(OpIndex)];
					
				// If the referenced constant is inline, so is this
				if (Value.Type == EMaterializationValueType::Runtime)
				{
					bAnyOperandInline = true;
				}
					
				Canonical.Operands[OpIndex] = Value.ValueIndex;
			},
			[&](uint32 OpIndex)
			{
				FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
					
				// If the referenced type is inline, so is this
				if (Value.Type == EMaterializationValueType::Runtime)
				{
					bAnyOperandInline = true;
				}
				
				Canonical.Operands[OpIndex] = Value.ValueIndex;
			},
			Table::NoHandler
		);
				
		// Keep space intact
		Canonical.CanonicalType = Indexing::EncodeValue(Context.TypeTable, SetTypeValue);
		
		// If any operand is inlined, then skip the entire record
		if (bAnyOperandInline)
		{
			EnumAddFlags(Result, EMaterializationResult::Inline);
		}
		
		return Result;
	},
	[&](LLVMIntermediateRecord& Canonical, LLVMRecord& Record)
	{
		checkSlow(Canonical.CanonicalType != UINT32_MAX);
			
		// TODO: This is a ginormous waste of space, check the last set type
		LLVMRecord NameRecord{};
		NameRecord.id = static_cast<uint32>(LLVMConstantRecord::SetType);
		NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(1);
		NameRecord.opCount = 1;
		NameRecord.ops[0] = Canonical.CanonicalType;
		Context.ValueTable.Block->AddRecord(NameRecord);
			
		// The constant was inlined, patch the references
		Table::ConstantRecord(
			static_cast<LLVMConstantRecord>(Canonical.Id),
			Record.opCount,
			[&](uint32 OpIndex)
			{
				FMaterializationValue& Value = Context.ValueTable.Values[Record.Op32(OpIndex)];
				Record.ops[OpIndex] = Indexing::EncodeValue(Context.ValueTable, Value);
			},
			[&](uint32 OpIndex)
			{
				FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
				Record.ops[OpIndex] = Indexing::EncodeValue(Context.TypeTable, Value);
			},
			Table::NoHandler
		);
	},
	[&](LLVMCanonicalizedConstantRecord&, uint32 CanonicalIndex, bool bHasValue, bool bInline)
	{
		if (bHasValue)
		{
			// Allocate value
			if (bInline)
			{
				Context.ValueTable.Values.Add(FMaterializationValue {
					EMaterializationValueType::Runtime,
					Context.ValueTable.ValueHeads.LinearDematerializedValueAllocator++
				});
			}
			else
			{
				Context.ValueTable.Values.Add(FMaterializationValue {
					EMaterializationValueType::Canonical,
					CanonicalIndex
				});
			}
		}
	});
}

void FShaderMaterializerBuilderDXIL::DematerializeMetaTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block)
{
	// Special block, kinds are handled separately
	if (Block->records[0].id == static_cast<uint32_t>(LLVMMetadataRecord::Kind))
	{
		DematerializeMetaKindTypeTable(Context, Block);
		return;
	}
	
	DematerializeCanonicalTableBlock(
		Context,
		Context.MetaTable,
		Context.Table->CanonicalMetadata,	
		Block,
		[&](
		LLVMIntermediateRecord& Canonical, 
		const LLVMRecord& Record)
	{
		// Special records
		switch (static_cast<LLVMMetadataRecord>(Canonical.Id))
		{
			default:
			{
				break;
			}
			case LLVMMetadataRecord::Name:
			{
				Context.MetaTable.PendingName.Empty();
		
				for (uint32 opIndex = 0; opIndex < Record.opCount; opIndex++)
				{
					Context.MetaTable.PendingName.AppendChar(static_cast<ANSICHAR>(Record.Op32(opIndex)));
				}
					
				return EMaterializationResult::Skip;
			}
		}
				
		// Is this metadata inlined?
		bool bAnyOperandInline = false;
				
		// TODO: While we reconstruct distinct nodes structure, we currently don't reconstruct identities correctly.
		// Distinct nodes may appear multiple times to represent identity, to represent this we need to encode
		// keep a represent ordinality. That's all fine, except that distinct nodes may also be cyclical beyond
		// the self reference. So... for the time being, just skip them.
		if (Record.Is(LLVMMetadataRecord::DistinctNode))
		{
			bAnyOperandInline = true;
		}

		// Named?
		if (!Context.MetaTable.PendingName.IsEmpty())
		{
			// Metadata, along with constants and types, rely on implicit referencing to pull in dependencies
			// Named records are an exception, they have no references, and typically act as "root" nodes that pull
			// in most of the metadata tree, so always inline them.
			bAnyOperandInline = true;
			
			Canonical.Name = Context.MetaTable.PendingName;
			Context.MetaTable.PendingName.Empty();
		}
	
		EMaterializationResult Result = Table::MetadataRecord(
			static_cast<LLVMMetadataRecord>(Canonical.Id),
			Record.opCount,
			[&](uint32 opIndex, bool bNullable = true)
			{
				// Nullables are just +1
				if (bNullable)
				{
					if (Record.Op32(opIndex))
					{
						uint32 Index = Record.Op32(opIndex) - 1;
						
						// Special case, do not encode canonical nor relative self references
						if (Index == Context.MetaTable.Values.Num())
						{
							Canonical.Operands[opIndex] = MetadataRecordSelfReference;
							return;
						}
						
						const FMaterializationValue& Value = Context.MetaTable.Values[Index];
						
						// If the node is inlined, so is this
						if (Value.Type == EMaterializationValueType::Runtime)
						{
							bAnyOperandInline = true;
						}
						
						Canonical.Operands[opIndex] = Value.ValueIndex + 1;
					}
				}
				else
				{
					const FMaterializationValue& Value = Context.MetaTable.Values[Record.Op32(opIndex)];
					
					// If the node is inlined, so is this
					if (Value.Type == EMaterializationValueType::Runtime)
					{
						bAnyOperandInline = true;
					}
					
					Canonical.Operands[opIndex] = Value.ValueIndex;
				}
			},
			[&](uint32 OpIndex)
			{
				const FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
					
				// If the type is inlined, so is this
				if (Value.Type == EMaterializationValueType::Runtime)
				{
					bAnyOperandInline = true;
				}
				
				Canonical.Operands[OpIndex] = Value.ValueIndex;
			},
			[&](uint32 OpIndex)
			{
				const FMaterializationValue& Value = Context.ValueTable.Values[Record.Op32(OpIndex)];
					
				// If the type is inlined, so is this
				if (Value.Type == EMaterializationValueType::Runtime)
				{
					bAnyOperandInline = true;
				}
					
				Canonical.Operands[OpIndex] = Value.ValueIndex;
			},
			Table::NoHandler
		);
				
		// If any operand is inlined, the entire record is
		if (bAnyOperandInline)
		{
			EnumAddFlags(Result, EMaterializationResult::Inline);
		}
				
		return Result;
	},
	[&](LLVMIntermediateRecord& Canonical, LLVMRecord& Record)
	{
		// Keep the name records alive
		if (!Canonical.Name.IsEmpty())
		{
			CreateCanonicalizedNameRecord(Context, Context.MetaTable.Block, LLVMMetadataRecord::Name, Canonical.Name);
		}
			
		// The metadata was inlined, patch the references
		Table::MetadataRecord(
			static_cast<LLVMMetadataRecord>(Canonical.Id),
			Record.opCount,
			[&](uint32 opIndex, bool bNullable = true)
			{
				// Nullables are just +1
				if (bNullable)
				{
					if (Record.Op32(opIndex))
					{
						// Special case, keep self references as is
						if (Canonical.Operands[opIndex] == MetadataRecordSelfReference)
						{
							Record.ops[opIndex] = MetadataRecordSelfReference;
							return;
						}
						
						uint32 Index = Record.Op32(opIndex) - 1;
						const FMaterializationValue& Value = Context.MetaTable.Values[Index];
						Record.ops[opIndex] = Indexing::EncodeValue(Context.MetaTable, Value) + 1;
					}
				}
				else
				{
					const FMaterializationValue& Value = Context.MetaTable.Values[Record.Op32(opIndex)];
					Record.ops[opIndex] = Indexing::EncodeValue(Context.MetaTable, Value);
				}
			},
			[&](uint32 OpIndex)
            {
            	FMaterializationValue& Value = Context.TypeTable.Values[Record.Op32(OpIndex)];
				Record.ops[OpIndex] = Indexing::EncodeValue(Context.TypeTable, Value);
            },
			[&](uint32 OpIndex)
            {
            	FMaterializationValue& Value = Context.ValueTable.Values[Record.Op32(OpIndex)];
				Record.ops[OpIndex] = Indexing::EncodeValue(Context.ValueTable, Value);
            },
			Table::NoHandler
		);
	},
	[&](LLVMCanonicalizedMetadataRecord&, uint32 CanonicalIndex, bool bHasValue, bool bInline)
	{
		if (bHasValue)
		{
			// Value allocation
			if (bInline)
			{
				Context.MetaTable.Values.Add(FMaterializationValue {
					EMaterializationValueType::Runtime,
					Context.MetaTable.ValueHeads.LinearDematerializedValueAllocator++
				});
			}
			else
			{
				Context.MetaTable.Values.Add(FMaterializationValue {
					EMaterializationValueType::Canonical,
					CanonicalIndex
				});
			}
		}
	});
}

template<typename T>
bool FShaderMaterializerBuilderDXIL::ShouldCanonicalize(FModuleDematerializationContext& Context, LLVMCanonicalizedBucket<T>& Bucket, const FStructuralIdentityHash& Hash)
{
	// If this table isn't committed yet, we canonicalize everything to figure out what matters
	if (!Context.Table->bCommitted)
	{
		return true;
	}
	
	// Otherwise, the bucket is effectively immutable, accept what's already in there
	bool bShould = Bucket.Ids.Contains(Hash);
	return bShould;
}

template <typename T>
void FShaderMaterializerBuilderDXIL::ToIdentity(FModuleDematerializationContext& Context, T& Canonical)
{
	// Nothing to do
}

template <>
void FShaderMaterializerBuilderDXIL::ToIdentity<FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedConstantRecord>(FModuleDematerializationContext& Context, LLVMCanonicalizedConstantRecord& Canonical)
{
	// Bring the type to its identity
	if (Canonical.CanonicalType != UINT32_MAX)
	{
		Canonical.CanonicalType = Indexing::GetCanonicalIndex(Context.TypeTable, Canonical.CanonicalType);
	}
}

void FShaderMaterializerBuilderDXIL::GetIdentityHash(FCanonicalTable* Table, LLVMReservedBlock Block, const LLVMCanonicalizedRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex)
{
	// Derive from block
	switch (Block)
	{
		default:
			checkNoEntry();
			break;
		case LLVMReservedBlock::Type:
			GetTypeIdentityHash(Table, static_cast<const LLVMCanonicalizedTypeRecord&>(Record), StructuralHash, MemoizationCanonicalIndex);
			break;
		case LLVMReservedBlock::Constants:
			GetConstantIdentityHash(Table, static_cast<const LLVMCanonicalizedConstantRecord&>(Record), StructuralHash, MemoizationCanonicalIndex);
			break;
		case LLVMReservedBlock::Metadata:
			GetMetadataIdentityHash(Table, static_cast<const LLVMCanonicalizedMetadataRecord&>(Record), StructuralHash, MemoizationCanonicalIndex);
			break;
	}
}

void FShaderMaterializerBuilderDXIL::GetTypeIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedTypeRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex)
{
	int32 HashOffset = StructuralHash.Offset();
	
	// Try to memoize the hashes
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		if (FStructuralIdentityHash* HashIt = Table->CanonicalType.MemoizedHashes.Find(MemoizationCanonicalIndex))
		{
			StructuralHash.Append(*HashIt);
			return;
		}
	}
	
	// Append id, always first
	StructuralHash.Value(Record.Id);
	
	// Add name hash
	if (!Record.OptionalName.IsEmpty())
	{
		StructuralHash.Blob(*Record.OptionalName, Record.OptionalName.Len());
	}
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(Record.BitRange, Operands);
	
	// This is an identity hash, so propagate down
	Table::TypeRecord(
		static_cast<LLVMTypeRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedType = Table->CanonicalType.Records[Operands[OpIndex]];
			GetTypeIdentityHash(Table, NestedType, StructuralHash, Operands[OpIndex]);
		},
		[&](uint32 OpIndex)
		{
			StructuralHash.Value(Operands[OpIndex]);
		}
	);
	
	// Memoize
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		Table->CanonicalType.MemoizedHashes.Add(MemoizationCanonicalIndex, StructuralHash.FinalizeSubRange(HashOffset, StructuralHash.Offset()));
	}
}

void FShaderMaterializerBuilderDXIL::GetConstantIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedConstantRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex)
{
	int32 HashOffset = StructuralHash.Offset();
	
	// Try to memoize the hashes
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		if (FStructuralIdentityHash* HashIt = Table->CanonicalConstant.MemoizedHashes.Find(MemoizationCanonicalIndex))
		{
			StructuralHash.Append(*HashIt);
			return;
		}
	}
	
	// Append id, always first
	StructuralHash.Value(Record.Id);
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(Record.BitRange, Operands);
	
	// Add type hash
	if (Record.CanonicalType != UINT32_MAX)
	{
		const LLVMCanonicalizedTypeRecord& NestedType = Table->CanonicalType.Records[Record.CanonicalType];
		GetTypeIdentityHash(Table, NestedType, StructuralHash, Record.CanonicalType);
	}
	
	// This is an identity hash, so propagate down
	Table::ConstantRecord(
		static_cast<LLVMConstantRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedConstantRecord& NestedType = Table->CanonicalConstant.Records[Operands[OpIndex]];
			GetConstantIdentityHash(Table, NestedType, StructuralHash, Operands[OpIndex]);
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedType = Table->CanonicalType.Records[Operands[OpIndex]];
			GetTypeIdentityHash(Table, NestedType, StructuralHash, Operands[OpIndex]);
		},
		[&](uint32 OpIndex)
		{
			StructuralHash.Value(Operands[OpIndex]);
		}
	);
	
	// Memoize
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		Table->CanonicalConstant.MemoizedHashes.Add(MemoizationCanonicalIndex, StructuralHash.FinalizeSubRange(HashOffset, StructuralHash.Offset()));
	}
}

void FShaderMaterializerBuilderDXIL::GetMetadataIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedMetadataRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex)
{
	int32 HashOffset = StructuralHash.Offset();
	
	// Try to memoize the hashes
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		if (FStructuralIdentityHash* HashIt = Table->CanonicalMetadata.MemoizedHashes.Find(MemoizationCanonicalIndex))
		{
			StructuralHash.Append(*HashIt);
			return;
		}
	}
	
	// Append id, always first
	StructuralHash.Value(Record.Id);
	
	// Add name hash
	if (!Record.OptionalName.IsEmpty())
	{
		StructuralHash.Blob(*Record.OptionalName, Record.OptionalName.Len());
	}
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(Record.BitRange, Operands);
	
	// This is an identity hash, so propagate down
	Table::MetadataRecord(
		static_cast<LLVMMetadataRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex, bool bNullable = true)
		{
			uint32 Idx = Operands[OpIndex];
			if (bNullable)
			{
				if (!Idx)
				{
					return;
				}
				
				Idx--;
			}
				
			if (Idx == MetadataRecordSelfReference - 1)
			{
				return;
			}
				
			const LLVMCanonicalizedMetadataRecord& NestedType = Table->CanonicalMetadata.Records[Idx];
			GetMetadataIdentityHash(Table, NestedType, StructuralHash, Idx);
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedType = Table->CanonicalType.Records[Operands[OpIndex]];
			GetTypeIdentityHash(Table, NestedType, StructuralHash, Operands[OpIndex]);
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedConstantRecord& NestedType = Table->CanonicalConstant.Records[Operands[OpIndex]];
			GetConstantIdentityHash(Table, NestedType, StructuralHash, Operands[OpIndex]);
		},
		[&](uint32 OpIndex)
		{
			StructuralHash.Value(Operands[OpIndex]);
		}
	);
	
	// Memoize
	if (!Table->bCommitted && MemoizationCanonicalIndex != UINT32_MAX)
	{
		Table->CanonicalMetadata.MemoizedHashes.Add(MemoizationCanonicalIndex, StructuralHash.FinalizeSubRange(HashOffset, StructuralHash.Offset()));
	}
}

void FShaderMaterializerBuilderDXIL::GetFunctionIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedRecord& Record, FStructuralIdentityHash& StructuralHash)
{
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(Record.BitRange, Operands);
	
	// Add the type hash
	const LLVMCanonicalizedTypeRecord& NestedType = Table->CanonicalType.Records[Operands[0]];
	GetTypeIdentityHash(Table, NestedType, StructuralHash, Operands[0]);
	
	// The rest are literals
	StructuralHash.Blob(Operands.GetData() + 1, (Operands.Num() - 1) * Operands.GetTypeSize());
}

void FShaderMaterializerBuilderDXIL::Merge(FCanonicalTable* Dest, FCanonicalTable* Source)
{
	/**
	 * Merge all discovered identities to a destination table
	 */
	
	double Last = FPlatformTime::Seconds();
	
	auto Logger = [&Last](const TCHAR* Label, int32 i, int32 Total)
	{
		if (double Now = FPlatformTime::Seconds(); Now - Last >= 1.0)
		{
			UE_LOGF(LogShaderRuntime, Display, "\tMerge %ls: %d/%d", Label, i, Total);
			Last = Now;
		}
	};

	for (int32 i = 0; i < Source->CanonicalType.Records.Num(); i++)
	{
		Logger(TEXT("Types"), i, Source->CanonicalType.Records.Num());
		MergeTypeIdentity(Dest, Source, Source->CanonicalType.Records[i], i, true);
	}

	for (int32 i = 0; i < Source->CanonicalConstant.Records.Num(); i++)
	{
		Logger(TEXT("Constants"), i, Source->CanonicalConstant.Records.Num());
		MergeConstantIdentity(Dest, Source, Source->CanonicalConstant.Records[i], i, true);
	}

	for (int32 i = 0; i < Source->CanonicalMetadata.Records.Num(); i++)
	{
		Logger(TEXT("Metadata"), i, Source->CanonicalMetadata.Records.Num());
		MergeMetadataIdentity(Dest, Source, Source->CanonicalMetadata.Records[i], i, true);
	}

	for (int32 i = 0; i < Source->CanonicalModuleFunctions.Records.Num(); i++)
	{
		Logger(TEXT("ModFunctions"), i, Source->CanonicalModuleFunctions.Records.Num());
		MergeModuleFunctionIdentity(Dest, Source, Source->CanonicalModuleFunctions.Records[i], true);
	}

	for (int32 i = 0; i < Source->CanonicalSymbols.Records.Num(); i++)
	{
		Logger(TEXT("Symbols"), i, Source->CanonicalSymbols.Records.Num());
		MergeSymbolIdentity(Dest, Source, Source->CanonicalSymbols.Records[i], true);
	}

#if WITH_EDITORONLY_DATA
	// Shape census state merges by plain summation
	if (const FLLVMClusterCensus* SourceCensus = FindCensus(Source))
	{
		FShaderRuntimeShapeCensusDXIL::Merge(FindOrAddCensus(Dest), *SourceCensus);
	}
#endif
}

uint32 FShaderMaterializerBuilderDXIL::MergeTypeIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedTypeRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits)
{
	FStructuralIdentityHash Hash = GetTypeIdentityHash(Source, SourceRecord, MemoizationCanonicalIndex);

	// If already there, just inherit the hit count
	if (uint32_t* ExistingCanonicalIndex = Dest->CanonicalType.Ids.Find(Hash))
	{
		LLVMCanonicalizedTypeRecord& Record = Dest->CanonicalType.Records[*ExistingCanonicalIndex];
		
		if (bRegisterHits)
		{
			Record.HitCount += SourceRecord.HitCount;
		}
		
		checkf(
			Hash == GetTypeIdentityHash(Dest, Record, *ExistingCanonicalIndex),
			TEXT("Canonical hash collision")
		);
		
		return *ExistingCanonicalIndex;
	}
	
	// Create canonical form
	LLVMCanonicalizedTypeRecord Record;
	Record.Id = SourceRecord.Id;
	Record.HitCount = SourceRecord.HitCount;
	Record.OptionalName = SourceRecord.OptionalName;
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(SourceRecord.BitRange, Operands);
	
	// Patch and merge nested identities
	Table::TypeRecord(
		static_cast<LLVMTypeRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedSourceType = Source->CanonicalType.Records[Operands[OpIndex]];
			Operands[OpIndex] = MergeTypeIdentity(Dest, Source, NestedSourceType, Operands[OpIndex], false);
		},
		Table::NoHandler
	);
	
	PackOperandRange(Operands, Record.BitRange);
	
	// Add it
	uint32 CanonicalIndex = Dest->CanonicalType.Records.Add(Record);
	Dest->CanonicalType.Ids.Add(Hash, CanonicalIndex);
	return CanonicalIndex;
}

uint32 FShaderMaterializerBuilderDXIL::MergeConstantIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedConstantRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits)
{
	FStructuralIdentityHash Hash = GetConstantIdentityHash(Source, SourceRecord, MemoizationCanonicalIndex);

	// If already there, just inherit the hit count
	if (uint32_t* ExistingCanonicalIndex = Dest->CanonicalConstant.Ids.Find(Hash))
	{
		LLVMCanonicalizedConstantRecord& Record = Dest->CanonicalConstant.Records[*ExistingCanonicalIndex];
		
		if (bRegisterHits)
		{
			Record.HitCount += SourceRecord.HitCount;
		}
		
		checkf(
			Hash == GetConstantIdentityHash(Dest, Record, *ExistingCanonicalIndex),
			TEXT("Canonical hash collision")
		);
		
		return *ExistingCanonicalIndex;
	}
	
	// Create canonical form
	LLVMCanonicalizedConstantRecord Record;
	Record.Id = SourceRecord.Id;
	Record.HitCount = SourceRecord.HitCount;
	
	// Patch and merge type identity
	LLVMCanonicalizedTypeRecord& TypeRecord = Source->CanonicalType.Records[SourceRecord.CanonicalType];
	Record.CanonicalType = MergeTypeIdentity(Dest, Source, TypeRecord, SourceRecord.CanonicalType, true);
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(SourceRecord.BitRange, Operands);
	
	// Patch and merge nested identities
	Table::ConstantRecord(
		static_cast<LLVMConstantRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedConstantRecord& NestedSourceType = Source->CanonicalConstant.Records[Operands[OpIndex]];
			Operands[OpIndex] = MergeConstantIdentity(Dest, Source, NestedSourceType, Operands[OpIndex], false);
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedSourceType = Source->CanonicalType.Records[Operands[OpIndex]];
			Operands[OpIndex] = MergeTypeIdentity(Dest, Source, NestedSourceType, Operands[OpIndex], false);
		},
		Table::NoHandler
	);
	
	PackOperandRange(Operands, Record.BitRange);
	
	// Add it
	uint32 CanonicalIndex = Dest->CanonicalConstant.Records.Add(Record);
	Dest->CanonicalConstant.Ids.Add(Hash, CanonicalIndex);
	return CanonicalIndex;
}

uint32 FShaderMaterializerBuilderDXIL::MergeMetadataIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedMetadataRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits)
{
	FStructuralIdentityHash Hash = GetMetadataIdentityHash(Source, SourceRecord, MemoizationCanonicalIndex);

	// If already there, just inherit the hit count
	if (uint32_t* ExistingCanonicalIndex = Dest->CanonicalMetadata.Ids.Find(Hash))
	{
		LLVMCanonicalizedMetadataRecord& Record = Dest->CanonicalMetadata.Records[*ExistingCanonicalIndex];
		
		if (bRegisterHits)
		{
			Record.HitCount += SourceRecord.HitCount;
		}
		
		checkf(
			Hash == GetMetadataIdentityHash(Dest, Record, *ExistingCanonicalIndex),
			TEXT("Canonical hash collision")
		);
		
		return *ExistingCanonicalIndex;
	}
	
	// Create canonical form
	LLVMCanonicalizedMetadataRecord Record;
	Record.Id = SourceRecord.Id;
	Record.HitCount = SourceRecord.HitCount;
	Record.OptionalName = SourceRecord.OptionalName;
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(SourceRecord.BitRange, Operands);
	
	// Patch and merge nested identities
	Table::MetadataRecord(
		static_cast<LLVMMetadataRecord>(Record.Id),
		Operands.Num(),
		[&](uint32 OpIndex, bool bNullable = true)
		{
			uint32 Idx = Operands[OpIndex];
			if (bNullable)
			{
				if (!Idx)
				{
					return;
				}
				
				Idx--;
			}
				
			// Ignore self references
			if (Idx == MetadataRecordSelfReference - 1)
			{
				return;
			}
				
			const LLVMCanonicalizedMetadataRecord& NestedType = Source->CanonicalMetadata.Records[Idx];
			uint32 CanonicalIndex = MergeMetadataIdentity(Dest, Source, NestedType, Idx, false);
				
			if (bNullable)
			{
				Operands[OpIndex] = CanonicalIndex + 1;
			}
			else
			{
				Operands[OpIndex] = CanonicalIndex;
			}
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedTypeRecord& NestedSourceType = Source->CanonicalType.Records[Operands[OpIndex]];
			Operands[OpIndex] = MergeTypeIdentity(Dest, Source, NestedSourceType, Operands[OpIndex], false);
		},
		[&](uint32 OpIndex)
		{
			const LLVMCanonicalizedConstantRecord& NestedSourceType = Source->CanonicalConstant.Records[Operands[OpIndex]];
			Operands[OpIndex] = MergeConstantIdentity(Dest, Source, NestedSourceType, Operands[OpIndex], false);
		},
		Table::NoHandler
	);
	
	PackOperandRange(Operands, Record.BitRange);
	
	// Add it
	uint32 CanonicalIndex = Dest->CanonicalMetadata.Records.Add(Record);
	Dest->CanonicalMetadata.Ids.Add(Hash, CanonicalIndex);
	return CanonicalIndex;
}

uint32 FShaderMaterializerBuilderDXIL::MergeModuleFunctionIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedRecord& SourceRecord, bool bRegisterHits)
{
	FStructuralIdentityHash Hash = GetFunctionIdentityHash(Source, SourceRecord);

	// If already there, just inherit the hit count
	if (uint32_t* ExistingCanonicalIndex = Dest->CanonicalModuleFunctions.Ids.Find(Hash))
	{
		LLVMCanonicalizedRecord& Record = Dest->CanonicalModuleFunctions.Records[*ExistingCanonicalIndex];
		
		if (bRegisterHits)
		{
			Record.HitCount += SourceRecord.HitCount;
		}
		
		checkf(
			Hash == GetFunctionIdentityHash(Dest, Record),
			TEXT("Canonical hash collision")
		);
		
		return *ExistingCanonicalIndex;
	}
	
	// Create canonical form
	LLVMCanonicalizedRecord Record;
	Record.Id = SourceRecord.Id;
	Record.HitCount = SourceRecord.HitCount;
	
	TArray<uint64_t, TInlineAllocator<64>> Operands;
	UnpackOperandRange(SourceRecord.BitRange, Operands);
	
	// Patch and merge type identity
	const LLVMCanonicalizedTypeRecord& NestedSourceType = Source->CanonicalType.Records[Operands[0]];
	Operands[0] = MergeTypeIdentity(Dest, Source, NestedSourceType, Operands[0], false);
	
	PackOperandRange(Operands, Record.BitRange);
	
	// Add it
	uint32 CanonicalIndex = Dest->CanonicalModuleFunctions.Records.Add(Record);
	Dest->CanonicalModuleFunctions.Ids.Add(Hash, CanonicalIndex);
	return CanonicalIndex;
}

uint32 FShaderMaterializerBuilderDXIL::MergeSymbolIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalSymbol& SourceRecord, bool bRegisterHits)
{
	FStructuralIdentityHash Hash = GetSymbolIdentityHash(Source, SourceRecord);

	// If already there, just inherit the hit count
	if (uint32_t* ExistingCanonicalIndex = Dest->CanonicalSymbols.Ids.Find(Hash))
	{
		LLVMCanonicalSymbol& Record = Dest->CanonicalSymbols.Records[*ExistingCanonicalIndex];	
		
		if (bRegisterHits)
		{
			Record.HitCount += SourceRecord.HitCount;
		}
		
		checkf(
			Hash == GetSymbolIdentityHash(Dest, Record),
			TEXT("Canonical hash collision")
		);
		
		return *ExistingCanonicalIndex;
	}
	
	// Create canonical form
	LLVMCanonicalSymbol Record;
	Record.Name = SourceRecord.Name;
	
	// Add it
	uint32 CanonicalIndex = Dest->CanonicalSymbols.Records.Add(Record);
	Dest->CanonicalSymbols.Ids.Add(Hash, CanonicalIndex);
	return CanonicalIndex;
}

