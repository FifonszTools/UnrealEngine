// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "D3D/ShaderRuntimeMaterializerDXIL.h"
#include "D3D/DXBCShaderFormatHelper.h"
#include "GPUReshape/DXILPhysicalBlockScan.h"
#include "GPUReshape/DXBC/DXBCHeader.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"
#include "ShaderRuntimeCommon.h"
#include "Compression/OodleDataCompression.h"
#include "HAL/IConsoleManager.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LLVM/LLVMBlockMetadata.h"
#include "GPUReshape/LLVM/LLVMRecordReader.h"
#include "D3D/Materialization/LLVMTableHandler.h"
#include "D3D/Materialization/LLVMUtils.h"
#include "D3D/ShaderRuntimeMaterializerDXILInternal.h"
#include "D3D/ShaderRuntimeClusteringDXIL.h"
#include "D3D/ShaderRuntimeColumnsDXIL.h"
#include "ShaderRuntimeColumnGroup.h"
#include "ShaderRuntimeStats.h"
#include "ShaderRuntimeModulePermutingDXIL.h"
#include "Hash/xxhash.h" 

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

template<typename T, typename A>
static void ResizeDefaultPOD(TArray<T, A>& Array, int32 Size, const T& Default)
{
	int32 Before = Array.Num();
	Array.SetNumUninitialized(Size);
	
	if (Size > Before)
	{
		std::fill_n(Array.GetData() + Before, Size - Before, Default);
	}
}

static uint32 GetOperandRangeCount(TConstArrayView<uint8> BitRange)
{
	LLVMBitStreamReader Reader(BitRange.GetData(), BitRange.Num());
	return Reader.VBR<uint32>(4);
}

namespace Indexing
{
	static void HandleRecord(FModuleMaterializationContext& Context, const LLVMRecord& Record)
	{
		// Read back the biases
		Context.TypeTable.ValueHeads.CanonicalBias  = Record.ops[0];
		Context.ValueTable.ValueHeads.CanonicalBias = Record.ops[1];
		Context.MetaTable.ValueHeads.CanonicalBias  = Record.ops[2];
	}
}

static uint16 NarrowCanonicalRecordId(uint32 Id)
{
	check(Id <= MAX_uint16);
	return static_cast<uint16>(Id);
}

static void DecodeCanonicalOperands(TConstArrayView<uint8> BitRange, TArray<uint64_t>& Operands, uint32& OutOffset, uint32& OutCount)
{
	OutOffset = static_cast<uint32>(Operands.Num());
	OutCount = GetOperandRangeCount(BitRange);

	int32 First = Operands.AddUninitialized(static_cast<int32>(OutCount));
	UnpackOperandRange(BitRange, Operands.GetData() + First);
}

static void DecodeCanonicalName(const FAnsiString& Name, TArray<ANSICHAR>& Names, uint32& OutOffset, uint16& OutLength)
{
	check(Name.Len() <= MAX_uint16);
	OutOffset = static_cast<uint32>(Names.Num());
	OutLength = static_cast<uint16>(Name.Len());
	Names.Append(*Name, Name.Len());
}

static void WidenCanonicalName(const ANSICHAR* Name, uint32 Length, uint64_t* Out)
{
	for (uint32 i = 0; i < Length; i++)
	{
		Out[i] = static_cast<uint64_t>(Name[i]);
	}
}

static void DecodeCanonicalRecord(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedRecord& Record, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalFunctionRecord>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalFunctionRecord& Decoded)
{
	DecodeCanonicalOperands(Record.BitRange, Bucket.Operands, Decoded.OperandOffset, Decoded.OperandCount);
}

static void DecodeCanonicalRecord(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedTypeRecord& Record, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalNamedRecord>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalNamedRecord& Decoded)
{
	Decoded.Id = NarrowCanonicalRecordId(Record.Id);
	DecodeCanonicalOperands(Record.BitRange, Bucket.Operands, Decoded.OperandOffset, Decoded.OperandCount);
	DecodeCanonicalName(Record.OptionalName, Bucket.Names, Decoded.NameOffset, Decoded.NameLength);
}

static void DecodeCanonicalRecord(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedConstantRecord& Record, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalConstantRecord>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalConstantRecord& Decoded)
{
	Decoded.Id = NarrowCanonicalRecordId(Record.Id);
	Decoded.CanonicalType = Record.CanonicalType;
	DecodeCanonicalOperands(Record.BitRange, Bucket.Operands, Decoded.OperandOffset, Decoded.OperandCount);
}

static void DecodeCanonicalRecord(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedMetadataRecord& Record, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalNamedRecord>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalNamedRecord& Decoded)
{
	Decoded.Id = NarrowCanonicalRecordId(Record.Id);
	DecodeCanonicalOperands(Record.BitRange, Bucket.Operands, Decoded.OperandOffset, Decoded.OperandCount);
	DecodeCanonicalName(Record.OptionalName, Bucket.Names, Decoded.NameOffset, Decoded.NameLength);
}

static void DecodeCanonicalRecord(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalSymbol& Record, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalSymbolRecord>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalSymbolRecord& Decoded)
{
	DecodeCanonicalName(Record.Name, Bucket.Names, Decoded.NameOffset, Decoded.NameLength);
}

template<typename TCanonical, typename TDecoded>
static void DecodeCanonicalBucket(const FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedBucket<TCanonical>& Bucket, FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<TDecoded>& Decoded)
{
	Decoded.Reset();
	Decoded.Records.SetNum(Bucket.Records.Num());

	for (int32 i = 0; i < Bucket.Records.Num(); i++)
	{
		DecodeCanonicalRecord(Bucket.Records[i], Decoded, Decoded.Records[i]);
	}

	Decoded.Operands.Shrink();
	Decoded.Names.Shrink();
}

template<typename TDecoded>
static void AccumulateDecodedBucket(const FShaderRuntimeMaterializerDXIL::LLVMDecodedCanonicalBucket<TDecoded>& Bucket, int32& RecordCount, int32& OperandCount, int32& NameCount, uint64& AllocatedBytes)
{
	RecordCount += Bucket.Records.Num();
	OperandCount += Bucket.Operands.Num();
	NameCount += Bucket.Names.Num();
	AllocatedBytes += Bucket.Records.GetAllocatedSize() + Bucket.Operands.GetAllocatedSize() + Bucket.Names.GetAllocatedSize();
}

void FShaderRuntimeMaterializerDXIL::BuildDecodedCanonicalView(FCanonicalTable* Table)
{
	DecodeCanonicalBucket(Table->CanonicalType, Table->DecodedType);
	DecodeCanonicalBucket(Table->CanonicalConstant, Table->DecodedConstant);
	DecodeCanonicalBucket(Table->CanonicalMetadata, Table->DecodedMetadata);
	DecodeCanonicalBucket(Table->CanonicalModuleFunctions, Table->DecodedModuleFunctions);
	DecodeCanonicalBucket(Table->CanonicalSymbols, Table->DecodedSymbols);

	int32 RecordCount = 0;
	int32 OperandCount = 0;
	int32 NameCount = 0;
	uint64 AllocatedBytes = 0;
	AccumulateDecodedBucket(Table->DecodedType, RecordCount, OperandCount, NameCount, AllocatedBytes);
	AccumulateDecodedBucket(Table->DecodedConstant, RecordCount, OperandCount, NameCount, AllocatedBytes);
	AccumulateDecodedBucket(Table->DecodedMetadata, RecordCount, OperandCount, NameCount, AllocatedBytes);
	AccumulateDecodedBucket(Table->DecodedModuleFunctions, RecordCount, OperandCount, NameCount, AllocatedBytes);
	AccumulateDecodedBucket(Table->DecodedSymbols, RecordCount, OperandCount, NameCount, AllocatedBytes);

	UE_LOGF(LogShaderRuntime, Display, "Decoded canonical view: %d records, %d operands, %d name characters, %.2f MiB", RecordCount, OperandCount, NameCount, static_cast<double>(AllocatedBytes) / (1024.0 * 1024.0));
}

namespace Materialize
{
	/** Standard type, absolute indexed */
	static void TypeHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, auto&& MaterializeType)
	{
		uint32 Ref = Record.Op32(RecordOffset);
	
		// If canonical, pull it in
		if (Indexing::IsCanonical(Ctx.TypeTable, Ref))
		{
			uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Ctx.TypeTable, Ref);
			uint32 Absolute = MaterializeType(CanonicalIndex);
			Record.ops[RecordOffset] = Absolute;
		}
		else
		{
			// Stitching handles this
			Record.ops[RecordOffset] |= ValueRecordNonCanonicalBit;
		}
	
		RecordOffset++;
	}
	
	/** Standard relative (non-signed) value, with forward reference support */
	static void RelativeValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, bool bForwardType, auto&& MaterializeConstant, auto&& MaterializeType)
	{
		uint32_t Ref = Record.Op32(RecordOffset);
	
		// If canonical, pull it in
		if (Indexing::IsCanonical(Ctx.ValueTable, Ref))
		{
			uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Ctx.ValueTable, Ref);
			uint32 Absolute = MaterializeConstant(CanonicalIndex);
			Record.ops[RecordOffset] = Absolute | OperandCanonicalBit;
			RecordOffset++;
		}
		else
		{
			// Unresolved?
			if (Ref <= Anchor)
			{
				// Handled by stitching
				RecordOffset++;
			}
			else
			{
				// Handled by stitching
				RecordOffset++;
		
				// Unresolved always followed by a type
				if (bForwardType)
				{
					TypeHandler(Ctx, Record, RecordOffset, MaterializeType);
				}
			}
		}
	}

	/** Standard absolute value */
	static void AbsoluteValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, auto&& MaterializeConstant)
	{
		uint32_t Ref = Record.Op32(RecordOffset);
	
		// If canonical, pull it in
		if (Indexing::IsCanonical(Ctx.ValueTable, Ref))
		{
			uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Ctx.ValueTable, Ref);
			uint32 Absolute = MaterializeConstant(CanonicalIndex);
			Record.ops[RecordOffset] = Absolute | OperandCanonicalBit;
			RecordOffset++;
		}
		else
		{
			// Handled by stitching
			RecordOffset++;
		}
	}

	/** Standard signed (implicitly relative) value */
	static void SignedValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, auto&& MaterializeConstant)
	{
		uint32_t Ref = Record.Op32(RecordOffset);
	
		// If canonical, pull it in
		if (Indexing::IsCanonical(Ctx.ValueTable, Ref >> 1))
		{
			uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Ctx.ValueTable, Ref >> 1);
			uint32 Absolute = MaterializeConstant(CanonicalIndex);
			Record.ops[RecordOffset] = Absolute | OperandCanonicalBit;
			RecordOffset++;
		}
		else
		{
			// Handled by stitching
			RecordOffset++;
		}
	}
}

namespace Stitch
{
	/** Records one operand for the exact layout */
	static FORCEINLINE void SidecarMark(FModuleMaterializationContext& Ctx, FPermuteInstruction& Instruction, uint32 Operand, EPermuteOperand Kind, uint32 Value, bool bForward)
	{
		FPermuteSidecar& Sidecar = *Ctx.Sidecar;
		Sidecar.Operands[Instruction.OperandOffset + Operand] = MakePermuteOperand(Value, Kind, bForward);
		if (Kind == EPermuteOperand::Type || Kind == EPermuteOperand::AbsoluteValue || Value < Ctx.SidecarInstructionBase)
		{
			if (Operand >= static_cast<uint32>(GPermuteMaskOps))
			{
				Instruction.bWideRewrite = 1;
			}
			else
			{
				Instruction.RewriteMask |= 1u << Operand;
			}
		}

		if (Kind == EPermuteOperand::Type)
		{
			// The last type operand of these kinds is the result type
			switch (static_cast<LLVMFunctionRecord>(Instruction.Id))
			{
				case LLVMFunctionRecord::InstCast:
				case LLVMFunctionRecord::InstLoad:
				case LLVMFunctionRecord::InstPhi:
					Instruction.ResultType = Value;
					break;
				default:
					break;
			}

			return;
		}

		if (Operand >= static_cast<uint32>(GPermuteMaskOps))
		{
			Instruction.bWideOps = true;
		}
		else if (Value >= Sidecar.ModuleValueCount && Value < Sidecar.ConstantEnd)
		{
			Instruction.ConstantMask |= 1u << Operand;
		}
		else if (Value >= Sidecar.ConstantEnd && bForward)
		{
			Instruction.ForwardMask |= 1u << Operand;
		}
	}

