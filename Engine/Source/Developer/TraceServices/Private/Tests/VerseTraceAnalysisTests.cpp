// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Analyzers/VerseTraceAnalysis.h"
#include "AnalysisServicePrivate.h"
#include "CoreTypes.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Model/FramesPrivate.h"
#include "Model/TimingProfilerPrivate.h"
#include "Model/VerseNativeCallSites.h"
#include "Tests/TraceServicesTestNames.h"
#include "TraceServices/Containers/SlabAllocator.h"
#include "TraceServices/Model/Frames.h"

namespace UE::Insights::Automation
{

namespace VerseTraceAnalysisTests
{
	using FVerseAnalyzer = TraceServices::FVerseAnalyzer;
	using FSampleTiming = TraceServices::FVerseAnalyzer::FSampleTiming;
	using FSampleGap = TraceServices::FVerseAnalyzer::FSampleGap;

	// Linux sleeps about 1.1 ms between sample requests.
	constexpr double SleepGap = 0.0011;
	constexpr double Epsilon = 1.0e-9;

	FSampleTiming MakeSample(double Time, double RunningSinceTime, double InSleepGap = SleepGap)
	{
		FSampleTiming Sample;
		Sample.Time = Time;
		Sample.SleepGap = InSleepGap;
		Sample.RunningSinceTime = RunningSinceTime;
		Sample.bHasRunningSince = true;
		return Sample;
	}

	// A sample from a trace older than RunningSince.
	FSampleTiming MakeOldSample(double Time)
	{
		FSampleTiming Sample;
		Sample.Time = Time;
		return Sample;
	}

	FSampleGap ComputeGap(FAutomationTestBase& Test, const TCHAR* What, const FSampleTiming* Previous, const FSampleTiming& Next)
	{
		const FSampleGap Gap = FVerseAnalyzer::ComputeSampleGap(Previous, Next);
		if (Previous)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: previous sample ends at or after its time"), What), Gap.PreviousEndTime >= Previous->Time - Epsilon);
		}
		Test.TestTrue(FString::Printf(TEXT("%s: next sample starts at or after the previous end"), What), Gap.NextStartTime >= Gap.PreviousEndTime - Epsilon);
		Test.TestTrue(FString::Printf(TEXT("%s: next sample starts at or before its time"), What), Gap.NextStartTime <= Next.Time + Epsilon);
		return Gap;
	}

	// A session name in the automation transient folder: the session's analysis cache creates "<name>.ucache".
	FString MakeTestSessionPath()
	{
		IFileManager::Get().MakeDirectory(*FPaths::AutomationTransientDir(), true);
		return FPaths::Combine(FPaths::AutomationTransientDir(), FString::Printf(TEXT("VerseTraceAnalysisTest_%s.utrace"), *FGuid::NewGuid().ToString()));
	}

	// A row's child of a timer; an empty row, and a test error, when there is none.
	const TraceServices::FTimingProfilerButterflyNode& ChildOf(FAutomationTestBase& Test, const TraceServices::FTimingProfilerButterflyNode& Node, uint32 TimerId)
	{
		static const TraceServices::FTimingProfilerButterflyNode NoRow;
		for (const TraceServices::FTimingProfilerButterflyNode* Child : Node.Children)
		{
			if (Child->Timer && Child->Timer->Id == TimerId)
			{
				return *Child;
			}
		}
		Test.AddError(FString::Printf(TEXT("No child row of timer %u"), TimerId));
		return NoRow;
	}

	uint32 CountRowSamples(const TraceServices::ITimingProfilerButterfly& Butterfly, const TraceServices::FTimingProfilerButterflyNode& Row)
	{
		uint32 SampleCount = 0;
		for (const TraceServices::FVerseNativeCallSiteSampleCount& Count : Butterfly.GetVerseNativeCallSiteCounts(Row))
		{
			SampleCount += Count.SampleCount;
		}
		return SampleCount;
	}

