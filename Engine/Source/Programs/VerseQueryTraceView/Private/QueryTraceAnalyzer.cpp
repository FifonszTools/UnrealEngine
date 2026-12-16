// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryTraceAnalyzer.h"

#include "QueryTraceModel.h"
#include "VerseQueryTraceView.h"

#include "Containers/StringView.h"
#include "Trace/Analysis.h"
#include "Trace/DataStream.h"

void FQueryTraceAnalyzer::OnAnalysisBegin(const FOnAnalysisContext& Context)
{
	FInterfaceBuilder& Builder = Context.InterfaceBuilder;
	Builder.RouteEvent(RouteId_ExecutionStart, "VerseQuery", "ExecutionStart");
	Builder.RouteEvent(RouteId_ExecutionResume, "VerseQuery", "ExecutionResume");
	Builder.RouteEvent(RouteId_ExecutionSuspend, "VerseQuery", "ExecutionSuspend");
	Builder.RouteEvent(RouteId_ExecutionWake, "VerseQuery", "ExecutionWake");
	Builder.RouteEvent(RouteId_ExecutionEnd, "VerseQuery", "ExecutionEnd");
}

bool FQueryTraceAnalyzer::OnEvent(uint16 RouteId, EStyle Style, const FOnEventContext& Context)
{
	const FEventData& EventData = Context.EventData;
	const double Time = Context.EventTime.AsSeconds(EventData.GetValue<uint64>("Cycle"));
	const uint64 ExecutionId = EventData.GetValue<uint64>("ExecutionId");

	switch (RouteId)
	{
	case RouteId_ExecutionStart:
	{
		FAnsiStringView QueryName;
		EventData.GetString("QueryName", QueryName);
		Model.StartExecution(Time, ExecutionId, QueryName);
		break;
	}
	case RouteId_ExecutionResume:
		Model.ResumeExecution(Time, ExecutionId);
		break;
	case RouteId_ExecutionSuspend:
		Model.SuspendExecution(Time, ExecutionId);
		break;
	case RouteId_ExecutionWake:
		Model.WakeExecution(Time, ExecutionId);
		break;
	case RouteId_ExecutionEnd:
		Model.EndExecution(Time, ExecutionId);
		break;
	default:
		break;
	}
	return true;
}

void FQueryTraceAnalyzer::OnAnalysisEnd()
{
	Model.Finish();
}

bool LoadQueryTraceFile(const FString& FileName, FQueryTraceModel& Model, FString& OutError)
{
	UE::Trace::FFileDataStream DataStream;
	if (!DataStream.Open(*FileName))
	{
		OutError = FString::Printf(TEXT("Cannot open trace file `%s`."), *FileName);
		return false;
	}

	UE::Trace::FMessageDelegate MessageDelegate;
	MessageDelegate.BindLambda([&FileName](UE::Trace::EAnalysisMessageSeverity Severity, FStringView Message)
	{
		UE_LOGF(LogVerseQueryTraceView, Warning, "%ls: %ls", *FileName, *FString(Message));
	});

	FQueryTraceAnalyzer Analyzer(Model);

	UE::Trace::FAnalysisContext AnalysisContext;
	AnalysisContext.SetMessageDelegate(MessageDelegate);
	AnalysisContext.AddAnalyzer(Analyzer);

	UE::Trace::FAnalysisProcessor Processor = AnalysisContext.Process(DataStream);
	Processor.Wait();
	return true;
}
