// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameFeaturePluginStateMachine.h"

#include "Algo/RandomShuffle.h"
#include "AssetRegistry/AssetRegistryState.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/StreamableManager.h"
#include "GameFeatureData.h"
#include "GameFeatureTypes.h"
#include "GameFeaturesSubsystem.h"
#include "GameplayTagsManager.h"
#include "Engine/AssetManager.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "HAL/Event.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PreprocessorHelpers.h"
#include "IPlatformFilePak.h"
#include "InstallBundleUtils.h"
#include "BundlePrereqCombinedStatusHelper.h"
#include "Interfaces/IPluginManager.h"
#include "Internationalization/PackageLocalizationManager.h"
#include "Internationalization/StringTable.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandError.h"
#include "Logging/LogVerbosity.h"
#include "Logging/StructuredLog.h"
#include "Materials/MaterialInterface.h"
#include "Misc/AsciiSet.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigUtilities.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/EnumRange.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeTryLock.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/WildcardString.h"
#include "Algo/Accumulate.h"
#include "Algo/AllOf.h"
#include "Algo/Find.h"
#include "Misc/TVariantMeta.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderDeferredCleanup.h"
#include "Serialization/MemoryReader.h"
#include "String/ParseTokens.h"
#include "String/LexFromString.h"
#include "Tasks/Pipe.h"
#include "GameFeaturesProjectPolicies.h"
#include "GameFeaturesSubsystemSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/TransientPlugin.h"
#include "UObject/GarbageCollection.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectRename.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/UObjectAllocator.h"
#include "UObject/UObjectIterator.h"
#include "UObject/NoExportTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Misc/PathViews.h"
#include "Containers/Queue.h"
#include "ShaderCodeLibrary.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Trace/Trace.h"
#include "Tests/GameFeatureStateObjectTesting.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GameFeaturePluginStateMachine)

#define LOCTEXT_NAMESPACE "GameFeatureDataStateMachine"

#if WITH_EDITOR
#include "PluginUtils.h"
#include "Misc/App.h"
#endif //if WITH_EDITOR

LLM_DEFINE_TAG(GFP, TEXT("GameFeatures"), TEXT("UObject"));

#define GFP_STATE_LOG(VERBOSITY, MSG, ...) UE_LOGFMT(LogGameFeatures, VERBOSITY, \
	"{Plugin}[{State}] " MSG, StateProperties.PluginIdentifier.GetPluginName(), State __VA_OPT__(,) __VA_ARGS__);

namespace UE::GameFeatures
{
	static const FString StateMachineErrorNamespace(TEXT("GameFeaturePlugin.StateMachine."));

	static UE::GameFeatures::FResult CanceledResult = MakeError(StateMachineErrorNamespace + TEXT("Canceled"));

	bool bUseNewExecutor = true;
	static FAutoConsoleVariableRef CVarUseNewExecutor(TEXT("GameFeaturePlugin.UseNewExecutor"),
		bUseNewExecutor,
		TEXT("Should control of state machine updates be handled by the GameFeaturesSubsystem (new behavior) to all more batch & parallel processing."),
	ECVF_ReadOnly | ECVF_SaveForNextBoot);

	// Options for how to defer execution of state updates and how to order those updates
	struct FExecutionOptions
	{
		// Group by current state before executing
		bool bGrouped = true;
		// Execute the update requests (potentially within each group) in a random order
		bool bShuffle = false;
		// Reverse the order of update requests so that deferred request are executed in LIFO order
		bool bReverse = false;
	} ExecutionOptions;

	static FAutoConsoleVariableRef CVarExecutionGrouped(TEXT("GameFeaturePlugin.Execution.Grouped"),
		ExecutionOptions.bGrouped,
		TEXT("Group deferred updates by current state before executing. This is the intended future default path."),
		ECVF_Default);
	static FAutoConsoleVariableRef CVarExecutionShuffle(TEXT("GameFeaturePlugin.Execution.Shuffle"),
		ExecutionOptions.bShuffle,
		TEXT("Shuffle deferred updates before execution (within a group if .Grouped is set). For testing implicit dependencies."),
		ECVF_Default);
	static FAutoConsoleVariableRef CVarExecutionReverse(TEXT("GameFeaturePlugin.Execution.Reverse"),
		ExecutionOptions.bReverse,
		TEXT("Reverse deferred updates before execution to execute in LIFO order. For testing deferred dependencies."),
		ECVF_Default);

	bool bLoadBuiltin_DeferExecution = true;
	static FAutoConsoleVariableRef CVarLoadBuiltin_DeferExecution (TEXT("GameFeaturePlugin.LoadBuiltins.DeferExecution"),
		bLoadBuiltin_DeferExecution ,
		TEXT("When GameFeaturePlugin.UseNewExecutor is true, should execution of state machine updates in LoadBuiltInGameFeaturePlugins be deferred until all state transitions have been queued?"),
	ECVF_ReadOnly);

	static int32 ShouldLogMountedFiles = 0;
	static FAutoConsoleVariableRef CVarShouldLogMountedFiles(TEXT("GameFeaturePlugin.ShouldLogMountedFiles"),
		ShouldLogMountedFiles,
		TEXT("Should the newly mounted files be logged."));

	static FString GVerifyPluginSkipList;
	static FAutoConsoleVariableRef CVarVerifyPluginSkipList(TEXT("PluginManager.VerifyUnload.SkipList"),
		GVerifyPluginSkipList,
		TEXT("Comma-separated list of names of plugins for which to skip verification."),
		ECVF_Default);

	static bool bDeferLocalizationDataLoad = true;
	static FAutoConsoleVariableRef CVarDeferLocalizationLoading(TEXT("GameFeaturePlugin.DeferLocalizationDataLoad"),
		bDeferLocalizationDataLoad,
		TEXT("True if we should defer loading the localization data until 'loading' (new behavior), or false to load it on 'mounting' (old behavior)."));

	static bool bTransientStateObjects = true;
	static FAutoConsoleVariableRef CVarTransientStateObjects(TEXT("GameFeaturePlugin.TransientStateObjects"),
		bTransientStateObjects,
		TEXT("True to create each game feature plugin state object when its state machine enters the state and to destroy all of them once the machine settles at its destination (new behavior), ")
		TEXT("or false to create all of them with the state machine and keep them for its lifetime (old behavior)."));

	static std::atomic<uint64> NextStateObjectSerial = 1;

	/** Transition, destination or error, known at compile time for every state, so no state object is needed to ask */
	EGameFeaturePluginStateType GetStateType(EGameFeaturePluginState InState);

	/**
	 * Identifies one state object without keeping it or its state machine alive. Callbacks of async work a state started can arrive after
	 * the machine left that state and destroyed its object, so they capture this instead of `this`. Copyable to any thread; resolve it on
	 * the game thread only.
	 */
	struct FStateObjectHandle
	{
		TWeakObjectPtr<UGameFeaturePluginStateMachine> Machine;
		EGameFeaturePluginState State = EGameFeaturePluginState::Uninitialized;
		uint64 Serial = 0;

		UGameFeaturePluginStateMachine* GetMachine() const
		{
			return Machine.Get();
		}

		/** Returns the state object this handle was made for if it still exists, else null */
		template<class TStateType>
		TStateType* Resolve() const
		{
			const UGameFeaturePluginStateMachine* StateMachine = Machine.Get();
			FGameFeaturePluginState* LiveState = StateMachine ? StateMachine->FindState(State) : nullptr;
			if (LiveState && LiveState->StateObjectSerial == Serial)
			{
				return static_cast<TStateType*>(LiveState);
			}
			return nullptr;
		}
	};

	static TAutoConsoleVariable<bool> CVarAsyncLoad(TEXT("GameFeaturePlugin.AsyncLoad"),
		true,
		TEXT("Enable to use async loading as well async downloading and registering"));

	static TAutoConsoleVariable<bool> CVarForceSyncRegisterStartupPlugins(TEXT("GameFeaturePlugin.ForceSyncRegisterStartupPlugins"),
		true,
		TEXT("If true, all plugins loaded during startup will be synchronously registered to ensure things are initialized in time, this only applies if AsyncLoad is enabled"));

	static TAutoConsoleVariable<bool> CVarForceSyncLoadShaderLibrary(TEXT("GameFeaturePlugin.ForceSyncLoadShaderLibrary"),
		true,
		TEXT("Enable to force shaderlibs to be opened on the game thread"));

	static TAutoConsoleVariable<bool> CVarForceSyncAssetRegistryAppend(TEXT("GameFeaturePlugin.ForceSyncAssetRegistryAppend"),
		false,
		TEXT("Enable to force calls to IAssetRegistry::AppendState to happen on the game thread"));

	static TAutoConsoleVariable<bool> CVarWaitForDependencyDeactivation(TEXT("GameFeaturePlugin.WaitForDependencyDeactivation"),
		false,
		TEXT("Enable to make block deactivation until all dependencies are deactivated. Warning - this can lead to failure to unload"));

	static TAutoConsoleVariable<bool> CVarEnableAssetStreaming(TEXT("GameFeaturePlugin.EnableAssetStreaming"),
		true,
		TEXT("Enable experimental asset streaming"));

	static TAutoConsoleVariable<bool> CVarEnableBatchProcessing(TEXT("GameFeaturePlugin.EnableBatchProcessing"),
		false,
		TEXT("Enable batch processing when processing multiple plugins and specified in protocol options."));

	static TAutoConsoleVariable<bool> CVarShareInstallBundleRequests(TEXT("GameFeaturePlugin.ShareInstallBundleRequests"),
		true,
		TEXT("Request each install bundle from the bundle manager once per install level, however many plugins need it. ")
		TEXT("When false, every plugin requests all of its bundles when downloading and again when mounting."));

	static TAutoConsoleVariable<bool> CVarReleaseOnlyRequestedInstallBundles(TEXT("GameFeaturePlugin.ReleaseOnlyRequestedInstallBundles"),
		true,
		TEXT("Releasing a plugin releases its install bundles only if the plugin requested them, so it cannot cancel an install ")
		TEXT("of a shared bundle requested elsewhere. When false, releasing always requests the release of the plugin's bundles."));

	// TODO: FIXME: For now, allow dedicated servers to have missing dependencies
	// Uncooked editors load dependencies from loose packages or generate them at runtime (e.g. Verse VNI packages),
	// so they can never be resolved from an on-demand package store.
#if UE_SERVER || (WITH_EDITOR && !UE_IS_COOKED_EDITOR)
	constexpr bool bGameFeaturePlugin_AllowMissingOnDemandDependencies_Default = true;
#else
	constexpr bool bGameFeaturePlugin_AllowMissingOnDemandDependencies_Default = false;
#endif
	/*extern*/ TAutoConsoleVariable<bool> CVarAllowMissingOnDemandDependencies(TEXT("GameFeaturePlugin.AllowMissingOnDemandDependencies"),
		bGameFeaturePlugin_AllowMissingOnDemandDependencies_Default,
		TEXT("Don't fail on missing on demand (IAD) asset dependencies"));


	// when true GfpRequiredOnly installs also request per-plugin IAD tag sets, ForceEntireGFPDownload is only enabled when EnableBuiltinGFPStreaming is enabled
	static TAutoConsoleVariable<bool> CVarEnableBuiltinGFPStreaming(TEXT("GameFeaturePlugin.EnableBuiltinGFPStreaming"),
		true,
		TEXT("When true, GfpRequiredOnly asset dependency installs also request the plugin's own on-demand tag set (<Plugin> or <Plugin>_GFD, see ForceEntireGFPDownload) in addition to 'required'. Mounts without that tag set are unaffected."));

	static TAutoConsoleVariable<bool> CVarForceEntireGFPDownload(TEXT("GameFeaturePlugin.ForceEntireGFPDownload"),
		true,
		TEXT("Force entire gfp to be downloaded on mount only used if EnableBuiltinGFPStreaming."));

	static TAutoConsoleVariable<bool> CVarForceGFPIADDownload(TEXT("GameFeaturePlugin.ForceGFPIADDownload"),
		false,
		TEXT("Enable batch processing when processing multiple plugins and specified in protocol options."));

	// FString's AddUnique ignores case, but the on demand install matches tag sets case-sensitively (e.g. the patched
	// container fallback for "required"), so a plugin named "Required" would drop the "required" tag set.
	static void AddUniqueTagSet(FString TagSet, TArray<FString>& OutTagSets)
	{
		const bool bAlreadyAdded = OutTagSets.ContainsByPredicate([&TagSet](const FString& ExistingTagSet)
			{
				return ExistingTagSet.Equals(TagSet, ESearchCase::CaseSensitive);
			});
		if (!bAlreadyAdded)
		{
			OutTagSets.Add(MoveTemp(TagSet));
		}
	}

	void AppendAssetDependencyInstallTagSets(const FString& PluginName, EStreamingAssetInstallMode InstallMode, TArray<FString>& OutTagSets)
	{
		// Full sends no tag sets so FOnDemandIoStore::GetContainersAndPackagesForInstall installs every package in the mount.
		if (InstallMode != EStreamingAssetInstallMode::GfpRequiredOnly)
		{
			return;
		}

		if (CVarEnableBuiltinGFPStreaming.GetValueOnGameThread())
		{
			if (CVarForceEntireGFPDownload.GetValueOnGameThread())
			{
				AddUniqueTagSet(PluginName, OutTagSets);
			}
			else
			{
				// Horde builds tag each GFP's GameFeatureData under "<PluginName>_GFD" because
				// multiple GFPs share one pakchunk and "required" would be ambiguous; UEFN uses
				// "required", so requesting both works across build types. Depends on the cooked
				// _GFD tagset (FortProductChunkAssigner / FortCosmeticsBundlingCommandlet), which
				// does not exist until that content ships -- so this path is inert until then.
				AddUniqueTagSet(FString::Printf(TEXT("%s_GFD"), *PluginName), OutTagSets);
			}
		}

		AddUniqueTagSet(TEXT("required"), OutTagSets);
	}

	static TAutoConsoleVariable<bool> CVarEnableActiveMountsUnregister(TEXT("GameFeaturePlugin.EnableActiveMountsUnregister"),
		false,
		TEXT("Enable the unregister of per-plugin AssetRegistry.bin files from plugins that have them when unmounted."));

	static TAutoConsoleVariable<bool> CVarEnableActiveMountsRegister(TEXT("GameFeaturePlugin.EnableActiveMountsRegister"),
		false,
		TEXT("Enable the Register of per-plugin AssetRegistry.bin files from plugins that have them when registered."));

	static TAutoConsoleVariable<float> CVarActiveMountsTimeoutSeconds(TEXT("GameFeaturePlugin.ActiveMountsTimeoutSeconds"),
		30.0,
		TEXT("Max number of seconds to wait for AR active mounts to finish loading."));

	static TAutoConsoleVariable<bool> CVarCoalesceActiveMountsLoads(TEXT("GameFeaturePlugin.CoalesceActiveMountsLoads"),
		false,
		TEXT("With the new executor, defer the AR active mounts loads of GFPs heading for Registered and issue them as one load once none still has to mount, ")
		TEXT("instead of one AssetRegistry read per dependency depth."));

	static TAutoConsoleVariable<float> CVarCoalesceActiveMountsLoadsMaxHoldSeconds(TEXT("GameFeaturePlugin.CoalesceActiveMountsLoads.MaxHoldSeconds"),
		2.0f,
		TEXT("Max number of seconds AR active mounts loads stay deferred while waiting for other GFPs to mount."));

#if !UE_BUILD_SHIPPING
	FString DebugGFPNameMatch = "";
	static FAutoConsoleVariableRef CVarDebugGFPNameMatch(TEXT("GameFeaturePlugin.DebugGFPName"), DebugGFPNameMatch, TEXT("Set cvar and add breakpoint to \"ShouldDebugGFPNameMatch()\" To debug"));

	bool ShouldDebugGFP(const FString& GFPName)
	{
		static FString CachedDebugName;
		static TUniquePtr<FRegexPattern> Pattern;
		if (CachedDebugName != DebugGFPNameMatch)
		{
			CachedDebugName = DebugGFPNameMatch;
			if (DebugGFPNameMatch.IsEmpty())
			{
				Pattern = nullptr;
			}
			else
			{
				Pattern.Reset(new FRegexPattern(DebugGFPNameMatch));
			}
		}

		if (Pattern.IsValid())
		{
			FRegexMatcher Matcher(*Pattern, GFPName);
			if (Matcher.FindNext())
			{
				return true;
			}
		}
		return false;
	}
#else
	bool ShouldDebugGFP(const FString& GFPName)
	{
		return false;
	}
#endif
	bool ShouldDeferLocalizationDataLoad()
	{
		// Note: We don't defer localization data loading in the editor, as the editor only needs to mount plugins to use them
		return !GIsEditor && bDeferLocalizationDataLoad;
	}

	void MountLocalizationData(UGameFeaturePluginStateMachine* CurrentMachine, FGameFeaturePluginStateMachineProperties& StateProperties)
	{
		check(IsInGameThread());
		check(CurrentMachine && &CurrentMachine->StateProperties == &StateProperties);

		StateProperties.bIsLoadingLocalizationData = true;
		IPluginManager::Get().MountExplicitlyLoadedPluginLocalizationData(StateProperties.PluginName, [WeakMachine = TWeakObjectPtr<UGameFeaturePluginStateMachine>(CurrentMachine), &StateProperties, bAllowAsyncLoading = StateProperties.AllowAsyncLoading()](bool bLoadedLocalization, const FString& PluginName)
		{
			if (UGameFeaturePluginStateMachine* StateMachine = WeakMachine.Get();
				StateMachine && ensureAlways(&StateMachine->StateProperties == &StateProperties))
			{
				if (IsInGameThread())
				{
					StateProperties.bIsLoadingLocalizationData = false;
				}
				else if (bAllowAsyncLoading)
				{
					ExecuteOnGameThread(UE_SOURCE_LOCATION, [WeakMachine, &StateProperties]()
					{
						if (UGameFeaturePluginStateMachine* StateMachine = WeakMachine.Get();
							StateMachine && ensureAlways(&StateMachine->StateProperties == &StateProperties))
						{
							StateProperties.bIsLoadingLocalizationData = false;
							StateProperties.UpdateStateMachineImmediate();
						}
					});
				}
			}
		});
	}

	bool ShouldSkipVerify(const FString& PluginName)
	{
		static const FAsciiSet Wildcards("*?");
		bool bSkip = false;
		UE::String::ParseTokens(MakeStringView(GVerifyPluginSkipList), TEXTVIEW(","), [&PluginName, &bSkip](FStringView Item) {
				if (bSkip) { return; }
				if (Item.Equals(PluginName, ESearchCase::IgnoreCase))
				{
					bSkip = true;
				}
				else if (FAsciiSet::HasAny(Item, Wildcards))
				{
					FString Pattern = FString(Item); // Need to copy to null terminate
					if (FWildcardString::IsMatchSubstring(*Pattern, *PluginName, *PluginName + PluginName.Len(), ESearchCase::IgnoreCase))
					{
						bSkip = true;
					}
				}
			});
		return bSkip;
	}

	// Return a higher number for packages which it's more important to include in leak reporting, when the number of leaks we want to report is limited. 
	int32 GetPackageLeakReportingPriority(UPackage* Package)
	{	
		int32 Priority = 0;
		ForEachObjectWithPackage(Package, [&Priority](UObject* Object)
		{
			if (UWorld* World = Cast<UWorld>(Object))
			{
				Priority = 100;
				return true;
			}
			else if (Cast<UMaterialInterface>(Object))
			{
				Priority = FMath::Max(Priority, 50);
				// keep iterating in case we find a world 
			}
			return true;
		}, EGetObjectsFlags::None);
		return Priority;
	}

	bool bRealtimeMode = false;
	constexpr double RealtimeMaxFrameTime = 0.033; // 30fps
	constexpr double RealtimeAllottedTime = RealtimeMaxFrameTime / 2;

	class FRealtimeMode : public TSharedFromThis<FRealtimeMode>
	{
	public:
		~FRealtimeMode()
		{
			if (TickHandle.IsValid())
			{
				FTSTicker::RemoveTicker(MoveTemp(TickHandle));
			}

			int64 UpdateRequest = 0;
			UGameFeaturesSubsystem& Subsystem = UGameFeaturesSubsystem::Get();
			while (UpdateRequests.Dequeue(UpdateRequest))
			{
				Subsystem.TryUpdateStateMachineImmediate(UpdateRequest);
			}
		}

		void AddUpdateRequest(FGameFeaturePluginStateMachineProperties StateProperties)
		{
			UpdateRequests.Enqueue(StateProperties.Id);
			EnableTick();
		}

	private:
		void EnableTick()
		{
			if (!TickHandle.IsValid())
			{
				TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FRealtimeMode::Tick));
			}
		}

		bool Tick(float DeltaTime)
		{
			// Self-reference so we don't get destroyed during Tick
			TSharedRef<FRealtimeMode> SelfRef = AsShared();

			{
				const double StartTime = FPlatformTime::Seconds();

				UGameFeaturesSubsystem& Subsystem = UGameFeaturesSubsystem::Get();
				int64 UpdateRequest = 0;
				while (UpdateRequests.Dequeue(UpdateRequest))
				{
					Subsystem.TryUpdateStateMachineImmediate(UpdateRequest);

					const double ElapsedTime = FPlatformTime::Seconds() - StartTime;
					if ((ElapsedTime > RealtimeAllottedTime) || ((DeltaTime + ElapsedTime) > RealtimeMaxFrameTime))
					{
						break;
					}
				}
			}

			if (UpdateRequests.IsEmpty())
			{
				TickHandle.Reset();
				return false;
			}
			else
			{
				return true;
			}
		}

	private:
		TQueue<int64> UpdateRequests;
		FTSTicker::FDelegateHandle TickHandle;
	};

	static TSharedPtr<FRealtimeMode> RealtimeMode;

	static FAutoConsoleVariableRef CVarRealtimeMode(TEXT("GameFeaturePlugin.RealtimeMode"),
		bRealtimeMode,
		TEXT("Sets whether GFS realtime mode is enabled; which distributes plugin state updates over several frames"),
		FConsoleVariableDelegate::CreateLambda(
			[](IConsoleVariable* Var)
			{
				if (bUseNewExecutor)
				{
					// new executor reads bRealtimeMode directly and enforces timings
					return;
				}
				if (Var->GetBool())
				{
					if (!RealtimeMode)
					{
						RealtimeMode = MakeShared<FRealtimeMode>();
					}
				}
				else
				{
					TSharedPtr<FRealtimeMode> Rm = MoveTemp(RealtimeMode);
					Rm.Reset();
				}
			}),
			ECVF_ReadOnly);

#if WITH_EDITOR
	TMap<FString, int64> PluginsToUnloadAssets;
	FTSTicker::FDelegateHandle UnloadPluginAssetsHandle;

	bool TickUnloadPluginAssets(float /*DeltaTime*/)
	{
		UnloadPluginAssetsHandle.Reset();
	
		TArray<FString> PluginNames;
		TArray<int64> UpdateStateMachineIds;
		{
			PluginNames.Reserve(PluginsToUnloadAssets.Num());
			UpdateStateMachineIds.Reserve(PluginsToUnloadAssets.Num());
			for (TPair<FString, int64>& PluginsToUnloadAsset : PluginsToUnloadAssets)
			{
				PluginNames.Add(PluginsToUnloadAsset.Key);
				UpdateStateMachineIds.Add(PluginsToUnloadAsset.Value);
			}
			PluginsToUnloadAssets.Empty();
		}

		verify(FPluginUtils::UnloadPluginsAssets(PluginNames));

		UGameFeaturesSubsystem& Subsystem = UGameFeaturesSubsystem::Get();
		for (int64 Id : UpdateStateMachineIds)
		{
			Subsystem.TryUpdateStateMachineImmediate(Id);
		}

		return false;
	}

	void ScheduleUnloadPluginAssets(const FString& PluginName, const FGameFeaturePluginStateMachineProperties& StateProperties)
	{
		check(IsInGameThread());
		ensure(!PluginsToUnloadAssets.Contains(PluginName));
		PluginsToUnloadAssets.Add(PluginName, StateProperties.Id);
		if (!UnloadPluginAssetsHandle.IsValid())
		{
			UnloadPluginAssetsHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickUnloadPluginAssets));
		}
	}