	uint32 CountCallSiteSamples(const TraceServices::ITimingProfilerButterfly& Butterfly, const TraceServices::FTimingProfilerButterflyNode& Row, uint32 CallSiteId)
	{
		for (const TraceServices::FVerseNativeCallSiteSampleCount& Count : Butterfly.GetVerseNativeCallSiteCounts(Row))
		{
			if (Count.CallSiteId == CallSiteId)
			{
				return Count.SampleCount;
			}
		}
		return 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVerseSampleGapTest,
	TRACESERVICES_TEST_NAME("Verse.SampleGap"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseSampleGapTest::RunTest(const FString& Parameters)
{
	using namespace VerseTraceAnalysisTests;

	{
		// The context has run Verse since before the previous sample: the next one is drawn back to it, however late it
		// came, as when a 20 ms native call returns.
		const FSampleTiming Previous = MakeSample(10.0, 9.0);
		const FSampleGap Gap = ComputeGap(*this, TEXT("Same run"), &Previous, MakeSample(10.0011, 9.0));
		TestEqual(TEXT("Same run: previous end"), Gap.PreviousEndTime, 10.0, Epsilon);
		TestEqual(TEXT("Same run: next start"), Gap.NextStartTime, 10.0, Epsilon);
		TestTrue(TEXT("Same run: stacks shared"), Gap.bShareStack);

		const FSampleGap Long = ComputeGap(*this, TEXT("Long native call"), &Previous, MakeSample(10.0202, 9.0));
		TestEqual(TEXT("Long native call: next start"), Long.NextStartTime, 10.0, Epsilon);
		TestTrue(TEXT("Long native call: stacks shared"), Long.bShareStack);
	}
	{
		// The context left the VM after the previous sample and came back 0.2 ms before the next one: the sample stands for
		// one sleep, neither the 50 ms outside Verse nor only the 0.2 ms back in it.
		const FSampleTiming Previous = MakeSample(10.0, 9.99);
		const FSampleGap Gap = ComputeGap(*this, TEXT("Short run"), &Previous, MakeSample(10.0502, 10.05));
		TestEqual(TEXT("Short run: previous end"), Gap.PreviousEndTime, 10.0, Epsilon);
		TestEqual(TEXT("Short run: next start"), Gap.NextStartTime, 10.0491, Epsilon);
		TestFalse(TEXT("Short run: stacks not shared"), Gap.bShareStack);
	}
	{
		// A 20 ms native call at the start of a run is drawn from the start of the run.
		const FSampleTiming Previous = MakeSample(10.0, 9.99);
		const FSampleGap Gap = ComputeGap(*this, TEXT("Native call starting a run"), &Previous, MakeSample(10.07, 10.05));
		TestEqual(TEXT("Native call starting a run: previous end"), Gap.PreviousEndTime, 10.0, Epsilon);
		TestEqual(TEXT("Native call starting a run: next start"), Gap.NextStartTime, 10.05, Epsilon);
		TestFalse(TEXT("Native call starting a run: stacks not shared"), Gap.bShareStack);
	}
	{
		// A run that started less than a sleep after the previous sample isn't drawn before that sample.
		const FSampleTiming Previous = MakeSample(10.0, 9.99);
		const FSampleGap Gap = ComputeGap(*this, TEXT("Run right after a sample"), &Previous, MakeSample(10.001, 10.0004));
		TestEqual(TEXT("Run right after a sample: next start"), Gap.NextStartTime, 10.0, Epsilon);
		TestTrue(TEXT("Run right after a sample: stacks shared"), Gap.bShareStack);
	}
	{
		// The first sample starts like one in a new run, but not before the trace: a run that started before it has a
		// negative time.
		const FSampleGap Long = ComputeGap(*this, TEXT("First sample, long native call"), nullptr, MakeSample(10.0, 9.98));
		TestEqual(TEXT("First sample, long native call: next start"), Long.NextStartTime, 9.98, Epsilon);

		const FSampleGap Short = ComputeGap(*this, TEXT("First sample, short run"), nullptr, MakeSample(10.0, 9.9998));
		TestEqual(TEXT("First sample, short run: next start"), Short.NextStartTime, 9.9989, Epsilon);

		const FSampleGap BeforeTrace = ComputeGap(*this, TEXT("First sample, run before the trace"), nullptr, MakeSample(0.01, -1.0));
		TestEqual(TEXT("First sample, run before the trace: next start"), BeforeTrace.NextStartTime, 0.0, Epsilon);
	}
	{
		// A sample nobody requested has no sleep: in a new run, it reaches back to the start of the run.
		const FSampleTiming Previous = MakeSample(10.0, 9.99);
		const FSampleGap Gap = ComputeGap(*this, TEXT("Unrequested sample"), &Previous, MakeSample(10.021, 10.02, 0.0));
		TestEqual(TEXT("Unrequested sample: next start"), Gap.NextStartTime, 10.02, Epsilon);
		TestFalse(TEXT("Unrequested sample: stacks not shared"), Gap.bShareStack);
	}
	{
		// Traces without RunningSince keep a 2 ms sample width and share stacks across up to 3 ms.
		const FSampleTiming Previous = MakeOldSample(10.0);
		const FSampleGap Close = ComputeGap(*this, TEXT("Old trace, close"), &Previous, MakeOldSample(10.001));
		TestEqual(TEXT("Old trace, close: previous end"), Close.PreviousEndTime, 10.0005, Epsilon);
		TestEqual(TEXT("Old trace, close: next start"), Close.NextStartTime, 10.0005, Epsilon);
		TestTrue(TEXT("Old trace, close: stacks shared"), Close.bShareStack);

		const FSampleGap Far = ComputeGap(*this, TEXT("Old trace, far"), &Previous, MakeOldSample(10.01));
		TestEqual(TEXT("Old trace, far: previous end"), Far.PreviousEndTime, 10.001, Epsilon);
		TestEqual(TEXT("Old trace, far: next start"), Far.NextStartTime, 10.009, Epsilon);
		TestFalse(TEXT("Old trace, far: stacks not shared"), Far.bShareStack);
	}
	{
		TestEqual(TEXT("Last sample: ends at its time"), FVerseAnalyzer::ComputeLastSampleEndTime(MakeSample(5.0, 4.0)), 5.0, Epsilon);
		TestEqual(TEXT("Last sample: old trace"), FVerseAnalyzer::ComputeLastSampleEndTime(MakeOldSample(5.0)), 5.001, Epsilon);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVerseSharedStackTest,
	TRACESERVICES_TEST_NAME("Verse.SharedStack"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseSharedStackTest::RunTest(const FString& Parameters)
{
	using namespace VerseTraceAnalysisTests;

	// Outermost frame first; the innermost frame of a native sample is the native function.
	const TArray<uint32> Native = {1, 2, 3};
	const TArray<uint32> OtherNative = {1, 2, 4};
	const TArray<uint32> Caller = {1, 2};
	const TArray<uint32> Empty;

	TestEqual(TEXT("Same stack"), FVerseAnalyzer::ComputeSharedStackSize(Native, Native), 3);
	TestEqual(TEXT("Another native function"), FVerseAnalyzer::ComputeSharedStackSize(Native, OtherNative), 2);
	TestEqual(TEXT("Back in the caller"), FVerseAnalyzer::ComputeSharedStackSize(Native, Caller), 2);
	TestEqual(TEXT("Deeper"), FVerseAnalyzer::ComputeSharedStackSize(Caller, Native), 2);
	TestEqual(TEXT("Empty previous stack"), FVerseAnalyzer::ComputeSharedStackSize(Empty, Native), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVerseNativeCallSitesTest,
	TRACESERVICES_TEST_NAME("Verse.NativeCallSites"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseNativeCallSitesTest::RunTest(const FString& Parameters)
{
	using namespace TraceServices;

	FVerseNativeCallSites CallSites;
	const uint32 Line10 = CallSites.FindOrAdd(FVerseNativeCallSite{ .NativeTimerId = 7, .CallerTimerId = 3, .Line = 10 });
	const uint32 Line20 = CallSites.FindOrAdd(FVerseNativeCallSite{ .NativeTimerId = 7, .CallerTimerId = 3, .Line = 20 });
	const uint32 OtherCaller = CallSites.FindOrAdd(FVerseNativeCallSite{ .NativeTimerId = 7, .CallerTimerId = 4, .Line = 10 });
	const uint32 Alone = CallSites.FindOrAdd(FVerseNativeCallSite{ .NativeTimerId = 7 });
	TestEqual(TEXT("A known call site keeps its id"), CallSites.FindOrAdd(FVerseNativeCallSite{ .NativeTimerId = 7, .CallerTimerId = 3, .Line = 10 }), Line10);
	TestEqual(TEXT("Each native, caller and line is one call site"), CallSites.Num(), 4u);
	TestTrue(TEXT("Ids are distinct"), Line10 != Line20 && Line10 != OtherCaller && Line20 != OtherCaller && Alone != Line10);
	TestTrue(TEXT("A native alone on its stack has no caller"), CallSites.Find(Alone) && CallSites.Find(Alone)->CallerTimerId == FVerseNativeCallSite::NoCaller);
	TestNull(TEXT("An unknown id has no call site"), CallSites.Find(CallSites.Num()));
	TestNull(TEXT("The invalid id has no call site"), CallSites.Find(FVerseSamplePoint::InvalidNativeCallSiteId));

	TestFalse(TEXT("No leaf timer before any leaf metadata"), CallSites.GetLeafTimerId().IsSet());
	constexpr uint32 NativeLeaf = 42;
	CallSites.SetCallSiteOfMetadata(~0u, NativeLeaf, Line10);
	CallSites.SetCallSiteOfMetadata(~1u, NativeLeaf, OtherCaller);
	TestTrue(TEXT("The leaf timer of the metadata"), CallSites.GetLeafTimerId().IsSet() && *CallSites.GetLeafTimerId() == NativeLeaf);
	TestEqual(TEXT("A leaf's metadata finds its call site"), CallSites.FindCallSiteIdOfMetadata(~0u), Line10);
	TestEqual(TEXT("Another leaf's metadata finds its call site"), CallSites.FindCallSiteIdOfMetadata(~1u), OtherCaller);
	TestEqual(TEXT("Unknown metadata finds no call site"), CallSites.FindCallSiteIdOfMetadata(~2u), FVerseSamplePoint::InvalidNativeCallSiteId);
	TestEqual(TEXT("A plain timer id finds no call site"), CallSites.FindCallSiteIdOfMetadata(0u), FVerseSamplePoint::InvalidNativeCallSiteId);

	// Page size 2, so a range crosses pages.
	FSlabAllocator Allocator(64 << 10);
	TPagedArray<FVerseSamplePoint> Points(Allocator, 2);
	auto AddPoint = [&Points](double Time, EVerseSampleType Type, uint32 CallSiteId)
	{
		Points.EmplaceBack(FVerseSamplePoint{ .Time = Time, .Type = Type, .NativeCallSiteId = CallSiteId });
	};
	AddPoint(1.0, EVerseSampleType::Native, Line10);
	AddPoint(2.0, EVerseSampleType::Bytecode, FVerseSamplePoint::InvalidNativeCallSiteId);
	AddPoint(3.0, EVerseSampleType::Native, Line20);
	AddPoint(4.0, EVerseSampleType::Native, Line10);
	AddPoint(5.0, EVerseSampleType::Native, OtherCaller);

	TArray<uint32> Counts;
	CallSites.CountSamples(Points, 0.0, 10.0, Counts);
	TestEqual(TEXT("Whole range: one count per call site"), Counts.Num(), 4);
	if (Counts.Num() == 4)
	{
		TestEqual(TEXT("Whole range: line 10"), Counts[Line10], 2u);
		TestEqual(TEXT("Whole range: line 20"), Counts[Line20], 1u);
		TestEqual(TEXT("Whole range: other caller"), Counts[OtherCaller], 1u);
		TestEqual(TEXT("Whole range: bytecode samples aren't counted"), Counts[Alone], 0u);
	}

	CallSites.CountSamples(Points, 1.0, 4.0, Counts);
	if (TestEqual(TEXT("Range: one count per call site"), Counts.Num(), 4))
	{
		TestEqual(TEXT("Range: a sample at the start belongs to the span before"), Counts[Line10], 1u);
		TestEqual(TEXT("Range: a sample at the end is in"), Counts[Line20], 1u);
		TestEqual(TEXT("Range: a sample after the end is out"), Counts[OtherCaller], 0u);
	}

	CallSites.CountSamples(Points, 5.0, 10.0, Counts);
	TestEqual(TEXT("After the last sample: nothing"), Counts[OtherCaller], 0u);
	CallSites.CountSamples(Points, 4.0, 4.0, Counts);
	TestEqual(TEXT("Empty range: nothing"), Counts[Line10], 0u);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseNativeCallSiteCountsTest, GetTraceServicesUnitTestBaseName() + TEXT("Verse.NativeCallSiteCounts"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseNativeCallSiteCountsTest::RunTest(const FString& Parameters)
{
	using namespace TraceServices;

	FTimingProfilerTimer NativeLeaf;
	FTimingProfilerTimer BytecodeLeaf;
	const FTimingProfilerButterflyNode LeafA{ .Timer = &NativeLeaf };
	const FTimingProfilerButterflyNode LeafB{ .Timer = &NativeLeaf };
	const FTimingProfilerButterflyNode LeafWithoutCallSites{ .Timer = &NativeLeaf };
	const FTimingProfilerButterflyNode Bytecode{ .Timer = &BytecodeLeaf };
	const FTimingProfilerButterflyNode Row;
	const FTimingProfilerButterflyNode OtherRow;

	FVerseNativeCallSiteCounts Counts(&NativeLeaf);
	Counts.AddLeafSample(&LeafA, 3);
	Counts.AddLeafSample(&LeafA, 3);
	Counts.AddLeafSample(&LeafB, 3);
	Counts.AddLeafSample(&LeafB, 5);
	Counts.AddLeafSample(&Bytecode, 7);
	Counts.MergeLeafIntoRow(&LeafA, &Row);
	Counts.MergeLeafIntoRow(&LeafB, &Row);
	Counts.MergeLeafIntoRow(&Bytecode, &Row);
	Counts.MergeLeafIntoRow(&LeafWithoutCallSites, &OtherRow);

	const TConstArrayView<FVerseNativeCallSiteSampleCount> RowCounts = Counts.GetRowCounts(Row);
	auto CountOf = [&RowCounts](uint32 CallSiteId)
	{
		const FVerseNativeCallSiteSampleCount* Count = RowCounts.FindByPredicate([CallSiteId](const FVerseNativeCallSiteSampleCount& Each) { return Each.CallSiteId == CallSiteId; });
		return Count ? Count->SampleCount : 0u;
	};
	TestEqual(TEXT("A row has one count per call site of its leaves"), RowCounts.Num(), 2);
	TestEqual(TEXT("Two leaves' samples of one call site add up"), CountOf(3), 3u);
	TestEqual(TEXT("Another call site"), CountOf(5), 1u);
	TestEqual(TEXT("Nodes of another timer aren't merged"), CountOf(7), 0u);
	TestTrue(TEXT("A leaf without call sites adds nothing"), Counts.GetRowCounts(OtherRow).IsEmpty());
	TestTrue(TEXT("Leaves aren't rows"), Counts.GetRowCounts(LeafA).IsEmpty());

	const FTimingProfilerButterflyNode SingleCallSiteRow;
	Counts.MergeLeafIntoRow(&LeafA, &SingleCallSiteRow);
	const TConstArrayView<FVerseNativeCallSiteSampleCount> SingleCallSiteCounts = Counts.GetRowCounts(SingleCallSiteRow);
	TArray<FTimingProfilerButterflyNode> LaterRows;
	LaterRows.SetNum(256);
	for (const FTimingProfilerButterflyNode& LaterRow : LaterRows)
	{
		Counts.MergeLeafIntoRow(&LeafB, &LaterRow);
	}
	if (TestTrue(TEXT("A row's view stays valid while rows are added"), SingleCallSiteCounts.GetData() == Counts.GetRowCounts(SingleCallSiteRow).GetData()))
	{
		TestTrue(TEXT("A row's view keeps its counts"), SingleCallSiteCounts.Num() == 1 && SingleCallSiteCounts[0].CallSiteId == 3 && SingleCallSiteCounts[0].SampleCount == 2);
	}

	FVerseNativeCallSiteCounts NoLeafTimer;
	NoLeafTimer.AddLeafSample(&LeafA, 3);
	NoLeafTimer.MergeLeafIntoRow(&LeafA, &Row);
	TestTrue(TEXT("Without a leaf timer, nothing is merged"), NoLeafTimer.GetRowCounts(Row).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSampleMetadataTest, GetTraceServicesUnitTestBaseName() + TEXT("Verse.SampleMetadata"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseSampleMetadataTest::RunTest(const FString& Parameters)
{
	using namespace TraceServices;
	using namespace VerseTraceAnalysisTests;

	const FString SessionPath = MakeTestSessionPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*FPaths::SetExtension(SessionPath, TEXT(".ucache")));
	};
	FAnalysisSession Session(0, *SessionPath, nullptr);
	FTimingProfilerProvider Provider(Session);
	FVerseAnalyzer Analyzer(Session, Provider);

	FAnalysisSessionEditScope _(Session);
	const uint32 BytecodeLeaf = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">bytecode"));
	const uint32 NativeLeaf = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">native"));
	const uint32 Native = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("N"));
	const uint32 Caller = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("F"));
	const uint32 OtherCaller = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("G"));
	const uint32 CallSite = Provider.AddVerseNativeCallSite(FVerseNativeCallSite{ .NativeTimerId = Native, .CallerTimerId = Caller, .Line = 5 });
	const uint32 OtherCallSite = Provider.AddVerseNativeCallSite(FVerseNativeCallSite{ .NativeTimerId = Native, .CallerTimerId = OtherCaller, .Line = 5 });
	constexpr uint32 NoCallSite = FVerseSamplePoint::InvalidNativeCallSiteId;

	const uint32 Bytecode = Analyzer.GetOrAddSampleMetadata(BytecodeLeaf, NoCallSite, 12, 7);
	TestTrue(TEXT("A metadata timer id"), int32(Bytecode) < 0);
	TestEqual(TEXT("The same bytecode sample shares its metadata"), Analyzer.GetOrAddSampleMetadata(BytecodeLeaf, NoCallSite, 12, 7), Bytecode);
	TestNotEqual(TEXT("Another offset"), Analyzer.GetOrAddSampleMetadata(BytecodeLeaf, NoCallSite, 13, 7), Bytecode);
	TestNotEqual(TEXT("Another line"), Analyzer.GetOrAddSampleMetadata(BytecodeLeaf, NoCallSite, 12, 8), Bytecode);
	TestNotEqual(TEXT("Another leaf timer"), Analyzer.GetOrAddSampleMetadata(NativeLeaf, NoCallSite, 12, 7), Bytecode);

	const uint32 NativeCall = Analyzer.GetOrAddSampleMetadata(NativeLeaf, CallSite, 12, 5);
	TestEqual(TEXT("The same native call shares its metadata"), Analyzer.GetOrAddSampleMetadata(NativeLeaf, CallSite, 12, 5), NativeCall);
	TestNotEqual(TEXT("Another call site with the same offset and line"), Analyzer.GetOrAddSampleMetadata(NativeLeaf, OtherCallSite, 12, 5), NativeCall);

	TestEqual(TEXT("The metadata belongs to its leaf timer"), Provider.GetOriginalTimerIdFromMetadata(NativeCall), NativeLeaf);
	// The CBOR map {"Offset": 12, "Line": 5}; FCborWriter writes C string keys as byte strings.
	const uint8 ExpectedPayload[] = { 0xA2, 0x46, 'O', 'f', 'f', 's', 'e', 't', 0x0C, 0x44, 'L', 'i', 'n', 'e', 0x05 };
	const TArrayView<const uint8> Payload = Provider.GetMetadata(NativeCall);
	TestTrue(TEXT("The payload is {Offset, Line}"), Payload.Num() == UE_ARRAY_COUNT(ExpectedPayload) && FMemory::Memcmp(Payload.GetData(), ExpectedPayload, sizeof(ExpectedPayload)) == 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseButterflyCallSitesTest, GetTraceServicesUnitTestBaseName() + TEXT("Verse.ButterflyCallSites"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FVerseButterflyCallSitesTest::RunTest(const FString& Parameters)
{
	using namespace TraceServices;
	using namespace VerseTraceAnalysisTests;

	const FString SessionPath = MakeTestSessionPath();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*FPaths::SetExtension(SessionPath, TEXT(".ucache")));
	};
	FAnalysisSession Session(0, *SessionPath, nullptr);
	FTimingProfilerProvider Provider(Session);
	FVerseAnalyzer Analyzer(Session, Provider);
	TSharedPtr<FFrameProvider> FrameProvider = MakeShared<FFrameProvider>(Session);
	Session.AddProvider(GetFrameProviderName(), FrameProvider);

	uint32 F = 0, G = 0, N = 0, NativeLeaf = 0, BytecodeLeaf = 0, CallSiteF5 = 0, CallSiteG9 = 0;
	{
		FAnalysisSessionEditScope _(Session);
		F = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("F"));
		G = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("G"));
		N = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW("N"));
		NativeLeaf = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">native"));
		BytecodeLeaf = Provider.AddTimer(ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">bytecode"));
		CallSiteF5 = Provider.AddVerseNativeCallSite(FVerseNativeCallSite{ .NativeTimerId = N, .CallerTimerId = F, .Line = 5 });
		CallSiteG9 = Provider.AddVerseNativeCallSite(FVerseNativeCallSite{ .NativeTimerId = N, .CallerTimerId = G, .Line = 9 });
		const uint32 NativeF5 = Analyzer.GetOrAddSampleMetadata(NativeLeaf, CallSiteF5, 1, 5);
		const uint32 NativeG9 = Analyzer.GetOrAddSampleMetadata(NativeLeaf, CallSiteG9, 2, 9);
		const uint32 Bytecode = Analyzer.GetOrAddSampleMetadata(BytecodeLeaf, FVerseSamplePoint::InvalidNativeCallSiteId, 3, 7);

		IEditableTimeline<FTimingProfilerEvent>& Timeline = *Provider.GetVerseEditableTimeline();
		auto Begin = [&Timeline](double Time, uint32 TimerIndex)
		{
			Timeline.AppendBeginEvent(Time, FTimingProfilerEvent{ .TimerIndex = TimerIndex });
		};
		auto Leaf = [&Timeline, &Begin](double Time, uint32 TimerIndex)
		{
			Begin(Time, TimerIndex);
			Timeline.AppendEndEvent(Time + 1.0);
		};

		// F -> N with two samples at line 5, F's own bytecode, then F -> N -> G -> N: the inner N is called from G at line 9 and
		// folds onto the outer N's node; the outer N ends with a native sample traced without a line. The timeline stores a begin
		// as a negative time, so nothing begins at 0.
		Begin(0.5, F);
			Begin(1.0, N); Leaf(1.0, NativeF5); Leaf(2.0, NativeF5); Timeline.AppendEndEvent(3.0);
			Leaf(3.0, Bytecode);
			Begin(4.0, N);
				Begin(5.0, G);
					Begin(6.0, N); Leaf(6.0, NativeG9); Timeline.AppendEndEvent(7.0);
				Timeline.AppendEndEvent(8.0);
				Leaf(8.0, NativeLeaf);
			Timeline.AppendEndEvent(9.0);
		Timeline.AppendEndEvent(10.0);
		Begin(11.0, G);
			Begin(12.0, N); Leaf(12.0, NativeG9); Timeline.AppendEndEvent(13.0);
		Timeline.AppendEndEvent(14.0);

		// Game frames with a boundary inside the first line-5 sample and a gap in which the inner line-9 sample ends.
		FrameProvider->BeginFrame(TraceFrameType_Game, 0.0);
		FrameProvider->EndFrame(TraceFrameType_Game, 1.5);
		FrameProvider->BeginFrame(TraceFrameType_Game, 1.5);
		FrameProvider->EndFrame(TraceFrameType_Game, 6.5);
		FrameProvider->BeginFrame(TraceFrameType_Game, 7.5);
		FrameProvider->EndFrame(TraceFrameType_Game, 20.0);
		Session.UpdateDurationSeconds(20.0);
	}

