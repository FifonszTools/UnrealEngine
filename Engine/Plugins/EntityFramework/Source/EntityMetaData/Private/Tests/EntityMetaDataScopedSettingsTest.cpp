// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Tests/EntityMetaDataTestUtils.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"

namespace UE::EntityMetaData::Tests::ScopedSettings
{
	static bool bProbe = false;
	static const TCHAR* ProbeName = TEXT("SceneGraph.EntityMetaData.Test.ScopedBoolCVarProbe");
	static FAutoConsoleVariableRef CVarProbe(ProbeName, bProbe, TEXT("Probe for the FScopedBoolCVar test; not read by anything."));

	static uint32 SetBy(const IConsoleVariable& InVariable)
	{
		return uint32(InVariable.GetFlags() & ECVF_SetByMask);
	}

	/**
	 * The probe with no value set at a priority higher than its constructor's, so the test is re-runnable after a failed run. Never
	 * Unset(ECVF_SetByMask), which drops the constructor's value too.
	 */
	static IConsoleVariable& ResetProbe()
	{
		IConsoleVariable& Variable = *IConsoleManager::Get().FindConsoleVariable(ProbeName);
		Variable.Unset(ECVF_SetByConsole);
		Variable.Unset(ECVF_SetByCode);
		Variable.Unset(ECVF_SetByProjectSetting);
		return Variable;
	}
}