	/** Standard type, absolute indexed */
	static void TypeHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset)
	{
		uint32 Ref = Record.ops[RecordOffset];

		// Pass to the appropriate remap
		if (Ref & ValueRecordNonCanonicalBit)
		{
			Record.ops[RecordOffset] = Ctx.TypeTable.ValueRemap[Ref & ~ValueRecordNonCanonicalBit];
		}
		else
		{
			Record.ops[RecordOffset] = Ctx.TypeTable.CanonicalRemap[Ref];
		}

		if (Ctx.SidecarCurrent)
		{
			SidecarMark(Ctx, *Ctx.SidecarCurrent, RecordOffset, EPermuteOperand::Type, static_cast<uint32>(Record.ops[RecordOffset]), false);
		}

		RecordOffset++;
	}

	/** Standard metadata, absolute indexed */
	static void MetadataHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset)
	{
		uint32 Ref = Record.ops[RecordOffset];

		// Pass to the appropriate remap
		if (Ref & ValueRecordNonCanonicalBit)
		{
			Record.ops[RecordOffset] = Ctx.MetaTable.ValueRemap[Ref & ~ValueRecordNonCanonicalBit];
		}
		else
		{
			Record.ops[RecordOffset] = Ctx.MetaTable.CanonicalRemap[Ref];
		}

		RecordOffset++;
	}

	/** Standard kind, absolute indexed */
	static void KindHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset)
	{
		uint32 Ref = Record.ops[RecordOffset];

		// Pass to the appropriate remap
		if (Ref & ValueRecordNonCanonicalBit)
		{
			Record.ops[RecordOffset] = Ctx.KindTable.ValueRemap[Ref & ~ValueRecordNonCanonicalBit];
		}
		else
		{
			Record.ops[RecordOffset] = Ctx.KindTable.CanonicalRemap[Ref];
		}

		RecordOffset++;
	}

	/** Standard relative (non-signed) value, with forward reference support */
	static void RelativeValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat, bool bWithForwardType)
	{
		uint64_t Ref = Record.ops[RecordOffset];
		const EPermuteOperand Kind = bWithForwardType ? EPermuteOperand::Value : EPermuteOperand::ValueNoType;

		// Pass to the appropriate remap
		if (Ref & OperandCanonicalBit)
		{
			uint32 CanonicalIndex = Ref & OperandCanonicalMask;
			const uint32 Absolute = Ctx.ValueTable.CanonicalRemap[CanonicalIndex];
			Record.ops[RecordOffset] = Anchor - Absolute;
			if (Ctx.SidecarCurrent)
			{
				SidecarMark(Ctx, *Ctx.SidecarCurrent, RecordOffset, Kind, Absolute, false);
			}

			RecordOffset++;
		}
		else
		{
			// If resolved, remap it immediately
			if (Ref <= AnchorDemat)
			{
				uint32 Absolute = AnchorDemat - Ref;
				Absolute = Ctx.ValueTable.ValueRemap[Absolute];

				// Stitch operand
				Record.ops[RecordOffset] = Anchor - Absolute;
				if (Ctx.SidecarCurrent)
				{
					SidecarMark(Ctx, *Ctx.SidecarCurrent, RecordOffset, Kind, Absolute, Absolute >= Anchor);
				}

				RecordOffset++;
			}
			else
			{
				// Otherwise, this is a forward reference
				uint32_t Absolute = AnchorDemat + DecodeForward(Ref);
				Record.ops[RecordOffset] = Absolute;

				// Map the absolute index to the relative reference later
				Ctx.ValueTable.UnresolvedOperands.Add({
					.Record = &Record,
					.RecordOffset = RecordOffset,
					.Anchor = Anchor,
					.AnchorDemat = AnchorDemat,
					.bIsSigned = false,
					.bWithType = bWithForwardType,
					.SidecarInstruction = Ctx.SidecarInstruction
				});
				RecordOffset++;

				// Unresolved always followed by a type
				if (bWithForwardType)
				{
					TypeHandler(Ctx, Record, RecordOffset);
				}
			}
		}
	}

	/** Standard signed (implicitly relative) value */
	static void SignedValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat)
	{
		uint64_t Ref = Record.ops[RecordOffset];

		// Pass to the appropriate remap
		if (Ref & OperandCanonicalBit)
		{
			uint32 Absolute = Ctx.ValueTable.CanonicalRemap[Ref & OperandCanonicalMask];
			Record.ops[RecordOffset] = EncodeSigned(static_cast<int64_t>(Anchor) - static_cast<int64_t>(Absolute));
			if (Ctx.SidecarCurrent)
			{
				SidecarMark(Ctx, *Ctx.SidecarCurrent, RecordOffset, EPermuteOperand::SignedValue, Absolute, false);
			}

			RecordOffset++;
		}
		else
		{
			int64_t RefSigned = DecodeSigned(Ref);

			// Always rotated from the current anchor
			uint32_t Absolute;
			if (RefSigned < 0) {
				Absolute = AnchorDemat + static_cast<uint32_t>(-RefSigned);
			} else {
				Absolute = AnchorDemat - static_cast<uint32_t>(RefSigned);
			}

			// This is out of convenience, store it absolute and resolve it later
			// This is just used for Phi instructions, which are usually unresolved anyway
			// TODO: Could mirror the above, check if it's resolved?
			Record.ops[RecordOffset] = Absolute;
			Ctx.ValueTable.UnresolvedOperands.Add({
				.Record = &Record,
				.RecordOffset = RecordOffset,
				.Anchor = Anchor,
				.AnchorDemat = AnchorDemat,
				.bIsSigned = true,
				.SidecarInstruction = Ctx.SidecarInstruction
			});
			RecordOffset++;
		}
	}

	/** Standard absolute value */
	static void AbsoluteValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset, uint32_t Anchor, uint32 AnchorDemat)
	{
		uint64_t Ref = Record.ops[RecordOffset];

		// Pass to the appropriate remap
		if (Ref & OperandCanonicalBit)
		{
			uint32 Absolute = Ctx.ValueTable.CanonicalRemap[Ref & OperandCanonicalMask];
			Record.ops[RecordOffset] = Absolute;
			if (Ctx.SidecarCurrent)
			{
				SidecarMark(Ctx, *Ctx.SidecarCurrent, RecordOffset, EPermuteOperand::AbsoluteValue, Absolute, false);
			}

			RecordOffset++;
		}
		else
		{
			// This is out of convenience, store it absolute and resolve it later
			// TODO: Could mirror the above, check if it's resolved?
			Ctx.ValueTable.UnresolvedAbsoluteOperands.Add({
				.Record = &Record,
				.RecordOffset = RecordOffset,
				.Anchor = Anchor,
				.AnchorDemat = AnchorDemat,
				.SidecarInstruction = Ctx.SidecarInstruction
			});
			RecordOffset++;
		}
	}

	namespace Resolve
	{
		/** Resolve absolute to relative indices */
		static void RelativeValueHandler(FModuleMaterializationContext& Ctx, const FMaterializationUnresolvedOperand& Unresolved)
		{
			LLVMRecord& Record = *Unresolved.Record;
			uint32_t Absolute = Record.Op32(Unresolved.RecordOffset);
			Absolute = Ctx.ValueTable.ValueRemap[Absolute];
			Record.ops[Unresolved.RecordOffset] = Unresolved.Anchor - Absolute;
			if (Unresolved.SidecarInstruction != INDEX_NONE)
			{
				SidecarMark(Ctx, Ctx.Sidecar->Instructions[Unresolved.SidecarInstruction], Unresolved.RecordOffset, Unresolved.bWithType ? EPermuteOperand::Value : EPermuteOperand::ValueNoType, Absolute, Absolute >= Unresolved.Anchor);
			}
		}

		/** Resolve absolute indices */
		static void AbsoluteValueHandler(FModuleMaterializationContext& Ctx, const FMaterializationUnresolvedOperand& Unresolved)
		{
			LLVMRecord& Record = *Unresolved.Record;
			uint32_t Absolute = Record.Op32(Unresolved.RecordOffset);
			Absolute = Ctx.ValueTable.ValueRemap[Absolute];
			Record.ops[Unresolved.RecordOffset] = Absolute;
			if (Unresolved.SidecarInstruction != INDEX_NONE)
			{
				SidecarMark(Ctx, Ctx.Sidecar->Instructions[Unresolved.SidecarInstruction], Unresolved.RecordOffset, EPermuteOperand::AbsoluteValue, Absolute, false);
			}
		}

		/** Resolve absolute to rotated/signed indices */
		static void SignedValueHandler(FModuleMaterializationContext& Ctx, const FMaterializationUnresolvedOperand& Unresolved)
		{
			LLVMRecord& Record = *Unresolved.Record;
			uint64_t Absolute = Record.ops[Unresolved.RecordOffset];
			Absolute = Ctx.ValueTable.ValueRemap[Absolute];
			Record.ops[Unresolved.RecordOffset] = EncodeSigned(static_cast<int64_t>(Unresolved.Anchor) - static_cast<int64_t>(Absolute));
			if (Unresolved.SidecarInstruction != INDEX_NONE)
			{
				SidecarMark(Ctx, Ctx.Sidecar->Instructions[Unresolved.SidecarInstruction], Unresolved.RecordOffset, EPermuteOperand::SignedValue, static_cast<uint32>(Absolute), Absolute >= Unresolved.Anchor);
			}
		}

		/** Resolve canonical absolute indices */
		static void CanonicalAbsoluteValueHandler(FModuleMaterializationContext& Ctx, LLVMRecord& Record, uint32_t& RecordOffset)
		{
			uint32 ValueIndex = Ctx.ValueTable.CanonicalRemap[Record.ops[RecordOffset]];
			Record.ops[RecordOffset] = ValueIndex;
			RecordOffset++;
		}
	}
}

FShaderRuntimeMaterializerDXIL::FShaderRuntimeMaterializerDXIL()
{
	
}

FShaderRuntimeMaterializerDXIL::~FShaderRuntimeMaterializerDXIL()
{
	
}

FShaderRuntimeMaterializerDXIL::FCanonicalTable::FCanonicalTable()
	: Cluster(MakeUnique<FLLVMClusterTable>())
{
}

void FShaderRuntimeMaterializerDXIL::FCanonicalTable::Clear()
{
	CanonicalType.Records.Empty();
	CanonicalType.Ids.Empty();

	CanonicalConstant.Records.Empty();
	CanonicalConstant.Ids.Empty();

	CanonicalMetadata.Records.Empty();
	CanonicalMetadata.Ids.Empty();

	CanonicalSymbols.Records.Empty();
	CanonicalSymbols.Ids.Empty();

	CanonicalModuleFunctions.Records.Empty();
	CanonicalModuleFunctions.Ids.Empty();

	CanonicalModuleFunctions.Records.Empty();
	CanonicalModuleFunctions.Ids.Empty();

	DecodedType.Reset();
	DecodedConstant.Reset();
	DecodedMetadata.Reset();
	DecodedModuleFunctions.Reset();
	DecodedSymbols.Reset();

	Cluster->Reset();
}

FShaderRuntimeCanonicalTable* FShaderRuntimeMaterializerDXIL::CreateCanonicalTable()
{
	auto* Table = new FCanonicalTable();
	LiveTables.Add(Table);
	return Table;
}

void FShaderRuntimeMaterializerDXIL::Discard(FShaderRuntimeCanonicalTable* Table)
{
	LiveTables.Remove(static_cast<FCanonicalTable*>(Table));
	delete Table;
}

inline constexpr int32 GMaterializationGroupStreamReserveBytes = 64 * 1024;
inline constexpr float GMaterializationStreamReserveRatio = 2.0f;

static std::atomic<bool> GMaterializationHintClampLogged{false};

static bool UnpackMaterializationHint(uint32 Word, SIZE_T& OutArenaBytes, SIZE_T& OutOutputBytes)
{
	constexpr SIZE_T ClampBytes = 64 * 1024 * 1024;

	// The plain container version has an empty output half
	const uint32 OutputUnits = Word >> GMaterializationHintOutputShift;
	if (OutputUnits == 0)
	{
		return false;
	}

	OutArenaBytes = static_cast<SIZE_T>(Word & GMaterializationHintUnitMask) * GMaterializationHintUnitBytes;
	OutOutputBytes = static_cast<SIZE_T>(OutputUnits) * GMaterializationHintUnitBytes;

	// Corrupt hint?
	if (OutArenaBytes > ClampBytes || OutOutputBytes > ClampBytes)
	{
		if (!GMaterializationHintClampLogged.exchange(true))
		{
			UE_LOGF(LogShaderRuntime, Warning, "Materialization size hint of %llu arena and %llu output bytes clamped to %llu", static_cast<uint64>(OutArenaBytes), static_cast<uint64>(OutOutputBytes), static_cast<uint64>(ClampBytes));
		}

		OutArenaBytes = FMath::Min(OutArenaBytes, ClampBytes);
		OutOutputBytes = FMath::Min(OutOutputBytes, ClampBytes);
	}

	return true;
}

bool FShaderRuntimeMaterializerDXIL::Materialize(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* OpaqueTable, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out)
{
	FBitcodeArena& Arena = FBitcodeArena::Get();
	FBitcodeArenaMark Mark(Arena);

	// Get the standard chunks
	FShaderFormatChunksDXBC Chunks;
	DecomposeShaderChunksDXBC(ShaderCode, Info.Frequency, Chunks);

	// The cook wrote the arena and output sizes into the container version field
	SIZE_T HintArenaBytes = 0;
	SIZE_T HintOutputBytes = 0;
	if (Chunks.ShaderChunk.Num() >= static_cast<int32>(sizeof(DXBCHeader)) && UnpackMaterializationHint(reinterpret_cast<const DXBCHeader*>(Chunks.ShaderChunk.GetData())->reserved, HintArenaBytes, HintOutputBytes))
	{
		Arena.Reserve(HintArenaBytes);
		Out.Reserve(static_cast<int32>(HintOutputBytes));
	}

	// Setup the shared context
	FModuleMaterializationContext Context;
	Context.Table = static_cast<FCanonicalTable*>(OpaqueTable);
	
	// Scan the DXBC-container
	DXBCPhysicalBlockScan DXBCScan(Arena);
	if (!DXBCScan.Scan(Chunks.ShaderChunk.GetData(), Chunks.ShaderChunk.Num()))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed DXBC chunks");
		return false;
	}

	// Must have a DXIL block
	DXBCPhysicalBlock* DXILBlock = DXBCScan.GetPhysicalBlock(DXBCPhysicalBlockType::DXIL);
	if (!DXILBlock)
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, no DXIL block");
		return false;
	}

	// TODO: You could ignore some blocks

	// Scan the DXIL-LLVM module in its entirety
	DXILPhysicalBlockScan Scan(Arena);
	Scan.SetRecordByteAlignment(Info.bSourceByteAlignedRecords);
	if (!Scan.Scan(DXILBlock->ptr, DXILBlock->length))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed LLVM module");
		return false;
	}

	DXStream Stream;
	if (!MaterializeScanned(Context, DXBCScan, Scan, Info, static_cast<int32>(ShaderCode.Num() * GMaterializationStreamReserveRatio), Stream))
	{
		return false;
	}

	Out.Reset();
	
	// Re-compose the shader chunks
	// TODO: I wonder if we can somehow stitch in place?
	Chunks.ShaderChunk = TConstArrayView<uint8>(Stream.GetData(), Stream.GetByteSize());
	ComposeShaderChunksDXBC(Chunks, Info.Frequency, Out);

	return true;
}

