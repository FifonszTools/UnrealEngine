// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolBuildResults.h"
#include "ISolarisIde.h"
#include "SolBuildDiagnostic.h"
#include "SolarisCVars.h"
#include "SolarisLoadCompilerModule.h"
#include "VerseExportMetadataLogging.h"

DEFINE_LOG_CATEGORY_STATIC(LogSolBuildResults, Log, All);

FSolBuildResults::FSolBuildResults(ISolarisLoadCompilerModule& InCompiler, int32 InBuildId, ESolBuildRequestType InBuildRequestType)
	: Compiler(&InCompiler)
	, Runtime(InCompiler.GetWorkingRuntime())
	, BuildId(InBuildId)
	, BuildRequestType(InBuildRequestType)
{
}

#if WITH_VERSE_COMPILER
void FSolBuildResults::HandleBuildDiagnostic(const FSolDiagnostic& Diagnostic)
{
	if (Compiler != nullptr && Compiler->IsDiagnosticSuppressed(Diagnostic.Info.ReferenceCode))
	{
		return;
	}

	BuildDiagnostics.Add(Diagnostic);

	if (Compiler != nullptr && Compiler->OnBuildDiagnostic().IsBound())
	{
		Compiler->OnBuildDiagnostic().Broadcast(AsShared(), Diagnostic);
	}
	else
	{
		LogDefaultDiagnosticMessage(Diagnostic);
	}
}

