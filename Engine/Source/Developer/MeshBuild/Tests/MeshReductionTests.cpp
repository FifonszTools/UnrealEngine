// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "IMeshReduction.h"
#include "Modules/ModuleManager.h"

#include "TestHarness.h"

TEST_CASE("MeshBuild::MeshReduction::NoModuleMeansNoReduction", "[MeshBuild][MeshReduction]")
{
	// The tests program doesn't contain MeshReductionInterface, as a cooker without it wouldn't
	REQUIRE_FALSE(FModuleManager::Get().ModuleExists(TEXT("MeshReductionInterface")));

	CHECK(UE::MeshBuild::FindStaticMeshReduction() == nullptr);

	// The failed load doesn't leave a module behind, so a second lookup answers the same
	CHECK_FALSE(FModuleManager::Get().IsModuleLoaded(TEXT("MeshReductionInterface")));
	CHECK(UE::MeshBuild::FindStaticMeshReduction() == nullptr);
}

#endif // WITH_LOW_LEVEL_TESTS