bool FShaderRuntimeMaterializerDXIL::MaterializeScanned(FModuleMaterializationContext& Context, DXBCPhysicalBlockScan& DXBCScan, DXILPhysicalBlockScan& Scan, const FShaderRuntimeMaterializationInfo& Info, int32 StreamReserveBytes, DXStream& Stream)
{
	SCOPE_CYCLE_COUNTER(STAT_ShaderRuntime_Materialize);
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderMaterialize);
	INC_DWORD_STAT(STAT_ShaderRuntime_ShadersMaterialized);
	constexpr uint32 ContainerVersion = 1;

	// Must have a DXIL block
	DXBCPhysicalBlock* DXILBlock = DXBCScan.GetPhysicalBlock(DXBCPhysicalBlockType::DXIL);
	if (!DXILBlock)
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, no DXIL block");
		return false;
	}

	// Tokens back into container parts
	FShaderRuntimeClusteringDXIL::RestoreParts(DXBCScan, *Context.Table->Cluster);

	// The materialized container carries the plain version again
	DXBCScan.header.reserved = ContainerVersion;

	LLVMBlock& Root = Scan.GetRoot();

	// Set the materialization emitter blocks
	Context.TypeTable.EmitterBlock  = Root.GetBlock(LLVMReservedBlock::Type);
	Context.ValueTable.EmitterBlock = Root.GetBlock(LLVMReservedBlock::Constants);
	Context.MetaTable.EmitterBlock  = Root.GetBlock(LLVMReservedBlock::Metadata);
	Context.KindTable.EmitterBlock  = Root.GetBlock(LLVMReservedBlock::Metadata);
	
	// First pass, materializes with absolute value indexing for new de-canonicalized records
	{
		// Parse in declaration order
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
					case LLVMReservedBlock::Function:
					{
						// Clustered blocks expand before their records are materialized
						const FClusterExpandContext Expand{ Context.TypeTable.ValueHeads.CanonicalBias, &Context };
						if (FShaderRuntimeClusteringDXIL::IsClustered(*Block) && !FShaderRuntimeClusteringDXIL::ExpandFunctionBlock(*Block, *Context.Table->Cluster, Expand))
						{
							UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed clustered function block");
							return false;
						}

						MaterializeFunctionTableReferences(Context, &Root, Block);
						break;
					}
					case LLVMReservedBlock::Metadata:
					{
						MaterializeMetadataTableReferences(Context, &Root, Block);
						break;
}
					case LLVMReservedBlock::Type:
					{
						MaterializeTypeTableReferences(Context, &Root, Block);
						break;
					}
					case LLVMReservedBlock::Constants:
					{
						MaterializeConstantTableReferences(Context, &Root, Block);
						break;
					}
					case LLVMReservedBlock::ValueSymTab:
					{
						MaterializeSymbolTableBlock(Context, &Root, Block);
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
						MaterializeModuleFunctionRecord(Context, Record);
						break;
					}
					case LLVMModuleRecord::GlobalVar:
					case LLVMModuleRecord::Alias:
					{
						uint32 RecordOffset = 0;
						Materialize::TypeHandler(
							Context, Record, RecordOffset,
							[&](uint32 CanonicalIndex)
							{
								return MaterializeType(Context, CanonicalIndex);
							}
						);
						
						Record.sourceAnchor = Context.ValueTable.ValueHeads.DematerializedValueAllocator++;
						break;
					}
					case LLVMModuleRecord::DataLayout:
					{
						// Canonicalized?
						if (Record.opCount == 1)
						{
							LLVMCanonicalSymbol& Symbol = Context.Table->CanonicalSymbols.Records[Record.ops[0]];
							Record.opCount = Symbol.Name.Len();
							Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(Record.opCount);
							AnsiToRecord(Record, 0, Symbol.Name);
						}
						else
						{
							// Remove terminator
							Record.opCount--;
						}
						break;
					}
				}
			}
		}

		// Deferred materialize globals
		for (LLVMRecord& Record : Root.records)
		{
			// Initializers are optional
			if (Record.Is(LLVMModuleRecord::GlobalVar) && Record.ops[2])
			{
				uint32 Ref = Record.Op32(2) - 1;
				
				// If canonical, pull it in
				// TODO: Share this above?
				if (Indexing::IsCanonical(Context.ValueTable, Ref))
				{
					uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Context.ValueTable, Ref);
					uint32 Absolute = MaterializeConstant(Context, CanonicalIndex);
					Record.ops[2] = Absolute + 1;
				}
				else
				{
					// Reference is in demat space, stitching handles this
					Record.ops[2] |= ValueRecordNonCanonicalBit;
				}
			}
		}
	}
		
	// The exact layout reads the operand classification the stitch produces
	FPermuteSidecar Sidecar;
	const bool bBitExact = IsShaderRuntimeBitExactEnabled();
	if (bBitExact)
	{
		int32 InstructionTotal = 0;
		int32 OperandTotal = 0;
		for (const LLVMBlock* Block : Root.blocks)
		{
			if (Block->Is(LLVMReservedBlock::Function))
			{
				InstructionTotal += Block->records.Num();
				for (const LLVMRecord& Record : Block->records)
				{
					OperandTotal += Record.opCount;
				}
			}
		}

		Sidecar.Instructions.SetNumUninitialized(InstructionTotal);
		Sidecar.Operands.SetNumZeroed(OperandTotal);
		Context.Sidecar = &Sidecar;
	}

	// Second pass, translates absolute canonical indices to relative LLVM indices
	{
		// Default-init value remapping tables
		ResizeDefaultPOD(Context.ValueTable.ValueRemap, Context.ValueTable.ValueHeads.MaxDematerializedValueAllocator, UINT32_MAX);
		ResizeDefaultPOD(Context.TypeTable.ValueRemap,  Context.TypeTable.ValueHeads.MaxDematerializedValueAllocator,  UINT32_MAX);
		ResizeDefaultPOD(Context.MetaTable.ValueRemap,  Context.MetaTable.ValueHeads.MaxDematerializedValueAllocator,  UINT32_MAX);
		ResizeDefaultPOD(Context.KindTable.ValueRemap,  Context.KindTable.ValueHeads.MaxDematerializedValueAllocator,  UINT32_MAX);
		
		// Default-init canonical remapping tables
		ResizeDefaultPOD(Context.ValueTable.CanonicalRemap, Context.ValueTable.ValueHeads.LinearCanonicalAllocator, UINT32_MAX);
		ResizeDefaultPOD(Context.TypeTable.CanonicalRemap,  Context.TypeTable.ValueHeads.LinearCanonicalAllocator,  UINT32_MAX);
		ResizeDefaultPOD(Context.MetaTable.CanonicalRemap,  Context.MetaTable.ValueHeads.LinearCanonicalAllocator,  UINT32_MAX);
		ResizeDefaultPOD(Context.KindTable.CanonicalRemap,  Context.KindTable.ValueHeads.LinearCanonicalAllocator,  UINT32_MAX);
		
		// Parse in declaration order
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
					case LLVMReservedBlock::Function:
					{
						StitchFunctionTable(Context, Block);
						break;
					}
					case LLVMReservedBlock::Metadata:
					{
						StitchMetadataTable(Context, Block);
						break;
					}
					case LLVMReservedBlock::Constants:
					{
						if (Context.Sidecar)
						{
							Context.Sidecar->ModuleValueCount = Context.ValueTable.ValueHeads.LinearValueAllocator;
						}

						StitchConstantTable(Context, Block);
						break;
					}
					case LLVMReservedBlock::Type:
					{
						StitchTypeTable(Context, Block);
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
						uint32 RecordOffset = 0;
						Stitch::TypeHandler(Context, Record, RecordOffset);
							
						// Allocate value
						Context.ValueTable.ValueRemap[Record.sourceAnchor] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
						break;
					}
					case LLVMModuleRecord::GlobalVar:
					case LLVMModuleRecord::Alias:
					{
						uint32 RecordOffset = 0;
						Stitch::TypeHandler(Context, Record, RecordOffset);
							
						// If initializer, handle that later
						if (Record.ops[2])
						{
							Context.UnresolvedGlobals.Add(FMaterializationUnresolvedOperand {
								.Record =  &Record,
								.RecordOffset = 2
							});
						}
							
						// Allocate value
						Context.ValueTable.ValueRemap[Record.sourceAnchor] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
						break;
					}
				}
			}
		}
		
		// Stitch the unresolved globals
		for (const FMaterializationUnresolvedOperand& UnresolvedGlobal : Context.UnresolvedGlobals)
		{
			uint32 Ref = UnresolvedGlobal.Record->Op32(2) - 1;

			// TODO: Share thisa bove?
			if (Ref & ValueRecordNonCanonicalBit)
			{
				uint32_t Absolute = Ref & ~ValueRecordNonCanonicalBit;
				Absolute = Context.ValueTable.ValueRemap[Absolute];
				UnresolvedGlobal.Record->ops[2] = Absolute + 1;
			}
			else
			{
				uint32 CanonicalIndex = Ref;
				uint32 Absolute = Context.ValueTable.CanonicalRemap[CanonicalIndex];
				UnresolvedGlobal.Record->ops[2] = Absolute + 1;
			}
		}
	}
	
	// TODO: REFAC - Add operand allocator
		
	// Add back the type entry count record
	{
		LLVMRecord NumRecord;
		NumRecord.id = static_cast<uint32_t>(LLVMTypeRecord::NumEntry);
		NumRecord.opCount = 1;
		NumRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(NumRecord.opCount);
		NumRecord.ops[0] = Context.TypeTable.ValueHeads.LinearCanonicalAllocator;
		
		int32 Index = Context.TypeTable.EmitterBlock->records.Add(NumRecord);
		Context.TypeTable.EmitterBlock->elements.Insert(LLVMBlockElement(LLVMBlockElementType::Record, Index), 0);
	}

	// Add back the target triple as the first record
	{
		LLVMRecord TripleRecord(LLVMModuleRecord::Triple);
		TripleRecord.opCount = std::strlen(LLVMDXILTargetTriple);
		TripleRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(TripleRecord.opCount);
		AnsiToRecord(TripleRecord, 0, LLVMDXILTargetTriple);

		int32 Index = Root.records.Add(TripleRecord);
		Root.elements.Insert(LLVMBlockElement(LLVMBlockElementType::Record, Index), 0);
	}

	DXILBlock->stream.Reserve(StreamReserveBytes);

	// Permute into the compiler's layout when bit exactness is required
	if (bBitExact && !FShaderRuntimeModulePermutingDXIL::Permute(Root, Sidecar))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, the module declined the permutation");
		return false;
	}

	// Stitch the re-materialized module into the same DXIL block
	Scan.SetRecordByteAlignment(Info.bDestByteAlignedRecords);
	Scan.Stitch(DXILBlock->stream);
	
	uint32 ContainerByteCount = sizeof(DXBCHeader) + DXBCScan.GetSectionCount() * (sizeof(DXBCChunkEntryHeader) + sizeof(DXBCChunkHeader));

	for (uint32 SectionIndex = 0; SectionIndex < DXBCScan.GetSectionCount(); SectionIndex++)
	{
		DXBCPhysicalBlock& Section = DXBCScan.GetPhysicalBlock(SectionIndex);
		ContainerByteCount += Section.stream.GetByteSize() ? Section.stream.GetByteSize() : Section.length;
	}

	Stream.Reserve(ContainerByteCount);
	
	// Stitch the DXBC container, sign it requested
	if (!DXBCScan.Stitch(Stream, Info.bSign))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed DXBC container");
		return false;
	}

	return true;
}

bool FShaderRuntimeMaterializerDXIL::SkipColumnShader(FShaderColumnCursors& Cursors, FShaderColumnGroupState& State)
{
	FColumnDecoderDXIL Decoder(Cursors, FShaderRuntimeColumnsDXIL::FormatCache(State, Cursors), nullptr);
	return Decoder.Skip();
}

