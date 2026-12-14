// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/DataDrivenPlatformInfoRegistry.h"
#include "PerQualityLevelProperties.h"
#include "PlatformInfo.h"

// PerPlatformOverrideMapping turns the per-platform overrides of an asset, keyed by platform or platform group name,
// into the quality levels those platforms map to. It finds the platforms of a group in the data driven platform
// infos. These tests check that against DesktopPlatform's list of platform groups, which it used before.

namespace PerQualityLevelPlatformGroupTest
{
	/** The platform group names of the true platforms in the data driven platform info registry. */
	TSet<FName> GetRegistryGroupNames()
	{
		TSet<FName> GroupNames;
		for (const FDataDrivenPlatformInfo* Info : FDataDrivenPlatformInfoRegistry::GetSortedPlatformInfos(EPlatformInfoType::TruePlatformsOnly))
		{
			if (!Info->PlatformGroupName.IsNone())
			{
				GroupNames.Add(Info->PlatformGroupName);
			}
		}
		return GroupNames;
	}
}

// Catches: a platform group that DesktopPlatform knows but no true platform in the registry names. PerPlatformOverrideMapping
// would then read that group's name as a single platform, and the cooked per-quality-level values of assets with an
// override for that group would change. The reverse is allowed: the registry also has the groups of platforms whose
// target platform module is not on this machine, which DesktopPlatform leaves out.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerQualityLevelPlatformGroupNamesTest,
	"System.Engine.PerQualityLevel.PlatformGroups.DesktopPlatformGroupsAreRegistryGroups",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FPerQualityLevelPlatformGroupNamesTest::RunTest(const FString& Parameters)
{
	// PlatformInfo fills its group list as the target platforms load.
	GetTargetPlatformManagerRef().GetTargetPlatforms();

	TSet<FName> DesktopPlatformGroupNames;
	for (FName GroupName : PlatformInfo::GetAllPlatformGroupNames())
	{
		DesktopPlatformGroupNames.Add(GroupName);
	}
	const TSet<FName> RegistryGroupNames = PerQualityLevelPlatformGroupTest::GetRegistryGroupNames();

	TestTrue(TEXT("There is at least one DesktopPlatform group"), DesktopPlatformGroupNames.Num() > 0);
	for (FName GroupName : DesktopPlatformGroupNames)
	{
		TestTrue(*FString::Printf(TEXT("DesktopPlatform group %s is a group in the registry"), *GroupName.ToString()), RegistryGroupNames.Contains(GroupName));
	}
	return true;
}

// Catches: a platform group name that is read as a single platform instead of as all the platforms of the group.
// There is no Engine ini for a group, so it would map to no quality levels.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerQualityLevelPlatformGroupMappingTest,
	"System.Engine.PerQualityLevel.PlatformGroups.MappingIsUnionOfPlatforms",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FPerQualityLevelPlatformGroupMappingTest::RunTest(const FString& Parameters)
{
	int32 NumGroupsWithLevels = 0;
	for (FName GroupName : PerQualityLevelPlatformGroupTest::GetRegistryGroupNames())
	{
		FSupportedQualityLevelArray Expected;
		for (const FDataDrivenPlatformInfo* Info : FDataDrivenPlatformInfoRegistry::GetSortedPlatformInfos(EPlatformInfoType::TruePlatformsOnly))
		{
			if (Info->PlatformGroupName == GroupName)
			{
				FString PlatformName = Info->IniPlatformName.ToString();
				Expected.Append(QualityLevelProperty::PerPlatformOverrideMapping(PlatformName));
			}
		}

		FString GroupNameString = GroupName.ToString();
		const FSupportedQualityLevelArray Actual = QualityLevelProperty::PerPlatformOverrideMapping(GroupNameString);

		const FString What = FString::Printf(TEXT("Quality levels of group %s"), *GroupName.ToString());
		TestEqual(*(What + TEXT(" count")), Actual.Num(), Expected.Num());
		TestTrue(*(What + TEXT(" match its platforms")), Actual.Includes(Expected) && Expected.Includes(Actual));
		TestEqual(*(What + TEXT(": the name is not changed")), GroupNameString, GroupName.ToString());
		NumGroupsWithLevels += Expected.Num() > 0 ? 1 : 0;
	}

	// Without a group that maps to some level, a group read as a single platform (no levels) would pass the loop.
	TestTrue(TEXT("At least one platform group maps to a quality level"), NumGroupsWithLevels > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
