// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AI/Navigation/NavCollisionBase.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshExtension.h"
#include "Misc/AutomationTest.h"
#include "PhysicsEngine/BodySetup.h"
#include "StaticMeshEngineData.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#include "EditorFramework/ThumbnailInfo.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

// FStaticMeshEngineData and IStaticMeshExtension read and write the same light map settings.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshEngineDataAccessorsTest, "System.Engine.StaticMesh.EngineDataAccessors",
	EAutomationTestFlags::EngineFilter | EAutomationTestFlags_ApplicationContextMask)

bool FStaticMeshEngineDataAccessorsTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	FStaticMeshEngineData& EngineData = Mesh->GetPartial<FStaticMeshEngineData>();
	IStaticMeshExtension* Extension = Cast<IStaticMeshExtension>(Mesh);
	if (!TestNotNull(TEXT("The mesh has an IStaticMeshExtension"), Extension))
	{
		return false;
	}
	TestEqual(TEXT("The extension is the Engine partial"), static_cast<void*>(Extension), static_cast<void*>(static_cast<IStaticMeshExtension*>(&EngineData)));

	EngineData.SetLightMapResolution(64);
	EngineData.SetLightMapCoordinateIndex(2);
	TestEqual(TEXT("The extension reads the partial's light map resolution"), Extension->GetLightMapResolution(), 64);
	TestEqual(TEXT("The extension reads the partial's light map coordinate index"), Extension->GetLightMapCoordinateIndex(), 2);

	Extension->SetLightMapResolution(128);
	Extension->SetLightMapCoordinateIndex(1);
	TestEqual(TEXT("The partial reads the extension's light map resolution"), EngineData.GetLightMapResolution(), 128);
	TestEqual(TEXT("The partial reads the extension's light map coordinate index"), EngineData.GetLightMapCoordinateIndex(), 1);

	// Callers holding a const mesh read the getters through the const partial.
	const UStaticMesh* ConstMesh = Mesh;
	TestEqual(TEXT("A const mesh reads the light map resolution"), ConstMesh->GetPartial<FStaticMeshEngineData>().GetLightMapResolution(), 128);
	TestEqual(TEXT("A const mesh reads the light map coordinate index"), ConstMesh->GetPartial<FStaticMeshEngineData>().GetLightMapCoordinateIndex(), 1);

	TestEqual(TEXT("Light map resolution name"), FStaticMeshEngineData::GetLightMapResolutionName(), FName(TEXT("LightMapResolution")));
	TestEqual(TEXT("Light map coordinate index name"), FStaticMeshEngineData::GetLightMapCoordinateIndexName(), FName(TEXT("LightMapCoordinateIndex")));
	TestEqual(TEXT("Body setup name"), FStaticMeshEngineData::GetBodySetupName(), FName(TEXT("BodySetup")));

	EngineData.SetBodySetup(nullptr);
	EngineData.CreateBodySetup();
	UBodySetup* BodySetup = EngineData.GetBodySetup();
	if (TestNotNull(TEXT("CreateBodySetup creates a body setup"), BodySetup))
	{
		TestTrue(TEXT("The body setup belongs to the mesh"), BodySetup->GetOuter() == Mesh);
		TestEqual(TEXT("The body setup blocks all"), BodySetup->DefaultInstance.GetCollisionProfileName(), UCollisionProfile::BlockAll_ProfileName);
	}
	EngineData.CreateBodySetup();
	TestTrue(TEXT("CreateBodySetup keeps an existing body setup"), EngineData.GetBodySetup() == BodySetup);

	Mesh->bHasNavigationData = true;
	TestTrue(TEXT("The partial reads the mesh's navigation data"), EngineData.IsNavigationRelevant());

	// UNavCollisionBase is abstract and ConstructNew makes nothing without the navigation system, so the test makes an object of
	// whichever concrete class the target has, and skips the check when it has none.
	UClass* NavCollisionClass = nullptr;
	for (TObjectIterator<UClass> It; It && !NavCollisionClass; ++It)
	{
		if (It->IsChildOf(UNavCollisionBase::StaticClass()) && !It->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
		{
			NavCollisionClass = *It;
		}
	}
	UNavCollisionBase* NavCollision = NavCollisionClass ? NewObject<UNavCollisionBase>(Mesh, NavCollisionClass, NAME_None, RF_Transient) : nullptr;
	if (NavCollision)
	{
		EngineData.SetNavCollision(NavCollision);
		TestTrue(TEXT("SetNavCollision stores the navigation collision"), EngineData.GetNavCollision() == NavCollision);
	}
	else
	{
		AddInfo(TEXT("No concrete navigation collision class: the clearing of an existing navigation collision isn't checked."));
	}

	EngineData.MarkAsNotHavingNavigationData();
	TestFalse(TEXT("MarkAsNotHavingNavigationData clears the navigation flag"), Mesh->bHasNavigationData);
	TestFalse(TEXT("A mesh without navigation data is no longer relevant"), EngineData.IsNavigationRelevant());
	TestNull(TEXT("MarkAsNotHavingNavigationData clears the navigation collision"), EngineData.GetNavCollision());
	EngineData.CreateNavCollision();
	TestNull(TEXT("A mesh without navigation data gets no navigation collision"), EngineData.GetNavCollision());
	if (NavCollision)
	{
		EngineData.SetNavCollision(NavCollision);
		EngineData.RecreateNavCollision();
		TestNull(TEXT("RecreateNavCollision of a mesh without navigation data leaves none"), EngineData.GetNavCollision());
	}

	// A mesh without render data has no LODs, so it lands in none of the lists.
	TArray<FString> MissingUVSets;
	TArray<FString> BadUVSets;
	TArray<FString> ValidUVSets;
	FStaticMeshEngineData::CheckLightMapUVs(Mesh, MissingUVSets, BadUVSets, ValidUVSets, false);
	TestTrue(TEXT("CheckLightMapUVs lists no LOD of a mesh without render data"), MissingUVSets.IsEmpty() && BadUVSets.IsEmpty() && ValidUVSets.IsEmpty());

	const FTransform Offset(FVector(100.0, 0.0, 0.0));
	TestTrue(TEXT("Without navigation collision the bounds are the transformed mesh bounds"), EngineData.GetNavigationBounds(Offset).Equals(Mesh->GetBounds().GetBox().TransformBy(Offset)));

#if WITH_EDITORONLY_DATA
	EngineData.SetCustomizedCollision(true);
	TestTrue(TEXT("Customized collision is set"), EngineData.GetCustomizedCollision());
	EngineData.SetCustomizedCollision(false);
	TestFalse(TEXT("Customized collision is cleared"), EngineData.GetCustomizedCollision());

	UAssetImportData* ImportData = NewObject<UAssetImportData>(Mesh, NAME_None, RF_Transient);
	EngineData.SetAssetImportData(ImportData);
	TestTrue(TEXT("Import data is set"), EngineData.GetAssetImportData() == ImportData);
	EngineData.SetAssetImportData(nullptr);
	TestNull(TEXT("Import data is cleared"), EngineData.GetAssetImportData());

	UThumbnailInfo* ThumbnailInfo = NewObject<UThumbnailInfo>(Mesh, NAME_None, RF_Transient);
	EngineData.SetThumbnailInfo(ThumbnailInfo);
	TestTrue(TEXT("Thumbnail info is set"), EngineData.GetThumbnailInfo() == ThumbnailInfo);
	EngineData.SetThumbnailInfo(nullptr);
	TestNull(TEXT("Thumbnail info is cleared"), EngineData.GetThumbnailInfo());

	TestEqual(TEXT("Import data name"), FStaticMeshEngineData::GetAssetImportDataMemberName(), FName(TEXT("AssetImportData")));
	TestEqual(TEXT("Thumbnail info name"), FStaticMeshEngineData::GetThumbnailInfoMemberName(), FName(TEXT("ThumbnailInfo")));
#endif

	Mesh->MarkAsGarbage();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