bool FShaderRuntimeMaterializerDXIL::BuildColumnShader(FShaderColumnCursors& Cursors, FShaderColumnGroupState& State, FShaderRuntimeCanonicalTable* OpaqueTable, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out)
{
	// Covers the arena release too
	SCOPE_CYCLE_COUNTER(STAT_ShaderRuntime_ColumnRebuild);
	FBitcodeArena& Arena = FBitcodeArena::Get();
	FBitcodeArenaMark Mark(Arena);

	FModuleMaterializationContext Context;
	Context.Table = static_cast<FCanonicalTable*>(OpaqueTable);

	// Container parts straight from the columns
	FColumnDecoderDXIL Decoder(Cursors, FShaderRuntimeColumnsDXIL::FormatCache(State, Cursors), &Arena);
	DXBCPhysicalBlockScan DXBCScan(Arena);
	FColumnShaderView View;
	if (!Decoder.ReadContainer(DXBCScan, View))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed column container");
		return false;
	}

	// The cook wrote the arena and output sizes into the container version field
	SIZE_T HintArenaBytes = 0;
	SIZE_T HintOutputBytes = 0;
	int32 StreamReserveBytes = GMaterializationGroupStreamReserveBytes;
	if (UnpackMaterializationHint(DXBCScan.header.reserved, HintArenaBytes, HintOutputBytes))
	{
		Arena.Reserve(HintArenaBytes);
		Out.Reserve(static_cast<int32>(HintOutputBytes));
		StreamReserveBytes = static_cast<int32>(HintOutputBytes);
	}

	// The module tree straight from the columns
	DXILPhysicalBlockScan Scan(Arena);
	if (!Decoder.ReadModule(Scan))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed column module");
		return false;
	}

	DXStream Stream;
	if (!MaterializeScanned(Context, DXBCScan, Scan, Info, StreamReserveBytes, Stream))
	{
		return false;
	}

	Out.Reset();
	Out.Append(View.Prefix.GetData(), View.Prefix.Num());
	Out.Append(Stream.GetData(), Stream.GetByteSize());
	Out.Append(View.Suffix.GetData(), View.Suffix.Num());

	return true;
}

void FShaderRuntimeMaterializerDXIL::Serialize(FShaderRuntimeCanonicalTable* OpaqueTable, FArchive& ArCompressed)
{
	auto* Table = static_cast<FCanonicalTable*>(OpaqueTable);
	
	// Separated for compression
	if (ArCompressed.IsLoading())
	{
		uint64 DecompressedSize;
		ArCompressed << DecompressedSize;
	
		TArray<uint8> Compressed;
		ArCompressed << Compressed;

		// Truncated?
		if (ArCompressed.IsError())
		{
			Table->Clear();
			return;
		}

		TArray<uint8> Data;
		Data.SetNum(DecompressedSize);

		const bool bDecompressed = FOodleDataCompression::Decompress(
			Data.GetData(),
			DecompressedSize,
			Compressed.GetData(),
			Compressed.Num()
		);

		// Corrupt?
		if (!bDecompressed)
		{
			ArCompressed.SetError();
			Table->Clear();
			return;
		}

		// Serialize the compressed table
		FMemoryReader Ar(Data);
		Ar << *Table;

		// The caller only sees the outer archive
		if (Ar.IsError())
		{
			ArCompressed.SetError();
			return;
		}

		// Decode for materialization
		BuildDecodedCanonicalView(Table);
		BuildSymbolIdentities(Table);
	}
	else
	{
		// Serialize the uncompressed table
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << *Table;
	
		int32 CompressedSize = FOodleDataCompression::CompressedBufferSizeNeeded(Data.NumBytes());
	
		TArray<uint8> Compressed;
		Compressed.AddUninitialized(CompressedSize);
	
		CompressedSize = FOodleDataCompression::Compress(
			Compressed.GetData(),
			CompressedSize, 
			Data.GetData(),
			Data.Num(),
			FOodleDataCompression::ECompressor::Mermaid,
			FOodleDataCompression::ECompressionLevel::Normal
		);
	
		Compressed.SetNum(CompressedSize);
	
		uint64 DecompressedSize = Data.Num();
		ArCompressed << DecompressedSize;
		ArCompressed << Compressed;
	
		UE_LOGF(LogShaderRuntime, Display, "Materialization map compressed from %ub to %ub", Data.Num(), CompressedSize);
	}
}

void FShaderRuntimeMaterializerDXIL::FCanonicalTable::Serialize(FArchive& Ar)
{
	constexpr uint32 GShaderRuntimeCanonicalTableMagic   = 0x544E4143;
	constexpr uint32 GShaderRuntimeCanonicalTableVersion = 1;
	
	uint32 Magic = GShaderRuntimeCanonicalTableMagic;
	uint32 Version = GShaderRuntimeCanonicalTableVersion;
	Ar << Magic;
	Ar << Version;

	// Older tables carry no header and must be recaptured
	if (Magic != GShaderRuntimeCanonicalTableMagic || Version != GShaderRuntimeCanonicalTableVersion)
	{
		UE_LOGF(LogShaderRuntime, Error, "Canonical table version mismatch (magic 0x%08X version %u, expected 0x%08X version %u), regenerate the table", Magic, Version, GShaderRuntimeCanonicalTableMagic, GShaderRuntimeCanonicalTableVersion);
		Ar.SetError();
		Clear();
		return;
	}

	// Sections, the shape section last
	Ar << bCommitted;

	Ar << CanonicalType;
	Ar << CanonicalConstant;
	Ar << CanonicalMetadata;
	Ar << CanonicalSymbols;
	Ar << CanonicalModuleFunctions;
	Ar << *Cluster;

	// Lookups are derived, never stored
	if (Ar.IsLoading())
	{
		BuildClusterLookups();
	}
}

void FShaderRuntimeMaterializerDXIL::Dump(FShaderRuntimeCanonicalTable* OpaqueTable, bool bVerbose)
{
auto* Table = static_cast<FCanonicalTable*>(OpaqueTable);
	
	TStringBuilder<1024> Builder;
	Builder << "Canonical Table " << FString::Printf(TEXT("0x%p"), Table) << "\n";
	
	Builder << "\tCanonicalized Type Table: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << Table->CanonicalType;
		Builder << FString::Printf(TEXT("%ub (%u types)\n"), Data.Num(), Table->CanonicalType.Records.Num());
		
		if (bVerbose)
		{
			DumpTypeTable(Table, Builder);
		}
	}
	
	Builder << "\tCanonicalized Constant Table: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << Table->CanonicalConstant;
		Builder << FString::Printf(TEXT("%ub (%u constants)\n"), Data.Num(), Table->CanonicalConstant.Records.Num());

		if (bVerbose)
		{
			DumpConstantTable(Table, Builder);
		}
	}
	
	Builder << "\tCanonicalized Meta Table: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << Table->CanonicalMetadata;
		Builder << FString::Printf(TEXT("%ub (%u metas)\n"), Data.Num(), Table->CanonicalMetadata.Records.Num());
		
		if (bVerbose)
		{
			DumpMetaTable(Table, Builder);
		}
	}
	
	Builder << "\tCanonicalized SymTab Table: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << Table->CanonicalSymbols;
		Builder << FString::Printf(TEXT("%ub (%u symtabs)\n"), Data.Num(), Table->CanonicalSymbols.Records.Num());
		
		if (bVerbose)
		{
			DumpSymbolTable(Table, Builder);
		}
	}
	
	Builder << "\tCanonicalized Module Function Table: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Ar << Table->CanonicalModuleFunctions;
		Builder << FString::Printf(TEXT("%ub (%u mod-functions)\n"), Data.Num(), Table->CanonicalModuleFunctions.Records.Num());
	}
	
	Builder << "\tTotal Size: ";
	{
		TArray<uint8> Data;
		FMemoryWriter Ar(Data);
		Serialize(Table, Ar);
		Builder << FString::Printf(TEXT("%ub\n"), Data.Num());
	}

	Builder << "\tStats: \n";
	{
		if (Stats.MaterializationCount > 0)
		{
			Builder << FString::Printf(TEXT("\t\t     Avg(ms): %f\n"), FPlatformTime::ToMilliseconds64(Stats.MaterializationCycleCount / Stats.MaterializationCount));
		}

	}

	UE_LOGF(LogShaderRuntime, Display, "\tMaterialization Details:\n%ls", Builder.ToString());
}

void FShaderRuntimeMaterializerDXIL::Dump(bool bVerbose)
{
	// Just dump all live tables
	for (FCanonicalTable* LiveTable : LiveTables)
	{
		Dump(LiveTable, bVerbose);
	}
}

void FShaderRuntimeMaterializerDXIL::BuildSymbolIdentities(FCanonicalTable* Table)
{
	Table->CanonicalSymbols.Ids.Empty(Table->CanonicalSymbols.Records.Num());
	for (int32 CanonicalIndex = 0; CanonicalIndex < Table->CanonicalSymbols.Records.Num(); CanonicalIndex++)
	{
		FStructuralIdentityHash Hash = GetSymbolIdentityHash(Table, Table->CanonicalSymbols.Records[CanonicalIndex]);
		Table->CanonicalSymbols.Ids.Add(Hash, static_cast<uint32>(CanonicalIndex));
	}
}

void FShaderRuntimeMaterializerDXIL::DumpConstantTable(FCanonicalTable* Table, FStringBuilderBase& Builder)
{
	for (int32_t i = 0; i < Table->CanonicalConstant.Records.Num(); i++)
	{
		const LLVMCanonicalizedConstantRecord& Record = Table->CanonicalConstant.Records[i];
		Builder << "\t\t%" << i << " ";

		TArray<uint64_t, TInlineAllocator<64>> Operands;
		UnpackOperandRange(Record.BitRange, Operands);

		if (Record.CanonicalType != UINT32_MAX)
		{
			Builder << "(ty:%" << Record.CanonicalType << ") ";
		}

		switch (static_cast<LLVMConstantRecord>(Record.Id))
		{
		default:
			checkNoEntry();
		case LLVMConstantRecord::SetType:
			Builder << "SetType %" << Operands[0];
			break;
		case LLVMConstantRecord::Null:
			Builder << "Null";
			break;
		case LLVMConstantRecord::Undef:
			Builder << "Undef";
			break;
		case LLVMConstantRecord::Integer:
			Builder << "Integer " << static_cast<int64>(DecodeSigned(Operands[0]));
			break;
		case LLVMConstantRecord::WideInteger:
			Builder << "WideInteger";
			for (int32 OpIndex = 0; OpIndex < Operands.Num(); OpIndex++)
			{
				Builder << " " << Operands[OpIndex];
			}
			break;
		case LLVMConstantRecord::Float:
			Builder << "Float " << Operands[0];
			break;
		case LLVMConstantRecord::Aggregate:
			Builder << "Aggregate";
			for (int32 OpIndex = 0; OpIndex < Operands.Num(); OpIndex++)
			{
				Builder << " %" << Operands[OpIndex];
			}
			break;
		case LLVMConstantRecord::String:
			Builder << "String";
			break;
		case LLVMConstantRecord::CString:
			Builder << "CString";
			break;
		case LLVMConstantRecord::BinOp:
			Builder << "BinOp op:" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::Cast:
			Builder << "Cast op:" << Operands[0] << " ty:%" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::GEP:
			Builder << "GEP";
			for (int32 OpIndex = 1; OpIndex < Operands.Num(); OpIndex += 2)
			{
				Builder << " %" << Operands[OpIndex];
			}
			break;
		case LLVMConstantRecord::Select:
			Builder << "Select %" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::ExtractELT:
			Builder << "ExtractELT %" << Operands[0] << " %" << Operands[1];
			break;
		case LLVMConstantRecord::InsertELT:
			Builder << "InsertELT %" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::ShuffleVec:
			Builder << "ShuffleVec %" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::Cmp:
			Builder << "Cmp pred:" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::InlineASM:
			Builder << "InlineASM";
			break;
		case LLVMConstantRecord::ShuffleVecEX:
			Builder << "ShuffleVecEX %" << Operands[0] << " %" << Operands[1] << " %" << Operands[2];
			break;
		case LLVMConstantRecord::InBoundsGEP:
			Builder << "InBoundsGEP ty:%" << Operands[0];
			for (int32 OpIndex = 1; OpIndex < Operands.Num(); OpIndex += 2)
			{
				Builder << " ty:%" << Operands[OpIndex] << " %" << Operands[OpIndex + 1];
			}
			break;
		case LLVMConstantRecord::BlockAddress:
			Builder << "BlockAddress %" << Operands[0] << " %" << Operands[1];
			break;
		case LLVMConstantRecord::Data:
			Builder << "Data";
			for (int32 OpIndex = 0; OpIndex < Operands.Num(); OpIndex++)
			{
				Builder << " " << Operands[OpIndex];
			}
			break;
		}

		Builder << "\n";
	}
}

