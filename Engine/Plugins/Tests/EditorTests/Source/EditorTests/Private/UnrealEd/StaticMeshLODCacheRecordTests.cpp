// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "DerivedDataCache.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "Misc/AutomationTest.h"
#include "Serialization/CompactBinary.h"
#include "StaticMeshLODCache.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Verifies the per-LOD render-buffer cache record machinery (bucket "StaticMeshLOD"): key
 * determinism, that a produced record is fetchable and its compressed buffer payload round-trips
 * byte-identically, and that the metadata carries the buffer sizes. (The end-to-end production of
 * these records by UE::StaticMesh::CacheRenderData only occurs for cook target platforms that enable
 * LOD streaming — the editor running platform always inlines LODs — so that path is validated by
 * cooking rather than this in-editor automation test.)
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshLODCacheRecordTest, "Editor.Meshes.StaticMesh.StaticMeshLODCacheRecord", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshLODCacheRecordTest::RunTest(const FString& Parameters)
{
	using namespace UE::DerivedData;

	// A stand-in for one LOD's serialized render buffers.
	const FString LODDerivedDataKey = TEXT("STATICMESH_TESTVER_TESTSUFFIX_PLR_LOD0");
	uint8 PayloadBytes[256];
	for (int32 ByteIndex = 0; ByteIndex < UE_ARRAY_COUNT(PayloadBytes); ++ByteIndex)
	{
		PayloadBytes[ByteIndex] = (uint8)(ByteIndex * 7 + 3);
	}
	const FSharedBuffer Payload = FSharedBuffer::Clone(MakeMemoryView(PayloadBytes));

	const uint32 SerializedBuffersSize = 200;
	const uint32 DepthOnlyIBSize = 40;
	const uint32 ReversedIBsSize = 16;

	// Key determinism.
	const FCacheKey Key = UE::StaticMesh::MakeStaticMeshLODCacheKey(LODDerivedDataKey);
	UTEST_TRUE(TEXT("LOD cache key is non-zero"), !Key.Hash.IsZero());
	UTEST_TRUE(TEXT("LOD cache key is stable across recomputes"), UE::StaticMesh::MakeStaticMeshLODCacheKey(LODDerivedDataKey) == Key);
	UTEST_TRUE(TEXT("LOD cache key changes with the LOD index suffix"), !(UE::StaticMesh::MakeStaticMeshLODCacheKey(TEXT("STATICMESH_TESTVER_TESTSUFFIX_PLR_LOD1")) == Key));

	// Produce the record deterministically.
	{
		FRequestOwner BlockingOwner(EPriority::Blocking);
		UE::StaticMesh::PutStaticMeshLODCacheRecord(BlockingOwner, UE::FSharedString(TEXT("/Engine/Transient.LODCacheTest")),
			LODDerivedDataKey, Payload, SerializedBuffersSize, DepthOnlyIBSize, ReversedIBsSize);
		BlockingOwner.Wait();
	}

	// Fetch it back and verify the payload round-trips and the metadata is intact.
	bool bFound = false;
	FSharedBuffer FetchedPayload;
	int32 MetaSerializedBuffersSize = 0;
	int32 MetaDepthOnlyIBSize = 0;
	int32 MetaReversedIBsSize = 0;
	{
		FCacheGetRequest Request;
		Request.Name = TEXT("/Engine/Transient.LODCacheTest");
		Request.Key = Key;
		Request.Policy = FCacheRecordPolicy(ECachePolicy::Default);

		FRequestOwner BlockingOwner(EPriority::Blocking);
		GetCache().Get(MakeArrayView(&Request, 1), BlockingOwner,
			[&bFound, &FetchedPayload, &MetaSerializedBuffersSize, &MetaDepthOnlyIBSize, &MetaReversedIBsSize](FCacheGetResponse&& Response)
			{
				if (Response.Status != EStatus::Ok)
				{
					return;
				}
				bFound = true;

				const FCompressedBuffer& BuffersData = Response.Record.GetValue(UE::StaticMesh::GetStaticMeshLODBuffersValueId()).GetData();
				if (!BuffersData.IsNull())
				{
					FetchedPayload = BuffersData.Decompress();
				}

				// The buffer sizes are record metadata (SetMeta), not a value.
				const FCbObject RecordMeta = Response.Record.GetMeta();
				MetaSerializedBuffersSize = RecordMeta["SerializedBuffersSize"].AsInt32();
				MetaDepthOnlyIBSize = RecordMeta["DepthOnlyIBSize"].AsInt32();
				MetaReversedIBsSize = RecordMeta["ReversedIBsSize"].AsInt32();
			});
		BlockingOwner.Wait();
	}

	UTEST_TRUE(TEXT("LOD record exists after production"), bFound);
	UTEST_EQUAL(TEXT("LOD buffer payload round-trips to the same size"), (int32)FetchedPayload.GetSize(), (int32)Payload.GetSize());
	UTEST_TRUE(TEXT("LOD buffer payload round-trips byte-identically"),
		!FetchedPayload.IsNull() && FMemory::Memcmp(FetchedPayload.GetData(), Payload.GetData(), Payload.GetSize()) == 0);
	UTEST_EQUAL(TEXT("Meta SerializedBuffersSize round-trips"), MetaSerializedBuffersSize, (int32)SerializedBuffersSize);
	UTEST_EQUAL(TEXT("Meta DepthOnlyIBSize round-trips"), MetaDepthOnlyIBSize, (int32)DepthOnlyIBSize);
	UTEST_EQUAL(TEXT("Meta ReversedIBsSize round-trips"), MetaReversedIBsSize, (int32)ReversedIBsSize);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
