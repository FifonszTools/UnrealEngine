// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	DeviceProfileManager.h: Declares the FDeviceProfileManager class.
=============================================================================*/

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "DeviceProfileMatching.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "DeviceProfileManager.generated.h"

#define UE_API ENGINECORE_API

class UDeviceProfile;
class FConfigModificationTracker;

// Delegate used to refresh the UI when the profiles change
DECLARE_MULTICAST_DELEGATE( FOnDeviceProfileManagerUpdated );

// Delegate used to notify systems when the active device profile changes
DECLARE_MULTICAST_DELEGATE( FOnActiveDeviceProfileChanged );

#if ALLOW_OTHER_PLATFORM_CONFIG
// Delegate used to notify systems when the preview device profile changes
DECLARE_MULTICAST_DELEGATE( FOnPreviewDeviceProfileChanged );
#endif

// Delegate used to notify systems pre reapply device profiles
DECLARE_MULTICAST_DELEGATE( FWillReapplyDeviceProfiles );
// Delegate used to notify systems post reapplied device profiles
DECLARE_MULTICAST_DELEGATE( FOnReapplyDeviceProfiles );

struct FPushedCVarSetting
{
	FPushedCVarSetting() : SetBy(ECVF_Default)	{}
	FPushedCVarSetting(const FString& InValue, EConsoleVariableFlags InFlags)
		: Value(InValue)
		, SetBy(EConsoleVariableFlags(InFlags & ECVF_SetByMask))
	{}

	FString Value;
	EConsoleVariableFlags SetBy;
};

/**
 * Implements a helper class that manages all profiles in the Device
 */
 UCLASS( config=DeviceProfiles, transient , MinimalAPI)
class UDeviceProfileManager : public UObject
{
public:

	GENERATED_BODY()

	/*
	 * Applying the active profile is not reentrant. While an operation below (or a preview change) applies or tears
	 * down profile cvars, another one requested from a callback is rejected with a warning before it changes anything;
	 * a rejected dp.Override or dp.CVarApplyMode request is put back to its accepted value. OnActiveDeviceProfileChanged
	 * fires while the profile is switched, so operations requested from it are rejected too: defer them. Sinks and the
	 * reapply and preview delegates run after the operation, so operations they request are accepted. A dynamic config
	 * change notified during an operation is reconciled against the current config once it finishes, or on a later tick.
	 */

	/**
	 * Startup and select the active device profile
	 * Then Init the CVars from this profile and it's Device profile parent tree.
	 */
	static UE_API void InitializeCVarsForActiveDeviceProfile(bool bPushSettings = false, bool bIsDeviceProfilePreview = false, bool bForceReload = false);

	/**
	 * Reapplies the device profile. Useful when configs have changed (i.e. hotfix)
	 * Applies base and then any overridden device profile. If ModifiedCVars is specified, then only the given CVars will be updated
	 */
	UE_API void ReapplyDeviceProfile(bool bForceReload = false, TSet<FString>* ModifiedCVars=nullptr);

	/**
	 * Examine the currently active or overridden profile for references to entries in DeviceProfilesToQuery
	 * @param DeviceProfilesToQuery - Collection of device profiles to check.
	 * 
	 * @return true if any profiles contained in DeviceProfilesToQuery are referenced by active or overridden profile.
	 */
	UE_API bool DoActiveProfilesReference(const TSet<FString>& DeviceProfilesToQuery);

	/**
	 * Create a copy of a device profile from a copy.
	 *
	 * @param ProfileName - The profile name.
 	 * @param ProfileToCopy - The profile to copy name.
	 *
	 * @return the created profile.
	 */
	UE_API UDeviceProfile* CreateProfile(const FString& ProfileName, const FString& ProfileType, const FString& ParentName=TEXT(""), const TCHAR* ConfigPlatform=nullptr);

	/**
	 * Tests to see if a named device profile is available to call CreateProfile with.
	 *
	 * @param ProfileName - The profile name.
	 * @param ProfileToCopy - The profile to copy name.
	 *
	 * @return the created profile.
	 */
	UE_API bool HasLoadableProfileName(const FString& ProfileName, FName OptionalPlatformName = FName());

	/**
	 * Get a list of all a named device profiles that are available to call CreateProfile with.
	 *
	 * @param OptionalPlatformName - The platform name to use for loading.
	 *
	 * @return matching profiles.
	 */
	UE_API TArray<FString> GetLoadableProfileNames(FName OptionalPlatformName = FName()) const;

