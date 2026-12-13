// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreGlobals.h"
#include "DeviceProfileSaving.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * The editor backs up the device profiles it loaded at startup, lists the config files they save to, and notifies
 * listeners without writing anything when profiles are saved without "to defaults".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileEditorSavingTest, "Editor.DeviceProfileEditor.SavingAgainstStartupBackups",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDeviceProfileEditorSavingTest::RunTest(const FString& Parameters)
{
	if (!GIsEditor || IsRunningCommandlet())
	{
		AddInfo(TEXT("Profile backups are only made in an interactive editor."));
		return true;
	}

	UDeviceProfileManager& Manager = UDeviceProfileManager::Get();

	// The manager always loads GlobalDefaults before the editor starts, so the module's startup must have backed it up.
	UDeviceProfile* Profile = Manager.FindProfile(TEXT("GlobalDefaults"), false);
	UDeviceProfile* Backup = FindObject<UDeviceProfile>(GetTransientPackage(), TEXT("GlobalDefaults_Backup"));
	const bool bProfileLoaded = TestNotNull(TEXT("GlobalDefaults is loaded"), Profile);
	const bool bBackupMade = TestNotNull(TEXT("GlobalDefaults has a startup backup"), Backup);
	if (bProfileLoaded && bBackupMade)
	{
		TestNotEqual(TEXT("The backup is a separate object"), Backup, Profile);
		TestEqual(TEXT("The backup sits next to its profile"), Backup->GetOuter(), Profile->GetOuter());
	}

	const TArray<FString> ConfigFiles = UE::DeviceProfileEditor::GetProfileConfigFiles(Manager);
	if (TestTrue(TEXT("Profiles save to at least one config file"), ConfigFiles.Num() > 0))
	{
		TestEqual(TEXT("The generic device profile config comes first"), FPaths::GetCleanFilename(ConfigFiles[0]), FString(TEXT("DefaultDeviceProfiles.ini")));
	}

	int32 NumUpdates = 0;
	const FDelegateHandle Handle = Manager.OnManagerUpdated().AddLambda([&NumUpdates]() { ++NumUpdates; });
	UE::DeviceProfileEditor::SaveProfiles(Manager, false);
	Manager.OnManagerUpdated().Remove(Handle);
	TestEqual(TEXT("Saving without defaults notifies the listeners once"), NumUpdates, 1);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
