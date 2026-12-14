// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "SolBuildResults.h"
#include "VerseDeprecatedDefinitionUsage.h"
#include "UObject/TopLevelAssetPath.h"

struct FSolBuildResults;
struct FVerseProjectContainer;

DECLARE_EVENT_OneParam(FSolarisLoadCompilerModule, FOnBuildStarted, const TSharedRef<FSolBuildResults>& /*BuildResults*/);
DECLARE_EVENT_TwoParams(FSolarisLoadCompilerModule, FOnBuildStatistic, const TSharedRef<FSolBuildResults>& /*BuildResults*/, const uLang::SBuildEventInfo& /*EventInfo*/);
DECLARE_EVENT_TwoParams(FSolarisLoadCompilerModule, FOnBuildDiagnostic, const TSharedRef<FSolBuildResults>& /*BuildResults*/, const FSolDiagnostic& /*Diagnostic*/);
DECLARE_EVENT_OneParam(FSolarisLoadCompilerModule, FOnBuildComplete, const TSharedRef<FSolBuildResults>& /*BuildResults*/);
DECLARE_EVENT_TwoParams(FSolarisLoadCompilerModule, FOnBuildAssetDigestComplete, const TSharedRef<FSolBuildResults>& /*BuildResults*/, const TSharedPtr<ISolIdeSourceProject>& /*Project*/);
DECLARE_EVENT_TwoParams(FSolarisLoadCompilerModule, FOnExportedMetadataReady, const FString& /*DlcName*/, const uLang::TArray<uLang::SExportedMetadata>& /*ExportedMetadata*/);
DECLARE_EVENT_TwoParams(FSolarisLoadCompilerModule, FOnDeprecatedDefinitionUsageReady, const FString& /*DlcName*/, const FVerseDeprecatedDefinitionUsage& /*Usage*/);

class ISolarisLoadCompilerModule : public IModuleInterface
{
public:
	static inline ISolarisLoadCompilerModule& Get()
	{
		return FModuleManager::LoadModuleChecked<ISolarisLoadCompilerModule>("SolarisLoadCompiler");
	}
	static inline bool IsLoaded()
	{
		return FModuleManager::Get().IsModuleLoaded("SolarisLoadCompiler");
	}

	/**
	 * Tell the load compiler to switch to a new Verse project with the specified name
	 */
	virtual void SetCurrentProject(const FString& ProjectName) = 0;

	/** 
	 * Delegates for hooking into build phases invoked by this module. 
	 */
	virtual FOnBuildStarted& OnBuildStarted() = 0;
	virtual FOnBuildDiagnostic& OnBuildDiagnostic() = 0;
	virtual FOnBuildStatistic& OnBuildStatistic() = 0;
	virtual FOnBuildDiagnostic& OnBuildAssetsDigestDiagnostic() = 0;
	virtual FOnBuildComplete& OnBuildComplete() = 0;
	virtual FOnBuildStarted& OnBuildAssetDigestStarted() = 0;
	virtual FOnBuildAssetDigestComplete& OnBuildAssetDigestComplete() = 0;
	virtual FOnExportedMetadataReady& OnExportedMetadataReady() = 0;

	/** Broadcast once at the end of a by-the-book cook of a DLC plugin. */
	virtual FOnDeprecatedDefinitionUsageReady& OnDeprecatedDefinitionUsageReady() = 0;

	/** Gets a handle to the Verse source project */
	virtual const TSharedPtr<ISolIdeSourceProject>& GetSourceProject() const = 0;

	using EBuildMode = ISolarisModule::EBuildMode;

	enum class ELinkMode : uint8
	{
		// Require that compilation succeeds and all link tasks complete successfully.
		Complete,

		// Require that compilation succeeds, but pause when linking needs to load prefabs.
		// Call FinishLinkingForHotReload after loading prefabs to finish the build.
		StartLinkingForHotReload,
	};

	struct FBuildParams
	{
		EBuildMode BuildMode = EBuildMode::Incremental;

		ELinkMode LinkMode = ELinkMode::Complete;
		const FVerseProjectContainer* PackagesToOverwriteForHotReload = nullptr;
	};

	/** Requests that we rebuild all known Verse code in this project. */
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual TSharedPtr<FSolBuildResults> RequestRebuild(FBuildParams Params) = 0;
	AUTORTFM_DISABLE virtual void FinishLinkingForHotReload() = 0;

	AUTORTFM_OVERRIDE_MAY_DISABLE virtual TSharedPtr<FSolBuildResults> RequestRebuildAssetDigest() = 0;

	/** Schedules a Verse build that will execute after the current batch of plugins is mounted. */
	virtual void ScheduleBuild(TFunction<void(const TSharedRef<FSolBuildResults>&)> CallbackToExecuteAfterBuild = {}) = 0;

	/** Returns the last compilation results.  Try to avoid using this method and instead utilize the supplied argument in the delegates. */
	virtual TSharedRef<FSolBuildResults> GetLastResults() const = 0;

	/** Retrieves the target runtime for the internal builder -- may be unset, if we haven't triggered a compile yet. */
	virtual TSharedPtr<ISolarisRuntime> GetWorkingRuntime() const = 0;

	/** Gets the currently active editor IDE. */
	virtual TSharedPtr<ISolarisIde> GetEditorIde() const = 0;

