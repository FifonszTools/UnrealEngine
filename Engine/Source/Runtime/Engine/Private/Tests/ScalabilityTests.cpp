// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Scalability.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	int32 GetGroupCVarValue(const TCHAR* Name)
	{
		const IConsoleVariable* const CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		return CVar ? CVar->GetInt() : INDEX_NONE;
	}

	// Negative values mark groups the override leaves to the regular levels.
	Scalability::FQualityLevels MakeEmptyOverride()
	{
		Scalability::FQualityLevels Override(false);
		Override.ResolutionQuality = -1.f;
		Override.ViewDistanceQuality = -1;
		Override.AntiAliasingQuality = -1;
		Override.ShadowQuality = -1;
		Override.GlobalIlluminationQuality = -1;
		Override.ReflectionQuality = -1;
		Override.PostProcessQuality = -1;
		Override.TextureQuality = -1;
		Override.EffectsQuality = -1;
		Override.FoliageQuality = -1;
		Override.ShadingQuality = -1;
		Override.LandscapeQuality = -1;
		return Override;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScalabilityTemporaryQualityLevelsTest, "System.Engine.Scalability.TemporaryQualityLevels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FScalabilityTemporaryQualityLevelsTest::RunTest(const FString& Parameters)
{
	if (Scalability::IsTemporaryQualityLevelActive())
	{
		AddInfo(TEXT("Skipped: a temporary quality level override is already active."));
		return true;
	}

	const Scalability::FQualityLevels OriginalLevels = Scalability::GetQualityLevels();
	ON_SCOPE_EXIT
	{
		Scalability::ToggleTemporaryQualityLevels(false);
		Scalability::SetQualityLevels(OriginalLevels, true);
	};

	Scalability::FQualityLevels UserLevels = OriginalLevels;
	UserLevels.ShadowQuality = 1;
	UserLevels.TextureQuality = 1;
	Scalability::SetQualityLevels(UserLevels, true);

	Scalability::FQualityLevels ControlLevels = UserLevels;
	ControlLevels.ShadowQuality = 2;
	Scalability::SetQualityLevels(ControlLevels);
	if (!TestEqual(TEXT("Without an override, sg.ShadowQuality follows a regular set"), GetGroupCVarValue(TEXT("sg.ShadowQuality")), 2))
	{
		return false;
	}
	Scalability::SetQualityLevels(UserLevels, true);

	Scalability::FQualityLevels Override = MakeEmptyOverride();
	Override.TextureQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, Override);
	Scalability::FQualityLevels OverriddenLevels = UserLevels;
	OverriddenLevels.TextureQuality = Override.TextureQuality;
	Scalability::SetQualityLevels(OverriddenLevels, true);

	int32 BroadcastCount = 0;
	const FDelegateHandle BroadcastHandle = Scalability::OnScalabilitySettingsChanged.AddLambda([&BroadcastCount](const Scalability::FQualityLevels&)
	{
		++BroadcastCount;
	});
	ON_SCOPE_EXIT
	{
		Scalability::OnScalabilitySettingsChanged.Remove(BroadcastHandle);
	};

	Scalability::SetQualityLevels(UserLevels);
	TestEqual(TEXT("A regular set with unchanged levels does not broadcast"), BroadcastCount, 0);

	Scalability::FQualityLevels RequestedLevels = UserLevels;
	RequestedLevels.ShadowQuality = 2;
	RequestedLevels.TextureQuality = 2;
	Scalability::SetQualityLevels(RequestedLevels);

	TestEqual(TEXT("A group the override does not hold applies immediately"), GetGroupCVarValue(TEXT("sg.ShadowQuality")), 2);
	TestEqual(TEXT("A group the override holds keeps the override value"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 3);
	TestTrue(TEXT("GetQualityLevels returns the requested levels"), Scalability::GetQualityLevels() == RequestedLevels);
	TestEqual(TEXT("A regular set with changed levels broadcasts once"), BroadcastCount, 1);

	Scalability::FQualityLevels SwitchedOverride = MakeEmptyOverride();
	SwitchedOverride.ShadowQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, SwitchedOverride);
	Scalability::FQualityLevels SwitchedOverriddenLevels = RequestedLevels;
	SwitchedOverriddenLevels.ShadowQuality = SwitchedOverride.ShadowQuality;
	Scalability::SetQualityLevels(SwitchedOverriddenLevels, true);
	TestTrue(TEXT("Switching overrides keeps the requested levels"), Scalability::GetQualityLevels() == RequestedLevels);

	Scalability::FQualityLevels SwitchedRequestedLevels = RequestedLevels;
	SwitchedRequestedLevels.ShadowQuality = 1;
	SwitchedRequestedLevels.TextureQuality = 1;
	Scalability::SetQualityLevels(SwitchedRequestedLevels);
	TestEqual(TEXT("A group the new override holds keeps the override value"), GetGroupCVarValue(TEXT("sg.ShadowQuality")), 3);
	TestEqual(TEXT("A group the new override releases follows a regular set"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 1);

	Scalability::ToggleTemporaryQualityLevels(false);
	TestEqual(TEXT("Ending the override applies the requested sg.ShadowQuality"), GetGroupCVarValue(TEXT("sg.ShadowQuality")), 1);
	TestEqual(TEXT("Ending the override keeps the requested sg.TextureQuality"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScalabilityTemporaryQualityLevelsDirectWriteTest, "System.Engine.Scalability.TemporaryQualityLevelsDirectWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FScalabilityTemporaryQualityLevelsDirectWriteTest::RunTest(const FString& Parameters)
{
	if (Scalability::IsTemporaryQualityLevelActive())
	{
		AddInfo(TEXT("Skipped: a temporary quality level override is already active."));
		return true;
	}

	IConsoleVariable* const CVarAntiAliasingQuality = IConsoleManager::Get().FindConsoleVariable(TEXT("sg.AntiAliasingQuality"));
	if (!TestNotNull(TEXT("sg.AntiAliasingQuality exists"), CVarAntiAliasingQuality))
	{
		return false;
	}

	const Scalability::FQualityLevels OriginalLevels = Scalability::GetQualityLevels();
	ON_SCOPE_EXIT
	{
		Scalability::ToggleTemporaryQualityLevels(false);
		Scalability::SetQualityLevels(OriginalLevels, true);
	};

	Scalability::FQualityLevels UserLevels = OriginalLevels;
	UserLevels.AntiAliasingQuality = 1;
	UserLevels.ShadowQuality = 1;
	UserLevels.TextureQuality = 1;
	Scalability::SetQualityLevels(UserLevels, true);

	Scalability::FQualityLevels Override = MakeEmptyOverride();
	Override.TextureQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, Override);
	Scalability::FQualityLevels OverriddenLevels = UserLevels;
	OverriddenLevels.TextureQuality = Override.TextureQuality;
	Scalability::SetQualityLevels(OverriddenLevels, true);

	CVarAntiAliasingQuality->Set(3, ECVF_SetByScalability);

	Scalability::FQualityLevels UnrelatedLevels = UserLevels;
	UnrelatedLevels.ShadowQuality = 2;
	Scalability::SetQualityLevels(UnrelatedLevels);
	TestEqual(TEXT("The changed group applies"), GetGroupCVarValue(TEXT("sg.ShadowQuality")), 2);
	TestEqual(TEXT("A direct write to an unheld group survives an unrelated regular set"), GetGroupCVarValue(TEXT("sg.AntiAliasingQuality")), 3);

	Scalability::FQualityLevels ChangedLevels = UnrelatedLevels;
	ChangedLevels.AntiAliasingQuality = 2;
	Scalability::SetQualityLevels(ChangedLevels);
	TestEqual(TEXT("A regular set that changes the group still applies"), GetGroupCVarValue(TEXT("sg.AntiAliasingQuality")), 2);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScalabilityTemporaryQualityLevelsBroadcastTest, "System.Engine.Scalability.TemporaryQualityLevelsBroadcast",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FScalabilityTemporaryQualityLevelsBroadcastTest::RunTest(const FString& Parameters)
{
	if (Scalability::IsTemporaryQualityLevelActive())
	{
		AddInfo(TEXT("Skipped: a temporary quality level override is already active."));
		return true;
	}

	const Scalability::FQualityLevels OriginalLevels = Scalability::GetQualityLevels();
	ON_SCOPE_EXIT
	{
		Scalability::ToggleTemporaryQualityLevels(false);
		Scalability::SetQualityLevels(OriginalLevels, true);
	};

	Scalability::FQualityLevels UserLevels = OriginalLevels;
	UserLevels.ShadowQuality = 1;
	UserLevels.TextureQuality = 1;
	Scalability::SetQualityLevels(UserLevels, true);

	Scalability::FQualityLevels Override = MakeEmptyOverride();
	Override.TextureQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, Override);
	Scalability::FQualityLevels OverriddenLevels = UserLevels;
	OverriddenLevels.TextureQuality = Override.TextureQuality;
	Scalability::SetQualityLevels(OverriddenLevels, true);

	int32 BroadcastCount = 0;
	const FDelegateHandle BroadcastHandle = Scalability::OnScalabilitySettingsChanged.AddLambda([&BroadcastCount](const Scalability::FQualityLevels&)
	{
		++BroadcastCount;
	});
	ON_SCOPE_EXIT
	{
		Scalability::OnScalabilitySettingsChanged.Remove(BroadcastHandle);
	};

	Scalability::FQualityLevels HeldOnlyLevels = UserLevels;
	HeldOnlyLevels.TextureQuality = 2;
	Scalability::SetQualityLevels(HeldOnlyLevels);
	TestEqual(TEXT("A change to a held group only does not broadcast"), BroadcastCount, 0);
	TestTrue(TEXT("A change to a held group only still updates the requested levels"), Scalability::GetQualityLevels() == HeldOnlyLevels);

	Scalability::FQualityLevels UnheldLevels = HeldOnlyLevels;
	UnheldLevels.ShadowQuality = 2;
	Scalability::SetQualityLevels(UnheldLevels);
	TestEqual(TEXT("A change to a group the override does not hold broadcasts once"), BroadcastCount, 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScalabilityTemporaryQualityLevelsReleasedGroupTest, "System.Engine.Scalability.TemporaryQualityLevelsReleasedGroup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FScalabilityTemporaryQualityLevelsReleasedGroupTest::RunTest(const FString& Parameters)
{
	if (Scalability::IsTemporaryQualityLevelActive())
	{
		AddInfo(TEXT("Skipped: a temporary quality level override is already active."));
		return true;
	}

	const Scalability::FQualityLevels OriginalLevels = Scalability::GetQualityLevels();
	ON_SCOPE_EXIT
	{
		Scalability::ToggleTemporaryQualityLevels(false);
		Scalability::SetQualityLevels(OriginalLevels, true);
	};

	Scalability::FQualityLevels UserLevels = OriginalLevels;
	UserLevels.ShadowQuality = 1;
	UserLevels.TextureQuality = 1;
	UserLevels.EffectsQuality = 1;
	Scalability::SetQualityLevels(UserLevels, true);

	Scalability::FQualityLevels FirstOverride = MakeEmptyOverride();
	FirstOverride.TextureQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, FirstOverride);
	Scalability::FQualityLevels FirstOverriddenLevels = UserLevels;
	FirstOverriddenLevels.TextureQuality = FirstOverride.TextureQuality;
	Scalability::SetQualityLevels(FirstOverriddenLevels, true);

	Scalability::FQualityLevels SecondOverride = MakeEmptyOverride();
	SecondOverride.ShadowQuality = 3;
	Scalability::ToggleTemporaryQualityLevels(true, SecondOverride);

	Scalability::FQualityLevels UnrelatedLevels = UserLevels;
	UnrelatedLevels.EffectsQuality = 2;
	Scalability::SetQualityLevels(UnrelatedLevels);
	TestEqual(TEXT("A newly released group keeps the previous override value through an unrelated regular set"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 3);

	Scalability::FQualityLevels SecondOverriddenLevels = UnrelatedLevels;
	SecondOverriddenLevels.ShadowQuality = SecondOverride.ShadowQuality;
	Scalability::SetQualityLevels(SecondOverriddenLevels, true);
	TestEqual(TEXT("A newly released group follows a forced apply"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 1);

	Scalability::FQualityLevels ChangedLevels = UnrelatedLevels;
	ChangedLevels.TextureQuality = 2;
	Scalability::SetQualityLevels(ChangedLevels);
	TestEqual(TEXT("A newly released group follows a request that changes it"), GetGroupCVarValue(TEXT("sg.TextureQuality")), 2);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
