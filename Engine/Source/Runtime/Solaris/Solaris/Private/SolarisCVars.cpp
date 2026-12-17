// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisCVars.h"
#include "SolarisModule.h"
#include "uLang/SemanticAnalyzer/SemanticAnalyzer.h"

TAutoConsoleVariable<int32> Verse::CVarMaxNumPersistentVars(
	TEXT("Verse.MaxNumPersistentVars"),
	uLang::MaxNumPersistentVarsDefault,
	TEXT("Maximum number of persistent `var`s a UEFN module may contain. Please note that this is not the same as Verse module."));

TAutoConsoleVariable<int32> Verse::CVarMaxNumConcreteEntitlementSubclasses(
	TEXT("Verse.MaxNumConcreteEntitlementSubclasses"),
	uLang::MaxNumConcreteEntitlementSubclassesDefault,
	TEXT("Set maximum allowed number of concrete entitlement subclasses."));

TAutoConsoleVariable<bool> Verse::CVarDisableRollbackOnCompileFailure(
	TEXT("Verse.DisableRollbackOnCompileFailure"),
	/*DefaultValue*/false,
	TEXT("If true, Verse will not roll back to the last successful source snapshot on compile failure.")
);

TAutoConsoleVariable<bool> Verse::CVarLogAssetManifest(
	TEXT("Verse.LogAssetManifest"),
	/*DefaultValue*/false,
	TEXT("If `true`, logs the internal asset manifest after it is generated. Do not set to `true` in production, since the asset manifest may contain `epic_internal` code.")
);

TAutoConsoleVariable<bool> Verse::CVarWriteAssetManifest(
	TEXT("Verse.WriteAssetManifest"),
	/*DefaultValue*/false,
	TEXT("If set to `true`, the asset manifest will be written to disk when it is generated. Do not set to `true` in production, since the asset manifest may contain `epic_internal` code.")
);

TAutoConsoleVariable<int32> Verse::CVarReportVerseRuntimeErrors(
	TEXT("Verse.Diagnostics.ReportVerseRuntimeErrors"),
	/*DefaultValue*/static_cast<int32_t>(ISolarisModule::EReportVerseRuntimeErrors::Always),
	TEXT("Controls reporting of every Verse runtime error to both analytics and Crash Reporter."));

TAutoConsoleVariable<bool> Verse::CVarUploadVerseRuntimeErrorReportsInBackground(
	TEXT("Verse.Diagnostics.UploadVerseRuntimeErrorReportsInBackground"),
	true,
	TEXT("If true, Verse runtime error reports are uploaded to Crash Reporter on a background task. If false, restores the old behavior of uploading on the calling thread."));

TAutoConsoleVariable<int32> Verse::CVarMaxPendingVerseRuntimeErrorReports(
	TEXT("Verse.Diagnostics.MaxPendingVerseRuntimeErrorReports"),
	200,
	TEXT("Maximum number of Verse runtime error reports waiting to upload in the background. Further reports are skipped until the queue drains. 0 means no limit."));

TAutoConsoleVariable<bool> Verse::CVarForceCompileVniPackages(
	TEXT("Verse.ForceCompileVniPackages"),
	false,
	TEXT("If true, force Verse to compile VNI packages rather than load their cooked packages")
);

TAutoConsoleVariable<bool> Verse::CVarPopulateCompiledPackageRegistry(
	TEXT("Verse.PopulateCompiledPackageRegistry"),
	false,
	TEXT("If true, always load cooked Verse packages when their plugins are mounted (ignored if GIsEditor)")
);

TAutoConsoleVariable<FString> Verse::CVarPopulateCompiledPackageRegistryPlugins(
	TEXT("Verse.PopulateCompiledPackageRegistryPlugins"),
	TEXT(""),
	TEXT("Always load cooked Verse packages for these plugins when they are mounted (ignored if GIsEditor)")
);

bool Verse::bPersistableObjectTransientPackageOuter = true;

FAutoConsoleVariableRef Verse::CVarPersistableObjectTransientPackageOuter(
	TEXT("Verse.PersistableObjectTransientPackageOuter"),
	Verse::bPersistableObjectTransientPackageOuter,
	TEXT("If true, the instantiation outer of persistent objects is the transient package.")
);

bool Verse::bPersistableObjectCallInitInstanceFunctions = false;

FAutoConsoleVariableRef Verse::CVarPersistableObjectCallInitInstanceFunctions(
	TEXT("Verse.PersistableObjectCallInitInstanceFunctions"),
	Verse::bPersistableObjectCallInitInstanceFunctions,
	TEXT("If false, do not evaluate class blocks of persistent objects.")
);

TAutoConsoleVariable<bool> Verse::CVarCreateCompatConstraintPackages(
	TEXT("Verse.CreateCompatConstraintPackages"),
	false,
	TEXT("Determines whether or not to create compat constraint packages for all user packages."
		"This enables/disables backwards compatibility checking in the compiler.")
);

TAutoConsoleVariable<int32> Verse::CVarUseIncrementalBuildFingerprints(
	TEXT("Verse.UseIncrementalBuildFingerprints"),
#if WITH_VERSE_VM
	0,
#else
	1,
#endif
	TEXT("Enables the use of build artifact fingerprints to avoid compilation of unmodified packages."
		"Fingerprints are only generated when enabled, thus a rebuild is necessary to allow subsequent compiles to skip redundant package compilation.\n"
		"0 - Disabled\n"
		"1 - Enabled\n"
		"2 - Enabled with diagnostics (noisy)\n"
	)
);

