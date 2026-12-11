// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshAttributes.h"
#include "MeshDescription.h"
#include "MeshElementRemappings.h"
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MeshDescriptionRepairTests
{
	static FMeshDescription SaveAndLoad(FMeshDescription& MeshDescription)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
		Writer << MeshDescription;

		FMeshDescription LoadedMeshDescription;
		FMemoryReader Reader(Bytes, /*bIsPersistent*/ true);
		Reader << LoadedMeshDescription;
		return LoadedMeshDescription;
	}

	static FTriangleID CreateTriangle(FMeshDescription& MeshDescription, const FPolygonGroupID PolygonGroupID, TConstArrayView<FVertexID> Vertices)
	{
		FVertexInstanceID TriangleVertexInstances[3];
		for (int32 CornerIndex = 0; CornerIndex < 3; ++CornerIndex)
		{
			TriangleVertexInstances[CornerIndex] = MeshDescription.CreateVertexInstance(Vertices[CornerIndex]);
		}
		return MeshDescription.CreateTriangle(PolygonGroupID, TriangleVertexInstances);
	}

	static FPolygonID CreateQuad(FMeshDescription& MeshDescription, const FPolygonGroupID PolygonGroupID, TConstArrayView<FVertexID> Vertices, TArrayView<FVertexInstanceID> OutVertexInstances)
	{
		for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
		{
			OutVertexInstances[CornerIndex] = MeshDescription.CreateVertexInstance(Vertices[CornerIndex]);
		}
		return MeshDescription.CreatePolygon(PolygonGroupID, OutVertexInstances);
	}

	static void SetPolygonPolygonGroup(FMeshDescription& MeshDescription, const FPolygonID PolygonID, const FPolygonGroupID PolygonGroupID)
	{
		MeshDescription.PolygonAttributes().GetAttributesRef<FPolygonGroupID>(MeshAttribute::Polygon::PolygonGroupIndex)[PolygonID] = PolygonGroupID;
	}

	static void SetTrianglePolygonGroup(FMeshDescription& MeshDescription, const FTriangleID TriangleID, const FPolygonGroupID PolygonGroupID)
	{
		MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonGroupID>(MeshAttribute::Triangle::PolygonGroupIndex)[TriangleID] = PolygonGroupID;
	}
}

