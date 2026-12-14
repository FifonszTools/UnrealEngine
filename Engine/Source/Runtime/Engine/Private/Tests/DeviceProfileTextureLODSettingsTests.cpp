// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/TextureLODSettings.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#endif

namespace UE::DeviceProfileTextureLODSettingsTests
{

/** The groups as text, to compare settings by value */
FString ExportGroups(const UTextureLODSettings& Settings)
{
	FString Result = FString::Printf(TEXT("OptionalQualityLevel=%d\n"), Settings.TextureGroupOptionalQualityLevel);
	for (const FTextureLODGroup& Group : Settings.TextureLODGroups)
	{
		FTextureLODGroup::StaticStruct()->ExportText(Result, &Group, &Group, nullptr, PPF_None, nullptr);
		Result += TEXT("\n");
	}
	return Result;
}

/** The settings the profile itself holds, ignoring a preview redirect */
UTextureLODSettings* FindOwnSettings(const UDeviceProfile& Profile)
{
#if WITH_EDITOR
	return UTextureLODSettings::FindInDeviceProfile(Profile);
#else
	// FindInDeviceProfile is editor only; RenderAssets names the settings after their profile, inside it
	return FindObjectFast<UTextureLODSettings>(const_cast<UDeviceProfile*>(&Profile), Profile.GetFName());
#endif
}

} // namespace UE::DeviceProfileTextureLODSettingsTests