void FShaderRuntimeMaterializerDXIL::DumpTypeTable(FCanonicalTable* Table, FStringBuilderBase& Builder)
{
	for (int32_t i = 0; i < Table->CanonicalType.Records.Num(); i++)
	{
		const LLVMCanonicalizedTypeRecord& Record = Table->CanonicalType.Records[i];
		Builder << "\t\t%" << i << " ";
		
		TArray<uint64_t, TInlineAllocator<64>> Operands;
		UnpackOperandRange(Record.BitRange, Operands);
		
		switch (static_cast<LLVMTypeRecord>(Record.Id))
		{
		default:
			checkNoEntry();
			break;
		case LLVMTypeRecord::NumEntry:
			Builder << "NumEntry";
			break;
		case LLVMTypeRecord::Void:
			Builder << "Void";
			break;
		case LLVMTypeRecord::Half:
			Builder << "Half";
			break;
		case LLVMTypeRecord::Float:
			Builder << "Float";
			break;
		case LLVMTypeRecord::Double:
			Builder << "Double";
			break;
		case LLVMTypeRecord::Label:
			Builder << "Label";
			break;
		case LLVMTypeRecord::Opaque:
			Builder << "Opaque";
			break;
		case LLVMTypeRecord::Integer:
			Builder << "Integer " << Operands[0];
			break;
		case LLVMTypeRecord::Pointer:
			Builder << "Pointer %" << Operands[0];
			break;
		case LLVMTypeRecord::Array:
			Builder << "Array %" << Operands[1] << " [" << Operands[0] << "]";
			break;
		case LLVMTypeRecord::Vector:
			Builder << "Vector %" << Operands[1] << " [" << Operands[0] << "]";
			break;
		case LLVMTypeRecord::MetaData:
			Builder << "MetaData";
			break;
		case LLVMTypeRecord::StructName:
			[[fallthrough]];
		case LLVMTypeRecord::StructNamed:
		case LLVMTypeRecord::StructAnon:
			Builder << "Struct";
			
			if (!Record.OptionalName.IsEmpty())
			{
				Builder << " '" << Record.OptionalName << "'";
			}
			
			for (int32 MemberIndex = 1; MemberIndex < Operands.Num(); MemberIndex++)
			{
				Builder << " %" << Operands[MemberIndex];
			}
			break;
		case LLVMTypeRecord::Function:
			Builder << "Function";
			Builder << " ret:%" << Operands[1];
			Builder << " params:";
			for (int32 ParamIndex = 2; ParamIndex < Operands.Num(); ParamIndex++)
			{
				Builder << " %" << Operands[ParamIndex];
			}
			break;
		}
		
		Builder << "\n";
	}
}

void FShaderRuntimeMaterializerDXIL::DumpMetaTable(FCanonicalTable* Table, FStringBuilderBase& Builder)
{
	for (int32_t i = 0; i < Table->CanonicalMetadata.Records.Num(); i++)
	{
		const LLVMCanonicalizedMetadataRecord& Record = Table->CanonicalMetadata.Records[i];
		Builder << "\t\t!" << i << " ";

		TArray<uint64_t, TInlineAllocator<64>> Operands;
		UnpackOperandRange(Record.BitRange, Operands);

		const TCHAR* Name = nullptr;
		switch (static_cast<LLVMMetadataRecord>(Record.Id))
		{
		default: Name = TEXT("Unknown");
			break;
		case LLVMMetadataRecord::StringOld: 
			Name = TEXT("StringOld");
			break;
		case LLVMMetadataRecord::Value: 
			Name = TEXT("Value");
			break;
		case LLVMMetadataRecord::Node: 
			Name = TEXT("Node");
			break;
		case LLVMMetadataRecord::Name:
			Name = TEXT("Name");
			break;
		case LLVMMetadataRecord::DistinctNode: 
			Name = TEXT("DistinctNode");
			break;
		case LLVMMetadataRecord::Kind: 
			Name = TEXT("Kind");
			break;
		case LLVMMetadataRecord::Location:
			Name = TEXT("Location");
			break;
		case LLVMMetadataRecord::NamedNode: 
			Name = TEXT("NamedNode");
			break;
		case LLVMMetadataRecord::Attachment: 
			Name = TEXT("Attachment");
			break;
		case LLVMMetadataRecord::GenericDebug: 
			Name = TEXT("GenericDebug");
			break;
		case LLVMMetadataRecord::SubRange: 
			Name = TEXT("SubRange");
			break;
		case LLVMMetadataRecord::Enumerator: 
			Name = TEXT("Enumerator");
			break;
		case LLVMMetadataRecord::BasicType: 
			Name = TEXT("BasicType");
			break;
		case LLVMMetadataRecord::File: 
			Name = TEXT("File");
			break;
		case LLVMMetadataRecord::DerivedType:
			Name = TEXT("DerivedType");
			break;
		case LLVMMetadataRecord::CompositeType:
			Name = TEXT("CompositeType");
			break;
		case LLVMMetadataRecord::SubroutineType: 
			Name = TEXT("SubroutineType");
			break;
		case LLVMMetadataRecord::CompileUnit: 
			Name = TEXT("CompileUnit");
			break;
		case LLVMMetadataRecord::SubProgram: 
			Name = TEXT("SubProgram");
			break;
		case LLVMMetadataRecord::LexicalBlock:
			Name = TEXT("LexicalBlock");
			break;
		case LLVMMetadataRecord::LexicalBlockFile: 
			Name = TEXT("LexicalBlockFile");
			break;
		case LLVMMetadataRecord::Namespace: 
			Name = TEXT("Namespace");
			break;
		case LLVMMetadataRecord::TemplateType:
			Name = TEXT("TemplateType");
			break;
		case LLVMMetadataRecord::TemplateValue: 
			Name = TEXT("TemplateValue");
			break;
		case LLVMMetadataRecord::GlobalVar: 
			Name = TEXT("GlobalVar");
			break;
		case LLVMMetadataRecord::LocalVar: 
			Name = TEXT("LocalVar");
			break;
		case LLVMMetadataRecord::Expression: 
			Name = TEXT("Expression");
			break;
		case LLVMMetadataRecord::ObjProperty: 
			Name = TEXT("ObjProperty");
			break;
		case LLVMMetadataRecord::ImportedEntity:
			Name = TEXT("ImportedEntity");
			break;
		case LLVMMetadataRecord::Module:
			Name = TEXT("Module");
			break;
		}

		Builder << Name;

		if (!Record.OptionalName.IsEmpty())
		{
			Builder << " '" << Record.OptionalName << "'";
		}

		for (int32 j = 0; j < Operands.Num(); j++)
		{
			if (j > 0)
			{
				Builder << ", ";
			}
			
			Builder << Operands[j];
		}
	}
}

void FShaderRuntimeMaterializerDXIL::DumpSymbolTable(FCanonicalTable* Table, FStringBuilderBase& Builder)
{	
	for (int32_t i = 0; i < Table->CanonicalSymbols.Records.Num(); i++)
	{
		const LLVMCanonicalSymbol& Symbol = Table->CanonicalSymbols.Records[i];
		Builder << "\t\t%" << i << " " << Symbol.Name << "\n";
	}
}

void FShaderRuntimeMaterializerDXIL::MaterializeModuleFunctionRecord(FModuleMaterializationContext& Context, LLVMRecord& Record)
{
	if (Record.opCount == 1)
	{
		// Function canonical
		const LLVMDecodedCanonicalBucket<LLVMDecodedCanonicalFunctionRecord>& DecodedBucket = Context.Table->DecodedModuleFunctions;
		check(DecodedBucket.Records.Num() == Context.Table->CanonicalModuleFunctions.Records.Num());
	
		const LLVMDecodedCanonicalFunctionRecord& CanonicalRecord = DecodedBucket.Records[Record.Op32(0)];
		const uint64_t* CanonicalOperands = DecodedBucket.Operands.GetData() + CanonicalRecord.OperandOffset;
		
		// Setup record
		Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.OperandCount);
		Record.opCount = CanonicalRecord.OperandCount;
		FMemory::Memcpy(Record.ops, CanonicalOperands, CanonicalRecord.OperandCount * sizeof(uint64_t));
	
		// Materialize the function type
		Record.ops[0] = MaterializeType(Context, Record.ops[0]);
	}
	else
	{
		uint32 RecordOffset = 0;
		Materialize::TypeHandler(
			Context, Record, RecordOffset,
			[&](uint32 CanonicalIndex)
			{
				return MaterializeType(Context, CanonicalIndex);
			}
		);
	}
	
	// Bodies follow the defined functions in order
	if (!Record.Op32(2))
	{
		uint32 TypeIndex = Record.Op32(0);
		if (TypeIndex & ValueRecordNonCanonicalBit)
		{
			TypeIndex = Context.TypeTable.InlineToLocalIds[TypeIndex & ~ValueRecordNonCanonicalBit];
		}

		Context.FunctionBodyParameterCounts.Add(Context.TypeTable.TypeParameterCounts[TypeIndex]);
	}

	// Allocate value
	Record.sourceAnchor = Context.ValueTable.ValueHeads.DematerializedValueAllocator++;
}

void FShaderRuntimeMaterializerDXIL::MaterializeFunctionTableReferences(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
{
	// Base dematerialized anchor
	uint32_t AnchorBase = Context.ValueTable.ValueHeads.DematerializedValueAllocator;

	// Parameters take the first values of the body
	Context.FunctionBodyParameterBases.Add(AnchorBase);
	Context.ValueTable.ValueHeads.DematerializedValueAllocator += Context.FunctionBodyParameterCounts[Context.FunctionBodyParameterBases.Num() - 1];

	// Materialize nested blocks
	for (LLVMBlock* SubBlock : Block->blocks)
	{
		// Note: We do not re-materialize nested constant blocks, as those have been migrated
		switch (static_cast<LLVMReservedBlock>(SubBlock->id))
		{
			default:
			{
				break;
			}
			case LLVMReservedBlock::MetadataAttachment:
			{
				MaterializeAttachmentTableReferences(Context, SubBlock);
				break;
			}
		}
	} 
	
	// Pop header record for canonical bias
	{
		LLVMRecord HeaderRecord =  Block->records.Last();
		check(HeaderRecord.id == CanonicalGenericHeaderRecordId);
		Context.ValueTable.ValueHeads.CanonicalBias = HeaderRecord.ops[0];
		
		// Remove from addressing
		Block->records.Pop();
		Block->elements.Pop();
	}
	
	// Materialization loop
	for (LLVMRecord& Record : Block->records)
	{
		// Current dematerialized anchor
		uint32_t Anchor = Context.ValueTable.ValueHeads.DematerializedValueAllocator;
	
		EMaterializationResult Result = Table::FunctionRecord(
			static_cast<LLVMFunctionRecord>(Record.id),
			Record,
			[&](uint32_t& RecordOffset)
			{
				Materialize::TypeHandler(
					Context, Record, RecordOffset,
					[&](uint32 CanonicalIndex)
					{
						return MaterializeType(Context, CanonicalIndex);
					}
				);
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
							.bIsSigned = true
						});
						
						RecordOffset++;
						break;
					}
					default:
					{
						Materialize::RelativeValueHandler(
							Context, Record, RecordOffset, Anchor, 
							bWithValueSemantics,
							[&](uint32 CanonicalIndex)
							{
								return MaterializeConstant(Context, CanonicalIndex);
							},
							[&](uint32 CanonicalIndex)
							{
								return MaterializeType(Context, CanonicalIndex);
							}
						);
						break;
					}
				}
			},
			[&](uint32_t& RecordOffset)
			{
				Materialize::AbsoluteValueHandler(
					Context, Record, RecordOffset,
					[&](uint32 CanonicalIndex)
					{
						return MaterializeConstant(Context, CanonicalIndex);
					}
				);
			}
		);
		
		// If function, check the carry mask
		if (static_cast<LLVMFunctionRecord>(Record.id) == LLVMFunctionRecord::InstCall ||
			static_cast<LLVMFunctionRecord>(Record.id) == LLVMFunctionRecord::InstCall2)
		{
			uint32 Index = Record.Op32(2);
			
			// Type may be runtime
			if (Index & ValueRecordNonCanonicalBit)
			{
				Index = Context.TypeTable.InlineToLocalIds[Index & ~ValueRecordNonCanonicalBit];
			}
			
			Record.hasValue = Context.TypeTable.TypeValueCarryMask[Index];
		}

		// Keep the anchor around
		Record.sourceAnchor = Context.ValueTable.ValueHeads.DematerializedValueAllocator;
		
		// Allocate if it has a value
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value) || Record.hasValue)
		{
			Context.ValueTable.ValueHeads.DematerializedValueAllocator++;
		}
	}
	
	// Resolve pending operands
	for (FMaterializationUnresolvedOperand& UnresolvedOperand : Context.ValueTable.UnresolvedOperands)
	{
		Materialize::SignedValueHandler(
			Context, 
			*UnresolvedOperand.Record, UnresolvedOperand.RecordOffset,
			[&](uint32 CanonicalIndex)
			{
				return MaterializeConstant(Context, CanonicalIndex);
			}
		);
	}
	
	// Cleanup
	Context.ValueTable.UnresolvedOperands.Reset();

	// Reset the value anchor
	Context.ValueTable.ValueHeads.MaxDematerializedValueAllocator = FMath::Max(Context.ValueTable.ValueHeads.DematerializedValueAllocator, Context.ValueTable.ValueHeads.MaxDematerializedValueAllocator);
	Context.ValueTable.ValueHeads.DematerializedValueAllocator = AnchorBase;
}