#endif //if WITH_EDITOR

	enum class EGFPInstallLevel : uint8
	{
		Download = 0,
		Mount,
		AssetStream
	};

	struct FPluginInstallBundleReferencers
	{
		// GFPs using an install bundle and the relevant state of that GFP
		TMap<FString, EGFPInstallLevel> GFPs;
	};

	struct FPluginIoStoreOnDemandHandles
	{
		// IoStoreOnDemand assets required for initial download
		UE::IoStore::FOnDemandContentHandle DownloadHandle;
		// IoStoreOnDemand assets from AssetDependencyStreaming
		UE::IoStore::FOnDemandContentHandle StreamInHandle;
	};

	// class to manage GFPs sharing installation data
	class FGFPSharedInstallTracker
	{
	public:
		// The caller should pass all resolved bundle depenencies 
		void AddBundleRefs(const FStringView PluginName, const EGFPInstallLevel Level, const TConstArrayView<FName> Bundles)
		{
			for (const FName BundleName : Bundles)
			{
				FPluginInstallBundleReferencers& PluginRefs = InstallBundleToGFPRefs.FindOrAdd(BundleName);
				PluginRefs.GFPs.Emplace(PluginName, Level);
			}
		}

		// The caller should pass all resolved bundle depenencies 
		UE::IoStore::FOnDemandContentHandle AddOnDemandContentHandle(const FName Bundle, const EGFPInstallLevel Level)
		{
			switch(Level)
			{
			case EGFPInstallLevel::Download:
			{
				FPluginIoStoreOnDemandHandles& Handles = InstallBundleToOnDemandHandles.FindOrAdd(Bundle);
				if (!Handles.DownloadHandle.IsValid())
				{
					Handles.DownloadHandle = UE::IoStore::FOnDemandContentHandle::Create(Bundle.ToString());
				}
				return Handles.DownloadHandle;
			}
			case EGFPInstallLevel::AssetStream:
			{
				FPluginIoStoreOnDemandHandles& Handles = InstallBundleToOnDemandHandles.FindOrAdd(Bundle);
				if (!Handles.StreamInHandle.IsValid())
				{
					Handles.StreamInHandle = UE::IoStore::FOnDemandContentHandle::Create(Bundle.ToString() + TEXTVIEW("/deps"));
				}
				return Handles.StreamInHandle;
			}
			};

			return {};
		}

		// Bundle manager request completions, broadcast once this tracker has seen them. GFP states wait on this instead of
		// IInstallBundleManager::InstallBundleCompleteDelegate, so a completion never finds its bundle still marked in flight.
		FInstallBundleCompleteMultiDelegate BundleCompleteDelegate;

		// Requests only the bundles no GFP request has installed or is still installing at this level, so a bundle gets one
		// bundle manager request per level however many GFPs need it. Bundles still being installed for another GFP come back
		// in BundlesEnqueued without a new request; wait for those on BundleCompleteDelegate.
		TValueOrError<FInstallBundleRequestInfo, EInstallBundleResult> RequestBundles(
			IInstallBundleManager& BundleManager,
			const TConstArrayView<FName> Bundles,
			const EInstallBundleRequestFlags Flags,
			const ELogVerbosity::Type LogVerbosityOverride = ELogVerbosity::NoLogging)
		{
			BindBundleManagerDelegates();

			const ERequestLevel Level = GetRequestLevel(Flags);
			// The state stays tracked while sharing is off, so turning it back on mid-session starts from the right state
			const bool bShareRequests = CVarShareInstallBundleRequests.GetValueOnGameThread();
			TOptional<FInstallBundleCombinedInstallState> InstallState;
			TArray<FName> BundlesToRequest;
			TArray<FName> BundlesInFlight;
			for (const FName BundleName : Bundles)
			{
				FBundleRequestState* State = bShareRequests ? BundleRequestStates.Find(BundleName) : nullptr;
				if (State && State->Installed >= Level)
				{
					if (!InstallState)
					{
						InstallState = GetInstallState(BundleManager, Bundles);
					}
					if (IsInstalledInBundleManager(*InstallState, BundleName, Level))
					{
						continue;
					}
					State->Installed = ERequestLevel::None;
				}

				// Asking the bundle manager again replaces a canceled request, so only join one that is still live
				if (State && State->InFlight >= Level && BundleManager.GetBundleProgress(BundleName).IsSet())
				{
					BundlesInFlight.Add(BundleName);
				}
				else
				{
					BundlesToRequest.Add(BundleName);
				}
			}

			FInstallBundleRequestInfo RequestInfo;
			if (!BundlesToRequest.IsEmpty())
			{
				TValueOrError<FInstallBundleRequestInfo, EInstallBundleResult> MaybeRequestInfo = BundleManager.RequestUpdateContent(BundlesToRequest, Flags, LogVerbosityOverride);
				if (MaybeRequestInfo.HasError())
				{
					return MaybeRequestInfo;
				}
				RequestInfo = MaybeRequestInfo.StealValue();

				for (const FInstallBundleRequestResultInfo& BundleResult : RequestInfo.BundleResults)
				{
					FBundleRequestState& State = BundleRequestStates.FindOrAdd(BundleResult.BundleName);
					State.Installed = FMath::Max(State.Installed, Level);
				}
				for (const FName BundleName : RequestInfo.BundlesEnqueued)
				{
					FBundleRequestState& State = BundleRequestStates.FindOrAdd(BundleName);
					State.InFlight = FMath::Max(State.InFlight, Level);
				}
			}

			if (!BundlesInFlight.IsEmpty())
			{
				RequestInfo.InfoFlags |= EInstallBundleRequestInfoFlags::EnqueuedBundles;
				RequestInfo.BundlesEnqueued.Append(BundlesInFlight);
			}
			return MakeValue(MoveTemp(RequestInfo));
		}

		// The caller should pass all resolved bundle depenencies 
		TArray<FName> Release(
			const FStringView PluginName, const EGFPInstallLevel InLevel, const TConstArrayView<FName> Bundles)
		{
			uint32 PluginNameHash = GetTypeHash(PluginName);
			TArray<FName> BundlesToRelease;
			for (const FName Bundle : Bundles)
			{
				bool bRelease = true;

				FPluginInstallBundleReferencers* PluginRefs = InstallBundleToGFPRefs.Find(Bundle);
				if (PluginRefs)
				{
					EGFPInstallLevel* Level = PluginRefs->GFPs.FindByHash(PluginNameHash, PluginName);
					if (Level && *Level >= InLevel)
					{
						switch(*Level)
						{
						case EGFPInstallLevel::Download:
							PluginRefs->GFPs.RemoveByHash(PluginNameHash, PluginName);
							break;
						case EGFPInstallLevel::Mount:
							(*Level) = EGFPInstallLevel::Download;
							break;
						case EGFPInstallLevel::AssetStream:
							(*Level) = EGFPInstallLevel::Mount;
							break;
						}
					}

					for (TPair<FString, EGFPInstallLevel>& GFPRef : PluginRefs->GFPs)
					{
						if (GFPRef.Value >= InLevel)
						{
							bRelease = false;
							break;
						}
					}

					if (PluginRefs->GFPs.IsEmpty())
					{
						InstallBundleToGFPRefs.Remove(Bundle);
					}
				}

				if (bRelease)
				{
					BundlesToRelease.Add(Bundle);
					if (InLevel != EGFPInstallLevel::AssetStream)
					{
						// Ask the bundle manager again, so a new request can cancel this release before it runs
						ResetInstalledLevel(Bundle);
					}
				}
			}

			switch(InLevel)
			{
			case EGFPInstallLevel::Download:
				for (const FName Bundle : BundlesToRelease)
				{
					InstallBundleToOnDemandHandles.Remove(Bundle);
				}
				break;
			case EGFPInstallLevel::AssetStream:
				for (const FName& Bundle : BundlesToRelease)
				{
					FPluginIoStoreOnDemandHandles* Handles = InstallBundleToOnDemandHandles.Find(Bundle);
					if (Handles)
					{
						Handles->StreamInHandle.Reset();
					}
				}
				break;
			}

			return BundlesToRelease;
		}

	private:
		// A mount request also downloads, so each level covers the ones below it
		enum class ERequestLevel : uint8
		{
			None,
			Download,
			Mount
		};

		struct FBundleRequestState
		{
			// Highest level a request completed at, reset when the bundle is released or unmounted or a request for it fails
			ERequestLevel Installed = ERequestLevel::None;
			// Level of the request still in flight
			ERequestLevel InFlight = ERequestLevel::None;
		};

		static ERequestLevel GetRequestLevel(const EInstallBundleRequestFlags Flags)
		{
			return EnumHasAnyFlags(Flags, EInstallBundleRequestFlags::SkipMount) ? ERequestLevel::Download : ERequestLevel::Mount;
		}

		static FInstallBundleCombinedInstallState GetInstallState(const IInstallBundleManager& BundleManager, const TConstArrayView<FName> Bundles)
		{
			TValueOrError<FInstallBundleCombinedInstallState, EInstallBundleResult> MaybeInstallState = BundleManager.GetInstallStateSynchronous(Bundles, false);
			return MaybeInstallState.HasValue() ? MaybeInstallState.StealValue() : FInstallBundleCombinedInstallState();
		}

		// Sources can change a bundle's state without the tracker seeing it, e.g. when a newer version of a downloaded bundle
		// becomes available, so the bundle manager has to agree before a request is skipped
		static bool IsInstalledInBundleManager(const FInstallBundleCombinedInstallState& InstallState, const FName BundleName, const ERequestLevel Level)
		{
			if (Level == ERequestLevel::Mount)
			{
				return InstallState.MountedBundles.Contains(BundleName);
			}
			const EInstallBundleInstallState* BundleState = InstallState.IndividualBundleStates.Find(BundleName);
			return BundleState && *BundleState == EInstallBundleInstallState::UpToDate;
		}

		// The bundle manager keeps one live request per bundle and drops the completion of a request it replaces, unless the
		// replacement is queued while that completion is being broadcast, e.g. by a listener called before this tracker.
		// A live request that has not started yet is such a replacement.
		static bool IsReplacedDuringCompletion(const FName BundleName)
		{
			TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
			if (!BundleManager)
			{
				return false;
			}
			const TOptional<FInstallBundleProgress> Progress = BundleManager->GetBundleProgress(BundleName);
			return Progress && Progress->Status == EInstallBundleStatus::Requested;
		}

		// Releasing a bundle or failing a request for it drops its cache reservation in the bundle manager, so its downloaded
		// files can be evicted even when they are still on disk
		void ResetInstalledLevel(const FName BundleName)
		{
			if (FBundleRequestState* State = BundleRequestStates.Find(BundleName))
			{
				State->Installed = ERequestLevel::None;
			}
		}

		void BindBundleManagerDelegates()
		{
			if (bBoundBundleManagerDelegates)
			{
				return;
			}
			bBoundBundleManagerDelegates = true;
			IInstallBundleManager::InstallBundleCompleteDelegate.AddRaw(this, &FGFPSharedInstallTracker::OnBundleRequestComplete);
			IInstallBundleManager::PaksUnmountingDelegate.AddRaw(this, &FGFPSharedInstallTracker::OnPaksUnmounting);
			IInstallBundleManager::ReleasedDelegate.AddRaw(this, &FGFPSharedInstallTracker::OnBundleReleased);
		}

		void OnBundleRequestComplete(FInstallBundleRequestResultInfo BundleResult)
		{
			if (FBundleRequestState* State = BundleRequestStates.Find(BundleResult.BundleName))
			{
				// A replaced request may have been download-only, so it counts as a download at most. The GFPs waiting on it
				// wait for the replacement's completion instead.
				if (State->InFlight != ERequestLevel::None && IsReplacedDuringCompletion(BundleResult.BundleName))
				{
					State->Installed = BundleResult.Result == EInstallBundleResult::OK ? FMath::Max(State->Installed, ERequestLevel::Download) : ERequestLevel::None;
					return;
				}

				if (BundleResult.Result == EInstallBundleResult::OK)
				{
					State->Installed = FMath::Max(State->Installed, State->InFlight);
				}
				else
				{
					State->Installed = ERequestLevel::None;
				}
				State->InFlight = ERequestLevel::None;
			}

			BundleCompleteDelegate.Broadcast(MoveTemp(BundleResult));
		}

		void OnPaksUnmounting(const FInstallBundlePaksUnmountingInfo& UnmountingInfo)
		{
			ResetInstalledLevel(UnmountingInfo.BundleName);
		}

		void OnBundleReleased(FInstallBundleReleaseRequestResultInfo ReleaseResult)
		{
			if (ReleaseResult.Result == EInstallBundleReleaseResult::OK)
			{
				ResetInstalledLevel(ReleaseResult.BundleName);
			}
		}

		TMap<FName, FPluginInstallBundleReferencers> InstallBundleToGFPRefs;
		TMap<FName, FPluginIoStoreOnDemandHandles> InstallBundleToOnDemandHandles;
		TMap<FName, FBundleRequestState> BundleRequestStates;
		bool bBoundBundleManagerDelegates = false;
	};

	static FGFPSharedInstallTracker GFPSharedInstallTracker;

	// Callback delegates are moved to the stack before broadcasting.
	// This class tracks callback delegates on the stack to handle removing callbacks from them
	// for state machines that are also on the stack.
	template<typename TCallbackMultiDelegate> 
		requires 
			std::is_same_v<TCallbackMultiDelegate, FDestinationGameFeaturePluginState::FOnDestinationStateReached> ||
			std::is_same_v<TCallbackMultiDelegate, FGameFeaturePluginStateMachineProperties::FOnTransitionCanceled>
	class TBroadcastingCallback
	{
	public:
		TCallbackMultiDelegate CallbackDelegate;

	private:
		TBroadcastingCallback<TCallbackMultiDelegate>* Next = nullptr;
		inline static TBroadcastingCallback<TCallbackMultiDelegate>* Head = nullptr;

	public:
		TBroadcastingCallback(TCallbackMultiDelegate&& InCallbackDelegate)
			: CallbackDelegate(MoveTemp(InCallbackDelegate))
			, Next(Head)
		{
			Head = this;
		}

		~TBroadcastingCallback()
		{
			Head = Next;
		}

		static void RemovePendingCallback(FDelegateHandle InHandle)
		{
			TBroadcastingCallback<TCallbackMultiDelegate>* Current = Head;
			while (Current)
			{
				Current->CallbackDelegate.Remove(InHandle);
				Current = Current->Next;
			}
		}

		static void RemovePendingCallback(FDelegateUserObject InObject)
		{
			TBroadcastingCallback<TCallbackMultiDelegate>* Current = Head;
			while (Current)
			{
				Current->CallbackDelegate.RemoveAll(InObject);
				Current = Current->Next;
			}
		}
	};

	using FBroadcastingOnDestinationStateReached = TBroadcastingCallback<FDestinationGameFeaturePluginState::FOnDestinationStateReached>;
	using FBroadcastingOnTransitionCanceled = TBroadcastingCallback<FGameFeaturePluginStateMachineProperties::FOnTransitionCanceled>;

	static FName GetStateName(EGameFeaturePluginState State)
	{
		switch (State)
		{
			#define X(inEnum, inText) \
				case EGameFeaturePluginState::inEnum: \
				{ \
					static const FName Name_##inEnum = FName(TEXT("GFP_") #inEnum); \
					return Name_##inEnum; \
				}

			GAME_FEATURE_PLUGIN_STATE_LIST(X)

			#undef X
		}

		return FName(TEXT("Unknown"));
	};

	// Default next state to transition to when transitioning down towards Terminal
	static constexpr EGameFeaturePluginState NextStateTowardsTerminal[EGameFeaturePluginState::MAX] = 
	{
		/* Uninitialized */ 				EGameFeaturePluginState::Uninitialized,
		/* Terminal */ 						EGameFeaturePluginState::Terminal,
		/* UnknownStatus */ 				EGameFeaturePluginState::Terminal,
		/* Uninstalled */ 					EGameFeaturePluginState::Terminal,
		/* Uninstalling */					EGameFeaturePluginState::Uninstalled,
		/* ErrorUninstalling */ 			EGameFeaturePluginState::Uninstalling, // NOTE: May not need to uninstall
		/* CheckingStatus */ 				EGameFeaturePluginState::StatusKnown, // NOTE: No down transition
		/* ErrorCheckingStatus */ 			EGameFeaturePluginState::Terminal,
		/* ErrorUnavailable */ 				EGameFeaturePluginState::Terminal,
		/* StatusKnown */ 					EGameFeaturePluginState::Uninstalling, // NOTE: May not need to uninstall
		/* Releasing */ 					EGameFeaturePluginState::StatusKnown,
		/* ErrorManagingData */ 			EGameFeaturePluginState::Releasing, // TODO: Confirm
		/* Downloading */ 					EGameFeaturePluginState::Installed, // NOTE: No down transition
		/* Installed */ 					EGameFeaturePluginState::Releasing,
		/* ErrorMounting */ 				EGameFeaturePluginState::Unmounting,
		/* ErrorWaitingForDependencies */	EGameFeaturePluginState::Unmounting,
		/* ErrorRegistering */		 		EGameFeaturePluginState::Unregistering,
		/* WaitingForDependencies */ 		EGameFeaturePluginState::AssetDependencyStreaming, // NOTE: No down transition
		/* AssetDependencyStreamOut */	 	EGameFeaturePluginState::Unmounting,
		/* ErrorAssetDependencyStreaming */ EGameFeaturePluginState::AssetDependencyStreamOut,
		/* AssetDependencyStreaming */ 		EGameFeaturePluginState::Registering, // NOTE: No down transition
		/* Unmounting */ 					EGameFeaturePluginState::Installed,
		/* Mounting */ 						EGameFeaturePluginState::WaitingForDependencies, // NOTE: No down transition
		/* Unregistering */ 				EGameFeaturePluginState::AssetDependencyStreamOut,
		/* Registering */ 					EGameFeaturePluginState::Registered, // NOTE: No down transition
		/* Registered */ 					EGameFeaturePluginState::Unregistering,
		/* ErrorLoading */					EGameFeaturePluginState::Unloading,
		/* Unloading */ 					EGameFeaturePluginState::Registered,
		/* Loading */ 						EGameFeaturePluginState::Loaded, // NOTE: No down transitoin
		/* Loaded */ 						EGameFeaturePluginState::Unloading,
		/* ErrorActivatingDependencies */	EGameFeaturePluginState::Unloading,
		/* ActivatingDependencies */ 		EGameFeaturePluginState::Activating, // NOTE: No down transition
		/* Deactivating */ 					EGameFeaturePluginState::Loaded,
		/* ErrorDeactivatingDependencies */	EGameFeaturePluginState::DeactivatingDependencies,
		/* DeactivatingDependencies */ 		EGameFeaturePluginState::Deactivating,
		/* Activating */ 					EGameFeaturePluginState::Active, // NOTE: No down transition
		/* Active */ 						EGameFeaturePluginState::DeactivatingDependencies,
	};
	// Default next state to transition to when transitioning up towards Active
	static constexpr EGameFeaturePluginState NextStateTowardsActive[EGameFeaturePluginState::MAX] = 
	{
		/* Uninitialized */ 				EGameFeaturePluginState::UnknownStatus,
		/* Terminal */ 						EGameFeaturePluginState::Terminal, // No up transition, must be recreated
		/* UnknownStatus */ 				EGameFeaturePluginState::CheckingStatus,
		/* Uninstalled */ 					EGameFeaturePluginState::CheckingStatus,
		/* Uninstalling */					EGameFeaturePluginState::Uninstalled, // NOTE: No up transition
		/* ErrorUninstalling */ 			EGameFeaturePluginState::StatusKnown,
		/* CheckingStatus */ 				EGameFeaturePluginState::StatusKnown,
		/* ErrorCheckingStatus */ 			EGameFeaturePluginState::CheckingStatus,
		/* ErrorUnavailable */ 				EGameFeaturePluginState::CheckingStatus,
		/* StatusKnown */ 					EGameFeaturePluginState::Downloading, // NOTE: May go straight to Installed
		/* Releasing */ 					EGameFeaturePluginState::StatusKnown, // NOTE: No up transition
		/* ErrorManagingData */ 			EGameFeaturePluginState::Downloading,
		/* Downloading */ 					EGameFeaturePluginState::Installed,
		/* Installed */ 					EGameFeaturePluginState::Mounting,
		/* ErrorMounting */ 				EGameFeaturePluginState::Mounting,
		/* ErrorWaitingForDependencies */	EGameFeaturePluginState::WaitingForDependencies,
		/* ErrorRegistering */		 		EGameFeaturePluginState::Registering,
		/* WaitingForDependencies */ 		EGameFeaturePluginState::AssetDependencyStreaming,
		/* AssetDependencyStreamOut */	 	EGameFeaturePluginState::Unmounting, // NOTE: No up transition
		/* ErrorAssetDependencyStreaming */ EGameFeaturePluginState::AssetDependencyStreaming,
		/* AssetDependencyStreaming */ 		EGameFeaturePluginState::Registering,
		/* Unmounting */ 					EGameFeaturePluginState::Installed, // NOTE: No up transition
		/* Mounting */ 						EGameFeaturePluginState::WaitingForDependencies,
		/* Unregistering */ 				EGameFeaturePluginState::AssetDependencyStreamOut, // NOTE: No up transition
		/* Registering */ 					EGameFeaturePluginState::Registered,
		/* Registered */ 					EGameFeaturePluginState::Loading,
		/* ErrorLoading */					EGameFeaturePluginState::Loading,
		/* Unloading */ 					EGameFeaturePluginState::Registered, // NOTE: No up transition
		/* Loading */ 						EGameFeaturePluginState::Loaded,
		/* Loaded */ 						EGameFeaturePluginState::ActivatingDependencies,
		/* ErrorActivatingDependencies */	EGameFeaturePluginState::ActivatingDependencies,
		/* ActivatingDependencies */ 		EGameFeaturePluginState::Activating,
		/* Deactivating */ 					EGameFeaturePluginState::Loaded, // NOTE: No up transition
		/* ErrorDeactivatingDependencies */	EGameFeaturePluginState::DeactivatingDependencies,
		/* DeactivatingDependencies */ 		EGameFeaturePluginState::Deactivating, // NOTE: No up transition
		/* Activating */ 					EGameFeaturePluginState::Active,
		/* Active */ 						EGameFeaturePluginState::Active
	};
	// Default next state to transition to when encountering an error
	static constexpr EGameFeaturePluginState NextStateOnError[EGameFeaturePluginState::MAX] = 
	{
		/* Uninitialized */ 				EGameFeaturePluginState::Uninitialized,// No errors handled
		/* Terminal */ 						EGameFeaturePluginState::Terminal, // No errors handled
		/* UnknownStatus */ 				EGameFeaturePluginState::UnknownStatus, // No errors handled
		/* Uninstalled */ 					EGameFeaturePluginState::Uninstalled, // No errors handled
		/* Uninstalling */					EGameFeaturePluginState::ErrorUninstalling, 
		/* ErrorUninstalling */ 			EGameFeaturePluginState::ErrorUninstalling, // Already an error state
		/* CheckingStatus */ 				EGameFeaturePluginState::ErrorCheckingStatus,
		/* ErrorCheckingStatus */ 			EGameFeaturePluginState::ErrorCheckingStatus, // Already an error state
		/* ErrorUnavailable */ 				EGameFeaturePluginState::ErrorUnavailable, // Already an error state
		/* StatusKnown */ 					EGameFeaturePluginState::StatusKnown, // No errors handled
		/* Releasing */ 					EGameFeaturePluginState::ErrorManagingData, 
		/* ErrorManagingData */ 			EGameFeaturePluginState::ErrorManagingData, // Already an error state
		/* Downloading */ 					EGameFeaturePluginState::ErrorManagingData,
		/* Installed */ 					EGameFeaturePluginState::Installed, // No errors handled
		/* ErrorMounting */ 				EGameFeaturePluginState::ErrorMounting, // Already an error state
		/* ErrorWaitingForDependencies */	EGameFeaturePluginState::ErrorWaitingForDependencies, // Already an error state
		/* ErrorRegistering */		 		EGameFeaturePluginState::ErrorRegistering, // Already an error state
		/* WaitingForDependencies */ 		EGameFeaturePluginState::ErrorWaitingForDependencies,
		/* AssetDependencyStreamOut */	 	EGameFeaturePluginState::ErrorAssetDependencyStreaming, 
		/* ErrorAssetDependencyStreaming */ EGameFeaturePluginState::ErrorAssetDependencyStreaming, // Already an error state
		/* AssetDependencyStreaming */ 		EGameFeaturePluginState::ErrorAssetDependencyStreaming,
		/* Unmounting */ 					EGameFeaturePluginState::ErrorMounting,
		/* Mounting */ 						EGameFeaturePluginState::ErrorMounting,
		/* Unregistering */ 				EGameFeaturePluginState::AssetDependencyStreamOut, // NOTE: No up transition
		/* Registering */ 					EGameFeaturePluginState::ErrorRegistering,
		/* Registered */ 					EGameFeaturePluginState::Registered, // No errors handled
		/* ErrorLoading */					EGameFeaturePluginState::Loading,
		/* Unloading */ 					EGameFeaturePluginState::ErrorLoading, 
		/* Loading */ 						EGameFeaturePluginState::ErrorLoading,
		/* Loaded */ 						EGameFeaturePluginState::Loaded, // No errors handled
		/* ErrorActivatingDependencies */	EGameFeaturePluginState::ErrorActivatingDependencies, // Already an error state
		/* ActivatingDependencies */ 		EGameFeaturePluginState::ErrorActivatingDependencies,
		/* Deactivating */ 					EGameFeaturePluginState::Deactivating, // No errors handled
		/* ErrorDeactivatingDependencies */	EGameFeaturePluginState::ErrorActivatingDependencies, // Already an error state
		/* DeactivatingDependencies */ 		EGameFeaturePluginState::ErrorDeactivatingDependencies, 
		/* Activating */ 					EGameFeaturePluginState::Activating, // No errors handled
		/* Active */ 						EGameFeaturePluginState::Active // No errors handled
	};
	static constexpr EGameFeaturePluginStateType StateType[EGameFeaturePluginState::MAX] = 
	{
		/* Uninitialized */ 				EGameFeaturePluginStateType::Transition,
		/* Terminal */ 						EGameFeaturePluginStateType::Destination,
		/* UnknownStatus */ 				EGameFeaturePluginStateType::Destination,
		/* Uninstalled */ 					EGameFeaturePluginStateType::Destination,
		/* Uninstalling */					EGameFeaturePluginStateType::Transition,
		/* ErrorUninstalling */ 			EGameFeaturePluginStateType::Error,
		/* CheckingStatus */ 				EGameFeaturePluginStateType::Transition,
		/* ErrorCheckingStatus */ 			EGameFeaturePluginStateType::Error,
		/* ErrorUnavailable */ 				EGameFeaturePluginStateType::Error,
		/* StatusKnown */ 					EGameFeaturePluginStateType::Destination,
		/* Releasing */ 					EGameFeaturePluginStateType::Transition,
		/* ErrorManagingData */ 			EGameFeaturePluginStateType::Error,
		/* Downloading */ 					EGameFeaturePluginStateType::Transition,
		/* Installed */ 					EGameFeaturePluginStateType::Destination,
		/* ErrorMounting */ 				EGameFeaturePluginStateType::Error,
		/* ErrorWaitingForDependencies */	EGameFeaturePluginStateType::Error,
		/* ErrorRegistering */		 		EGameFeaturePluginStateType::Error,
		/* WaitingForDependencies */ 		EGameFeaturePluginStateType::Transition,
		/* AssetDependencyStreamOut */	 	EGameFeaturePluginStateType::Transition,
		/* ErrorAssetDependencyStreaming */ EGameFeaturePluginStateType::Error,
		/* AssetDependencyStreaming */ 		EGameFeaturePluginStateType::Transition,
		/* Unmounting */ 					EGameFeaturePluginStateType::Transition,
		/* Mounting */ 						EGameFeaturePluginStateType::Transition,
		/* Unregistering */ 				EGameFeaturePluginStateType::Transition,
		/* Registering */ 					EGameFeaturePluginStateType::Transition,
		/* Registered */ 					EGameFeaturePluginStateType::Destination,
		/* ErrorLoading */					EGameFeaturePluginStateType::Error,
		/* Unloading */ 					EGameFeaturePluginStateType::Transition,
		/* Loading */ 						EGameFeaturePluginStateType::Transition,
		/* Loaded */ 						EGameFeaturePluginStateType::Destination,
		/* ErrorActivatingDependencies */	EGameFeaturePluginStateType::Error,
		/* ActivatingDependencies */ 		EGameFeaturePluginStateType::Transition,
		/* Deactivating */ 					EGameFeaturePluginStateType::Transition,
		/* ErrorDeactivatingDependencies */	EGameFeaturePluginStateType::Error,
		/* DeactivatingDependencies */ 		EGameFeaturePluginStateType::Transition,
		/* Activating */ 					EGameFeaturePluginStateType::Transition,
		/* Active */ 						EGameFeaturePluginStateType::Destination,
	};
}

void SerializeForLog(FCbWriter& Writer, FGameFeaturePluginStateRange InRange)
{
	Writer.BeginObject();
	Writer.AddString(ANSITEXTVIEW("$type"), ANSITEXTVIEW("GameFeaturePluginStateRange"));
	Writer.AddString(ANSITEXTVIEW("$format"), ANSITEXTVIEW("({MinState}, {MaxState})"));
	Writer << ANSITEXTVIEW("MinState") << InRange.MinState;
	Writer << ANSITEXTVIEW("MaxState") <<  InRange.MaxState;
	Writer.EndObject();
}

void FGameFeaturePluginStateStatus::SetTransition(EGameFeaturePluginState InTransitionToState)
{
	TransitionToState = InTransitionToState;
	TransitionResult.ErrorCode = MakeValue();
	TransitionResult.OptionalErrorText = FText();
}

void FGameFeaturePluginStateStatus::SetTransitionError(EGameFeaturePluginState TransitionToErrorState, UE::GameFeatures::FResult TransitionResultIn, bool bInSuppressErrorLog /*= false*/)
{
	if (ensureAlwaysMsgf(TransitionResultIn.HasError(), TEXT("Invalid call to SetTransitionError with an FResult that isn't an error! TransitionToErrorState: %s"), *UE::GameFeatures::ToString(TransitionToErrorState)))
	{
		TransitionResult = MoveTemp(TransitionResultIn);
	}
	else
	{
		//Logic error using a non-error FResult, so just generate a general error to keep the SetTransitionError intent
		TransitionResult = MakeError(TEXT("Invalid_Transition_Error"));
	}

	TransitionToState = TransitionToErrorState;
	bSuppressErrorLog = bInSuppressErrorLog;
}

UE::GameFeatures::FResult FGameFeaturePluginState::GetErrorResult(const FString& ErrorCode, const FText OptionalErrorText/*= FText()*/) const
{
	return GetErrorResult(TEXT(""), ErrorCode, OptionalErrorText);
}

UE::GameFeatures::FResult FGameFeaturePluginState::GetErrorResult(const FString& ErrorNamespaceAddition, const FString& ErrorCode, const FText OptionalErrorText/*= FText()*/) const
{
	const FString StateName = UE::GameFeatures::ToString(UGameFeaturesSubsystem::Get().GetPluginState(StateProperties.PluginIdentifier));
	const FString ErrorCodeEnding = ErrorNamespaceAddition.IsEmpty() ? ErrorCode : ErrorNamespaceAddition + ErrorCode;
	const FString CompleteErrorCode = FString::Printf(TEXT("%s%s.%s"), *UE::GameFeatures::StateMachineErrorNamespace, *StateName, *ErrorCodeEnding);
	return UE::GameFeatures::FResult(MakeError(CompleteErrorCode), OptionalErrorText);
}

UE::GameFeatures::FResult FGameFeaturePluginState::GetErrorResult(const FString& ErrorNamespaceAddition, const EInstallBundleResult ErrorResult) const
{
	UE::GameFeatures::FResult BaseResult = GetErrorResult(ErrorNamespaceAddition, LexToString(ErrorResult));
	BaseResult.OptionalErrorText = UE::GameFeatures::CommonErrorCodes::GetErrorTextForBundleResult(ErrorResult);
	return MoveTemp(BaseResult);
}

UE::GameFeatures::FResult FGameFeaturePluginState::GetErrorResult(const FString& ErrorNamespaceAddition, const EInstallBundleReleaseResult ErrorResult) const
{
	UE::GameFeatures::FResult BaseResult = GetErrorResult(ErrorNamespaceAddition, LexToString(ErrorResult));
	BaseResult.OptionalErrorText = UE::GameFeatures::CommonErrorCodes::GetErrorTextForReleaseResult(ErrorResult);
	return MoveTemp(BaseResult);
}

void SerializeForLog(FCbWriter& Writer, EGameFeaturePluginState State)
{
#define STATE_TO_STRING(NAME, LOCNAME) case EGameFeaturePluginState::NAME: Writer.AddString(TEXT(#NAME)); break;
	switch (State)
	{
GAME_FEATURE_PLUGIN_STATE_LIST(STATE_TO_STRING)
	}
#undef STATE_TO_STRING
	
}

FGameFeaturePluginState::FGameFeaturePluginState(EGameFeaturePluginState InState, FGameFeaturePluginStateMachineProperties& InStateProperties)
	: StateProperties(InStateProperties)
	, State(InState)
	, StateObjectSerial(UE::GameFeatures::NextStateObjectSerial.fetch_add(1, std::memory_order_relaxed))
{
}

FGameFeaturePluginState::~FGameFeaturePluginState()
{
	CleanupDeferredUpdateCallbacks();
}

UE::GameFeatures::FStateObjectHandle FGameFeaturePluginState::GetStateObjectHandle() const
{
	return UE::GameFeatures::FStateObjectHandle{ UGameFeaturePluginStateMachine::FindOwner(StateProperties), State, StateObjectSerial };
}

UE::GameFeatures::FResult FGameFeaturePluginState::TryUpdateProtocolOptions(const FGameFeatureProtocolOptions& NewOptions)
{
	UE::GameFeatures::FResult Result = StateProperties.ValidateProtocolOptionsUpdate(NewOptions);

	if (!Result.HasError())
	{
		StateProperties.ProtocolOptions = NewOptions;
	}
	return Result;
}

FDestinationGameFeaturePluginState* FGameFeaturePluginState::AsDestinationState()
{
	FDestinationGameFeaturePluginState* Ret = nullptr;

	EGameFeaturePluginStateType Type = UE::GameFeatures::GetStateType(State);
	if (Type == EGameFeaturePluginStateType::Destination || Type == EGameFeaturePluginStateType::Error)
	{
		Ret = static_cast<FDestinationGameFeaturePluginState*>(this);
	}

	return Ret;
}

FErrorGameFeaturePluginState* FGameFeaturePluginState::AsErrorState()
{
	FErrorGameFeaturePluginState* Ret = nullptr;

	if (UE::GameFeatures::GetStateType(State) == EGameFeaturePluginStateType::Error)
	{
		Ret = static_cast<FErrorGameFeaturePluginState*>(this);
	}

	return Ret;
}

void FGameFeaturePluginState::UpdateStateMachineDeferred(float Delay /*= 0.0f*/) const
{
	// If the shared executor is enabled, don't create an individual callback for this state
	if (StateProperties.UpdateStateMachineDeferred(Delay))
	{
		return;
	}
	CleanupDeferredUpdateCallbacks();

	GFP_STATE_LOG(VeryVerbose, "queueing deferred update");
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float dts) mutable
	{
		// @note Release FGameFeaturePluginState::TickHandle first in case the termination callback triggers a GC and destroys the state machine
		TickHandle.Reset();
		StateProperties.UpdateStateMachineImmediate();
		return false;
	}), Delay);
}

void FGameFeaturePluginState::UpdateStateMachineImmediate() const
{
	StateProperties.UpdateStateMachineImmediate();
}

void FGameFeaturePluginState::UpdateProgress(float Progress) const
{
	StateProperties.StateProgress = Progress; 
}

bool FGameFeaturePluginState::CanBatchProcess() const
{
	// Batch processing is tick driven so is technically "async". 
	// Hence if we are sync loading, avoid using batch processing since it could impact order of operations.
	return UseAsyncLoading();
}

bool FGameFeaturePluginState::IsWaitingForBatchProcessing() const
{
	return StateProperties.IsWaitingForBatchProcessing();
}

bool FGameFeaturePluginState::WasBatchProcessed() const
{
	return StateProperties.WasBatchProcessed();
}

void FGameFeaturePluginState::CleanupDeferredUpdateCallbacks() const
{
	if (TickHandle.IsValid())
	{
		FTSTicker::RemoveTicker(TickHandle);
		TickHandle.Reset();
	}
}

bool FGameFeaturePluginState::ShouldVisitUninstallStateBeforeTerminal() const
{
	switch (StateProperties.GetPluginProtocol())
	{
		case (EGameFeaturePluginProtocol::InstallBundle):
		{
			//InstallBundleProtocol's have a MetaData that controlls if they uninstall currently
			return StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>().bUninstallBeforeTerminate;
		}

		//Default behavior is to just Terminate
		default:
		{
			return false;
		}
	}
}

bool FGameFeaturePluginState::AllowIniLoading() const
{
	switch (StateProperties.GetPluginProtocol())
	{
	case (EGameFeaturePluginProtocol::InstallBundle):
	{
		//InstallBundleProtocol's have a MetaData that controls if INI loading is allowed
		//The protocol default is not to allow INI loading since the source is likely untrusted
		return StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>().bAllowIniLoading;
	}

	//Default behavior is to allow INI loading
	default:
	{
		return true;
	}
	}
}

bool FGameFeaturePluginState::AllowAsyncLoading() const
{
	return StateProperties.AllowAsyncLoading();
}

bool FGameFeaturePluginState::UseAsyncLoading() const
{
	return AllowAsyncLoading() && UE::GameFeatures::CVarAsyncLoad.GetValueOnGameThread();
}

void FDestinationGameFeaturePluginState::UpdateState(FGameFeaturePluginStateStatus& StateStatus)
{
	if (StateProperties.Destination < StateProperties.CurrentState)
	{
		StateStatus.SetTransition(UE::GameFeatures::NextStateTowardsTerminal[StateProperties.CurrentState]);
	}
	else if (StateProperties.Destination > StateProperties.CurrentState)
	{
		StateStatus.SetTransition(UE::GameFeatures::NextStateTowardsActive[StateProperties.CurrentState]);
	}
}

void FDestinationGameFeaturePluginState::TryCancelState()
{
}

void FDestinationGameFeaturePluginState::EndState()
{
}

/*
=========================================================
  States
=========================================================
*/

