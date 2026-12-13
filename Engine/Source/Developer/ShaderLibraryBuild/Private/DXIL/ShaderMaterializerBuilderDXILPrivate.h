// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "D3D/ShaderRuntimeMaterializerDXIL.h"
#include "HAL/CriticalSection.h"
#include "ShaderLibrary/DXIL/ShaderMaterializerBuilderDXIL.h"

struct FDematerializationTableContext;
struct FLLVMClusterCensus;
struct FModuleDematerializationContext;

/**
 * The DXIL materializer builder. It reads and fills the canonical tables of the runtime materializer through the
 * runtime's exported members, and keeps the build-only shape census per table itself.
 */
class FShaderMaterializerBuilderDXIL final : public IShaderMaterializerBuilderDXIL
{
public:
	explicit FShaderMaterializerBuilderDXIL(FShaderRuntimeMaterializerDXIL& InRuntime);
	virtual ~FShaderMaterializerBuilderDXIL() override;

	virtual bool Dematerialize(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) override;
	virtual bool PrecomputeContainerHash(TArrayView<uint8> ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info) override;
	virtual bool SurveyShapes(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* CommittedTable, FShaderRuntimeCanonicalTable* WorkerTable, const FShaderRuntimeMaterializationInfo& Info) override;
	virtual bool HasShapeTable(FShaderRuntimeCanonicalTable* Table) override;
	virtual bool Cluster(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) override;
	virtual void Merge(FShaderRuntimeCanonicalTable* Dest, TConstArrayView<FShaderRuntimeCanonicalTable*> Tables) override;
	virtual void Prune(FShaderRuntimeCanonicalTable* Dest, FShaderRuntimeCanonicalTable* Source) override;
	virtual void Commit(FShaderRuntimeCanonicalTable* Table) override;
	virtual void BuildDematerializationTree(FShaderRuntimeCanonicalTable* Table) override;
	virtual void Discard(FShaderRuntimeCanonicalTable* Table) override;

private:
	using FCanonicalTable = FShaderRuntimeMaterializerDXIL::FCanonicalTable;
	using FStructuralIdentityHash = FShaderRuntimeMaterializerDXIL::FStructuralIdentityHash;
	using LLVMIntermediateRecord = FShaderRuntimeMaterializerDXIL::LLVMIntermediateRecord;
	using LLVMCanonicalizedHitRecord = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedHitRecord;
	using LLVMCanonicalizedRecord = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedRecord;
	using LLVMCanonicalizedTypeRecord = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedTypeRecord;
	using LLVMCanonicalizedConstantRecord = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedConstantRecord;
	using LLVMCanonicalizedMetadataRecord = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedMetadataRecord;
	using LLVMCanonicalSymbol = FShaderRuntimeMaterializerDXIL::LLVMCanonicalSymbol;

	template<typename T>
	using LLVMCanonicalizedBucket = FShaderRuntimeMaterializerDXIL::LLVMCanonicalizedBucket<T>;

	/** Standardized canonical de-materialization */
	template<typename T>
	void DematerializeCanonicalTableBlock(
		FModuleDematerializationContext& Context,
		FDematerializationTableContext& TableContext,
		LLVMCanonicalizedBucket<T>& Bucket,
		LLVMBlock* Block,
		auto&& CanonicalizeFunctor,
		auto&& InlineStitchFunctor,
		auto&& Allocate
	);

	/** Shared body of dematerialization and shape surveying */
	bool DematerializeModule(const TConstArrayView<uint8>& ShaderCode, FCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out, FLLVMClusterCensus* SurveyCensus);

	/** Census of a table, null if the table has not been surveyed or merged from a surveyed table */
	FLLVMClusterCensus* FindCensus(const FCanonicalTable* Table);

	/** Census of a table, created on first use */
	FLLVMClusterCensus& FindOrAddCensus(const FCanonicalTable* Table);

	/** Function record */
	void DematerializeModuleFunctionRecord(FModuleDematerializationContext& Context, LLVMRecord& Record);

