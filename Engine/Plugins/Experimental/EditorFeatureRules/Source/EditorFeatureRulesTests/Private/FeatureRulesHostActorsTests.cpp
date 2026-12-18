// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Framework/Docking/TabManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"
#include "Widgets/Docking/SDockTab.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRules::Tests::HostActors
{
	static const FName PlacementBrowserTab(TEXT("PlacementBrowser"));
	static const FName WorldSettingsTab(TEXT("WorldSettingsTab"));
}

BEGIN_DEFINE_SPEC(FFeatureRulesHostActorsSpec, "Editor.FeatureRules.HostActors", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	static TSharedPtr<FTabManager> GetLevelEditorTabManager()
	{
		const TSharedPtr<SDockTab> LevelEditorTab = FGlobalTabmanager::Get()->FindExistingLiveTab(FTabId(TEXT("LevelEditor")));
		return LevelEditorTab.IsValid() ? FGlobalTabmanager::Get()->GetTabManagerForMajorTab(LevelEditorTab) : nullptr;
	}

	bool HasOwnedEntry(const TCHAR* Prefix)
	{
		return UE::EditorFeatureRulesTests::GetFeatureRules().FindOwnedEntries().ContainsByPredicate([Prefix](const FString& Entry) { return Entry.StartsWith(Prefix); });
	}
END_DEFINE_SPEC(FFeatureRulesHostActorsSpec)

void FFeatureRulesHostActorsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRules::Tests::HostActors;

	It(TEXT("denies the level editor tabs of the rule sets applied at launch and keeps the Outliner and Details"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		TestTrue(TEXT("DeniedLevelEditorTabs has PlacementBrowser"), Settings.DeniedLevelEditorTabs.Contains(PlacementBrowserTab));
		TestTrue(TEXT("DeniedLevelEditorTabs has WorldSettingsTab"), Settings.DeniedLevelEditorTabs.Contains(WorldSettingsTab));

		const TSharedPtr<FTabManager> TabManager = GetLevelEditorTabManager();
		if (!TestTrue(TEXT("level editor tab manager exists"), TabManager.IsValid()))
		{
			return;
		}

		const TSharedRef<FNamePermissionList>& PermissionList = TabManager->GetTabPermissionList();
		for (const FName TabId : Settings.DeniedLevelEditorTabs)
		{
			const bool bRuled = IsRuledAtLaunch([TabId](const UEditorFeatureRuleSet& Rules) { return Rules.DeniedLevelEditorTabs.Contains(TabId); });
			TestRuled(*this, FString::Printf(TEXT("%s allowed"), *TabId.ToString()), bRuled, PermissionList->PassesFilter(TabId));
			if (bRuled)
			{
				TestFalse(FString::Printf(TEXT("%s is open"), *TabId.ToString()), TabManager->FindExistingLiveTab(FTabId(TabId)).IsValid());
			}
		}
		TestTrue(TEXT("LevelEditorSceneOutliner allowed"), PermissionList->PassesFilter(TEXT("LevelEditorSceneOutliner")));
		TestTrue(TEXT("LevelEditorSelectionDetails allowed"), PermissionList->PassesFilter(TEXT("LevelEditorSelectionDetails")));
		// The area also denies the global tabs in the level editor's tab manager.
		const bool bAnyRuled = IsRuledAtLaunch([](const UEditorFeatureRuleSet& Rules) { return !Rules.DeniedLevelEditorTabs.IsEmpty() || !Rules.DeniedGlobalTabs.IsEmpty(); });
		TestEqual(TEXT("FindOwnedEntries reports LevelEditorTabRules"), HasOwnedEntry(TEXT("LevelEditorTabRules:")), bAnyRuled);
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
