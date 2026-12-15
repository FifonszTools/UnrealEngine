// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Utf8String.h"
#include "Interfaces/IPluginManager.h"
#include "IVerseNativeModule.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "SolBuildDiagnostic.h"
#include "VerseVM/VVMPersistence.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Containers/Set.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/SourceProject/SourceProject.h"
#include "VerseAssetReflection.h"
#include "VerseProjectTypes.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "VerseVM/VVMRuntimeError.h"
#include <initializer_list>

class ISolarisLeaderboards;
class ISolIdeDataSource;
class ISolIdeSourceProject;
class ISolarisIde;
class ISolarisRuntime;
class IVersaTilesIde;
class IVplHost;
class SDockTab;
class SWidget;
class SWindow;
class UVerseAssetsConfig;
class UVerseClass;
struct FAssetData;
struct FAssetEntry;
struct FFrame;
struct FSolBuildResults;
struct FSolIdeConfig;
struct FVisualVerseBuildDelegates;
struct FVniPackageDesc;
struct ISolarisIdeDiagnostics;

struct FVniTypeDesc;

namespace Verse
{
struct FDiagnostic;
namespace Marketplace
{
struct FEntitlement;
}
}
using FSolDiagnostic = Verse::FDiagnostic;

namespace uLang
{
class CHeapRawAllocator;
enum class EVersaTilesIdeLayout : uint32;
template <class AllocatorType, typename... AllocatorArgsType>
class TUTF8StringBuilder;
using CUTF8StringBuilder = uLang::TUTF8StringBuilder<CHeapRawAllocator>;
class CSourcePackage;
}	 // namespace uLang

namespace Verse
{
	/// The name of the tag in a XML crash report that is used by `CrashReportClient`.
	static const TCHAR* const GenericCrashContextVerseRuntimeErrorCodeTag = TEXT("VerseRuntimeErrorCode");
	static const TCHAR* const GenericCrashContextProjectIdTag = TEXT("VkProjectId");
	static const TCHAR* const GenericCrashContextLinkCodeTag = TEXT("LinkId");
	static const TCHAR* const GenericCrashContextLinkCodeVersionTag = TEXT("LinkIdVersion");
	static const TCHAR* const GenericCrashContextModulesTag = TEXT("VkModules");
	static const TCHAR* const GenericCrashContextIsFromLiveBuildTag = TEXT("IsFromLiveBuild");
}

DECLARE_DELEGATE_RetVal(bool, FOnIsExperimentalAllowed);
DECLARE_DELEGATE_RetVal_OneParam(TOptional<TArray<TSharedRef<IPlugin>>>, FOnRequestPluginOverriddenDependencies, const TSharedRef<IPlugin>);
DECLARE_DELEGATE_TwoParams(FOnPluginOverriddenDependenciesUpdated, const TSharedRef<IPlugin>, const TOptional<TArray<TSharedRef<IPlugin>>>);
DECLARE_DELEGATE_RetVal_OneParam(FString, FOnGetPluginPublishedVerseFilesDir, const TSharedRef<IPlugin>);
DECLARE_MULTICAST_DELEGATE_OneParam(FOnVerseRuntimeErrorGUIDCreated, const FString);

class ISolarisModule : public IModuleInterface
{
public:
	enum class EBuildMode : uint8
	{
		All,        // Always compile all packages
		Incremental // Only compile new, yet uncompiled packages
	};

	static FName GetModuleName()
	{
		static const FName ModuleName = TEXT("Solaris");
		return ModuleName;
	}

	static inline bool IsAvailable()
	{
		return FModuleManager::Get().IsModuleLoaded(GetModuleName());
	}

	static inline ISolarisModule& Get()
	{
		ISolarisModule* SolarisModule;
		UE_AUTORTFM_OPEN{ SolarisModule = &FModuleManager::LoadModuleChecked<ISolarisModule>(GetModuleName()); };
		return *SolarisModule;
	}

	/*
	* Broadcasts a ReportGuid from a Verse runtime error
	*/
	FOnVerseRuntimeErrorGUIDCreated OnVerseRuntimeErrorGUIDCreated;

	/**
	 * Retrieves the (only) runtime
	 */
	virtual TSharedRef<ISolarisRuntime> GetRuntime() const = 0;

	/**
	 * Retrieves the (only) leaderboards API
	 */
	virtual TSharedRef<ISolarisLeaderboards> GetLeaderboards() const = 0;

