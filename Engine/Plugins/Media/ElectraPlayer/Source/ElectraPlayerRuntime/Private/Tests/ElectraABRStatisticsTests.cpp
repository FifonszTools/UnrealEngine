// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/MediaQueue.h"
#include "Player/AdaptiveStreamingPlayerMetrics.h"
#include "Player/ABRRules/ABRStatisticTypes.h"

/*
	Tests for the bandwidth, throughput and latency history types that the ABR rules use to pick a stream quality.
*/

namespace ElectraABRStatisticsTests
{
}

using namespace ElectraABRStatisticsTests;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRRollingAverageTest, "Media.Electra.Contract.ABR.Statistics.RollingAverage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRRollingAverageTest::RunTest(const FString& Parameters)
{
	Electra::TRollingAverage<int64> Avg;
	TestEqual(TEXT("empty rolling average has no samples"), Avg.GetNumSamples(), 0);
	TestEqual(TEXT("first value is the average"), Avg.AddValue(100), (int64)100);
	TestEqual(TEXT("average of 100 and 300"), Avg.AddValue(300), (int64)200);
	TestEqual(TEXT("average of 100, 300, 200"), Avg.AddValue(200), (int64)200);
	TestEqual(TEXT("minimum"), Avg.GetMin(), (int64)100);
	TestEqual(TEXT("maximum"), Avg.GetMax(), (int64)300);
	TestEqual(TEXT("sample count"), Avg.GetNumSamples(), 3);
	Avg.Reset();
	TestEqual(TEXT("reset clears the count"), Avg.GetNumSamples(), 0);
	TestEqual(TEXT("reset clears the average"), Avg.GetAverage(), (int64)0);
	TestEqual(TEXT("first value after reset is also the minimum"), (Avg.AddValue(50), Avg.GetMin()), (int64)50);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRSimpleMovingAverageTest, "Media.Electra.Contract.ABR.Statistics.SimpleMovingAverageWindow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRSimpleMovingAverageTest::RunTest(const FString& Parameters)
{
	Electra::TSimpleMovingAverage<int64> Sma(3);
	TestEqual(TEXT("empty SMA returns the given default"), Sma.GetSMA(-1), (int64)-1);
	TestEqual(TEXT("empty SMA last sample returns the given default"), Sma.GetLastSample(7), (int64)7);
	for(int64 v : { 10, 20, 30, 40, 50 })
	{
		Sma.AddValue(v);
	}
	// Only the newest 3 values count.
	TestEqual(TEXT("SMA over the newest 3 values"), Sma.GetSMA(), (int64)40);
	TestEqual(TEXT("last sample"), Sma.GetLastSample(), (int64)50);
	// Weights 1, 2, 3 from oldest to newest: (30 + 80 + 150) / 6.
	TestEqual(TEXT("WMA weights the newest value most"), Sma.GetWMA(), (int64)43);
	Sma.InitializeTo(5);
	TestEqual(TEXT("InitializeTo leaves one value"), Sma.GetSMA(), (int64)5);
	Sma.Resize(2);
	TestEqual(TEXT("Resize clears the history"), Sma.GetSMA(-1), (int64)-1);
	Sma.AddValue(1);
	Sma.AddValue(2);
	Sma.AddValue(3);
	TestEqual(TEXT("new window size is used"), Sma.GetSMA(), (int64)2);

	// Steady input gives a steady estimate: no drift that could make the ABR switch.
	Electra::TSimpleMovingAverage<int64> Steady(5);
	for(int32 i=0; i<20; ++i)
	{
		Steady.AddValue(4000000);
		TestEqual(TEXT("steady SMA"), Steady.GetSMA(), (int64)4000000);
		TestEqual(TEXT("steady WMA"), Steady.GetWMA(), (int64)4000000);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRSimpleMovingAverageCopyTest, "Media.Electra.Contract.ABR.Statistics.SimpleMovingAverageCopy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRSimpleMovingAverageCopyTest::RunTest(const FString& Parameters)
{
	// A copy must carry the same history and window size as the original. Window 3 is in the documented range (1..5) and is the size the ABR rules use.
	Electra::TSimpleMovingAverage<double> Original(3);
	for(int32 i=1; i<=5; ++i)
	{
		Original.AddValue((double)i);
	}
	Electra::TSimpleMovingAverage<double> Copy(Original);
	TestEqual(TEXT("original SMA"), Original.GetSMA(), 4.0);
	TestEqual(TEXT("copy has the same SMA"), Copy.GetSMA(-1.0), 4.0);
	TestEqual(TEXT("copy has the same last sample"), Copy.GetLastSample(-1.0), 5.0);
	Copy.AddValue(20.0);
	// Window of 3 after adding 20: values 4, 5 and 20 (a window of 5 would give 3, 4, 5 and 20).
	TestEqual(TEXT("copy keeps the window size of the original"), Copy.GetSMA(-1.0), 29.0 / 3.0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRValueHistoryTest, "Media.Electra.Contract.ABR.Statistics.ValueHistory", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRValueHistoryTest::RunTest(const FString& Parameters)
{
	Electra::TValueHistory<double> History(4);
	TestEqual(TEXT("empty history returns the default"), History.GetSMA(0.25), 0.25);
	TestEqual(TEXT("empty history WMA returns the default"), History.GetWMA(0.25), 0.25);
	for(double v : { 1.0, 2.0, 3.0, 4.0, 5.0 })
	{
		History.AddValue(v);
	}
	TestEqual(TEXT("SMA over the newest 4 values"), History.GetSMA(), 3.5);
	// Weights 1..4 from oldest to newest: (2 + 6 + 12 + 20) / 10.
	TestEqual(TEXT("WMA weights the newest value most"), History.GetWMA(), 4.0);
	// Asking for a value-sorted result must not change the arrival order used by later calls.
	History.GetWeightedMax();
	TestEqual(TEXT("WMA unchanged after a value-sorted query"), History.GetWMA(), 4.0);
	History.AddValue(0.5);
	// The oldest value (2.0) is dropped, not the smallest one.
	TestEqual(TEXT("oldest value is dropped after a value-sorted query"), History.GetSMA(), 3.125);

	Electra::TValueHistory<double> Copy(History);
	TestEqual(TEXT("copy has the same SMA"), Copy.GetSMA(), 3.125);
	TestEqual(TEXT("copy has the same WMA"), Copy.GetWMA(), History.GetWMA());
	Copy.Resize(2);
	TestEqual(TEXT("resize clears the copy"), Copy.GetSMA(-1.0), -1.0);
	TestEqual(TEXT("resize of the copy does not touch the original"), History.GetSMA(), 3.125);
	History.Reset();
	TestEqual(TEXT("reset clears the history"), History.GetSMA(-1.0), -1.0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraABRWeightedMaxTest, "Media.Electra.Contract.ABR.Statistics.WeightedMaxFavorsLargeValues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraABRWeightedMaxTest::RunTest(const FString& Parameters)
{
	// The ABR rules use GetWeightedMax() on the network latency history to get a cautious (high) latency estimate for
	// the download time of the next segment. A weighted maximum must weight large values more, so it can never be
	// below the plain average and must be above it when the values differ.
	Electra::TValueHistory<double> Latency(4);
	for(double v : { 0.05, 0.10, 0.20, 0.40 })
	{
		Latency.AddValue(v);
	}
	const double Sma = Latency.GetSMA();
	const double WeightedMax = Latency.GetWeightedMax();
	TestTrue(FString::Printf(TEXT("weighted max (%.4f) is above the average (%.4f)"), WeightedMax, Sma), WeightedMax > Sma);
	TestTrue(FString::Printf(TEXT("weighted max (%.4f) is not above the maximum"), WeightedMax), WeightedMax <= 0.40);

	Electra::TValueHistory<double> Steady(4);
	for(int32 i=0; i<4; ++i)
	{
		Steady.AddValue(0.1);
	}
	TestEqual(TEXT("weighted max of equal values is that value"), Steady.GetWeightedMax(), 0.1);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