template<typename TransitionPolicy>
struct FTransitionDependenciesGameFeaturePluginState : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual ~FTransitionDependenciesGameFeaturePluginState()
	{
		ClearDependencies();
	}

	virtual void BeginState() override
	{
		ClearDependencies();
		bCheckedRealtimeMode = false;
	}

	virtual void EndState() override
	{
		ClearDependencies();
		bCheckedRealtimeMode = false;
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (!bCheckedRealtimeMode)
		{
			bCheckedRealtimeMode = true;
			if (UE::GameFeatures::RealtimeMode)
			{
				UE::GameFeatures::RealtimeMode->AddUpdateRequest(StateProperties);
				return;
			}
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_TransitionDependencies);
		checkf(!StateProperties.PluginInstalledFilename.IsEmpty(), TEXT("PluginInstalledFilename must be set by the loading dependencies phase. PluginURL: %s"), *StateProperties.PluginIdentifier.GetFullPluginURL());
		checkf(FPaths::GetExtension(StateProperties.PluginInstalledFilename) == TEXT("uplugin"), TEXT("PluginInstalledFilename must have a uplugin extension. PluginURL: %s"), *StateProperties.PluginIdentifier.GetFullPluginURL());

		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
		if (!bRequestedDependencies)
		{
			TArray<UGameFeaturePluginStateMachine*> Dependencies;
			if (!TransitionPolicy::GetPluginDependencyStateMachines(StateProperties, Dependencies))
			{
				// Failed to query dependencies
				StateStatus.SetTransitionError(TransitionPolicy::GetErrorState(), GetErrorResult(TEXT("Failed_Dependency_Query")));
				return;
			}

			bRequestedDependencies = true;

			UE_CLOGFMT(Dependencies.Num() > 0, LogGameFeatures, Verbose, "Found {Count} dependencies for {PluginName} : {Dependencies}", 
				Dependencies.Num(), StateProperties.PluginName,
				[&](){
					TArray<FString> DependencyNames;
					for (UGameFeaturePluginStateMachine* SM : Dependencies)
					{
						DependencyNames.Add(SM->StateProperties.PluginName);
					}
					return DependencyNames;
				}());

			const bool bAllowAsyncLoading = AllowAsyncLoading();
			RemainingDependencies.Reserve(Dependencies.Num());
			for (UGameFeaturePluginStateMachine* Dependency : Dependencies)
			{
				// A dependency already within the required range completes in SetDestination without ticking, even while it is
				// transitioning for another request whose destination overlaps that range, so its async loading setting can't
				// break this plugin's synchronous loading. A disjoint running destination has to be canceled and waited on.
				const FGameFeaturePluginStateRange DependencyStateRange = TransitionPolicy::GetDependencyStateRange();
				const bool bDependencyNeedsTransition = !DependencyStateRange.Contains(GameFeaturesSubsystem.GetCurrentState(Dependency))
					|| (GameFeaturesSubsystem.IsRunning(Dependency) && !GameFeaturesSubsystem.GetDestination(Dependency).Intersect(DependencyStateRange).IsSet());
				ensureMsgf(bAllowAsyncLoading || !bDependencyNeedsTransition || !GameFeaturesSubsystem.AllowAsyncLoading(Dependency),
					TEXT("FGameFeaturePluginState::AllowAsyncLoading is false for %s but true for dependency being waited on %s"), 
					*StateProperties.PluginName, *GameFeaturesSubsystem.GetPluginURL(Dependency));

				if (TransitionPolicy::ShouldWaitForDependencies() && 
					GameFeaturesSubsystem.IsInErrorState(Dependency) &&
					GameFeaturesSubsystem.IsErrorStateUnrecoverable(Dependency))
				{
					const EGameFeaturePluginState DependencyState = GameFeaturesSubsystem.GetCurrentState(Dependency);
					const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
					const FStringView DepShortUrl = GameFeaturesSubsystem.GetPluginIdentifier(Dependency).GetIdentifyingString();
					UE_LOGF(LogGameFeatures, Error, "Plugin (%.*ls) dependency (%.*ls) failed and is in state %ls",
						ShortUrl.Len(), ShortUrl.GetData(),
						DepShortUrl.Len(), DepShortUrl.GetData(),
						*UE::GameFeatures::ToString(DependencyState));
					StateStatus.SetTransitionError(TransitionPolicy::GetErrorState(), GetErrorResult(TEXT("Failed_Dependency_Transition")));
					if (UGameFeaturePluginStateMachine* CurrentMachine = GameFeaturesSubsystem.FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier))
					{
						UE_LOGF(LogGameFeatures, Error, "Setting plugin (%.*ls) to be in unrecoverable error because dependency (%.*ls) is in unrecoverable error", 
							ShortUrl.Len(), ShortUrl.GetData(),
							DepShortUrl.Len(), DepShortUrl.GetData());
						GameFeaturesSubsystem.SetUnrecoverableError(CurrentMachine);
					}
					return;
				}
				else
				{
					RemainingDependencies.Emplace(Dependency, MakeValue());
					TransitionDependency(Dependency);
				}
			}
		}

		for (FDepResultPair& Pair : RemainingDependencies)
		{
			UGameFeaturePluginStateMachine* RemainingDependency = Pair.Key.Get();
			if (!RemainingDependency)
			{
				// One of the dependency state machines was destroyed before finishing
				StateStatus.SetTransitionError(TransitionPolicy::GetErrorState(), GetErrorResult(TEXT("Dependency_Destroyed_Before_Finish")));
				return;
			}

			if (UE::GameFeatures::CommonErrorCodes::IsDownloadNotAllowed(Pair.Value))
			{
				// Carry the cause up so the requester can tell a download, not a broken dependency, is what's missing
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				const FStringView DepShortUrl = GameFeaturesSubsystem.GetPluginIdentifier(RemainingDependency).GetIdentifyingString();
				UE_LOGF(LogGameFeatures, Display, "Plugin (%.*ls) dependency (%.*ls) needs a download that bDoNotDownload disallows",
					ShortUrl.Len(), ShortUrl.GetData(),
					DepShortUrl.Len(), DepShortUrl.GetData());
				const bool bSuppressErrorLog = true;
				StateStatus.SetTransitionError(TransitionPolicy::GetErrorState(),
					GetErrorResult(UE::GameFeatures::CommonErrorCodes::DownloadNotAllowed, Pair.Value.OptionalErrorText), bSuppressErrorLog);
				return;
			}

			if (Pair.Value.HasError())
			{
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				const FStringView DepShortUrl = GameFeaturesSubsystem.GetPluginIdentifier(RemainingDependency).GetIdentifyingString();
				UE_LOGF(LogGameFeatures, Error, "Plugin (%.*ls) dependency (%.*ls) failed to transition with error %ls",
					ShortUrl.Len(), ShortUrl.GetData(),
					DepShortUrl.Len(), DepShortUrl.GetData(),
					*Pair.Value.GetError());
				// Keep the dependency's code and text so requesters can tell why the dependency failed
				// TODO UE-402194: pass the dependency's typed error on instead of its code string
				StateStatus.SetTransitionError(TransitionPolicy::GetErrorState(), GetErrorResult(TEXT("Failed_Dependency_Transition."), Pair.Value.GetError(), Pair.Value.OptionalErrorText));
				if (GameFeaturesSubsystem.IsErrorStateUnrecoverable(RemainingDependency))
				{
					if (UGameFeaturePluginStateMachine* CurrentMachine = GameFeaturesSubsystem.FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier))
					{
						UE_LOGF(LogGameFeatures, Error, "Setting plugin (%.*ls) to be in unrecoverable error because dependency (%.*ls) is in unrecoverable error",
							ShortUrl.Len(), ShortUrl.GetData(),
							DepShortUrl.Len(), DepShortUrl.GetData());
						GameFeaturesSubsystem.SetUnrecoverableError(CurrentMachine);
					}
				}
				return;
			}
		}

		if (RemainingDependencies.Num() == 0)
		{
			StateStatus.SetTransition(TransitionPolicy::GetTransitionState());
		}
	}

	void TransitionDependency(UGameFeaturePluginStateMachine* Dependency)
	{
		bool bSetDestination = false;

		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
		if (TransitionPolicy::ExcludeDepedenciesFromBatchProcessing())
		{
			GameFeaturesSubsystem.ExcludeFromBatchProcessing(Dependency);
		}
		
		if (TransitionPolicy::ShouldWaitForDependencies())
		{
			bSetDestination = GameFeaturesSubsystem.SetDestination(Dependency, TransitionPolicy::GetDependencyStateRange(),
				FGameFeatureStateTransitionComplete::CreateRaw(this, &FTransitionDependenciesGameFeaturePluginState::OnDependencyTransitionComplete));
		}
		else
		{
			bSetDestination = GameFeaturesSubsystem.SetDestination(Dependency, TransitionPolicy::GetDependencyStateRange(), 
				FGameFeatureStateTransitionComplete::CreateStatic(&FTransitionDependenciesGameFeaturePluginState::OnDependencyTransitionCompleteNoWait));
			if (bSetDestination)
			{
				OnDependencyTransitionComplete(Dependency, MakeValue());
			}
		}

		if (!bSetDestination)
		{
			const bool bCancelPending = GameFeaturesSubsystem.TryCancel(Dependency,
				FGameFeatureStateTransitionCanceled::CreateRaw(this, &FTransitionDependenciesGameFeaturePluginState::OnDependencyTransitionCanceled));
			if (!ensure(bCancelPending))
			{
				OnDependencyTransitionComplete(Dependency, GetErrorResult(TEXT("Failed_Dependency_Transition")));
			}
		}
	}

	void OnDependencyTransitionCanceled(UGameFeaturePluginStateMachine* Dependency)
	{
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
		// Special case for terminal state since it cannot be exited, we need to make a new machine
		if (GameFeaturesSubsystem.GetCurrentState(Dependency) == EGameFeaturePluginState::Terminal)
		{
			// Inherit dep protocol options if possible
			FGameFeatureProtocolOptions DepProtocolOptions;
			EGameFeaturePluginProtocol DepProtocol = GameFeaturesSubsystem.GetPluginIdentifier(Dependency).GetPluginProtocol();
			if (DepProtocol == EGameFeaturePluginProtocol::InstallBundle && StateProperties.ProtocolOptions.HasSubtype<FInstallBundlePluginProtocolOptions>())
			{
				DepProtocolOptions = StateProperties.RecycleProtocolOptions();
			}

			UGameFeaturePluginStateMachine* NewMachine = UGameFeaturesSubsystem::Get().FindOrCreateGameFeaturePluginStateMachine(GameFeaturesSubsystem.GetPluginURL(Dependency), DepProtocolOptions);
			checkf(NewMachine != Dependency, TEXT("Game Feature Plugin %s should have already been removed from subsystem!"), *GameFeaturesSubsystem.GetPluginURL(Dependency));

			const int32 Index = RemainingDependencies.IndexOfByPredicate([Dependency](const FDepResultPair& Pair)
				{
					return Pair.Key == Dependency;
				});

			check(Index != INDEX_NONE);
			FDepResultPair& FoundDep = RemainingDependencies[Index];
			FoundDep.Key = NewMachine;

			GameFeaturesSubsystem.RemovePendingTransitionCallback(Dependency, this);
			GameFeaturesSubsystem.RemovePendingCancelCallback(Dependency, this);

			Dependency = NewMachine;
		}

		// Now that the transition has been canceled, retry reaching the desired destination
		bool bSetDestination = false;
		if (TransitionPolicy::ShouldWaitForDependencies())
		{
			bSetDestination = GameFeaturesSubsystem.SetDestination(Dependency, TransitionPolicy::GetDependencyStateRange(),
				FGameFeatureStateTransitionComplete::CreateRaw(this, &FTransitionDependenciesGameFeaturePluginState::OnDependencyTransitionComplete));
		}
		else
		{
			bSetDestination = GameFeaturesSubsystem.SetDestination(Dependency, TransitionPolicy::GetDependencyStateRange(), 
				FGameFeatureStateTransitionComplete::CreateStatic(&FTransitionDependenciesGameFeaturePluginState::OnDependencyTransitionCompleteNoWait));
			if (bSetDestination)
			{
				OnDependencyTransitionComplete(Dependency, MakeValue());
			}
		}

		if (!ensure(bSetDestination))
		{
			OnDependencyTransitionComplete(Dependency, GetErrorResult(TEXT("Failed_Dependency_Transition")));
		}
	}

	void OnDependencyTransitionComplete(UGameFeaturePluginStateMachine* Dependency, const UE::GameFeatures::FResult& Result)
	{
		const int32 Index = RemainingDependencies.IndexOfByPredicate([Dependency](const FDepResultPair& Pair)
			{
				return Pair.Key == Dependency;
			});

		if (ensure(Index != INDEX_NONE))
		{
			FDepResultPair& FoundDep = RemainingDependencies[Index];

			if (Result.HasError())
			{
				FoundDep.Value = Result;
			}
			else
			{
				RemainingDependencies.RemoveAtSwap(Index, EAllowShrinking::No);
			}

			UpdateStateMachineImmediate();
		}
	}

	static void OnDependencyTransitionCompleteNoWait(UGameFeaturePluginStateMachine* Dependency, const UE::GameFeatures::FResult& Result)
	{
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
		if (Result.HasError())
		{
			if (Result.GetError() == UE::GameFeatures::CanceledResult.GetError())
			{
				UE_LOGFMT(LogGameFeatures, Warning, "Dependency {Dep} failed to transition because it was cancelled by another request {Error}",
					("Dep", GameFeaturesSubsystem.GetPluginIdentifier(Dependency).GetIdentifyingString()),
					("Error", Result.GetError()));
			}
			else
			{

				UE_LOGFMT(LogGameFeatures, Error, "Dependency {Dep} failed to transition with error {Error}",
					("Dep", GameFeaturesSubsystem.GetPluginIdentifier(Dependency).GetIdentifyingString()),
					("Error", Result.GetError()));
			}
		}
	}

	void ClearDependencies()
	{
		if (RemainingDependencies.Num() > 0)
		{
			UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
			for (FDepResultPair& Pair : RemainingDependencies)
			{
				UGameFeaturePluginStateMachine* RemainingDependency = Pair.Key.Get();
				if (RemainingDependency)
				{
					GameFeaturesSubsystem.RemovePendingTransitionCallback(RemainingDependency, this);
					GameFeaturesSubsystem.RemovePendingCancelCallback(RemainingDependency, this);
				}
			}

			// Also need to cleanup callbacks from any delegates currently on the stack
			UE::GameFeatures::FBroadcastingOnDestinationStateReached::RemovePendingCallback(this);
			UE::GameFeatures::FBroadcastingOnTransitionCanceled::RemovePendingCallback(this);

			RemainingDependencies.Empty();
		}

		bRequestedDependencies = false;
	}

	using FDepResultPair = TPair<TWeakObjectPtr<UGameFeaturePluginStateMachine>, UE::GameFeatures::FResult>;
	TArray<FDepResultPair> RemainingDependencies;
	bool bRequestedDependencies = false;
	bool bCheckedRealtimeMode = false;
};

struct FGameFeaturePluginState_Uninitialized : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		checkf(false, TEXT("UpdateState can not be called while uninitialized"));
	}
};

struct FGameFeaturePluginState_Terminal : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;
	bool bEnteredTerminalState = false;

	virtual UE::GameFeatures::FResult TryUpdateProtocolOptions(const FGameFeatureProtocolOptions& NewOptions) override
	{
		//Should never update our options during Terminal
		return GetErrorResult(TEXT("ProtocolOptions."), TEXT("Terminal"));
	}

	virtual void BeginState() override
	{
		checkf(!bEnteredTerminalState, TEXT("Plugin entered terminal state more than once! %s"), *StateProperties.PluginIdentifier.GetFullPluginURL());
		bEnteredTerminalState = true;

		UGameFeaturesSubsystem::Get().OnGameFeatureTerminating(StateProperties.PluginName, StateProperties.PluginIdentifier);
	}
};

struct FGameFeaturePluginState_UnknownStatus : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::UnknownStatus] == EGameFeaturePluginState::Terminal);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::UnknownStatus] == EGameFeaturePluginState::CheckingStatus);
};

struct FGameFeaturePluginState_CheckingStatus : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	bool bParsedURL = false;
	bool bIsAvailable = false;

	virtual void BeginState() override
	{
		UGameFeaturesSubsystem::Get().OnGameFeatureCheckingStatus(StateProperties.PluginIdentifier);

		bParsedURL = false;
		bIsAvailable = false;
	}

	virtual void EndState() override
	{
		bParsedURL = false;
		bIsAvailable = false;
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (!bParsedURL)
		{
			TValueOrError<void, FString> ParseUrlResult = StateProperties.ParseURL();
			bParsedURL = !ParseUrlResult.HasError();
			if (!bParsedURL)
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorCheckingStatus, GetErrorResult(ParseUrlResult.GetError()));
				return;
			}
		}

		if (StateProperties.GetPluginProtocol() == EGameFeaturePluginProtocol::File)
		{
#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
			if (UE::Projects::Testing::FTransientPluginRegistry::IsTransientPath(StateProperties.PluginInstalledFilename))
			{
				// Availability comes from the registry alone, so a retired identity cannot be revived by a file on disk.
				bIsAvailable = UE::Projects::Testing::FTransientPluginRegistry::ReadDescriptor(StateProperties.PluginInstalledFilename).IsValid();
			}
			else
#endif
			{
				bIsAvailable = FPaths::FileExists(StateProperties.PluginInstalledFilename);
			}
		}
		else if (StateProperties.GetPluginProtocol() == EGameFeaturePluginProtocol::InstallBundle)
		{
			TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
			if (BundleManager == nullptr)
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorCheckingStatus, GetErrorResult(TEXT("BundleManager_Null")));
				return;
			}

			if (BundleManager->GetInitState() == EInstallBundleManagerInitState::Failed)
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorCheckingStatus, GetErrorResult(TEXT("BundleManager_Failed_Init")));
				return;
			}

			if (BundleManager->GetInitState() == EInstallBundleManagerInitState::NotInitialized)
			{
				// Just wait for any pending init
				UpdateStateMachineDeferred(1.0f);
				return;
			}

			FInstallBundlePluginProtocolMetaData& ProtocolMetadata = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();

			const bool bAddDependencies = true;
			TValueOrError<FInstallBundleCombinedInstallState, EInstallBundleResult> MaybeInstallState = BundleManager->GetInstallStateSynchronous(
				ProtocolMetadata.InstallBundles, bAddDependencies);
			if (MaybeInstallState.HasError())
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorCheckingStatus, GetErrorResult(TEXT("BundleManager_Failed_GetInstallState")));
				return;
			}

			const FInstallBundleCombinedInstallState& InstallState = MaybeInstallState.GetValue();
			bIsAvailable = Algo::AllOf(ProtocolMetadata.InstallBundles, 
				[&InstallState](FName BundleName) { return InstallState.IndividualBundleStates.Contains(BundleName); });

			if (bIsAvailable)
			{
				// Update metadata with fully expanded dependency list. This can only be done after all bundles are known to be available,
				// otherwise unavailable bundles in the URL could be stripped from the list.
				ProtocolMetadata.InstallBundles.Empty(InstallState.IndividualBundleStates.Num());
				InstallState.IndividualBundleStates.GetKeys(ProtocolMetadata.InstallBundles);
				ProtocolMetadata.InstallBundlesWithAssetDependencies = InstallState.BundlesWithIoStoreOnDemand.Array();
			}
		}
		else
		{
			StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorCheckingStatus, GetErrorResult(TEXT("Unknown_Protocol")));
			return;
		}

		if (!bIsAvailable)
		{
			StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorUnavailable, GetErrorResult(TEXT("Plugin_Unavailable")));
			return;
		}

		UGameFeaturesSubsystem::Get().OnGameFeatureStatusKnown(StateProperties.PluginName, StateProperties.PluginIdentifier);
		StateStatus.SetTransition(EGameFeaturePluginState::StatusKnown);
	}
};

struct FGameFeaturePluginState_ErrorCheckingStatus : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorCheckingStatus] == EGameFeaturePluginState::Terminal);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorCheckingStatus] == EGameFeaturePluginState::CheckingStatus);
};

struct FGameFeaturePluginState_ErrorUnavailable : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorUnavailable] == EGameFeaturePluginState::Terminal);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorUnavailable] == EGameFeaturePluginState::CheckingStatus);
};

struct FGameFeaturePluginState_StatusKnown : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::StatusKnown] == EGameFeaturePluginState::Uninstalling);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::StatusKnown] == EGameFeaturePluginState::Downloading);
};

struct FGameFeaturePluginState_ErrorManagingData : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;
	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorManagingData] == EGameFeaturePluginState::Releasing);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorManagingData] == EGameFeaturePluginState::Downloading);
};

struct FGameFeaturePluginState_ErrorUninstalling : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorUninstalling] == EGameFeaturePluginState::Uninstalling);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorUninstalling] == EGameFeaturePluginState::StatusKnown);
};

//Base class for our states that want to request to release data from InstallBundleManager
struct FBaseDataReleaseGameFeaturePluginState : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual ~FBaseDataReleaseGameFeaturePluginState()
	{
		CleanUp();
	}

	UE::GameFeatures::FResult Result = MakeValue();
	bool bWasDeleted = false;
	TArray<FName> PendingBundles;

	void CleanUp()
	{
		PendingBundles.Empty();
		IInstallBundleManager::ReleasedDelegate.RemoveAll(this);
	}

	void OnContentRemoved(FInstallBundleReleaseRequestResultInfo BundleResult)
	{
		if (!PendingBundles.Contains(BundleResult.BundleName))
		{
			return;
		}

		PendingBundles.Remove(BundleResult.BundleName);

		if (!Result.HasError() && BundleResult.Result != EInstallBundleReleaseResult::OK)
		{
			Result = GetErrorResult(TEXT("BundleManager.OnRemove_Failed."), BundleResult.Result);
		}

		if (PendingBundles.Num() > 0)
		{
			return;
		}

		if (Result.HasValue())
		{
			bWasDeleted = true;
		}

		UpdateStateMachineImmediate();
	}

	void BeginRemoveRequest()
	{
		CleanUp();

		Result = MakeValue();
		bWasDeleted = false;

		if (!ShouldReleaseContent())
		{
			bWasDeleted = true;
			return;
		}

		TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
		check(BundleManager.IsValid());

		TArray<FName> InstallBundlesToRelease = UE::GameFeatures::GFPSharedInstallTracker.Release(
			StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::Download, GetInstallBundles());

		// Always set ExplicitRemoveList, GFPSharedInstallTracker has filtered out shared dependencies
		EInstallBundleReleaseRequestFlags ReleaseFlags = GetReleaseRequestFlags() | EInstallBundleReleaseRequestFlags::ExplicitRemoveList;
		TValueOrError<FInstallBundleReleaseRequestInfo, EInstallBundleResult> MaybeRequestInfo = BundleManager->RequestReleaseContent(
			InstallBundlesToRelease, ReleaseFlags, TArrayView<const FName>(), ELogVerbosity::Verbose);

		if (MaybeRequestInfo.HasError())
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue uninstall for the PluginURL(%.*s) because %s"), ShortUrl.Len(), ShortUrl.GetData(), LexToString(MaybeRequestInfo.GetError()));
			Result = GetErrorResult(TEXT("BundleManager.Begin."), MaybeRequestInfo.GetError());

			return;
		}

		FInstallBundleReleaseRequestInfo RequestInfo = MaybeRequestInfo.StealValue();

		if (EnumHasAnyFlags(RequestInfo.InfoFlags, EInstallBundleRequestInfoFlags::SkippedUnknownBundles))
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue uninstall for the PluginURL(%.*s) because failed to resolve install bundles!"), ShortUrl.Len(), ShortUrl.GetData());
			Result = GetErrorResult(TEXT("BundleManager.Begin."), TEXT("Resolve_Failed"), UE::GameFeatures::CommonErrorCodes::GetGenericReleaseResult());

			return;
		}

		if (RequestInfo.BundlesEnqueued.Num() == 0)
		{
			bWasDeleted = true;
		}
		else
		{
			PendingBundles = MoveTemp(RequestInfo.BundlesEnqueued);
			IInstallBundleManager::ReleasedDelegate.AddRaw(this, &FBaseDataReleaseGameFeaturePluginState::OnContentRemoved);
		}
	}

	virtual void BeginState() override
	{
		BeginRemoveRequest();
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (!Result.HasValue())
		{
			StateStatus.SetTransitionError(GetFailureTransitionState(), Result);
			return;
		}

		if (!bWasDeleted)
		{
			return;
		}

		StateProperties.bRequestedInstallBundles = false;
		StateStatus.SetTransition(GetSuccessTransitionState());
	}

	virtual void EndState() override
	{
		CleanUp();
	}

	/** Controls what check is done to determine if this state should run or not */
	bool ShouldReleaseContent() const
	{
		switch (StateProperties.GetPluginProtocol())
		{
			case (EGameFeaturePluginProtocol::InstallBundle):
			{
				return true;
			}

			default:
			{
				return false;
			}
		}
	}

	virtual TConstArrayView<FName> GetInstallBundles()
	{
		TConstArrayView<FName> Ret;
		if (ShouldReleaseContent())
		{
			Ret = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>().InstallBundles;
		}
		return Ret;
	}

	/** Determine what kind of release request flags we submit */
	virtual EInstallBundleReleaseRequestFlags GetReleaseRequestFlags() const
	{
		// Always set ExplicitRemoveList, GFPSharedInstallTracker has filtered out shared dependencies
		EInstallBundleReleaseRequestFlags ReleaseFlags = EInstallBundleReleaseRequestFlags::ExplicitRemoveList;
		return ReleaseFlags;
	}

	/** Determines what state you transition to in the event of a success or failure to release content */
	virtual EGameFeaturePluginState GetSuccessTransitionState() const = 0;
	virtual EGameFeaturePluginState GetFailureTransitionState() const = 0;
};

struct FGameFeaturePluginState_Uninstalled : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Uninstalled] == EGameFeaturePluginState::Terminal);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Uninstalled] == EGameFeaturePluginState::CheckingStatus);
};

struct FGameFeaturePluginState_Uninstalling : public FBaseDataReleaseGameFeaturePluginState
{
	using FBaseDataReleaseGameFeaturePluginState::FBaseDataReleaseGameFeaturePluginState;

	virtual void BeginState() override
	{
		if (ShouldVisitUninstallStateBeforeTerminal())
		{
			FBaseDataReleaseGameFeaturePluginState::BeginState();
		}
		else
		{
			Result = MakeValue();
			bWasDeleted = true;
		}
	}

	virtual EGameFeaturePluginState GetSuccessTransitionState() const override
	{
		return EGameFeaturePluginState::Uninstalled;
	}
	
	virtual EGameFeaturePluginState GetFailureTransitionState() const override
	{
		return EGameFeaturePluginState::ErrorUninstalling;
	}

	//Must be overridden to determine what kind of release request we submit
	virtual EInstallBundleReleaseRequestFlags GetReleaseRequestFlags() const override
	{
		const EInstallBundleReleaseRequestFlags BaseFlags = FBaseDataReleaseGameFeaturePluginState::GetReleaseRequestFlags();
		return (BaseFlags | EInstallBundleReleaseRequestFlags::RemoveFilesIfPossible);
	}

	virtual UE::GameFeatures::FResult TryUpdateProtocolOptions(const FGameFeatureProtocolOptions& NewOptions) override
	{
		//Use base functionality to update our metadata
		UE::GameFeatures::FResult LocalResult = FGameFeaturePluginState::TryUpdateProtocolOptions(NewOptions);

		if (LocalResult.HasError())
		{
			return LocalResult;
		}

		//If we are no longer uninstalling before terminate, just exit now as a success immediately
		if (!ShouldVisitUninstallStateBeforeTerminal())
		{
			FBaseDataReleaseGameFeaturePluginState::CleanUp();

			Result = MakeValue();
			bWasDeleted = true;
			UpdateStateMachineImmediate();

			return LocalResult;
		}		
		
		//Restart our remove request to handle other changes
		BeginRemoveRequest();

		return LocalResult;
	}
};

struct FGameFeaturePluginState_Releasing : public FBaseDataReleaseGameFeaturePluginState
{
	using FBaseDataReleaseGameFeaturePluginState::FBaseDataReleaseGameFeaturePluginState;

	virtual void BeginState() override
	{
		if (ShouldReleaseContent())
		{
			UGameFeaturesSubsystem::Get().OnGameFeatureReleasing(StateProperties.PluginName, StateProperties.PluginIdentifier);
		}

		if (!StateProperties.bRequestedInstallBundles && UE::GameFeatures::CVarReleaseOnlyRequestedInstallBundles.GetValueOnGameThread())
		{
			// The bundle manager cancels any install in flight for a released bundle, which may belong to another system sharing it
			UE_LOGF(LogGameFeatures, Verbose, "Plugin (%ls) never requested its install bundles, skipping their release", *StateProperties.PluginName);
			Result = MakeValue();
			bWasDeleted = true;
			return;
		}

		FBaseDataReleaseGameFeaturePluginState::BeginState();
	}

	virtual EGameFeaturePluginState GetSuccessTransitionState() const override
	{
		return EGameFeaturePluginState::StatusKnown;
	}

	virtual EGameFeaturePluginState GetFailureTransitionState() const override
	{
		return EGameFeaturePluginState::ErrorManagingData;
	}
};