	/**
	 * Delete a profile.
	 *
	 * @param Profile - The profile to delete.
	 */
	UE_API void DeleteProfile( UDeviceProfile* Profile );

	/**
	 * Find a profile based on the name.
	 *
	 * @param ProfileName - The profile name to find.
	 * @param bCreateProfileOnFail - Whether to create the profile from config if the object doesn't exist yet.
	 * @param OptionalPlatformName - The platform name to use for loading.
	 * @return The found profile.
	 *
	 * NOTE: when finding a profile for a TargetPlatform, use TargetPlatform->CookingDeviceProfileName()
	 *   do NOT use TargetPlatform->PlatformName() or ->IniPlatformName()
	 */
	UE_API UDeviceProfile* FindProfile(const FString& ProfileName, bool bCreateProfileOnFail = true, FName OptionalPlatformName = FName());

	/**
	* Overrides the device profile. The original profile can be restored with RestoreDefaultDeviceProfile
	*/
	UE_API void SetOverrideDeviceProfile(UDeviceProfile* DeviceProfile);

	/** Same as above, but pre-seeds matched fragments and skips the matching-rules rematch. */
	UE_API void SetOverrideDeviceProfile(UDeviceProfile* DeviceProfile, const TArray<FSelectedFragmentProperties>& Fragments);

	/** Read and process all of the fragment matching rules. Returns an array containing the names of fragments selected. */
	static UE_API TArray<FSelectedFragmentProperties> FindMatchingFragments(const FString& ParentDP, class FConfigCacheIni* PreviewConfigSystem);

	/** Convert a FSelectedFragmentProperties array to a string. */
	static UE_API const FString FragmentPropertyArrayToFragmentString(const TArray<FSelectedFragmentProperties>& FragmentProperties, bool bEnabledOnly, bool bIncludeTags, bool bAlphaSort);

	/** Parse the engine's fragment-string format ("Frag1,[tag]Frag2,...") into a fragment array. Inverse of FragmentPropertyArrayToFragmentString. */
	static UE_API TArray<FSelectedFragmentProperties> FragmentStringToFragmentProperties(const FString& FragmentString);

	/**
	* Restore the device profile to the default for this device
	*/
	UE_API void RestoreDefaultDeviceProfile();

#if ALLOW_OTHER_PLATFORM_CONFIG
	/**
	* Applies the requested device profile's cvars onto the currently active DP.
	* It does not change the actual DP. 
	* Use RestorePreviewDeviceProfile to revert.
	* @param OutSelectedFragments  When non-null, receives the device profile's matched fragments gathered during this call.
	*/
	UE_API void SetPreviewDeviceProfile(UDeviceProfile* DeviceProfile, FName PreviewModeTag=NAME_None, TArray<FSelectedFragmentProperties>* OutSelectedFragments=nullptr);

	/**
	* Revert the preview state.
	*/
	UE_API void RestorePreviewDeviceProfile(FName PreviewModeTag=NAME_None);

	/**
	* Drops every cached other-platform cvar value and, if a preview device profile is active, unsets and re-applies it.
	* Called after dynamic config changes (GameFeaturePlugin activation/deactivation, hotfixes) so the preview follows them,
	* once per tick for the whole burst of changes notified since the previous tick.
	*/
	UE_API void RefreshPreviewAfterDynamicConfig();

	/**
	*	Invoked when the preview deviceprofile changes
	*/
	FOnPreviewDeviceProfileChanged& OnPreviewDeviceProfileChanged() { return PreviewDeviceProfileChangedDelegate; }
#endif

	/**
	 * Load the device profiles from the config file.
	 */
	UE_API void LoadProfiles();

	/**
	 * Returns a delegate that is invoked when manager is updated.
	 *
	 * @return The delegate.
	 */
	UE_API FOnDeviceProfileManagerUpdated& OnManagerUpdated();

	/**
	 * Returns a delegate that is invoked when the active device profile changes
	 *
	 * @return The delegate.
	 */
	UE_API FOnActiveDeviceProfileChanged& OnActiveDeviceProfileChanged();

	/**
	 * Returns a delegate that is invoked pre reapply device profiles
	 *
	 * @return The delegate.
	 */
	UE_API FWillReapplyDeviceProfiles& WillReapplyDeviceProfiles();

