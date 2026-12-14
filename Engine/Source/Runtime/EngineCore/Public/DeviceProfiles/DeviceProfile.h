// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	DeviceProfile.h: Declares the UDeviceProfile class.
=============================================================================*/

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "DeviceProfiles/DeviceProfileMatching.h"
#include "DeviceProfile.generated.h"

#define UE_API ENGINECORE_API

struct FPropertyChangedEvent;
class UDeviceProfile;

/** What made a device profile broadcast OnConfigLoaded */
enum class EDeviceProfileConfigLoad : uint8
{
	/** ValidateProfile: the profile was just created, or its settings were changed in memory (the editor saved them) */
	Validated,
	/** ReloadConfig: the profile's section was read again */
	Reloaded,
};

DECLARE_DELEGATE(FOnCVarsUpdated);
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnDeviceProfileConfigLoaded, UDeviceProfile&, EDeviceProfileConfigLoad);
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnDeviceProfileDump, const UDeviceProfile&, FOutputDevice&);
#if ALLOW_OTHER_PLATFORM_CONFIG
DECLARE_MULTICAST_DELEGATE_OneParam(FOnDeviceProfilePreviewRedirectChanged, const UDeviceProfile&);
#endif

/**
 * A device profile: the cvars and matching rules of a device type, read from the [<Name> DeviceProfile] sections of
 * DeviceProfiles.ini. Settings of other systems kept in the same sections (the texture LOD groups of RenderAssets)
 * live in objects of those systems, which read the profile's section and follow OnConfigLoaded.
 */
UCLASS(config=DeviceProfiles, perObjectConfig, MinimalAPI)
class UDeviceProfile : public UObject
{
	GENERATED_UCLASS_BODY()

	/** The type of this profile, I.e. IOS, Windows, PS4 etc */
	UPROPERTY(VisibleAnywhere, config, Category=DeviceSettings)
	FString DeviceType;

	/** The name of the parent profile of this object */
	UPROPERTY(EditAnywhere, config, Category=DeviceSettings)
	FString BaseProfileName;

	/** Some asset types can reference Device Profiles, is this profile visible to those assets. */
	UPROPERTY(EditAnywhere, config, Category = DeviceSettings)
	uint32 bIsVisibleForAssets : 1;

	/** The parent object of this profile, it is the object matching this DeviceType with the BaseProfileName */
	UPROPERTY()
	TObjectPtr<UDeviceProfile> Parent;

	/** Flag used in the editor to determine whether the profile is visible in the property matrix */
	bool bVisible;

	/** This is not a property, it shouldn't be set by the editor */
	FString ConfigPlatform;

	/** A collection of UDeviceProfileFragment names, which can contain predefined sets of cvars */
	TArray<FString> FragmentIncludes;

public:

	/** Lets the systems with settings in this profile's section reload them too, unless one property was reloaded */
	UE_API virtual void PostReloadConfig(class FProperty* PropertyThatWasLoaded) override;

	/**
	 * Broadcast on the game thread after a profile's config is loaded and validated (when it is created) and after it is
	 * reloaded. Systems that keep settings in the profile's section load theirs then: when Reloaded, or the first time
	 * they see the profile. When Validated, settings they already hold may have been changed in memory, and are kept.
	 */
	static UE_API FOnDeviceProfileConfigLoaded& OnConfigLoaded();

	/**
	 * Broadcast by the dpdump console command, so systems with settings in a profile's section print theirs. dpdump also
	 * runs in cooked non-shipping games.
	 */
	static UE_API FOnDeviceProfileDump& OnDump();

#if ALLOW_OTHER_PLATFORM_CONFIG
	/**
	 * Broadcast on the game thread when SetPreviewProfileRedirect changes a profile's redirect, before any other
	 * notification of the preview, so systems that cache the active profile's settings can refresh them first.
	 */
	static UE_API FOnDeviceProfilePreviewRedirectChanged& OnPreviewProfileRedirectChanged();
#endif

	/** The collection of CVars which is set from this profile */
	UPROPERTY(EditAnywhere, config, Category=ConsoleVariables)
	TArray<FString> CVars;

	/** An array of conditions to test against and fragment names to select. */
	UPROPERTY(EditAnywhere, config, Category = "DeviceProfile Matching Rules")
	TArray<FDPMatchingRulestruct> MatchingRules;

	/** Sections whose +MatchingRules are evaluated before this profile's own, in order, so profiles can share rules. */
	UPROPERTY(EditAnywhere, config, Category = "DeviceProfile Matching Rules")
	TArray<FString> ImportFragmentSelectors;

	/** Prefer to load the DP from its platform's hierarchy */
	virtual const TCHAR* GetConfigOverridePlatform() const override
	{
		return ConfigPlatform.Len() ? *ConfigPlatform : Super::GetConfigOverridePlatform();
	}

	/** 
	 * Get the collection of Console Variables that this profile inherits from its' parents
	 *
	 * @param CVarInformation - The list of inherited CVars in the format of<key:CVarName,value:CVarCompleteString>
	 */
	UE_API void GatherParentCVarInformationRecursively(OUT TMap<FString, FString>& CVarInformation) const;

	/** 
	 * Accessor to the delegate object fired when there has been any changes to the console variables 
	 */
	FOnCVarsUpdated& OnCVarsUpdated()
	{
		return CVarsUpdatedDelegate;
	}

	/** 
	 * Accessor to a fragment by tag.
	 * @param FragmentTag the name of the tag to find
	 * @return FSelectedFragmentProperties ptr or null if FragmentTag not found.
	 */	
	UE_API const FSelectedFragmentProperties* GetFragmentByTag(FName& FragmentTag) const;