struct FGameFeaturePluginState_Downloading : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual ~FGameFeaturePluginState_Downloading()
	{
		Cleanup();
	}

	UE::GameFeatures::FResult Result = MakeValue();
	bool bSuppressResultErrorLog = false;
	bool bPluginDownloaded = false;

	TArray<FName> PendingBundleDownloads;
	TUniquePtr<FInstallBundleCombinedProgressTracker> ProgressTracker;
	FTSTicker::FDelegateHandle ProgressUpdateHandle;
	FDelegateHandle GotContentStateHandle;

	// Required for callback lifetime safety
	struct FIoStoreOnDemandContext
	{
		TArray<UE::IoStore::FOnDemandInstallRequest> InstallRequests;
		int32 PendingInstalls = 0;
		bool bStateValid = true;

		void Cancel()
		{
			for (UE::IoStore::FOnDemandInstallRequest& Request : InstallRequests)
			{
				Request.Cancel();
			}
		}
	};
	TSharedPtr<FIoStoreOnDemandContext> IoStoreOnDemandContext;

	void EnsureAllowAsyncLoading() const
	{
		ensureMsgf(AllowAsyncLoading(), TEXT("FGameFeaturePluginState::AllowAsyncLoading is false while attempting to download GFP data for %s"), *StateProperties.PluginName);
	}

	void Cleanup()
	{
		if (ProgressUpdateHandle.IsValid())
		{
			FTSTicker::RemoveTicker(ProgressUpdateHandle);
			ProgressUpdateHandle.Reset();
		}

		if (GotContentStateHandle.IsValid())
		{
			TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
			if (BundleManager)
			{
				BundleManager->CancelAllGetContentStateRequests(GotContentStateHandle);
			}
			GotContentStateHandle.Reset();
		}

		UE::GameFeatures::GFPSharedInstallTracker.BundleCompleteDelegate.RemoveAll(this);
		IInstallBundleManager::PausedBundleDelegate.RemoveAll(this);

		Result = MakeValue();
		bSuppressResultErrorLog = false;
		bPluginDownloaded = false;
		PendingBundleDownloads.Empty();
		ProgressTracker = nullptr;

		if (IoStoreOnDemandContext)
		{
			IoStoreOnDemandContext->Cancel();
			IoStoreOnDemandContext->bStateValid = false;
			IoStoreOnDemandContext = nullptr;
		}
	}

	void OnGotContentState(FInstallBundleCombinedContentState BundleContentState)
	{
		GotContentStateHandle.Reset();

		TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();

		if (StateProperties.bTryCancel)
		{
			Result = UE::GameFeatures::CanceledResult;
			UpdateStateMachineImmediate();
			return;
		}

		const FInstallBundlePluginProtocolMetaData& MetaData = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();

		UE::GameFeatures::GFPSharedInstallTracker.AddBundleRefs(StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::Download, MetaData.InstallBundles);
		StateProperties.bRequestedInstallBundles = true;

		const TConstArrayView<FName> InstallBundles = GetInstallBundles();
		const EInstallBundleRequestFlags InstallFlags = GetRequestFlags();
		TValueOrError<FInstallBundleRequestInfo, EInstallBundleResult> MaybeRequestInfo = UE::GameFeatures::GFPSharedInstallTracker.RequestBundles(*BundleManager, InstallBundles, InstallFlags);

		if (MaybeRequestInfo.HasError())
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue download for the PluginURL(%.*s) because %s"), ShortUrl.Len(), ShortUrl.GetData(), LexToString(MaybeRequestInfo.GetError()));
			Result = GetErrorResult(TEXT("BundleManager.GotState."), LexToString(MaybeRequestInfo.GetError()));
			UpdateStateMachineImmediate();
			return;
		}

		FInstallBundleRequestInfo RequestInfo = MaybeRequestInfo.StealValue();

		if (EnumHasAnyFlags(RequestInfo.InfoFlags, EInstallBundleRequestInfoFlags::SkippedUnknownBundles))
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue download for the PluginURL(%.*s) because failed to resolve install bundles!"), ShortUrl.Len(), ShortUrl.GetData());
			Result = GetErrorResult(TEXT("BundleManager.GotState."), TEXT("Resolve_Failed"), UE::GameFeatures::CommonErrorCodes::GetGenericConnectionError());

			UpdateStateMachineImmediate();
			return;
		}

		if (RequestInfo.BundlesEnqueued.Num() == 0)
		{
			UpdateProgress(1.0f);
			InstallIoStoreOnDemandContent();
		}
		else
		{
			EnsureAllowAsyncLoading();
			PendingBundleDownloads = MoveTemp(RequestInfo.BundlesEnqueued);
			UE::GameFeatures::GFPSharedInstallTracker.BundleCompleteDelegate.AddRaw(this, &FGameFeaturePluginState_Downloading::OnInstallBundleCompleted);
			IInstallBundleManager::PausedBundleDelegate.AddRaw(this, &FGameFeaturePluginState_Downloading::OnInstallBundlePaused);

			ProgressTracker = MakeUnique<FInstallBundleCombinedProgressTracker>(false);
			ProgressTracker->SetBundlesToTrackFromContentState(BundleContentState, PendingBundleDownloads);

			ProgressUpdateHandle = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateRaw(this, &FGameFeaturePluginState_Downloading::OnUpdateProgress)/*, 0.1f*/);

			//If this setting is flipped then we should immediately request to pause downloads.
			//We still generate the downloads so that we have an accurate PendingBundleDownloads list
			const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();
			if (Options.bUserPauseDownload)
			{
				ChangePauseState(true);
			}
		}
	}

	void OnInstallBundleCompleted(FInstallBundleRequestResultInfo BundleResult)
	{
		if (!PendingBundleDownloads.Contains(BundleResult.BundleName))
		{
			return;
		}

		PendingBundleDownloads.Remove(BundleResult.BundleName);

		if (!Result.HasError() && BundleResult.Result != EInstallBundleResult::OK)
		{
			//Use OptionalErrorCode and/or OptionalErrorText if available
			const FString ErrorCodeEnding = (BundleResult.OptionalErrorCode.IsEmpty()) ? LexToString(BundleResult.Result) : BundleResult.OptionalErrorCode;
			const FText ErrorText = BundleResult.OptionalErrorCode.IsEmpty() ? UE::GameFeatures::CommonErrorCodes::GetErrorTextForBundleResult(BundleResult.Result) : BundleResult.OptionalErrorText;

			Result = GetErrorResult(TEXT("BundleManager.OnComplete."), ErrorCodeEnding, ErrorText);

			if (BundleResult.Result != EInstallBundleResult::UserCancelledError)
			{
				TryCancelState();
			}
		}

		if (PendingBundleDownloads.Num() > 0)
		{
			return;
		}

		OnUpdateProgress(0.0f);

		if (Result.HasError())
		{
			UpdateStateMachineImmediate();
			return;
		}

		InstallIoStoreOnDemandContent();
	}

	void InstallIoStoreOnDemandContent()
	{
		const FInstallBundlePluginProtocolMetaData& MetaData = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();
		if (MetaData.InstallBundlesWithAssetDependencies.IsEmpty())
		{
			bPluginDownloaded = Result.HasValue();
			UpdateStateMachineImmediate();
			return;
		}

		UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
		if (!IoStore && !Result.HasError())
		{
			Result = GetErrorResult(TEXT("IoStoreOnDemand.ModuleNotFound"));
			UpdateStateMachineImmediate();
			return;
		}

		const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();

		IoStoreOnDemandContext = MakeShared<FIoStoreOnDemandContext>();
		IoStoreOnDemandContext->PendingInstalls = MetaData.InstallBundlesWithAssetDependencies.Num();

#if !UE_BUILD_SHIPPING
		static bool bBreakOnInstallBundlesWithAssetDependencies = true;
		if (bBreakOnInstallBundlesWithAssetDependencies && !MetaData.InstallBundlesWithAssetDependencies.IsEmpty())
		{
			static int i = 0;
			++i;
		}
#endif
		for (const FName InstallBundle : MetaData.InstallBundlesWithAssetDependencies)
		{
			UE::IoStore::FOnDemandInstallArgs InstallArgs;
			InstallArgs.MountId = InstallBundle.ToString();
			InstallArgs.EnabledContentFilters = GetDefault<UGameFeaturesSubsystemSettings>()->OnDemandContentFilters;
			// "mount" is an empty tagset, the install is for data that isn't reachable as a package dependency. The
			// plugin shader library isn't installed, it is attached to the on demand toc and readable once mounted.
			InstallArgs.TagSets.Emplace(TEXTVIEW("mount"));
			InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::InstallSoftReferences;
			InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::CallbackOnGameThread;
			if (Options.bDoNotDownload && !UE::GameFeatures::CVarForceGFPIADDownload.GetValueOnGameThread())
			{
				InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::DoNotDownload;
			}
			
			InstallArgs.ContentHandle = UE::GameFeatures::GFPSharedInstallTracker.AddOnDemandContentHandle(
				InstallBundle, UE::GameFeatures::EGFPInstallLevel::Download);
			InstallArgs.DebugName = StateProperties.PluginName;
			check(InstallArgs.ContentHandle.IsValid());

			// This should be pretty small, so not going to worry about progress here.
			IoStoreOnDemandContext->InstallRequests.Add(
				IoStore->Install(MoveTemp(InstallArgs),
				[this, LambdaOnDemandContext = IoStoreOnDemandContext](UE::IoStore::FOnDemandInstallResult&& OnDemandInstallResult)
				{
					if (!LambdaOnDemandContext->bStateValid)
					{
						// Owning state got cleaned up, bail
						return;
					}

					if (!OnDemandInstallResult.IsOk() && !Result.HasError())
					{
						const FText ErrorMessage	= OnDemandInstallResult.Error.GetValue().GetErrorMessage();
						if (OnDemandInstallResult.Error.GetValue() == UE::IoStore::OnDemand::DownloadRequired)
						{
							Result = GetErrorResult(UE::GameFeatures::CommonErrorCodes::DownloadNotAllowed, FText::AsCultureInvariant(ErrorMessage));
							bSuppressResultErrorLog = true;
						}
						else
						{
							FString ErrorCode = FString(OnDemandInstallResult.Error.GetValue().GetModuleIdAndErrorCodeString());
							ErrorCode.ReplaceCharInline(TEXT(' '), TEXT('_'), ESearchCase::CaseSensitive);
							Result = GetErrorResult(TEXT("IoStoreOnDemand.OnComplete."), ErrorCode, FText::AsCultureInvariant(ErrorMessage));
						}
						TryCancelState();
					}

					--IoStoreOnDemandContext->PendingInstalls;
					if (IoStoreOnDemandContext->PendingInstalls == 0)
					{
						bPluginDownloaded = Result.HasValue();
						UpdateStateMachineImmediate();
					}
				}));
		}
	}

	bool OnUpdateProgress(float dts)
	{
		if (ProgressTracker)
		{
			ProgressTracker->ForceTick();

			float Progress = ProgressTracker->GetCurrentCombinedProgress().ProgressPercent;
			UpdateProgress(Progress);

			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			UE_LOGF(LogGameFeatures, VeryVerbose, "Download Progress: %f for PluginURL(%.*ls)", Progress, ShortUrl.Len(), ShortUrl.GetData());
		}

		return true;
	}

	void ChangePauseState(bool bPause)
	{
		if (PendingBundleDownloads.Num() > 0)
		{
			TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();

			if (bPause)
			{
				BundleManager->PauseUpdateContent(PendingBundleDownloads);
			}
			else
			{
				BundleManager->ResumeUpdateContent(PendingBundleDownloads);
			}
			BundleManager->RequestPausedBundleCallback();

			//Use same text we use for InstallBundleManager's UserPaused as this was also a user pause
			const TCHAR* PauseReason = InstallBundleUtil::GetInstallBundlePauseReason(EInstallBundlePauseFlags::UserPaused);

			NotifyPauseChange(bPause, PauseReason);
		}
	}

	void OnInstallBundlePaused(FInstallBundlePauseInfo InPauseBundleInfo)
	{
		if (PendingBundleDownloads.Contains(InPauseBundleInfo.BundleName))
		{
			const bool bIsPaused = (InPauseBundleInfo.PauseFlags != EInstallBundlePauseFlags::None);
			const TCHAR* PauseReason = InstallBundleUtil::GetInstallBundlePauseReason(InPauseBundleInfo.PauseFlags);

			NotifyPauseChange(bIsPaused, PauseReason);
		}
	}

	void NotifyPauseChange(bool bIsPaused, FString PauseReason)
	{
		FGameFeaturePauseStateChangeContext Context(UE::GameFeatures::ToString(EGameFeaturePluginState::Downloading), PauseReason, bIsPaused);
		UGameFeaturesSubsystem::Get().OnGameFeaturePauseChange(StateProperties.PluginIdentifier, StateProperties.PluginName, Context);
	}

	virtual void BeginState() override
	{
		Cleanup();

		if ((StateProperties.GetPluginProtocol() == EGameFeaturePluginProtocol::File) 
		|| !ensure(ShouldDownloadContent()))
		{
			bPluginDownloaded = true;
			UpdateProgress(1.0f);
			return;
		}

		TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
		const TConstArrayView<FName> InstallBundles = GetInstallBundles();

		const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();

		const bool bAddDependencies = false; // We already got all dependencies in the CheckingStatus state

		TValueOrError<FInstallBundleCombinedInstallState, EInstallBundleResult> MaybeInstallState =
			BundleManager->GetInstallStateSynchronous(InstallBundles, bAddDependencies);
		check(MaybeInstallState.HasValue());
		FInstallBundleCombinedInstallState& InstallState = MaybeInstallState.GetValue();

		const bool bAllUpToDate = InstallState.GetAllBundlesHaveState(EInstallBundleInstallState::UpToDate);

		// Handle bDoNotDownload flag before doing any async ops
		// if not up to date, check to see if we allow downloading
		if ((Options.bDoNotDownload && !UE::GameFeatures::CVarForceGFPIADDownload.GetValueOnGameThread()) && !bAllUpToDate)
		{
			Result = GetErrorResult(UE::GameFeatures::CommonErrorCodes::DownloadNotAllowed);
			bSuppressResultErrorLog = true; // Don't log an error if the user disallowed the download
			UpdateStateMachineImmediate();
			return;
		}

		UGameFeaturesSubsystem::Get().OnGameFeatureDownloading(StateProperties.PluginName, StateProperties.PluginIdentifier);

		if (!bAllUpToDate && InstallBundles.Num() > 1)
		{
			EnsureAllowAsyncLoading();
			GotContentStateHandle = BundleManager->GetContentState(InstallBundles, EInstallBundleGetContentStateFlags::None, bAddDependencies,
				FInstallBundleGetContentStateDelegate::CreateRaw(this, &FGameFeaturePluginState_Downloading::OnGotContentState));
		}
		else
		{
			// Only if all bundles up to date or only one bundle:
			// We only care about relative weighting here, so we don't need any of the other content state metadata.
			// We can just assume the weight is 1.0 and not have to wait for the full async call to get the rest of the metadata.
			FInstallBundleCombinedContentState HackContentState;
			HackContentState.IndividualBundleStates.Reserve(InstallState.IndividualBundleStates.Num());
			for (const TPair<FName, EInstallBundleInstallState>& Pair : InstallState.IndividualBundleStates)
			{
				FInstallBundleContentState& BundleContentState = HackContentState.IndividualBundleStates.Emplace(Pair.Key);
				BundleContentState.State = Pair.Value;
				BundleContentState.Weight = 1.0f;
			}
			HackContentState.BundlesWithIoStoreOnDemand = MoveTemp(InstallState.BundlesWithIoStoreOnDemand);
			OnGotContentState(MoveTemp(HackContentState));
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (!Result.HasValue())
		{
			const EGameFeaturePluginState FailState = GetFailureTransitionState();
			StateStatus.SetTransitionError(FailState, Result, bSuppressResultErrorLog);
			return;
		}

		if (!bPluginDownloaded)
		{
			return;
		}

		const EGameFeaturePluginState SuccessState = GetSuccessTransitionState();
		StateStatus.SetTransition(SuccessState);
	}

	virtual void TryCancelState() override
	{
		if (PendingBundleDownloads.Num() > 0)
		{
			TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
			BundleManager->CancelUpdateContent(PendingBundleDownloads);
			if (IoStoreOnDemandContext)
			{
				IoStoreOnDemandContext->Cancel();
			}
		}
	}

	virtual UE::GameFeatures::FResult TryUpdateProtocolOptions(const FGameFeatureProtocolOptions& NewOptions) override
	{
		//Need to update our BundleFlags for any bundles we are downloading
		EInstallBundleRequestFlags OldRequestFlags;
		bool OldUserPausedFlag;
		{
			const FInstallBundlePluginProtocolOptions& OldOptions = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();
			OldRequestFlags = OldOptions.InstallBundleFlags;
			OldUserPausedFlag = OldOptions.bUserPauseDownload;
		}

		UE::GameFeatures::FResult OptionsResult = FGameFeaturePluginState::TryUpdateProtocolOptions(NewOptions);
		if (OptionsResult.HasError())
		{
			return OptionsResult;
		}

		//if we don't have any in-progress downloads the default behavior is all we need
		if (PendingBundleDownloads.Num() == 0)
		{
			return OptionsResult;
		}

		const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();

		//Update our InstallBundleRequestFlags
		{
			EInstallBundleRequestFlags UpdatedRequestFlags = Options.InstallBundleFlags;

			EInstallBundleRequestFlags AddFlags = (UpdatedRequestFlags & (~OldRequestFlags));
			EInstallBundleRequestFlags RemoveFlags = ((~UpdatedRequestFlags) & OldRequestFlags);

			if ((AddFlags != EInstallBundleRequestFlags::None) || (RemoveFlags != EInstallBundleRequestFlags::None))
			{
				TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
				BundleManager->UpdateContentRequestFlags(PendingBundleDownloads, AddFlags, RemoveFlags);
			}
		}

		//Handle pausing or resuming the download if the bUserPauseDownload flag has changed
		{
			if (Options.bUserPauseDownload != OldUserPausedFlag)
			{
				ChangePauseState(Options.bUserPauseDownload);
			}
		}

		return OptionsResult;
	}

	virtual void EndState() override
	{
		Cleanup();
	}

	/** Controls what check is done to determine if this state should run or not */
	bool ShouldDownloadContent() const
	{
		switch (StateProperties.GetPluginProtocol())
		{
		case (EGameFeaturePluginProtocol::InstallBundle):
			return true;
		default:
			return false;
		}
	}

	virtual TConstArrayView<FName> GetInstallBundles()
	{
		TConstArrayView<FName> Ret;
		if (ShouldDownloadContent())
		{
			Ret = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>().InstallBundles;
		}
		return Ret;
	}

	/** Determine what kind of request flags we submit */
	EInstallBundleRequestFlags GetRequestFlags() const
	{
		//Pull our InstallFlags from the Options, but also make sure SkipMount is set as there is a separate mounting step that will re-request this
		//without SkipMount and then mount the data, this allows us to pre-download data without mounting it
		EInstallBundleRequestFlags InstallFlags = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>().InstallBundleFlags;
		InstallFlags |= EInstallBundleRequestFlags::SkipMount;
		InstallFlags |= EInstallBundleRequestFlags::ExplicitUpdateList; // avoid chasing depends for the install bundles
		return InstallFlags;
	}

	/** Determines what state you transition to in the event of a success or failure to release content */
	EGameFeaturePluginState GetSuccessTransitionState() const
	{
		return EGameFeaturePluginState::Installed;
	}

	EGameFeaturePluginState GetFailureTransitionState() const
	{
		return EGameFeaturePluginState::ErrorManagingData;
	}
};

struct FGameFeaturePluginState_Installed : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Installed] == EGameFeaturePluginState::Mounting);
	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Installed] == EGameFeaturePluginState::Releasing);
};

struct FGameFeaturePluginState_ErrorMounting : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorMounting] == EGameFeaturePluginState::Unmounting);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorMounting] == EGameFeaturePluginState::Mounting);
};

struct FGameFeaturePluginState_ErrorWaitingForDependencies : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorWaitingForDependencies] == EGameFeaturePluginState::Unmounting);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorWaitingForDependencies] == EGameFeaturePluginState::WaitingForDependencies);

};

struct FGameFeaturePluginState_ErrorRegistering : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorRegistering] == EGameFeaturePluginState::Unregistering);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorRegistering] == EGameFeaturePluginState::Registering);
};

namespace UE::GameFeatures
{

static FString GetPluginAssetRegistryFilename(const FGameFeaturePluginStateMachineProperties& InStateProperties)
{
	const FString PluginFolder = FPaths::GetPath(InStateProperties.PluginInstalledFilename);
	TArray<FString> PluginAssetRegistrySearchPaths;
	// Loose streamed registries live outside the pak layer, so search the full file chain in that mode.
	FPakPlatformFile* PakPlatformFile = UE::IsUsingZenLooseFileStreaming() ? nullptr : (FPakPlatformFile*)(FPlatformFileManager::Get().FindPlatformFile(FPakPlatformFile::GetTypeName()));
	// For GFPs cooked as DLC
	PluginAssetRegistrySearchPaths.Add(PluginFolder / TEXT("AssetRegistry.bin"));
	// For GFPs with a unique chunk
	PluginAssetRegistrySearchPaths.Add(FPaths::ProjectDir() / FString::Printf(TEXT("AssetRegistry_GFP_%s.bin"), *InStateProperties.PluginName));
	for (FString& Path : PluginAssetRegistrySearchPaths)
	{
		// Optimization: if we're using pak files then only search paks (avoid unnecessary fallback to loose)
		bool bFileExists = PakPlatformFile != nullptr ? PakPlatformFile->FindFileInPakFiles(*Path) : IFileManager::Get().FileExists(*Path);
		if (bFileExists)
		{
			return MoveTemp(Path);
		}
	}
	return FString();
}

}

struct FGameFeaturePluginState_Unmounting : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	UE::GameFeatures::FResult Result = MakeValue();
	TArray<FName> PendingBundles;
	enum class ESubState : uint8
	{
		NotStarted = 0,
		CheckedRealtimeMode,
		UnregisteringAssetRegistry,
		UnregisteredAssetRegistry,
		Unmounting,
		Unmounted,
		Complete,
	};
	ESubState SubState = ESubState::NotStarted;

	void Unmount_AssetRegistry()
	{
		UE::GameFeatures::FStateMachineExecutor* Executor = StateProperties.GetExecutor();
		TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
		if (Executor != nullptr && Plugin.IsValid())
		{
			Executor->PopActiveMountsLoad(Plugin->GetMountedAssetPath());
		}

		if (StateProperties.bRegisteredPluginAssetRegistry && UE::GameFeatures::CVarEnableActiveMountsUnregister.GetValueOnGameThread())
		{
			FString PluginAssetRegistry = UE::GameFeatures::GetPluginAssetRegistryFilename(StateProperties);
			if (!PluginAssetRegistry.IsEmpty())
			{
				IAssetRegistry& AssetRegistry = UAssetManager::Get().GetAssetRegistry();
				AssetRegistry.ActiveMountsUnregisterFilePathAsync(PluginAssetRegistry, true /* bUnloadFirst*/,
					[StateHandle = GetStateObjectHandle()]() { OnAssetRegistryUnmounted(StateHandle); });
				return;
			}
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			UE_LOGF(LogGameFeatures, Warning, "Could not unregister PluginAssetRegistry for PluginURL(%.*ls) because the AssetRegistryFilename is no longer available",
				ShortUrl.Len(), ShortUrl.GetData());
		}
		StateProperties.bRegisteredPluginAssetRegistry = false;
		SubState = ESubState::UnregisteredAssetRegistry;
	}

	static void OnAssetRegistryUnmounted(const UE::GameFeatures::FStateObjectHandle& StateHandle)
	{
		ExecuteOnGameThread(UE_SOURCE_LOCATION, [StateHandle]
			{
				UGameFeaturePluginStateMachine* Machine = StateHandle.GetMachine();
				if (!Machine)
				{
					return;
				}

				Machine->StateProperties.bRegisteredPluginAssetRegistry = false;

				// A machine that left Unmounting no longer waits for this
				FGameFeaturePluginState_Unmounting* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Unmounting>();
				if (!LiveState)
				{
					return;
				}

				if (LiveState->SubState == ESubState::UnregisteringAssetRegistry)
				{
					LiveState->SubState = ESubState::UnregisteredAssetRegistry;
				}
				else
				{
					LiveState->Result = LiveState->GetErrorResult(TEXT("Unexpected_AssetRegistry_Unmounted"));
				}
				LiveState->UpdateStateMachineImmediate();
			});
	}

	void Unmount_Plugin()
	{
		if (TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
			Plugin && Plugin->GetDescriptor().bExplicitlyLoaded)
		{
			if (!UE::GameFeatures::ShouldDeferLocalizationDataLoad())
			{
				IPluginManager::Get().UnmountExplicitlyLoadedPluginLocalizationData(StateProperties.PluginName);
			}

#if UE_MERGED_MODULES
			// We normally do not allow unloading code because it's difficult to make that safe.
			// For example, destructors can be called much later than we'd expect because of garbage collection or async work.
			// We allow this behavior for merged modular builds because the have a smaller scope (intended for console clients) and
			// unloading code to save memory is the main goal for that feature.
			static constexpr bool bAllowUnloadCode = true;
#else
			static constexpr bool bAllowUnloadCode = false;
#endif // UE_MERGED_MODULES

			// If we are not using a premade AssetRegistry, the asset registry listens to
			// FPackageName::OnMountPointDismounted() and will automatically cleanup the asset registry state we
			// added for this plugin. If we are using a premade AssetRegistry, those assets will remain, unless they
			// we removed by ActiveMountsUnloading in Unmount_AssetRegistry.
			// This will also cause any assets we added to the asset manager to be removed.
			// Scan paths added to the asset manager should have already been cleaned up.
			FText FailureReason;
			if (!IPluginManager::Get().UnmountExplicitlyLoadedPlugin(StateProperties.PluginName, &FailureReason, bAllowUnloadCode))
			{
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				ensureMsgf(false, TEXT("Failed to explicitly unmount the PluginURL(%.*s) because %s"), ShortUrl.Len(), ShortUrl.GetData(), *FailureReason.ToString());
				Result = GetErrorResult(TEXT("Plugin_Cannot_Explicitly_Unmount"));
				return;
			}
		}

		if (StateProperties.bAddedPluginToManager)
		{
			verify(IPluginManager::Get().RemoveFromPluginsList(StateProperties.PluginInstalledFilename));
			StateProperties.bAddedPluginToManager = false;
		}

		if (StateProperties.GetPluginProtocol() != EGameFeaturePluginProtocol::InstallBundle)
		{
			SubState = ESubState::Unmounted;
			return;
		}

		TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();
		check(BundleManager.IsValid());

		const TArray<FName>& InstallBundles = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>().InstallBundles;

		TArray<FName> InstallBundlesToRelease = UE::GameFeatures::GFPSharedInstallTracker.Release(
			StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::Mount, InstallBundles);

		EInstallBundleReleaseRequestFlags ReleaseFlags = 
			EInstallBundleReleaseRequestFlags::SkipReleaseUnmountOnly |
			EInstallBundleReleaseRequestFlags::ExplicitRemoveList; // Always set ExplicitRemoveList, GFPSharedInstallTracker has filtered out shared dependencies
		TValueOrError<FInstallBundleReleaseRequestInfo, EInstallBundleResult> MaybeRequestInfo = BundleManager->RequestReleaseContent(
			InstallBundlesToRelease, ReleaseFlags, TArrayView<const FName>(), ELogVerbosity::Verbose);

		if (MaybeRequestInfo.HasError())
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue unmount for the PluginURL(%.*s) because %s"), ShortUrl.Len(), ShortUrl.GetData(), LexToString(MaybeRequestInfo.GetError()));
			Result = GetErrorResult(TEXT("BundleManager.Begin."), MaybeRequestInfo.GetError());
			return;
		}

		FInstallBundleReleaseRequestInfo RequestInfo = MaybeRequestInfo.StealValue();

		if (EnumHasAnyFlags(RequestInfo.InfoFlags, EInstallBundleRequestInfoFlags::SkippedUnknownBundles))
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue unmount for the PluginURL(%.*s) because failed to resolve install bundles!"), ShortUrl.Len(), ShortUrl.GetData());
			Result = GetErrorResult(TEXT("BundleManager.Begin."), TEXT("Cannot_Resolve"), UE::GameFeatures::CommonErrorCodes::GetGenericConnectionError());
			return;
		}

		if (RequestInfo.BundlesEnqueued.Num() == 0)
		{
			SubState = ESubState::Unmounted;
		}
		else
		{
			PendingBundles = MoveTemp(RequestInfo.BundlesEnqueued);
			IInstallBundleManager::ReleasedDelegate.AddRaw(this, &FGameFeaturePluginState_Unmounting::OnContentReleased);
		}
	}

	void OnContentReleased(FInstallBundleReleaseRequestResultInfo BundleResult)
	{
		if (!PendingBundles.Contains(BundleResult.BundleName))
		{
			return;
		}

		PendingBundles.Remove(BundleResult.BundleName);

		if (!Result.HasError() && BundleResult.Result != EInstallBundleReleaseResult::OK)
		{
			Result = GetErrorResult(TEXT("BundleManager.OnReleased."), BundleResult.Result);
		}

		if (PendingBundles.Num() > 0)
		{
			return;
		}

		if (Result.HasValue())
		{
			if (SubState == ESubState::Unmounting)
			{
				SubState = ESubState::Unmounted;
			}
			else
			{
				Result = GetErrorResult(TEXT("BundleManager.UnexpectedOnReleased."), BundleResult.Result);
			}
		}

		UpdateStateMachineImmediate();
	}

	virtual void BeginState() override
	{
		Result = MakeValue();
		PendingBundles.Empty();
		SubState = ESubState::NotStarted;
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		for (;;)
		{
			if (!Result.HasValue())
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorMounting, Result);
				SubState = ESubState::Complete;
				return;
			}

			switch (SubState)
			{
			case ESubState::NotStarted:
			{
				// There is no CheckingRealtimeMode complete delegate, we just wait for the next call to UpdateState
				SubState = ESubState::CheckedRealtimeMode;
				if (UE::GameFeatures::RealtimeMode)
				{
					UE::GameFeatures::RealtimeMode->AddUpdateRequest(StateProperties);
					return; // Exit UpdateState; we are waiting for one frame before moving to the next substate
				}
				continue; // Continue and move to the next substate
			}
			case ESubState::CheckedRealtimeMode:
			{
				SubState = ESubState::UnregisteringAssetRegistry;
				Unmount_AssetRegistry();
				continue; // Continue and check whether we are already finished waiting for OnAssetRegistryUnregistered
			}
			case ESubState::UnregisteringAssetRegistry:
			{
				return; // Exit UpdateState; we are waiting for the call to OnAssetRegistryUnregistered
			}
			case ESubState::UnregisteredAssetRegistry:
			{
				SubState = ESubState::Unmounting;
				Unmount_Plugin();
				continue; // Continue and check whether we are already finished waiting for OnContentReleased
			}
			case ESubState::Unmounting:
			{
				return; // Exit UpdateState; we are waiting for the call to OnContentReleased
			}
			case ESubState::Unmounted:
			{
				static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Unmounting] == EGameFeaturePluginState::Installed);
				static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Unmounting] == EGameFeaturePluginState::Installed);
				StateStatus.SetTransition(EGameFeaturePluginState::Installed);
				SubState = ESubState::Complete;
				return; // Exit UpdateState; we have Completed
			}
			case ESubState::Complete:
			{
				// Already finished in an earlier call to UpdateState, SetTransition should have already been called.
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				ensureMsgf(false, TEXT("Unexpected call to UpdateState for PluginURL(%.*s) after it already reached ESubState::Complete!"),
					ShortUrl.Len(), ShortUrl.GetData());
				Result = GetErrorResult(TEXT("GameFeatureStateMachine.UnexpectedCallToUpdateState"));
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorMounting, Result);
				return; // Exit UpdateState; we have Completed
			}
			default:
			{
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				ensureMsgf(false, TEXT("Unexpected call to UpdateState for PluginURL(%.*s), with SubState == %u!"),
					ShortUrl.Len(), ShortUrl.GetData(), (uint32)SubState);
				Result = GetErrorResult(TEXT("GameFeatureStateMachine.InvalidSubState"));
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorMounting, Result);
				return; // Exit UpdateState; we have Completed
			}
			}
		}
	}

	virtual void EndState() override
	{
		IInstallBundleManager::ReleasedDelegate.RemoveAll(this);

		Result = MakeValue();
		PendingBundles.Empty();
		SubState = ESubState::NotStarted;
	}
};