	/**
	 * Returns a delegate that is invoked post reapply device profiles
	 *
	 * @return The delegate.
	 */
	UE_API FOnReapplyDeviceProfiles& OnReapplyDeviceProfiles();

	/**
	 * Returns the config files for all loaded device profiles, this will include platform-specific ones 
	 */
	UE_API void GetProfileConfigFiles(OUT TArray<FString>& OutConfigFiles);

	/**
	 * Save the device profiles.
	 */
	UE_API void SaveProfiles(bool bSaveToDefaults = false);

	/**
	 * Get the selected device profile
	 *
	 * @return The selected profile.
	 */
	UE_API UDeviceProfile* GetActiveProfile() const;

	/** 
	 * @return The ordered device-profile/fragment chain currently applied by the active device profile (populated when dp.CVarApplyMode > 0; empty otherwise). 
	 */
	static const TArray<TTuple<FName, FString>>& GetActiveDeviceProfileChain() { return ActiveDeviceProfileChain; }

	/**
	 * Get the currently previewing device profile. Can be null.
	 *
	 * @return The preview profile.
	 */
	UE_API UDeviceProfile* GetPreviewDeviceProfile() const;

	/**
	* Get a list of all possible parent profiles for a given device profile
	*
	* @param ChildProfile				- The profile we are looking for potential parents
	* @param PossibleParentProfiles	- The list of profiles which would be suitable as a parent for the given profile
	*/
	UE_API void GetAllPossibleParentProfiles(const UDeviceProfile* ChildProfile, OUT TArray<UDeviceProfile*>& PossibleParentProfiles) const;

	/**
	* Get the current active profile name.
	*
	* @return The selected profile.
	*/
	UE_API const FString GetActiveDeviceProfileName();

	/**
	* Get a string containing the current matched fragment list.
	*
	* e.g. "Fragment1,Fragment2,[tag]Fragment3"
	* 
	* @param bEnabledOnly				- Only Enabled fragments will be present in the returned string.
	* @param bIncludeTags				- If true the Fragment string will include the tag.
	* @param bAlphaSort					- If true the Fragments will be in alphabetical order as opposed to application order.
	* @return csv string of the current matched fragments.
	*/
	UE_API const FString GetActiveDeviceProfileMatchedFragmentsString(bool bEnabledOnly, bool bIncludeTags, bool bAlphaSort);

	/**
	* Get the selected device profile name, either the platform name, or the name
	* provided by a Device Profile Selector Module.
	*
	* @return The selected profile.
	*/
	UE_DEPRECATED(4.25, "Use either GetActiveDeviceProfileName to have the current active device profile or GetPlatformDeviceProfileName to have the default one. Note, GetActiveDeviceProfileName will fallback on GetPlatformDeviceProfileName, if there is no active device profile ")
	static UE_API const FString GetActiveProfileName();

	/**
	* Get the selected device profile name, either the platform name, or the name
	* provided by a Device Profile Selector Module.
	*
	* @return The selected profile.
	*/
	static UE_API const FString GetPlatformDeviceProfileName();
	
	/** Retrieves the value of a scalability group cvar if it was set by the active device profile. */
	static UE_API bool GetScalabilityCVar(const FString& CvarName, int32& OutValue);
	static UE_API bool GetScalabilityCVar(const FString& CvarName, float& OutValue);

	/**
	* Enable/Disable a tagged fragment of the active device profile.
	* This unsets the entire cvar DP state, then re-sets the new DP+fragment state.
	*/
	UE_API void ChangeTaggedFragmentState(FName FragmentTag, bool bNewState);

	/**
	* Return the selected fragment property from the currently active device profile.
	* null if the tag is not found.
	*/
	UE_API const FSelectedFragmentProperties* GetActiveDeviceProfileFragmentByTag(FName& FragmentTag) const;


	enum class EDeviceProfileMode : uint8
	{
		DPM_SetCVars,
		DPM_CacheValues,
		DPM_CacheValuesIgnoreMatchingRules, // GatherDeviceProfileCVars will not return any matching rules cvars. Used when entire matching rules state is applied later (see GetAllReferencedDeviceProfileCVars).
		DPM_SetCVarsForSingleDP,
		DPM_SetCVarsForSingleFragment,
	};