void FShaderRuntimeMaterializerDXIL::MaterializeTypeTableReferences(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
{
	// Number of inlined records
	uint32 NumSourceRecords = Block->records.Num();
	
	// Upper bound on inline ids, avoids growth during the loop below
	Context.TypeTable.InlineToLocalIds.Reserve(NumSourceRecords);
	
	// Last name record waiting to be assigned
	uint32 LastNameRecord = UINT32_MAX;
	
	// Remove any record ordering
	Block->elements.Empty();
	
	for (uint32_t i = 0; i < NumSourceRecords; i++)
	{
		// Copy due to TArray address check
		LLVMRecord Record = Block->records[i];
		Record.abbreviation.type = LLVMRecordAbbreviationType::None;
		
		// Special records
		switch (Record.id)
		{
		default:
			break;
		case CanonicalGenericHeaderRecordId:
			Indexing::HandleRecord(Context, Record);
			continue;
		case static_cast<uint32>(LLVMTypeRecord::StructName):
			LastNameRecord = i;
			continue;
		}
		
		// Materialize all the references in-place
		EMaterializationResult Result = MaterializeTypeReferences(Context, Record, false);
		
		// Has pending name?
		if (LastNameRecord != UINT32_MAX)
		{
			LLVMRecord NameRecord = Block->records[LastNameRecord];
			NameRecord.abbreviation.type = LLVMRecordAbbreviationType::None;
			
			// Canonicalized?
			if (NameRecord.opCount == 1)
			{
				// Fill name record
				LLVMCanonicalSymbol& Symbol = Context.Table->CanonicalSymbols.Records[NameRecord.ops[0]];
				NameRecord.opCount = Symbol.Name.Len();
				NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(NameRecord.opCount);
				AnsiToRecord(NameRecord, 0, Symbol.Name);
			}
			else
			{
				// Remove terminator
				NameRecord.opCount--;
			}

			Context.TypeTable.EmitterBlock->AddRecord(NameRecord);
			LastNameRecord = UINT32_MAX;
		}
		
		// Allocate canonical value
		uint32 Id = Context.TypeTable.ValueHeads.LinearCanonicalAllocator++;
		Record.result = Id;
		Record.userRecord = true;
		
		// Allocate LLVM value
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			Context.TypeTable.InlineToLocalIds.Add(Id);
			Record.sourceAnchor = Context.TypeTable.ValueHeads.DematerializedValueAllocator++;
		}
	
		Context.TypeTable.EmitterBlock->AddRecord(Record);
	}
	
	// Set limit
	Context.TypeTable.ValueHeads.MaxDematerializedValueAllocator = Context.TypeTable.ValueHeads.DematerializedValueAllocator;
}

void FShaderRuntimeMaterializerDXIL::MaterializeConstantTableReferences(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
{
	// Number of inlined records
	uint32 NumSourceRecords = Block->records.Num();
	
	// Last type record waiting to be assigned
	uint32 LastTypeRecord = UINT32_MAX;
	
	// Remove any record ordering
	Block->elements.Empty();
	
	for (uint32_t i = 0; i < NumSourceRecords; i++)
	{
		// Copy due to TArray address check
		LLVMRecord Record = Block->records[i];
		Record.abbreviation.type = LLVMRecordAbbreviationType::None;
		
		// Special records
		switch (Record.id)
		{
		default:
			break;
		case CanonicalGenericHeaderRecordId:
			Indexing::HandleRecord(Context, Record);
			continue;
		case static_cast<uint32>(LLVMConstantRecord::SetType):
			LastTypeRecord = i;
			continue;
		}
		
		// Materialize all the references in-place
		EMaterializationResult Result = MaterializeConstantReferences(Context, Record, false);
		
		// Has pending type?
		if (LastTypeRecord != UINT32_MAX)
		{
			LLVMRecord TypeRecord = Block->records[LastTypeRecord];
			TypeRecord.abbreviation.type = LLVMRecordAbbreviationType::None;
			
			// TODO: This is a mess!
			Context.ValueTable.LastCanonicalType = UINT32_MAX;
			
			// Materialize the type
			uint32 RecordOffset = 0;
			Materialize::TypeHandler(
				Context, TypeRecord, RecordOffset,
				[&](uint32 CanonicalIndex)
				{
					return MaterializeType(Context, CanonicalIndex);
				}
			);
			
			Context.ValueTable.EmitterBlock->AddRecord(TypeRecord);
			LastTypeRecord = UINT32_MAX;
		}
		
		// Allocate canonical value
		uint32 Id = Context.ValueTable.ValueHeads.LinearCanonicalAllocator++;
		Record.result = Id;
		Record.userRecord = true;
		
		// Allocate LLVM value
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			Record.sourceAnchor = Context.ValueTable.ValueHeads.DematerializedValueAllocator++;
		}
	
		Context.ValueTable.EmitterBlock->AddRecord(Record);
	}
	
	// Set limit
	Context.ValueTable.ValueHeads.MaxDematerializedValueAllocator = Context.ValueTable.ValueHeads.DematerializedValueAllocator;
}

void FShaderRuntimeMaterializerDXIL::MaterializeMetadataTableReferences(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
{
	// Special block, kinds are handled separately
	if (!Block->records.IsEmpty() && Block->records[0].id == CanonicalKindHeaderRecordId)
	{
		MaterializeMetaKindTableReferences(Context, RootBlock, Block);
		return;
	}
	
	// Number of inlined records
	uint32 NumSourceRecords = Block->records.Num();
	
	// Last name record waiting to be assigned
	uint32 LastNameRecord = UINT32_MAX;
	
	// Remove any record ordering
	Block->elements.Empty();
	
	for (uint32_t i = 0; i < NumSourceRecords; i++)
	{
		// Copy due to TArray address check
		LLVMRecord Record = Block->records[i];
		Record.abbreviation.type = LLVMRecordAbbreviationType::None;
		
		// Special records
		switch (Record.id)
		{
		default:
			break;
		case CanonicalGenericHeaderRecordId:
			Indexing::HandleRecord(Context, Record);
			continue;
		case static_cast<uint32>(LLVMMetadataRecord::Name):
			LastNameRecord = i;
			continue;
		}
		
		// Materialize all the references in-place
		EMaterializationResult Result = MaterializeMetadataReferences(Context, Record, false);
		
		// Has pending name?
		if (LastNameRecord != UINT32_MAX)
		{
			LLVMRecord NameRecord = Block->records[LastNameRecord];
			NameRecord.abbreviation.type = LLVMRecordAbbreviationType::None;
			
			// Canonicalized?
			if (NameRecord.opCount == 1)
			{
				// Fill name record
				LLVMCanonicalSymbol& Symbol = Context.Table->CanonicalSymbols.Records[NameRecord.ops[0]];
				NameRecord.opCount = Symbol.Name.Len();
				NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(NameRecord.opCount);
				AnsiToRecord(NameRecord, 0, Symbol.Name);
			}
			else
			{
				// Remove terminator
				NameRecord.opCount--;
			}

			Context.MetaTable.EmitterBlock->AddRecord(NameRecord);
			LastNameRecord = UINT32_MAX;
		}
		
		// Allocate canonical value
		uint32 Id = Context.MetaTable.ValueHeads.LinearCanonicalAllocator++;
		Record.result = Id;
		Record.userRecord = true;
		
		// Allocate LLVM value
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			Record.sourceAnchor = Context.MetaTable.ValueHeads.DematerializedValueAllocator++;
		}
	
		Context.MetaTable.EmitterBlock->AddRecord(Record);
	}
	
	// Set limit
	Context.MetaTable.ValueHeads.MaxDematerializedValueAllocator = Context.MetaTable.ValueHeads.DematerializedValueAllocator;
}

void FShaderRuntimeMaterializerDXIL::MaterializeMetaKindTableReferences(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
{
	// Number of inlined records
	uint32 NumSourceRecords = Block->records.Num();
	
	// Remove any record ordering
	Block->elements.Empty();
	
	for (uint32_t i = 0; i < NumSourceRecords; i++)
	{
		// Copy due to TArray address check
		LLVMRecord Record = Block->records[i];
		Record.abbreviation.type = LLVMRecordAbbreviationType::None;
		
		// Special records
		switch (Record.id)
		{
		default:
			break;
		case CanonicalKindHeaderRecordId:
			Context.KindTable.ValueHeads.CanonicalBias = Record.ops[0];
			continue;
		case CanonicalKindListRecordId:
			{
				if (Record.opCount == 1)
				{
					const LLVMDecodedCanonicalSymbolRecord& ListSymbol = Context.Table->DecodedSymbols.Records[Record.ops[0]];
					MaterializeKindList(Context, Context.Table->DecodedSymbols.Names.GetData() + ListSymbol.NameOffset, ListSymbol.NameLength);
				}
				else
				{
					const FAnsiString InlineList = RecordToAnsi(Record, 0);
					MaterializeKindList(Context, *InlineList, InlineList.Len());
				}
				continue;
			}
		}
		
		// Allocate canonical value
		uint32 Id = Context.KindTable.ValueHeads.LinearCanonicalAllocator++;
		Record.result = Id;
		Record.userRecord = true;
		
		// Allocate LLVM value
		Record.sourceAnchor = Context.KindTable.ValueHeads.DematerializedValueAllocator++;
	
		Context.KindTable.EmitterBlock->AddRecord(Record);
	}
	
	// Set limit
	Context.KindTable.ValueHeads.MaxDematerializedValueAllocator = Context.KindTable.ValueHeads.DematerializedValueAllocator;
}

void FShaderRuntimeMaterializerDXIL::MaterializeAttachmentTableReferences(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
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
			// Kind
			if (Indexing::IsCanonical(Context.KindTable, Record.ops[i + 0]))
			{
				uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Context.KindTable, Record.ops[i + 0]);
				uint32 KindIndex = MaterializeKind(Context, CanonicalIndex);
				
				// Canonical kind
				Record.ops[i + 0] = KindIndex;
			}
			else
			{
				// Stitching handles this
				Record.ops[i + 0] |= ValueRecordNonCanonicalBit;
			}
			
			// Node
			if (Indexing::IsCanonical(Context.MetaTable, Record.ops[i + 1]))
			{
				uint32 CanonicalIndex = Indexing::GetCanonicalIndex(Context.MetaTable, Record.ops[i + 1]);
				uint32 NodeIndex = MaterializeMetadata(Context, CanonicalIndex);

				// Canonical node
				Record.ops[i + 1] = NodeIndex;
			}
			else
			{
				// Stitching handles this
				Record.ops[i + 1] |= ValueRecordNonCanonicalBit;
			}
		}
	}
}

FAnsiString FShaderRuntimeMaterializerDXIL::RecordToAnsi(const LLVMRecord& Record, uint32 OpOffset)
{
	FAnsiString Name{};
		
	for (uint32 opIndex = OpOffset; opIndex < Record.opCount; opIndex++)
	{
		Name.AppendChar(Record.ops[opIndex]);
	}
	
	return Name;
}

void FShaderRuntimeMaterializerDXIL::AnsiToRecord(LLVMRecord& Record, uint32 OpOffset, const FAnsiString& Ansi)
{
	for (int32_t i = 0; i < Ansi.Len(); i++)
	{
		Record.ops[i + OpOffset] = Ansi[i];
	}
}

void FShaderRuntimeMaterializerDXIL::MaterializeSymbolTableBlock(FModuleMaterializationContext& Context, LLVMBlock* RootBlock, LLVMBlock* Block)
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
				// Canonicalized?
				if (Record.opCount == 2)
				{
					// TODO: Patch value indices!
					uint32 ValueIndex = Record.ops[0];

					// Fill symtab record
					LLVMCanonicalSymbol& Symbol = Context.Table->CanonicalSymbols.Records[Record.ops[1]];
					Record.opCount = 1 + Symbol.Name.Len();
					Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(Record.opCount);
					Record.ops[0] = ValueIndex;
					AnsiToRecord(Record, 1, Symbol.Name);
				}
				else
				{
					// Remove terminator
					Record.opCount--;
				}
				break;
			}
		}
	}
}

