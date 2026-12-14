// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "MassEntityConfigToolsTest.h"

#include "Editor.h"
#include "MassAgentComponent.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityConfigTools.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEntityConfigToolsRemoveTraitFromComponentTest
	, "AIAssistant.Toolsets.MassGameplayToolset.RemoveTrait.AgentComponentMissAndUndo"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEntityConfigToolsRemoveTraitFromComponentTest::RunTest(const FString& Parameters)
{
	const TStrongObjectPtr<UMassAgentComponent> Component(NewObject<UMassAgentComponent>(GetTransientPackage(), NAME_None, RF_Transactional));
	const FMassEntityConfig& Config = Component->GetEntityConfig();
	const UMassEntityTraitBase* Trait = UMassEntityConfigTools::AddTrait(Component.Get(), UMassConfigToolsTestTraitA::StaticClass());
	UTEST_NOT_NULL(TEXT("The component's config owns a trait"), Trait);

	const FGuid GuidBeforeRemoval = Config.GetGuid();
	UTEST_FALSE(TEXT("Removing a trait the component's config does not own reports no removal")
		, UMassEntityConfigTools::RemoveTrait(Component.Get(), UMassConfigToolsTestTraitB::StaticClass()));
	UTEST_EQUAL(TEXT("A miss leaves the config's traits alone"), Config.GetTraits().Num(), 1);
	UTEST_TRUE(TEXT("A miss leaves the config's GUID alone"), Config.GetGuid() == GuidBeforeRemoval);

	UTEST_TRUE(TEXT("Removing an owned trait reports the removal")
		, UMassEntityConfigTools::RemoveTrait(Component.Get(), UMassConfigToolsTestTraitA::StaticClass()));
	UTEST_EQUAL(TEXT("The removed trait is gone"), Config.GetTraits().Num(), 0);
	UTEST_TRUE(TEXT("A removal gives the config a new GUID"), Config.GetGuid() != GuidBeforeRemoval);

	UTEST_TRUE(TEXT("Undoing the removal succeeds"), GEditor && GEditor->UndoTransaction());
	UTEST_EQUAL(TEXT("Undo brings one trait back"), Config.GetTraits().Num(), 1);
	UTEST_TRUE(TEXT("Undo brings the removed trait instance back"), Config.GetTraits()[0] == Trait);
	UTEST_TRUE(TEXT("Undo brings the config's GUID back"), Config.GetGuid() == GuidBeforeRemoval);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEntityConfigToolsRemoveTraitFromAssetUndoTest
	, "AIAssistant.Toolsets.MassGameplayToolset.RemoveTrait.AssetUndo"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEntityConfigToolsRemoveTraitFromAssetUndoTest::RunTest(const FString& Parameters)
{
	const TStrongObjectPtr<UMassEntityConfigAsset> Asset(NewObject<UMassEntityConfigAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	const FMassEntityConfig& Config = Asset->GetConfig();
	const UMassEntityTraitBase* Trait = UMassEntityConfigTools::AddTrait(Asset.Get(), UMassConfigToolsTestTraitA::StaticClass());
	UTEST_NOT_NULL(TEXT("The asset's config owns a trait"), Trait);

	UTEST_TRUE(TEXT("Removing an owned trait reports the removal")
		, UMassEntityConfigTools::RemoveTrait(Asset.Get(), UMassConfigToolsTestTraitA::StaticClass()));
	UTEST_EQUAL(TEXT("The removed trait is gone"), Config.GetTraits().Num(), 0);

	UTEST_TRUE(TEXT("Undoing the removal succeeds"), GEditor && GEditor->UndoTransaction());
	UTEST_EQUAL(TEXT("Undo brings one trait back"), Config.GetTraits().Num(), 1);
	UTEST_TRUE(TEXT("Undo brings the removed trait instance back"), Config.GetTraits()[0] == Trait);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
