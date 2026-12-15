// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

namespace Verse
{
SOLARIS_API extern TAutoConsoleVariable<int32> CVarMaxNumPersistentVars;

SOLARIS_API extern TAutoConsoleVariable<int32> CVarMaxNumConcreteEntitlementSubclasses;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarDisableRollbackOnCompileFailure;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarForceCompileVniPackages;
SOLARIS_API extern TAutoConsoleVariable<bool> CVarPopulateCompiledPackageRegistry;
SOLARIS_API extern TAutoConsoleVariable<FString> CVarPopulateCompiledPackageRegistryPlugins;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarLogAssetManifest;
SOLARIS_API extern TAutoConsoleVariable<bool> CVarWriteAssetManifest;

SOLARIS_API extern TAutoConsoleVariable<int32> CVarReportVerseRuntimeErrors;
SOLARIS_API extern TAutoConsoleVariable<bool> CVarUploadVerseRuntimeErrorReportsInBackground;
SOLARIS_API extern TAutoConsoleVariable<int32> CVarMaxPendingVerseRuntimeErrorReports;

SOLARIS_API extern bool bPersistableObjectTransientPackageOuter;
SOLARIS_API extern FAutoConsoleVariableRef CVarPersistableObjectTransientPackageOuter;

SOLARIS_API extern bool bPersistableObjectCallInitInstanceFunctions;
SOLARIS_API extern FAutoConsoleVariableRef CVarPersistableObjectCallInitInstanceFunctions;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarCreateCompatConstraintPackages;

SOLARIS_API extern TAutoConsoleVariable<int32> CVarUseIncrementalBuildFingerprints;

SOLARIS_API extern TAutoConsoleVariable<int32> CVarUseAssetUsage;

SOLARIS_API extern TAutoConsoleVariable<int32> CVarUseDefinitionUsageTelemetry;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarUseExportMetadata;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarUseRootModuleScopes;

SOLARIS_API extern bool bExitFailureOnVerseCompileFailure;

SOLARIS_API extern int32 MarketplaceNameMaxLength;

SOLARIS_API extern int32 MarketplaceDescriptionMaxLength;

SOLARIS_API extern int32 MarketplaceShortDescriptionMaxLength;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarAutoQualifyBeforeCompile;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarLogAutoQualifiedCode;

SOLARIS_API extern bool bProcessPreloadAttributes;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarAmalgamateDigests;

#if WITH_EDITORONLY_DATA
SOLARIS_API extern TAutoConsoleVariable<bool> CVarFastReinstanceUnchangedClasses;
#endif

SOLARIS_API extern TAutoConsoleVariable<bool> CVarSuppressDiagnosticsOnDigestRetry;
SOLARIS_API extern TAutoConsoleVariable<bool> CVarSuppressDiagnosticsOnAssetDigestBuild;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarReleaseCompilationArtifactsAfterBuild;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarFlushAsyncLoadingBeforeBuild;

/// This is currently being used for internal secret projects.
SOLARIS_API extern TAutoConsoleVariable<bool> CVarAlwaysReflectModulesAsPublicHack;

SOLARIS_API extern TAutoConsoleVariable<bool> CVarIncludeServerLogWithVerseRuntimeEvents;
}