	/** Inputs to a GatherDeviceProfileCVars run.*/
	struct FGatherCVarsContext
	{
		const FString* DeviceProfileName;
		EDeviceProfileMode Mode;

		// When null, resolved automatically. Set to a platform's config (ForPlatform(DeviceType)) to preview another
		// platform's DP, so matching uses that platform's selector. Shared DPs also exist in the
		// host config, so the auto path can wrongly pick GConfig.
		FConfigCacheIni* ConfigSystem = nullptr;

		// Optional output: when non-null, receives the matched fragments computed during this gather.
		TArray<FSelectedFragmentProperties>* OutSelectedFragments = nullptr;

		FGatherCVarsContext(const FString* InDeviceProfileName, EDeviceProfileMode InMode, FConfigCacheIni* InConfigSystem = nullptr, TArray<FSelectedFragmentProperties>* InOutSelectedFragments = nullptr)
			: DeviceProfileName(InDeviceProfileName), Mode(InMode), ConfigSystem(InConfigSystem), OutSelectedFragments(InOutSelectedFragments) {}

		const FString& GetDeviceProfileName() const { check(DeviceProfileName != nullptr); return *DeviceProfileName; }
	};

	/**
	 * Walk the device profile/fragment chain to get the final set ot CVars in a unified way
	 */
	static UE_API TMap<FName, FString> GatherDeviceProfileCVars(const FGatherCVarsContext& Context);

	UE_DEPRECATED(5.9, "Use GatherDeviceProfileCVars(const FGatherCVarsContext&) instead.")
	static TMap<FName, FString> GatherDeviceProfileCVars(const FString& DeviceProfileName, EDeviceProfileMode GatherMode)
	{
		return GatherDeviceProfileCVars(FGatherCVarsContext(&DeviceProfileName, GatherMode));
	}

	/**
	 * Gather all the cvars from the static device profile and then add all of the possible cvars+values from the dynamic/matched rule fragments.
	 */
	static UE_API TMap<FName, TSet<FString>> GetAllReferencedDeviceProfileCVars(UDeviceProfile* DeviceProfile);

	/**
	 * Gets the parent chain and fragment that make up the final DP settings
	 * @return a list of pairs of DP/fragment name, along with the section name to look up in ConfigSystem
	 * Once the manager exists, the active profile's chain uses the device's fragment selection; any other query matches
	 * afresh and keeps nothing. Only enabled fragments are included. Static so the apply can run before the manager exists.
	 */
	static TArray<TTuple<FName, FString>> GetDPChain(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem);

	/**
	* Console-variable callback for dp.CVarApplyMode. Safely transitions the apply mode at runtime (e.g. set via
	* hotfix as a fallback) by tearing the active profile's cvars down under the outgoing mode and re-applying them
	* under the incoming mode, so the two modes' incompatible cvar bookkeeping never mixes. Public because its address
	* is taken at file scope to register the cvar callback (forming a pointer to a private member is rejected by
	* Clang/GCC even though MSVC permits it).
	*/
	static UE_API void HandleApplyModeChanged(class IConsoleVariable* Variable);

	/** Propagates a dynamic config change (a plugin layer added or removed, a hotfix) to the active profile and any preview. */
	static UE_API void UpdateCVarsAfterDynamicConfig(const FConfigModificationTracker* ChangeTracker);

	UE_API virtual void BeginDestroy() override;

#if WITH_DEV_AUTOMATION_TESTS
	/**
	 * Test-only override for the resolved dp.CVarApplyMode (see CVarSetMode in the .cpp). Pass 0/1/2 to force a
	 * specific apply mode, or an unset optional to fall back to the cvar/commandline. Like a change to the cvar
	 * (HandleApplyModeChanged), it tears the active profile down under the outgoing mode and re-applies it under the
	 * incoming one, so the profile applied at boot never keeps the other mode's bookkeeping.
	 */
	static UE_API void SetCVarApplyModeForTesting(TOptional<int32> Mode);

	/**
	 * Test-only: runs the pass the core ticker runs each tick over dynamic config changes deferred by an operation,
	 * including the deferred refresh of the editor preview.
	 */
	static UE_API void ReconcilePendingDynamicConfigChangesForTesting();
#endif

private:
	/**
	 * Set the active device profile - set via the device profile blueprint.
	 *
	 * @param DeviceProfileName - The profile name.
	 */
	UE_API void SetActiveDeviceProfile( UDeviceProfile* DeviceProfile );