TAutoConsoleVariable<int32> Verse::CVarUseAssetUsage(
	TEXT("Verse.UseAssetUsage"),
	true,
	TEXT("Enables post-semantic analysis step to analyze asset dependencies based on verse code references."
	)
);

TAutoConsoleVariable<int32> Verse::CVarUseDefinitionUsageTelemetry(
	TEXT("Verse.UseDefinitionUsageTelemetry"),
	true,
	TEXT("Records uses of @deprecated/@discontinued definitions during publish-context cooks. "
		 "Set to false to disable inside cooks. (@experimental uses are tracked separately, "
		 "always-on, by SemanticAnalyzer - not gated by this CVar.)"
	)
);

TAutoConsoleVariable<bool> Verse::CVarUseExportMetadata(
	TEXT("Verse.UseExportMetadata"),
	false,
	TEXT("Enables the intra-semantic-analysis injection that extracts @export_metadata "
		 "annotations from user code into BuildStatistics.ExportedMetadata."
	)
);

TAutoConsoleVariable<bool> Verse::CVarUseRootModuleScopes(
	TEXT("Verse.UseRootModuleScopes"),
	false,
	TEXT("Scopes the root module of packages that specify root module scopes. When false, their root modules stay public.")
);

bool Verse::bExitFailureOnVerseCompileFailure = false;
static FAutoConsoleVariableRef CVarExitFailureOnVerseCompileFailure(
	TEXT("Verse.ExitFailureOnVerseCompileFailure"),
	Verse::bExitFailureOnVerseCompileFailure,
	TEXT("Override return code to EXIT_FAILURE when -ExitSuccessOnVerseCompileFailure is specified."));

int32 Verse::MarketplaceNameMaxLength = 50;
int32 Verse::MarketplaceDescriptionMaxLength = 500;
int32 Verse::MarketplaceShortDescriptionMaxLength = 100;

TAutoConsoleVariable<bool> Verse::CVarAutoQualifyBeforeCompile(
	TEXT("Verse.AutoQualifyBeforeCompile"),
	false,
	TEXT("Auto qualify all verse code before compiling.")
);

TAutoConsoleVariable<bool> Verse::CVarLogAutoQualifiedCode(
	TEXT("Verse.LogAutoQualifiedCode"),
	false,
	TEXT("Write auto qualified code to the log.")
);

bool Verse::bProcessPreloadAttributes = true;
static FAutoConsoleVariableRef CVarProcessPreloadAttributes(
	TEXT("Verse.ProcessPreloadAttributes"),
	Verse::bProcessPreloadAttributes,
	TEXT(""));

TAutoConsoleVariable<bool> Verse::CVarAmalgamateDigests(
	TEXT("Verse.AmalgamateDigests"),
	true,
	TEXT("Amalgamates the individual digests into combined files according to their top-level Verse paths.")
);

#if WITH_EDITORONLY_DATA
TAutoConsoleVariable<bool> Verse::CVarFastReinstanceUnchangedClasses(
	TEXT("Verse.FastReinstanceUnchangedClasses"),
	false,
	TEXT("Skips reinstancing of classes that are observably identical across compile requests")
);
#endif

TAutoConsoleVariable<bool> Verse::CVarSuppressDiagnosticsOnDigestRetry(
	TEXT("Verse.SuppressDiagnosticsOnDigestRetry"),
	true,
	TEXT("If true, any errors during a digest-only build retry are suppressed.  Only one 'digest gen failed' error will be reported.")
);

TAutoConsoleVariable<bool> Verse::CVarSuppressDiagnosticsOnAssetDigestBuild(
	TEXT("Verse.SuppressDiagnosticsOnAssetDigestBuild"),
	true,
	TEXT("If true, compile errors from a digest-only asset build are not reported and no build failure is raised; the digest is left for the next full build, which reports anything real.")
);

TAutoConsoleVariable<bool> Verse::CVarReleaseCompilationArtifactsAfterBuild(
	TEXT("Verse.ReleaseCompilationArtifactsAfterBuild"),
	true,
	TEXT("If true, commandlets free the source project, semantic program and cached VST after each global Verse compile.")
);

TAutoConsoleVariable<bool> Verse::CVarFlushAsyncLoadingBeforeBuild(
	TEXT("Verse.FlushAsyncLoadingBeforeBuild"),
	true,
	TEXT("If true, an editor Verse build first waits for in-flight async loads, so instances of classes the build replaces finish loading on their live class instead of a dead one. Session hot-reload builds and commandlets are not affected.")
);

TAutoConsoleVariable<bool> Verse::CVarAlwaysReflectModulesAsPublicHack(
	TEXT("Verse.AlwaysReflectModulesAsPublicHack"),
	true,
	TEXT("If true, all modules in the asset manifest generated will be reflected as `<public>` for internal projects. Use only for internal development purposes.")
);

TAutoConsoleVariable<bool> Verse::CVarIncludeServerLogWithVerseRuntimeEvents(
	TEXT("Verse.IncludeServerLogWithVerseRuntimeEvents"),
	false,
	TEXT("If true, server logs will be attached to Verse runtime errors/warnings when sent to CrashReporter.")
);

