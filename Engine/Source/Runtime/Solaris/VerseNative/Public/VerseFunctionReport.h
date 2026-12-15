// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "UObject/NameTypes.h"
#include "VerseNativeCVars.h"
#include "VersePredictsContext.h"

/**
 * Used in FFunctionReport for storing data from Epic Authored Verse API that gets called during runtime
**/
struct FFunctionReportData
{
	FName Name;
	FName Qualifier;

	bool operator==(const FFunctionReportData& Other) const
	{
		return Equals(Other);
	}

	bool Equals(const FFunctionReportData& Other) const
	{
		return (Name == Other.Name) && (Qualifier == Other.Qualifier);
	}
};

/**
 * Stores runtime data of Epic Authored Verse API Calls, including function name, qualifier, and how many times the function has been called
**/
struct FFunctionReport
{
	FFunctionReportData FunctionData;
	int64 NumCalls;
};

// Needed to compare FFunctionReportData Hash value in TMap
inline uint32 GetTypeHash(const FFunctionReportData& FunctionReportData)
{
	uint32 Hash = 0;
	Hash = HashCombineFast(Hash, GetTypeHash(FunctionReportData.Name));
	Hash = HashCombineFast(Hash, GetTypeHash(FunctionReportData.Qualifier));

	return Hash;
}
/**
 * Determines the ordering of function reports when using GetFunctionReport
**/
enum class EFunctionReportSortMode : uint8
{
	ENumCallDescending,
	ERandomShuffled
};

/**
 * Used as a helper class for mutating function report data stored in FSolarisDebugFunctionReport
**/
class FVerseFunctionReport
{

public:

	VERSENATIVE_API const TArray<FFunctionReport> GetFunctionReport(const EFunctionReportSortMode FunctionReportSortMode = EFunctionReportSortMode::ENumCallDescending);
	VERSENATIVE_API FString GetEpicAPIReportJsonString();
	// Returns a string of a human readable function report
	VERSENATIVE_API FString GetReadableFunctionReport(); 
	uint8 GetFunctionReportVersion() { return FunctionReportVersion; }
	FORCEINLINE static bool CheckFunctionReportCVar()
	{
#if WITH_SERVER_CODE
		return Verse::GLogEpicAuthoredVerseAPICalls && !verse::GetTLSPredictsClientContextNodeID().IsClient();
#else
		return false;
#endif
	}
	VERSENATIVE_API static FVerseFunctionReport& GetRuntime();
	VERSENATIVE_API void ReportFunction(const FName FunctionName, const FName FunctionQualifier);
	// Human readable function report sorted by most calls (descending)
	// Used for analytics
	VERSENATIVE_API void EmptyFunctionReport();

	const FString GetSortModeAsString(const EFunctionReportSortMode FunctionReportSortMode)
	{
		switch (FunctionReportSortMode)
		{
		case EFunctionReportSortMode::ENumCallDescending:
			return TEXT("Num Calls Descending");
			break;
		case EFunctionReportSortMode::ERandomShuffled:
			return TEXT("Random Shuffled");
			break;
		default:
			checkNoEntry();
			return TEXT("Error");
			break;
		}
	};
private:
#if WITH_VERSE_VM
	// Folds the VerseVM's call counts into FunctionReportMap.
	void HarvestVerseVMCalls();
#endif
	TMap<FFunctionReportData, int64> FunctionReportMap;
	bool bFunctionReportMapUpdated;
	uint8 FunctionReportVersion = 0;
};