	/**
	* Override CVar value change callback
	*/
	UE_API void HandleDeviceProfileOverrideChange();

	/** Sees if two profiles are considered identical for saving */
	UE_API bool AreProfilesTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2) const;

	/** Sees if the texture settings are the same between two profiles */
	UE_API bool AreTextureGroupsTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2) const;

	/**
	 * Perform the processing of ini sections, going up to parents, etc. Depending on runtime vs editor processing of another platform,
	 * the Mode will control how the settings are handled
	 */
	static UE_API void SetDeviceProfileCVars(const FString& DeviceProfileName);

	/** Read and discover all of the possible fragments referenced by the matching rules. Returns an array containing the names of fragments selected. */
	static UE_API TArray<FString> FindAllReferencedFragmentsFromMatchedRules(const FString& ParentDP, FConfigCacheIni* ConfigSystem);

	/** Get the current platform's the selector module. Can return null */
	static UE_API class IDeviceProfileSelectorModule* GetDeviceProfileSelectorModule();

public:
#if ALLOW_OTHER_PLATFORM_CONFIG && WITH_EDITOR
	/** Get another platform's selector module. Can return null */
	static UE_API class IDeviceProfileSelectorModule* GetPreviewDeviceProfileSelectorModule(class FConfigCacheIni* PreviewConfigSystem);
#endif

	static UE_API class UDeviceProfileManager* DeviceProfileManagerSingleton;
	static UE_API UDeviceProfileManager& Get(bool bFromPostCDOContruct = false);

	virtual void PostCDOContruct() override
	{
		Get(true); // get this taken care of now
	}


public:

	// Holds the collection of managed profiles.
	UPROPERTY( EditAnywhere, Category=Properties )
	TArray< TObjectPtr<UDeviceProfile> > Profiles;

private:
	// Cached copy of profiles at load
	UPROPERTY()
	TArray< TObjectPtr<UDeviceProfile> > BackupProfiles;

	// Holds a delegate to be invoked profiles are updated.
	FOnDeviceProfileManagerUpdated ManagerUpdatedDelegate;

	// Holds a delegate to be invoked when the active deviceprofile changes
	FOnActiveDeviceProfileChanged ActiveDeviceProfileChangedDelegate;

#if ALLOW_OTHER_PLATFORM_CONFIG
	// Holds a delegate to be invoked when the preview deviceprofile changes
	FOnPreviewDeviceProfileChanged PreviewDeviceProfileChangedDelegate;
#endif

	// Holds a delegate to be invoked pre reapply device profiles
	FWillReapplyDeviceProfiles PreReapplyDeviceProfilesDelegate;
	// Holds a delegate to be invoked post reapply device profiles
	FOnReapplyDeviceProfiles PostReapplyDeviceProfilesDelegate;

	// Holds the selected device profile
	UDeviceProfile* ActiveDeviceProfile;

	// The ordered DPChain that is currently active (when using dp.CVarApplyMode > 0). Used to determine
	// if a dynamic config change modifies the chain. See GetDPChain() for data structure.
	// Static (process-global, like PushedSettings) so the static SetDeviceProfileCVars/RestorePushedState can
	// record and read it without forcing early singleton creation via Get().
	static UE_API TArray<TTuple<FName, FString>> ActiveDeviceProfileChain;

	// Add to profile to get load time backup
	static UE_API FString BackupSuffix;

	// Original values of all the CVars modified by the DP.
	// Used to undo the DP before applying new state.
	static UE_API TMap<FString, FPushedCVarSetting> PushedSettings;

	// Holds the device profile that has been overridden, null no override active.
	UDeviceProfile* BaseDeviceProfile = nullptr;

	// Holds the device profile that we are previewing.
	UDeviceProfile* PreviewDeviceProfile = nullptr;

#if ALLOW_OTHER_PLATFORM_CONFIG
	// Tag the active preview was applied with, so a dynamic-config refresh unsets and re-applies the same set
	FName ActivePreviewModeTag;