struct FGameFeaturePluginState_Mounting : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	enum class ESubState : uint8
	{
		None = 0,
		MountPlugin,
		LoadAssetRegistry
	};
	FRIEND_ENUM_CLASS_FLAGS(ESubState);

	int32 NumObservedPostMountPausers = 0;
	int32 NumExpectedPostMountPausers = 0;
	TArray<FName> PendingBundles;
	FDelegateHandle PakFileMountedDelegateHandle;
	UE::GameFeatures::FResult Result = MakeValue();
	ESubState StartedSubStates = ESubState::None;
	ESubState CompletedSubStates = ESubState::None;
	bool bCheckedRealtimeMode = false;

	static UE::Tasks::FPipe ShaderlibPipe;

	void OnInstallBundleCompleted(FInstallBundleRequestResultInfo BundleResult)
	{
		if (!PendingBundles.Contains(BundleResult.BundleName))
		{
			return;
		}

		PendingBundles.Remove(BundleResult.BundleName);

		if (!Result.HasError() && BundleResult.Result != EInstallBundleResult::OK)
		{
			if (BundleResult.OptionalErrorCode.IsEmpty())
			{
				Result = GetErrorResult(TEXT("BundleManager.OnComplete."), BundleResult.Result);
			}
			else
			{
				Result = GetErrorResult(TEXT("BundleManager.OnComplete."), BundleResult.OptionalErrorCode, BundleResult.OptionalErrorText);
			}
		}

		if (PendingBundles.IsEmpty())
		{
			UE::GameFeatures::GFPSharedInstallTracker.BundleCompleteDelegate.RemoveAll(this);
			if (PakFileMountedDelegateHandle.IsValid())
			{
				FCoreDelegates::GetOnPakFileMounted2().Remove(PakFileMountedDelegateHandle);
				PakFileMountedDelegateHandle.Reset();
			}
			
			UpdateStateMachineImmediate();
		}
	}

	void OnPakFileMounted(const IPakFile& PakFile)
	{
		if (FPakFile* Pak = (FPakFile*)(&PakFile))
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			UE_LOGF(LogGameFeatures, Display, "Mounted Pak File for (%.*ls) with following files:", ShortUrl.Len(), ShortUrl.GetData());
			TArray<FString> OutFileList;
			Pak->GetPrunedFilenames(OutFileList);
			for (const FString& FileName : OutFileList)
			{
				UE_LOGF(LogGameFeatures, Display, "(%ls)", *FileName);
			}
		}
	}

	void OnPostMountPauserCompleted(FStringView InPauserTag)
	{
		check(IsInGameThread());
		ensure(NumExpectedPostMountPausers != INDEX_NONE);
		++NumObservedPostMountPausers;

		UE_LOGF(LogGameFeatures, Display, "Post-mount of %ls resumed by %.*ls", *StateProperties.PluginName, InPauserTag.Len(), InPauserTag.GetData());

		if (NumObservedPostMountPausers == NumExpectedPostMountPausers)
		{
			UpdateStateMachineImmediate();
		}
	}

	virtual bool UseAsyncLoading() const override
	{
		if (UE::GameFeatures::CVarForceSyncRegisterStartupPlugins.GetValueOnGameThread())
		{
			if (UGameFeaturesSubsystem::Get().GetPolicy().IsLoadingStartupPlugins())
			{
				return false;
			}
		}

		return FGameFeaturePluginState::UseAsyncLoading();
	}

	virtual void BeginState() override
	{
		NumObservedPostMountPausers = 0;
		NumExpectedPostMountPausers = 0;
		PendingBundles.Empty();
		PakFileMountedDelegateHandle.Reset();
		Result = MakeValue();
		StartedSubStates = ESubState::None;
		CompletedSubStates = ESubState::None;
		bCheckedRealtimeMode = false;

		if (StateProperties.GetPluginProtocol() != EGameFeaturePluginProtocol::InstallBundle)
		{
			return;
		}

		TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager();

		const FInstallBundlePluginProtocolMetaData& MetaData = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();
		const TArray<FName>& InstallBundles = MetaData.InstallBundles;

		UE::GameFeatures::GFPSharedInstallTracker.AddBundleRefs(StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::Mount, InstallBundles);

		const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();
		EInstallBundleRequestFlags InstallFlags = UseAsyncLoading() ?
			(Options.InstallBundleFlags | EInstallBundleRequestFlags::AsyncMount) : Options.InstallBundleFlags;
		InstallFlags |= EInstallBundleRequestFlags::ExplicitUpdateList; // skip over collecting all the depends here, as we do this in CheckingStatus state

		// Make bundle manager use verbose log level for most logs.
		// We are already done with downloading, so we don't care about logging too much here unless mounting fails.
		const ELogVerbosity::Type InstallBundleManagerVerbosityOverride = ELogVerbosity::Verbose;
		TValueOrError<FInstallBundleRequestInfo, EInstallBundleResult> MaybeRequestInfo = UE::GameFeatures::GFPSharedInstallTracker.RequestBundles(*BundleManager, InstallBundles, InstallFlags, InstallBundleManagerVerbosityOverride);

		if (MaybeRequestInfo.HasError())
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue mount for the PluginURL(%.*s) because %s"), ShortUrl.Len(), ShortUrl.GetData(), LexToString(MaybeRequestInfo.GetError()));
			Result = GetErrorResult(TEXT("BundleManager.Begin.CannotStart."), MaybeRequestInfo.GetError());
			return;
		}

		FInstallBundleRequestInfo RequestInfo = MaybeRequestInfo.StealValue();

		if (EnumHasAnyFlags(RequestInfo.InfoFlags, EInstallBundleRequestInfoFlags::SkippedUnknownBundles))
		{
			const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
			ensureMsgf(false, TEXT("Unable to enqueue mount for the PluginURL(%.*s) because failed to resolve install bundles!"), ShortUrl.Len(), ShortUrl.GetData());
			Result = GetErrorResult(TEXT("BundleManager.Begin."), TEXT("Resolve_Failed"));
			return;
		}

		if (RequestInfo.BundlesEnqueued.Num() > 0)
		{
			PendingBundles = MoveTemp(RequestInfo.BundlesEnqueued);
			UE::GameFeatures::GFPSharedInstallTracker.BundleCompleteDelegate.AddRaw(this, &FGameFeaturePluginState_Mounting::OnInstallBundleCompleted);
			if (UE::GameFeatures::ShouldLogMountedFiles)
			{
				// Track with a delegate handle to avoid unbinding if we don't use this. Unbinding this causes an occaisonal perf spike.
				PakFileMountedDelegateHandle = FCoreDelegates::GetOnPakFileMounted2().AddRaw(this, &FGameFeaturePluginState_Mounting::OnPakFileMounted);
			}
		}
	}

	void UpdateState_MountPlugin(bool bLoadPluginIniHierarchy)
	{
		if (EnumHasAnyFlags(StartedSubStates, ESubState::MountPlugin))
		{
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting_Plugin);

		StartedSubStates |= ESubState::MountPlugin;

		if (Result.HasError())
		{
			CompletedSubStates |= ESubState::MountPlugin;
			return;
		}

		// Pre-mount
		// Normally the shader library itself listens to a "New Plugin mounted" (and "New Pakfile mounted") callback and the library is opened automatically. This switch governs whether the manual behavior is wanted.
		bool bManuallyOpenPluginShaderLibrary = true;
		{
			FGameFeaturePreMountingContext Context;
			UGameFeaturesSubsystem::Get().OnGameFeaturePreMounting(StateProperties.PluginName, StateProperties.PluginIdentifier, Context);
			bManuallyOpenPluginShaderLibrary = Context.bOpenPluginShaderLibrary;
		}

		checkf(!StateProperties.PluginInstalledFilename.IsEmpty(), TEXT("PluginInstalledFilename must be set by the Mounting. PluginURL: %s"), *StateProperties.PluginIdentifier.GetFullPluginURL());
		checkf(FPaths::GetExtension(StateProperties.PluginInstalledFilename) == TEXT("uplugin"), TEXT("PluginInstalledFilename must have a uplugin extension. PluginURL: %s"), *StateProperties.PluginIdentifier.GetFullPluginURL());

		// refresh the plugins list to let the plugin manager know about it
		const TSharedPtr<IPlugin> MaybePlugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
		const bool bNeedsPluginMount = (MaybePlugin == nullptr || MaybePlugin->GetDescriptor().bExplicitlyLoaded);

		if (MaybePlugin)
		{
			if (!FPaths::IsSamePath(MaybePlugin->GetDescriptorFileName(), StateProperties.PluginInstalledFilename))
			{
				Result = GetErrorResult(TEXT("Plugin_Name_Already_In_Use"));
			}
		}
		else
		{
			const bool bAddedPlugin = IPluginManager::Get().AddToPluginsList(StateProperties.PluginInstalledFilename);
			if (bAddedPlugin)
			{
				StateProperties.bAddedPluginToManager = true;
			}
			else
			{
				Result = GetErrorResult(TEXT("Failed_To_Register_Plugin"));
			}
		}

		// now load ini files if desired, now that we know the plugin has been loaded
		if (bLoadPluginIniHierarchy)
		{
			UGameFeatureData::InitializeBasePluginIniFile(StateProperties.PluginInstalledFilename);
		}


		if (Result.HasError() || !bNeedsPluginMount)
		{
			CompletedSubStates |= ESubState::MountPlugin;
			return;
		}

		if (bManuallyOpenPluginShaderLibrary)
		{
			// We want to control opening the shader lib
			FShaderCodeLibrary::DontOpenPluginShaderLibraryOnMount(StateProperties.PluginName);
		}

		if (!UseAsyncLoading() || UE::GameFeatures::CVarForceSyncLoadShaderLibrary.GetValueOnGameThread())
		{
			verify(IPluginManager::Get().MountExplicitlyLoadedPlugin(StateProperties.PluginName));
			if (!UE::GameFeatures::ShouldDeferLocalizationDataLoad())
			{
				UGameFeaturePluginStateMachine* CurrentMachine = UGameFeaturesSubsystem::Get().FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier);
				UE::GameFeatures::MountLocalizationData(CurrentMachine, StateProperties);
			}
			if (bManuallyOpenPluginShaderLibrary)
			{
				TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
				FShaderCodeLibrary::OpenPluginShaderLibrary(*Plugin);
			}
			CompletedSubStates |= ESubState::MountPlugin;
			return;
		}

		verify(IPluginManager::Get().MountExplicitlyLoadedPlugin(StateProperties.PluginName));
		if (!UE::GameFeatures::ShouldDeferLocalizationDataLoad())
		{
			UGameFeaturePluginStateMachine* CurrentMachine = UGameFeaturesSubsystem::Get().FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier);
			UE::GameFeatures::MountLocalizationData(CurrentMachine, StateProperties);
		}

		// Now load the shader lib in the background
		TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
		if (bManuallyOpenPluginShaderLibrary && Plugin->CanContainContent() && Plugin->IsEnabled())
		{
			// TEMP HACK - use a pipe because if this goes too wide we can end up blocking all available tasks.
			ShaderlibPipe.Launch(UE_SOURCE_LOCATION, [StateHandle = GetStateObjectHandle(), Plugin]
			{
				FShaderCodeLibrary::OpenPluginShaderLibrary(*Plugin);

				ExecuteOnGameThread(UE_SOURCE_LOCATION, [StateHandle]
				{
					if (FGameFeaturePluginState_Mounting* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Mounting>())
					{
						LiveState->CompletedSubStates |= ESubState::MountPlugin;
						LiveState->UpdateStateMachineImmediate();
					}
				});

			}, UE::Tasks::ETaskPriority::BackgroundHigh);

			return;
		}

		CompletedSubStates |= ESubState::MountPlugin;
	}

	void UpdateState_LoadAssetRegistry()
	{
		if (EnumHasAnyFlags(StartedSubStates, ESubState::LoadAssetRegistry))
		{
			return;
		}

		StartedSubStates |= ESubState::LoadAssetRegistry;

		if (Result.HasError())
		{
			CompletedSubStates |= ESubState::LoadAssetRegistry;
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting_AR);

		// After the new plugin is mounted add the asset registry for that plugin.
		TSharedPtr<IPlugin> NewlyMountedPlugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
		if (!NewlyMountedPlugin || !NewlyMountedPlugin->CanContainContent())
		{
			CompletedSubStates |= ESubState::LoadAssetRegistry;
			return;
		}

		FString PluginAssetRegistry = UE::GameFeatures::GetPluginAssetRegistryFilename(StateProperties);
		if (PluginAssetRegistry.IsEmpty())
		{
			CompletedSubStates |= ESubState::LoadAssetRegistry;
			return;
		}

		auto RefreshPackageLocalizationCacheForPlugin = [NewlyMountedPlugin]()
		{
			// We need to refresh the package localization cache for a GFP if it loaded cooked asset registry state, 
			// as we need the asset registry data to correctly build the package localization cache for the GFP
			if (NewlyMountedPlugin && NewlyMountedPlugin->CanContainContent())
			{
				FPackageLocalizationManager::Get().InvalidateRootSourcePath(NewlyMountedPlugin->GetMountedAssetPath());
			}
		};

		if (!UseAsyncLoading())
		{
			IAssetRegistry& AssetRegistry = UAssetManager::Get().GetAssetRegistry();
			if (AssetRegistry.ActiveMountsRegisterAndLoadFilePathSynchronous(PluginAssetRegistry))
			{
				RefreshPackageLocalizationCacheForPlugin();
			}
			else
			{
				Result = GetErrorResult(TEXT("Failed_To_Load_Plugin_AssetRegistry"));
			}

			CompletedSubStates |= ESubState::LoadAssetRegistry;
			return;
		}

		const bool bForceSyncAssetRegistryAppend = UE::GameFeatures::CVarForceSyncAssetRegistryAppend.GetValueOnGameThread();
		if (bForceSyncAssetRegistryAppend)
		{
			// ActiveMountsRegisterAndLoadFilePath does not support bForceSyncAssetRegistryAppend; we have to load the AssetRegistry file
			// ourselves into an FAssetRegistryState to be able to append it on the game thread.
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [StateHandle = GetStateObjectHandle(), PluginAssetRegistry=MoveTemp(PluginAssetRegistry), RefreshPackageLocalizationCacheForPlugin]
			{
				TSharedPtr<FAssetRegistryState> PluginAssetRegistryState = MakeShared<FAssetRegistryState>();
				bool bSuccess = FAssetRegistryState::LoadFromDisk(*PluginAssetRegistry, FAssetRegistryLoadOptions(),
					*PluginAssetRegistryState);

				ExecuteOnGameThread(UE_SOURCE_LOCATION, [StateHandle, PluginAssetRegistryState, bSuccess, RefreshPackageLocalizationCacheForPlugin]
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting_ARComplete);

					// A machine that left Mounting no longer wants this plugin's asset registry state appended
					FGameFeaturePluginState_Mounting* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Mounting>();
					if (!LiveState)
					{
						return;
					}

					if (!bSuccess)
					{
						LiveState->Result = LiveState->GetErrorResult(TEXT("Failed_To_Load_Plugin_AssetRegistry"));
					}
					else
					{
						IAssetRegistry& AssetRegistry = UAssetManager::Get().GetAssetRegistry();
						AssetRegistry.AppendState(*PluginAssetRegistryState);
						RefreshPackageLocalizationCacheForPlugin();
					}

					LiveState->CompletedSubStates |= ESubState::LoadAssetRegistry;
					LiveState->UpdateStateMachineImmediate();
				});

			}, UE::Tasks::ETaskPriority::BackgroundHigh);
		}
		else
		{
			IAssetRegistry& AssetRegistry = UAssetManager::Get().GetAssetRegistry();
			AssetRegistry.ActiveMountsRegisterAndLoadFilePathAsync(PluginAssetRegistry,
				[StateHandle = GetStateObjectHandle(), RefreshPackageLocalizationCacheForPlugin](bool bSuccess)
				{
					if (bSuccess)
					{
						RefreshPackageLocalizationCacheForPlugin();
					}
					ExecuteOnGameThread(UE_SOURCE_LOCATION, [StateHandle, bSuccess]
						{
							TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting_ARComplete);
							UGameFeaturePluginStateMachine* Machine = StateHandle.GetMachine();
							if (!Machine)
							{
								return;
							}

							// Recorded on the machine even if it left Mounting, so that unmounting unregisters the active mount
							Machine->StateProperties.bRegisteredPluginAssetRegistry = true;

							if (FGameFeaturePluginState_Mounting* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Mounting>())
							{
								if (!bSuccess)
								{
									LiveState->Result = LiveState->GetErrorResult(TEXT("Failed_To_Load_Plugin_AssetRegistry"));
								}
								LiveState->CompletedSubStates |= ESubState::LoadAssetRegistry;
								LiveState->UpdateStateMachineImmediate();
							}
						});
				}, UE::Tasks::ETaskPriority::BackgroundHigh);
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		// Check if waiting for install bundles
		if (PendingBundles.Num() > 0)
		{
			return;
		}

		// Check if post-mount is paused
		if (NumExpectedPostMountPausers > 0)
		{
			// Check if post-mount unpaused
			if (NumExpectedPostMountPausers == NumObservedPostMountPausers)
			{
				NumExpectedPostMountPausers = INDEX_NONE;
				TransitionOut(StateStatus);
			}
			return;
		}

		if (!bCheckedRealtimeMode)
		{
			bCheckedRealtimeMode = true;
			if (UE::GameFeatures::RealtimeMode)
			{
				UE::GameFeatures::RealtimeMode->AddUpdateRequest(StateProperties);
				return;
			}
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting);
		
		UpdateState_MountPlugin(AllowIniLoading());
		UpdateState_LoadAssetRegistry();

		const bool bComplete = EnumHasAllFlags(CompletedSubStates, ESubState::MountPlugin | ESubState::LoadAssetRegistry);

		// Post-mount
		if (bComplete)
		{
			// Pausers keep the callback, so a late or repeated call can arrive after this object is destroyed
			FGameFeaturePostMountingContext Context(StateProperties.PluginName, [StateHandle = GetStateObjectHandle()](FStringView InPauserTag)
			{
				if (FGameFeaturePluginState_Mounting* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Mounting>())
				{
					LiveState->OnPostMountPauserCompleted(InPauserTag);
				}
			});
			NumExpectedPostMountPausers = INDEX_NONE;
			UGameFeaturesSubsystem::Get().OnGameFeaturePostMounting(StateProperties.PluginName, StateProperties.PluginIdentifier, Context);
			NumExpectedPostMountPausers = Context.NumPausers;

			// Check if we got post-mount paused
			if (NumExpectedPostMountPausers <= 0)
			{
				TransitionOut(StateStatus);
			}
		}
	}

	void TransitionOut(FGameFeaturePluginStateStatus& StateStatus)
	{
		if (Result.HasError())
		{
			StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorMounting, Result);
		}
		else
		{
			static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Mounting] == EGameFeaturePluginState::WaitingForDependencies);
			static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Mounting] == EGameFeaturePluginState::WaitingForDependencies);
			StateStatus.SetTransition(EGameFeaturePluginState::WaitingForDependencies);
		}
	}

	virtual void EndState() override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Mounting_EndState);
		UE::GameFeatures::GFPSharedInstallTracker.BundleCompleteDelegate.RemoveAll(this);
		if (PakFileMountedDelegateHandle.IsValid())
		{
			FCoreDelegates::GetOnPakFileMounted2().RemoveAll(this);
			PakFileMountedDelegateHandle.Reset();
		}

		NumObservedPostMountPausers = 0;
		NumExpectedPostMountPausers = 0;
		PendingBundles.Empty();
		Result = MakeValue();
		StartedSubStates = ESubState::None;
		CompletedSubStates = ESubState::None;
		bCheckedRealtimeMode = false;
	}
};
ENUM_CLASS_FLAGS(FGameFeaturePluginState_Mounting::ESubState);
UE::Tasks::FPipe FGameFeaturePluginState_Mounting::ShaderlibPipe(TEXT("FGameFeaturePluginState_Mounting::ShaderlibPipe"));

struct FWaitingForDependenciesTransitionPolicy
{
	static bool GetPluginDependencyStateMachines(const FGameFeaturePluginStateMachineProperties& InStateProperties, TArray<UGameFeaturePluginStateMachine*>& OutDependencyMachines)
	{
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();

		return GameFeaturesSubsystem.FindOrCreatePluginDependencyStateMachines(
			InStateProperties.PluginIdentifier.GetFullPluginURL(), InStateProperties, OutDependencyMachines);
	}

	static FGameFeaturePluginStateRange GetDependencyStateRange()
	{
		return FGameFeaturePluginStateRange(EGameFeaturePluginState::Registered, EGameFeaturePluginState::Active);
	}

	static EGameFeaturePluginState GetTransitionState()
	{
		return UE::GameFeatures::CVarEnableAssetStreaming.GetValueOnGameThread() ? EGameFeaturePluginState::AssetDependencyStreaming : EGameFeaturePluginState::Registering;
	}

	static EGameFeaturePluginState GetErrorState()
	{
		return EGameFeaturePluginState::ErrorWaitingForDependencies;
	}

	static bool ExcludeDepedenciesFromBatchProcessing()
	{
		return false;
	}

	static bool ShouldWaitForDependencies()
	{
		return true;
	}
};

struct FGameFeaturePluginState_WaitingForDependencies : public FTransitionDependenciesGameFeaturePluginState<FWaitingForDependenciesTransitionPolicy>
{
	using Super = FTransitionDependenciesGameFeaturePluginState<FWaitingForDependenciesTransitionPolicy>;
	using Super::Super;

	virtual void BeginState() override
	{
		Super::BeginState();

		// Deferring here rather than in Registering requests the AR data without waiting for dependencies to register.
		// Startup plugins forced to register synchronously never claim the deferred load, so it would only add a read.
		UE::GameFeatures::FStateMachineExecutor* Executor = StateProperties.GetExecutor();
		const bool bRegistersSynchronously = UE::GameFeatures::CVarForceSyncRegisterStartupPlugins.GetValueOnGameThread()
			&& UGameFeaturesSubsystem::Get().GetPolicy().IsLoadingStartupPlugins();
		if (Executor && !bRegistersSynchronously
			&& UE::GameFeatures::CVarCoalesceActiveMountsLoads.GetValueOnGameThread() && UseAsyncLoading()
			&& UE::GameFeatures::CVarEnableActiveMountsRegister.GetValueOnGameThread() && IAssetRegistry::GetChecked().ActiveMountsIsEnabled())
		{
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
			if (Plugin.IsValid() && Plugin->CanContainContent())
			{
				Executor->PushActiveMountsLoad(Plugin->GetMountedAssetPath());
			}
		}
	}
};

struct FGameFeaturePluginState_AssetDependencyStreamOut : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual void BeginState() override
	{
		if (StateProperties.GetPluginProtocol() != EGameFeaturePluginProtocol::InstallBundle)
		{
			return;
		}

		const FInstallBundlePluginProtocolMetaData& MetaData = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();

		UE::GameFeatures::GFPSharedInstallTracker.Release(
			StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::AssetStream, MetaData.InstallBundlesWithAssetDependencies);
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::AssetDependencyStreamOut] == EGameFeaturePluginState::Unmounting);
		static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::AssetDependencyStreamOut] == EGameFeaturePluginState::Unmounting);
		StateStatus.SetTransition(EGameFeaturePluginState::Unmounting);
	}
};

struct FGameFeaturePluginState_ErrorAssetDependencyStreaming : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorAssetDependencyStreaming] == EGameFeaturePluginState::AssetDependencyStreamOut);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorAssetDependencyStreaming] == EGameFeaturePluginState::AssetDependencyStreaming);
};

struct FGameFeaturePluginState_AssetDependencyStreaming : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual ~FGameFeaturePluginState_AssetDependencyStreaming()
	{
		Cleanup();
	}

	struct FIoStoreOnDemandProgress
	{
		FName InstallBundle;
		UE::IoStore::FOnDemandInstallProgress Progress;
	};

	// Required for callback lifetime safety
	struct FIoStoreOnDemandContext
	{
		TArray<UE::IoStore::FOnDemandInstallRequest> InstallRequests;
		TArray<FIoStoreOnDemandProgress> Progress;
		int32 PendingInstalls = 0;
		bool bStateValid = true;
	};

	TSharedPtr<FIoStoreOnDemandContext> IoStoreOnDemandContext;

	UE::GameFeatures::FResult Result{ MakeValue() };
	bool bComplete = false;
	bool bSuppressResultErrorLog = false;

	void Cleanup()
	{
		Result = MakeValue();
		bComplete = false;
		bSuppressResultErrorLog = false;

		if (IoStoreOnDemandContext)
		{
			for (UE::IoStore::FOnDemandInstallRequest& Request : IoStoreOnDemandContext->InstallRequests)
			{
				Request.Cancel();
			}
			IoStoreOnDemandContext->bStateValid = false;
			IoStoreOnDemandContext = nullptr;
		}
	}

	virtual void BeginState() override
	{
		Cleanup();
#if !UE_BUILD_SHIPPING
		if (UE::GameFeatures::ShouldDebugGFP(StateProperties.PluginName))
		{
			static int32 I = 0; 
			++I;
		}
#endif
		if (StateProperties.GetPluginProtocol() != EGameFeaturePluginProtocol::InstallBundle)
		{
			bComplete = true;
			return;
		}

		const FInstallBundlePluginProtocolMetaData& MetaData = StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();

		// Validated before the empty-list early out: a plugin with nothing to install can still be missing required content.
		// Whether a bundle mounted install-on-demand TOCs is runtime mount state: the protocol metadata only lists the plugin's bundles.
		TOptional<TArray<FName>> BundlesWithMountedInstallOnDemand;
		if (TSharedPtr<IInstallBundleManager> BundleManager = IInstallBundleManager::GetPlatformInstallBundleManager())
		{
			TValueOrError<FInstallBundleCombinedInstallState, EInstallBundleResult> MaybeInstallState = BundleManager->GetInstallStateSynchronous(MetaData.InstallBundles, /*bAddDependencies*/ false);
			if (MaybeInstallState.HasValue())
			{
				BundlesWithMountedInstallOnDemand = MaybeInstallState.GetValue().BundlesWithMountedInstallOnDemand.Array();
			}
		}

		// An unknown install state can't show the plugin is missing content, so it isn't validated.
		if (!BundlesWithMountedInstallOnDemand.IsSet())
		{
			UE_LOGF(LogGameFeatures, Verbose, "Install state for (%ls) is unavailable; skipping streaming asset dependency validation", *StateProperties.PluginName);
		}
		else
		{
			TValueOrError<void, FString> Validation = UGameFeaturesSubsystem::Get().GetPolicy().ValidateStreamingAssetDependencies(
				StateProperties.PluginIdentifier.GetFullPluginURL(), BundlesWithMountedInstallOnDemand.GetValue());
			if (Validation.HasError())
			{
				Result = GetErrorResult(TEXT("IoStoreOnDemand.Validate."), Validation.GetError(), FText::FromString(StateProperties.PluginName));
				return;
			}
		}

		if (MetaData.InstallBundlesWithAssetDependencies.IsEmpty())
		{
			bComplete = true;
			return;
		}

		UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
		if (!IoStore)
		{
			Result = GetErrorResult(TEXT("IoStoreOnDemand.ModuleNotFound"));
			return;
		}

		TValueOrError<TArray<EStreamingAssetInstallMode>, FString> MaybeInstallModes = 
			UGameFeaturesSubsystem::Get().GetPolicy().GetStreamingAssetInstallModes(
				StateProperties.PluginIdentifier.GetFullPluginURL(), MetaData.InstallBundlesWithAssetDependencies);

		if (MaybeInstallModes.HasError())
		{
			Result = GetErrorResult(TEXT("IoStoreOnDemand.InstallMode"), MaybeInstallModes.GetError());
			return;
		}

		const FInstallBundlePluginProtocolOptions& Options = StateProperties.ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();

		UE::GameFeatures::GFPSharedInstallTracker.AddBundleRefs(
			StateProperties.PluginName, UE::GameFeatures::EGFPInstallLevel::AssetStream, MetaData.InstallBundlesWithAssetDependencies);

		IoStoreOnDemandContext = MakeShared<FIoStoreOnDemandContext>();
		IoStoreOnDemandContext->PendingInstalls = MetaData.InstallBundlesWithAssetDependencies.Num();
		IoStoreOnDemandContext->Progress.Reserve(MetaData.InstallBundlesWithAssetDependencies.Num());

		const TArray<EStreamingAssetInstallMode>& InstallModes = MaybeInstallModes.GetValue();
		for (int i = 0; const FName InstallBundle : MetaData.InstallBundlesWithAssetDependencies)
		{
			IoStoreOnDemandContext->Progress.Emplace(FIoStoreOnDemandProgress{InstallBundle});

			const EStreamingAssetInstallMode InstallMode = InstallModes[i++];

			UE::IoStore::FOnDemandInstallArgs InstallArgs;
			InstallArgs.MountId = InstallBundle.ToString();
			InstallArgs.EnabledContentFilters = GetDefault<UGameFeaturesSubsystemSettings>()->OnDemandContentFilters;
			UE::GameFeatures::AppendAssetDependencyInstallTagSets(StateProperties.PluginName, InstallMode, InstallArgs.TagSets);
			InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::InstallSoftReferences;
			InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::CallbackOnGameThread;
			if (Options.bDoNotDownload && !UE::GameFeatures::CVarForceGFPIADDownload.GetValueOnGameThread())
			{
				InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::DoNotDownload;
			}
			if (UE::GameFeatures::CVarAllowMissingOnDemandDependencies.GetValueOnGameThread())
			{
				InstallArgs.Options |= UE::IoStore::EOnDemandInstallOptions::AllowMissingDependencies;
			}

			InstallArgs.DebugName = StateProperties.PluginName;

			InstallArgs.ContentHandle = UE::GameFeatures::GFPSharedInstallTracker.AddOnDemandContentHandle(
				InstallBundle, UE::GameFeatures::EGFPInstallLevel::AssetStream);

			IoStoreOnDemandContext->InstallRequests.Add(IoStore->Install(MoveTemp(InstallArgs),
				// On Complete
				[this, LambdaOnDemandContext = IoStoreOnDemandContext, DebugName = InstallArgs.DebugName](const UE::IoStore::FOnDemandInstallResult& OnDemandInstallResult)
				{
					if (!LambdaOnDemandContext->bStateValid)
					{
						// Owning state got cleaned up, bail
						return;
					}

					if (!OnDemandInstallResult.IsOk() && !Result.HasError())
					{
						const FText ErrorMessage	= OnDemandInstallResult.Error.GetValue().GetErrorMessage();
						if (OnDemandInstallResult.Error.GetValue() == UE::IoStore::OnDemand::DownloadRequired)
						{
							Result = GetErrorResult(UE::GameFeatures::CommonErrorCodes::DownloadNotAllowed, ErrorMessage);
							bSuppressResultErrorLog = true;
							UE_LOGFMT(LogGameFeatures, Display, "Install request {DebugName} needs a download that bDoNotDownload disallows",
								("DebugName", DebugName));
						}
						else
						{
							FString ErrorCode = FString(OnDemandInstallResult.Error.GetValue().GetModuleIdAndErrorCodeString());
							ErrorCode.ReplaceCharInline(TEXT(' '), TEXT('_'), ESearchCase::CaseSensitive);
							Result = GetErrorResult(TEXT("IoStoreOnDemand.OnComplete."), ErrorCode, ErrorMessage);
							UE_LOGFMT(LogGameFeatures, Error, "Failed to install request {DebugName} due to error {Error}",
								("DebugName", DebugName),
								("Error", Result.GetError()));
						}
						TryCancelState();
					}

					--IoStoreOnDemandContext->PendingInstalls;
					if (IoStoreOnDemandContext->PendingInstalls == 0)
					{
						bComplete = true;
						UpdateStateMachineImmediate();
					}

				},
				// On Progress
				[this, LambdaOnDemandContext = IoStoreOnDemandContext, InstallBundle](const UE::IoStore::FOnDemandInstallProgress& Progress)
				{
					if (!LambdaOnDemandContext->bStateValid)
					{
						// Owning state got cleaned up, bail
						return;
					}

					FIoStoreOnDemandProgress* MyProgress = Algo::FindBy(
						LambdaOnDemandContext->Progress, InstallBundle, &FIoStoreOnDemandProgress::InstallBundle);
					check(MyProgress);
					MyProgress->Progress = Progress;

					const UE::IoStore::FOnDemandInstallProgress SumProgress = Algo::TransformAccumulate(
						LambdaOnDemandContext->Progress,
						&FIoStoreOnDemandProgress::Progress,
						UE::IoStore::FOnDemandInstallProgress(),
						&UE::IoStore::FOnDemandInstallProgress::Combine);
					const float OverallProgress = SumProgress.GetRelativeProgress();

					StateProperties.StateProgress = OverallProgress;
				}));
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (!Result.HasValue())
		{
			StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorAssetDependencyStreaming, Result, bSuppressResultErrorLog);
			return;
		}

		if (!bComplete)
		{
			return;
		}

		static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::AssetDependencyStreaming] == EGameFeaturePluginState::Registering);
		static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::AssetDependencyStreaming] == EGameFeaturePluginState::Registering);
		StateStatus.SetTransition(EGameFeaturePluginState::Registering);
	}

	virtual void EndState() override
	{
		Cleanup();
	}

	virtual void TryCancelState() override
	{
		if (IoStoreOnDemandContext)
		{
			for (UE::IoStore::FOnDemandInstallRequest& InstallRequest : IoStoreOnDemandContext->InstallRequests)
			{
				InstallRequest.Cancel();
			}
		}
	}
};

struct FGameFeaturePluginState_Unregistering : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	bool bHasUnloaded = false;
#if WITH_EDITOR
	bool bRequestedUnloadPluginAssets = false;
#endif //if WITH_EDITOR

	virtual void BeginState() override
	{
		bHasUnloaded = false;
#if WITH_EDITOR
		bRequestedUnloadPluginAssets = false;
#endif //if WITH_EDITOR
	}

	virtual void EndState() override
	{
		bHasUnloaded = false;
#if WITH_EDITOR
		bRequestedUnloadPluginAssets = false;
#endif //if WITH_EDITOR
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (bHasUnloaded)
		{
			static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Unregistering] == EGameFeaturePluginState::AssetDependencyStreamOut);
			static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Unregistering] == EGameFeaturePluginState::AssetDependencyStreamOut);
			StateStatus.SetTransition(EGameFeaturePluginState::AssetDependencyStreamOut);
			return;
		}

#if WITH_EDITOR
		if (bRequestedUnloadPluginAssets)
		{
			bHasUnloaded = true;
			UpdateStateMachineDeferred();
			return;
		}
#endif //if WITH_EDITOR

		if (StateProperties.GameFeatureData)
		{
			UStringTable::OnPluginUnloaded(StateProperties.PluginName);
			UGameFeaturesSubsystem::Get().OnGameFeatureUnregistering(StateProperties.GameFeatureData, StateProperties.PluginName, StateProperties.PluginIdentifier);

			UGameFeaturesSubsystem::RemoveGameFeatureFromAssetManager(StateProperties.GameFeatureData, StateProperties.PluginName, StateProperties.AddedPrimaryAssetTypes);
			StateProperties.AddedPrimaryAssetTypes.Empty();

			UGameFeaturesSubsystem::UnloadGameFeatureData(StateProperties.GameFeatureData);
		}
		StateProperties.GameFeatureData = nullptr;

		// Try to remove the gameplay tags, this might be ignored depending on project settings
		const FString PluginFolder = FPaths::GetPath(StateProperties.PluginInstalledFilename);
		UGameplayTagsManager::Get().RemoveTagIniSearchPath(PluginFolder / TEXT("Config") / TEXT("Tags"));

#if WITH_EDITOR
		// This will properly unload any plugin asset that could be opened in the editor
		// and ensure standalone packages get unloaded as well
		if (FApp::IsGame())
		{
			verify(FPluginUtils::UnloadPluginAssets(StateProperties.PluginName));

			bHasUnloaded = true;
			UpdateStateMachineDeferred();
		}
		else
		{
			bRequestedUnloadPluginAssets = true;
			UE::GameFeatures::ScheduleUnloadPluginAssets(StateProperties.PluginName, StateProperties);
		}
#else
		bHasUnloaded = true;
		UpdateStateMachineDeferred();
#endif
	}
};