/**
 * Every loaded device profile holds texture LOD settings with one group per texture group, the settings a profile
 * resolves to are its own, and the active profile's are the cached ones.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileTextureLODSettingsLoadedTest, "System.Engine.DeviceProfiles.TextureLODSettings.EveryProfileHasThem",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FDeviceProfileTextureLODSettingsLoadedTest::RunTest(const FString& Parameters)
{
	using namespace UE::DeviceProfileTextureLODSettingsTests;

	UDeviceProfileManager& Manager = UDeviceProfileManager::Get();
	TestTrue(TEXT("Profiles are loaded"), Manager.Profiles.Num() > 0);

	for (UDeviceProfile* Profile : Manager.Profiles)
	{
		const UTextureLODSettings* Own = FindOwnSettings(*Profile);
		if (!TestNotNull(*FString::Printf(TEXT("%s holds texture LOD settings"), *Profile->GetName()), Own))
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("%s has every texture group"), *Profile->GetName()), Own->TextureLODGroups.Num(), (int32)TEXTUREGROUP_MAX);
		TestTrue(*FString::Printf(TEXT("%s's settings know their profile"), *Profile->GetName()), Own->GetDeviceProfile() == Profile);
#if ALLOW_OTHER_PLATFORM_CONFIG
		if (Profile->GetPreviewProfileRedirect())
		{
			continue;
		}
#endif
		TestTrue(*FString::Printf(TEXT("%s resolves to its own settings"), *Profile->GetName()), UTextureLODSettings::GetForDeviceProfile(*Profile) == Own);
	}

	if (const UDeviceProfile* Active = Manager.GetActiveProfile())
	{
		TestTrue(TEXT("The cached active settings are the active profile's"), UTextureLODSettings::GetActive() == UTextureLODSettings::GetForDeviceProfile(*Active));
		TestNotNull(TEXT("The active profile has settings"), UTextureLODSettings::GetActive());
	}
	return true;
}

/** A profile previewing another resolves to the other's settings, and to its own again once the preview ends. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileTextureLODSettingsPreviewTest, "System.Engine.DeviceProfiles.TextureLODSettings.PreviewRedirect",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FDeviceProfileTextureLODSettingsPreviewTest::RunTest(const FString& Parameters)
{
#if ALLOW_OTHER_PLATFORM_CONFIG
	using namespace UE::DeviceProfileTextureLODSettingsTests;

	UDeviceProfileManager& Manager = UDeviceProfileManager::Get();
	UDeviceProfile* Active = Manager.GetActiveProfile();
	UDeviceProfile* Profile = nullptr;
	UDeviceProfile* Previewed = nullptr;
	for (UDeviceProfile* Candidate : Manager.Profiles)
	{
		// Leave the active profile alone, and any profile already previewing another
		if (Candidate == Active || Candidate->GetPreviewProfileRedirect())
		{
			continue;
		}
		(Profile ? Previewed : Profile) = Candidate;
		if (Previewed)
		{
			break;
		}
	}
	if (!Profile || !Previewed)
	{
		AddError(TEXT("At least three device profiles must be loaded"));
		return false;
	}

	UTextureLODSettings* Own = FindOwnSettings(*Profile);
	Profile->SetPreviewProfileRedirect(Previewed);
	TestTrue(TEXT("A previewing profile resolves to the previewed profile's settings"), UTextureLODSettings::GetForDeviceProfile(*Profile) == FindOwnSettings(*Previewed));
	TestTrue(TEXT("The settings it holds stay its own"), FindOwnSettings(*Profile) == Own);
	Profile->SetPreviewProfileRedirect(nullptr);
	TestTrue(TEXT("After the preview it resolves to its own settings"), UTextureLODSettings::GetForDeviceProfile(*Profile) == Own);

	// The cached active settings follow a redirect of the active profile at once, before the manager announces a preview
	if (Active)
	{
		const UDeviceProfile* ActiveRedirect = Active->GetPreviewProfileRedirect();
		Active->SetPreviewProfileRedirect(Previewed);
		TestTrue(TEXT("The cached active settings follow the active profile's redirect"), UTextureLODSettings::GetActive() == FindOwnSettings(*Previewed));
		Active->SetPreviewProfileRedirect(ActiveRedirect);
		TestTrue(TEXT("The cached active settings return with the redirect"), UTextureLODSettings::GetActive() == UTextureLODSettings::GetForDeviceProfile(*Active));
	}
#else
	AddInfo(TEXT("This build has no other platform config to preview"));
#endif
	return true;
}

/** Reloading a profile's config reloads its texture LOD settings in place, to the same values as when it was created. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileTextureLODSettingsReloadTest, "System.Engine.DeviceProfiles.TextureLODSettings.ReloadKeepsGroups",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FDeviceProfileTextureLODSettingsReloadTest::RunTest(const FString& Parameters)
{
	using namespace UE::DeviceProfileTextureLODSettingsTests;

	UDeviceProfile* Profile = UDeviceProfileManager::Get().GetActiveProfile();
	UTextureLODSettings* Settings = Profile ? FindOwnSettings(*Profile) : nullptr;
	if (!TestNotNull(TEXT("The active profile has settings"), Settings))
	{
		return false;
	}

	// As before device profiles stopped holding the groups, a reload sets what the section lists and leaves the rest
	// in memory; so reloading unchanged settings gives the same groups, all of them
#if WITH_EDITOR
	int32 NumLoads = 0;
	const FDelegateHandle Handle = UTextureLODSettings::OnDeviceProfileSettingsLoaded().AddLambda([Profile, &NumLoads](const UDeviceProfile& Loaded)
	{
		NumLoads += &Loaded == Profile ? 1 : 0;
	});
#endif

	const FString Before = ExportGroups(*Settings);
	Profile->ReloadConfig();
#if WITH_EDITOR
	TestEqual(TEXT("Reloading the profile reloads its settings once"), NumLoads, 1);
#endif
	TestTrue(TEXT("The reloaded profile holds the same settings object"), FindOwnSettings(*Profile) == Settings);
	TestEqual(TEXT("Reloading reads the groups the profile was created with"), ExportGroups(*Settings), Before);
	TestEqual(TEXT("The reloaded settings have every texture group"), Settings->TextureLODGroups.Num(), (int32)TEXTUREGROUP_MAX);

#if WITH_EDITOR
	// A reload of one of the profile's own properties leaves the settings alone, edits in memory included
	NumLoads = 0;
	Profile->ReloadConfig(nullptr, nullptr, UE::LCPF_None, FindFProperty<FProperty>(UDeviceProfile::StaticClass(), GET_MEMBER_NAME_CHECKED(UDeviceProfile, DeviceType)));
	TestEqual(TEXT("Reloading one property of the profile leaves its settings alone"), NumLoads, 0);

	UTextureLODSettings::OnDeviceProfileSettingsLoaded().Remove(Handle);
#endif
	return true;
}

/**
 * A profile created for another, non-confidential platform has its texture LOD settings read from that platform's
 * hierarchy: they load while the manager still has the profile's ConfigPlatform set, which it clears afterwards.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileTextureLODSettingsPlatformTest, "System.Engine.DeviceProfiles.TextureLODSettings.LoadFromProfilePlatform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDeviceProfileTextureLODSettingsPlatformTest::RunTest(const FString& Parameters)
{
#if ALLOW_OTHER_PLATFORM_CONFIG && WITH_EDITOR
	if (FPlatformProperties::RequiresCookedData())
	{
		AddInfo(TEXT("A cooked build reads one platform's config"));
		return true;
	}
	// Android is not confidential, so the manager keeps no ConfigPlatform on its profiles once created
	const FString ProfileName = MakeUniqueObjectName(GetTransientPackage(), UDeviceProfile::StaticClass(), TEXT("DPTexLODPlatformTest")).ToString();
	FString PlatformAtLoad = TEXT("<not loaded>");
	const FDelegateHandle Handle = UTextureLODSettings::OnDeviceProfileSettingsLoaded().AddLambda([&ProfileName, &PlatformAtLoad](const UDeviceProfile& Loaded)
	{
		if (Loaded.GetName() == ProfileName)
		{
			const UTextureLODSettings* Settings = UTextureLODSettings::FindInDeviceProfile(Loaded);
			const TCHAR* Platform = Settings ? Settings->GetConfigOverridePlatform() : nullptr;
			PlatformAtLoad = Platform ? Platform : TEXT("");
		}
	});
	UDeviceProfile* Profile = UDeviceProfileManager::Get().CreateProfile(ProfileName, TEXT("Android"), TEXT(""), TEXT("Android"));
	UTextureLODSettings::OnDeviceProfileSettingsLoaded().Remove(Handle);

	if (TestNotNull(TEXT("The profile is created"), Profile))
	{
		TestEqual(TEXT("Its settings load from the profile's platform hierarchy"), PlatformAtLoad, FString(TEXT("Android")));
		TestTrue(TEXT("The manager then clears the platform, so the profile saves to the default config"), Profile->ConfigPlatform.IsEmpty());
	}
#else
	AddInfo(TEXT("This build has no other platform config, or no editor to report the load"));
#endif
	return true;
}

#if WITH_EDITOR
/** Each target platform cooks with the texture LOD settings of its cooking device profile. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeviceProfileTextureLODSettingsTargetPlatformsTest, "System.Engine.DeviceProfiles.TextureLODSettings.TargetPlatformsUseTheirProfile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDeviceProfileTextureLODSettingsTargetPlatformsTest::RunTest(const FString& Parameters)
{
	UDeviceProfileManager& Manager = UDeviceProfileManager::Get();
	int32 NumChecked = 0;
	for (ITargetPlatform* Platform : GetTargetPlatformManagerRef().GetTargetPlatforms())
	{
		const UDeviceProfile* CookingProfile = Manager.FindProfile(Platform->CookingDeviceProfileName(), false);
		const UTextureLODSettings* Settings = CookingProfile ? UTextureLODSettings::GetForDeviceProfile(*CookingProfile) : nullptr;
		if (!Settings)
		{
			continue;
		}
		TestTrue(*FString::Printf(TEXT("%s cooks with %s's texture LOD settings"), *Platform->PlatformName(), *CookingProfile->GetName()),
			&Platform->GetTextureLODSettings() == Settings);
		++NumChecked;
	}
	TestTrue(TEXT("At least one target platform has a cooking profile"), NumChecked > 0);
	return true;
}
#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