/** A mesh built through the API is valid, with or without holes, and repairing it changes nothing. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairValidMeshTest, TEXT("System.MeshDescription.Repair.ValidMesh"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairValidMeshTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	TestTrue(TEXT("Empty mesh is valid"), MeshDescription.IsValidMesh());

	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();
	FVertexID Vertices[4];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	FVertexInstanceID QuadVertexInstances[4];
	UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, PolygonGroupID, Vertices, QuadVertexInstances);
	const FTriangleID DeletedTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	TestTrue(TEXT("Mesh without holes is valid"), MeshDescription.IsValidMesh());

	// DeleteTriangle only removes the emptied polygon when the indexers are built.
	MeshDescription.BuildIndexers();

	TArray<FEdgeID> OrphanedEdges;
	TArray<FVertexInstanceID> OrphanedVertexInstances;
	MeshDescription.DeleteTriangle(DeletedTriangleID, &OrphanedEdges, &OrphanedVertexInstances);
	for (const FVertexInstanceID VertexInstanceID : OrphanedVertexInstances)
	{
		MeshDescription.DeleteVertexInstance(VertexInstanceID);
	}

	TestTrue(TEXT("Mesh has holes"), MeshDescription.NeedsCompact());

	FMeshDescriptionValidationResult ValidationResult;
	ValidationResult.NumDuplicateEdges = 1;
	TestTrue(TEXT("Mesh with holes is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestTrue(TEXT("Validation result of a valid mesh is valid"), ValidationResult.IsValid());

	const int32 NumEdges = MeshDescription.Edges().Num();

	FMeshDescriptionRepairResult Result;
	Result.NumTrianglesRemoved = 1;
	TestTrue(TEXT("Repairing a valid mesh succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestFalse(TEXT("Repairing a valid mesh reports changes"), Result.HasChanges());
	TestEqual(TEXT("Vertex instance count"), MeshDescription.VertexInstances().Num(), 4);
	TestEqual(TEXT("Edge count"), MeshDescription.Edges().Num(), NumEdges);
	TestEqual(TEXT("Triangle count"), MeshDescription.Triangles().Num(), 2);
	TestEqual(TEXT("Polygon count"), MeshDescription.Polygons().Num(), 1);

	FMeshDescription LoadedMeshDescription = UE::MeshDescriptionRepairTests::SaveAndLoad(MeshDescription);
	TestTrue(TEXT("Loaded mesh is valid"), LoadedMeshDescription.IsValidMesh());

	FElementIDRemappings Remappings;
	LoadedMeshDescription.Compact(Remappings);
	TestTrue(TEXT("Compacted mesh is valid"), LoadedMeshDescription.IsValidMesh());

	return true;
}

/** Vertex instances and edges referencing deleted vertices are removed, after which the mesh compacts. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairDeletedVerticesTest, TEXT("System.MeshDescription.Repair.DeletedVertices"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairDeletedVerticesTest::RunTest(const FString& Parameters)
{
	const int32 NumKeptVertices = 339;
	const int32 NumDeletedVertices = 324;

	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	TArray<FVertexID> KeptVertices;
	for (int32 VertexIndex = 0; VertexIndex < NumKeptVertices; ++VertexIndex)
	{
		KeptVertices.Add(MeshDescription.CreateVertex());
	}

	TArray<FVertexID> DeletedVertices;
	for (int32 VertexIndex = 0; VertexIndex < NumDeletedVertices; ++VertexIndex)
	{
		DeletedVertices.Add(MeshDescription.CreateVertex());
	}
	for (const FVertexID DeletedVertexID : DeletedVertices)
	{
		MeshDescription.DeleteVertex(DeletedVertexID);
	}

	FVertexInstanceID QuadVertexInstances[4];
	UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, PolygonGroupID, KeptVertices, QuadVertexInstances);

	TVertexInstanceAttributesRef<FVertexID> VertexInstanceVertexIDs = MeshDescription.VertexInstanceAttributes().GetAttributesRef<FVertexID>(MeshAttribute::VertexInstance::VertexIndex);
	for (const FVertexID DeletedVertexID : DeletedVertices)
	{
		const FVertexInstanceID OrphanVertexInstanceID = MeshDescription.CreateVertexInstance(KeptVertices[0]);
		VertexInstanceVertexIDs[OrphanVertexInstanceID] = DeletedVertexID;
	}

	const FEdgeID OrphanEdgeID = MeshDescription.CreateEdge(KeptVertices[4], KeptVertices[5]);
	MeshDescription.EdgeAttributes().GetAttributesRef<TArrayView<FVertexID>>(MeshAttribute::Edge::VertexIndex)[OrphanEdgeID][1] = DeletedVertices[0];

	TestFalse(TEXT("Mesh with dangling vertex references is valid"), MeshDescription.IsValidMesh());

	FMeshDescription LoadedMeshDescription = UE::MeshDescriptionRepairTests::SaveAndLoad(MeshDescription);

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Loaded mesh with dangling vertex references is valid"), LoadedMeshDescription.IsValidMesh(&ValidationResult));
	TestFalse(TEXT("Storage errors"), ValidationResult.bHasStorageErrors);
	TestEqual(TEXT("Vertex instances with a missing vertex"), ValidationResult.NumVertexInstancesWithMissingVertex, NumDeletedVertices);
	TestEqual(TEXT("Edges with a missing vertex"), ValidationResult.NumEdgesWithMissingVertex, 1);
	TestEqual(TEXT("Triangles with a missing reference"), ValidationResult.NumTrianglesWithMissingReference, 0);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), LoadedMeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Vertex instances removed"), Result.NumVertexInstancesRemoved, NumDeletedVertices);
	TestEqual(TEXT("Edges removed"), Result.NumEdgesRemoved, 1);
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 0);
	TestEqual(TEXT("Polygons removed"), Result.NumPolygonsRemoved, 0);
	TestEqual(TEXT("Edges added"), Result.NumEdgesAdded, 0);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 0);
	TestTrue(TEXT("Repaired mesh is valid"), LoadedMeshDescription.IsValidMesh());

	TestTrue(TEXT("Repaired mesh needs compacting"), LoadedMeshDescription.NeedsCompact());
	FElementIDRemappings Remappings;
	LoadedMeshDescription.Compact(Remappings);

	TestFalse(TEXT("Compacted mesh needs compacting"), LoadedMeshDescription.NeedsCompact());
	TestTrue(TEXT("Compacted mesh is valid"), LoadedMeshDescription.IsValidMesh());
	TestEqual(TEXT("Vertex count"), LoadedMeshDescription.Vertices().Num(), NumKeptVertices);
	TestEqual(TEXT("Vertex instance count"), LoadedMeshDescription.VertexInstances().Num(), 4);
	TestEqual(TEXT("Edge count"), LoadedMeshDescription.Edges().Num(), 5);
	TestEqual(TEXT("Triangle count"), LoadedMeshDescription.Triangles().Num(), 2);
	TestEqual(TEXT("Polygon count"), LoadedMeshDescription.Polygons().Num(), 1);

	for (const FVertexID VertexID : KeptVertices)
	{
		const int32 ExpectedNumVertexInstances = VertexID.GetValue() < 4 ? 1 : 0;
		TestEqual(TEXT("Vertex instances indexed per vertex"), LoadedMeshDescription.GetNumVertexVertexInstances(VertexID), ExpectedNumVertexInstances);
	}

	return true;
}

/** Triangles and polygons with missing references are removed; a triangle with a wrong or missing edge keeps its geometry. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairTriangleReferencesTest, TEXT("System.MeshDescription.Repair.TriangleReferences"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairTriangleReferencesTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[8];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}
	const FVertexID DeletedVertexID = MeshDescription.CreateVertex();
	MeshDescription.DeleteVertex(DeletedVertexID);

	FVertexInstanceID QuadVertexInstances[4];
	UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, PolygonGroupID, Vertices, QuadVertexInstances);

	const FTriangleID ValidTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID MissingPolygonTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID MissingPolygonGroupTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID WrongEdgeTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID DeletedEdgeTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, MakeArrayView(Vertices).Slice(3, 3));
	TestTrue(TEXT("Mesh is valid before corrupting it"), MeshDescription.IsValidMesh());

	const int32 NumVertexInstances = MeshDescription.VertexInstances().Num();
	const int32 NumEdges = MeshDescription.Edges().Num();
	const int32 NumPolygons = MeshDescription.Polygons().Num();

	// Corner 0 belongs to only one of the quad's two triangles.
	TestEqual(TEXT("Triangles using the dangling corner"), MeshDescription.GetNumVertexInstanceConnectedTriangles(QuadVertexInstances[0]), 1);
	MeshDescription.VertexInstanceAttributes().GetAttributesRef<FVertexID>(MeshAttribute::VertexInstance::VertexIndex)[QuadVertexInstances[0]] = DeletedVertexID;
	TestFalse(TEXT("Mesh with a dangling triangle corner is valid"), MeshDescription.IsValidMesh());

	const FPolygonID MissingPolygonID(MeshDescription.Polygons().GetArraySize());
	MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[MissingPolygonTriangleID] = MissingPolygonID;

	const FPolygonGroupID MissingPolygonGroupID(MeshDescription.PolygonGroups().GetArraySize());
	UE::MeshDescriptionRepairTests::SetPolygonPolygonGroup(MeshDescription, MeshDescription.GetTrianglePolygon(MissingPolygonGroupTriangleID), MissingPolygonGroupID);
	UE::MeshDescriptionRepairTests::SetTrianglePolygonGroup(MeshDescription, MissingPolygonGroupTriangleID, MissingPolygonGroupID);

	// Points the triangle at a deleted edge, while the right edge still exists.
	const FEdgeID UnrelatedEdgeID = MeshDescription.CreateEdge(Vertices[6], Vertices[7]);
	MeshDescription.DeleteEdge(UnrelatedEdgeID);
	MeshDescription.GetTriangleEdges(WrongEdgeTriangleID)[0] = UnrelatedEdgeID;

	// Deletes an edge only this triangle uses.
	const FEdgeID DeletedEdgeID = MeshDescription.GetVertexPairEdge(Vertices[3], Vertices[4]);
	TestTrue(TEXT("Triangle has an edge to delete"), MeshDescription.IsEdgeValid(DeletedEdgeID));
	MeshDescription.DeleteEdge(DeletedEdgeID);

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Corrupted mesh is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestFalse(TEXT("Storage errors"), ValidationResult.bHasStorageErrors);
	TestEqual(TEXT("Unused slots with references"), ValidationResult.NumUnusedSlotsWithReferences, 0);
	TestEqual(TEXT("Vertex instances with a missing vertex"), ValidationResult.NumVertexInstancesWithMissingVertex, 1);
	TestEqual(TEXT("Triangles with a missing reference"), ValidationResult.NumTrianglesWithMissingReference, 3);
	TestEqual(TEXT("Triangles with wrong vertices or edges"), ValidationResult.NumTrianglesWithWrongVerticesOrEdges, 2);
	TestEqual(TEXT("Polygons with a missing polygon group"), ValidationResult.NumPolygonsWithMissingPolygonGroup, 1);
	TestEqual(TEXT("Polygons without triangles"), ValidationResult.NumPolygonsWithoutTriangles, 1);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Vertex instances removed"), Result.NumVertexInstancesRemoved, 1);
	TestEqual(TEXT("Edges removed"), Result.NumEdgesRemoved, 0);
	// Both triangles of the quad, plus the triangles with no polygon and no polygon group.
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 4);
	TestEqual(TEXT("Polygons removed"), Result.NumPolygonsRemoved, 3);
	TestEqual(TEXT("Edges added"), Result.NumEdgesAdded, 1);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 2);
	TestTrue(TEXT("Repaired mesh is valid"), MeshDescription.IsValidMesh());

	TestEqual(TEXT("Vertex instance count"), MeshDescription.VertexInstances().Num(), NumVertexInstances - 1);
	TestEqual(TEXT("Edge count"), MeshDescription.Edges().Num(), NumEdges);
	TestEqual(TEXT("Triangle count"), MeshDescription.Triangles().Num(), 3);
	TestEqual(TEXT("Polygon count"), MeshDescription.Polygons().Num(), NumPolygons - 3);

	for (const FTriangleID TriangleID : { ValidTriangleID, WrongEdgeTriangleID, DeletedEdgeTriangleID })
	{
		TestTrue(TEXT("Triangle survives"), MeshDescription.IsTriangleValid(TriangleID));
	}
	TestEqual(TEXT("Triangle with a wrong edge gets the right one"),
		MeshDescription.GetTriangleEdges(WrongEdgeTriangleID)[0].GetValue(), MeshDescription.GetVertexPairEdge(Vertices[0], Vertices[1]).GetValue());
	TestEqual(TEXT("Triangle with a deleted edge gets a new one"),
		MeshDescription.GetTriangleEdges(DeletedEdgeTriangleID)[0].GetValue(), MeshDescription.GetVertexPairEdge(Vertices[3], Vertices[4]).GetValue());
	TestEqual(TEXT("Triangles indexed for the new edge"), MeshDescription.GetNumEdgeConnectedTriangles(MeshDescription.GetVertexPairEdge(Vertices[3], Vertices[4])), 1);

	FElementIDRemappings Remappings;
	MeshDescription.Compact(Remappings);
	TestFalse(TEXT("Compacted mesh needs compacting"), MeshDescription.NeedsCompact());
	TestTrue(TEXT("Compacted mesh is valid"), MeshDescription.IsValidMesh());
	TestEqual(TEXT("Triangle count after compacting"), MeshDescription.Triangles().Num(), 3);

	return true;
}

/** References left in the slots of deleted elements are found and cleared without touching the live elements. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairUnusedSlotsTest, TEXT("System.MeshDescription.Repair.UnusedSlots"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairUnusedSlotsTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[4];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID DeletedTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, MakeArrayView(Vertices).Slice(1, 3));

	MeshDescription.BuildIndexers();

	TArray<FEdgeID> OrphanedEdges;
	TArray<FVertexInstanceID> OrphanedVertexInstances;
	MeshDescription.DeleteTriangle(DeletedTriangleID, &OrphanedEdges, &OrphanedVertexInstances);
	for (const FVertexInstanceID VertexInstanceID : OrphanedVertexInstances)
	{
		MeshDescription.DeleteVertexInstance(VertexInstanceID);
	}
	for (const FEdgeID EdgeID : OrphanedEdges)
	{
		MeshDescription.DeleteEdge(EdgeID);
	}
	TestEqual(TEXT("Deleted vertex instances"), OrphanedVertexInstances.Num(), 3);
	TestEqual(TEXT("Deleted edges"), OrphanedEdges.Num(), 2);
	TestTrue(TEXT("Mesh with clean unused slots is valid"), MeshDescription.IsValidMesh());

	// Out of range of every container.
	const int32 StaleIndex = 1000000;
	MeshDescription.VertexInstanceAttributes().GetAttributesRef<FVertexID>(MeshAttribute::VertexInstance::VertexIndex)[OrphanedVertexInstances[0]] = FVertexID(StaleIndex);
	MeshDescription.EdgeAttributes().GetAttributesRef<TArrayView<FVertexID>>(MeshAttribute::Edge::VertexIndex)[OrphanedEdges[0]][1] = Vertices[0];
	MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[DeletedTriangleID] = FPolygonID(StaleIndex);
	MeshDescription.TriangleAttributes().GetAttributesRef<TArrayView<FVertexInstanceID>>(MeshAttribute::Triangle::VertexInstanceIndex)[DeletedTriangleID][2] = FVertexInstanceID(StaleIndex);

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Mesh with references in unused slots is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestFalse(TEXT("Storage errors"), ValidationResult.bHasStorageErrors);
	TestEqual(TEXT("Unused slots with references"), ValidationResult.NumUnusedSlotsWithReferences, 3);
	TestEqual(TEXT("Triangles with a missing reference"), ValidationResult.NumTrianglesWithMissingReference, 0);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Unused slots cleared"), Result.NumUnusedSlotsCleared, 3);
	TestEqual(TEXT("Vertex instances removed"), Result.NumVertexInstancesRemoved, 0);
	TestEqual(TEXT("Edges removed"), Result.NumEdgesRemoved, 0);
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 0);
	TestEqual(TEXT("Polygons removed"), Result.NumPolygonsRemoved, 0);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 0);

	// Loading rebuilds the indexers, which read the unused slots too.
	FMeshDescription LoadedMeshDescription = UE::MeshDescriptionRepairTests::SaveAndLoad(MeshDescription);
	TestTrue(TEXT("Loaded mesh is valid"), LoadedMeshDescription.IsValidMesh());

	FElementIDRemappings Remappings;
	LoadedMeshDescription.Compact(Remappings);
	TestTrue(TEXT("Compacted mesh is valid"), LoadedMeshDescription.IsValidMesh());
	TestEqual(TEXT("Vertex instance count"), LoadedMeshDescription.VertexInstances().Num(), 3);
	TestEqual(TEXT("Edge count"), LoadedMeshDescription.Edges().Num(), 3);
	TestEqual(TEXT("Triangle count"), LoadedMeshDescription.Triangles().Num(), 1);

	return true;
}

/** Of two edges between the same vertices one is removed, and a triangle using it moves to the other. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairDuplicateEdgesTest, TEXT("System.MeshDescription.Repair.DuplicateEdges"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairDuplicateEdgesTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[4];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	const FTriangleID TriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FEdgeID FirstEdgeID = MeshDescription.GetVertexPairEdge(Vertices[0], Vertices[1]);
	TestEqual(TEXT("First triangle edge"), MeshDescription.GetTriangleEdges(TriangleID)[0].GetValue(), FirstEdgeID.GetValue());

	// Same vertices in the other order. CreateEdge does not accept a pair that already has an edge.
	const FEdgeID DuplicateEdgeID = MeshDescription.CreateEdge(Vertices[1], Vertices[3]);
	MeshDescription.EdgeAttributes().GetAttributesRef<TArrayView<FVertexID>>(MeshAttribute::Edge::VertexIndex)[DuplicateEdgeID][1] = Vertices[0];
	MeshDescription.GetTriangleEdges(TriangleID)[0] = DuplicateEdgeID;

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Mesh with duplicate edges is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestEqual(TEXT("Duplicate edges"), ValidationResult.NumDuplicateEdges, 1);
	TestEqual(TEXT("Triangles with wrong vertices or edges"), ValidationResult.NumTrianglesWithWrongVerticesOrEdges, 0);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Edges removed"), Result.NumEdgesRemoved, 1);
	TestEqual(TEXT("Edges added"), Result.NumEdgesAdded, 0);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 1);
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 0);

	TestFalse(TEXT("Duplicate edge survives"), MeshDescription.IsEdgeValid(DuplicateEdgeID));
	TestEqual(TEXT("Edge count"), MeshDescription.Edges().Num(), 3);
	TestEqual(TEXT("Triangle edge after repair"), MeshDescription.GetTriangleEdges(TriangleID)[0].GetValue(), FirstEdgeID.GetValue());
	TestEqual(TEXT("Triangles indexed for the kept edge"), MeshDescription.GetNumEdgeConnectedTriangles(FirstEdgeID), 1);

	return true;
}

/** A reference to a missing UV is cleared and the triangle is kept. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairUVReferencesTest, TEXT("System.MeshDescription.Repair.UVReferences"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairUVReferencesTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	MeshDescription.SetNumUVChannels(1);
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[3];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	const FTriangleID TriangleWithoutUVsID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	const FTriangleID TriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);

	FUVID UVIDs[3];
	for (FUVID& UVID : UVIDs)
	{
		UVID = MeshDescription.CreateUV();
	}
	MeshDescription.SetTriangleUVIndices(TriangleID, UVIDs);
	TestTrue(TEXT("Mesh with UVs is valid"), MeshDescription.IsValidMesh());

	const FUVID MissingUVID(MeshDescription.UVs(0).GetArraySize());
	MeshDescription.GetTriangleUVIndices(TriangleID)[1] = MissingUVID;

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Mesh with a missing UV is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestEqual(TEXT("Triangles with a missing UV"), ValidationResult.NumTrianglesWithMissingUV, 1);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Triangle UVs cleared"), Result.NumTriangleUVsCleared, 1);
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 0);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 0);

	TestTrue(TEXT("Triangle without UVs survives"), MeshDescription.IsTriangleValid(TriangleWithoutUVsID));
	const TArrayView<FUVID> RepairedUVIDs = MeshDescription.GetTriangleUVIndices(TriangleID);
	TestEqual(TEXT("Valid UV before the missing one"), RepairedUVIDs[0].GetValue(), UVIDs[0].GetValue());
	TestEqual(TEXT("Missing UV"), RepairedUVIDs[1].GetValue(), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("Valid UV after the missing one"), RepairedUVIDs[2].GetValue(), UVIDs[2].GetValue());

	return true;
}

/** A polygon keeps its polygon group if it has one, else takes the one its triangles agree on, else is removed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairPolygonGroupsTest, TEXT("System.MeshDescription.Repair.PolygonGroups"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairPolygonGroupsTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID FirstPolygonGroupID = MeshDescription.CreatePolygonGroup();
	const FPolygonGroupID SecondPolygonGroupID = MeshDescription.CreatePolygonGroup();
	const FPolygonGroupID MissingPolygonGroupID(MeshDescription.PolygonGroups().GetArraySize());

	FVertexID Vertices[4];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	// Triangle disagrees with its polygon.
	const FTriangleID WrongGroupTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, FirstPolygonGroupID, Vertices);
	UE::MeshDescriptionRepairTests::SetTrianglePolygonGroup(MeshDescription, WrongGroupTriangleID, SecondPolygonGroupID);

	// Only the triangle has a polygon group.
	const FTriangleID TriangleGroupOnlyTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, SecondPolygonGroupID, Vertices);
	const FPolygonID TriangleGroupOnlyPolygonID = MeshDescription.GetTrianglePolygon(TriangleGroupOnlyTriangleID);
	UE::MeshDescriptionRepairTests::SetPolygonPolygonGroup(MeshDescription, TriangleGroupOnlyPolygonID, MissingPolygonGroupID);

	// Only the polygon has a polygon group.
	const FTriangleID PolygonGroupOnlyTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, FirstPolygonGroupID, Vertices);
	UE::MeshDescriptionRepairTests::SetTrianglePolygonGroup(MeshDescription, PolygonGroupOnlyTriangleID, MissingPolygonGroupID);

	// Neither has one.
	const FTriangleID NoGroupTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, FirstPolygonGroupID, Vertices);
	UE::MeshDescriptionRepairTests::SetPolygonPolygonGroup(MeshDescription, MeshDescription.GetTrianglePolygon(NoGroupTriangleID), MissingPolygonGroupID);
	UE::MeshDescriptionRepairTests::SetTrianglePolygonGroup(MeshDescription, NoGroupTriangleID, MissingPolygonGroupID);

	// The polygon has none and its two triangles disagree.
	FVertexInstanceID QuadVertexInstances[4];
	const FPolygonID QuadPolygonID = UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, FirstPolygonGroupID, Vertices, QuadVertexInstances);
	const TArray<FTriangleID> QuadTriangleIDs(MeshDescription.GetPolygonTriangles(QuadPolygonID));
	TestEqual(TEXT("Quad triangles"), QuadTriangleIDs.Num(), 2);
	UE::MeshDescriptionRepairTests::SetPolygonPolygonGroup(MeshDescription, QuadPolygonID, MissingPolygonGroupID);
	UE::MeshDescriptionRepairTests::SetTrianglePolygonGroup(MeshDescription, QuadTriangleIDs[1], SecondPolygonGroupID);

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Mesh with inconsistent polygon groups is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestEqual(TEXT("Triangles with a wrong polygon group"), ValidationResult.NumTrianglesWithWrongPolygonGroup, 1);
	TestEqual(TEXT("Triangles with a missing reference"), ValidationResult.NumTrianglesWithMissingReference, 2);
	TestEqual(TEXT("Polygons with a missing polygon group"), ValidationResult.NumPolygonsWithMissingPolygonGroup, 3);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 3);
	TestEqual(TEXT("Polygons removed"), Result.NumPolygonsRemoved, 2);
	TestEqual(TEXT("Polygon groups reassigned"), Result.NumPolygonGroupsReassigned, 3);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 0);

	TestEqual(TEXT("Triangle takes its polygon's group"), MeshDescription.GetTrianglePolygonGroup(WrongGroupTriangleID).GetValue(), FirstPolygonGroupID.GetValue());
	TestEqual(TEXT("Polygon takes its triangle's group"), MeshDescription.GetPolygonPolygonGroup(TriangleGroupOnlyPolygonID).GetValue(), SecondPolygonGroupID.GetValue());
	TestEqual(TEXT("Triangle without a group takes its polygon's"), MeshDescription.GetTrianglePolygonGroup(PolygonGroupOnlyTriangleID).GetValue(), FirstPolygonGroupID.GetValue());
	TestFalse(TEXT("Triangle with no group to use survives"), MeshDescription.IsTriangleValid(NoGroupTriangleID));
	TestFalse(TEXT("Polygon with disagreeing triangles survives"), MeshDescription.IsPolygonValid(QuadPolygonID));

	TestEqual(TEXT("Triangles in the first polygon group"), MeshDescription.GetNumPolygonGroupTriangles(FirstPolygonGroupID), 2);
	TestEqual(TEXT("Triangles in the second polygon group"), MeshDescription.GetNumPolygonGroupTriangles(SecondPolygonGroupID), 1);

	return true;
}

/** A polygon whose triangles are not joined along shared edges is removed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairDisconnectedPolygonsTest, TEXT("System.MeshDescription.Repair.DisconnectedPolygons"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairDisconnectedPolygonsTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[6];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}

	FVertexInstanceID ValidQuadVertexInstances[4];
	const FPolygonID ValidQuadPolygonID = UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, PolygonGroupID, Vertices, ValidQuadVertexInstances);

	FVertexInstanceID QuadVertexInstances[4];
	const FPolygonID QuadPolygonID = UE::MeshDescriptionRepairTests::CreateQuad(MeshDescription, PolygonGroupID, Vertices, QuadVertexInstances);

	// Shares one vertex with the quad and no edge.
	const FTriangleID StrayTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, MakeArrayView(Vertices).Slice(3, 3));
	const FPolygonID StrayTrianglePolygonID = MeshDescription.GetTrianglePolygon(StrayTriangleID);
	TestTrue(TEXT("Mesh is valid before corrupting it"), MeshDescription.IsValidMesh());

	MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[StrayTriangleID] = QuadPolygonID;

	FMeshDescriptionValidationResult ValidationResult;
	TestFalse(TEXT("Mesh with a disconnected polygon is valid"), MeshDescription.IsValidMesh(&ValidationResult));
	TestEqual(TEXT("Polygons with disconnected triangles"), ValidationResult.NumPolygonsWithDisconnectedTriangles, 1);
	TestEqual(TEXT("Polygons without triangles"), ValidationResult.NumPolygonsWithoutTriangles, 1);
	TestEqual(TEXT("Triangles with a missing reference"), ValidationResult.NumTrianglesWithMissingReference, 0);

	FMeshDescriptionRepairResult Result;
	TestTrue(TEXT("Repair succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestEqual(TEXT("Triangles removed"), Result.NumTrianglesRemoved, 3);
	TestEqual(TEXT("Polygons removed"), Result.NumPolygonsRemoved, 2);
	TestEqual(TEXT("Triangles rewired"), Result.NumTrianglesRewired, 0);

	TestTrue(TEXT("Connected polygon survives"), MeshDescription.IsPolygonValid(ValidQuadPolygonID));
	TestFalse(TEXT("Disconnected polygon survives"), MeshDescription.IsPolygonValid(QuadPolygonID));
	TestFalse(TEXT("Emptied polygon survives"), MeshDescription.IsPolygonValid(StrayTrianglePolygonID));
	TestEqual(TEXT("Triangle count"), MeshDescription.Triangles().Num(), 2);
	TestEqual(TEXT("Perimeter of the connected polygon"), MeshDescription.GetPolygonPerimeterVertexInstances(ValidQuadPolygonID).Num(), 4);

	// A fan around an interior vertex is a single patch.
	FTriangleID FanTriangleIDs[3];
	for (int32 FanIndex = 0; FanIndex < 3; ++FanIndex)
	{
		const FVertexID FanVertices[3] = { Vertices[5], Vertices[FanIndex], Vertices[(FanIndex + 1) % 3] };
		FanTriangleIDs[FanIndex] = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, FanVertices);
	}
	const FPolygonID FanPolygonID = MeshDescription.GetTrianglePolygon(FanTriangleIDs[0]);
	MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[FanTriangleIDs[1]] = FanPolygonID;
	MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[FanTriangleIDs[2]] = FanPolygonID;

	FMeshDescriptionValidationResult FanValidationResult;
	MeshDescription.IsValidMesh(&FanValidationResult);
	TestEqual(TEXT("Disconnected polygons with a fan"), FanValidationResult.NumPolygonsWithDisconnectedTriangles, 0);
	TestEqual(TEXT("Polygons the fan triangles left"), FanValidationResult.NumPolygonsWithoutTriangles, 2);

	// A ring of triangles between an outer and an inner triangle is connected, but has a hole.
	const int32 RingCorners[6][3] = { { 0, 1, 3 }, { 1, 4, 3 }, { 1, 2, 4 }, { 2, 5, 4 }, { 2, 0, 5 }, { 0, 3, 5 } };
	FPolygonID RingPolygonID;
	for (const int32* const Corners : RingCorners)
	{
		const FVertexID RingVertices[3] = { Vertices[Corners[0]], Vertices[Corners[1]], Vertices[Corners[2]] };
		const FTriangleID RingTriangleID = UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, RingVertices);
		if (RingPolygonID == INDEX_NONE)
		{
			RingPolygonID = MeshDescription.GetTrianglePolygon(RingTriangleID);
		}
		MeshDescription.TriangleAttributes().GetAttributesRef<FPolygonID>(MeshAttribute::Triangle::PolygonIndex)[RingTriangleID] = RingPolygonID;
	}

	FMeshDescriptionValidationResult RingValidationResult;
	MeshDescription.IsValidMesh(&RingValidationResult);
	TestEqual(TEXT("Disconnected polygons with a ring"), RingValidationResult.NumPolygonsWithDisconnectedTriangles, 1);

	TestTrue(TEXT("Repair of the ring succeeds"), MeshDescription.TryToRepairInvalidMesh(&Result));
	TestFalse(TEXT("Ring polygon survives"), MeshDescription.IsPolygonValid(RingPolygonID));
	TestTrue(TEXT("Fan polygon survives"), MeshDescription.IsPolygonValid(FanPolygonID));
	TestEqual(TEXT("Ring triangles removed"), Result.NumTrianglesRemoved, 6);

	return true;
}

/** A mesh whose containers and attribute arrays disagree is reported and left alone. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDescriptionRepairStorageErrorsTest, TEXT("System.MeshDescription.Repair.StorageErrors"),
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMeshDescriptionRepairStorageErrorsTest::RunTest(const FString& Parameters)
{
	FMeshDescription MeshDescription;
	const FPolygonGroupID PolygonGroupID = MeshDescription.CreatePolygonGroup();

	FVertexID Vertices[3];
	for (FVertexID& VertexID : Vertices)
	{
		VertexID = MeshDescription.CreateVertex();
	}
	UE::MeshDescriptionRepairTests::CreateTriangle(MeshDescription, PolygonGroupID, Vertices);
	TestTrue(TEXT("Mesh is valid before corrupting it"), MeshDescription.IsValidMesh());

	const auto TestStorageError = [this](FMeshDescription& CorruptedMeshDescription, const TCHAR* const What)
	{
		FMeshDescriptionValidationResult ValidationResult;
		TestFalse(FString::Printf(TEXT("Mesh with %s is valid"), What), CorruptedMeshDescription.IsValidMesh(&ValidationResult));
		TestTrue(FString::Printf(TEXT("Storage errors with %s"), What), ValidationResult.bHasStorageErrors);

		FMeshDescriptionRepairResult Result;
		TestFalse(FString::Printf(TEXT("Repair with %s succeeds"), What), CorruptedMeshDescription.TryToRepairInvalidMesh(&Result));
		TestFalse(FString::Printf(TEXT("Repair with %s reports changes"), What), Result.HasChanges());
		TestEqual(FString::Printf(TEXT("Triangle count with %s"), What), CorruptedMeshDescription.Triangles().Num(), 1);
	};

	{
		FMeshDescription CorruptedMeshDescription = MeshDescription;
		CorruptedMeshDescription.VertexInstanceAttributes().SetNumElements(CorruptedMeshDescription.VertexInstances().GetArraySize() + 1);
		TestStorageError(CorruptedMeshDescription, TEXT("too many vertex instance attributes"));
	}
	{
		FMeshDescription CorruptedMeshDescription = MeshDescription;
		CorruptedMeshDescription.TriangleAttributes().SetNumElements(0);
		TestStorageError(CorruptedMeshDescription, TEXT("too few triangle attributes"));
	}
	{
		FMeshDescription CorruptedMeshDescription = MeshDescription;
		CorruptedMeshDescription.EdgeAttributes().SetAttributeChannelCount(MeshAttribute::Edge::VertexIndex, 0);
		TestStorageError(CorruptedMeshDescription, TEXT("no edge vertex channel"));
	}
	{
		FMeshDescription CorruptedMeshDescription = MeshDescription;
		CorruptedMeshDescription.VertexAttributes().UnregisterAttribute(MeshAttribute::Vertex::Position);
		TestStorageError(CorruptedMeshDescription, TEXT("no vertex positions"));
	}
	{
		// The triangles have no UV channel to reference this UV.
		FMeshDescription CorruptedMeshDescription = MeshDescription;
		CorruptedMeshDescription.CreateUV();
		TestStorageError(CorruptedMeshDescription, TEXT("an unreferenced UV channel"));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