struct FGameFeaturePluginState_Registering : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	enum class ELoadState : uint8
	{
		Pending = 0,
		Success,
		Cancelled,
		Failed
	};

	TSharedPtr<FStreamableHandle> GameFeatureDataHandle;
	ELoadState LoadGFDState = ELoadState::Pending;
	ELoadState LoadARState = ELoadState::Pending;
	bool bCheckedRealtimeMode = false;
	static constexpr int32 NumInlineGameFeatureDataPaths = 2;
	TArray<FString, TInlineAllocator<NumInlineGameFeatureDataPaths>> GameFeatureDataPaths;
	float ARLoadStartTime = 0.f;

	void OnGameFeatureDataLoadCanceled(const TSharedPtr<FStreamableHandle>& Handle)
	{
		if (GameFeatureDataHandle != Handle)
		{
			GFP_STATE_LOG(VeryVerbose, "Ignoring cancel of game feature data load as we are no longer in a relevant state");
			// We're no longer in a state where we want to process this callback (maybe we already went through EndState)
			return;
		}

		const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
		GFP_STATE_LOG(Error, "Game Feature Data loading was cancelled for URL {ShortURL}", ShortUrl);

		LoadGFDState = ELoadState::Cancelled;
		UpdateStateMachineDeferred();
	}

	void OnGameFeatureDataLoadCompleted(const TSharedPtr<FStreamableHandle>& Handle, int32 Attempt)
	{
		if (GameFeatureDataHandle != Handle)
		{
			GFP_STATE_LOG(VeryVerbose, "Ignoring completion of game feature data load as we are no longer in a relevant state");
			// We're no longer in a state where we want to process this callback (maybe we already went through EndState)
			return;
		}

		StateProperties.GameFeatureData = Cast<UGameFeatureData>(GameFeatureDataHandle->GetLoadedAsset());
		if (!StateProperties.GameFeatureData && GameFeatureDataPaths.IsValidIndex(Attempt + 1))
		{
			TryAsyncLoadGameFeatureData(Attempt + 1);
			return;
		}

		if (StateProperties.GameFeatureData)
		{
			GFP_STATE_LOG(VeryVerbose, "Loaded GameFeatureData {GameFeatureData}", FSoftObjectPath(StateProperties.GameFeatureData));
			LoadGFDState = ELoadState::Success;
		}
		else
		{
			// This will set LoadGFDState
			HandleMissingGameFeatureData();
		}

		UpdateStateMachineDeferred();
	}

	void TryAsyncLoadGameFeatureData(int32 Attempt = 0)
	{
		check(LoadGFDState == ELoadState::Pending);

		if (!GameFeatureDataPaths.IsValidIndex(Attempt))
		{
			GFP_STATE_LOG(VeryVerbose, "Ran out of game feature paths to try");
			LoadGFDState = ELoadState::Failed;
			UpdateStateMachineDeferred();
			return;
		}

		bool bIsLoading = false;

		GFP_STATE_LOG(VeryVerbose, "Trying to load game feature data {GameFeatureData}", GameFeatureDataPaths[Attempt]);
		GameFeatureDataHandle = UGameFeaturesSubsystem::LoadGameFeatureData(GameFeatureDataPaths[Attempt], true /*bStartStalled*/);
		if (GameFeatureDataHandle && GameFeatureDataHandle->IsLoadingInProgress())
		{
			GFP_STATE_LOG(VeryVerbose, "Waiting for load of game feature data {GameFeatureData}", GameFeatureDataPaths[Attempt]);
			GameFeatureDataHandle->BindCancelDelegate(FStreamableDelegateWithHandle::CreateLambda([StateHandle = GetStateObjectHandle()](const TSharedPtr<FStreamableHandle>& Handle)
			{
				if (FGameFeaturePluginState_Registering* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Registering>())
				{
					LiveState->OnGameFeatureDataLoadCanceled(Handle);
				}
			}));

			GameFeatureDataHandle->BindCompleteDelegate(FStreamableDelegateWithHandle::CreateLambda([StateHandle = GetStateObjectHandle(), Attempt](const TSharedPtr<FStreamableHandle>& Handle)
			{
				if (FGameFeaturePluginState_Registering* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Registering>())
				{
					LiveState->OnGameFeatureDataLoadCompleted(Handle, Attempt);
				}
			}));

			bIsLoading = true;
			GameFeatureDataHandle->StartStalledHandle();
		}

		if (!bIsLoading)
		{
			TryAsyncLoadGameFeatureData(Attempt + 1);
		}
	}

	virtual bool UseAsyncLoading() const override
	{
		if (UE::GameFeatures::CVarForceSyncRegisterStartupPlugins.GetValueOnGameThread())
		{
			if (UGameFeaturesSubsystem::Get().GetPolicy().IsLoadingStartupPlugins())
			{
				return false;
			}
		}
		return FGameFeaturePluginState::UseAsyncLoading();
	}

	UGameFeatureData* CreateTransientGameFeatureData()
	{
		return NewObject<UGameFeatureData>(GetTransientPackage(), FName(*StateProperties.PluginName), RF_Transient);
	}

	void HandleMissingGameFeatureData()
	{
		const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
		if (UGameFeaturesSubsystem::Get().GetPolicy().ShouldAllowMissingGameFeatureData(StateProperties.PluginName))
		{
			UE_LOGF(LogGameFeatures, Log, "Game Feature Data package not found for URL %.*ls. Creating a transient GameFeatureData as a placeholder.", ShortUrl.Len(), ShortUrl.GetData());
			StateProperties.GameFeatureData = CreateTransientGameFeatureData();

			LoadGFDState = ELoadState::Success;
		}
		else
		{
			if (GameFeatureDataHandle.IsValid())
			{
				if (GameFeatureDataHandle->HasError())
				{
					const TOptional<UE::UnifiedError::FError>& Error = GameFeatureDataHandle->GetError();
					UE_LOGF(LogGameFeatures, Error, "Game Feature Data loading failed with error [%ls] for URL %.*ls", *LexToString(*Error), ShortUrl.Len(), ShortUrl.GetData());
				}
				else
				{
					UE_LOGF(LogGameFeatures, Error, "Game Feature Data loading failed without an error for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
				}
			}
			else
			{
				UE_LOGF(LogGameFeatures, Error, "Game Feature Data package not found for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
			}

			LoadGFDState = ELoadState::Failed;
		}
	}

	virtual void BeginState() override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Registering_Begin);

		bCheckedRealtimeMode = false;

		const FString PluginFolder = FPaths::GetPath(StateProperties.PluginInstalledFilename);

		if (AllowIniLoading())
		{
			UGameplayTagsManager::Get().AddTagIniSearchPath(PluginFolder / TEXT("Config") / TEXT("Tags"), GConfig->GetStagedPluginConfigCache(FName(*StateProperties.PluginName)));
		}

		StateProperties.GameFeatureData = nullptr;
		LoadGFDState = ELoadState::Pending;
		LoadARState = ELoadState::Pending;

		TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
		ensure(Plugin.IsValid());

		// If the plugin contains content then load the GameFeatureData otherwise procedurally create one that is transient.
		if (!Plugin->GetDescriptor().bCanContainContent)
		{
			GFP_STATE_LOG(VeryVerbose, "Creating transient GameFeatureData for non-content plugin");
			StateProperties.GameFeatureData = CreateTransientGameFeatureData();
			LoadGFDState = ELoadState::Success;
			LoadARState = ELoadState::Success;
			return;
		}

		FString BackupGameFeatureDataPath = FString::Printf(TEXT("/%s/%s.%s"), *StateProperties.PluginName, *StateProperties.PluginName, *StateProperties.PluginName);

		FString PreferredGameFeatureDataPath = TEXT("/") + StateProperties.PluginName + TEXT("/GameFeatureData.GameFeatureData");

		if (AllowIniLoading())
		{
			// Allow game feature location to be overriden globally and from within the plugin
			FString OverrideIniPathName = StateProperties.PluginName + TEXT("_Override");
			FString OverridePath = GConfig->GetStr(TEXT("GameFeatureData"), *OverrideIniPathName, GGameIni);
			if (OverridePath.IsEmpty())
			{
				const FString SettingsOverride = PluginFolder / TEXT("Config") / TEXT("Settings.ini");
				if (FPaths::FileExists(SettingsOverride))
				{
					GConfig->LoadFile(SettingsOverride);
					OverridePath = GConfig->GetStr(TEXT("GameFeatureData"), TEXT("Override"), SettingsOverride);
					GConfig->UnloadFile(SettingsOverride);
				}
			}
			if (!OverridePath.IsEmpty())
			{
				PreferredGameFeatureDataPath = MoveTemp(OverridePath);
			}
		}

		if (FPackageName::DoesPackageExist(PreferredGameFeatureDataPath))
		{
			GameFeatureDataPaths.Emplace(MoveTemp(PreferredGameFeatureDataPath));
		}
		else if (FPackageName::DoesPackageExist(BackupGameFeatureDataPath))
		{
			GameFeatureDataPaths.Emplace(MoveTemp(BackupGameFeatureDataPath));
		}
		else
		{
			// This will set LoadGFDState
			HandleMissingGameFeatureData();
		}
		// If we didn't find any GameFeatureDataPaths, we should have called HandleMissingGameFeatureData to leave Pending state.
		check(!GameFeatureDataPaths.IsEmpty() || LoadGFDState != ELoadState::Pending);

		// Load AR Active Mount
		if (UE::GameFeatures::CVarEnableActiveMountsRegister->GetBool() && IAssetRegistry::GetChecked().ActiveMountsIsEnabled())
		{
			ARLoadStartTime = FPlatformTime::Seconds();

			if (UseAsyncLoading())
			{
				UE::GameFeatures::FStateObjectHandle StateHandle = GetStateObjectHandle();
				check(StateHandle.GetMachine());
				auto OnActiveMountRegisterComplete = [StateHandle, PluginName = StateProperties.PluginName, MountedPath = Plugin->GetMountedAssetPath()](bool bCanceled) {
					// We can't safely access the state machine (running GC can prevent pinning)
					// or the state properties inside the worker thread (race with GC in timeout processing),
					// so schedule everything into the GT and handle AR unmounts there.
					ExecuteOnGameThread(UE_SOURCE_LOCATION, [bCanceled, StateHandle, PluginName, MountedPath] () {
						// Don't need to pin on GT. The state object that made the request may be gone even while the machine is alive.
						const UGameFeaturePluginStateMachine* Machine = StateHandle.GetMachine();
						if (!Machine)
						{
							UE_LOGF(LogGameFeatures, Warning,
								"AR Active Mount register finished for plugin %ls, but associated state machine is gone. Unloading active mount.",
								*PluginName);
							IAssetRegistry::GetChecked().ActiveMountsUnloadAsync({MountedPath});
							return;
						}

						if (Machine->StateProperties.CurrentState >= EGameFeaturePluginState::Registering)
						{
							// Skip update if the LoadARState was already timed out, or if the machine left Registering and came back with a
							// new state object, which made its own request.
							FGameFeaturePluginState_Registering* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Registering>();
							if (LiveState && LiveState->LoadARState == ELoadState::Pending)
							{
								LiveState->LoadARState = bCanceled ? ELoadState::Failed : ELoadState::Success;
								const FStringView ShortUrl = Machine->StateProperties.PluginIdentifier.GetIdentifyingString();
								UE_LOGF(LogGameFeatures, Verbose, "AR Active Mount finished for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
								LiveState->UpdateStateMachineImmediate();
							}
						}
						else
						{
							UE_CLOGF(!bCanceled, LogGameFeatures, Error, "AR active mount loaded successfully while \"%ls\" gets below the Registering stage. Nothing canceled in-flight register request! Forcing unmount.", *PluginName);
							IAssetRegistry::GetChecked().ActiveMountsUnloadAsync({MountedPath});
						}
					});
				};

				UE::GameFeatures::FStateMachineExecutor* Executor = StateProperties.GetExecutor();
				if (Executor != nullptr)
				{
					Executor->ActiveMountsLoadAsync(Plugin->GetMountedAssetPath(), MoveTemp(OnActiveMountRegisterComplete));
				}
				else
				{
					IAssetRegistry::GetChecked().ActiveMountsLoadAsync({Plugin->GetMountedAssetPath()}, MoveTemp(OnActiveMountRegisterComplete));
				}
			}
			else
			{
				FScopedSlowTask LoadingAssetRegistry(1.0f, 
					FText::Format(
						LOCTEXT("LoadingAssetRegistryActiveMount", "Loading Asset Registry Data for Plugin: {0}"), 
						FText::FromString(StateProperties.PluginName)));
				LoadingAssetRegistry.Visibility = ESlowTaskVisibility::Important;

				enum class ECallback
				{
					Pending,
					CompleteCalled,
					TimeoutCalled
				};
				// Need this shared tri-state to handle cases where state machine died but ActiveMountsUnloadAsync did not cancel this request yet.
				auto TimeoutState = MakeShared<std::atomic<ECallback>>(ECallback::Pending);
				FSharedEventRef WaitOnComplete;
				auto OnActiveMountRegisterComplete = [this, WaitOnComplete, TimeoutState](bool bCanceled) {
					ECallback Expected = ECallback::Pending;
					// Failed CAS means that timeout has been reached and ActiveMountsUnloadAsync is issued.
					// Nothing we can do now - we can't "uncancel" ActiveMountsUnloadAsync.
					// Increase timeout tolerance.
					if (TimeoutState->compare_exchange_strong(Expected, ECallback::CompleteCalled))
					{
						LoadARState = bCanceled ? ELoadState::Failed : ELoadState::Success;
						const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
						UE_LOGF(LogGameFeatures, Verbose, "AR Active Mount finished for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
					}
					else
					{
						ensure(Expected == ECallback::TimeoutCalled);
						UE_LOGF(LogGameFeatures, Warning, 
							"AR Active mount finished loading, but GameThread already decided that timeout has been exceeded. "
							"Increase timeout tolerance via `GameFeaturePlugin.ActiveMountsTimeoutSeconds` if you encounter this.");
					}
					WaitOnComplete->Trigger();
				};
				IAssetRegistry::GetChecked().ActiveMountsLoadAsync({Plugin->GetMountedAssetPath()}, MoveTemp(OnActiveMountRegisterComplete));
				const uint32 MillisecondsToWait = UE::GameFeatures::CVarActiveMountsTimeoutSeconds->GetFloat() * 1000.f;
				if (!WaitOnComplete->Wait(MillisecondsToWait))
				{
					ECallback Expected = ECallback::Pending;
					if (TimeoutState->compare_exchange_strong(Expected, ECallback::TimeoutCalled))
					{
						LoadARState = ELoadState::Cancelled;
						const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
						UE_LOGF(LogGameFeatures, Error, "Timeout exceeded while loading AR Active Mount for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
						IAssetRegistry::GetChecked().ActiveMountsUnloadAsync({Plugin->GetMountedAssetPath()});
					}
					else
					{
						// Failed CAS means that OnActiveMountRegisterComplete is doing its job, but didn't call WaitOnComplete->Trigger() yet.
						ensure(Expected == ECallback::CompleteCalled);
						// wait infinitely after timeout condition reached to make sure the callback has finished
						// and set proper LoadARState before we can read it.
						WaitOnComplete->Wait();
					}
				}
				ensure(LoadARState != ELoadState::Pending);
			}
		}
		else
		{
			LoadARState = ELoadState::Success;
		}

		if (!GameFeatureDataPaths.IsEmpty())
		{
			if (UseAsyncLoading())
			{
				TryAsyncLoadGameFeatureData();
			}
			else
			{
				FScopedSlowTask LoadingGameFeatureData(1.0f, 
					FText::Format(
						LOCTEXT("LoadingGameFeatureData", "Loading Game Feature Data for Plugin: {0}"), 
						FText::FromString(StateProperties.PluginName)));
				LoadingGameFeatureData.Visibility = ESlowTaskVisibility::Important;
				
				for (const FString& Path : GameFeatureDataPaths)
				{
					GFP_STATE_LOG(VeryVerbose, "Synchronously loading GameFeatureData {Path}", Path);
					GameFeatureDataHandle = UGameFeaturesSubsystem::LoadGameFeatureData(Path);
					if (GameFeatureDataHandle)
					{
						GameFeatureDataHandle->WaitUntilComplete(0.0f, false);
						StateProperties.GameFeatureData = Cast<UGameFeatureData>(GameFeatureDataHandle->GetLoadedAsset());
					}
					if (StateProperties.GameFeatureData)
					{
						break;
					}
				}
	
				if (StateProperties.GameFeatureData)
				{
					LoadGFDState = ELoadState::Success;
				}
				else
				{
					GFP_STATE_LOG(VeryVerbose, "Failed to synchronously load GameFeatureData");
					// This will set LoadGFDState
					HandleMissingGameFeatureData();
				}
			}
		}
	}

	virtual void EndState() override
	{
		GameFeatureDataHandle = nullptr;
		// Keeps the inline capacity a new array starts with, which an empty slack would drop
		GameFeatureDataPaths.Empty(NumInlineGameFeatureDataPaths);
		LoadGFDState = ELoadState::Pending;
		LoadARState = ELoadState::Pending;
		bCheckedRealtimeMode = false;
		ARLoadStartTime = 0.f;
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Registering_Update);
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();
		
		if (!bCheckedRealtimeMode)
		{
			bCheckedRealtimeMode = true;
			if (UE::GameFeatures::RealtimeMode)
			{
				UE::GameFeatures::RealtimeMode->AddUpdateRequest(StateProperties);
				return;
			}
		}

		if (LoadARState == ELoadState::Pending)
		{
			const float TimeoutSeconds = UE::GameFeatures::CVarActiveMountsTimeoutSeconds->GetFloat();
			const bool bTimeoutExceeded = (FPlatformTime::Seconds() - ARLoadStartTime) > TimeoutSeconds;
			if (bTimeoutExceeded)
			{
				LoadARState = ELoadState::Cancelled;
				TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(StateProperties.PluginName);
				if (ensure(Plugin.IsValid()))
				{
					// Cancel async load request
					IAssetRegistry::GetChecked().ActiveMountsUnloadAsync({Plugin->GetMountedAssetPath()});
				}
			}
		}

		switch (LoadARState)
		{
			case ELoadState::Failed:
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorRegistering, GetErrorResult(TEXT("Load_Failed_AssetRegistry")));
				return;
			case ELoadState::Cancelled:
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorRegistering, GetErrorResult(TEXT("Load_Timeout_AssetRegistry")));
				return;
			case ELoadState::Pending:
				// Still waiting
				return;
		}

		if (!StateProperties.GameFeatureData)
		{
			check(LoadGFDState != ELoadState::Success);

			if (LoadGFDState == ELoadState::Pending)
			{
				return;
			}

			if (LoadGFDState == ELoadState::Cancelled)
			{
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorRegistering, GetErrorResult(TEXT("Load_Cancelled_GameFeatureData")));
				return;
			}
		}

		if (StateProperties.GameFeatureData)
		{
			check(LoadGFDState == ELoadState::Success);

			static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Registering] == EGameFeaturePluginState::Registered);
			static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Registering] == EGameFeaturePluginState::Registered);
			StateStatus.SetTransition(EGameFeaturePluginState::Registered);

			check(StateProperties.AddedPrimaryAssetTypes.Num() == 0);
			GameFeaturesSubsystem.AddGameFeatureToAssetManager(StateProperties.GameFeatureData, StateProperties.PluginName, StateProperties.AddedPrimaryAssetTypes);

			GameFeaturesSubsystem.OnGameFeatureRegistering(StateProperties.GameFeatureData, StateProperties.PluginName, StateProperties.PluginIdentifier);
		}
		else
		{
			check(LoadGFDState == ELoadState::Failed);

			// The gamefeaturedata does not exist. The pak file may not be openable or this is a builtin plugin where the pak file does not exist.
			StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorRegistering, GetErrorResult(TEXT("Plugin_Missing_GameFeatureData")));
			if (UGameFeaturePluginStateMachine* CurrentMachine = UGameFeaturesSubsystem::Get().FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier))
			{
				const FStringView ShortUrl = StateProperties.PluginIdentifier.GetIdentifyingString();
				UE_LOGF(LogGameFeatures, Error, "Setting %.*ls to be in unrecoverable error as GameFeatureData is missing", ShortUrl.Len(), ShortUrl.GetData());
				GameFeaturesSubsystem.SetUnrecoverableError(CurrentMachine);
			}
		}
	}
};

struct FGameFeaturePluginState_Registered : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Registered] == EGameFeaturePluginState::Loading);
	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Registered] == EGameFeaturePluginState::Unregistering);
};

struct FGameFeaturePluginState_ErrorLoading : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorLoading] == EGameFeaturePluginState::Unloading);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorLoading] == EGameFeaturePluginState::Loading);
};

struct FGameFeaturePluginState_Unloading : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	virtual void BeginState() override
	{
		if (UE::GameFeatures::ShouldDeferLocalizationDataLoad())
		{
			IPluginManager::Get().UnmountExplicitlyLoadedPluginLocalizationData(StateProperties.PluginName);
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		UnloadGameFeatureBundles(StateProperties.GameFeatureData);
		UGameFeaturesSubsystem::Get().OnGameFeatureUnloading(StateProperties.GameFeatureData, StateProperties.PluginIdentifier);

		static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Unloading] == EGameFeaturePluginState::Registered);
		static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Unloading] == EGameFeaturePluginState::Registered);
		StateStatus.SetTransition(EGameFeaturePluginState::Registered);
	}


	void UnloadGameFeatureBundles(const UGameFeatureData* GameFeatureToLoad)
	{
		if (GameFeatureToLoad == nullptr)
		{
			return;
		}

		const UGameFeaturesProjectPolicies& Policy = UGameFeaturesSubsystem::Get().GetPolicy();

		// Remove all bundles from feature data and completely unload everything else
		FPrimaryAssetId GameFeatureAssetId = GameFeatureToLoad->GetPrimaryAssetId();
		TSharedPtr<FStreamableHandle> Handle = UAssetManager::Get().ChangeBundleStateForPrimaryAssets({ GameFeatureAssetId }, {}, {}, /*bRemoveAllBundles=*/ true);
		ensureAlways(Handle == nullptr || Handle->HasLoadCompleted()); // Should be no handle since nothing is being loaded

		TArray<FPrimaryAssetId> AssetIds = Policy.GetPreloadAssetListForGameFeature(GameFeatureToLoad, /*bIncludeLoadedAssets=*/true);

		// Don't unload game feature data asset yet, that will happen in FGameFeaturePluginState_Unregistering
		ensureAlways(AssetIds.RemoveSwap(GameFeatureAssetId, EAllowShrinking::No) == 0);

		if (AssetIds.Num() > 0)
		{
			UAssetManager::Get().UnloadPrimaryAssets(AssetIds);
		}
	}
};

struct FGameFeaturePluginState_Loading : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	TSharedPtr<FStreamableHandle> BundleHandle;

	virtual void BeginState() override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Loading_Begin);
		check(StateProperties.GameFeatureData);

		if (UE::GameFeatures::ShouldDeferLocalizationDataLoad())
		{
			UGameFeaturePluginStateMachine* CurrentMachine = UGameFeaturesSubsystem::Get().FindGameFeaturePluginStateMachine(StateProperties.PluginIdentifier);
			UE::GameFeatures::MountLocalizationData(CurrentMachine, StateProperties);
		}

		LoadGameFeatureBundles(StateProperties.GameFeatureData);
	}

	virtual void EndState() override
	{
		BundleHandle.Reset();
	}

	virtual void TryCancelState() override
	{
		// A destroy/unmount was requested while the preload bundle is still loading.
		// Actively cancel the in-flight request so its async package loads are dropped
		// instead of running to completion — otherwise assets hard-imported by the
		// preload bundle (e.g. an IMC referenced by an AddComponents BP) stay pinned
		// as LoaderImport in the loader queue after the plugin unmounts, tripping the
		// asset-leak detector.
		if (BundleHandle)
		{
			BundleHandle->CancelHandle();
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Loading_Update);
		check(StateProperties.GameFeatureData);

		if (BundleHandle)
		{
			if (!UseAsyncLoading())
			{
				BundleHandle->WaitUntilComplete(0.0f, false);
			}

			if (BundleHandle->IsLoadingInProgress())
			{
				return;
			}

			if (BundleHandle->WasCanceled())
			{
				BundleHandle.Reset();
				StateStatus.SetTransitionError(EGameFeaturePluginState::ErrorLoading, GetErrorResult(TEXT("Load_Cancelled_Preload")));
				return;
			}
		}

		UGameFeaturesSubsystem::Get().OnGameFeatureLoading(StateProperties.GameFeatureData, StateProperties.PluginIdentifier);

		static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Loading] == EGameFeaturePluginState::Loaded);
		static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Loading] == EGameFeaturePluginState::Loaded);
		StateStatus.SetTransition(EGameFeaturePluginState::Loaded);
	}

	/** Loads primary assets and bundles for the specified game feature */
	void LoadGameFeatureBundles(const UGameFeatureData* GameFeatureToLoad)
	{
		check(GameFeatureToLoad);

		const UGameFeaturesProjectPolicies& Policy = UGameFeaturesSubsystem::Get().GetPolicy<UGameFeaturesProjectPolicies>();

		TArray<FPrimaryAssetId> AssetIdsToLoad = Policy.GetPreloadAssetListForGameFeature(GameFeatureToLoad);

		FPrimaryAssetId GameFeatureAssetId = GameFeatureToLoad->GetPrimaryAssetId();
		if (GameFeatureAssetId.IsValid())
		{
			AssetIdsToLoad.Add(GameFeatureAssetId);
		}

		if (AssetIdsToLoad.Num() > 0)
		{
			// Streamable delegates are delayed and can arrive after this object is destroyed
			FAssetManagerLoadParams LoadParams;
			LoadParams.OnCancel = FStreamableDelegateWithHandle::CreateLambda([StateHandle = GetStateObjectHandle()](const TSharedPtr<FStreamableHandle>& Handle)
			{
				FGameFeaturePluginState_Loading* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Loading>();
				if (!LiveState || LiveState->BundleHandle != Handle)
				{
					// We're no longer in a state where we want to process this callback (maybe we already went through EndState)
					return;
				}

				const FStringView ShortUrl = LiveState->StateProperties.PluginIdentifier.GetIdentifyingString();
				UE_LOGF(LogGameFeatures, Error, "Game Feature preloading was cancelled for URL %.*ls", ShortUrl.Len(), ShortUrl.GetData());
				LiveState->UpdateStateMachineDeferred();
			});

			// This can't be bound to the handle after its created, AM may bind it internally
			LoadParams.OnComplete = FStreamableDelegateWithHandle::CreateLambda([StateHandle = GetStateObjectHandle()](const TSharedPtr<FStreamableHandle>& Handle)
			{
				FGameFeaturePluginState_Loading* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Loading>();
				if (!LiveState || LiveState->BundleHandle != Handle)
				{
					// We're no longer in a state where we want to process this callback (maybe we already went through EndState)
					return;
				}

				LiveState->UpdateStateMachineDeferred();
			});
			
			FString PluginName;
			GameFeatureToLoad->GetPluginName(PluginName);
			BundleHandle = UAssetManager::Get().LoadPrimaryAssets(AssetIdsToLoad, Policy.GetPreloadBundleStateForPlugin(PluginName), MoveTemp(LoadParams));
		}
		else
		{
			BundleHandle.Reset();
		}
	}
};

struct FGameFeaturePluginState_Loaded : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Loaded] == EGameFeaturePluginState::ActivatingDependencies);
	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Loaded] == EGameFeaturePluginState::Unloading);
};

struct FGameFeaturePluginState_ErrorDeactivatingDependencies : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorDeactivatingDependencies] == EGameFeaturePluginState::DeactivatingDependencies);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorDeactivatingDependencies] == EGameFeaturePluginState::DeactivatingDependencies);
};

struct FDeactivatingDependenciesTransitionPolicy
{
	static bool GetPluginDependencyStateMachines(const FGameFeaturePluginStateMachineProperties& InStateProperties, TArray<UGameFeaturePluginStateMachine*>& OutDependencyMachines)
	{
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();

		return GameFeaturesSubsystem.FindPluginDependencyStateMachinesToDeactivate(
			InStateProperties.PluginIdentifier.GetFullPluginURL(), InStateProperties.PluginInstalledFilename, OutDependencyMachines);
	}

	static FGameFeaturePluginStateRange GetDependencyStateRange()
	{
		return FGameFeaturePluginStateRange(EGameFeaturePluginState::Terminal, EGameFeaturePluginState::Loaded);
	}

	static EGameFeaturePluginState GetTransitionState()
	{
		return EGameFeaturePluginState::Deactivating;
	}

	static EGameFeaturePluginState GetErrorState()
	{
		return EGameFeaturePluginState::ErrorDeactivatingDependencies;
	}

	static bool ExcludeDepedenciesFromBatchProcessing()
	{
		return false;
	}

	static bool ShouldWaitForDependencies()
	{
		return UE::GameFeatures::CVarWaitForDependencyDeactivation.GetValueOnGameThread();
	}
};

struct FGameFeaturePluginState_DeactivatingDependencies : public FTransitionDependenciesGameFeaturePluginState<FDeactivatingDependenciesTransitionPolicy>
{
	using Super = FTransitionDependenciesGameFeaturePluginState<FDeactivatingDependenciesTransitionPolicy>;
	using Super::Super;
};

struct FGameFeaturePluginState_Deactivating : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	int32 NumObservedPausers = 0;
	int32 NumExpectedPausers = 0;
	bool bInProcessOfDeactivating = false;
	bool bHasUnloaded = false;

	virtual void BeginState() override
	{
		NumObservedPausers = 0;
		NumExpectedPausers = 0;
		bInProcessOfDeactivating = false;
		bHasUnloaded = false;

		static bool bUseNewDynamicLayers = IConsoleManager::Get().FindConsoleVariable(TEXT("ini.UseNewDynamicLayers"))->GetInt() != 0;
		if (bUseNewDynamicLayers)
		{
			FName Tag = *StateProperties.PluginName;
			UE::DynamicConfig::PerformDynamicConfig(Tag, [Tag](FConfigModificationTracker* ChangeTracker)
			{
				// note that we are unloading the GFP so we don't call LoadObject iuuselessly
				ChangeTracker->bIsUnloadingPlugin = true;
				FConfigCacheIni::RemoveTagFromAllBranches(Tag, ChangeTracker);
				IConsoleManager::Get().UnsetAllConsoleVariablesWithTag(Tag);
				UE::DynamicConfig::RemovePluginHotfixesFromDynamicBranch.Broadcast(Tag);
			});
		}
	}

	virtual void EndState() override
	{
		NumObservedPausers = 0;
		NumExpectedPausers = 0;
		bInProcessOfDeactivating = false;
		bHasUnloaded = false;
	}

	void OnPauserCompleted(FStringView InPauserTag)
	{
		check(IsInGameThread());
		ensure(NumExpectedPausers != INDEX_NONE);
		++NumObservedPausers;

		UE_LOGF(LogGameFeatures, Display, "Deactivation of %ls resumed by %.*ls", *StateProperties.PluginName, InPauserTag.Len(), InPauserTag.GetData());

		if (NumObservedPausers == NumExpectedPausers)
		{
			UpdateStateMachineImmediate();
		}
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		if (bHasUnloaded)
		{
			check(NumExpectedPausers == NumObservedPausers);
			static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Deactivating] == EGameFeaturePluginState::Loaded);
			static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Deactivating] == EGameFeaturePluginState::Loaded);
			StateStatus.SetTransition(EGameFeaturePluginState::Loaded);
			return;
		}

		if (!bInProcessOfDeactivating)
		{
			// Make sure we won't complete the transition prematurely if someone registers as a pauser but fires immediately
			bInProcessOfDeactivating = true;
			NumExpectedPausers = INDEX_NONE;
			NumObservedPausers = 0;

			// Deactivate
			// Pausers keep the callback, so a late or repeated call can arrive after this object is destroyed
			FGameFeatureDeactivatingContext Context(StateProperties.PluginName, [StateHandle = GetStateObjectHandle()](FStringView InPauserTag)
			{
				if (FGameFeaturePluginState_Deactivating* LiveState = StateHandle.Resolve<FGameFeaturePluginState_Deactivating>())
				{
					LiveState->OnPauserCompleted(InPauserTag);
				}
			});
			UGameFeaturesSubsystem::Get().OnGameFeatureDeactivating(StateProperties.GameFeatureData, StateProperties.PluginName, Context, StateProperties.PluginIdentifier);
			NumExpectedPausers = Context.NumPausers;

			// Since we are pausing work during this deactivation, also notify the OnGameFeaturePauseChange delegate
			if (NumExpectedPausers > 0)
			{
				FGameFeaturePauseStateChangeContext PauseContext(UE::GameFeatures::ToString(EGameFeaturePluginState::Deactivating), TEXT("PendingDeactivationCallbacks"), true);
				UGameFeaturesSubsystem::Get().OnGameFeaturePauseChange(StateProperties.PluginIdentifier, StateProperties.PluginName, PauseContext);
			}
		}

		if (NumExpectedPausers == NumObservedPausers)
		{
			//If we previously sent an OnGameFeaturePauseChange delegate we need to send that work is now unpaused
			if (NumExpectedPausers > 0)
			{
				FGameFeaturePauseStateChangeContext PauseContext(UE::GameFeatures::ToString(EGameFeaturePluginState::Deactivating), TEXT(""), false);
				UGameFeaturesSubsystem::Get().OnGameFeaturePauseChange(StateProperties.PluginIdentifier, StateProperties.PluginName, PauseContext);
			}

			if (!bHasUnloaded && StateProperties.Destination.MaxState == EGameFeaturePluginState::Loaded)
			{
				// If we aren't going farther than Loaded, GC now
				// otherwise we will defer until closer to our destination state
				bHasUnloaded = true;
				UpdateStateMachineDeferred();
			}
			else
			{
				StateStatus.SetTransition(EGameFeaturePluginState::Loaded);
			}
		}
		else
		{
			UE_LOGF(LogGameFeatures, Log, "Game feature %ls deactivation paused until %d observer tasks complete their deactivation", *GetPathNameSafe(StateProperties.GameFeatureData), NumExpectedPausers - NumObservedPausers);
		}
	}
};

struct FGameFeaturePluginState_ErrorActivatingDependencies : public FErrorGameFeaturePluginState
{
	using FErrorGameFeaturePluginState::FErrorGameFeaturePluginState;

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::ErrorActivatingDependencies] == EGameFeaturePluginState::Unloading);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::ErrorActivatingDependencies] == EGameFeaturePluginState::ActivatingDependencies);
};

struct FActivatingDependenciesTransitionPolicy
{
	static bool GetPluginDependencyStateMachines(const FGameFeaturePluginStateMachineProperties& InStateProperties, TArray<UGameFeaturePluginStateMachine*>& OutDependencyMachines)
	{
		UGameFeaturesSubsystem& GameFeaturesSubsystem = UGameFeaturesSubsystem::Get();

		return GameFeaturesSubsystem.FindPluginDependencyStateMachinesToActivate(
			InStateProperties.PluginIdentifier.GetFullPluginURL(), InStateProperties.PluginInstalledFilename, OutDependencyMachines);
	}

	static FGameFeaturePluginStateRange GetDependencyStateRange()
	{
		return FGameFeaturePluginStateRange(EGameFeaturePluginState::Active, EGameFeaturePluginState::Active);
	}

	static EGameFeaturePluginState GetTransitionState()
	{
		return EGameFeaturePluginState::Activating;
	}

	static EGameFeaturePluginState GetErrorState()
	{
		return EGameFeaturePluginState::ErrorActivatingDependencies;
	}

	static bool ExcludeDepedenciesFromBatchProcessing()
	{
		return true;
	}

	static bool ShouldWaitForDependencies()
	{
		return true;
	}
};

struct FGameFeaturePluginState_ActivatingDependencies : public FTransitionDependenciesGameFeaturePluginState<FActivatingDependenciesTransitionPolicy>
{
	using Super = FTransitionDependenciesGameFeaturePluginState<FActivatingDependenciesTransitionPolicy>;
	using Super::Super;
};

struct FGameFeaturePluginState_Activating : public FGameFeaturePluginState
{
	using FGameFeaturePluginState::FGameFeaturePluginState;

	bool CanBatchProcess() const override
	{
		return FGameFeaturePluginState::CanBatchProcess() && AllowIniLoading();
	}

	virtual void UpdateState(FGameFeaturePluginStateStatus& StateStatus) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Activating);
		check(GEngine);
		check(StateProperties.GameFeatureData);

		// If this plugin caused localization data to load, we need that load to finish before marking it as active
		if (StateProperties.bIsLoadingLocalizationData)
		{
			if (AllowAsyncLoading())
			{
				return;
			}

			FTextLocalizationManager::Get().WaitForAsyncTasks();
			StateProperties.bIsLoadingLocalizationData = false;
		}

		if (IsWaitingForBatchProcessing())
		{
			return;
		}

		if(!WasBatchProcessed())
		{
			if (AllowIniLoading())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Activating_InitIni);
				StateProperties.GameFeatureData->InitializeHierarchicalPluginIniFiles(StateProperties.PluginInstalledFilename);
			}
		}

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Activating_SendEvents);
			FGameFeatureActivatingContext Context;
			UGameFeaturesSubsystem::Get().OnGameFeatureActivating(StateProperties.GameFeatureData, StateProperties.PluginName, Context, StateProperties.PluginIdentifier);
		}

		static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Activating] == EGameFeaturePluginState::Active);
		static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Activating] == EGameFeaturePluginState::Active);
		StateStatus.SetTransition(EGameFeaturePluginState::Active);
	}

	static void BatchProcess(TConstArrayView<UGameFeaturePluginStateMachine*> GFPs)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_BatchProcess_OnFenceCompleteActivating);
		UGameFeaturesSubsystem& GFPSubSys = UGameFeaturesSubsystem::Get();

		TArray<FString> PluginInstalledFilenames;
		PluginInstalledFilenames.Reserve(GFPs.Num());

		for (const UGameFeaturePluginStateMachine* GFPSM : GFPs)
		{
			PluginInstalledFilenames.Emplace(GFPSubSys.GetProperties(GFPSM).PluginInstalledFilename);
		}

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(GFP_BatchActivating_InitIni);
			UGameFeatureData::InitializeHierarchicalPluginIniFiles(PluginInstalledFilenames);
		}
	}
};

struct FGameFeaturePluginState_Active : public FDestinationGameFeaturePluginState
{
	using FDestinationGameFeaturePluginState::FDestinationGameFeaturePluginState;

	virtual void BeginState() override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Active);
		check(GEngine);

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(GFP_Active_SendEvents);
			UGameFeaturesSubsystem::Get().OnGameFeatureActivated(StateProperties.GameFeatureData, StateProperties.PluginName, StateProperties.PluginIdentifier);
		}
	}

	static_assert(UE::GameFeatures::NextStateTowardsTerminal[EGameFeaturePluginState::Active] == EGameFeaturePluginState::DeactivatingDependencies);
	static_assert(UE::GameFeatures::NextStateTowardsActive[EGameFeaturePluginState::Active] == EGameFeaturePluginState::Active);
};

/*
=========================================================
  State Machine
=========================================================
*/
namespace UE::GameFeatures
{
	/** Helper classes that look for existence of batch processing functions on states so we can identify these compile time */
	template<class T, class = void>
	struct TBatchProcessHelperWrapper
	{
		static bool ImplementsBatchProcess()
		{
			return false;
		}
		static void BatchProcess(TConstArrayView<UGameFeaturePluginStateMachine*>)
		{
			check(!"Not implemented");
		}
	};

	template<class T>
	struct TBatchProcessHelperWrapper<T, std::enable_if_t<std::is_invocable_r<void, decltype(T::BatchProcess), TConstArrayView<UGameFeaturePluginStateMachine*>>::value>>
	{
		static bool ImplementsBatchProcess()
		{
			return true;
		}

		static void BatchProcess(TConstArrayView<UGameFeaturePluginStateMachine*> GFPSMs)
		{
			T::BatchProcess(GFPSMs);
		}
	};

	struct FBatchProcessHelperFunctors
	{
		using FImplementsBatchProcessPtr = bool(*)();
		using FBatchProcessPtr = void (*)(TConstArrayView<UGameFeaturePluginStateMachine*>);

		FBatchProcessHelperFunctors() = default;

		FBatchProcessHelperFunctors(FImplementsBatchProcessPtr InImplementsBatchProcessPtr, FBatchProcessPtr InBatchProcessPtr)
			: ImplementsBatchProcess(InImplementsBatchProcessPtr)
			, BatchProcess(InBatchProcessPtr)
		{

		}
		
