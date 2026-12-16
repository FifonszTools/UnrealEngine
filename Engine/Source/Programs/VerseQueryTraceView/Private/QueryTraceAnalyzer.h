// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Trace/Analyzer.h"

class FQueryTraceModel;

// Fills a model from the VerseQuery events, see QueryEngine/QueryTrace.cpp of VerseTestIncremental
class FQueryTraceAnalyzer : public UE::Trace::IAnalyzer
{
public:
	explicit FQueryTraceAnalyzer(FQueryTraceModel& InModel)
		: Model(InModel)
	{
	}

	virtual void OnAnalysisBegin(const FOnAnalysisContext& Context) override;
	virtual bool OnEvent(uint16 RouteId, EStyle Style, const FOnEventContext& Context) override;
	virtual void OnAnalysisEnd() override;

private:
	enum : uint16
	{
		RouteId_ExecutionStart,
		RouteId_ExecutionResume,
		RouteId_ExecutionSuspend,
		RouteId_ExecutionWake,
		RouteId_ExecutionEnd,
	};

	FQueryTraceModel& Model;
};

// Reads the whole trace file into the model. False, with OutError set, if the file cannot be opened.
bool LoadQueryTraceFile(const FString& FileName, FQueryTraceModel& Model, FString& OutError);
