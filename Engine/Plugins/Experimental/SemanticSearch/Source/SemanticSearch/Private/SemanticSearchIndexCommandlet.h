// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Commandlets/Commandlet.h"
#include "SemanticSearchIndexCommandlet.generated.h"

/**
 * Commandlet that indexes all project assets for semantic search and saves the
 * index to the shared project Config directory for Perforce distribution.
 *
 * Usage:
 *   UnrealEditor-Cmd <Project> -run=SemanticSearchIndex [-Timeout=<seconds>]
 *     [-SlowPath=<off|fallback|force>] [-AllowCommandletRendering]
 *
 * `-AllowCommandletRendering` is required when running with `-SlowPath=fallback` or
 * `-SlowPath=force`
 *
 * The generated index is written to <ProjectDir>/Config/SemanticSearch/SearchIndex.bin
 * and is intended to be submitted to source control by a BuildGraph Submit step.
 *
 * Export mode writes a shipped index for a cooked editor from data already cached in DDC:
 *   UnrealEditor-Cmd <Project> -run=SemanticSearchIndex -ExportShippedIndex=<file>
 *     -AllowedAssetList=<text file, one object path per line> [-MinCoverage=<0..1>] [-MinRegistryCoverage=<0..1>]
 *     [-Timeout=<seconds>]
 *
 * Only assets in the allowed asset list are exported, sorted by object path. An existing <file> is replaced whole:
 * its compressed bytes change with any export, so keeping its record order wouldn't make launcher patches smaller.
 * The commandlet fails without writing when the fraction of allowed assets found in the asset registry is below
 * -MinRegistryCoverage, or the fraction of indexable allowed assets with cached data is below -MinCoverage.
 *
 * Dump mode writes the records of a shipped index of the current format to a UTF-8 CSV file with the columns
 * Index,ObjectPath,Caption,KeywordCount,Keywords (keywords joined with ';'), for reviews of what a cooked editor ships:
 *   UnrealEditor-Cmd <Project> -run=SemanticSearchIndex -DumpShippedIndex=<file> [-Csv=<output file, default <file>.csv>]
 */
UCLASS()
class USemanticSearchIndexCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	USemanticSearchIndexCommandlet();
	virtual int32 Main(const FString& Params) override;
};
