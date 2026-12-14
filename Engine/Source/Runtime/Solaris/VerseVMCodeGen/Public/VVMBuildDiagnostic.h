// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Logging/LogVerbosity.h"
#include "ULangUEUtils.h"
#include "VerseVM/VVMDiagnostic.h"
#include "uLang/Diagnostics/Diagnostics.h"

namespace uLang
{
class CAstNode;
struct SBuildStatistics;
} // namespace uLang

namespace Verse
{
// NOTE: (yiliang.siew) This can't just be a using declaration for `uLang::SBuildStatistics` because it would introduce ADL issues
// since `uLang::Swap`/`uLang::Invoke` interfere with a bunch of things being used.
struct AUTORTFM_ENABLE FBuildStatistics
{
	FBuildStatistics()
	{
	}

	VERSEVMCODEGEN_API FBuildStatistics(const uLang::SBuildStatistics& Other);

	/// The module-scoped persistent `var`s each package declares, by full Verse path, keyed by Verse package name,
	/// and their totals.
	uint32 NumPersistentWeakMaps = 0;
	uint32 NumPersistentExternalWriteWeakMaps = 0;
	TMap<FString, TArray<FName>> PersistentWeakMapsByPackage;
	TMap<FString, TArray<FName>> PersistentExternalWriteWeakMapsByPackage;

	uint32 NumEntitlementSubclasses = 0;
	uint32 NumFunctions = 0;
	uint32 NumClasses = 0;
	uint32 NumTopLevelDefinitions = 0;
	uint32 NumPredictsFunctions = 0;
	uint32 NumPredictsVars = 0;
	uint32 NumUsesOfExperimentalDefinitions = 0;
	uint32 NumUsesOfDeprecatedDefinitions = 0;
	uint32 NumUsesOfDiscontinuedDefinitions = 0;
	TSet<FUtf8String> UsedExperimentalDefinitions;
	TSet<FUtf8String> UsedDeprecatedDefinitions;
	TSet<FUtf8String> UsedDiscontinuedDefinitions;
	TArray<FUtf8String> MissingEntitlements;

	struct FExportedMetadataEntry
	{
		FUtf8String Category;
		FUtf8String Key;
		FUtf8String Value;
		FUtf8String SourceFilePath;
	};
	TArray<FExportedMetadataEntry> ExportedMetadata;

	/// Mirror of uLang::SDeprecatedTypeMarker; see its documentation.
	struct FDeprecatedTypeMarkerEntry
	{
		FUtf8String PackageName;
		FUtf8String PackageRelativePath;
		FUtf8String QualifiedName;
		FUtf8String ImportAsPath;
		bool bPackageAllowsNative = false;
		bool bDiscontinuedAtUploadVersion = false;
		bool bDiscontinuedAtCurrentVersion = false;
	};
	TArray<FDeprecatedTypeMarkerEntry> DeprecatedTypeMarkers;
};

struct AUTORTFM_ENABLE FDiagnosticInfo
{
	uint16_t ReferenceCode = 0;
	ELogVerbosity::Type Severity = ELogVerbosity::NoLogging;
	FString Message;

	bool operator==(const FDiagnosticInfo& Other) const { return ReferenceCode == Other.ReferenceCode && Severity == Other.Severity && Message == Other.Message; }
	bool operator!=(const FDiagnosticInfo& Other) const { return !(*this == Other); }

	VERSEVMCODEGEN_API FString ToString() const;
};

AUTORTFM_DISABLE VERSEVMCODEGEN_API FDiagnosticLocus MakeDiagnosticLocus(const uLang::CAstNode* AstNode);

struct AUTORTFM_ENABLE FDiagnostic
{
	FDiagnosticInfo Info;
	FDiagnosticLocus Location;

	bool operator==(const FDiagnostic& Other) const { return Info == Other.Info && Location == Other.Location; }
	bool operator!=(const FDiagnostic& Other) const { return !(*this == Other); }

	bool IsBuildFailure() const { return Info.Severity == ELogVerbosity::Error || Info.Severity == ELogVerbosity::Fatal; }

	VERSEVMCODEGEN_API FString ToString() const;
};

} // namespace Verse
