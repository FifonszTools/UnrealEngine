// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// #if WITH_VERSE_COMPILER

#include "VVMBuildDiagnostic.h"
#include "ULangUEUtils.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/Expression.h"

namespace Verse
{
FBuildStatistics::FBuildStatistics(const uLang::SBuildStatistics& Other)
	: NumEntitlementSubclasses(Other.NumEntitlementSubclasses)
	, NumFunctions(Other.NumFunctions)
	, NumClasses(Other.NumClasses)
	, NumTopLevelDefinitions(Other.NumTopLevelDefinitions)
	, NumPredictsFunctions(Other.NumPredictsFunctions)
	, NumPredictsVars(Other.NumPredictsVars)
	, NumUsesOfExperimentalDefinitions(Other.UsesOfExperimentalDefinitions.Num())
	, NumUsesOfDeprecatedDefinitions(Other.UsesOfDeprecatedDefinitions.Num())
	, NumUsesOfDiscontinuedDefinitions(Other.UsesOfDiscontinuedDefinitions.Num())
{
	for (const uLang::CUTF8String& UseOfExperimentalDefinition : Other.UsesOfExperimentalDefinitions)
	{
		UsedExperimentalDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(UseOfExperimentalDefinition));
	}
	for (const uLang::CUTF8String& UseOfDeprecatedDefinition : Other.UsesOfDeprecatedDefinitions)
	{
		UsedDeprecatedDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(UseOfDeprecatedDefinition));
	}
	for (const uLang::CUTF8String& UseOfDiscontinuedDefinition : Other.UsesOfDiscontinuedDefinitions)
	{
		UsedDiscontinuedDefinitions.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(UseOfDiscontinuedDefinition));
	}
	MissingEntitlements.Reserve(Other.MissingEntitlements.Num());
	for (const uLang::CUTF8String& MissingEntitlement : Other.MissingEntitlements)
	{
		MissingEntitlements.Emplace(FULangConversionUtils::ULangStrToFUtf8StringView(MissingEntitlement));
	}
	ExportedMetadata.Reserve(Other.ExportedMetadata.Num());
	for (const uLang::SExportedMetadata& Entry : Other.ExportedMetadata)
	{
		ExportedMetadata.Add({FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Entry.Category)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Entry.Key)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Entry.Value)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Entry.SourceFilePath))});
	}
	DeprecatedTypeMarkers.Reserve(Other.DeprecatedTypeMarkers.Num());
	for (const uLang::SDeprecatedTypeMarker& Marker : Other.DeprecatedTypeMarkers)
	{
		DeprecatedTypeMarkers.Add({FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Marker.PackageName)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Marker.PackageRelativePath)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Marker.QualifiedName)),
			FUtf8String(FULangConversionUtils::ULangStrToFUtf8StringView(Marker.ImportAsPath)),
			Marker.bPackageAllowsNative,
			Marker.bDiscontinuedAtUploadVersion,
			Marker.bDiscontinuedAtCurrentVersion});
	}
}

FString FDiagnosticInfo::ToString() const
{
	const TCHAR* SeverityTxt;
	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS;
	switch (Severity)
	{
		case ELogVerbosity::Warning:
			SeverityTxt = TEXT("warning");
			break;
		case ELogVerbosity::Error:
			SeverityTxt = TEXT("error");
			break;
		case ELogVerbosity::Display:
			SeverityTxt = TEXT("info");
			break;

		default:
			SeverityTxt = TEXT("unknown");
			checkNoEntry();
	};
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS;

	return FString::Printf(TEXT("Script %s %d: %s"),
		SeverityTxt,
		ReferenceCode,
		*Message);
}

FDiagnosticLocus MakeDiagnosticLocus(const uLang::CAstNode* AstNode)
{
	uLang::SGlitchLocus Locus(AstNode);

	// SGlitchLocus._Range is 0-based with an exclusive end. FDiagnosticLocus is 1-based for human display,
	// so we add 1 to all four components.
	return FDiagnosticLocus{
		.FilePath = FULangConversionUtils::ULangStrToFString(Locus._SnippetPath),
		.RowSpan = FIntPoint(Locus._Range.BeginRow() + 1, Locus._Range.EndRow() + 1),
		.ColSpan = FIntPoint(Locus._Range.BeginColumn() + 1, Locus._Range.EndColumn() + 1)};
}

FString FDiagnostic::ToString() const
{
	return FString::Printf(TEXT("%s: %s"), *Location.ToString(), *Info.ToString());
}
} // namespace Verse
// #endif // WITH_VERSE_COMPILER
