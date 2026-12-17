// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectMacros.h"

#include "DNA3ImportReport.generated.h"

class FDNA3Image;

// dna3algo::Severity, enumerator for enumerator.
UENUM(BlueprintType)
enum class EDNA3IssueSeverity : uint8
{
	Error,
	Warning,
};

// One finding of dna3algo::validate, member for member; Message is its log line, made from these members.
USTRUCT(BlueprintType)
struct FDNA3Issue
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	EDNA3IssueSeverity Severity = EDNA3IssueSeverity::Error;

	// dna3algo::issueCodeName of the code.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FName Code;

	// The code's value.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 CodeNumber = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 AssetId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 FragmentId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 LOD = 0;

	// None where the finding names no unit.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FName Unit;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 UnitId = 0;

	// None where the finding names no column.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FName Field;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 ObjectType = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 ObjectOrdinal = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 ReferenceType = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 ReferenceOrdinal = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 Index = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 SubIndex = 0;

	// The code's scalar payload.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	double Measure = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Message;
};

// One issue code of the semantic validation at one severity, with the number of issues that carry it.
USTRUCT(BlueprintType)
struct FDNA3IssueStats
{
	GENERATED_BODY()

	// dna3algo::issueCodeName of the code.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FName Code;

	// The code's value.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 CodeNumber = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	EDNA3IssueSeverity Severity = EDNA3IssueSeverity::Error;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumIssues = 0;
};

// Which step refused: FDNA3Image::Import's, in the order Import asks them, or the factory's coordinate system
// conversion ahead of the import as stored; None: nothing refused.
UENUM(BlueprintType)
enum class EDNA3ImportRefusal : uint8
{
	None,
	Load,
	// dna3::DNA::validate over the tiers asked refused: dna3::ValidationTier::All for an import.
	Structural,
	// dna3algo::validate reports an Error.
	Semantic,
	// The conversion of the taken image into the import options' coordinate system refused: its reload, the
	// conversion or the save.
	CoordinateSystem,
};

// What a validation of an image found (FDNA3Image::Import's, or the tiers a script asks), or an import's coordinate
// system conversion refusing.
USTRUCT(BlueprintType)
struct FDNA3ImportReport
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	EDNA3ImportRefusal Refusal = EDNA3ImportRefusal::None;

	// The refusing step's verdict as its library names it; empty where nothing refused.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Verdict;

	// The semantic findings by code, errors first; empty where an earlier step refused or no semantic walk ran.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3IssueStats> IssueStats;

	// Of every finding, whatever Issues kept.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumErrors = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumWarnings = 0;

	// The first Error finding's Message; empty with none.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString FirstError;

	// The findings in full, errors first, at most the number the validation was asked to keep.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3Issue> Issues;

	// Whether a finding was not kept in Issues.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	bool bIssuesTruncated = false;
};

#if WITH_EDITOR
// What FDNA3Image::Import made of the bytes: the image, none where a step refused, and the report.
struct FDNA3ImportedImage
{
	TSharedPtr<FDNA3Image> Image;
	FDNA3ImportReport Report;
};
#endif
