// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassSettings.h"
#include "Mass/ModuleUnloadTypes.h"
#include "MassProcessingPhaseManager.h"
#include "Mass/Processor.h"
#include "UObject/ObjectKey.h"
#include "UObject/TopLevelAssetPath.h"
#include "MassEntitySettings.generated.h"

#define GET_MASS_CONFIG_VALUE(a) \
	UE_DEPRECATED_MACRO(5.8, "Use GetDefault<UMassEntitySettings>() (or GetMutableDefault) directly.") \
	(GetMutableDefault<UMassEntitySettings>()->a)

#if WITH_EDITORONLY_DATA
namespace UE::Mass
{
	/**
	 * Property metadata key that opts an array of processors into the grouped, searchable presentation on
	 * the Mass settings page. UHT parses specifier lists lexically and cannot reference C++ constants, so
	 * the UPROPERTY (see ProcessorCDOs below) has to spell the key out as a literal; this constant is the
	 * customization's side of the contract - keep the two in sync (verified in
	 * UMassEntitySettings::PostInitProperties).
	 */
	inline const FName ProcessorListMetadataKey = FName("MassProcessorList");
}
#endif // WITH_EDITORONLY_DATA

namespace UE::Mass::Settings::Private
{
	struct FProcessorsAddedAccess;
}

/**
 * Implements the settings for the MassEntity module
 */
UCLASS(MinimalAPI, config = Mass, defaultconfig, DisplayName = "Mass Entity")
class UMassEntitySettings : public UMassModuleSettings
{
	GENERATED_BODY()

public:
#if WITH_EDITORONLY_DATA
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnSettingsChange, const FPropertyChangedEvent& /*PropertyChangedEvent*/);
#endif // WITH_EDITORONLY_DATA
	DECLARE_MULTICAST_DELEGATE(FOnInitialized);

	MASSENTITY_API UMassEntitySettings(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	MASSENTITY_API void BuildProcessorListAndPhases();
	MASSENTITY_API void AddToActiveProcessorsList(TSubclassOf<UMassProcessor> ProcessorClass);

	MASSENTITY_API TConstArrayView<FMassProcessingPhaseConfig> GetProcessingPhasesConfig();
	const FMassProcessingPhaseConfig& GetProcessingPhaseConfig(const EMassProcessingPhase ProcessingPhase) const
	{
		// an ensure rather than a check: the condition stays evaluated in builds without DO_CHECK, where a
		// check would vanish and an out-of-range phase (reachable via config or an unchecked
		// SetProcessingPhase call - see the guarded write sites in MassEntitySettings.cpp) would turn the
		// returned reference into an out-of-bounds read
		if (ensureMsgf(ProcessingPhase < EMassProcessingPhase::MAX
			, TEXT("Out-of-range processing phase %d; returning the first phase's config."), static_cast<int32>(ProcessingPhase)))
		{
			return ProcessingPhasesConfig[static_cast<int32>(ProcessingPhase)];
		}
		return ProcessingPhasesConfig[0];
	}

	FOnInitialized& GetOnInitialized()
	{
		return OnInitializedEvent;
	}

	/** Whether BuildProcessorListAndPhases has completed - false until OnPostEngineInit lets the lazy build run. */
	bool HasBuiltProcessorList() const
	{
		return bInitialized;
	}

	UE_DEPRECATED(5.8, "Use the instance method GetOnInitialized")
	static FOnInitialized& GetOnInitializedEvent()
	{
		UMassEntitySettings* Settings = GetMutableDefault<UMassEntitySettings>();
		return Settings->OnInitializedEvent;
	}

#if WITH_EDITOR
	FOnSettingsChange& GetOnSettingsChange()
	{
		return OnSettingsChange;
	}

	bool IsInitialized2() const
	{
		return bInitialized;
	}

	UE_DEPRECATED(5.8, "Use the instance method IsInitialized2")
	static bool IsInitialized()
	{
		const UMassEntitySettings* Settings = GetDefault<UMassEntitySettings>();
		return Settings->bInitialized;
	}
#endif // WITH_EDITOR

protected:
#if WITH_EDITOR
	MASSENTITY_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	MASSENTITY_API virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
#endif // WITH_EDITOR

	MASSENTITY_API virtual void PostInitProperties() override;
	MASSENTITY_API virtual void BeginDestroy() override;

	MASSENTITY_API void OnPostEngineInit();
	MASSENTITY_API void BuildPhases();
	MASSENTITY_API void BuildProcessorList();

	/**
	 * Rebuilds the per-phase CDO buckets from the current ProcessorCDOs list,
	 * applying the name-overrides-enum rule (UMassProcessor::GetResolvedProcessingPhase).
	 * The single place that decides a CDO's bucket; the module-unload sweep only removes entries.
	 */
	MASSENTITY_API void RebuildPhaseBuckets();

private:
	/** Editor-only: instantiates PhaseIndex's PhaseProcessor and its description for the settings page. */
	void BuildPhase(const int32 PhaseIndex);

	void OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest);

	/** Load-participant callback: rebuilds the list, re-describes the changed phases, and broadcasts the new auto-registering CDOs. */
	void OnLateTypesRegistered();

	UE::Mass::FModuleUnloadParticipantHandle UnloadParticipantHandle;
	UE::Mass::FModuleLoadParticipantHandle LoadParticipantHandle;

	/**
	 * Class paths of the list entries as of the initial build and every load-notification rebuild, plus explicit activations.
	 * What a broadcast's delta is computed against.
	 * By path so a reinstanced replacement reads as known. Module unloads remove their classes, so a remount reports them again.
	 * A reload changing a listed class's phase or auto-registration is therefore not pushed to running managers; their next Initialize reads it.
	 */
	TSet<FTopLevelAssetPath> AnnouncedProcessorClassPaths;

	/**
	 * Processor classes swept by a module unload. They stay hashed until the collection that destroys them, possibly across frames,
	 * and a rebuild in that window must not list them again: it would root CDOs the collection then finds alive in an unloaded module.
	 * Entries are pruned once they stop resolving.
	 */
	TSet<TObjectKey<UClass>> DeadProcessorClasses;

	/**
	 * The listed CDOs BuildProcessorList rooted; a CDO leaving the list gives back only a root it holds here.
	 * The root flag is shared: a root already set when the CDO was listed is left alone,
	 * but one another party sets after the settings rooted it is cleared with theirs.
	 */
	TSet<TObjectKey<UMassProcessor>> RootedProcessorCDOs;