void FSolBuildResults::HandleBuildStatistic(const uLang::SBuildEventInfo& EventInfo)
{
	switch (EventInfo.Type)
	{
	case uLang::EBuildEvent::EntitlementSubclassDefinition:
		BuildStatistics.NumEntitlementSubclasses += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::FunctionDefinition:
		BuildStatistics.NumFunctions += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::ClassDefinition:
		BuildStatistics.NumClasses += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::TopLevelDefinition:
		BuildStatistics.NumTopLevelDefinitions += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::PredictsFunctionDefinition:
		BuildStatistics.NumPredictsFunctions += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::PredictsVarDefinition:
		BuildStatistics.NumPredictsVars += EventInfo.Int32;
		break;
	case uLang::EBuildEvent::UseOfExperimentalDefinition:
		++BuildStatistics.NumUsesOfExperimentalDefinitions;
		BuildStatistics.UsedExperimentalDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(EventInfo.String));
		break;
	case uLang::EBuildEvent::UseOfDeprecatedDefinition:
		++BuildStatistics.NumUsesOfDeprecatedDefinitions;
		BuildStatistics.UsedDeprecatedDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(EventInfo.String));
		break;
	case uLang::EBuildEvent::UseOfDiscontinuedDefinition:
		++BuildStatistics.NumUsesOfDiscontinuedDefinitions;
		BuildStatistics.UsedDiscontinuedDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(EventInfo.String));
		break;
	case uLang::EBuildEvent::MissingEntitlement:
		BuildStatistics.MissingEntitlements.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(EventInfo.String));
		break;
	case uLang::EBuildEvent::ExportedMetadata:
	{
		// Decode the pipe-delimited event payload via the canonical inverse of
		// SExportedMetadata::ToEventString.  Pipes in user-controlled fields are
		// already rejected at semantic analysis (V3695 ErrSemantic_ExportMetadataFieldContainsDelimiter),
		// so the only way FromEventString can return empty here is producer/consumer
		// format drift -- treat that as a bug and warn loudly.
		if (uLang::TOptional<uLang::SExportedMetadata> Parsed = uLang::SExportedMetadata::FromEventString(EventInfo.String.ToStringView()))
		{
			Verse::FBuildStatistics::FExportedMetadataEntry Entry;
			Entry.Category       = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->Category));
			Entry.Key            = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->Key));
			Entry.Value          = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->Value));
			Entry.SourceFilePath = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->SourceFilePath));
			UE_LOGF(LogVerseExportMetadata, Verbose,
				"[SolBuildResults] ExportedMetadata parsed & emplaced: Category='%s' Key='%s' Value='%s' SrcPath='%s' (ExportedMetadata.Num after add=%d)",
				*Entry.Category, *Entry.Key, *Entry.Value, *Entry.SourceFilePath,
				BuildStatistics.ExportedMetadata.Num() + 1);
			BuildStatistics.ExportedMetadata.Emplace(MoveTemp(Entry));
		}
		else
		{
			UE_LOGF(LogVerseExportMetadata, Warning,
				"[SolBuildResults] ExportedMetadata event malformed (FromEventString returned empty): payload='%s'",
				EventInfo.String.AsCString());
		}
		break;
	}
	case uLang::EBuildEvent::DeprecatedTypeMarker:
	{
		// Decode via the canonical inverse of SDeprecatedTypeMarker::ToEventString. The scope-path and
		// qualified-name fields are joined Verse identifiers (the lexer rejects '|'), package names are
		// mount/file names and @import_as paths are UE object paths, where '|' is likewise invalid, so an
		// empty result here is producer/consumer format drift -- treat that as a bug and warn loudly.
		if (uLang::TOptional<uLang::SDeprecatedTypeMarker> Parsed = uLang::SDeprecatedTypeMarker::FromEventString(EventInfo.String.ToStringView()))
		{
			Verse::FBuildStatistics::FDeprecatedTypeMarkerEntry Entry;
			Entry.PackageName          = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->PackageName));
			Entry.PackageRelativePath  = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->PackageRelativePath));
			Entry.QualifiedName        = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->QualifiedName));
			Entry.ImportAsPath         = FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Parsed->ImportAsPath));
			Entry.bPackageAllowsNative = Parsed->bPackageAllowsNative;
			Entry.bDiscontinuedAtUploadVersion  = Parsed->bDiscontinuedAtUploadVersion;
			Entry.bDiscontinuedAtCurrentVersion = Parsed->bDiscontinuedAtCurrentVersion;
			BuildStatistics.DeprecatedTypeMarkers.Emplace(MoveTemp(Entry));
		}
		else
		{
			UE_LOGF(LogSolBuildResults, Warning, "DeprecatedTypeMarker event malformed (FromEventString returned empty): payload='%s'",
				EventInfo.String.AsCString());
		}
		break;
	}
	case uLang::EBuildEvent::PhaseStarted:
	case uLang::EBuildEvent::PhaseCompleted:
		break;
	default:
		ULANG_UNREACHABLE();
	}

	if (Compiler != nullptr && Compiler->OnBuildStatistic().IsBound())
	{
		Compiler->OnBuildStatistic().Broadcast(AsShared(), EventInfo);
	}
}

void FSolBuildResults::HandleBuildAssetsDiagnostic(const FSolDiagnostic& Diagnostic)
{
	if (Compiler != nullptr && Compiler->IsDiagnosticSuppressed(Diagnostic.Info.ReferenceCode))
	{
		return;
	}

	if (BuildRequestType == ESolBuildRequestType::BuildAssetDigest && Verse::CVarSuppressDiagnosticsOnAssetDigestBuild.GetValueOnAnyThread() && Diagnostic.Info.Severity == ELogVerbosity::Error)
	{
		UE_LOGF(LogSolBuildResults, Verbose, "Suppressed asset digest build error: %ls", *Diagnostic.ToString());
		return;
	}

	// It's possible to have compilation errors in the digest right now. For example when using verse reserved words as the name of an asset
	// If the user code compilation already threw this error then we don't need to throw it again when trying to generate the digest.
	bool bDuplicateDiagnostic = BuildDiagnostics.Contains(Diagnostic);
	if (!bDuplicateDiagnostic)
	{
		BuildDiagnostics.Add(Diagnostic);
	}
	BuildAssetsDigestDiagnostics.Add(Diagnostic);

	if (Compiler != nullptr && Compiler->OnBuildAssetsDigestDiagnostic().IsBound())
	{
		Compiler->OnBuildAssetsDigestDiagnostic().Broadcast(AsShared(), Diagnostic);
	}
	else if (!bDuplicateDiagnostic)
	{
		LogDefaultDiagnosticMessage(Diagnostic);
	}
}