void FShaderRuntimeMaterializerDXIL::StitchFunctionTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
	// Function locals restart at the module value count
	const uint32 AnchorBase = Context.ValueTable.ValueHeads.LinearValueAllocator;

	// The exact layout gets the operand classification as it is stitched
	FPermuteSidecar* Sidecar = Context.Sidecar;
	if (Sidecar)
	{
		if (Sidecar->BodyStart.Num() == 0)
		{
			Sidecar->ConstantEnd = AnchorBase;
		}

		Sidecar->BodyStart.Add(Sidecar->InstructionCount);
	}

	// Parameters take the first values of the body
	const int32 BodyIndex = Context.StitchedFunctionBodies++;
	for (uint32 i = 0; i < Context.FunctionBodyParameterCounts[BodyIndex]; i++)
	{
		Context.ValueTable.ValueRemap[Context.FunctionBodyParameterBases[BodyIndex] + i] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
	}

	// Parameters sit below the instruction base, the permutation renumbers them like every other value ahead of the body
	Context.SidecarInstructionBase = Context.ValueTable.ValueHeads.LinearValueAllocator;

	// Stitch nested blocks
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
				StitchAttachmentTable(Context, ChildBlock);
				break;
			}
		}
	}
	
	for (int32 RecordIndex = 0; RecordIndex < Block->records.Num(); RecordIndex++)
	{
		LLVMRecord& Record = Block->records[RecordIndex];
		Context.SidecarInstruction = INDEX_NONE;
		Context.SidecarCurrent = nullptr;
		if (Sidecar && !Record.Is(LLVMFunctionRecord::DeclareBlocks))
		{
			Context.SidecarInstruction = Sidecar->InstructionCount++;
			FPermuteInstruction Instruction;
			Instruction.OperandOffset = Sidecar->OperandCount;
			Instruction.OperandCount = Record.opCount;
			Instruction.Id = Record.id;
			Instruction.bWideOps = Record.opCount > static_cast<uint32>(GPermuteMaskOps);
			Sidecar->Instructions[Context.SidecarInstruction] = Instruction;
			Sidecar->OperandCount += Record.opCount;
			Context.SidecarCurrent = &Sidecar->Instructions[Context.SidecarInstruction];
		}

		EMaterializationResult Result = Table::FunctionRecord(
			static_cast<LLVMFunctionRecord>(Record.id),
			Record,
			[&](uint32& RecordOffset)
			{
				Stitch::TypeHandler(Context, Record, RecordOffset);
			},
			[&](uint32& RecordOffset, bool bWithValueSemantics)
			{
				// Different records have slightly different sign handling
				switch (static_cast<LLVMFunctionRecord>(Record.id))
				{
					case LLVMFunctionRecord::InstPhi:
					{
						Stitch::SignedValueHandler(
							Context, Record, RecordOffset, 
							Context.ValueTable.ValueHeads.LinearValueAllocator, 
							Record.sourceAnchor
						);
						break;
					}
					default:
					{
						Stitch::RelativeValueHandler(
							Context, Record, RecordOffset, 
							Context.ValueTable.ValueHeads.LinearValueAllocator, 
							Record.sourceAnchor,
							bWithValueSemantics
						);
						break;
					}
				}
			},
			[&](uint32& RecordOffset)
			{
				Stitch::AbsoluteValueHandler(
					Context, Record, RecordOffset, 
					Context.ValueTable.ValueHeads.LinearValueAllocator, 
					Record.sourceAnchor
				);
			}
		);
		
		// Allocate value
		const bool bValue = EnumHasAnyFlags(Result, EMaterializationResult::Value) || Record.hasValue;
		if (Context.SidecarInstruction != INDEX_NONE)
		{
			Sidecar->Instructions[Context.SidecarInstruction].bHasValue = bValue;
		}

		if (bValue)
		{
			Context.ValueTable.ValueRemap[Record.sourceAnchor] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
		}
	}

	Context.SidecarInstruction = INDEX_NONE;
	Context.SidecarCurrent = nullptr;
	
	// Resolve pending relative operands
	for (FMaterializationUnresolvedOperand& UnresolvedOperand : Context.ValueTable.UnresolvedOperands)
	{
		if (UnresolvedOperand.bIsSigned)
		{
			Stitch::Resolve::SignedValueHandler(Context, UnresolvedOperand);
		}
		else
		{
			Stitch::Resolve::RelativeValueHandler(Context, UnresolvedOperand);
		}
	}
	
	// Resolve pending absolute operands
	for (FMaterializationUnresolvedOperand& UnresolvedOperand : Context.ValueTable.UnresolvedAbsoluteOperands)
	{
		Stitch::Resolve::AbsoluteValueHandler(Context, UnresolvedOperand);
	}
	
	// Local symbols name values of this body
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
				Record.ops[0] = Context.ValueTable.ValueRemap[Record.Op32(0)];
			}
		}

		if (!IsShaderRuntimeBitExactEnabled())
		{
			InflateAbbreviations(ChildBlock);
		}
	}

	// Cleanup
	Context.ValueTable.UnresolvedOperands.Reset();
	Context.ValueTable.UnresolvedAbsoluteOperands.Reset();
	Context.ValueTable.ValueHeads.LinearValueAllocator = AnchorBase;
	
	// Make sure that existing literal and fixed abbreviation operands can accomodate
	if (!IsShaderRuntimeBitExactEnabled())
	{
		InflateAbbreviations(Block);
	}
}

void FShaderRuntimeMaterializerDXIL::StitchAttachmentTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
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
			// Kinds do not follow value indexing, they instead hardcode indices within the record
			
			uint32 KindOffset = i + 0;
			Stitch::KindHandler(Context, Record, KindOffset);
			
			uint32 RecordOffset = i + 1;
			Stitch::MetadataHandler(Context, Record, RecordOffset);
		}
	}
}

void FShaderRuntimeMaterializerDXIL::StitchTypeTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
	for (const LLVMBlockElement& Element : Block->elements)
	{
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			continue;
		}
		
		LLVMRecord& Record = Block->records[Element.id];
		
		// Stitch references
		EMaterializationResult Result = Table::TypeRecord(
			static_cast<LLVMTypeRecord>(Record.id),
			Record.opCount,
			[&](uint32 RecordOffset)
			{
				Stitch::TypeHandler(Context, Record, RecordOffset);
			},
			Table::NoHandler
		);
		
		// Value allocation
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			// While we share the final value head, the remapped bucket is different
			if (Record.userRecord)
			{
				Context.TypeTable.ValueRemap[Record.sourceAnchor] = Context.TypeTable.ValueHeads.LinearValueAllocator++;
			}
			else
			{
				Context.TypeTable.CanonicalRemap[Record.result] = Context.TypeTable.ValueHeads.LinearValueAllocator++;
			}
		}
	}
}

void FShaderRuntimeMaterializerDXIL::StitchConstantTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
	for (const LLVMBlockElement& Element : Block->elements)
	{
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			continue;
		}
		
		LLVMRecord& Record = Block->records[Element.id];
		
		// Stitch references
		EMaterializationResult Result = Table::ConstantRecord(
			static_cast<LLVMConstantRecord>(Record.id),
			Record.opCount,
			[&](uint32 RecordOffset)
			{
				if (Record.ops[RecordOffset] & ValueRecordNonCanonicalBit)
				{
					uint32 ValueIndex = Context.ValueTable.ValueRemap[Record.ops[RecordOffset] & ~ValueRecordNonCanonicalBit];
					Record.ops[RecordOffset] = ValueIndex;
				}
				else
				{
					Stitch::Resolve::CanonicalAbsoluteValueHandler(Context, Record, RecordOffset);
				}
			},
			[&](uint32 RecordOffset)
			{
				Stitch::TypeHandler(Context, Record, RecordOffset);
			},
			Table::NoHandler
		);
		
		// Value allocation
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			// While we share the final value head, the remapped bucket is different
			if (Record.userRecord)
			{
				Context.ValueTable.ValueRemap[Record.sourceAnchor] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
			}
			else
			{
				Context.ValueTable.CanonicalRemap[Record.result] = Context.ValueTable.ValueHeads.LinearValueAllocator++;
			}
		}
	}
}

void FShaderRuntimeMaterializerDXIL::StitchMetadataTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
	// Special block, kinds are handled separately
	StitchMetaKindTable(Context, Block);
	
	for (const LLVMBlockElement& Element : Block->elements)
	{
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			continue;
		}
		
		LLVMRecord& Record = Block->records[Element.id];
		
		// Nothing to stitch
		if (Record.Is(LLVMMetadataRecord::Kind))
		{
			continue;
		}
		
		// Stitch references
		EMaterializationResult Result = Table::MetadataRecord(
			static_cast<LLVMMetadataRecord>(Record.id),
			Record.opCount,
			[&](uint32 OpIndex, bool bNullable = true)
			{
				// Nullable is just +1
				if (bNullable)
				{
					if (Record.Op32(OpIndex))
					{
						uint32 Value = Record.Op32(OpIndex) - 1;
						
						// If a self reference, write the current value allocator (+1 due to nullability)
						if (Value == MetadataRecordSelfReference - 1)
						{
							Record.ops[OpIndex] = Context.MetaTable.ValueHeads.LinearValueAllocator + 1;
							return;
						}
						
						// Otherwise, remap
						if (Value & ValueRecordNonCanonicalBit)
						{
							Record.ops[OpIndex] = Context.MetaTable.ValueRemap[Value & ~ValueRecordNonCanonicalBit] + 1;
						}
						else
						{
							Record.ops[OpIndex] = Context.MetaTable.CanonicalRemap[Value] + 1;
						}
					}
				}
				else
				{
					uint32 Value = Record.Op32(OpIndex);
						
					if (Value & ValueRecordNonCanonicalBit)
					{
						Record.ops[OpIndex] = Context.MetaTable.ValueRemap[Value & ~ValueRecordNonCanonicalBit];
					}
					else
					{
						Record.ops[OpIndex] = Context.MetaTable.CanonicalRemap[Value];
					}
				}
			},
			[&](uint32 OpIndex)
			{
				uint32 Value = Record.Op32(OpIndex);
					
				if (Value & ValueRecordNonCanonicalBit)
				{
					Record.ops[OpIndex] = Context.TypeTable.ValueRemap[Value & ~ValueRecordNonCanonicalBit];
				}
				else
				{
					Record.ops[OpIndex] = Context.TypeTable.CanonicalRemap[Value];
				}
			},
			[&](uint32 OpIndex)
			{
				uint32 Value = Record.Op32(OpIndex);
					
				if (Value & ValueRecordNonCanonicalBit)
				{
					Record.ops[OpIndex] = Context.ValueTable.ValueRemap[Value & ~ValueRecordNonCanonicalBit];
				}
				else
				{
					Record.ops[OpIndex] = Context.ValueTable.CanonicalRemap[Value];
				}
			},
				Table::NoHandler
		);
		
		// Value allocation
		if (EnumHasAnyFlags(Result, EMaterializationResult::Value))
		{
			// While we share the final value head, the remapped bucket is different
			if (Record.userRecord)
			{
				Context.MetaTable.ValueRemap[Record.sourceAnchor] = Context.MetaTable.ValueHeads.LinearValueAllocator++;
			}
			else
			{
				Context.MetaTable.CanonicalRemap[Record.result] = Context.MetaTable.ValueHeads.LinearValueAllocator++;
			}
		}
	}
}

void FShaderRuntimeMaterializerDXIL::StitchMetaKindTable(FModuleMaterializationContext& Context, LLVMBlock* Block)
{
	for (const LLVMBlockElement& Element : Block->elements)
	{
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			continue;
		}
		
		LLVMRecord& Record = Block->records[Element.id];
		
		if (!Record.Is(LLVMMetadataRecord::Kind))
		{
			continue;
		}
		
		// Replace index
		Record.ops[0] = Context.KindTable.ValueHeads.LinearValueAllocator;
		
		// While we share the final value head, the remapped bucket is different
		if (Record.userRecord)
		{
			Context.KindTable.ValueRemap[Record.sourceAnchor] = Context.KindTable.ValueHeads.LinearValueAllocator++;
		}
		else
		{
			Context.KindTable.CanonicalRemap[Record.result] = Context.KindTable.ValueHeads.LinearValueAllocator++;
		}
	}
}

void FShaderRuntimeMaterializerDXIL::GetSymbolIdentityHash(FCanonicalTable* Table, const LLVMCanonicalSymbol& Record, FStructuralIdentityHash& StructuralHash)
{
	StructuralHash.Blob(*Record.Name, Record.Name.Len());
}

EMaterializationResult FShaderRuntimeMaterializerDXIL::MaterializeTypeReferences(FModuleMaterializationContext& Context, LLVMRecord& Record, bool bInCanonicalSpace)
{
	EMaterializationResult Result = Table::TypeRecord(
		static_cast<LLVMTypeRecord>(Record.id),
		Record.opCount,
		[&](uint32 OpIndex)
		{
			uint32 Ref = Record.Op32(OpIndex);
				
			// If canonical, pull it in
			if (bInCanonicalSpace || Indexing::IsCanonical(Context.TypeTable, Ref))
			{
				uint32 CanonicalIndex = bInCanonicalSpace ? Ref : Indexing::GetCanonicalIndex(Context.TypeTable, Ref);
				uint32 Absolute = MaterializeType(Context, CanonicalIndex);
				Record.ops[OpIndex] = Absolute;
			}
			else
			{
				// Reference is in demat space, stitching handles this
				Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
			}
		},
		Table::NoHandler
	);
	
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
		{
			uint32 Index = Record.Op32(1);
				
			// Handle runtime indexing
			if (Index & ValueRecordNonCanonicalBit)
			{
				Index = Context.TypeTable.InlineToLocalIds[Index & ~ValueRecordNonCanonicalBit];
			}
			
			bool bHasCarry = Context.TypeTable.TypeValueCarryMask[Index];
			Context.TypeTable.TypeValueCarryMask.Add(bHasCarry);
			break;
		}
	}

	// Function types list the vararg flag and return type before the parameters
	if (Context.TypeTable.TypeParameterCounts.Num() < Context.TypeTable.TypeValueCarryMask.Num())
	{
		Context.TypeTable.TypeParameterCounts.Add(Record.Is(LLVMTypeRecord::Function) ? Record.opCount - 2 : 0);
	}
	
	return Result;
}

EMaterializationResult FShaderRuntimeMaterializerDXIL::MaterializeConstantReferences(FModuleMaterializationContext& Context, LLVMRecord& Record, bool bInCanonicalSpace)
{
	EMaterializationResult Result = Table::ConstantRecord(
		static_cast<LLVMConstantRecord>(Record.id),
		Record.opCount,
		[&](uint32 OpIndex)
		{
			uint32 Ref = Record.Op32(OpIndex);
				
			// If canonical, pull it in
			if (bInCanonicalSpace || Indexing::IsCanonical(Context.ValueTable, Ref))
			{
				uint32 CanonicalIndex = bInCanonicalSpace ? Ref : Indexing::GetCanonicalIndex(Context.ValueTable, Ref);
				uint32 Absolute = MaterializeConstant(Context, CanonicalIndex);
				Record.ops[OpIndex] = Absolute;
			}
			else
			{
				// Reference is in demat space, stitching handles this
				Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
			}
		},
		[&](uint32 OpIndex)
		{
			uint32 Ref = Record.Op32(OpIndex);
				
			// If canonical, pull it in
			if (bInCanonicalSpace || Indexing::IsCanonical(Context.TypeTable, Ref))
			{
				uint32 CanonicalIndex = bInCanonicalSpace ? Ref : Indexing::GetCanonicalIndex(Context.TypeTable, Ref);
				uint32 Absolute = MaterializeType(Context, CanonicalIndex);
				Record.ops[OpIndex] = Absolute;
			}
			else
			{
				// Reference is in demat space, stitching handles this
				Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
			}
		},
		Table::NoHandler
	);
	
	return Result;
}