	/**
	 * Retrieves the (only) persistence API
	 */
	virtual TSharedRef<Verse::IVersePersistence> GetPersistence() const = 0;


#if WITH_VERSE_COMPILER
	/**
	 * Creates a persistent environment for developing within (compiling, etc.).
	 *
	 * @TODO: Currently this "dev environment" object is conflated with the runtime --
	 *        you need on of these around to execute compiled script.
	 */
	AUTORTFM_DISABLE virtual TSharedRef<ISolarisIde> MakeDevEnvironment(const FSolIdeConfig& Config) const = 0;

	/**
	 * Create a project based on currently loaded plugins/modules and return a handle to it
	 * If the return value is not set that means an error has occurred, check diagnostics in that case
	 */
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateProjectSource(
		const TCHAR* ProjectName,
		EBuildMode BuildMode,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics,
		const FVerseProjectContainer* PackagesToOverwriteForHotReload = nullptr) const = 0;

	/**
	 * Create a project based on a list of VNI package descriptors
	 * If the return value is not set that means an error has occurred
	 */
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateVniProjectSource(
		const TCHAR* ProjectName,
		TArrayView<const FVniPackageDesc*> RootPackages,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) const = 0;

	/**
	 * Load a project and return a handle to it
	 * If the return value is not set that means an error has occurred
	 */
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> GetProjectSource(
		const FString& ProjectFilePath,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) const = 0;

	enum class EPackageIncrementalOutcome : uint8
	{
		// Package will be (re)compiled this build. Reasons: source changed, no prior fingerprint, or fingerprints disabled.
		WillBeCompiled,
		// Package marked EPackageRole::External - the package digest substitutes for the source
		// because the fingerprint matched its last successful build.
		WillBeSkippedExternal,
		// Package was loaded from a cooked plugin (EVersePackageCompiled::Loaded). Rebuilding is not possible.
		WillBeSkippedLoaded,
		// The package's role was something other than Source (e.g. CompatConstraint). Incrementalize ignores this package.
		Ignored,
	};

	/**
	 * Per-package outcome of IncrementalizeProjectSource.
	 * Used to specify which packages will be rebuilt vs skipped on incremental builds.
	 */
	struct FIncrementalizeOutcome
	{
		TMap<FName, EPackageIncrementalOutcome> PackageOutcomes;
	};

	/**
	 * Modify the given project such that already compiled packages are marked as external
	 * return the number of Verse packages that will be rebuilt (= number of non-external packages).
	 * When OutOutcome is non-null, also records the per-package decision for diagnostic use.
	 * When CachedDiagnosticsSink is non-null, re-emits the diagnostics each package cached when it was last
	 * compiled as it is marked external, so skipping a package does not silently drop its warnings. Pass it
	 * only on the call that precedes the build: a later call marks the packages that build compiled, and
	 * they have already reported for themselves.
	 * When bReplayCachedStatistics is set and this build compiles nothing, the same sink also receives the
	 * statistics each skipped package cached. Opt-in because the cook composes the @experimental publish
	 * signal from these, so widening them is the caller's decision.
	 */
	AUTORTFM_DISABLE virtual int IncrementalizeProjectSource(const TSharedRef<ISolIdeSourceProject>& SourceProject, const uLang::SBuildParams& BuildParams, EBuildMode BuildMode = EBuildMode::Incremental, FIncrementalizeOutcome* OutOutcome = nullptr, ISolarisIdeDiagnostics* CachedDiagnosticsSink = nullptr, bool bReplayCachedStatistics = false) const = 0;

	/**
	* Clears all in-memory incremental compilation state (e.g. compiled package registry).
	* Primarily useful for testing of incremental compilation. Clearing all incremental state should be only
	* done under exceptional circumstances otherwise.
	*/
	virtual void ResetIncrementalState() = 0;

	AUTORTFM_DISABLE virtual void CombineUserSnapshotWithCookedPackages(const TSharedRef<ISolIdeSourceProject>& SourceProject, const TSharedRef<ISolIdeSourceProject>& SnapshotProject) = 0;

	/**
	 * Create a source snapshot of the project at SnapshotBasePath to rollback to upon subsequent compilation failure.
	 */
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateSnapshot(const TSharedRef<ISolIdeSourceProject> SourceProject, const FString& SnapshotBasePath) = 0;

	/**
	 * Whether the snapshot at SnapshotBasePath was completely written by the current build.
	 */
	AUTORTFM_DISABLE virtual bool IsSnapshotValid(const FString& SnapshotBasePath) const = 0;

