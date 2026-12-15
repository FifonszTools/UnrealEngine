// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LevelEditorSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Editor.h"
#include "Internationalization/Text.h"
#include "LevelEditor.h"
#include "LevelEditorViewport.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "SLevelViewport.h"

#define LOCTEXT_NAMESPACE "LevelEditorSubsystemViewportRealtimeTests"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLevelEditorSubsystemViewportRealtimeOverrideTest,
	"Editor.LevelEditor.Subsystem.ViewportRealtime.WinsOverOtherOverrides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLevelEditorSubsystemViewportRealtimeOverrideTest::RunTest(const FString& Parameters)
{
	ULevelEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("Subsystem"), Subsystem))
	{
		return false;
	}

	FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>("LevelEditor");
	TSharedPtr<SLevelViewport> LevelViewport = LevelEditorModule.GetFirstActiveLevelViewport();
	if (!LevelViewport.IsValid())
	{
		AddWarning(TEXT("Skipped: there is no active level viewport."));
		return true;
	}
	FLevelEditorViewportClient& ViewportClient = LevelViewport->GetLevelViewportClient();

	// Must match the override name EditorSetViewportRealtime uses, so the test can clean up after it.
	const FText SubsystemOverrideName = NSLOCTEXT("LevelEditorSubsystem", "LevelEditorSubsystemRealtimeOverride", "Level Editor Subsystem Realtime Override");
	// Stands in for the override SLevelViewport adds in a Remote Desktop session.
	const FText OtherSystemOverrideName = LOCTEXT("OtherSystemOverride", "Viewport Realtime Test Other System");

	ON_SCOPE_EXIT
	{
		while (ViewportClient.RemoveRealtimeOverride(SubsystemOverrideName, /*bCheckMissingOverride*/ false))
		{
		}
		ViewportClient.RemoveRealtimeOverride(OtherSystemOverrideName, /*bCheckMissingOverride*/ false);
	};

	ViewportClient.AddRealtimeOverride(false, OtherSystemOverrideName);

	// Without an override of its own the subsystem used to remove nothing (and ensure), leaving the other system's override in charge.
	Subsystem->EditorSetViewportRealtime(true);
	TestTrue(TEXT("Realtime is on after EditorSetViewportRealtime(true) over another system's off override"), ViewportClient.IsRealtime());
	TestTrue(TEXT("EditorGetViewportRealtime reports realtime on"), Subsystem->EditorGetViewportRealtime());
	TestEqual(TEXT("The subsystem's override is on top"), ViewportClient.GetRealtimeOverrideMessage().ToString(), SubsystemOverrideName.ToString());

	Subsystem->EditorSetViewportRealtime(true);
	TestTrue(TEXT("Realtime stays on after a repeated EditorSetViewportRealtime(true)"), ViewportClient.IsRealtime());

	Subsystem->EditorSetViewportRealtime(false);
	const FString TopOverrideAfterOff = ViewportClient.GetRealtimeOverrideMessage().ToString();
	TestTrue(TEXT("An off override is on top after EditorSetViewportRealtime(false)"),
		TopOverrideAfterOff == SubsystemOverrideName.ToString() || TopOverrideAfterOff == OtherSystemOverrideName.ToString());
	Subsystem->EditorSetViewportRealtime(false);

	// One request replaces the earlier ones, so a single call is enough to turn realtime back on.
	Subsystem->EditorSetViewportRealtime(true);
	TestTrue(TEXT("Realtime is on again after repeated off requests and one on request"), ViewportClient.IsRealtime());

	TestTrue(TEXT("The subsystem has an override of its own"), ViewportClient.RemoveRealtimeOverride(SubsystemOverrideName, /*bCheckMissingOverride*/ false));
	TestFalse(TEXT("The subsystem keeps no more than one override of its own"), ViewportClient.HasRealtimeOverride(SubsystemOverrideName));

	return true;
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_DEV_AUTOMATION_TESTS