	FAnalysisSessionReadScope _(Session);
	FCreateButterflyParams Params;
	Params.IntervalStart = 0.0;
	Params.IntervalEnd = 20.0;
	Params.bIncludeVerseSampling = true;

	{
		TUniquePtr<ITimingProfilerButterfly> Butterfly(Provider.CreateButterfly(Params));

		const FTimingProfilerButterflyNode& CalleesOfF = Butterfly->GenerateCalleesTree(F);
		const FTimingProfilerButterflyNode& NUnderF = ChildOf(*this, CalleesOfF, N);
		const FTimingProfilerButterflyNode& LeafUnderNUnderF = ChildOf(*this, NUnderF, NativeLeaf);
		TestEqual(TEXT("Callees of F: a Verse function's row has none"), CountRowSamples(*Butterfly, CalleesOfF), 0u);
		TestEqual(TEXT("Callees of F: N's line 5"), CountCallSiteSamples(*Butterfly, NUnderF, CallSiteF5), 2u);
		TestEqual(TEXT("Callees of F: N's inner call from G, folded onto this row"), CountCallSiteSamples(*Butterfly, NUnderF, CallSiteG9), 1u);
		TestEqual(TEXT("Callees of F: the >native row has none"), CountRowSamples(*Butterfly, LeafUnderNUnderF), 0u);
		TestEqual(TEXT("Callees of F: N's samples are its >native leaves less the one without a line"), uint64(CountRowSamples(*Butterfly, NUnderF)) + 1, LeafUnderNUnderF.Count);
		TestEqual(TEXT("Callees of F: the bytecode row has none"), CountRowSamples(*Butterfly, ChildOf(*this, CalleesOfF, BytecodeLeaf)), 0u);

		const FTimingProfilerButterflyNode& CalleesOfG = Butterfly->GenerateCalleesTree(G);
		TestEqual(TEXT("Callees of G: N's line 9 on this path only"), CountCallSiteSamples(*Butterfly, ChildOf(*this, CalleesOfG, N), CallSiteG9), 1u);

		const FTimingProfilerButterflyNode& CalleesOfN = Butterfly->GenerateCalleesTree(N);
		TestEqual(TEXT("Callees of N: the root's line 5"), CountCallSiteSamples(*Butterfly, CalleesOfN, CallSiteF5), 2u);
		TestEqual(TEXT("Callees of N: the root's line 9"), CountCallSiteSamples(*Butterfly, CalleesOfN, CallSiteG9), 2u);

		const FTimingProfilerButterflyNode& CallersOfN = Butterfly->GenerateCallersTree(N);
		TestEqual(TEXT("Callers of N: the root's line 5"), CountCallSiteSamples(*Butterfly, CallersOfN, CallSiteF5), 2u);
		TestEqual(TEXT("Callers of N: the root's line 9"), CountCallSiteSamples(*Butterfly, CallersOfN, CallSiteG9), 2u);
		TestEqual(TEXT("Callers of N: the caller F has none"), CountRowSamples(*Butterfly, ChildOf(*this, CallersOfN, F)), 0u);
		TestEqual(TEXT("Callers of N: the caller G has none"), CountRowSamples(*Butterfly, ChildOf(*this, CallersOfN, G)), 0u);

		const FTimingProfilerButterflyNode& CallersOfLeaf = Butterfly->GenerateCallersTree(NativeLeaf);
		const FTimingProfilerButterflyNode& NOverLeaf = ChildOf(*this, CallersOfLeaf, N);
		TestEqual(TEXT("Callers of >native: the root has none"), CountRowSamples(*Butterfly, CallersOfLeaf), 0u);
		TestEqual(TEXT("Callers of >native: N's line 5"), CountCallSiteSamples(*Butterfly, NOverLeaf, CallSiteF5), 2u);
		TestEqual(TEXT("Callers of >native: N's line 9, the folded call counted once"), CountCallSiteSamples(*Butterfly, NOverLeaf, CallSiteG9), 2u);
		TestEqual(TEXT("Callers of >native: N's caller F has none"), CountRowSamples(*Butterfly, ChildOf(*this, NOverLeaf, F)), 0u);
	}

	{
		Params.FrameType = TraceFrameType_Game;
		TUniquePtr<ITimingProfilerButterfly> Butterfly(Provider.CreateButterfly(Params));

		const FTimingProfilerButterflyNode& CalleesOfF = Butterfly->GenerateCalleesTree(F);
		const FTimingProfilerButterflyNode& NUnderF = ChildOf(*this, CalleesOfF, N);
		const FTimingProfilerButterflyNode& LeafUnderNUnderF = ChildOf(*this, NUnderF, NativeLeaf);
		TestEqual(TEXT("Frames: a sample open at a frame boundary counts in each frame, like its leaf"), CountCallSiteSamples(*Butterfly, NUnderF, CallSiteF5), 3u);
		TestEqual(TEXT("Frames: a sample that ends in a gap between frames isn't counted again"), CountCallSiteSamples(*Butterfly, NUnderF, CallSiteG9), 1u);
		TestEqual(TEXT("Frames: N's samples are its >native leaves less the one without a line"), uint64(CountRowSamples(*Butterfly, NUnderF)) + 1, LeafUnderNUnderF.Count);
	}

	return true;
}

} // namespace UE::Insights::Automation