	/**
	 * Gather all currently known asset types and cache them for later use
	 */
	AUTORTFM_DISABLE virtual void CacheKnownAssetTypes() = 0;

	/**
	 * Creates a VPL widget, provided the given model. Uses the supplied DataSource
	 * to generate program tiles from.
	 */
	virtual TSharedRef<IVplHost> MakeVplFromDataSource(const TSharedRef<ISolIdeDataSource>& DataSource) const = 0;

	/**
	 * Creates a VPL Ide, opening tabs of all the Verse files in the specified Verse project, Uses the supplied DevEnv
	 */
	virtual TSharedRef<IVersaTilesIde> MakeVplIde(const uLang::CUTF8String& ProjectFilePath, const uLang::CUTF8String& Document, const uLang::EVersaTilesIdeLayout InDisplayType, const TSharedRef<SDockTab>& ConstructUnderMajorTab, const FVisualVerseBuildDelegates& Config, const TSharedPtr<SWindow> ConstructUnderWindow = nullptr) const = 0;

	/**
	 * Creates a TreeView widget for visualizing the Vst -- handy for
	 * development/debug visualization.
	 */
	virtual TSharedRef<SWidget> Dev_MakeVstTreeFromDataSource(const TSharedRef<ISolIdeDataSource>& DataSource) const = 0;

	/**
	 * Gets all available packages that pass the Filter test
	 * @param OutPackages Container with all packages that passed the Filter
	 * @param Filter Function that filters packages (when true is returned a package is added to OutPackages)
	 */
	virtual void GetVersePackages(FVerseProjectContainer& OutPackages, const TFunctionRef<bool(FVersePackageContainer&)>& Filter, const FVerseProjectContainer& InPackagesToRecompile = {}) = 0;

	/**
	 * Event requesting VNI build
	 */
	DECLARE_DELEGATE_RetVal_TwoParams(bool, FOnRequestVniJit, TArrayView<const FVniPackageDesc*>, IVerseNativeModule::EVniJitTask);
	virtual void RegisterOnRequestVniJitDelegate(FOnRequestVniJit Delegate) = 0;
	virtual void UnregisterOnRequestVniJitDelegate() = 0;

	/**
	 * Event requesting a Verse build.
	 */
	DECLARE_DELEGATE_RetVal(TSharedPtr<FSolBuildResults>, FOnRequestVerseBuildDelegate);
	virtual FOnRequestVerseBuildDelegate& OnRequestVerseBuild() = 0;

	/**
	 * Temporarily sets the Verse.UploadedAtFNVersion backing value to Latest when compiling framework
	 * packages from source, without touching the CVar's priority flags so later project-setting
	 * propagation still applies when unset.
	 */
	SOLARIS_API static TGuardValue<int32> GuardUploadedAtFNVersionForFrameworkCompile(bool bForceCompileFramework = true);
#endif // WITH_VERSE_COMPILER

	/**
	 * Event indicating a content path was mounted corresponding to a plugin
	 * that can contain Verse.  This should be used rather than
	 * `FPackageName::OnContentPathMounted` directly if `ISolarisModule` is
	 * referenced in the event listener.
	 */
	DECLARE_EVENT_OneParam(ISolarisModule, FOnVersePluginMountedEvent, const IPlugin& /* Plugin */);
	virtual FOnVersePluginMountedEvent& OnVersePluginMounted() = 0;

	/**
	 * Event indicating a content path was dismounted corresponding to a plugin
	 * that can contain Verse.  This should be used rather than
	 * `FPackageName::OnContentPathMounted` directly if `ISolarisModule` is
	 * referenced in the event listener.
	 */
	DECLARE_EVENT_OneParam(ISolarisModule, FOnVersePluginDismountedEvent, const IPlugin& /* Plugin */);
	virtual FOnVersePluginDismountedEvent& OnVersePluginDismounted() = 0;

	using FEntitlements = TMap<FUtf8String, TArray<Verse::Marketplace::FEntitlement>>;

	DECLARE_EVENT_OneParam(ISolarisModule, FOnEntitlementsLinkedEvent, const FEntitlements&);
	virtual FOnEntitlementsLinkedEvent& OnEntitlementsLinked() = 0;

	/**
	 * Legacy API enabling diagnostic debug-data generation. Once enabled, false does not disable it.
	 */
	AUTORTFM_DISABLE virtual void AllowDebugging(bool bAllow) = 0;

	/**
	 * Finds out if diagnostic debug-data generation has been enabled
	 */
	virtual bool IsDebuggingAllowed() const = 0;