		FImplementsBatchProcessPtr ImplementsBatchProcess = nullptr;
		FBatchProcessPtr BatchProcess = nullptr;
	};

	#define GAME_FEATURE_PLUGIN_STATE_MAKE_BATCH_PROCESS_FN(inEnum, inText) FBatchProcessHelperFunctors(&TBatchProcessHelperWrapper<FGameFeaturePluginState_##inEnum>::ImplementsBatchProcess, &TBatchProcessHelperWrapper<FGameFeaturePluginState_##inEnum>::BatchProcess), 
	static TStaticArray<FBatchProcessHelperFunctors, EGameFeaturePluginState::MAX> BatchProcessingHelperFunctors = {
		GAME_FEATURE_PLUGIN_STATE_LIST(GAME_FEATURE_PLUGIN_STATE_MAKE_BATCH_PROCESS_FN)
	};
	#undef GAME_FEATURE_PLUGIN_STATE_MAKE_BATCH_PROCESS_FN

	/** State types known at compile time, so validity checks do not have to create a state object to ask it */
	template<class TStateType>
	constexpr EGameFeaturePluginStateType GetStaticStateType()
	{
		if constexpr (std::is_base_of_v<FErrorGameFeaturePluginState, TStateType>)
		{
			return EGameFeaturePluginStateType::Error;
		}
		else if constexpr (std::is_base_of_v<FDestinationGameFeaturePluginState, TStateType>)
		{
			return EGameFeaturePluginStateType::Destination;
		}
		else
		{
			return EGameFeaturePluginStateType::Transition;
		}
	}

	#define GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_TYPE(inEnum, inText) GetStaticStateType<FGameFeaturePluginState_##inEnum>(),
	static const TStaticArray<EGameFeaturePluginStateType, EGameFeaturePluginState::MAX> StateTypes = {
		GAME_FEATURE_PLUGIN_STATE_LIST(GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_TYPE)
	};
	#undef GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_TYPE

	EGameFeaturePluginStateType GetStateType(EGameFeaturePluginState InState)
	{
		check(InState < EGameFeaturePluginState::MAX);
		return StateTypes[InState];
	}

#if WITH_DEV_AUTOMATION_TESTS
	static bool bZeroFillStateObjects = false;

	// Allocation sizes cannot stand in for these: mimalloc may serve an aligned request from a larger bin, depending on its heap's state
	#define GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_SIZE(inEnum, inText) sizeof(FGameFeaturePluginState_##inEnum),
	static constexpr TStaticArray<SIZE_T, EGameFeaturePluginState::MAX> StateObjectSizes = {
		GAME_FEATURE_PLUGIN_STATE_LIST(GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_SIZE)
	};
	#undef GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_SIZE
#endif

	template<typename TStateType>
	static TUniquePtr<FGameFeaturePluginState> MakeStateObject(EGameFeaturePluginState InState, FGameFeaturePluginStateMachineProperties& InStateProperties)
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (bZeroFillStateObjects)
		{
			// Zeroes the padding too, so two objects of a state compare equal byte for byte when their members hold the same values
			void* Memory = FMemory::Malloc(sizeof(TStateType), alignof(TStateType));
			FMemory::Memzero(Memory, sizeof(TStateType));
			return TUniquePtr<FGameFeaturePluginState>(new (Memory) TStateType(InState, InStateProperties));
		}
#endif
		return MakeUnique<TStateType>(InState, InStateProperties);
	}

	static TUniquePtr<FGameFeaturePluginState> CreateStateObject(EGameFeaturePluginState InState, FGameFeaturePluginStateMachineProperties& InStateProperties)
	{
		switch (InState)
		{
		#define GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_CASE(inEnum, inText) case EGameFeaturePluginState::inEnum: return MakeStateObject<FGameFeaturePluginState_##inEnum>(EGameFeaturePluginState::inEnum, InStateProperties);
			GAME_FEATURE_PLUGIN_STATE_LIST(GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_CASE)
		#undef GAME_FEATURE_PLUGIN_STATE_MAKE_STATE_CASE
		default:
			checkNoEntry();
			return nullptr;
		}
	}
}

UGameFeaturePluginStateMachine::UGameFeaturePluginStateMachine(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, bInUpdateStateMachine(false)
	, bRegisteredAsTransitioningGFPSM(false)
{

}

FGameFeaturePluginState& UGameFeaturePluginStateMachine::GetOrCreateState(EGameFeaturePluginState InState)
{
	check(InState < EGameFeaturePluginState::MAX);
	TUniquePtr<FGameFeaturePluginState>& StateObject = AllStates[InState];
	if (!StateObject)
	{
		LLM_SCOPE_BYTAG(GFP);
		StateObject = UE::GameFeatures::CreateStateObject(InState, StateProperties);
	}
	return *StateObject;
}

FGameFeaturePluginState* UGameFeaturePluginStateMachine::FindState(EGameFeaturePluginState InState) const
{
	check(InState < EGameFeaturePluginState::MAX);
	return AllStates[InState].Get();
}

UGameFeaturePluginStateMachine* UGameFeaturePluginStateMachine::FindOwner(const FGameFeaturePluginStateMachineProperties& InStateProperties)
{
	return UGameFeaturesSubsystem::Get().FindGameFeaturePluginStateMachine(InStateProperties.PluginIdentifier);
}

FDestinationGameFeaturePluginState::FOnDestinationStateReached& UGameFeaturePluginStateMachine::GetOrAddDestinationCallbacks(EGameFeaturePluginState InDestination)
{
	for (TPair<EGameFeaturePluginState, FDestinationGameFeaturePluginState::FOnDestinationStateReached>& Entry : DestinationCallbacks)
	{
		if (Entry.Key == InDestination)
		{
			return Entry.Value;
		}
	}
	return DestinationCallbacks.Emplace_GetRef(InDestination, FDestinationGameFeaturePluginState::FOnDestinationStateReached()).Value;
}

FDestinationGameFeaturePluginState::FOnDestinationStateReached UGameFeaturePluginStateMachine::TakeDestinationCallbacks(EGameFeaturePluginState InDestination)
{
	const int32 Index = DestinationCallbacks.IndexOfByPredicate([InDestination](const TPair<EGameFeaturePluginState, FDestinationGameFeaturePluginState::FOnDestinationStateReached>& Entry)
	{
		return Entry.Key == InDestination;
	});
	if (Index == INDEX_NONE)
	{
		return {};
	}

	FDestinationGameFeaturePluginState::FOnDestinationStateReached Callbacks = MoveTemp(DestinationCallbacks[Index].Value);
	DestinationCallbacks.RemoveAtSwap(Index);
	return Callbacks;
}

FDestinationGameFeaturePluginState* AsDestinationState(FGameFeaturePluginState* InState)
{
	if (InState)
	{
		return InState->AsDestinationState();
	}
	return nullptr;
}

UE::GameFeatures::FScopedPauseStateMachineExecution::FScopedPauseStateMachineExecution(UE::GameFeatures::FStateMachineExecutor* InExecutor)
: Executor(InExecutor)
{
	if (Executor)
	{
		bOldPaused = Executor->PauseExecution();	
	}
}

UE::GameFeatures::FScopedPauseStateMachineExecution::~FScopedPauseStateMachineExecution()
{
	if (Executor)
	{
		Executor->TryResumeExecution(bOldPaused);
	}
}

UE::GameFeatures::FStateMachineExecutor::FStateMachineExecutor(UGameFeaturesSubsystem* InOwningSubsystem)
	: OwningSubsystem(InOwningSubsystem)
{
}
UE::GameFeatures::FStateMachineExecutor::~FStateMachineExecutor()
{
}

bool UE::GameFeatures::FStateMachineExecutor::PauseExecution()
{
	bool OldValue = bPauseImmediateExecution;
	bPauseImmediateExecution = true;
	return OldValue;
}

void UE::GameFeatures::FStateMachineExecutor::TryResumeExecution(bool bStayPaused)
{
	bPauseImmediateExecution = bStayPaused;
	if (!bPauseImmediateExecution)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("FStateMachineExecutor::TryResumeExecution")
		// No time limit based on delta time here, just use the per-frame budget
		UpdateStateMachines(0.0f); 
	}
}

bool UE::GameFeatures::FStateMachineExecutor::UpdateStateMachines(float DeltaTime, int32 MaxIterations)
{
	const double StartTime = UE::GameFeatures::bRealtimeMode ? FPlatformTime::Seconds() : 0.0;
	UAssetManager& LocalAssetManager = UAssetManager::Get();
	LocalAssetManager.PushBulkScanning();
	ON_SCOPE_EXIT 
	{
		FlushDeferred();
		LocalAssetManager.PopBulkScanning();
	};

	if (UE::GameFeatures::ExecutionOptions.bGrouped)
	{
		// New execution style, group by state and only allow state machines to make one transition at a time, hoisting the repetition to an outer loop here 
		// Pause execution of re-entrant calls but do not use TryResumeExecution which will try and execute anything queued immediately.
		TGuardValue<bool> GuardPause(bPauseImmediateExecution, true);
		// Separate queues of GFPs to update by current state
		TArray<UGameFeaturePluginStateMachine*> Queues[EGameFeaturePluginState::MAX];
		for (int32 Iteration = 0; Iteration < MaxIterations; ++Iteration)
		{ 
			if (UE::GameFeatures::ExecutionOptions.bShuffle)
			{
				Algo::RandomShuffle(OrderedUpdateQueue);
			}
			else if (UE::GameFeatures::ExecutionOptions.bReverse)
			{
				Algo::Reverse(OrderedUpdateQueue);
			}

			// On every iteration, gather newly queued updates per state so that batches are as large as possible
			for (FStateMachineId Id : OrderedUpdateQueue)
			{
				UGameFeaturePluginStateMachine* StateMachine = OwningSubsystem->GameFeaturePluginStateMachines.FindRef(Id);
				if (ensureMsgf(StateMachine, TEXT("State machine %lld wasn't present in subsystem when trying to update it"), Id))
				{
					StateMachine->StateProperties.bQueuedForUpdate = false;
					Queues[StateMachine->StateProperties.CurrentState].Add(StateMachine);
				}
			}
			OrderedUpdateQueue.Reset();

			// Find the earliest state with work to do
			EGameFeaturePluginState State = EGameFeaturePluginState::UnknownStatus;
			for (EGameFeaturePluginState It : TEnumRange<EGameFeaturePluginState>())
			{
				if (Queues[It].Num() > 0)
				{
					State = It;
					break;
				}
			}

			if (Queues[State].IsEmpty())
			{
				// No more work to do
				break;
			}

			bool bTimeLimitReached = UpdateStateMachinesGrouped(StartTime, DeltaTime, State, MakeArrayView(Queues[State]));
			Queues[State].Reset();
			if (bTimeLimitReached)
			{
				OrderedUpdateQueue.Reserve(OrderedUpdateQueue.Num() + Algo::TransformAccumulate(Queues, UE_PROJECTION(GetNum), 0));
				// UpdateStateMachinesGrouped will already have requeued Queues[State], all other queues need to be requeued
				// They can be queued at the end because we'll sort again next time
				for (EGameFeaturePluginState It : TEnumRange<EGameFeaturePluginState>())
				{
					Algo::Transform(Queues[It], OrderedUpdateQueue, [](UGameFeaturePluginStateMachine* StateMachine)
					{
						StateMachine->StateProperties.bQueuedForUpdate = true;
						return StateMachine->StateProperties.Id;
					});
				}
				break;
			}
		}
	}
	else 
	{
		if (UE::GameFeatures::ExecutionOptions.bShuffle)
		{
			Algo::RandomShuffle(OrderedUpdateQueue);
		}
		else if (UE::GameFeatures::ExecutionOptions.bReverse)
		{
			Algo::Reverse(OrderedUpdateQueue);
		}

		// Closer to original execution style, update all deferred state machines and allow them to make as many transitions as they want, and update other state machines immediately
		TArray<UGameFeaturePluginStateMachine*> LocalUpdateQueue;
		LocalUpdateQueue.Reserve(OrderedUpdateQueue.Num());
		for (const FStateMachineId& Id : OrderedUpdateQueue)
		{
			UGameFeaturePluginStateMachine* StateMachine = OwningSubsystem->GameFeaturePluginStateMachines.FindRef(Id);
			if (ensureMsgf(StateMachine, TEXT("State machine %lld wasn't present in subsystem when trying to update it"), Id))
			{
				LocalUpdateQueue.Add(StateMachine);
				StateMachine->StateProperties.bQueuedForUpdate = false;
			}
		}
		OrderedUpdateQueue.Reset();

		UpdateStateMachinesRealtime(StartTime, DeltaTime, LocalUpdateQueue);
	}

	// Return if this function should be called again next frame
	return !OrderedUpdateQueue.IsEmpty() || !DeferredActiveMountsLoads.IsEmpty();
}

bool UE::GameFeatures::FStateMachineExecutor::UpdateStateMachinesRealtime(double StartTime, float DeltaTime, TConstArrayView<UGameFeaturePluginStateMachine*> LocalUpdateQueue)
{
	if (bRealtimeMode)
	{
		for (int32 i=0; i < LocalUpdateQueue.Num(); ++i)
		{
			UGameFeaturePluginStateMachine* StateMachine = LocalUpdateQueue[i];
			OwningSubsystem->UpdateStateMachine(StateMachine, {});

			const double ElapsedTime = FPlatformTime::Seconds() - StartTime;
			if ((ElapsedTime > RealtimeAllottedTime) || ((DeltaTime + ElapsedTime) > RealtimeMaxFrameTime))
			{
				// Put anything we didn't finish back at the head of the queue
				//-1 because we updated the machine at index i
				TConstArrayView<UGameFeaturePluginStateMachine*> Remaining = LocalUpdateQueue.RightChop(i+1);
				OrderedUpdateQueue.InsertZeroed(0, Remaining.Num());
				for (int32 j=0; j < Remaining.Num(); ++j)
				{
					UGameFeaturePluginStateMachine* StateMachineToRequeue = Remaining[j];
					StateMachineToRequeue->StateProperties.bQueuedForUpdate = true;
					OrderedUpdateQueue[j] = StateMachineToRequeue->StateProperties.Id;
				}

				return true;
			}
		}
	}
	else
	{ 
		for (UGameFeaturePluginStateMachine* StateMachine : LocalUpdateQueue)
		{
			OwningSubsystem->UpdateStateMachine(StateMachine, {});
		}
	}
	return false;
}

bool UE::GameFeatures::FStateMachineExecutor::UpdateStateMachinesGrouped(double StartTime, float DeltaTime, EGameFeaturePluginState State, TConstArrayView<UGameFeaturePluginStateMachine*> StateMachines)
{
	switch (State)
	{
#define GFP_STATE_OP(STATE_NAME, TXT) \
	case EGameFeaturePluginState::STATE_NAME: \
		{ \
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("UpdateStateMachinesGrouped<" #STATE_NAME ">"); \
			return UpdateStateMachinesGrouped<EGameFeaturePluginState::STATE_NAME>(StartTime, DeltaTime, StateMachines);\
		} \
		break;
	GAME_FEATURE_PLUGIN_STATE_LIST(GFP_STATE_OP)
#undef GFP_STATE_OP
	}
	return false;
}

template<EGameFeaturePluginState State>
bool UE::GameFeatures::FStateMachineExecutor::UpdateStateMachinesGrouped(double StartTime, float DeltaTime, TConstArrayView<UGameFeaturePluginStateMachine*> StateMachines)
{
	return UpdateStateMachinesRealtime(StartTime, DeltaTime, StateMachines);
}

void UE::GameFeatures::FStateMachineExecutor::FlushDeferred()
{
	TryFlushDeferredActiveMountsLoads();
}

void UE::GameFeatures::FStateMachineExecutor::PushActiveMountsLoad(const FString& MountPointLongPackageName)
{
	if (DeferredActiveMountsLoads.IsEmpty())
	{
		DeferredActiveMountsLoadsStartTime = FPlatformTime::Seconds();
		// Deferred loads are flushed from UpdateStateMachines, which only runs while the subsystem ticks
		OwningSubsystem->EnableTick();
	}
	DeferredActiveMountsLoads.FindOrAdd(MountPointLongPackageName);
}

void UE::GameFeatures::FStateMachineExecutor::PopActiveMountsLoad(const FString& MountPointLongPackageName)
{
	FActiveMountsLoadComplete OnComplete;
	if (DeferredActiveMountsLoads.RemoveAndCopyValue(MountPointLongPackageName, OnComplete))
	{
		OnComplete.Broadcast(true /*bCanceled*/);
	}
	else if (UnclaimedActiveMountsLoads.Remove(MountPointLongPackageName) > 0)
	{
		IAssetRegistry::GetChecked().ActiveMountsUnloadAsync({MountPointLongPackageName});
	}
}

void UE::GameFeatures::FStateMachineExecutor::ActiveMountsLoadAsync(const FString& MountPointLongPackageName, TFunction<void(bool)>&& OnComplete)
{
	UnclaimedActiveMountsLoads.Remove(MountPointLongPackageName);
	if (DeferredActiveMountsLoads.IsEmpty())
	{
		IAssetRegistry::GetChecked().ActiveMountsLoadAsync({MountPointLongPackageName}, MoveTemp(OnComplete));
		return;
	}

	DeferredActiveMountsLoads.FindOrAdd(MountPointLongPackageName).AddLambda(MoveTemp(OnComplete));
}

bool UE::GameFeatures::FStateMachineExecutor::IsAnyStateMachineStillToMountTowardsRegistered() const
{
	for (const UGameFeaturePluginStateMachine* StateMachine : OwningSubsystem->RunningStateMachines)
	{
		const FGameFeaturePluginStateMachineProperties& Properties = StateMachine->StateProperties;
		if (Properties.Destination.MinState < EGameFeaturePluginState::Registered)
		{
			continue;
		}

		switch (Properties.CurrentState)
		{
		case EGameFeaturePluginState::Uninitialized:
		case EGameFeaturePluginState::UnknownStatus:
		case EGameFeaturePluginState::Uninstalled:
		case EGameFeaturePluginState::CheckingStatus:
		case EGameFeaturePluginState::StatusKnown:
		case EGameFeaturePluginState::Installed:
			return true;
		case EGameFeaturePluginState::Mounting:
		{
			// A mounted GFP can stay in Mounting while a post-mount pauser waits on GFPs that may need this load,
			// so only a not yet mounted one keeps the load deferred
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(Properties.PluginName);
			if (!Plugin.IsValid() || !Plugin->IsMounted())
			{
				return true;
			}
			break;
		}
		default:
			// Downloading is left out on purpose, a download can take far longer than the load
			break;
		}
	}
	return false;
}

void UE::GameFeatures::FStateMachineExecutor::TryFlushDeferredActiveMountsLoads()
{
	if (DeferredActiveMountsLoads.IsEmpty())
	{
		return;
	}

	const double DeferredSeconds = FPlatformTime::Seconds() - DeferredActiveMountsLoadsStartTime;
	const bool bHoldExpired = DeferredSeconds >= CVarCoalesceActiveMountsLoadsMaxHoldSeconds.GetValueOnGameThread();
	if (!bHoldExpired && (!OrderedUpdateQueue.IsEmpty() || IsAnyStateMachineStillToMountTowardsRegistered()))
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(GFP_FlushDeferredActiveMountsLoads);
	// Completions can run inline and defer new loads, so take these out first
	TMap<FString, FActiveMountsLoadComplete> Loads;
	Swap(Loads, DeferredActiveMountsLoads);

	TArray<FStringView> MountPointViews;
	MountPointViews.Reserve(Loads.Num());
	for (const TPair<FString, FActiveMountsLoadComplete>& Load : Loads)
	{
		MountPointViews.Add(Load.Key);
	}

	UE_LOGF(LogGameFeatures, Log, "Loading AssetRegistry data for %d mount points in one AR active mounts load, deferred for %.2fs%ls",
		Loads.Num(), DeferredSeconds, bHoldExpired ? TEXT(" (hold expired)") : TEXT(""));

	// One request for all mount points starts a single read, the per-GFP requests below only subscribe to it,
	// so a failed mount point fails only its own GFP
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	AssetRegistry.ActiveMountsLoadAsync(MountPointViews);
	for (TPair<FString, FActiveMountsLoadComplete>& Load : Loads)
	{
		if (Load.Value.IsBound())
		{
			AssetRegistry.ActiveMountsLoadAsync({Load.Key}, [OnComplete = MoveTemp(Load.Value)](bool bCanceled)
				{
					OnComplete.Broadcast(bCanceled);
				});
		}
		else
		{
			UnclaimedActiveMountsLoads.Add(Load.Key);
		}
	}
}

void UE::GameFeatures::FStateMachineExecutor::QueueUpdateStateMachine(FGameFeaturePluginStateMachineProperties& InProperties)
{
	if (!InProperties.bQueuedForUpdate)
	{ 
		ensureMsgf(OwningSubsystem->GameFeaturePluginStateMachines.FindRef(InProperties.Id), 
			TEXT("State machine %lld wasn't present in subsystem when trying to update it"), InProperties.Id);
		OwningSubsystem->EnableTick();
		OrderedUpdateQueue.Add(InProperties.Id);
		InProperties.bQueuedForUpdate = true;
	}
}

void UE::GameFeatures::FStateMachineExecutor::TryUpdateStateMachineImmediate(int64 Id)
{
	UGameFeaturePluginStateMachine* StateMachine = OwningSubsystem->GameFeaturePluginStateMachines.FindRef(Id);
	if (ensureMsgf(StateMachine, TEXT("State machine %lld wasn't present in subsystem when trying to update it immediately"), Id))
	{
		if (StateMachine->StateProperties.bQueuedForUpdate)
		{
			return;
		}
		else if (bPauseImmediateExecution)
		{
			QueueUpdateStateMachine(StateMachine->StateProperties);
		}
		else
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("FStateMachineExecutor Exectuting State Machine Immediately");
			OwningSubsystem->UpdateStateMachine(StateMachine);
		}
	}
}

void UE::GameFeatures::FStateMachineExecutor::TryUpdateStateMachineImmediate(FGameFeaturePluginStateMachineProperties& InProperties)
{
	if (InProperties.bQueuedForUpdate)
	{
		return;
	}
	else if (bPauseImmediateExecution)
	{
		QueueUpdateStateMachine(InProperties);
	}
	else 
	{
		UGameFeaturePluginStateMachine* StateMachine = OwningSubsystem->GameFeaturePluginStateMachines.FindRef(InProperties.Id);
		if (ensureMsgf(StateMachine, TEXT("State machine %lld wasn't present in subsystem when trying to update it immediately"), InProperties.Id))
		{
			OwningSubsystem->UpdateStateMachine(StateMachine);
		}
	}
}

void UGameFeaturesSubsystem::InitStateMachine(
	UGameFeaturePluginStateMachine* This,
	int64 InId,
	FGameFeaturePluginIdentifier InPluginIdentifier,
	const FGameFeatureProtocolOptions& InProtocolOptions) 
{
	LLM_SCOPE_BYTAG(GFP);

	check(GetCurrentState(This) == EGameFeaturePluginState::Uninitialized);
	FString PluginName{InPluginIdentifier.GetPluginName()};

	FGameFeaturePluginRequestUpdateStateMachine UpdateCallback;
	if (!StateMachineExecutor)
	{
		UpdateCallback.BindWeakLambda(this, 
			[this, PluginName, WeakThis=MakeWeakObjectPtr(This)]()
			{
				if (UGameFeaturePluginStateMachine* This = WeakThis.Get())
				{
					UpdateStateMachine(This);
				}
				else
				{
					UE_LOGFMT(LogGameFeatures, Warning, "State machine pointer for {Plugin} became unexpectedly null.", PluginName);
				}
			});
	}

	constexpr EGameFeaturePluginState InitialState  = EGameFeaturePluginState::UnknownStatus;
	This->StateProperties = FGameFeaturePluginStateMachineProperties(
		InId,
		MoveTemp(InPluginIdentifier),
		InitialState,
		StateMachineExecutor.Get(),
		UpdateCallback);

	This->StateProperties.ProtocolOptions = InProtocolOptions;
	This->Executor = StateMachineExecutor.Get();

	if (!UE::GameFeatures::bTransientStateObjects)
	{
		for (std::underlying_type<EGameFeaturePluginState>::type iState = 0; iState < EGameFeaturePluginState::MAX; ++iState)
		{
			This->GetOrCreateState(static_cast<EGameFeaturePluginState>(iState));
		}
	}

	CheckAddBatchingRequestForCurrentState(This);
	This->GetOrCreateState(This->StateProperties.CurrentState).BeginState();
}

bool UGameFeaturesSubsystem::SetDestination(UGameFeaturePluginStateMachine* This, FGameFeaturePluginStateRange InDestination, FGameFeatureStateTransitionComplete OnFeatureStateTransitionComplete, FDelegateHandle* OutCallbackHandle /*= nullptr*/)
{
	LLM_SCOPE_BYTAG(GFP);

	check(IsValidDestinationState(This, InDestination.MinState));
	check(IsValidDestinationState(This, InDestination.MaxState));

	bool bDestinationSet = false;
	bool bDestinationChanged = false;

#if !UE_BUILD_SHIPPING
	ON_SCOPE_EXIT
	{
		if (bDestinationChanged && GetPluginDebugStateEnabled(GetPluginURL(This)))
		{
			PLATFORM_BREAK();
		}
	};
#endif


	if (!InDestination.IsValid())
	{
		// Invalid range
		return false;
	}
	else if (This->StateProperties.CurrentState == EGameFeaturePluginState::Terminal && !InDestination.Contains(EGameFeaturePluginState::Terminal))
	{
		// Can't transition away from terminal state
		return false;
	}

	// Limit destination to allowed maximum. If requested minimum is beyond that we fail, if requested maximum is beyond it we simply clamp.
	if (InDestination.MinState > This->StateProperties.MaximumState)
	{
		UE_LOGFMT(LogGameFeatures, Warning, "Ignoring request to change game feature destination to {DestinationRange} because maximum state is {MaximumState}",
			InDestination, This->StateProperties.MaximumState);
		return false;
	}

	if (InDestination.MaxState > This->StateProperties.MaximumState)
	{
		InDestination.MaxState = This->StateProperties.MaximumState;
		UE_LOGFMT(LogGameFeatures, Log, "Limited state transition for GFP {Name} to maximum state {MaximumState}", GetGameFeatureName(This), This->StateProperties.MaximumState);
	}

	if (!IsRunning(This))
	{
		// Not running so any new range is acceptable

		if (OutCallbackHandle)
		{
			OutCallbackHandle->Reset();
		}

		if (InDestination.Contains(This->StateProperties.CurrentState))
		{
			OnFeatureStateTransitionComplete.ExecuteIfBound(This, MakeValue());
		}
		else
		{
			if (This->StateProperties.CurrentState < InDestination)
			{
				FDelegateHandle CallbackHandle = This->GetOrAddDestinationCallbacks(InDestination.MinState).Add(MoveTemp(OnFeatureStateTransitionComplete));
				if (OutCallbackHandle)
				{
					*OutCallbackHandle = CallbackHandle;
				}
			}
			else if (This->StateProperties.CurrentState > InDestination)
			{
				FDelegateHandle CallbackHandle = This->GetOrAddDestinationCallbacks(InDestination.MaxState).Add(MoveTemp(OnFeatureStateTransitionComplete));
				if (OutCallbackHandle)
				{
					*OutCallbackHandle = CallbackHandle;
				}
			}

			This->StateProperties.Destination = InDestination;
			This->StateProperties.UpdateStateMachineImmediate();
			bDestinationChanged = true;
		}

		bDestinationSet = true;
	}
	else if (TOptional<FGameFeaturePluginStateRange> NewDestination = This->StateProperties.Destination.Intersect(InDestination))
	{
		// The machine is already running so we can only transition to this range if it overlaps with our current range.
		// We can satisfy both ranges in this case.

		if (OutCallbackHandle)
		{
			OutCallbackHandle->Reset();
		}

		if (This->StateProperties.CurrentState < This->StateProperties.Destination)
		{
			This->StateProperties.Destination = *NewDestination;

			if (InDestination.Contains(This->StateProperties.CurrentState))
			{
				// TODO: Consider deferring for executor 
				OnFeatureStateTransitionComplete.ExecuteIfBound(This, MakeValue());
			}
			else
			{
				FDelegateHandle CallbackHandle = This->GetOrAddDestinationCallbacks(InDestination.MinState).Add(MoveTemp(OnFeatureStateTransitionComplete));
				if (OutCallbackHandle)
				{
					*OutCallbackHandle = CallbackHandle;
				}
				bDestinationChanged = true;
			}
		}
		else if(This->StateProperties.CurrentState > This->StateProperties.Destination)
		{
			This->StateProperties.Destination = *NewDestination;

			if (InDestination.Contains(This->StateProperties.CurrentState))
			{
				// TODO: Consider deferring for executor 
				OnFeatureStateTransitionComplete.ExecuteIfBound(This, MakeValue());
			}
			else
			{
				FDelegateHandle CallbackHandle = This->GetOrAddDestinationCallbacks(InDestination.MaxState).Add(MoveTemp(OnFeatureStateTransitionComplete));
				if (OutCallbackHandle)
				{
					*OutCallbackHandle = CallbackHandle;
				}
				bDestinationChanged = true;
			}
		}
		else
		{
			checkf(false, TEXT("IsRunning() returned true but state machine has reached destination!"));
		}

		bDestinationSet = true;
	}
	else
	{
		// The requested state range is completely outside the the current state range so reject the request
	}

	return bDestinationSet;
}

bool UGameFeaturesSubsystem::TryCancel(UGameFeaturePluginStateMachine* This, FGameFeatureStateTransitionCanceled OnFeatureStateTransitionCanceled, FDelegateHandle* OutCallbackHandle /*= nullptr*/) const
{
	if (!IsRunning(This))
	{
		return false;
	}

	LLM_SCOPE_BYTAG(GFP);

	This->StateProperties.bTryCancel = true;
	FDelegateHandle CallbackHandle = This->StateProperties.OnTransitionCanceled.Add(MoveTemp(OnFeatureStateTransitionCanceled));
	if(OutCallbackHandle)
	{
		*OutCallbackHandle = CallbackHandle;
	}

	const EGameFeaturePluginState CurrentState = GetCurrentState(This);
	This->GetOrCreateState(CurrentState).TryCancelState();

	return true;
}

UE::GameFeatures::FResult UGameFeaturesSubsystem::TryUpdatePluginProtocolOptions(UGameFeaturePluginStateMachine* This, const FGameFeatureProtocolOptions& InOptions, bool& bOutDidUpdate) const
{
	bOutDidUpdate = false;

	if (This->StateProperties.ProtocolOptions == InOptions)
	{
		return MakeValue();
	}

	LLM_SCOPE_BYTAG(GFP);

	// A settled machine keeps no state objects, and updating its options transitions nothing, so it gets a temporary one
	const EGameFeaturePluginState CurrentState = GetCurrentState(This);
	TUniquePtr<FGameFeaturePluginState> TemporaryState;
	FGameFeaturePluginState* State = This->FindState(CurrentState);
	if (!State)
	{
		TemporaryState = UE::GameFeatures::CreateStateObject(CurrentState, This->StateProperties);
		State = TemporaryState.Get();
	}

	UE::GameFeatures::FResult Result = State->TryUpdateProtocolOptions(InOptions);
	bOutDidUpdate = Result.HasValue();

	return Result;
}

void UGameFeaturesSubsystem::RemovePendingTransitionCallback(UGameFeaturePluginStateMachine* This, FDelegateHandle InHandle) const
{
	for (int32 Index = 0; Index < This->DestinationCallbacks.Num(); ++Index)
	{
		FDestinationGameFeaturePluginState::FOnDestinationStateReached& Callbacks = This->DestinationCallbacks[Index].Value;
		if (Callbacks.Remove(InHandle))
		{
			if (!Callbacks.IsBound())
			{
				This->DestinationCallbacks.RemoveAtSwap(Index);
			}
			break;
		}
	}
}

void UGameFeaturesSubsystem::RemovePendingTransitionCallback(UGameFeaturePluginStateMachine* This, FDelegateUserObject DelegateObject) const
{
	for (int32 Index = 0; Index < This->DestinationCallbacks.Num(); ++Index)
	{
		FDestinationGameFeaturePluginState::FOnDestinationStateReached& Callbacks = This->DestinationCallbacks[Index].Value;
		if (Callbacks.RemoveAll(DelegateObject))
		{
			if (!Callbacks.IsBound())
			{
				This->DestinationCallbacks.RemoveAtSwap(Index);
			}
			break;
		}
	}
}

void UGameFeaturesSubsystem::RemovePendingCancelCallback(UGameFeaturePluginStateMachine* This, FDelegateHandle InHandle) const
{
	This->StateProperties.OnTransitionCanceled.Remove(InHandle);
}

void UGameFeaturesSubsystem::RemovePendingCancelCallback(UGameFeaturePluginStateMachine* This, FDelegateUserObject DelegateObject) const
{
	This->StateProperties.OnTransitionCanceled.RemoveAll(DelegateObject);
}

const FString& UGameFeaturesSubsystem::GetGameFeatureName(const UGameFeaturePluginStateMachine* This) const
{
	FString PluginFilename;
	if (!This->StateProperties.PluginName.IsEmpty())
	{
		return This->StateProperties.PluginName;
	}
	else
	{
		return This->StateProperties.PluginIdentifier.GetFullPluginURL();
	}
}

const FGameFeaturePluginIdentifier& UGameFeaturesSubsystem::GetPluginIdentifier(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.PluginIdentifier;
}

const FString& UGameFeaturesSubsystem::GetPluginURL(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.PluginIdentifier.GetFullPluginURL();
}