EMaterializationResult FShaderRuntimeMaterializerDXIL::MaterializeMetadataReferences(FModuleMaterializationContext& Context, LLVMRecord& Record, bool bInCanonicalSpace)
{
	EMaterializationResult Result = Table::MetadataRecord(
		static_cast<LLVMMetadataRecord>(Record.id),
		Record.opCount,
		[&](uint32 OpIndex, bool bNullable = true)
		{
			if (bNullable)
			{
				if (Record.Op32(OpIndex))
				{
					uint32 Value = Record.Op32(OpIndex) - 1;
					
					// Ignore self references
					if (Value == MetadataRecordSelfReference - 1)
					{
						return;
					}
					
					// If canonical, pull it in
					if (bInCanonicalSpace || Indexing::IsCanonical(Context.MetaTable, Value))
					{
						uint32 CanonicalIndex = bInCanonicalSpace ? Value : Indexing::GetCanonicalIndex(Context.MetaTable, Value);
						uint32 Absolute = MaterializeMetadata(Context, CanonicalIndex);
						Record.ops[OpIndex] = Absolute + 1;
					}
					else
					{
						// Reference is in demat space, stitching handles this
						Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
					}
				}
			}
			else
			{
				uint32 Value = Record.Op32(OpIndex);
				
				// If canonical, pull it in
				if (bInCanonicalSpace || Indexing::IsCanonical(Context.MetaTable, Value))
				{
					uint32 CanonicalIndex = bInCanonicalSpace ? Value : Indexing::GetCanonicalIndex(Context.MetaTable, Value);
					uint32 Absolute = MaterializeMetadata(Context, CanonicalIndex);
					Record.ops[OpIndex] = Absolute;
				}
				else
				{
					// Reference is in demat space, stitching handles this
					Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
				}
			}
		},
		[&](uint32 OpIndex)
		{
			uint32 Ref = Record.Op32(OpIndex);
							
			// If canonical, pull it in
			if (bInCanonicalSpace || Indexing::IsCanonical(Context.TypeTable, Ref))
			{
				uint32 CanonicalIndex = bInCanonicalSpace ? Ref : Indexing::GetCanonicalIndex(Context.TypeTable, Ref);
				uint32 Absolute = MaterializeType(Context, CanonicalIndex);
				Record.ops[OpIndex] = Absolute;
			}
			else
			{
				// Reference is in demat space, stitching handles this
				Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
			}
		},
		[&](uint32 OpIndex)
		{
			uint32 Ref = Record.Op32(OpIndex);
			
			// If canonical, pull it in
			if (bInCanonicalSpace || Indexing::IsCanonical(Context.ValueTable, Ref))
			{
				uint32 CanonicalIndex = bInCanonicalSpace ? Ref : Indexing::GetCanonicalIndex(Context.ValueTable, Ref);
				uint32 Absolute = MaterializeConstant(Context, CanonicalIndex);
				Record.ops[OpIndex] = Absolute;
			}
			else
			{
				// Reference is in demat space, stitching handles this
				Record.ops[OpIndex] |= ValueRecordNonCanonicalBit;
			}
		},
		Table::NoHandler
	);
	
	return Result;
}

void ResizeCanonicalTable(FMaterializationTableContext& Table, uint32 CanonicalIndex)
{
	if (static_cast<int32>(CanonicalIndex) >= Table.CanonicalToLocalIds.Num())
	{
		ResizeDefaultPOD(Table.CanonicalToLocalIds, CanonicalIndex + 1, ~0u);
	}
}

uint32_t FShaderRuntimeMaterializerDXIL::MaterializeType(FModuleMaterializationContext& Context, uint32 CanonicalIndex)
{
	// Grow on demand
	ResizeCanonicalTable(Context.TypeTable, CanonicalIndex + 1);
	
	// Already materialized?
	if (uint32 Absolute = Context.TypeTable.CanonicalToLocalIds[CanonicalIndex]; Absolute != UINT32_MAX)
	{
		return Absolute;
	}
	
	const LLVMDecodedCanonicalBucket<LLVMDecodedCanonicalNamedRecord>& DecodedBucket = Context.Table->DecodedType;
	check(DecodedBucket.Records.Num() == Context.Table->CanonicalType.Records.Num());

	const LLVMDecodedCanonicalNamedRecord& CanonicalRecord = DecodedBucket.Records[CanonicalIndex];
	const uint64_t* CanonicalOperands = DecodedBucket.Operands.GetData() + CanonicalRecord.OperandOffset;
	
	// Create record
	LLVMRecord Record;
	Record.id = CanonicalRecord.Id;
	Record.opCount = CanonicalRecord.OperandCount;
	Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.OperandCount);
	FMemory::Memcpy(Record.ops, CanonicalOperands, CanonicalRecord.OperandCount * sizeof(uint64_t));

	// Pull in implicit dependencies
	MaterializeTypeReferences(Context, Record, true);
	
	// If named, add it
	if (CanonicalRecord.NameLength > 0)
	{
		LLVMRecord NameRecord{};
		NameRecord.id = static_cast<uint32>(LLVMTypeRecord::StructName);
		NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.NameLength);
		NameRecord.opCount = CanonicalRecord.NameLength;
		WidenCanonicalName(DecodedBucket.Names.GetData() + CanonicalRecord.NameOffset, CanonicalRecord.NameLength, NameRecord.ops);
				
		Context.TypeTable.EmitterBlock->AddRecord(NameRecord);
	}
	
	// Allocate canonical index
	uint32 Id = Context.TypeTable.ValueHeads.LinearCanonicalAllocator++;
	Record.result = Id;

	// Add it
	Context.TypeTable.EmitterBlock->AddRecord(Record);
	Context.TypeTable.CanonicalToLocalIds[CanonicalIndex] = Id;
	return Id;
}

uint32_t FShaderRuntimeMaterializerDXIL::MaterializeConstant(FModuleMaterializationContext& Context, uint32 CanonicalIndex)
{
	// Grow on demand
	ResizeCanonicalTable(Context.ValueTable, CanonicalIndex + 1);
	
	// Already materialized?
	if (uint32 Absolute = Context.ValueTable.CanonicalToLocalIds[CanonicalIndex]; Absolute != UINT32_MAX)
	{
		return Absolute;
	}

	const LLVMDecodedCanonicalBucket<LLVMDecodedCanonicalConstantRecord>& DecodedBucket = Context.Table->DecodedConstant;
	check(DecodedBucket.Records.Num() == Context.Table->CanonicalConstant.Records.Num());

	const LLVMDecodedCanonicalConstantRecord& CanonicalRecord = DecodedBucket.Records[CanonicalIndex];
	const uint64_t* CanonicalOperands = DecodedBucket.Operands.GetData() + CanonicalRecord.OperandOffset;
	
	// Pull in type dependency
	uint32 AbsoluteTypeIndex = MaterializeType(Context, CanonicalRecord.CanonicalType);
	
	// Create record
	LLVMRecord Record;
	Record.id = CanonicalRecord.Id;
	Record.opCount = CanonicalRecord.OperandCount;
	Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.OperandCount);
	FMemory::Memcpy(Record.ops, CanonicalOperands, CanonicalRecord.OperandCount * sizeof(uint64_t));
	
	// Pull in implicit dependencies
	MaterializeConstantReferences(Context, Record, true);
	
	// Lazy typing
	if (Context.ValueTable.LastCanonicalType != CanonicalRecord.CanonicalType)
	{
		LLVMRecord TypeRecord{};
		TypeRecord.id = static_cast<uint32>(LLVMConstantRecord::SetType);
		TypeRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(1);
		TypeRecord.opCount = 1;
		TypeRecord.ops[0] = AbsoluteTypeIndex;
		Context.ValueTable.EmitterBlock->AddRecord(TypeRecord);
		Context.ValueTable.LastCanonicalType = CanonicalRecord.CanonicalType;
	}
	
	// Allocate canonical index
	uint32 Id = Context.ValueTable.ValueHeads.LinearCanonicalAllocator++;
	Record.result = Id;

	// Add it
	Context.ValueTable.EmitterBlock->AddRecord(Record);
	Context.ValueTable.CanonicalToLocalIds[CanonicalIndex] = Id;
	return Id;
}

uint32_t FShaderRuntimeMaterializerDXIL::MaterializeMetadata(FModuleMaterializationContext& Context, uint32 CanonicalIndex)
{
	// Grow on demand
	ResizeCanonicalTable(Context.MetaTable, CanonicalIndex + 1);
	
	// Already materialized?
	if (uint32 KindIndex = Context.MetaTable.CanonicalToLocalIds[CanonicalIndex]; KindIndex != UINT32_MAX)
	{
		return KindIndex;
	}
	
	const LLVMDecodedCanonicalBucket<LLVMDecodedCanonicalNamedRecord>& DecodedBucket = Context.Table->DecodedMetadata;
	check(DecodedBucket.Records.Num() == Context.Table->CanonicalMetadata.Records.Num());

	const LLVMDecodedCanonicalNamedRecord& CanonicalRecord = DecodedBucket.Records[CanonicalIndex];
	const uint64_t* CanonicalOperands = DecodedBucket.Operands.GetData() + CanonicalRecord.OperandOffset;
	
	// Create record
	LLVMRecord Record;
	Record.id = CanonicalRecord.Id;
	Record.opCount = CanonicalRecord.OperandCount;
	Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.OperandCount);
	FMemory::Memcpy(Record.ops, CanonicalOperands, CanonicalRecord.OperandCount * sizeof(uint64_t));
	
	// Pull in implicit dependencies
	MaterializeMetadataReferences(Context, Record, true);
	
	// If named, add it
	if (CanonicalRecord.NameLength > 0)
	{
		LLVMRecord NameRecord{};
		NameRecord.id = static_cast<uint32>(LLVMMetadataRecord::Name);
		NameRecord.ops = Context.RecordAllocator.AllocateArray<uint64_t>(CanonicalRecord.NameLength);
		NameRecord.opCount = CanonicalRecord.NameLength;
		WidenCanonicalName(DecodedBucket.Names.GetData() + CanonicalRecord.NameOffset, CanonicalRecord.NameLength, NameRecord.ops);
				
		Context.MetaTable.EmitterBlock->AddRecord(NameRecord);
	}
	
	// Allocate canonical index
	uint32 Id = Context.MetaTable.ValueHeads.LinearCanonicalAllocator++;
	Record.result = Id;
	
	// Add it
	Context.MetaTable.EmitterBlock->AddRecord(Record);
	Context.MetaTable.CanonicalToLocalIds[CanonicalIndex] = Id;
	return Id;
}

void FShaderRuntimeMaterializerDXIL::MaterializeKindList(FModuleMaterializationContext& Context, const ANSICHAR* ListName, uint32 ListLength)
{
	uint32 Start = 0;
	for (uint32 i = 0; i <= ListLength; i++)
	{
		if (i < ListLength && ListName[i] != KindListSeparator)
		{
			continue;
		}

		LLVMCanonicalSymbol Kind{};
		Kind.Name.AppendChars(ListName + Start, i - Start);
		
		if (const uint32* KindIndex = Context.Table->CanonicalSymbols.Ids.Find(GetSymbolIdentityHash(Context.Table, Kind)))
		{
			MaterializeKind(Context, *KindIndex);
		}

		Start = i + 1;
	}
}

uint32_t FShaderRuntimeMaterializerDXIL::MaterializeKind(FModuleMaterializationContext& Context, uint32 CanonicalIndex)
{
	// Grow on demand
	ResizeCanonicalTable(Context.KindTable, CanonicalIndex + 1);
	
	// Already materialized?
	if (uint32 KindIndex = Context.KindTable.CanonicalToLocalIds[CanonicalIndex]; KindIndex != UINT32_MAX)
	{
		return KindIndex;
	}

	const LLVMDecodedCanonicalBucket<LLVMDecodedCanonicalSymbolRecord>& DecodedBucket = Context.Table->DecodedSymbols;
	check(DecodedBucket.Records.Num() == Context.Table->CanonicalSymbols.Records.Num());

	const LLVMDecodedCanonicalSymbolRecord& CanonicalRecord = DecodedBucket.Records[CanonicalIndex];
	const ANSICHAR* CanonicalName = DecodedBucket.Names.GetData() + CanonicalRecord.NameOffset;
	
	// Create record
	LLVMRecord Record;
	Record.id = static_cast<uint32_t>(LLVMMetadataRecord::Kind);
	Record.opCount = CanonicalRecord.NameLength + 1;
	Record.ops = Context.RecordAllocator.AllocateArray<uint64_t>(Record.opCount);
	
	// Allocate canonical index
	uint32 Id = Context.KindTable.ValueHeads.LinearCanonicalAllocator++;
	Record.result = Id;
	Record.ops[0] = Id;
	WidenCanonicalName(CanonicalName, CanonicalRecord.NameLength, Record.ops + 1);
	
	// Add it
	Context.KindTable.EmitterBlock->AddRecord(Record);
	Context.KindTable.CanonicalToLocalIds[CanonicalIndex] = Id;
	return Id;
}