	/// These options control the behaviour of how Verse runtime errors are reported to the content service/Crash Reporter.
	enum class EReportVerseRuntimeErrors : uint8_t
	{
		Never = 0,
		WhenNoDebuggerAttached,
		GenerateCrashReportOnly,
		Always
	};

	/*
	 * Reports a given Verse runtime error to the Crash Reporter service.
	 * The upload runs in the background, so this returns whether the report was generated and handed off.
	 * With Verse.Diagnostics.UploadVerseRuntimeErrorReportsInBackground off, it waits for the upload and returns whether it succeeded.
	 */
	virtual bool ReportVerseRuntimeErrorToCrashReporter(
		const Verse::ERuntimeDiagnostic Diagnostic,
		const FText& Message,
		const TArray<TPair<FString, FString>>& AdditionalRuntimeProperties,
		const TArray<TPair<FString, FString>>& AdditionalRuntimeSections,
		const TArray<TPair<FString, FString>>& AdditionalGameDataProperties,
		const TArray<TPair<FString, FString>>& AdditionalGameDataSections,
		const FString& RuntimeErrorText) = 0;

	/**
	 * Adds a plugin to the deny list so it is excluded from verse compilation
	 */
	virtual void AddPluginToDenyList(const FString& PluginName) = 0;

	/**
	 * Removes a plugin from the verse compilation deny list
	 */
	virtual void RemovePluginFromDenyList(const FString& PluginName) = 0;

	/**
	 * Set the flag for whether a plugin is currently being duplicated.
	 * This allows for the module to skip certain actions that are unnecessary.
	 *
	 * @param bIsDuplicatingPlugin  The state to set.
	 */
	virtual void SetIsDuplicatingPlugin(const bool bIsDuplicatingPlugin) = 0;

	/**
	 * Checks whether the flag that a plugin is currently being duplicated is set.
	 */
	virtual bool IsDuplicatingPlugin() const = 0;

	/**
	 * Force a reset of the verse package cache so all packages will be regathered next attempt
	 */
	virtual void InvalidateCachedAllVersePackages() const = 0;

	/**
	 * Determine if a given directory path is a valid Verse directory
	 * (exists and contains .verse/.vmodule files)
	 */
	virtual bool IsValidVerseDirectory(const FString& DirectoryPath) const = 0;

	/**
	 * A game feature plugin's lifecycle, reported by the SolarisEngine module, which observes the game features subsystem.
	 */
	virtual void NotifyGameFeaturePluginPreMounting(const FString& PluginName) = 0;
	virtual void NotifyGameFeaturePluginPostMounting(const FString& PluginName) = 0;
	virtual void NotifyGameFeaturePluginRegistering(const FString& PluginName) = 0;
	virtual void NotifyGameFeaturePluginUnregistering(const FString& PluginName) = 0;

	/**
	   Delegate for querying whether the current UEFN project allows experimental features in user code.
	*/
	virtual FOnIsExperimentalAllowed& OnIsExperimentalAllowed() = 0;

	/**
	 * Resets persistent data owned by the Solaris module by broadcasting `OnPersistentMapsReleased`. This can be
	 * used in test harnesses (e.g. VerseTestScriptCmd) to prevent persistence data from leaking across tests.
	 */
	virtual void ResetPersistence() = 0;

	virtual bool HaveAllModuleLoadingPhasesCompleted() const = 0;

	/**
	 * Whether a Blueprint or asset has changed since Verse code bound to it (`verse.UObjectBinding`), so that Verse
	 * needs a build before that code runs again.
	 */
	virtual bool HasStaleContentBindings() const = 0;

	/**
	   Queries if there is an actively deferred build waiting to be executed. For more information, see
	   the comment at the beginning of `TryHandlingDeferredPlugins`.
	*/
	virtual bool IsVerseBuildCurrentlyDeferred() const = 0;

	/**
	   Forces a Verse build to be scheduled for execution when all other engine systems are ready to do so,
	   regardless of other factors.
	 */
	virtual void SetShouldScheduleBuild(const bool bInShouldScheduleBuild) = 0;