const FGameFeatureProtocolMetadata& UGameFeaturesSubsystem::GetProtocolMetadata(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.ProtocolMetadata;
}

const FGameFeatureProtocolOptions& UGameFeaturesSubsystem::GetProtocolOptions(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.ProtocolOptions;
}

FGameFeatureProtocolOptions UGameFeaturesSubsystem::RecycleProtocolOptions(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.RecycleProtocolOptions();
}

const FString& UGameFeaturesSubsystem::GetPluginName(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.PluginName;
}

bool UGameFeaturesSubsystem::GetPluginFilename(const UGameFeaturePluginStateMachine* This, FString& OutPluginFilename) const
{
	OutPluginFilename = This->StateProperties.PluginInstalledFilename;
	return !OutPluginFilename.IsEmpty();
}

EGameFeaturePluginState UGameFeaturesSubsystem::GetCurrentState(const UGameFeaturePluginStateMachine* This) const
{
	return GetCurrentStateInfo(This).State;
}

FGameFeaturePluginStateRange UGameFeaturesSubsystem::GetDestination(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.Destination;
}

FGameFeaturePluginStateInfo UGameFeaturesSubsystem::GetCurrentStateInfo(const UGameFeaturePluginStateMachine* This) const
{
	return FGameFeaturePluginStateInfo{ This->StateProperties.CurrentState, This->StateProperties.StateProgress };
}

bool UGameFeaturesSubsystem::IsRunning(const UGameFeaturePluginStateMachine* This) const
{
	return !This->StateProperties.Destination.Contains(This->StateProperties.CurrentState);
}

bool UGameFeaturesSubsystem::IsStatusKnown(const UGameFeaturePluginStateMachine* This) const
{
	return GetCurrentState(This) == EGameFeaturePluginState::ErrorUnavailable || 
		   GetCurrentState(This) == EGameFeaturePluginState::Uninstalling || 
		   GetCurrentState(This) == EGameFeaturePluginState::ErrorUninstalling ||
		   GetCurrentState(This) >= EGameFeaturePluginState::StatusKnown;
}

bool UGameFeaturesSubsystem::IsAvailable(const UGameFeaturePluginStateMachine* This) const
{
	ensure(IsStatusKnown(This));
	return GetCurrentState(This) >= EGameFeaturePluginState::StatusKnown;
}

bool UGameFeaturesSubsystem::IsInErrorState(const UGameFeaturePluginStateMachine* This) const
{
	return IsValidErrorState(This, GetCurrentState(This));
}

bool UGameFeaturesSubsystem::AllowAsyncLoading(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.AllowAsyncLoading();
}

bool UGameFeaturesSubsystem::HasAssetStreamingDependencies(const UGameFeaturePluginStateMachine* This) const
{
	ensure(IsStatusKnown(This));
	if (This->StateProperties.ProtocolMetadata.HasSubtype<FInstallBundlePluginProtocolMetaData>())
	{
		const FInstallBundlePluginProtocolMetaData& ProtocolData = This->StateProperties.ProtocolMetadata.GetSubtype<FInstallBundlePluginProtocolMetaData>();
		return !ProtocolData.InstallBundlesWithAssetDependencies.IsEmpty();
	}
	return false;
}

void UGameFeaturesSubsystem::SetWasLoadedAsBuiltIn(UGameFeaturePluginStateMachine* This)
{
	This->StateProperties.bWasLoadedAsBuiltInGameFeaturePlugin = true;
}

bool UGameFeaturesSubsystem::WasLoadedAsBuiltIn(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties.bWasLoadedAsBuiltInGameFeaturePlugin;
}

UGameFeatureData* UGameFeaturesSubsystem::GetGameFeatureDataForActivePlugin(UGameFeaturePluginStateMachine* This) const
{
	if (GetCurrentState(This) == EGameFeaturePluginState::Active)
	{
		return This->StateProperties.GameFeatureData;
	}

	return nullptr;
}

const UGameFeatureData* UGameFeaturesSubsystem::GetGameFeatureDataForActivePlugin(const UGameFeaturePluginStateMachine* This) const
{
	if (GetCurrentState(This) == EGameFeaturePluginState::Active)
	{
		return This->StateProperties.GameFeatureData;
	}

	return nullptr;
}

UGameFeatureData* UGameFeaturesSubsystem::GetGameFeatureDataForRegisteredPlugin(UGameFeaturePluginStateMachine* This, bool bCheckForRegistering /*= false*/) const
{
	const EGameFeaturePluginState CurrentState = GetCurrentState(This);

	if (CurrentState >= EGameFeaturePluginState::Registered || (bCheckForRegistering && (CurrentState == EGameFeaturePluginState::Registering)))
	{
		return This->StateProperties.GameFeatureData;
	}

	return nullptr;
}

const UGameFeatureData* UGameFeaturesSubsystem::GetGameFeatureDataForRegisteredPlugin(const UGameFeaturePluginStateMachine* This, bool bCheckForRegistering /*= false*/) const
{
	const EGameFeaturePluginState CurrentState = GetCurrentState(This);

	if (CurrentState >= EGameFeaturePluginState::Registered || (bCheckForRegistering && (CurrentState == EGameFeaturePluginState::Registering)))
	{
		return This->StateProperties.GameFeatureData;
	}

	return nullptr;
}

const FGameFeaturePluginStateMachineProperties& UGameFeaturesSubsystem::GetProperties(const UGameFeaturePluginStateMachine* This) const
{
	return This->StateProperties;
}

bool UGameFeaturesSubsystem::IsErrorStateUnrecoverable(const UGameFeaturePluginStateMachine* This) const
{
	return This->bIsInUnrecoverableError;
}

void UGameFeaturesSubsystem::SetUnrecoverableError(UGameFeaturePluginStateMachine* This) const
{
	This->bIsInUnrecoverableError = true;
}

bool UGameFeaturesSubsystem::IsValidTransitionState(const UGameFeaturePluginStateMachine* This, EGameFeaturePluginState InState) const
{
	check(InState != EGameFeaturePluginState::MAX);
	return UE::GameFeatures::GetStateType(InState) == EGameFeaturePluginStateType::Transition;
}

bool UGameFeaturesSubsystem::IsValidDestinationState(const UGameFeaturePluginStateMachine* This, EGameFeaturePluginState InDestinationState) const
{
	check(InDestinationState != EGameFeaturePluginState::MAX);
	return UE::GameFeatures::GetStateType(InDestinationState) == EGameFeaturePluginStateType::Destination;
}

bool UGameFeaturesSubsystem::IsValidErrorState(const UGameFeaturePluginStateMachine* This, EGameFeaturePluginState InDestinationState) const
{
	check(InDestinationState != EGameFeaturePluginState::MAX);
	return UE::GameFeatures::GetStateType(InDestinationState) == EGameFeaturePluginStateType::Error;
}

UE_TRACE_EVENT_BEGIN(Cpu, GFP_UpdateStateMachine, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, PluginName)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(Cpu, GFP_UpdateStateMachine_BeginState, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, State)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(Cpu, GFP_UpdateStateMachine_UpdateState, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, State)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(Cpu, GFP_UpdateStateMachine_EndState, NoSync)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, State)
UE_TRACE_EVENT_END()

void UGameFeaturesSubsystem::UpdateStateMachine(UGameFeaturePluginStateMachine* This, TOptional<int32> InMaxTransitions) 
{
	LLM_SCOPE_BYTAG(GFP);

	const EGameFeaturePluginState InitialState = GetCurrentState(This);
	EGameFeaturePluginState CurrentState = InitialState;
	if (This->bInUpdateStateMachine)
	{
		UE_LOGF(LogGameFeatures, Verbose, "Game feature state machine skipping update for %ls in ::UpdateStateMachine. Current State: %ls", *GetGameFeatureName(This), *UE::GameFeatures::ToString(CurrentState));
		return;
	}

	UE_TRACE_LOG_SCOPED_T(Cpu, GFP_UpdateStateMachine, CpuChannel)
		<< GFP_UpdateStateMachine.PluginName(*GetGameFeatureName(This));

	TOptional<TGuardValue<bool>> ScopeGuard(InPlace, This->bInUpdateStateMachine, true);
	
	using StateIt = std::underlying_type<EGameFeaturePluginState>::type;

	auto DoCallbacks = [This](const UE::GameFeatures::FResult& Result, StateIt Begin, StateIt End)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(GFP_UpdateStateMachine_DoCallbacks);

		for (StateIt iState = Begin; iState < End && !This->DestinationCallbacks.IsEmpty(); ++iState)
		{
			// Use a local callback on the stack. If SetDestination() is called from the callback then we don't want to stomp the callback
			// for the new state transition request.
			// Callback from terminal state could also trigger a GC that would destroy the state machine
			UE::GameFeatures::FBroadcastingOnDestinationStateReached LocalOnDestinationStateReached(This->TakeDestinationCallbacks(static_cast<EGameFeaturePluginState>(iState)));
			LocalOnDestinationStateReached.CallbackDelegate.Broadcast(This, Result);
		}
	};

	auto DoCallback = [&DoCallbacks](const UE::GameFeatures::FResult& Result, StateIt InState)
	{
		DoCallbacks(Result, InState, InState + 1);
	};

	RegisterAsTransitioningStateMachine(This);

	bool bKeepProcessing = false;
	int32 NumTransitions = 0;
	const int32 MaxTransitions = InMaxTransitions.Get(10000);
	do
	{
		bKeepProcessing = false;

		FGameFeaturePluginStateStatus StateStatus;
		{
			const FGameFeaturePluginStateMachineProperties& Props = This->StateProperties;
			FName LoaderName = Props.GameFeatureData ? Props.GameFeatureData->GetPackage()->GetFName() : FName(Props.PluginName);
			UE_TRACK_REFERENCING_PACKAGE_SCOPED(LoaderName, UE::GameFeatures::GetStateName(CurrentState));

			UE_TRACE_LOG_SCOPED_T(Cpu, GFP_UpdateStateMachine_UpdateState, CpuChannel)
				<< GFP_UpdateStateMachine_UpdateState.State(*UE::GameFeatures::ToString(CurrentState));
			This->GetOrCreateState(CurrentState).UpdateState(StateStatus);
		}

		if (StateStatus.TransitionToState == CurrentState)
		{
			UE_LOGF(LogGameFeatures, Fatal, "Game feature state %ls transitioning to itself. GameFeature: %ls", *UE::GameFeatures::ToString(CurrentState), *GetGameFeatureName(This));
		}

		if (StateStatus.TransitionToState != EGameFeaturePluginState::Uninitialized)
		{
			UE_LOGF(LogGameFeatures, Verbose, "Game feature '%ls' transitioning state (%ls -> %ls)", *GetGameFeatureName(This), *UE::GameFeatures::ToString(CurrentState), *UE::GameFeatures::ToString(StateStatus.TransitionToState));
			{
				UE_TRACE_LOG_SCOPED_T(Cpu, GFP_UpdateStateMachine_EndState, CpuChannel)
					<< GFP_UpdateStateMachine_EndState.State(*UE::GameFeatures::ToString(CurrentState));
				This->GetOrCreateState(CurrentState).EndState();
				CheckAndCancelBatchingRequestForCurrentState(This);
			}
			This->StateProperties.CurrentState = StateStatus.TransitionToState;
			This->StateProperties.StateProgress = 0.0f;
			CurrentState = StateStatus.TransitionToState;
			check(CurrentState != EGameFeaturePluginState::MAX);

			const FGameFeaturePluginStateMachineProperties& Props = This->StateProperties;
			FName LoaderName = Props.GameFeatureData ? Props.GameFeatureData->GetPackage()->GetFName() : FName(Props.PluginName);
			UE_TRACK_REFERENCING_PACKAGE_SCOPED(LoaderName, UE::GameFeatures::GetStateName(CurrentState));

			{
				UE_TRACE_LOG_SCOPED_T(Cpu, GFP_UpdateStateMachine_BeginState, CpuChannel)
					<< GFP_UpdateStateMachine_BeginState.State(*UE::GameFeatures::ToString(CurrentState));
				CheckAddBatchingRequestForCurrentState(This);
				This->GetOrCreateState(CurrentState).BeginState();
			}

			if (CurrentState == EGameFeaturePluginState::Terminal)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(GFP_UpdateStateMachine_BeginTerm);

				// Remove from gamefeature subsystem before calling back in case this GFP is reloaded on callback,
				// but make sure we don't get destroyed from a GC during a callback
				BeginTermination(This);
			}

			if (This->StateProperties.bTryCancel && !IsValidTransitionState(This, CurrentState))
			{
				This->StateProperties.Destination = FGameFeaturePluginStateRange(CurrentState);

				This->StateProperties.bTryCancel = false;
				bKeepProcessing = false;

				// Make sure This->bInUpdateStateMachine is not set while processing callbacks if we are at our destination
				ScopeGuard.Reset();

				// For all callbacks, return the CanceledResult
				DoCallbacks(UE::GameFeatures::CanceledResult, 0, EGameFeaturePluginState::MAX);

				// Must be called after transtition callbacks, UGameFeaturesSubsystem::ChangeGameFeatureTargetStateComplete may remove the this machine from the subsystem
				UE::GameFeatures::FBroadcastingOnTransitionCanceled LocalOnTransitionCanceled(MoveTemp(This->StateProperties.OnTransitionCanceled));
				This->StateProperties.OnTransitionCanceled.Clear();
				LocalOnTransitionCanceled.CallbackDelegate.Broadcast(This);
			}
			else if (const bool bError = !StateStatus.TransitionResult.HasValue(); bError)
			{
				check(IsValidErrorState(This, CurrentState));
				This->StateProperties.Destination = FGameFeaturePluginStateRange(CurrentState);

				bKeepProcessing = false;
				
				// Make sure This->bInUpdateStateMachine is not set while processing callbacks if we are at our destination
				ScopeGuard.Reset();

				// In case of an error, callback all possible callbacks
				DoCallbacks(StateStatus.TransitionResult, 0, EGameFeaturePluginState::MAX);
			}
			else
			{
				bKeepProcessing = IsValidTransitionState(This, CurrentState) || !This->StateProperties.Destination.Contains(CurrentState);
				if (!bKeepProcessing)
				{
					// Make sure This->bInUpdateStateMachine is not set while processing callbacks if we are at our destination
					ScopeGuard.Reset();
				}

				DoCallback(StateStatus.TransitionResult, CurrentState);
			}

			if (!bKeepProcessing)
			{
				UnregisterAsTransitioningStateMachine(This);
			}

			if (CurrentState == EGameFeaturePluginState::Terminal)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(GFP_UpdateStateMachine_FinishTerm);

				UnregisterAsTransitioningStateMachine(This);

				check(bKeepProcessing == false);
				// Now that callbacks are done this machine can be cleaned up
				FinishTermination(This);
				This->MarkAsGarbage();
			}
		}
		else if(!IsRunning(This))
		{
			UnregisterAsTransitioningStateMachine(This);
		}

		// Log our final state if we've finished transitioning
		if (!bKeepProcessing && InitialState != CurrentState)
		{
			if (!StateStatus.TransitionResult.HasValue())
			{
				constexpr static const ANSICHAR ErrLogFmt[] = "Game feature '%ls' transition failed. Ending state: %ls [%ls, %ls]. Result: %ls";
				if (StateStatus.bSuppressErrorLog)
				{
					UE_LOGF(LogGameFeatures, Display, ErrLogFmt,
						*GetGameFeatureName(This),
						*UE::GameFeatures::ToString(CurrentState),
						*UE::GameFeatures::ToString(This->StateProperties.Destination.MinState),
						*UE::GameFeatures::ToString(This->StateProperties.Destination.MaxState),
						*UE::GameFeatures::ToString(StateStatus.TransitionResult));
				}
				else
				{
					UE_LOGF(LogGameFeatures, Error, ErrLogFmt,
						*GetGameFeatureName(This),
						*UE::GameFeatures::ToString(CurrentState),
						*UE::GameFeatures::ToString(This->StateProperties.Destination.MinState),
						*UE::GameFeatures::ToString(This->StateProperties.Destination.MaxState),
						*UE::GameFeatures::ToString(StateStatus.TransitionResult));
				}
			}
			else if (This->StateProperties.Destination.Contains(CurrentState))
			{
				UE_LOGF(LogGameFeatures, Display, "Game feature '%ls' transitioned successfully. Ending state: %ls [%ls, %ls]",
					*GetGameFeatureName(This),
					*UE::GameFeatures::ToString(CurrentState),
					*UE::GameFeatures::ToString(This->StateProperties.Destination.MinState),
					*UE::GameFeatures::ToString(This->StateProperties.Destination.MaxState));
			}
		}

		if (++NumTransitions >= MaxTransitions)
		{
			UE_CLOGF(!InMaxTransitions.IsSet(), LogGameFeatures, Fatal, "Infinite loop in game feature state machine transitions. Current state %ls. GameFeature: %ls", *UE::GameFeatures::ToString(CurrentState), *GetGameFeatureName(This));
			// If we aren't attempting to do all transitions at once, make sure we queue up another UpdateStateMachine if there was still work to do
			// (e.g. we just transitioned to a new state which wants UpdateState to be called for the first time)
			if (bKeepProcessing)
			{
				This->StateProperties.UpdateStateMachineDeferred(0.0f);
			}
			break;
		}
	} while (bKeepProcessing);

	// Callbacks may have moved the machine on, so read the state again. A destination range can include transition states, and a machine
	// waiting on async work in one stops updating inside its destination, so only a destination or error state means it settled.
	// A terminated machine drops all its states anyway.
	const EGameFeaturePluginState SettledState = This->StateProperties.CurrentState;
	if (UE::GameFeatures::bTransientStateObjects && !IsRunning(This) && !IsValidTransitionState(This, SettledState) && SettledState != EGameFeaturePluginState::Terminal)
	{
		This->AllStates = {};
	}
}

void UGameFeaturesSubsystem::RegisterAsTransitioningStateMachine(UGameFeaturePluginStateMachine* This) 
{
	if (This->bRegisteredAsTransitioningGFPSM)
	{
		return;
	}

	RegisterRunningStateMachine(This);
	This->bRegisteredAsTransitioningGFPSM = true;
}

void UGameFeaturesSubsystem::UnregisterAsTransitioningStateMachine(UGameFeaturePluginStateMachine* This) 
{
	if (!This->bRegisteredAsTransitioningGFPSM)
	{
		return;
	}

	UnregisterRunningStateMachine(This);
	This->bRegisteredAsTransitioningGFPSM = false;
}

void UGameFeaturesSubsystem::CheckAddBatchingRequestForCurrentState(UGameFeaturePluginStateMachine* This) 
{
	check(!This->StateProperties.BatchProcessingHandle.IsValid());

	const bool bCanBatchProcess =
		UE::GameFeatures::BatchProcessingHelperFunctors[This->StateProperties.CurrentState].ImplementsBatchProcess() &&
		This->StateProperties.CanBatchProcess() &&
		This->GetOrCreateState(This->StateProperties.CurrentState).CanBatchProcess();
	
	if (bCanBatchProcess)
	{
		UE_LOGF(LogGameFeatures, Verbose, "Game feature '%ls' awaiting batch processing of state (%ls)", *GetGameFeatureName(This), *UE::GameFeatures::ToString(This->StateProperties.CurrentState));
		This->StateProperties.BatchProcessingHandle = AddBatchingRequest(
			This->StateProperties.CurrentState,
			This->StateProperties.OnRequestUpdateStateMachine);
	}
}

void UGameFeaturesSubsystem::CheckAndCancelBatchingRequestForCurrentState(UGameFeaturePluginStateMachine* This) 
{
	// Reset batch processing state.
	This->StateProperties.bWasBatchProcessed = false;

	// If we are currently awaiting batch processing, cancel and update the state machine.
	if (This->StateProperties.IsWaitingForBatchProcessing())
	{
		UE_LOGF(LogGameFeatures, Verbose, "Game feature '%ls' cancelled batch processing of state (%ls)", *GetGameFeatureName(This), *UE::GameFeatures::ToString(This->StateProperties.CurrentState));
		CancelBatchingRequest(
			This->StateProperties.CurrentState,
			This->StateProperties.BatchProcessingHandle);

		This->StateProperties.BatchProcessingHandle.Reset();
		UpdateStateMachine(This);
	}
}

/* static */ void UGameFeaturesSubsystem::BatchProcess(EGameFeaturePluginState State, TConstArrayView<UGameFeaturePluginStateMachine*> GFPSMs)
{
	UE::GameFeatures::BatchProcessingHelperFunctors[State].BatchProcess(GFPSMs);
	for (UGameFeaturePluginStateMachine* GFPSM : GFPSMs)
	{
		GFPSM->StateProperties.BatchProcessingHandle.Reset();
		GFPSM->StateProperties.bWasBatchProcessed = true;
	}
}

void UGameFeaturesSubsystem::ExcludeFromBatchProcessing(UGameFeaturePluginStateMachine* This) 
{
	// Ensure protocol options are updated to reflect the exclusion of this state machine from batch processing.
	if (This->StateProperties.ProtocolOptions.bBatchProcess)
	{
		UE_LOGF(LogGameFeatures, Verbose, "Game feature '%ls' excluded from batch processing", *GetGameFeatureName(This));

		FGameFeatureProtocolOptions NewOptions = This->StateProperties.ProtocolOptions;
		NewOptions.bBatchProcess = false;

		bool bOutDidUpdate = false;
		TryUpdatePluginProtocolOptions(This, NewOptions, bOutDidUpdate);
		check(bOutDidUpdate);
		CheckAndCancelBatchingRequestForCurrentState(This);
	}	
}

void UGameFeaturesSubsystem::TryUpdateStateMachineImmediate(int64 Id)
{
	if (StateMachineExecutor)
	{
		StateMachineExecutor->TryUpdateStateMachineImmediate(Id);
	}
	else if (UGameFeaturePluginStateMachine* StateMachine = GameFeaturePluginStateMachines.FindRef(Id))
	{
		UpdateStateMachine(StateMachine);
	}
}

FGameFeaturePluginStateMachineProperties::FGameFeaturePluginStateMachineProperties(
	int64 InId,
	FGameFeaturePluginIdentifier InPluginIdentifier,
	EGameFeaturePluginState InitialState,
	UE::GameFeatures::FStateMachineExecutor* InExecutor,
	const FGameFeaturePluginRequestUpdateStateMachine& RequestUpdateStateMachineDelegate)
	: Id(InId)
	, CurrentState(InitialState)
	, PluginIdentifier(MoveTemp(InPluginIdentifier))
	, Destination(FGameFeaturePluginStateRange(InitialState))
	, OnRequestUpdateStateMachine(RequestUpdateStateMachineDelegate)
	, Executor(InExecutor)
{
}

void FGameFeaturePluginStateMachineProperties::UpdateStateMachineImmediate() 
{
	if (Executor)
	{
		Executor->TryUpdateStateMachineImmediate(*this);
	}
	else
	{
		OnRequestUpdateStateMachine.ExecuteIfBound();
	}
}

bool FGameFeaturePluginStateMachineProperties::UpdateStateMachineDeferred(float Delay) 
{
	if (Executor)
	{
		Executor->QueueUpdateStateMachine(*this);
		return true;
	}
	return false;
}

EGameFeaturePluginProtocol FGameFeaturePluginStateMachineProperties::GetPluginProtocol() const
{
	return PluginIdentifier.GetPluginProtocol();
}

FString FInstallBundlePluginProtocolMetaData::ToString() const
{
	FString ReturnedString;

	//Always encode InstallBundles
	ReturnedString = FString(UE::GameFeatures::PluginURLStructureInfo::OptionSeperator) +
		LexToString(EGameFeatureURLOptions::Bundles) + UE::GameFeatures::PluginURLStructureInfo::OptionAssignOperator;

	FNameBuilder NameBuilder;
	const FString BundlesList = FString::JoinBy(InstallBundles, UE::GameFeatures::PluginURLStructureInfo::OptionListSeperator,
	[&NameBuilder](const FName& BundleName)
	{
		BundleName.ToString(NameBuilder);
		return FStringView(NameBuilder);
	});
	ReturnedString.Append(BundlesList);

	// Only the generic version of CountBits is constexpr...
	static_assert(FGenericPlatformMath::CountBits64(static_cast<uint64>(EGameFeatureURLOptions::All)) == 1, "Update this function to handle the newly added EGameFeatureInstallBundleProtocolOptions value!");

	return ReturnedString;
}

TValueOrError<FInstallBundlePluginProtocolMetaData, FString> FInstallBundlePluginProtocolMetaData::FromString(FStringView URLOptionsString)
{
	TArray<FName> InstallBundles;

	bool bParseSuccess = UGameFeaturesSubsystem::ParsePluginURLOptions(URLOptionsString, EGameFeatureURLOptions::Bundles,
	[&InstallBundles](EGameFeatureURLOptions Option, FStringView OptionName, FStringView OptionValue)
	{
		check(Option == EGameFeatureURLOptions::Bundles);
		InstallBundles.Emplace(OptionValue);
	});

	//We require to have InstallBundle names for this URL parse to be correct
	if (!bParseSuccess || InstallBundles.Num() == 0)
	{
		bParseSuccess = false;
		UE_LOGF(LogGameFeatures, Error, "Error parsing InstallBundle protocol options URL %.*ls", URLOptionsString.Len(), URLOptionsString.GetData());
		return MakeError(TEXTVIEW("Bad_PluginURL"));
	}

	FInstallBundlePluginProtocolMetaData Ret;
	Ret.InstallBundles = MoveTemp(InstallBundles);

	return MakeValue<FInstallBundlePluginProtocolMetaData>(MoveTemp(Ret));
}

TValueOrError<void, FString> FGameFeaturePluginStateMachineProperties::ParseURL()
{
	const FStringView BadUrlError = TEXTVIEW("Bad_PluginURL");

	if (!ensureMsgf(!PluginIdentifier.IdentifyingURLSubset.IsEmpty(), TEXT("Unexpected empty IdentifyingURLSubset while parsing URL!")))
	{
		return MakeError(BadUrlError);
	}

	FStringView PluginPathFromURL;
	FStringView URLOptions;
	if (!UGameFeaturesSubsystem::ParsePluginURL(PluginIdentifier.GetFullPluginURL(), nullptr, &PluginPathFromURL, &URLOptions))
	{
		return MakeError(BadUrlError);
	}

	PluginInstalledFilename = PluginPathFromURL;
	PluginName = FPaths::GetBaseFilename(PluginInstalledFilename);

	if (PluginInstalledFilename.IsEmpty() || !PluginInstalledFilename.EndsWith(TEXT(".uplugin")))
	{
		ensureMsgf(false, TEXT("PluginInstalledFilename must have a uplugin extension. PluginInstalledFilename: %s"), *PluginInstalledFilename);
		return MakeError(BadUrlError);
	}

	//Do additional parsing of our Metadata from the options on our remaining URL
	if (GetPluginProtocol() == EGameFeaturePluginProtocol::InstallBundle)
	{
		TValueOrError<FInstallBundlePluginProtocolMetaData, FString> MaybeMetaData = FInstallBundlePluginProtocolMetaData::FromString(URLOptions);
		if (MaybeMetaData.HasError())
		{
			ensureMsgf(false, TEXT("Failure to parse URL %s into a valid FInstallBundlePluginProtocolMetaData"), *PluginIdentifier.GetFullPluginURL());
			return MakeError(MaybeMetaData.StealError());
		}

		FInstallBundlePluginProtocolMetaData& MetaData = *ProtocolMetadata.SetSubtype<FInstallBundlePluginProtocolMetaData>();
		MetaData = MaybeMetaData.StealValue();

		// Add default protocol options if they are not set yet
		if (!ProtocolOptions.HasSubtype<FInstallBundlePluginProtocolOptions>())
		{
			if (ProtocolOptions.HasSubtype<FNull>())
			{
				ProtocolOptions.SetSubtype<FInstallBundlePluginProtocolOptions>();
			}
			else
			{
				ensureMsgf(false, TEXT("Protocol options type is incorrect for URL %s"), *PluginIdentifier.GetFullPluginURL());
				return MakeError(BadUrlError);
			}
		}
	}
	else
	{
		// No protocol options for other (file) protocols right now
		if (!ProtocolOptions.HasSubtype<FNull>())
		{
			ensureMsgf(false, TEXT("Protocol options type is incorrect for URL %s"), *PluginIdentifier.GetFullPluginURL());
			return MakeError(BadUrlError);
		}
	}

	static_assert(static_cast<uint8>(EGameFeaturePluginProtocol::Count) == 3, "Update FGameFeaturePluginStateMachineProperties::ParseURL to handle any new Metadata parsing required for new EGameFeaturePluginProtocol. If no metadata is required just increment this counter.");

	return MakeValue();
}

UE::GameFeatures::FResult FGameFeaturePluginStateMachineProperties::ValidateProtocolOptionsUpdate(const FGameFeatureProtocolOptions& NewProtocolOptions) const
{
	if (GetPluginProtocol() == EGameFeaturePluginProtocol::InstallBundle)
	{
		const FStringView ShortUrl = PluginIdentifier.GetIdentifyingString();

		//Should never change our PluginProtocol
		if (!ensureAlwaysMsgf(NewProtocolOptions.HasSubtype<FInstallBundlePluginProtocolOptions>()
								,TEXT("Error with InstallBundle protocol FGameFeaturePluginStateMachineProperties having an invalid ProtocolOptions. URL: %.*s")
								,ShortUrl.Len(), ShortUrl.GetData()))
		{
			return MakeError(UE::GameFeatures::StateMachineErrorNamespace + TEXT("ProtocolOptions.Invalid_Protocol"));
		}

		if (ProtocolOptions.HasSubtype<FInstallBundlePluginProtocolOptions>())
		{
			const FInstallBundlePluginProtocolOptions& OldOptions = ProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();
			const FInstallBundlePluginProtocolOptions& NewOptions = NewProtocolOptions.GetSubtype<FInstallBundlePluginProtocolOptions>();

			if (!ensureMsgf(OldOptions.bAllowIniLoading == NewOptions.bAllowIniLoading, TEXT("Unexpected change to AllowIniLoading when updating ProtocolOptions. URL: %.*s "), ShortUrl.Len(), ShortUrl.GetData()))
			{
				return MakeError(UE::GameFeatures::StateMachineErrorNamespace + TEXT("ProtocolOptions.Invalid_Update"));
			}
		}

		return MakeValue();
	}
	else if (GetPluginProtocol() == EGameFeaturePluginProtocol::File)
	{
		return MakeValue();
	}

	if (NewProtocolOptions.HasSubtype<FNull>())
	{
		return MakeValue();
	}

	return MakeError(UE::GameFeatures::StateMachineErrorNamespace + TEXT("ProtocolOptions.Unknown_Protocol"));
}

FGameFeatureProtocolOptions FGameFeaturePluginStateMachineProperties::RecycleProtocolOptions() const
{
	FGameFeatureProtocolOptions Result = ProtocolOptions;
	if (Result.HasSubtype<FInstallBundlePluginProtocolOptions>())
	{
		// Don't allow unexpected uninstalls, otherwise respect any flags previously set by the game
		Result.GetSubtype<FInstallBundlePluginProtocolOptions>().bUninstallBeforeTerminate = false;
	}
	return Result;
}

bool FGameFeaturePluginStateMachineProperties::AllowAsyncLoading() const
{
	// Ticking is required for async loading
	// The local bForceSyncLoading should take precedence over UE::GameFeatures::CVarForceAsyncLoad
	return
		!ProtocolOptions.bForceSyncLoading &&
		UGameFeaturesSubsystem::Get().GetPolicy().AllowAsyncLoad(PluginIdentifier.GetFullPluginURL());
}

bool FGameFeaturePluginStateMachineProperties::CanBatchProcess() const
{
	return ProtocolOptions.bBatchProcess && !UE::GameFeatures::bUseNewExecutor && UE::GameFeatures::CVarEnableBatchProcessing.GetValueOnGameThread();
}

bool FGameFeaturePluginStateMachineProperties::IsWaitingForBatchProcessing() const
{
	return BatchProcessingHandle.IsValid();
}

bool FGameFeaturePluginStateMachineProperties::WasBatchProcessed() const
{
	return bWasBatchProcessed;
}

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::GameFeatures::Testing
{
	void SetZeroFillStateObjects(bool bZeroFill)
	{
		bZeroFillStateObjects = bZeroFill;
	}

	bool ForEachStateObject(const FString& PluginName, TFunctionRef<void(EGameFeaturePluginState State, TConstArrayView<uint8> StateBytes)> Callback)
	{
		for (TObjectIterator<UGameFeaturePluginStateMachine> It; It; ++It)
		{
			const UGameFeaturePluginStateMachine* Machine = *It;
			if (Machine->HasAnyFlags(RF_ClassDefaultObject) || !IsValid(Machine) || Machine->StateProperties.PluginName != PluginName)
			{
				continue;
			}

			for (std::underlying_type<EGameFeaturePluginState>::type iState = 0; iState < EGameFeaturePluginState::MAX; ++iState)
			{
				const EGameFeaturePluginState State = static_cast<EGameFeaturePluginState>(iState);
				if (FGameFeaturePluginState* StateObject = Machine->FindState(State))
				{
					// The base holds the object's identity and its machine, which differ between any two objects
					const SIZE_T StateSize = StateObjectSizes[iState];
					const SIZE_T BaseSize = sizeof(FGameFeaturePluginState);
					const uint8* StateBytes = reinterpret_cast<const uint8*>(StateObject) + BaseSize;
					Callback(State, StateSize > BaseSize ? TConstArrayView<uint8>(StateBytes, static_cast<int32>(StateSize - BaseSize)) : TConstArrayView<uint8>());
				}
			}
			return true;
		}
		return false;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS

#undef LOCTEXT_NAMESPACE