	/** Dematerialization */
	void DematerializeFunctionTableReferences(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeFunctionConstants(FModuleDematerializationContext& Context, LLVMBlock& Root);
	void DematerializeAttachmentTableReferences(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeMetaKindTypeTable(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeSymbolTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeTypeTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeConstantTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block);
	void DematerializeMetaTableBlock(FModuleDematerializationContext& Context, LLVMBlock* Block);

	/** Check if a hash should be canonicalized or not */
	template<typename T>
	bool ShouldCanonicalize(FModuleDematerializationContext& Context, LLVMCanonicalizedBucket<T>& Bucket, const FStructuralIdentityHash& Hash);

	/** Canonicalize a symbol */
	int32 CanonicalizeSymbol(FModuleDematerializationContext& Context, const FAnsiString& Symbol);

	/** Create a name record, attempt canonicalization */
	template<typename T>
	void CreateCanonicalizedNameRecord(FModuleDematerializationContext& Context, LLVMBlock* Block, T id, const FAnsiString& Name);

	/** Terminate a symbolic record */
	void TerminateInlineSymbol(FModuleDematerializationContext& Context, LLVMRecord& Record);

	/** Get an opaque identity hash */
	void GetIdentityHash(FCanonicalTable* Table, LLVMReservedBlock Block, const LLVMCanonicalizedRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex);

	/** Typed (hierarchical) identity hashing */
	void GetTypeIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedTypeRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex);
	void GetConstantIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedConstantRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex);
	void GetMetadataIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedMetadataRecord& Record, FStructuralIdentityHash& StructuralHash, uint32 MemoizationCanonicalIndex);
	void GetFunctionIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedRecord& Record, FStructuralIdentityHash& StructuralHash);

	template<typename T>
	void ToIdentity(FModuleDematerializationContext& Context, T& Canonical);

	FStructuralIdentityHash GetIdentityHash(FCanonicalTable* Table, LLVMReservedBlock Block, const LLVMCanonicalizedRecord& Record, uint32 MemoizationCanonicalIndex)
	{
		FStructuralIdentityHash Hash;
		GetIdentityHash(Table, Block, Record, Hash, MemoizationCanonicalIndex);
		return Hash.Finalize();
	}

	FStructuralIdentityHash GetTypeIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedTypeRecord& Record, uint32 MemoizationCanonicalIndex)
	{
		FStructuralIdentityHash Hash;
		GetTypeIdentityHash(Table, Record, Hash, MemoizationCanonicalIndex);
		return Hash.Finalize();
	}

	FStructuralIdentityHash GetConstantIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedConstantRecord& Record, uint32 MemoizationCanonicalIndex)
	{
		FStructuralIdentityHash Hash;
		GetConstantIdentityHash(Table, Record, Hash, MemoizationCanonicalIndex);
		return Hash.Finalize();
	}

	FStructuralIdentityHash GetMetadataIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedMetadataRecord& Record, uint32 MemoizationCanonicalIndex)
	{
		FStructuralIdentityHash Hash;
		GetMetadataIdentityHash(Table, Record, Hash, MemoizationCanonicalIndex);
		return Hash.Finalize();
	}

	FStructuralIdentityHash GetFunctionIdentityHash(FCanonicalTable* Table, const LLVMCanonicalizedRecord& Record)
	{
		FStructuralIdentityHash Hash;
		GetFunctionIdentityHash(Table, Record, Hash);
		return Hash.Finalize();
	}

	/** Symbols hash identically in the runtime, which looks kind lists up through the same hash */
	FStructuralIdentityHash GetSymbolIdentityHash(FCanonicalTable* Table, const LLVMCanonicalSymbol& Record)
	{
		return FShaderRuntimeMaterializerDXIL::GetSymbolIdentityHash(Table, Record);
	}

	FAnsiString RecordToAnsi(const LLVMRecord& Record, uint32 OpOffset)
	{
		return FShaderRuntimeMaterializerDXIL::RecordToAnsi(Record, OpOffset);
	}

	void AnsiToRecord(LLVMRecord& Record, uint32 OpOffset, const FAnsiString& Ansi)
	{
		FShaderRuntimeMaterializerDXIL::AnsiToRecord(Record, OpOffset, Ansi);
	}

	/** Merge a canonical table */
	void Merge(FCanonicalTable* Dest, FCanonicalTable* Source);

	/** Canonical identity merging */
	uint32 MergeTypeIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedTypeRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits);
	uint32 MergeConstantIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedConstantRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits);
	uint32 MergeMetadataIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedMetadataRecord& SourceRecord, uint32 MemoizationCanonicalIndex, bool bRegisterHits);
	uint32 MergeModuleFunctionIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalizedRecord& SourceRecord, bool bRegisterHits);
	uint32 MergeSymbolIdentity(FCanonicalTable* Dest, FCanonicalTable* Source, const LLVMCanonicalSymbol& SourceRecord, bool bRegisterHits);

	/** Runtime materializer the tables belong to */
	FShaderRuntimeMaterializerDXIL& Runtime;

	/** Guards Censuses, survey workers add theirs in parallel */
	FCriticalSection CensusLock;

	/** Shape census per canonical table, gathered by surveys and merges, dropped when its table is sealed or discarded */
	TMap<const FCanonicalTable*, TUniquePtr<FLLVMClusterCensus>> Censuses;
};