#endif

	// Stores any scalability group settings set by the active device profile.
	static UE_API TMap<FString, FString> DeviceProfileScalabilityCVars;

	// Operations run their work inside this scope; a callback requesting one while it is held is rejected. When it ends,
	// a dynamic config change notified meanwhile is reconciled, before the sinks and delegates that follow the operation;
	// a reapply that reconcile runs notifies the reapply listeners unless ReapplyDeviceProfile's notification covers it.
	struct FProfileOperationScope;

	// The operations' work, called by their guarded public entries and by each other.
	static void InitializeCVarsForActiveDeviceProfileInternal(bool bPushSettings, bool bIsDeviceProfilePreview, bool bForceReload);
	// bKeepSelection: a reapply keeps the fragment selection, a rule-based one matched again with its toggles; otherwise
	// Fragments is the explicit selection, or empty to match the profile's rules afresh.
	void SetOverrideDeviceProfileInternal(UDeviceProfile* DeviceProfile, const TArray<FSelectedFragmentProperties>& Fragments, bool bKeepSelection = false);
#if ALLOW_OTHER_PLATFORM_CONFIG
	void SetPreviewDeviceProfileInternal(UDeviceProfile* DeviceProfile, FName PreviewModeTag, TArray<FSelectedFragmentProperties>* OutSelectedFragments);
	void RestorePreviewDeviceProfileInternal(FName PreviewModeTag);
	void NotifyPreviewDeviceProfileChanged();
#endif

	// Applies a dynamic config change to entries of an unchanged active chain without rebuilding it.
	static void UpdateChainEntriesInPlace(const TArray<TTuple<FName, FString>>& Chain, TArray<TPair<int32, TMap<FName, FString>>>& ModifiedEntries);
	// Compares the active chain with the current config and applies the differences; a reapply notifies the reapply
	// delegates as ReapplyDeviceProfile does.
	static void ReconcileActiveDeviceProfileChain(const TSet<FString>* ModifiedSections);
	// The device profile, scalability section and preview parts of a dynamic config change.
	static void ApplyDynamicConfigChange(const TMap<FName, TSet<FString>>& ModifiedSectionsPerBranch);
	// Applies the dynamic config changes deferred while an operation ran, one pass per call.
	static void ReconcilePendingDynamicConfigChanges();
	// The core ticker's pass: reconciles the deferred dynamic config changes, then refreshes the editor preview once if
	// they left it stale.
	static void TickDynamicConfigChanges();
	static void RefreshDeviceProfileScalabilityCVars();

	// Stores any scalability group settings set by the preview device profile.
	static UE_API TMap<FString, FString> PreviewDeviceProfileScalabilityCVars;
	
	// The list of fragments that have been selected by the active profile.
	static UE_API TArray<FSelectedFragmentProperties> PlatformFragmentsSelected;
	// The active profile's selection, matched once against the config system that holds the profile, keeping the
	// toggles of the selection it replaces; after ResetPlatformFragmentsSelected or RefreshPlatformFragmentsSelected the
	// next call matches again. Any other profile gets a match that is not kept.
	static TArray<FSelectedFragmentProperties> GetPlatformFragmentsSelected(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem);
	// The rules' current result, tagged fragments keeping their state.
	static TArray<FSelectedFragmentProperties> MatchPlatformFragmentsKeepingToggles(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem);
	// That result when the rules changed since the selection was matched; unset for an explicit selection or unchanged
	// rules. The caller commits it with SetMatchedPlatformFragments inside its operation.
	static TOptional<TArray<FSelectedFragmentProperties>> RematchPlatformFragments(const FString& DeviceProfileName);
	// A reapply of the same profile: a matched selection stays in place and is matched again by the next apply, keeping
	// its toggles; an explicit one is kept.
	static void RefreshPlatformFragmentsSelected();
	static void SetMatchedPlatformFragments(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem, TArray<FSelectedFragmentProperties>&& Fragments);
	static void SetPlatformFragmentsSelected(TArray<FSelectedFragmentProperties> Fragments, bool bExplicit);
	// Empties the selection so the next apply matches again.
	static void ResetPlatformFragmentsSelected();
	static TArray<TTuple<FName, FString>> GetDPChain(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem, const TArray<FSelectedFragmentProperties>& Fragments);
};

#if !WITH_ENGINE
class ITargetPlatformSettings;
class UTextureLODSettings;

namespace UE::DeviceProfiles
{
// The texture groups of the platform's cooking device profile, or null if it has none. Target platforms hold them only
// WITH_ENGINE, so without Engine the device profiles keep them.
UE_API const UTextureLODSettings* FindTargetPlatformLODSettings(const ITargetPlatformSettings& Settings);
}
#endif

#undef UE_API