	/*
	 * This starts scanning the plugins that have been deferred from being scanned thus far.
	 * If `MaybePlugin` is specified, it will attempt to execute if the plugin in question is ready
	 * along with all of its dependencies.
	 * An optional procedure can be specified to be run after the build completes.
	 * If the queue of deferred plugins is handled successfully, this will return the results of the Verse build.
	 * Otherwise, if this call is aborted early, it will return a null result; it is guaranteed to be called
	 * later on again when ready and in that case, it will return the Verse build results normally as stated above.
	 */
	virtual void TryHandlingDeferredPlugins(const TSharedPtr<IPlugin>& MaybePlugin = nullptr, TFunction<void(const TSharedRef<FSolBuildResults>&)> CallbackToExecuteAfterBuild = {}) = 0;

	virtual FOnRequestPluginOverriddenDependencies& OnRequestPluginOverriddenDependencies() = 0;

	virtual void UpdatePluginOverriddenDependencies(const TSharedRef<IPlugin>& Plugin) = 0;

	// Return the base directory where published Verse files are stored for the given plugin
	virtual FString GetPluginPublishedVerseFilesDir(const TSharedRef<IPlugin>& Plugin) const = 0;

	// Delegate to specify the base directory where published Verse files are stored for the given plugin
	virtual FOnGetPluginPublishedVerseFilesDir& OnGetPluginPublishedVerseFilesDir() = 0;
	
	virtual const FString& GetCurrentSessionId() = 0;

#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE virtual void RegisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) = 0;
	AUTORTFM_DISABLE virtual void UnregisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) = 0;

	AUTORTFM_DISABLE virtual void RegisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) = 0;
	AUTORTFM_DISABLE virtual void UnregisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) = 0;

	struct FAssetManifestResult
	{
		uLang::CUTF8String Manifest;
		uLang::CUTF8String DigestNotes;
		TSet<uLang::CUTF8String> DependencyPackages;
		TSet<FSoftObjectPath> ClassImports;
	};

	AUTORTFM_DISABLE virtual TOptional<FAssetManifestResult> GenerateAssetManifest(const FAssetData& Asset) const = 0;

	// Generates one manifest for Assets, which must all be under the same mount point, as a package build reflects them
	// together: module paths are split and checked across all of them.
	AUTORTFM_DISABLE virtual TOptional<FAssetManifestResult> GenerateAssetManifest(TConstArrayView<FAssetData> Assets) const = 0;
#endif
};

#if WITH_VERSE_COMPILER || defined(__INTELLISENSE__)
namespace Verse::AssetReflection
{

// Helper structure to register and unregister instance asset and override interfaces.
// A reference to the interface will be maintained.
struct FRegistrar
{
	~FRegistrar()
	{
		check(InstancedAssets.IsEmpty());
		check(Overrides.IsEmpty());
	}

	AUTORTFM_DISABLE FRegistrar& RegisterOverrides(std::initializer_list<TSharedRef<IOverride>> InOverrides)
	{
		if (ISolarisModule* SolarisModule = GetSolarisModule())
		{
			for (const TSharedRef<IOverride>& Override : InOverrides)
			{
				SolarisModule->RegisterAssetReflectionOverride(&*Override);
			}
		}
		Overrides.Append(InOverrides);
		return *this;
	}

	AUTORTFM_DISABLE FRegistrar& RegisterInstancedAssets(std::initializer_list<TSharedRef<IInstancedAsset>> InInstancedAssets)
	{
		if (ISolarisModule* SolarisModule = GetSolarisModule())
		{
			for (const TSharedRef<IInstancedAsset>& InstancedAsset : InInstancedAssets)
			{
				SolarisModule->RegisterInstancedAssetReflection(&*InstancedAsset);
			}
		}
		InstancedAssets.Append(InInstancedAssets);
		return *this;
	}

	AUTORTFM_DISABLE void Unregister()
	{
		if (ISolarisModule* SolarisModule = GetSolarisModule())
		{
			for (const TSharedRef<IOverride>& Override : Overrides)
			{
				SolarisModule->UnregisterAssetReflectionOverride(&*Override);
			}
			for (const TSharedRef<IInstancedAsset>& InstancedAsset : InstancedAssets)
			{
				SolarisModule->UnregisterInstancedAssetReflection(&*InstancedAsset);
			}
		}

		Overrides.Empty();
		InstancedAssets.Empty();
	}

private:
	ISolarisModule* GetSolarisModule()
	{
		return ISolarisModule::IsAvailable() ? &ISolarisModule::Get() : nullptr;
	}

	TArray<TSharedRef<IInstancedAsset>> InstancedAssets;
	TArray<TSharedRef<IOverride>> Overrides;
};

} // namespace Verse::AssetReflection

#endif // WITH_VERSE_COMPILER || defined(__INTELLISENSE__)
