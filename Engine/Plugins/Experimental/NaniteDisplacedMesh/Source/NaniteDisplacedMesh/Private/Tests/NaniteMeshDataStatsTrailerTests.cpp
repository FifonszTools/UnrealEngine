// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NaniteMeshDataStatsTrailer.h"
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR && WITH_EDITORONLY_DATA

#include "Nanite/NaniteMeshDataStats.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNaniteMeshDataStatsTrailerTest,
	"System.NaniteDisplacedMesh.MeshDataStatsTrailer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNaniteMeshDataStatsTrailerTest::RunTest(const FString& Parameters)
{
	using namespace UE::NaniteDisplacedMesh::Private;

	// The trailer is the version tag, the struct size and the raw struct bytes.
	constexpr int64 TrailerSize = sizeof(uint32) + sizeof(int32) + sizeof(Nanite::FNaniteMeshDataStats);

	Nanite::FNaniteMeshDataStats Stats;
	Stats.Root.ClusterHeaders = 42;
	Stats.Root.NumClusters = 5;
	Stats.Streaming.UVs = 7;
	Stats.HierarchyBytes = 11;

	// A breakdown reads back byte for byte.
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
		WriteMeshDataStatsTrailer(Writer, &Stats);
		TestEqual(TEXT("The trailer holds the version, the size and the struct"), (int64)Bytes.Num(), TrailerSize);

		FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
		const TPimplPtr<Nanite::FNaniteMeshDataStats> ReadStats = ReadMeshDataStatsTrailer(Reader);
		if (TestNotNull(TEXT("A written breakdown reads back"), ReadStats.Get()))
		{
			TestTrue(TEXT("The breakdown reads back byte for byte"), FMemory::Memcmp(ReadStats.Get(), &Stats, sizeof(Stats)) == 0);
		}
		TestTrue(TEXT("The read consumes the whole trailer"), Reader.AtEnd());
	}

	// A null breakdown is written as an empty one, so the record keeps the same layout.
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
		WriteMeshDataStatsTrailer(Writer, nullptr);
		TestEqual(TEXT("A null breakdown writes a full trailer"), (int64)Bytes.Num(), TrailerSize);

		FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
		const TPimplPtr<Nanite::FNaniteMeshDataStats> ReadStats = ReadMeshDataStatsTrailer(Reader);
		if (TestNotNull(TEXT("A null breakdown reads back as a breakdown"), ReadStats.Get()))
		{
			TestTrue(TEXT("A null breakdown reads back empty"), ReadStats->IsEmpty());
		}
	}

	// A record written before the trailer existed ends where the trailer would start.
	{
		TArray<uint8> Bytes;
		FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
		TestNull(TEXT("A record without a trailer reads as no breakdown"), ReadMeshDataStatsTrailer(Reader).Get());
	}

	// A trailer of another version or struct size reads as no breakdown.
	for (const TPair<uint32, int32>& Header : { TPair<uint32, int32>(NaniteMeshDataStatsTrailerVersion + 1, (int32)sizeof(Stats)), TPair<uint32, int32>(NaniteMeshDataStatsTrailerVersion, (int32)sizeof(Stats) - 8) })
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
		uint32 Version = Header.Key;
		int32 Size = Header.Value;
		Writer << Version;
		Writer << Size;
		Writer.Serialize(&Stats, sizeof(Stats));

		FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
		TestNull(*FString::Printf(TEXT("A trailer with version %u and size %d reads as no breakdown"), Version, Size), ReadMeshDataStatsTrailer(Reader).Get());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR && WITH_EDITORONLY_DATA
