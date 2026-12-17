// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "GroomAssetPSOPrecache.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGroomAssetPSOPrecacheParamsTest, "System.Plugins.HairStrands.PSOPrecache.AssetParamsMovable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FGroomAssetPSOPrecacheParamsTest::RunTest(const FString& Parameters)
{
	const FPSOPrecacheParams AssetParams = UE::Groom::Private::MakeAssetPSOPrecacheParams();
	TestTrue(TEXT("Groom asset precache params are movable"), AssetParams.IsMoveable());

	// Same key as the skeletal and static mesh asset precache, so the requests merge with a movable groom component's.
	FPSOPrecacheParams MovableParams;
	MovableParams.SetMovable(IsMovableForPSOPrecache(EComponentMobility::Movable));
	TestTrue(TEXT("Groom asset precache key equals the default movable key"), AssetParams == MovableParams);
	TestEqual(TEXT("Groom asset precache key hash equals the default movable key hash"), GetTypeHash(AssetParams), GetTypeHash(MovableParams));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
