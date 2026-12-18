// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMesh.h"
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#include "StaticMeshEngineData.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshImportDataTest, "System.Engine.StaticMesh.ImportData",
	EAutomationTestFlags::EngineFilter | EAutomationTestFlags_ApplicationContextMask)

bool FStaticMeshImportDataTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	FStaticMeshEngineData& EngineData = Mesh->GetPartial<FStaticMeshEngineData>();
	UTEST_NOT_NULL(TEXT("The partial created the mesh's import data"), EngineData.GetAssetImportData());
	TestTrue(TEXT("The mesh owns its import data"), EngineData.GetAssetImportData()->GetOuter() == Mesh);

	// The partial migrates already loaded tagged properties without reading extra stream bytes.
	TArray<uint8> Bytes;
	FMemoryReader Reader(Bytes);
	EngineData.SetAssetImportData(nullptr);
	EngineData.Serialize(Reader);
	TestNull(TEXT("Current assets retain an explicitly empty import data reference"), EngineData.GetAssetImportData());

	Reader.SetUEVer(FPackageFileVersion::CreateUE4Version(EUnrealEngineObjectUE4Version(VER_UE4_ASSET_IMPORT_DATA_AS_JSON - 1)));
	EngineData.Serialize(Reader);
	UTEST_NOT_NULL(TEXT("Assets predating JSON import data get an import object"), EngineData.GetAssetImportData());

	const FString SourcePath(TEXT("Models/Cube.fbx"));
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	Mesh->SourceFilePath_DEPRECATED = SourcePath;
	Mesh->SourceFileTimestamp_DEPRECATED = TEXT("2013-06-01");
	Reader.SetUEVer(FPackageFileVersion::CreateUE4Version(EUnrealEngineObjectUE4Version(VER_UE4_ADDED_FBX_ASSET_IMPORT_DATA - 1)));
	EngineData.Serialize(Reader);
	TestTrue(TEXT("The old file path was cleared"), Mesh->SourceFilePath_DEPRECATED.IsEmpty());
	TestTrue(TEXT("The old timestamp was cleared"), Mesh->SourceFileTimestamp_DEPRECATED.IsEmpty());
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	const FAssetImportInfo& Source = EngineData.GetAssetImportData()->GetSourceData();
	UTEST_EQUAL(TEXT("One legacy source file"), Source.SourceFiles.Num(), 1);
	TestTrue(TEXT("The old path survives in the import object"), Source.SourceFiles[0].RelativeFilename.Equals(SourcePath, ESearchCase::CaseSensitive));
	TestFalse(TEXT("No extra stream data needed"), Reader.IsError());
	return true;
}
#endif
