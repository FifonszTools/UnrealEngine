// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshLODResources.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Pins the bytes FStaticMeshLODResources::Serialize writes for an inline LOD built by hand, in the editor's format and
 * in the format of an archive that filters editor-only data with the ray tracing resources stripped, and checks that
 * loading those bytes and saving again gives the same bytes. The LOD is built from fixed data, not by the mesh build,
 * so the pinned bytes change only when the LOD's serialized format does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshLODResourcesSerializeTest, "Editor.Meshes.StaticMesh.SerializedLODBytes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

namespace UE::Private::StaticMeshLODResourcesSerializeTest
{

/** One section of two triangles over four vertices, with one UV channel, vertex colors, samplers and a wedge map. */
void BuildLOD(FStaticMeshLODResources& LOD, FStaticMeshLODEditorData& EditorData)
{
	const TArray<FVector3f> Positions = { { 0.0f, 0.0f, 0.0f }, { 100.0f, 0.0f, 0.0f }, { 100.0f, 50.0f, 0.0f }, { 0.0f, 50.0f, 10.0f } };
	const FVector2f UVs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 0.5f }, { 0.0f, 0.5f } };

	LOD.VertexBuffers.PositionVertexBuffer.Init(Positions, /*bInNeedsCPUAccess=*/ true);
	LOD.VertexBuffers.StaticMeshVertexBuffer.Init(Positions.Num(), /*InNumTexCoords=*/ 1, /*bNeedsCPUAccess=*/ true);
	TArray<FColor> Colors;
	for (int32 VertexIndex = 0; VertexIndex < Positions.Num(); ++VertexIndex)
	{
		LOD.VertexBuffers.StaticMeshVertexBuffer.SetVertexTangents(VertexIndex, FVector3f(1.0f, 0.0f, 0.0f), FVector3f(0.0f, 1.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f));
		LOD.VertexBuffers.StaticMeshVertexBuffer.SetVertexUV(VertexIndex, 0, UVs[VertexIndex]);
		Colors.Add(FColor(uint8(10 * VertexIndex), uint8(20 * VertexIndex), uint8(30 * VertexIndex), 255));
	}
	LOD.VertexBuffers.ColorVertexBuffer.InitFromColorArray(Colors);
	LOD.IndexBuffer.SetIndices({ 0, 1, 2, 0, 2, 3 }, EIndexBufferStride::Force16Bit);

	FStaticMeshSection& Section = LOD.Sections.AddDefaulted_GetRef();
	Section.MaterialIndex = 0;
	Section.FirstIndex = 0;
	Section.NumTriangles = 2;
	Section.MinVertexIndex = 0;
	Section.MaxVertexIndex = 3;

	LOD.SourceMeshBounds = FBoxSphereBounds(FBox(FVector(0.0, 0.0, 0.0), FVector(100.0, 50.0, 10.0)));
	LOD.MaxDeviation = 0.25f;

	LOD.AreaWeightedSectionSamplers.SetNum(LOD.Sections.Num());
	for (int32 SectionIndex = 0; SectionIndex < LOD.Sections.Num(); ++SectionIndex)
	{
		LOD.AreaWeightedSectionSamplers[SectionIndex].Init(&LOD, SectionIndex);
	}
	LOD.AreaWeightedSampler.Init(&LOD);

	EditorData.WedgeMap = { 0, 1, 2, 0, 2, 3 };
}

FStaticMeshLODSerializeParams MakeParams(FStaticMeshLODEditorData& EditorData, uint8 ClassDataStripFlags)
{
	FStaticMeshLODSerializeParams Params;
	Params.OwnerName = TEXT("StaticMeshLODResourcesSerializeTest");
	Params.ClassDataStripFlags = ClassDataStripFlags;
	Params.bAllowCPUAccess = true;
	Params.bInlined = true;
	Params.EditorData = &EditorData;
	return Params;
}

/** One way of writing the LOD, and the bytes it must give. */
struct FFormat
{
	const TCHAR* Name;
	bool bFilterEditorOnly;
	uint8 ClassDataStripFlags;
	int32 ExpectedNum;
	uint32 ExpectedCrc;
};

