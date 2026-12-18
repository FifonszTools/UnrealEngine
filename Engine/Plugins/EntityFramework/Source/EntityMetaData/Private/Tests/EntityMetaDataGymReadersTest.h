// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

namespace UE::EntityMetaData::Tests::GymReaders
{

/** The content every check of FEntityMetaDataGymReadersTestBase reads, built once by the test in its own folder and deleted with it. */
struct FGym
{
	/** The test's folder (a long package path): the gym and the truck map are in subfolders, and a check may save a map of its own there. */
	FString Root;
	/** The gym's folder (PrepareGym), Root/Gym. */
	FString GymFolder;
	/** The file of the gym's main map (GymMapName). */
	FString MapFilename;
	/** The file of the gym's inline map (GymInlineMapName). */
	FString InlineMapFilename;
	/** The truck map's long package name (PrepareTruckMap, in Root/Truck); empty when the plugins it uses are not enabled. */
	FString TruckMapPackage;
	/** The path of the truck map's prefab; empty with TruckMapPackage. */
	FString TruckPrefabPath;
};

} // namespace UE::EntityMetaData::Tests::GymReaders

/**
 * The base of the test that reads the gym without changing it on disk (Gym.ReadersMatchLoading): every check is a member, defined in the
 * file of the area it checks, and run in turn on the one gym the test builds (UE::EntityMetaData::Tests::GymReaders::FGym). A check returns
 * false when it stopped at a failed condition (UTEST_*), which ends that check only. The test changes no gym file: a check that saves a
 * prefab or a map of the gym needs a gym of its own, in a test of its own.
 */
class FEntityMetaDataGymReadersTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataGymReadersTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

	using FGym = UE::EntityMetaData::Tests::GymReaders::FGym;

	/** EntityMetaDataGymReadersTest.cpp */
	bool CheckGymMatchesLoading(const FGym& Gym);
	/** EntityMetaDataGymReadersTest.cpp */
	bool CheckNodeReadersMatchLoading(const FGym& Gym);
	bool CheckNodeReadersPathAndClassMatchLoading(const FGym& Gym);
	/** EntityMetaDataReportsTest.cpp */
	bool CheckEntityLevelsReport(const FGym& Gym);
	/** EntityMetaDataComposeStructureTest.cpp */
	bool CheckResolvedStructureMatchesLiveTree(const FGym& Gym);
	/** EntityMetaDataReportsTest.cpp */
	bool CheckStructureRecordMatchesLiveTree(const FGym& Gym);
	/** EntityMetaDataVisualizationTest.cpp */
	bool CheckVisualizationRecordMatchesLive(const FGym& Gym);
	/** EntityMetaDataVisualizationTest.cpp */
	bool CheckVisualizationMatchesLoading(const FGym& Gym);
	/** EntityMetaDataComposedRecordTest.cpp */
	bool CheckLevelComponentOperations(const FGym& Gym);
	/** EntityMetaDataPrefabComposeTest.cpp */
	bool CheckPrefabRecordIsSparse(const FGym& Gym);
	/** EntityMetaDataGymReadersTest.cpp */
	bool CheckPackageTables(const FGym& Gym);
	/** EntityMetaDataComposeStructureTest.cpp */
	bool CheckStaleRecordTypesAndProperties(const FGym& Gym);
	bool CheckStaleRecordPropagatesToInstances(const FGym& Gym);
	/** EntityMetaDataGymReadersTest.cpp */
	bool CheckReadWithoutLoading(const FGym& Gym);
};

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
