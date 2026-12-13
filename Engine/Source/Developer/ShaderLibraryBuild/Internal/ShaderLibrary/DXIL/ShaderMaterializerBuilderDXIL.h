// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IShaderRuntimeMaterializer.h"
#include "Templates/UniquePtr.h"

#define UE_API SHADERLIBRARYBUILD_API

/**
 * Cook-time half of the DXIL materializer: de-materializes shaders against canonical tables, surveys their cluster
 * shapes, merges, prunes and commits the tables, and clusters function blocks. The tables and everything a cooked
 * game loads stay with the runtime materializer the builder is created for.
 */
class IShaderMaterializerBuilderDXIL
{
public:
	/**
	 * Create the builder for a runtime materializer
	 * @param Materializer Runtime materializer that owns the canonical tables, must be the DXIL one
	 */
	UE_API static TUniquePtr<IShaderMaterializerBuilderDXIL> Create(IShaderRuntimeMaterializer& Materializer);

	/** Whether r.ShaderRuntime.Clustering.Enabled asks for function block clustering */
	UE_API static bool IsClusteringEnabled();

	virtual ~IShaderMaterializerBuilderDXIL() = default;

	/**
	 * Dematerialize a shader, this removes common-form identities through the given canonical table
	 * @param ShaderCode Shader to be de-materialized
	 * @param Table Table to de-materialize against, may be committed
	 * @param Info General materialization info
	 * @param Out Destination byte-code
	 * @return Success code
	 */
	virtual bool Dematerialize(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) = 0;

	/**
	 * Precompute the container hash, if any
	 * @param ShaderCode Read-write shader to compute hash for
	 * @param Table Must match runtime canonical table
	 * @param Info Must match runtime materialization info
	 * @return success state
	 */
	virtual bool PrecomputeContainerHash(TArrayView<uint8> ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info) = 0;

	/**
	 * Survey the instruction shapes of a shader, the shader is de-materialized against the committed table first
	 * @param ShaderCode Shader to be surveyed
	 * @param CommittedTable Committed table the shapes are hashed against
	 * @param WorkerTable Uncommitted table receiving the census
	 * @param Info General materialization info
	 * @return Success code
	 */
	virtual bool SurveyShapes(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* CommittedTable, FShaderRuntimeCanonicalTable* WorkerTable, const FShaderRuntimeMaterializationInfo& Info) = 0;

	/**
	 * Check if a table carries a committed shape section
	 * @param Table Table to check, may be committed
	 * @return True if clustering can run against the table
	 */
	virtual bool HasShapeTable(FShaderRuntimeCanonicalTable* Table) = 0;

	/**
	 * Cluster a de-materialized shader, this replaces function block instructions with shape references from the committed table
	 * @param ShaderCode De-materialized shader to be clustered
	 * @param Table Committed table carrying the shape section
	 * @param Info General materialization info
	 * @param Out Destination byte-code
	 * @return Success code, the shader is left as it is on failure
	 */
	virtual bool Cluster(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) = 0;

	/** Merge a set of canonical tables, merging occurs through canonical identities */
	virtual void Merge(FShaderRuntimeCanonicalTable* Dest, TConstArrayView<FShaderRuntimeCanonicalTable*> Tables) = 0;

	/** Prune a canonical table against the respective budget */
	virtual void Prune(FShaderRuntimeCanonicalTable* Dest, FShaderRuntimeCanonicalTable* Source) = 0;

	/** Commit a canonical table, this freezes its contents, successive materialization will not insert new canonicals */
	virtual void Commit(FShaderRuntimeCanonicalTable* Table) = 0;

	/** Repopulate the dematerialization lookup tree, required after deserialization */
	virtual void BuildDematerializationTree(FShaderRuntimeCanonicalTable* Table) = 0;

	/** Discard a canonical table of the runtime materializer together with the build state kept for it */
	virtual void Discard(FShaderRuntimeCanonicalTable* Table) = 0;
};

#undef UE_API
