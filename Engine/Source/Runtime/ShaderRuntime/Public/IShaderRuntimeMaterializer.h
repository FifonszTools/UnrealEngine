// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"

struct FShaderRuntimeCanonicalTable
{
	virtual ~FShaderRuntimeCanonicalTable() = default;
};

struct FShaderRuntimeMaterializationInfo
{
	/** Frequency of the shader */
	EShaderFrequency Frequency = SF_NumBits;
	
	/** If true, source scanning assumes byte aligned records */
	bool bSourceByteAlignedRecords = false;
	
	/** If true, produces byte aligned records */
	bool bDestByteAlignedRecords = false;
	
	/** Should the resulting shader be signed? */
	bool bSign = true;
};

struct FShaderColumnCursors;
struct FShaderColumnGroupState;

class IShaderRuntimeMaterializer
{
public:
	virtual ~IShaderRuntimeMaterializer() = default;

	/**
	 * Create a new canonical table, canonical tables store common-form identities discovered through dematerialization
	 */
	virtual FShaderRuntimeCanonicalTable* CreateCanonicalTable() = 0;

	/**
	 * Materialize a shader, this reconstructs common-form identities through the given canonical table
	 * @param ShaderCode Shader to be materialized
	 * @param Table Table to de-materialize against, may be committed
	 * @param Info General materialization info
	 * @param Out Destination byte-code
	 * @return Success code
	 */
	virtual bool Materialize(const TConstArrayView<uint8>& ShaderCode, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) = 0;

	/** Advance every column cursor past one shader */
	virtual bool SkipColumnShader(FShaderColumnCursors& Cursors, FShaderColumnGroupState& State) = 0;

	/** Materialize the shader the column cursors stand at */
	virtual bool BuildColumnShader(FShaderColumnCursors& Cursors, FShaderColumnGroupState& State, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out) = 0;

	/**
	 * Destroy a canonical table
	 */
	virtual void Discard(FShaderRuntimeCanonicalTable* Table) = 0;

	/**
	 * Serialize a canonical table
	 * @param Ar Destination archive
	 */
	virtual void Serialize(FShaderRuntimeCanonicalTable* Table, FArchive& Ar) = 0;

	/**
	 * Dump a canonical table to log
	 * @param Table Table to dump
	 * @param bVerbose If true, performs a detailed dump of table contents
	 */
	virtual void Dump(FShaderRuntimeCanonicalTable* Table, bool bVerbose) = 0;

	/**
	 * Dump all canonical tables to log
	 * @param bVerbose If true, performs a detailed dump of table contents
	 */
	virtual void Dump(bool bVerbose) = 0;
};
