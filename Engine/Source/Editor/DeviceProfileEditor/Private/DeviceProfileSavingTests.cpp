// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreGlobals.h"
#include "DeviceProfileSaving.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/TextureLODSettings.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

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

		// Saving compares the texture groups against the backup's, so the backup holds a copy of the profile's settings
		const UTextureLODSettings* Settings = UTextureLODSettings::FindInDeviceProfile(*Profile);
		const UTextureLODSettings* BackupSettings = UTextureLODSettings::FindInDeviceProfile(*Backup);
		if (TestNotNull(TEXT("GlobalDefaults has texture LOD settings"), Settings)
			&& TestNotNull(TEXT("The backup has a copy of them"), BackupSettings))
		{
			TestTrue(TEXT("The copy is a separate object"), Settings != BackupSettings);
			TestTrue(TEXT("The copy has the profile's groups"), Settings->TextureLODGroups == BackupSettings->TextureLODGroups);
		}

		// Duplicating the profile copies its settings too: that copy is the backup's, not a second one
		TArray<UObject*> BackupInners;
		GetObjectsWithOuter(Backup, BackupInners, EGetObjectsFlags::None);
		const int32 NumSettingsCopies = BackupInners.FilterByPredicate([](const UObject* Inner) { return Inner->IsA<UTextureLODSettings>(); }).Num();
		TestEqual(TEXT("The backup holds one copy of the settings"), NumSettingsCopies, 1);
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

/**
 * A profile's section holds the profile's properties and its texture LOD settings' groups: saving writes both, and
 * keeps the file's other sections.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileEditorSaveSectionTest, "Editor.DeviceProfileEditor.SaveSectionKeepsProfileAndTextureGroups",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDeviceProfileEditorSaveSectionTest::RunTest(const FString& Parameters)
{
	const FString ConfigIniName = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation/DeviceProfileSaving/DefaultDeviceProfiles.ini"));
	// Not created through the manager, so no other system follows it: its settings are made here, where they belong
	UDeviceProfile* Profile = NewObject<UDeviceProfile>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UDeviceProfile::StaticClass(), TEXT("DeviceProfileSavingTest")));
	const FString SectionHeader = FString::Printf(TEXT("[%s DeviceProfile]"), *Profile->GetName());
	FFileHelper::SaveStringToFile(SectionHeader + TEXT("\r\nDeviceType=Stale\r\n[Unrelated]\r\nKey=Kept\r\n"), *ConfigIniName);

	UTextureLODSettings* Settings = NewObject<UTextureLODSettings>(Profile, Profile->GetFName());
	Settings->ValidateTextureLODGroups(nullptr);
	Profile->DeviceType = TEXT("SavingTestDevice");
	Profile->CVars.Add(TEXT("r.SavingTest=1"));
	Settings->TextureLODGroups[TEXTUREGROUP_World].LODBias = 7;

	const bool bSaved = UE::DeviceProfileEditor::SaveProfileSection(*Profile, ConfigIniName, false);
	TestTrue(TEXT("The section is saved"), bSaved);

	FString Saved;
	FFileHelper::LoadFileToString(Saved, *ConfigIniName);
	const int32 SectionStart = Saved.Find(SectionHeader);
	if (TestTrue(TEXT("The file has the profile's section"), SectionStart != INDEX_NONE))
	{
		int32 SectionEnd = Saved.Find(TEXT("\n["), ESearchCase::CaseSensitive, ESearchDir::FromStart, SectionStart + 1);
		const FString Section = Saved.Mid(SectionStart, SectionEnd == INDEX_NONE ? MAX_int32 : SectionEnd - SectionStart);
		TestTrue(TEXT("The section has the profile's device type"), Section.Contains(TEXT("DeviceType=SavingTestDevice")));
		TestFalse(TEXT("The section's old values are replaced"), Section.Contains(TEXT("DeviceType=Stale")));
		TestTrue(TEXT("The section has the profile's cvars"), Section.Contains(TEXT("r.SavingTest=1")));
		TestTrue(TEXT("The section has the settings' texture groups"), Section.Contains(TEXT("TextureLODGroups=")) && Section.Contains(TEXT("LODBias=7")));
	}
	TestTrue(TEXT("The file's other sections are kept"), Saved.Contains(TEXT("[Unrelated]")) && Saved.Contains(TEXT("Key=Kept")));

	IFileManager::Get().Delete(*ConfigIniName);
	Settings->MarkAsGarbage();
	Profile->MarkAsGarbage();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
