// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CallstackFormatting.h"

// TraceServices
#include "TraceServices/Model/Callstack.h"
#include "TraceServices/Model/Modules.h"

// TraceInsights
#include "Insights/InsightsManager.h"

#define LOCTEXT_NAMESPACE "UE::Insights::CallstackFormatting"

namespace UE::Insights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

FText GetCallstackNotAvailableString()
{
	return LOCTEXT("UnknownCallstack", "Unknown Callstack");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText GetNoCallstackString()
{
	return LOCTEXT("NoCallstackRecorded", "No Callstack Recorded");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText GetEmptyCallstackString()
{
	return LOCTEXT("EmptyCallstack", "Empty Callstack");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FormatStackFrame(const TraceServices::FStackFrame& Frame, FStringBuilderBase& OutString, EStackFrameFormatFlags FormatFlags)
{
	using namespace TraceServices;

	// The caller can pass a string that already has text (ex.: the previous stack frames),
	// so a separator is only added after text appended by this call.
	const int32 StartLen = OutString.Len();

	const bool bIsMultiline = EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Multiline);

	const ESymbolQueryResult Result = Frame.Symbol->GetResult();
	switch (Result)
	{
		case ESymbolQueryResult::OK:
			if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Module))
			{
				OutString.Append(Frame.Symbol->Module);
			}
			if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Symbol))
			{
				if (OutString.Len() > StartLen)
				{
					OutString.AppendChar(bIsMultiline ? TEXT('\n') : TEXT('!'));
				}
				OutString.Append(Frame.Symbol->Name);
			}
			if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::File | EStackFrameFormatFlags::Line))
			{
				if (OutString.Len() > StartLen)
				{
					OutString.AppendChar(bIsMultiline ? TEXT('\n') : TEXT(' '));
				}
				if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::File))
				{
					FString UsablePath;
					FInsightsManager::Get()->GetSourceFilePathHelper().GetUsableFilePath(Frame.Symbol->File, UsablePath);
					OutString.Append(UsablePath);
				}
				if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Line))
				{
					OutString.Appendf(TEXT("(%u)"), Frame.Symbol->Line);
				}
			}
			break;

		case ESymbolQueryResult::NotLoaded:
		case ESymbolQueryResult::Mismatch:
		case ESymbolQueryResult::NotFound:
		case ESymbolQueryResult::NoModule:
			if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Module))
			{
				OutString.Append(Frame.Symbol->Module);
			}
			if (EnumHasAnyFlags(FormatFlags, EStackFrameFormatFlags::Symbol))
			{
				if (OutString.Len() > StartLen)
				{
					OutString.AppendChar(bIsMultiline ? TEXT('\n') : TEXT('!'));
				}
				if (Frame.Addr == 0)
				{
					OutString.Append(TEXT("0x00000000"));
				}
				else
				{
					OutString.Appendf(TEXT("0x%llX"), Frame.Addr);
				}
			}
			// Adds the query result (reason for symbol resolving failure).
			{
				if (OutString.Len() > StartLen)
				{
					OutString.AppendChar(bIsMultiline ? TEXT('\n') : TEXT(' '));
				}
				OutString.Appendf(TEXT("(%s)"), QueryResultToString((Result)));
			}
			break;

		case ESymbolQueryResult::Pending:
		default:
			OutString.Append(QueryResultToString(Result));
			break;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights

#undef LOCTEXT_NAMESPACE