	bool IsVisibleForAssets()const { return bIsVisibleForAssets; }
public:
	/**
	 * Returns the parent device profile, optionally including the default object
	 */
	UE_API UDeviceProfile* GetParentProfile(bool bIncludeDefaultObject = false) const;

private:
	/** Delegate object fired when there has been any changes to the console variables */
	FOnCVarsUpdated CVarsUpdatedDelegate;

public:
	// The selected result after running the MatchingRules process.
	TArray<FSelectedFragmentProperties> SelectedFragments;

	/* ValidateProfile()
	* Validate the Profile after changes by loading it's config (.ini)
	*/
	UE_API void ValidateProfile();

	//~ Begin UObject Interface
	UE_API virtual void BeginDestroy() override;
	//~ End UObject Interface

#if WITH_EDITOR
	//~ Begin UObject Interface
	UE_API virtual void PostEditChangeProperty( FPropertyChangedEvent& PropertyChangedEvent ) override;
	//~ End UObject Interface

	UE_API bool ModifyCVarValue(const FString& CVarName, const FString& CVarValue, bool bAddIfNonExistant = false);
	UE_API FString GetCVarValue(const FString& CVarName) const;

	/** Lazily generate a consolidated list of CVars, recursing up the device profile hierarchy 
	 *  This will not include any cvars from the device's selected fragments.
	 *  This is _not_ thread-safe (for thread-safety use ForEachConsolidatedCVar or GetConsolidatedCVarValue API instead)
	*/
	UE_DEPRECATED(5.6, "GetConsolidatedCVars is no longer supported due to being non-thread safe, use ForEachConsolidatedCvar or GetConsolidatedCVarValue instead")
	UE_API const TMap<FString, FString>& GetConsolidatedCVars() const;

	/** 
	 * Iterates over all consolidated string key-value CVar pairs held in this device profile, or in any parent device profile.
	 * @param	FuncRef		Iteration function (returning false will early out and stop subsequent calls)
	 */
	UE_API void ForEachConsolidatedCVar(const TFunctionRef<bool(const FString&, const FString&)>& FuncRef) const;

	/** 
	 * Get the string value of a CVar that is held in this device profile, or in any parent device profile.
	 * @param	CVarName		The name of the CVar to find
	 * @param	OutString		The string value of the CVar, if found
	 * @param	bCheckDefaults	Whether to also check the IConsoleManager for the global default value for the CVar
	 * @return true if the CVar was found in this device profile
	 */
	UE_API bool GetConsolidatedCVarValue(const TCHAR* CVarName, FString& OutString, bool bCheckDefaults = false) const;

	/** 
	 * Get the int32 value of a CVar that is held in this device profile, or in any parent device profile.
	 * @param	CVarName		The name of the CVar to find
	 * @param	OutString		The int32 value of the CVar, if found
	 * @param	bCheckDefaults	Whether to also check the IConsoleManager for the global default value for the CVar
	 * @return true if the CVar was found in this device profile
	 */
	UE_API bool GetConsolidatedCVarValue(const TCHAR* CVarName, int32& OutValue, bool bCheckDefaults = false) const;

	/** 
	 * Get the float value of a CVar that is held in this device profile, or in any parent device profile.
	 * @param	CVarName		The name of the CVar to find
	 * @param	OutString		The float value of the CVar, if found
	 * @param	bCheckDefaults	Whether to also check the IConsoleManager for the global default value for the CVar
	 * @return true if the CVar was found in this device profile
	 */
	UE_API bool GetConsolidatedCVarValue(const TCHAR* CVarName, float& OutValue, bool bCheckDefaults = false) const;

private:
	/** Helper function to broadcast when CVars change and clear consolidated map */
	UE_API void HandleCVarsChanged();

private:
	/** Consolidated CVars, lazy initialized - access via GetConsolidatedCVars */
	mutable TMap<FString, FString> ConsolidatedCVars;
	mutable FCriticalSection CVarsLock;

#endif

#if ALLOW_OTHER_PLATFORM_CONFIG
public:
	UE_API const TMap<FString, FString>& GetAllExpandedCVars();
	UE_API const TMap<FString, FString>& GetAllPreviewCVars();
	UE_API void ClearAllExpandedCVars();
	/** Set the memory size bucket to be used when previewing this DP, changing this will reset the expanded cvars. */
	UE_API void SetPreviewMemorySizeBucket(EPlatformMemorySizeBucket PreviewMemorySizeBucketIn);
	UE_API EPlatformMemorySizeBucket GetPreviewMemorySizeBucket() const;
	
	/** While another profile is previewed, the profile whose per-profile settings (texture LOD groups) this one uses */
	UE_API void SetPreviewProfileRedirect(const UDeviceProfile* InPreviewProfileRedirect);

	const UDeviceProfile* GetPreviewProfileRedirect() const
	{
		return PreviewProfileRedirect;
	}

private:
	
	// calculate the cvars for another platform's deviceprofile
	UE_API void ExpandDeviceProfileCVars();
		
	/** Resolved CVars, including expanded scalability cvars used to properly emulate one platform on another */
	TMap<FString, FString> AllExpandedCVars;

	/** The set of cvars that can be previewed (a subset of AllExpandedCVars) */
	TMap<FString, FString> AllPreviewCVars;

	/** The EPlatformMemorySizeBucket to use when processing the device profile for previewing. */
	EPlatformMemorySizeBucket PreviewMemorySizeBucket = EPlatformMemorySizeBucket::Default;
	
	const UDeviceProfile* PreviewProfileRedirect = nullptr;

#endif
};

#undef UE_API
