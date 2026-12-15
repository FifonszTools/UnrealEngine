// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Insights/TimingProfiler/ViewModels/VerseCallSites.h"

#include "CborReader.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/PathViews.h"
#include "Serialization/MemoryReader.h"
#include "Textures/SlateIcon.h"

// TraceServices
#include "TraceServices/Model/AnalysisSession.h"

// TraceInsights
#include "Insights/Common/SourceFileOpenHelper.h"
#include "Insights/InsightsManager.h"
#include "Insights/InsightsStyle.h"
#include "Insights/TimingProfiler/ViewModels/TimerNode.h"
#include "Insights/TimingProfiler/ViewModels/VerseTimerName.h"

#define LOCTEXT_NAMESPACE "UE::Insights::TimingProfiler::VerseCallSites"

namespace UE::Insights::TimingProfiler
{

namespace
{

// The names FVerseAnalyzer gives the leaf of each native and bytecode sample.
constexpr FStringView NativeLeafName = TEXTVIEW(">native");
constexpr FStringView BytecodeLeafName = TEXTVIEW(">bytecode");

constexpr int32 MaxMenuCallSites = 20;

void SortVerseCallSites(TArray<FVerseCallSite>& CallSites)
{
	CallSites.Sort([](const FVerseCallSite& A, const FVerseCallSite& B)
	{
		if (A.SampleCount != B.SampleCount)
		{
			return A.SampleCount > B.SampleCount;
		}
		if (A.CallerTimerId != B.CallerTimerId)
		{
			return A.CallerTimerId < B.CallerTimerId;
		}
		return A.Line < B.Line;
	});
}

struct FVerseSourceMenuRow
{
	FString CallerName;
	FText Name;
	FText Samples;
	FString File;
	uint32 Line = 0;
	FText DisabledReason;
	FSourceFileMenuInfo SourceFile;
};

FText MakeFileAndLineText(FStringView File, uint32 Line)
{
	const FText FileText = FText::FromStringView(File);
	return Line != 0
		? FText::Format(LOCTEXT("CallSite_FileAndLine", "{0} ({1})"), FileText, FText::AsNumber(Line, &FNumberFormattingOptions::DefaultNoGrouping()))
		: FileText;
}

// Call it in a session read scope.
FVerseSourceMenuRow MakeCallSiteRow(const TraceServices::ITimingProfilerTimerReader& TimerReader, uint32 CallerTimerId, uint32 Line)
{
	FVerseSourceMenuRow Row;
	Row.Line = Line;

	// NoCaller is never looked up: GetTimer reads ids with the top bit set as metadata ids.
	if (CallerTimerId != TraceServices::FVerseNativeCallSite::NoCaller)
	{
		if (const TraceServices::FTimingProfilerTimer* Caller = TimerReader.GetTimer(CallerTimerId))
		{
			if (Caller->Name)
			{
				Row.CallerName = FString(GetVerseTimerDisplayName(Caller->Name, FInsightsManager::Get()->GetSettings().GetVerseTimerNameDisplayMode()));
			}
			if (Caller->File)
			{
				Row.File = Caller->File;
			}
		}
	}
	else
	{
		Row.CallerName = LOCTEXT("NoCaller", "(no caller)").ToString();
	}
	Row.Name = MakeVerseSourceName(Row.CallerName, Row.File, Line);

	if (CallerTimerId == TraceServices::FVerseNativeCallSite::NoCaller)
	{
		Row.DisabledReason = LOCTEXT("NoCaller_Reason", "The native function was alone on the sampled call stack, so the samples don't show its caller.");
	}
	else if (Row.File.IsEmpty())
	{
		Row.DisabledReason = LOCTEXT("NoFile_Reason", "The trace has no source file for the caller.");
	}
	else if (Line == 0)
	{
		Row.DisabledReason = LOCTEXT("NoLine_Reason", "The trace has no line for this call.");
	}
	return Row;
}

void ResolveSourceFiles(TArrayView<FVerseSourceMenuRow> Rows)
{
	TMap<FString, FSourceFileMenuInfo> SourceFiles;
	for (FVerseSourceMenuRow& Row : Rows)
	{
		if (!Row.DisabledReason.IsEmpty())
		{
			continue;
		}
		const FSourceFileMenuInfo* SourceFile = SourceFiles.Find(Row.File);
		if (!SourceFile)
		{
			SourceFile = &SourceFiles.Add(Row.File, GetSourceFileMenuInfo(Row.File));
		}
		Row.SourceFile = *SourceFile;
		Row.DisabledReason = SourceFile->CannotOpenReason;
	}
}

void AddDisabledMenuEntry(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTip)
{
	MenuBuilder.AddMenuEntry(Label, ToolTip, FSlateIcon(), FUIAction(FExecuteAction(), FCanExecuteAction::CreateLambda([]() { return false; })));
}

void AddSourceMenuEntry(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTipHead, const FVerseSourceMenuRow& Row)
{
	TArray<FText> ToolTipLines;
	if (!ToolTipHead.IsEmpty())
	{
		ToolTipLines.Add(ToolTipHead);
	}
	if (!Row.File.IsEmpty())
	{
		ToolTipLines.Add(MakeFileAndLineText(Row.File, Row.Line));
	}
	if (!Row.DisabledReason.IsEmpty())
	{
		ToolTipLines.Add(Row.DisabledReason);
	}
	const FText ToolTip = FText::Join(FText::FromString(TEXT("\n")), ToolTipLines);

	if (!Row.DisabledReason.IsEmpty())
	{
		AddDisabledMenuEntry(MenuBuilder, Label, ToolTip);
		return;
	}
	AddOpenSourceFileMenuEntry(MenuBuilder, Label, ToolTip, Row.File, Row.Line, Row.SourceFile);
}

void AddVerseCallSiteMenuEntries(FMenuBuilder& MenuBuilder, uint32 NativeTimerId, const TArray<FVerseCallSite>& CallSites)
{
	uint32 TotalSampleCount = 0;
	for (const FVerseCallSite& CallSite : CallSites)
	{
		TotalSampleCount += CallSite.SampleCount;
	}

	TArray<FVerseSourceMenuRow> Rows;
	FString NativeName;
	{
		TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
		const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = Session.IsValid() ? TraceServices::ReadTimingProfilerProvider(*Session.Get()) : nullptr;
		if (!TimingProfilerProvider)
		{
			return;
		}

		TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
		const TraceServices::ITimingProfilerTimerReader& TimerReader = TimingProfilerProvider->GetTimerReader();
		if (const TraceServices::FTimingProfilerTimer* Native = TimerReader.GetTimer(NativeTimerId); Native && Native->Name)
		{
			NativeName = FString(GetVerseTimerDisplayName(Native->Name, FInsightsManager::Get()->GetSettings().GetVerseTimerNameDisplayMode()));
		}
		const int32 NumRows = FMath::Min(CallSites.Num(), MaxMenuCallSites);
		for (int32 Index = 0; Index < NumRows; ++Index)
		{
			FVerseSourceMenuRow& Row = Rows.Add_GetRef(MakeCallSiteRow(TimerReader, CallSites[Index].CallerTimerId, CallSites[Index].Line));
			Row.Samples = MakeVerseCallSiteSamplesText(CallSites[Index].SampleCount, TotalSampleCount);
		}
	}
	if (Rows.Num() == 1)
	{
		ResolveSourceFiles(Rows);
		const FVerseSourceMenuRow& Row = Rows[0];
		const FText Label = Row.DisabledReason.IsEmpty()
			? FText::Format(LOCTEXT("OpenCallSiteIn", "Open Call Site in {0}"), Row.SourceFile.EditorName)
			: LOCTEXT("OpenCallSite", "Open Call Site");
		AddSourceMenuEntry(MenuBuilder, Label, FText::Format(LOCTEXT("CallSite_NameAndSamples", "{0} - {1}"), Row.Name, Row.Samples), Row);
		return;
	}

	const int32 NumMore = CallSites.Num() - Rows.Num();
	MenuBuilder.AddSubMenu(
		LOCTEXT("OpenCallSite", "Open Call Site"),
		FText::Format(LOCTEXT("OpenCallSite_Desc", "The lines that called {0}, most sampled first."), FText::FromString(NativeName)),
		FNewMenuDelegate::CreateLambda([Rows = MoveTemp(Rows), NumMore](FMenuBuilder& SubMenuBuilder)
		{
			// The rows can come from many files, so they are looked up only when the submenu opens.
			TArray<FVerseSourceMenuRow> ResolvedRows = Rows;
			ResolveSourceFiles(ResolvedRows);
			for (const FVerseSourceMenuRow& Row : ResolvedRows)
			{
				AddSourceMenuEntry(SubMenuBuilder, FText::Format(LOCTEXT("CallSite_NameAndSamples", "{0} - {1}"), Row.Name, Row.Samples), FText::GetEmpty(), Row);
			}
			if (NumMore > 0)
			{
				AddDisabledMenuEntry(
					SubMenuBuilder,
					FText::Format(LOCTEXT("MoreCallSites", "{0} more {0}|plural(one=call site,other=call sites)"), NumMore),
					LOCTEXT("MoreCallSites_Desc", "Only the most sampled call sites are listed."));
			}
		}),
		false,
		FSlateIcon(FInsightsStyle::GetStyleSetName(), "MainFrame.OpenSourceCodeEditor"));
}

} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////
// FVerseCallSiteTable
////////////////////////////////////////////////////////////////////////////////////////////////////

FVerseCallSiteTable FVerseCallSiteTable::Build(const TraceServices::ITimingProfilerProvider& Provider, double StartTime, double EndTime)
{
	FVerseCallSiteTable Table;

	TArray<uint32> Counts;
	Provider.CountVerseNativeCallSamples(StartTime, EndTime, Counts);
	for (int32 CallSiteId = 0; CallSiteId < Counts.Num(); ++CallSiteId)
	{
		if (Counts[CallSiteId] == 0)
		{
			continue;
		}
		if (const TraceServices::FVerseNativeCallSite* CallSite = Provider.GetVerseNativeCallSite(static_cast<uint32>(CallSiteId)))
		{
			Table.CallSitesByNative.FindOrAdd(CallSite->NativeTimerId).Add(FVerseCallSite{
				.CallerTimerId = CallSite->CallerTimerId,
				.Line = CallSite->Line,
				.SampleCount = Counts[CallSiteId],
			});
		}
	}

	for (TPair<uint32, TArray<FVerseCallSite>>& Pair : Table.CallSitesByNative)
	{
		SortVerseCallSites(Pair.Value);
	}

	return Table;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TConstArrayView<FVerseCallSite> FVerseCallSiteTable::GetCallSites(uint32 NativeTimerId) const
{
	const TArray<FVerseCallSite>* CallSites = CallSitesByNative.Find(NativeTimerId);
	return CallSites ? TConstArrayView<FVerseCallSite>(*CallSites) : TConstArrayView<FVerseCallSite>();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TArray<uint32> FVerseCallSiteTable::GetNativeTimerIds() const
{
	TArray<uint32> NativeTimerIds;
	CallSitesByNative.GenerateKeyArray(NativeTimerIds);
	return NativeTimerIds;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TArray<FVerseCallSite> MakeVerseCallSites(const TraceServices::ITimingProfilerProvider& Provider, TConstArrayView<TraceServices::FVerseNativeCallSiteSampleCount> Counts)
{
	TArray<FVerseCallSite> CallSites;
	CallSites.Reserve(Counts.Num());
	for (const TraceServices::FVerseNativeCallSiteSampleCount& Count : Counts)
	{
		if (const TraceServices::FVerseNativeCallSite* CallSite = Provider.GetVerseNativeCallSite(Count.CallSiteId))
		{
			CallSites.Add(FVerseCallSite{
				.CallerTimerId = CallSite->CallerTimerId,
				.Line = CallSite->Line,
				.SampleCount = Count.SampleCount,
			});
		}
	}
	SortVerseCallSites(CallSites);
	return CallSites;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsVerseNativeTimer(const TraceServices::ITimingProfilerProvider& Provider, uint32 TimerId)
{
	const uint32 NumCallSites = Provider.GetVerseNativeCallSiteCount();
	for (uint32 CallSiteId = 0; CallSiteId < NumCallSites; ++CallSiteId)
	{
		const TraceServices::FVerseNativeCallSite* CallSite = Provider.GetVerseNativeCallSite(CallSiteId);
		if (CallSite && CallSite->NativeTimerId == TimerId)
		{
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsVerseNativeLeaf(const TraceServices::FTimingProfilerTimer& Timer)
{
	return Timer.Type == TraceServices::ETimingProfilerTimerType::VerseSampling && Timer.Name && NativeLeafName.Equals(Timer.Name);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsVerseBytecodeLeaf(const TraceServices::FTimingProfilerTimer& Timer)
{
	return Timer.Type == TraceServices::ETimingProfilerTimerType::VerseSampling && Timer.Name && BytecodeLeafName.Equals(Timer.Name);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

uint32 ReadVerseSampleLine(TArrayView<const uint8> Metadata)
{
	FMemoryReaderView MemoryReader(Metadata);
	FCborReader CborReader(&MemoryReader, ECborEndianness::StandardCompliant);
	FCborContext Context;
	if (!CborReader.ReadNext(Context) || Context.MajorType() != ECborCode::Map)
	{
		return 0;
	}
	while (CborReader.ReadNext(Context) && Context.IsString())
	{
		const bool bIsLine = FAnsiStringView(Context.AsCString(), static_cast<int32>(Context.AsLength())).Equals("Line");
		if (!CborReader.ReadNext(Context))
		{
			break;
		}
		if (bIsLine)
		{
			return Context.MajorType() == ECborCode::Uint ? static_cast<uint32>(Context.AsUInt()) : 0;
		}
	}
	return 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FVerseSpanCallSite FindVerseCallSiteInSpan(const TraceServices::ITimingProfilerProvider& Provider, double StartTime, double EndTime, uint32 NativeDepth)
{
	FVerseSpanCallSite Found;
	int32 NumVisited = 0;
	Provider.EnumerateVerseSamplePoints(StartTime, EndTime,
		[&Provider, &Found, &NumVisited, StartTime, NativeDepth](const TraceServices::FVerseSamplePoint& SamplePoint)
		{
			if (++NumVisited > FVerseSpanCallSite::MaxSamplePoints)
			{
				Found.bSampleLimitReached = true;
				return TraceServices::EEnumerateResult::Stop;
			}

			// With RunningSince, a sample's events end at its time, so the sample at the start belongs to the span before.
			if (SamplePoint.Time <= StartTime || SamplePoint.NativeDepth != NativeDepth)
			{
				return TraceServices::EEnumerateResult::Continue;
			}
			const TraceServices::FVerseNativeCallSite* CallSite = Provider.GetVerseNativeCallSite(SamplePoint.NativeCallSiteId);
			if (!CallSite)
			{
				return TraceServices::EEnumerateResult::Continue;
			}

			Found.CallSite = *CallSite;
			return TraceServices::EEnumerateResult::Stop;
		});

	return Found;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText MakeVerseSourceName(FStringView Name, FStringView File, uint32 Line)
{
	if (File.IsEmpty())
	{
		return FText::FromStringView(Name);
	}
	return FText::Format(LOCTEXT("CallSite_Name", "{0} - {1}"), FText::FromStringView(Name), MakeFileAndLineText(FPathViews::GetCleanFilename(File), Line));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText MakeVerseCallSiteSamplesText(uint32 SampleCount, uint32 TotalSampleCount)
{
	FNumberFormattingOptions PercentFormatting;
	PercentFormatting.MaximumFractionalDigits = 1;
	const double Share = TotalSampleCount > 0 ? static_cast<double>(SampleCount) / static_cast<double>(TotalSampleCount) : 0.0;
	return FText::Format(LOCTEXT("CallSite_Samples", "{0} {0}|plural(one=sample,other=samples) ({1})"), SampleCount, FText::AsPercent(Share, &PercentFormatting));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddTimerNodeSourceMenuEntry(FMenuBuilder& MenuBuilder, TSharedPtr<const FUICommandInfo> OpenSourceCommand, const FTimerNode* Node)
{
	if (Node && !Node->GetVerseCallSites().IsEmpty())
	{
		AddVerseCallSiteMenuEntries(MenuBuilder, Node->GetTimerId(), Node->GetVerseCallSites());
		return;
	}

	FString File;
	uint32 Line = 0;
	const bool bIsValidSource = Node && Node->GetSourceFileAndLine(File, Line);
	AddOpenSourceMenuEntry(MenuBuilder, OpenSourceCommand, bIsValidSource, File, Line);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool GetVerseCallSiteSourceText(const FTimerNode& Node, FText& OutSourcePrefix, FText& OutSourceSuffix)
{
	const TArray<FVerseCallSite>& CallSites = Node.GetVerseCallSites();
	if (CallSites.IsEmpty())
	{
		return false;
	}

	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = Session.IsValid() ? TraceServices::ReadTimingProfilerProvider(*Session.Get()) : nullptr;
	if (!TimingProfilerProvider)
	{
		return false;
	}

	FVerseSourceMenuRow Row;
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
		Row = MakeCallSiteRow(TimingProfilerProvider->GetTimerReader(), CallSites[0].CallerTimerId, CallSites[0].Line);
	}

	OutSourcePrefix = FText::Format(LOCTEXT("CalledFrom", "Called from {0}"), FText::FromString(Row.CallerName));

	const FText Location = Row.File.IsEmpty()
		? LOCTEXT("NoSourceLocation", "(no source location)")
		: MakeFileAndLineText(FPathViews::GetCleanFilename(Row.File), Row.Line);
	OutSourceSuffix = CallSites.Num() > 1
		? FText::Format(LOCTEXT("CallSite_AndMore", "{0} and {1} more {1}|plural(one=call site,other=call sites)"), Location, CallSites.Num() - 1)
		: Location;
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FString GetVerseSpanCallSiteText(const TraceServices::ITimingProfilerProvider& Provider, const FVerseSpanCallSite& SpanCallSite)
{
	if (SpanCallSite.CallSite.IsSet())
	{
		return MakeCallSiteRow(Provider.GetTimerReader(), SpanCallSite.CallSite->CallerTimerId, SpanCallSite.CallSite->Line).Name.ToString();
	}
	if (SpanCallSite.bSampleLimitReached)
	{
		return FText::Format(LOCTEXT("SampleLimitReached", "(not in the first {0} samples)"), FVerseSpanCallSite::MaxSamplePoints).ToString();
	}
	return FString();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddVerseSpanCallSiteMenuSection(FMenuBuilder& MenuBuilder, const FVerseSpanCallSite& SpanCallSite)
{
	if (SpanCallSite.CallSite.IsSet())
	{
		TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
		const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = Session.IsValid() ? TraceServices::ReadTimingProfilerProvider(*Session.Get()) : nullptr;
		if (!TimingProfilerProvider)
		{
			return;
		}

		FVerseSourceMenuRow Row;
		{
			TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
			Row = MakeCallSiteRow(TimingProfilerProvider->GetTimerReader(), SpanCallSite.CallSite->CallerTimerId, SpanCallSite.CallSite->Line);
		}
		ResolveSourceFiles(MakeArrayView(&Row, 1));

		MenuBuilder.BeginSection(TEXT("VerseCallSites"), LOCTEXT("VerseCallSites_Section", "Open Call Site"));
		AddSourceMenuEntry(MenuBuilder, Row.Name, FText::GetEmpty(), Row);
		MenuBuilder.EndSection();
	}
	else if (SpanCallSite.bSampleLimitReached)
	{
		MenuBuilder.BeginSection(TEXT("VerseCallSites"), LOCTEXT("VerseCallSites_Section", "Open Call Site"));
		AddDisabledMenuEntry(
			MenuBuilder,
			FText::Format(LOCTEXT("SpanSampleLimit", "Not in the first {0} samples"), FVerseSpanCallSite::MaxSamplePoints),
			LOCTEXT("SpanSampleLimit_Desc", "The event is long, so only its first samples were searched. Select its time range and use Open Call Site in the Timers panel to list its call sites."));
		MenuBuilder.EndSection();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddVerseSourceMenuSection(FMenuBuilder& MenuBuilder, const FVerseSourceLocation& Location)
{
	FVerseSourceMenuRow Row;
	Row.File = Location.File;
	Row.Line = Location.Line;
	Row.Name = MakeVerseSourceName(Location.FunctionName, Location.File, Location.Line);
	if (Row.File.IsEmpty())
	{
		Row.DisabledReason = LOCTEXT("NoFunctionFile_Reason", "The trace has no source file for this function.");
	}
	ResolveSourceFiles(MakeArrayView(&Row, 1));

	MenuBuilder.BeginSection(TEXT("VerseSource"), LOCTEXT("VerseSource_Section", "Open Source"));
	AddSourceMenuEntry(MenuBuilder, Row.Name, FText::GetEmpty(), Row);
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler

#undef LOCTEXT_NAMESPACE
