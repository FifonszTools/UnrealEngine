// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "SolBuildDiagnostic.h"

class ISolarisIde;
class ISolarisRuntime;
class ISolarisLoadCompilerModule;
struct ISolarisIdeDiagnostics;

#define VERSE_INVALID_BUILD_ID -1

enum class ESolBuildRequestType : uint8
{
	Build,
	BuildAssetDigest,
	JitVniPackage,
};

/** Results structure detailing the state of the targeted build. */
struct FSolBuildResults : TSharedFromThis<FSolBuildResults>
{
	FSolBuildResults() = default;

	FSolBuildResults(ISolarisLoadCompilerModule& InCompiler, int32 InBuildId, ESolBuildRequestType InBuildRequestType);

	bool HasBuildWarnings() const
	{
		return BuildDiagnostics.ContainsByPredicate([](const FSolDiagnostic& Diagnostic) { return Diagnostic.Info.Severity == ELogVerbosity::Warning; });
	}

	bool HasBuildFailures() const
	{
		return BuildDiagnostics.ContainsByPredicate([](const FSolDiagnostic& Diagnostic) { return Diagnostic.IsBuildFailure(); });
	}

	bool HasBuildAssetsDigestFailures() const
	{
		return BuildAssetsDigestDiagnostics.ContainsByPredicate([](const FSolDiagnostic& Diagnostic) { return Diagnostic.IsBuildFailure(); });
	}

#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE TSharedRef<ISolarisIdeDiagnostics> MakeBuildDiagnostics();
	AUTORTFM_DISABLE TSharedRef<ISolarisIdeDiagnostics> MakeBuildAssetDiagnostics(bool bIsBuildRetry);
	AUTORTFM_DISABLE TSharedRef<ISolarisIdeDiagnostics> MakeBuildDiagnosticsLogOnly();
	AUTORTFM_DISABLE TSharedRef<ISolarisIdeDiagnostics> MakeBuildDiagnosticsLogAsSuccess();
	AUTORTFM_DISABLE void HandleBuildDiagnostic(const FSolDiagnostic& Diagnostic);
	AUTORTFM_DISABLE void HandleBuildStatistic(const uLang::SBuildEventInfo& EventInfo);
	AUTORTFM_DISABLE void HandleBuildAssetsDiagnostic(const FSolDiagnostic& Diagnostic);
	AUTORTFM_DISABLE void HandleBuildFallbackDiagnostic(const FSolDiagnostic& Diagnostic);
	AUTORTFM_DISABLE void HandleBuildDiagnosticLogOnly(const FSolDiagnostic& Diagnostic);
	AUTORTFM_DISABLE void HandleBuildDiagnosticLogAsSuccess(const FSolDiagnostic& Diagnostic);
#endif // WITH_VERSE_COMPILER

	// Does not contain any status diagnostics for dynamic-linking. See the Runtime object for that information.
	// If building only asset digests, the messages will be unique.
	TArray<FSolDiagnostic> BuildDiagnostics;

	// Only used when building digests.  Unique messages contained in this array will also appear in BuildDiagnostics.
	TArray<FSolDiagnostic> BuildAssetsDigestDiagnostics;

	// Various metadata about the build.
	FSolBuildStatistics BuildStatistics;

	// Compiler module making the request
	ISolarisLoadCompilerModule* Compiler = nullptr;

	// Runtime object which owns the generated script objects (controls their lifetimes), and tracks dynamic-linking.
	TSharedPtr<ISolarisRuntime> Runtime;

	/// This is a separate compiler for asset-digest only builds.
	TSharedPtr<ISolarisIde> AssetDigestIde;

	const int32 BuildId = VERSE_INVALID_BUILD_ID;
	uint32 NumPackagesCompiled = 0;
	const ESolBuildRequestType BuildRequestType = ESolBuildRequestType::Build;

	// This is an overall success status from the routines handling the builds.  At this time, it may or 
	// may not reflect the existence of errors in the diagnostics.
	bool bSuccess : 1 = false;

	/// This is set if the build in question is a build that was completed from a snapshot.
	bool bIsBuildFromSnapshot : 1 = false;

	// Set if the dev-environment that ran this build had the asset-usage pass on, so the packages it compiled have
	// asset-usage graphs (ISolarisLoadCompilerModule::GetAssetUsage). Without it their graphs are empty, which is
	// indistinguishable from Verse that references no assets. Packages the build skipped as up to date keep whatever
	// the build that compiled them recorded.
	bool bAssetUsageGraphed : 1 = false;
};