void FSolBuildResults::HandleBuildFallbackDiagnostic(const FSolDiagnostic& Diagnostic)
{
	if (Compiler != nullptr && Compiler->IsDiagnosticSuppressed(Diagnostic.Info.ReferenceCode))
	{
		return;
	}

	// Track this in BuildAssetsDigestDiagnostics only, not BuildDiagnostics, and don't broadcast.  This will prevent the user seeing
	// misleading errors caused by the fallback build, while still triggering one "digest gen failed" error later.
	BuildAssetsDigestDiagnostics.Add(Diagnostic);
}

void FSolBuildResults::HandleBuildDiagnosticLogOnly(const FSolDiagnostic& Diagnostic)
{
	if (Compiler != nullptr && Compiler->IsDiagnosticSuppressed(Diagnostic.Info.ReferenceCode))
	{
		LogDefaultDiagnosticMessage(Diagnostic);
	}
}

void FSolBuildResults::HandleBuildDiagnosticLogAsSuccess(const FSolDiagnostic& Diagnostic)
{
	if (Compiler != nullptr && Compiler->IsDiagnosticSuppressed(Diagnostic.Info.ReferenceCode))
	{
		return;
	}

	BuildDiagnostics.Add(Diagnostic);

	LogDiagnosticMessageAsSuccess(Diagnostic);
}

TSharedRef<ISolarisIdeDiagnostics> FSolBuildResults::MakeBuildDiagnostics()
{
	return MakeIdeDiagnostics(
		[Results = AsShared()](const FSolDiagnostic& Diagnostic) { Results->HandleBuildDiagnostic(Diagnostic); },
		[Results = AsShared()](const uLang::SBuildEventInfo& EventInfo) { Results->HandleBuildStatistic(EventInfo); }
	);
}

TSharedRef<ISolarisIdeDiagnostics> FSolBuildResults::MakeBuildAssetDiagnostics(bool bIsBuildRetry)
{
	// When retrying the build without user code, just to generate the digest, we might generate new diagnostics, i.e. due to assets
	// implementing user interfaces.  We expect the meaningful, actionable errors to have already been reported by the first build,
	// and prefer an alternate handler which doesn't report individual errors during the retry.
	bool bSuppressDiagnostics = bIsBuildRetry && Verse::CVarSuppressDiagnosticsOnDigestRetry.GetValueOnAnyThread();
	if (bSuppressDiagnostics)
	{
		return MakeIdeDiagnostics(
			[Results = AsShared()](const FSolDiagnostic& Diagnostic) { Results->HandleBuildFallbackDiagnostic(Diagnostic); }
		);
	}
	else
	{
		return MakeIdeDiagnostics(
			[Results = AsShared()](const FSolDiagnostic& Diagnostic) { Results->HandleBuildAssetsDiagnostic(Diagnostic); }
		);
	}
}

TSharedRef<ISolarisIdeDiagnostics> FSolBuildResults::MakeBuildDiagnosticsLogOnly()
{
	return MakeIdeDiagnostics(
		[Results = AsShared()](const FSolDiagnostic& Diagnostic) { Results->HandleBuildDiagnosticLogOnly(Diagnostic); },
		[Results = AsShared()](const uLang::SBuildEventInfo& EventInfo) { Results->HandleBuildStatistic(EventInfo); }
	);
}

TSharedRef<ISolarisIdeDiagnostics> FSolBuildResults::MakeBuildDiagnosticsLogAsSuccess()
{
	return MakeIdeDiagnostics(
		[Results = AsShared()](const FSolDiagnostic& Diagnostic) { Results->HandleBuildDiagnosticLogAsSuccess(Diagnostic); },
		[Results = AsShared()](const uLang::SBuildEventInfo& EventInfo) { Results->HandleBuildStatistic(EventInfo); }
	);
}
#endif // WITH_VERSE_COMPILER