	/** Retrieve if the link on load has completed */
	virtual bool HasLinkOnLoadCompleted() const = 0;

	/** Retrieve if the module loading phase has completed */
	virtual bool HasAllModuleLoadingPhaseCompleted() const = 0;

	/** For a given plugin, retrieve all Verse plugins it depends on */
	virtual TArray<FName> GetUsedPluginDependencies(const FName PluginName) const = 0;

	/** For a given plugin, retrieve the UPackages of every asset its Verse code reaches, sorted. */
	virtual TArray<FName> GetUsedAssetDependencies(const FName PluginName) const = 0;

	/** Whether `AssetPackageName` is referenced transitively by the plugin's Verse code. */
	virtual bool IsAssetPackageReachableFrom(const FName PluginName, const FName AssetPackageName) const = 0;

	/** For a given plugin, retrieve all `@preload` item definitions its Verse code reaches */
	virtual TSet<FPrimaryAssetId> GetPreloadAssetDependencies(const FName PluginName) const = 0;

	/**
	 * The package's asset-usage graph.  Shared: the next Verse build or the V-package's release replaces the
	 * registry's, while the caller's stays valid.  Null if the package is unknown.
	 */
	virtual TSharedPtr<const UE::VersePackage::IAssetUsageGraph> GetAssetUsage(const FName VersePackageName) const = 0;

	/**
	   Disables any building of Verse code for this module until `AllowBuilds()` is called again.
	   By default, builds are enabled. This overrides any direct request to `RequestRebuild()`.
	 */
	virtual void DenyBuilds() = 0;
	
	/** Enables normal building of Verse code for this module. */
	virtual void AllowBuilds() = 0;

	/* Check if building is currently not allowed (i.e. if there have been calls to `DenyBuilds`
	   that have not had the symmetric number of `AllowBuilds` calls made).
	*/
	virtual bool IsBuildingAllowed() const = 0;

	/** For a given project, get the localized strings */
	virtual const uLang::TArray<uLang::FSolLocalizationInfo>* GetLocalizationInfo(const uLang::CUTF8String& Name) = 0;

	/** For a given project, get all strings */
	virtual const uLang::TArray<uLang::FSolLocalizationInfo>* GetStringInfo(const uLang::CUTF8String& Name) = 0;

	/** Notify the module upon discovering a use of an experimental feature. */
	virtual void NotifyUseOfExperimentalFeature() = 0;

	/**
	 * Notify the module upon discovering a use of a @deprecated definition that originates from
	 * outside Verse source - e.g. a serialized reference (placed asset/level) to a @deprecated
	 * Verse class. QualifiedDefinitionName is the fully-qualified Verse name of the definition.
	 */
	virtual void NotifyUseOfDeprecatedFeature(FUtf8String QualifiedDefinitionName) = 0;

	/** As NotifyUseOfDeprecatedFeature, for a definition discontinued at the build's CurrentFNVersion. */
	virtual void NotifyUseOfDiscontinuedFeature(FUtf8String QualifiedDefinitionName) = 0;

	/** Deprecation status of a Verse type definition. */
	struct FDeprecatedVerseTypeUsageMarker
	{
		/** The cutoff is reached at Verse.UploadedAtFNVersion, which fails publishing. */
		bool bDiscontinuedAtUploadVersion = false;

		/** The cutoff is reached at Verse.CurrentFNVersion, which telemetry reports. */
		bool bDiscontinuedAtCurrentVersion = false;

		/** The canonical Verse identity (uLang::MakeQualifiedNameForUsageTelemetry) to report to telemetry. */
		FUtf8String QualifiedDefinitionName;
	};

	/**
	 * Looks up whether the reflected Verse type at the given path (FTopLevelAssetPath of its UPackage name
	 * + object name) was generated from a @deprecated/@discontinued definition.
	 *
	 * VM-agnostic: markers are recorded by the semantic analyzer (shared by both Verse VMs) as each type
	 * definition is compiled, keyed by the type's predicted cooked name, so lookups also work for types
	 * loaded from cooked packages. Propagation-aware, and digest-loaded platform definitions are covered.
	 *
	 * Returns null for non-deprecated types (or before any Verse build); the pointer is only valid until
	 * the next Verse build.
	 */
	virtual const FDeprecatedVerseTypeUsageMarker* FindDeprecatedVerseTypeUsageMarker(const FTopLevelAssetPath& ReflectedTypePath) = 0;

	/**
	 * Visit every marker in the same build-accumulated set FindDeprecatedVerseTypeUsageMarker consults,
	 * keyed by predicted reflected-type path. For tests/tooling that verify the predicted paths against the
	 * types codegen actually produced; the scan itself should use the point lookup.
	 */
	virtual void ForEachDeprecatedVerseTypeUsageMarker(TFunctionRef<void(const FTopLevelAssetPath& ReflectedTypePath, const FDeprecatedVerseTypeUsageMarker& Marker)> Visitor) = 0;

	/** Suppress the given set of diagnostics during subsequent builds */
	virtual void SetDiagnosticsToSuppress(TArray<uint16>&& ReferenceCodes) = 0;

	/** Tests to see if a given diagnostic is being suppressed */
	virtual bool IsDiagnosticSuppressed(uint16 ReferenceCode) const = 0;
};