/**
 * FScopedBoolCVar (the twin of the content commands' FScopedBoolSetting) restores value and priority: over a lower priority, the value and
 * priority come back and a later set at that priority applies; over someone else's code priority value, that value comes back; under a
 * higher priority (the console) nothing is recorded at code priority, so no stale value surfaces once the console value is removed;
 * nested scopes restore in order. Each case guards one part of the restore: cases 1 and 4 that a value set over a lower priority is removed
 * rather than set again at code priority, case 2 that someone else's code priority value is set back rather than removed, case 3 that no
 * set is attempted under a higher priority.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataScopedBoolCVarTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".TestUtils.ScopedBoolCVar", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataScopedBoolCVarTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::Utils;
	using namespace UE::EntityMetaData::Tests::ScopedSettings;
	ON_SCOPE_EXIT
	{
		ResetProbe();
	};
	// A set attempted under the console's priority would be refused and reported by the console manager: the checks below decide, not the report
	AddExpectedError(TEXT("ScopedBoolCVarProbe"), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("ScopedBoolCVarProbe"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// 1. Lower priority: value and priority come back, and a later set at that priority applies
	{
		IConsoleVariable& Variable = ResetProbe();
		Variable.Set(false, ECVF_SetByProjectSetting);
		{
			const FScopedBoolCVar Scope(ProbeName, true);
			TestTrue(TEXT("1: applied over a project setting"), Scope.bApplied);
			TestEqual(TEXT("1: code priority inside the scope"), SetBy(Variable), uint32(ECVF_SetByCode));
		}
		TestFalse(TEXT("1: value restored"), Variable.GetBool());
		TestEqual(TEXT("1: priority restored"), SetBy(Variable), uint32(ECVF_SetByProjectSetting));
		Variable.Set(true, ECVF_SetByProjectSetting);
		TestTrue(TEXT("1: a later project setting applies"), Variable.GetBool());
	}

	// 2. Code priority owned by someone else: their value stays at code priority
	{
		IConsoleVariable& Variable = ResetProbe();
		Variable.Set(true, ECVF_SetByProjectSetting);
		Variable.Set(false, ECVF_SetByCode);
		{
			const FScopedBoolCVar Scope(ProbeName, true);
			TestTrue(TEXT("2: applied over another code priority value"), Scope.bApplied);
		}
		TestFalse(TEXT("2: the other code priority value is back"), Variable.GetBool());
		TestEqual(TEXT("2: still code priority"), SetBy(Variable), uint32(ECVF_SetByCode));
	}

	// 3. Higher priority: nothing recorded at code priority
	{
		IConsoleVariable& Variable = ResetProbe();
		Variable.Set(false, ECVF_SetByProjectSetting);
		Variable.Set(false, ECVF_SetByConsole);
		{
			const FScopedBoolCVar Scope(ProbeName, true);
			TestFalse(TEXT("3: not applied under a console value"), Scope.bApplied);
		}
		Variable.Unset(ECVF_SetByConsole);
		TestFalse(TEXT("3: no stale code priority value surfaces once the console value is gone"), Variable.GetBool());
		TestEqual(TEXT("3: back to the project setting"), SetBy(Variable), uint32(ECVF_SetByProjectSetting));
	}

	// 4. Nested scopes restore in order
	{
		IConsoleVariable& Variable = ResetProbe();
		Variable.Set(false, ECVF_SetByProjectSetting);
		{
			const FScopedBoolCVar Outer(ProbeName, true);
			{
				const FScopedBoolCVar Inner(ProbeName, false);
				TestFalse(TEXT("4: inner value"), Variable.GetBool());
			}
			TestTrue(TEXT("4: outer value back"), Variable.GetBool());
			TestEqual(TEXT("4: outer priority back"), SetBy(Variable), uint32(ECVF_SetByCode));
		}
		TestFalse(TEXT("4: original value back"), Variable.GetBool());
		TestEqual(TEXT("4: original priority back"), SetBy(Variable), uint32(ECVF_SetByProjectSetting));
	}
	return true;
}

/**
 * The package offset table, which locates the structured metadata in a package file, is compiled into this target (WITH_OFFSET_TABLE, which
 * CoreUObject defines to 1 unless the target sets it to 0). Without it no record is saved and every test that saves entity metadata content has nothing to check and says so
 * (UE_ENTITY_METADATA_SAVING_TEST_SETTINGS): this test is the one that fails then, so that a change of the build switch cannot leave the
 * suite passing on nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataOffsetTableCompiledInTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".TestUtils.OffsetTableCompiledIn", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataOffsetTableCompiledInTest::RunTest(const FString& Parameters)
{
#if WITH_OFFSET_TABLE
	return true;
#else
	AddError(TEXT("The package offset table is not compiled into this target (WITH_OFFSET_TABLE is 0): no entity metadata record is saved, and every test that saves entity metadata content checks nothing"));
	return false;
#endif
}

/**
 * The guard of the tests that replace the editor's map (Tests::Hooks::CanReplaceEditorMap) refuses while the map has unsaved changes: a new
 * blank map is accepted; with a streaming level whose package is dirty, it is refused with an error naming that package; marked dirty itself,
 * it is refused; clean again, it is accepted. Unattended (-unattended, as the automated runs start the editor) no user's work can be
 * lost: each dirty case is accepted instead, with an info naming the packages. Both answers are checked whatever the editor's own
 * unattended state, through the guard's bInUnattended overload. The map is replaced by a new blank map when the test ends.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCanReplaceEditorMapTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".TestUtils.CanReplaceEditorMapRefusesADirtyMap", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataCanReplaceEditorMapTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UPackage* WorldPackage = World != nullptr ? World->GetPackage() : nullptr;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UTEST_NOT_NULL("A new blank map", WorldPackage);
	WorldPackage->SetDirtyFlag(false);
	UTEST_TRUE("Clean: accepted", UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ false));

	// A streaming level: a world of its own in a package of its own, whose level the map lists among its levels (UWorld::GetLevels) as it
	// lists a loaded streaming level. Removed from the map before the map is replaced
	static const TCHAR* const SubLevelPackageName = TEXT("/Temp/EntityMetaDataTests/CanReplaceEditorMapSubLevel");
	UPackage* SubLevelPackage = CreatePackage(SubLevelPackageName);
	UWorld* SubLevelWorld = UWorld::CreateWorld(EWorldType::Inactive, /*bInformEngineOfWorld*/ false, TEXT("CanReplaceEditorMapSubLevel"), SubLevelPackage, /*bAddToRoot*/ false);
	UTEST_NOT_NULL("A streaming level's world", SubLevelWorld);
	ON_SCOPE_EXIT
	{
		World->RemoveLevel(SubLevelWorld->PersistentLevel);
		SubLevelWorld->DestroyWorld(/*bInformEngineOfWorld*/ false);
	};
	UTEST_TRUE("The streaming level added to the map", World->AddLevel(SubLevelWorld->PersistentLevel));
	SubLevelPackage->SetDirtyFlag(false);
	UTEST_TRUE("Clean streaming level: accepted", UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ false));
	SubLevelPackage->SetDirtyFlag(true);
	AddExpectedError(SubLevelPackageName, EAutomationExpectedErrorFlags::Contains, 1);
	const bool bDirtySubLevelAccepted = UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ false);
	TestTrue(TEXT("Dirty streaming level, unattended: accepted"), UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ true));
	SubLevelPackage->SetDirtyFlag(false);
	TestFalse(TEXT("Dirty streaming level: refused"), bDirtySubLevelAccepted);

	WorldPackage->SetDirtyFlag(true);
	AddExpectedError(TEXT("The editor's map has unsaved changes"), EAutomationExpectedErrorFlags::Contains, 1);
	const bool bDirtyAccepted = UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ false);
	TestTrue(TEXT("Dirty, unattended: accepted"), UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ true));
	WorldPackage->SetDirtyFlag(false);
	TestFalse(TEXT("Dirty: refused"), bDirtyAccepted);
	TestTrue(TEXT("Clean again: accepted"), UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this, /*bInUnattended*/ false));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
