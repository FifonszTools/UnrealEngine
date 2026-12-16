// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "ProfilingDebugging/Histogram.h"

#include "Containers/StringView.h"
#include "Serialization/Csv/CsvParser.h"
#include "Templates/Function.h"
#include "Tests/TestHarnessAdapter.h"

TEST_CASE_NAMED(FHistogramDumpToCSVStringTest, "System::Core::ProfilingDebugging::Histogram::DumpToCSVString", "[ApplicationContextMask][SmokeFilter]")
{
	SECTION("Empty histogram returns empty string")
	{
		const FHistogram EmptyHistogram{};
		CHECK(EmptyHistogram.DumpToCSVString().IsEmpty());

		bool bCallbackInvoked = false;
		const FString Result = EmptyHistogram.DumpToCSVString([&bCallbackInvoked](const double MinValue, const double UpperBound)
		{
			bCallbackInvoked = true;
			return FString::Printf(TEXT("%.1f-%.1f"), MinValue, UpperBound);
		});
		CHECK(Result.IsEmpty());
		CHECK_FALSE(bCallbackInvoked);
	}

	SECTION("Single bin formats cleanly without extra blank lines")
	{
		FHistogram Histogram;
		Histogram.InitFromArray({ 0.0 });
		Histogram.AddMeasurement(4.0);
		Histogram.AddMeasurement(6.0);

		const FString Expected = TEXT("Bin,Count,Sum,Avg\n0_Plus,2,10.00000,5.00000");
		CHECK(Histogram.DumpToCSVString().Equals(Expected, ESearchCase::CaseSensitive));
	}

	SECTION("Default labels format multi-bin histogram")
	{
		FHistogram Histogram;
		Histogram.InitFromArray({ 0.0, 3.75, 9.8 });
		Histogram.AddMeasurement(1.0);
		Histogram.AddMeasurement(2.5);
		Histogram.AddMeasurement(5.0);

		const FString Expected = TEXT(
			"Bin,Count,Sum,Avg\n"
			"0_3,2,3.50000,1.75000\n"
			"3_9,1,5.00000,5.00000\n"
			"9_Plus,0,0.00000,0.00000");
		CHECK(Histogram.DumpToCSVString().Equals(Expected, ESearchCase::CaseSensitive));
	}

	SECTION("Custom ConvertBinToLabel callback formats plain labels without quoting")
	{
		FHistogram Histogram;
		Histogram.InitLinear(0.0, 10.0, 5.0);
		Histogram.AddMeasurement(2.0);
		Histogram.AddMeasurement(7.0);
		Histogram.AddMeasurement(8.0);
		Histogram.AddMeasurement(15.0);

		const FString Result = Histogram.DumpToCSVString([](const double MinValue, const double UpperBound)
		{
			if (UpperBound >= FLT_MAX)
			{
				return FString::Printf(TEXT("%.1f+"), MinValue);
			}
			return FString::Printf(TEXT("%.1f-%.1f"), MinValue, UpperBound);
		});

		const FString Expected = TEXT(
			"Bin,Count,Sum,Avg\n"
			"0.0-5.0,1,2.00000,2.00000\n"
			"5.0-10.0,2,15.00000,7.50000\n"
			"10.0+,1,15.00000,15.00000");
		CHECK(Result.Equals(Expected, ESearchCase::CaseSensitive));
	}

	SECTION("Labels with CSV special characters are quoted and round-trip through FCsvParser")
	{
		FHistogram Histogram;
		Histogram.InitFromArray({ 0.0, 5.0, 10.0, 15.0 });
		Histogram.AddMeasurement(2.0);
		Histogram.AddMeasurement(7.0);
		Histogram.AddMeasurement(12.0);
		Histogram.AddMeasurement(20.0);

		const FString Result = Histogram.DumpToCSVString([](const double MinValue, const double UpperBound) -> FString
		{
			if (MinValue < 5.0)
			{
				return FString::Printf(TEXT("[%.1f,%.1f)"), MinValue, UpperBound);
			}
			if (MinValue < 10.0)
			{
				return TEXT("5\"10");
			}
			if (MinValue < 15.0)
			{
				return TEXT("line1\nline2");
			}
			return TEXT("cr\r\nlf");
		});

		const FString Expected = TEXT(
			"Bin,Count,Sum,Avg\n"
			"\"[0.0,5.0)\",1,2.00000,2.00000\n"
			"\"5\"\"10\",1,7.00000,7.00000\n"
			"\"line1\nline2\",1,12.00000,12.00000\n"
			"\"cr\r\nlf\",1,20.00000,20.00000");
		CHECK(Result.Equals(Expected, ESearchCase::CaseSensitive));

		const FCsvParser Parser(Result);
		const FCsvParser::FRows& Rows = Parser.GetRows();
		REQUIRE(Rows.Num() == 5);
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			REQUIRE(Rows[RowIndex].Num() == 4);
		}
		CHECK(FStringView(Rows[1][0]).Equals(TEXT("[0.0,5.0)")));
		CHECK(FStringView(Rows[2][0]).Equals(TEXT("5\"10")));
		CHECK(FStringView(Rows[3][0]).Equals(TEXT("line1\nline2")));
		CHECK(FStringView(Rows[4][0]).Equals(TEXT("cr\r\nlf")));
	}

	SECTION("Negative measurements and Reset format accurately")
	{
		FHistogram Histogram;
		Histogram.InitFromArray({ 0.0, 10.0 });
		Histogram.AddMeasurement(1.0, -2.5);
		Histogram.AddMeasurement(2.0, -7.5);

		const FString ExpectedBeforeReset = TEXT(
			"Bin,Count,Sum,Avg\n"
			"0_10,2,-10.00000,-5.00000\n"
			"10_Plus,0,0.00000,0.00000");
		CHECK(Histogram.DumpToCSVString().Equals(ExpectedBeforeReset, ESearchCase::CaseSensitive));

		Histogram.Reset();
		const FString ExpectedAfterReset = TEXT(
			"Bin,Count,Sum,Avg\n"
			"0_10,0,0.00000,0.00000\n"
			"10_Plus,0,0.00000,0.00000");
		CHECK(Histogram.DumpToCSVString().Equals(ExpectedAfterReset, ESearchCase::CaseSensitive));
	}
}

#endif // WITH_TESTS
