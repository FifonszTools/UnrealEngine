// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseFunctionReport.h"

#include "Algo/RandomShuffle.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformString.h"
#include "Misc/ScopeLock.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonWriter.h"
#include "VerseNativeCVars.h"
#if WITH_VERSE_VM
#include "VerseVM/VVMFunctionReport.h"
#endif

static FVerseFunctionReport GRuntimeFunctionReport;

FVerseFunctionReport& FVerseFunctionReport::GetRuntime()
{
	return GRuntimeFunctionReport;
}

void FVerseFunctionReport::ReportFunction(const FName FunctionName, const FName FunctionQualifier)
{
	++(FunctionReportMap.FindOrAdd(FFunctionReportData{.Name = FunctionName, .Qualifier = FunctionQualifier}));
	bFunctionReportMapUpdated = true;
}

#if WITH_VERSE_VM
void FVerseFunctionReport::HarvestVerseVMCalls()
{
	// The VerseVM counts unconditionally, so the cvar is applied here instead of per call.
	if (!CheckFunctionReportCVar())
	{
		UE_AUTORTFM_OPEN
		{
			Verse::FReportedFunctions::ResetNumCalls();
		};
		return;
	}
	// The interpreter counts in the open, so harvest there too.
	TArray<TTuple<FName, FName, uint64>> Harvested;
	UE_AUTORTFM_OPEN
	{
		Verse::FReportedFunctions::Harvest([&Harvested](FName Name, FName Qualifier, uint64 NumCalls) {
			Harvested.Emplace(Name, Qualifier, NumCalls);
		});
	};
	for (const TTuple<FName, FName, uint64>& Function : Harvested)
	{
		FunctionReportMap.FindOrAdd(FFunctionReportData{.Name = Function.Get<0>(), .Qualifier = Function.Get<1>()}) += Function.Get<2>();
		bFunctionReportMapUpdated = true;
	}
}
#endif

FString FVerseFunctionReport::GetEpicAPIReportJsonString()
{
	FString VerseFunctionReportString;
	TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> JsonWriter = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&VerseFunctionReportString);

	JsonWriter->WriteObjectStart();
	JsonWriter->WriteArrayStart(TEXT("FunctionReport"));

	int64 TotalNumCalls = 0;

	for (const FFunctionReport& FunctionReport : GetFunctionReport())
	{

		FNameBuilder FunctionName = FNameBuilder(FunctionReport.FunctionData.Name);
		FNameBuilder FunctionQualifier = FNameBuilder(FunctionReport.FunctionData.Qualifier);
		TotalNumCalls += FunctionReport.NumCalls;
		JsonWriter->WriteObjectStart();
		JsonWriter->WriteValue("Qualifier", FunctionQualifier.ToView());
		JsonWriter->WriteValue("Name", FunctionName.ToView());
		JsonWriter->WriteValue("Count", FunctionReport.NumCalls);
		JsonWriter->WriteObjectEnd();
	}
	JsonWriter->WriteArrayEnd();
	JsonWriter->WriteValue("TotalNumCalls", TotalNumCalls);
	JsonWriter->WriteObjectEnd();
	JsonWriter->Close();

	return VerseFunctionReportString;
}

void FVerseFunctionReport::EmptyFunctionReport()
{
	checkf(IsInGameThread(), TEXT("FVerseFunctionReport::EmptyFunctionReport attempting running outside GameThread which is not supported"));
#if WITH_VERSE_VM
	// The interpreter counts in the open, so reset the counts there too.
	UE_AUTORTFM_OPEN
	{
		Verse::FReportedFunctions::ResetNumCalls();
	};
#endif
	FunctionReportMap.Empty();
	bFunctionReportMapUpdated = true;
}

FString FVerseFunctionReport::GetReadableFunctionReport()
{
	FString FunctionReportSummary = TEXT("===== Verse API Function Report =====\n");
	int64 TotalFunctionCalls = 0;
	for (const FFunctionReport& FunctionData : GetFunctionReport())
	{
		FunctionReportSummary += FString::Printf(TEXT("\t%" INT64_FMT " - %s/%s\n"), FunctionData.NumCalls, *FunctionData.FunctionData.Qualifier.ToString(), *FunctionData.FunctionData.Name.ToString());
		TotalFunctionCalls += FunctionData.NumCalls;
	}

	FunctionReportSummary += FString::Printf(TEXT("\nTotal Function calls: %" INT64_FMT), TotalFunctionCalls);

	return FunctionReportSummary;
}

VERSENATIVE_API const TArray<FFunctionReport> FVerseFunctionReport::GetFunctionReport(const EFunctionReportSortMode FunctionReportSortMode)
{
	checkf(IsInGameThread(), TEXT("FVerseFunctionReport::GetFunctionReport attempting running outside GameThread which is not supported"));
#if WITH_VERSE_VM
	HarvestVerseVMCalls();
#endif
	TArray<FFunctionReport> NewReportInfo;

	for (const auto& FunctionData : FunctionReportMap)
	{
		NewReportInfo.Add(FFunctionReport{ .FunctionData = FFunctionReportData{FunctionData.Key.Name, FunctionData.Key.Qualifier}, .NumCalls = FunctionData.Value });
	}

	switch (FunctionReportSortMode)
	{
		case EFunctionReportSortMode::ERandomShuffled:
			Algo::RandomShuffle(NewReportInfo);
			break;
		case EFunctionReportSortMode::ENumCallDescending:
			Algo::SortBy(NewReportInfo, &FFunctionReport::NumCalls);
			Algo::Reverse(NewReportInfo);
			break;
		default:
			checkNoEntry();
			break;
	}

	return NewReportInfo;
}