#if !NO_LOGGING
	/**
	 * Class paths of the auto-registering deprecated processors BuildProcessorList already warned about.
	 * By path, so a remount or a reinstance under the same path does not warn again: once per class per process, not per rebuild.
	 */
	TSet<FTopLevelAssetPath> WarnedDeprecatedProcessorClassPaths;
#endif // !NO_LOGGING

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnProcessorsAdded, TConstArrayView<UMassProcessor*> /*AddedCDOs*/);

	/** Both reached through UE::Mass::Settings::Private::FProcessorsAddedAccess (MassEntitySettingsInternal.h). */
	FOnProcessorsAdded OnProcessorsAdded;
	uint32 ProcessorsAddedSerial = 0;

	friend struct FMassEntitySettingsTestAccess;
	friend struct UE::Mass::Settings::Private::FProcessorsAddedAccess;

public:
	UPROPERTY(EditDefaultsOnly, Category = Mass, config, AdvancedDisplay)
	uint32 ChunkMemorySize = 128 * 1024;

	UE_DEPRECATED(6.0, "DumpDependencyGraphFileName is unused: nothing writes the processor dependency graph file.")
	UPROPERTY(Transient)
	FString DumpDependencyGraphFileName;

	/** Lets users configure processing phases including the composite processor class to be used as a container for the phases' processors. */
	UPROPERTY(EditDefaultsOnly, Category = Mass, config)
	FMassProcessingPhaseConfig ProcessingPhasesConfig[static_cast<uint8>(EMassProcessingPhase::MAX)];

	/** This list contains all the processors available in the given binary (including plugins). The contents are sorted by the CDOs' object names (class-name order, not display-name order).
	 *  The MassProcessorList metadata (UE::Mass::ProcessorListMetadataKey above) opts the property into the grouped, searchable presentation on the Mass settings page. */
	UPROPERTY(VisibleAnywhere, Category = Mass, Transient, Instanced, EditFixedSize, meta = (MassProcessorList))
	TArray<TObjectPtr<UMassProcessor>> ProcessorCDOs;

protected:
#if WITH_EDITORONLY_DATA
	FOnSettingsChange OnSettingsChange;
#endif // WITH_EDITORONLY_DATA

	bool bInitialized = false;
	bool bEngineInitialized = false;
#if !NO_LOGGING
	/** Declared phase names RebuildPhaseBuckets already reported, so each logs once per name across rebuilds. */
	TSet<FName> ReportedNameDeclaredPhaseNames;
#endif // !NO_LOGGING

	FOnInitialized OnInitializedEvent;
};

namespace UE::Mass::Settings
{
	/**
	 * Appends the auto-registering processor CDOs whose declared ProcessingPhaseName matches InOutDescriptor.Name
	 * to the descriptor's seed processors, deduplicated against seeds already present.
	 * The declarative-membership resolution point for phases registered at runtime:
	 * call it on a descriptor before handing it to FPhaseCoordinator::RegisterPhase.
	 * FMassProcessingPhaseManager::RegisterDeclaredPhase calls it and also re-resolves on reinitialization.
	 * Forces the settings' lazy processor-list build.
	 * Calling before engine init is diagnosed (ensure) and appends nothing.
	 * @param InOutDescriptor the descriptor of the phase being registered; only SeedProcessors is modified.
	 */
	MASSENTITY_API void AppendDeclaredProcessors(UE::Mass::FPhaseDescriptor& InOutDescriptor);

	/**
	 * The matching core of the one-parameter overload, resolving against an explicit CDO list instead of the
	 * settings singleton.
	 * @param ProcessorCDOs candidate processors; null entries are skipped.
	 * @param InOutDescriptor the descriptor of the phase being registered; only SeedProcessors is modified.
	 */
	MASSENTITY_API void AppendDeclaredProcessors(TConstArrayView<TObjectPtr<UMassProcessor>> ProcessorCDOs, UE::Mass::FPhaseDescriptor& InOutDescriptor);
}