void Save(FStaticMeshLODResources& LOD, FStaticMeshLODEditorData& EditorData, const FFormat& Format, TArray<uint8>& OutBytes)
{
	FMemoryWriter Writer(OutBytes, /*bIsPersistent=*/ true);
	Writer.SetFilterEditorOnly(Format.bFilterEditorOnly);
	LOD.Serialize(Writer, GetTransientPackage(), /*Idx=*/ 0, MakeParams(EditorData, Format.ClassDataStripFlags));
}

} // namespace UE::Private::StaticMeshLODResourcesSerializeTest

bool FStaticMeshLODResourcesSerializeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshLODResourcesSerializeTest;

	const FFormat Formats[] =
	{
		{ TEXT("Editor"), /*bFilterEditorOnly=*/ false, /*ClassDataStripFlags=*/ 0, /*ExpectedNum=*/ 576, /*ExpectedCrc=*/ 0x6b66e7e4 },
		{ TEXT("Editor-only data filtered, ray tracing stripped"), /*bFilterEditorOnly=*/ true,
			FStaticMeshLODResources::GenerateClassStripFlags(/*bStripMinLodData=*/ false, /*bStripRayTracingResources=*/ true), /*ExpectedNum=*/ 484, /*ExpectedCrc=*/ 0xff0950cf },
	};

	for (const FFormat& Format : Formats)
	{
		TRefCountPtr<FStaticMeshLODResources> LOD = new FStaticMeshLODResources(/*bAddRef=*/ false);
		FStaticMeshLODEditorData EditorData;
		BuildLOD(*LOD, EditorData);

		TArray<uint8> Bytes;
		Save(*LOD, EditorData, Format, Bytes);
		const uint32 Crc = FCrc::MemCrc32(Bytes.GetData(), Bytes.Num());
		AddInfo(FString::Printf(TEXT("%s: %d bytes, CRC 0x%08x"), Format.Name, Bytes.Num(), Crc));
		TestEqual(FString::Printf(TEXT("%s: the LOD writes the pinned number of bytes"), Format.Name), Bytes.Num(), Format.ExpectedNum);
		TestEqual(FString::Printf(TEXT("%s: the LOD writes the pinned bytes"), Format.Name), Crc, Format.ExpectedCrc);

		TRefCountPtr<FStaticMeshLODResources> Loaded = new FStaticMeshLODResources(/*bAddRef=*/ false);
		FStaticMeshLODEditorData LoadedEditorData;
		{
			FMemoryReader Reader(Bytes, /*bIsPersistent=*/ true);
			Reader.SetFilterEditorOnly(Format.bFilterEditorOnly);
			Loaded->Serialize(Reader, GetTransientPackage(), /*Idx=*/ 0, MakeParams(LoadedEditorData, Format.ClassDataStripFlags));
			if (!TestFalse(FString::Printf(TEXT("%s: the bytes load"), Format.Name), Reader.IsError())
				|| !TestTrue(FString::Printf(TEXT("%s: loading reads all the bytes"), Format.Name), Reader.AtEnd()))
			{
				continue;
			}
		}
		TestEqual(FString::Printf(TEXT("%s, loaded: same triangle count"), Format.Name), Loaded->GetNumTriangles(), LOD->GetNumTriangles());
		TestEqual(FString::Printf(TEXT("%s, loaded: same vertex count"), Format.Name), Loaded->GetNumVertices(), LOD->GetNumVertices());
		TestTrue(FString::Printf(TEXT("%s, loaded: has vertex colors"), Format.Name), (bool)Loaded->bHasColorVertexData);
		TestEqual(FString::Printf(TEXT("%s, loaded: the wedge map is read only from the editor's format"), Format.Name),
			LoadedEditorData.WedgeMap.Num(), Format.bFilterEditorOnly ? 0 : EditorData.WedgeMap.Num());

		TArray<uint8> ResavedBytes;
		Save(*Loaded, LoadedEditorData, Format, ResavedBytes);
		TestTrue(FString::Printf(TEXT("%s: saving the loaded LOD gives the same bytes"), Format.Name), ResavedBytes == Bytes);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
