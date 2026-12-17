// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "PlayerTime.h"
#include "Utilities/TimeUtilities.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraTimeUtilitiesTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	static constexpr int64 HNSPerSecond = 10000000;
	static constexpr int64 HNSPerMillisecond = 10000;

	// 1994-11-06 08:49:37 UTC, the example date of RFC 7231 section 7.1.1.1, as seconds since the Unix epoch.
	static constexpr int64 ExampleUnixSeconds = 784111777;

	struct FDateCase
	{
		const TCHAR* Text;
		int64 UnixSeconds;
		int64 Milliseconds;
	};
}

/*
	ISO 8601 extended date-times (YYYY-MM-DDTHH:MM:SS[.s*][Z|+hh[[:]mm]]) map to UTC milliseconds since the Unix epoch:
	Gregorian leap year rules and a leap second are honored, fractional seconds keep millisecond precision (shorter
	fractions are scaled, longer ones truncated), and a +hh:mm, -hhmm or +hh offset is removed to give UTC.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingISO8601ToUtcTest, "Media.Electra.Contract.TimeParsing.ISO8601DateTimeToUtc", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingISO8601ToUtcTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	const FDateCase Cases[] =
	{
		{ TEXT("1970-01-01T00:00:00Z"), 0, 0 },
		{ TEXT("1994-11-06T08:49:37Z"), ExampleUnixSeconds, 0 },
		// No designator: the parser treats the time as UTC.
		{ TEXT("1994-11-06T08:49:37"), ExampleUnixSeconds, 0 },
		// 2000 is a leap year (divisible by 400), 2100 is not (divisible by 100).
		{ TEXT("2000-03-01T00:00:00Z"), 951868800, 0 },
		{ TEXT("2024-02-29T12:00:00Z"), 1709208000, 0 },
		{ TEXT("2100-03-01T00:00:00Z"), 4107542400, 0 },
		// Second 60 (leap second) is allowed and counts as the next second.
		{ TEXT("2016-12-31T23:59:60Z"), 1483228800, 0 },
		{ TEXT("1994-11-06T08:49:37.5Z"), ExampleUnixSeconds, 500 },
		{ TEXT("1994-11-06T08:49:37.12Z"), ExampleUnixSeconds, 120 },
		{ TEXT("1994-11-06T08:49:37.007Z"), ExampleUnixSeconds, 7 },
		{ TEXT("1994-11-06T08:49:37.123456Z"), ExampleUnixSeconds, 123 },
		{ TEXT("1994-11-06T09:49:37+01:00"), ExampleUnixSeconds, 0 },
		{ TEXT("1994-11-06T03:19:37-0530"), ExampleUnixSeconds, 0 },
		{ TEXT("1994-11-06T10:49:37+02"), ExampleUnixSeconds, 0 },
		// Local 08:49:37.25 at UTC-1 is 09:49:37.25 UTC.
		{ TEXT("1994-11-06T08:49:37.25-01:00"), ExampleUnixSeconds + 3600, 250 },
	};
	for (const FDateCase& Case : Cases)
	{
		Electra::FTimeValue Value;
		TestTrue(FString::Printf(TEXT("Accepted: %s"), Case.Text), Electra::ISO8601::ParseDateTime(Value, Case.Text));
		TestEqual(FString::Printf(TEXT("Value: %s"), Case.Text), Value.GetAsHNS(-1), Case.UnixSeconds * HNSPerSecond + Case.Milliseconds * HNSPerMillisecond);
	}
	return true;
}

/*
	ISO 8601 strings without the extended separators, with a bad year/month/day, a malformed or out of range
	time zone, trailing text or out of range fields are rejected.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingISO8601RejectedTest, "Media.Electra.Contract.TimeParsing.ISO8601Rejected", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingISO8601RejectedTest::RunTest(const FString& Parameters)
{
	const TCHAR* const Cases[] =
	{
		TEXT(""),
		TEXT("1994-11-06T08:49"),
		TEXT("1994-11-06 08:49:37Z"),
		TEXT("1994/11/06T08:49:37Z"),
		TEXT("19x4-11-06T08:49:37Z"),
		TEXT("1994-1x-06T08:49:37Z"),
		TEXT("1994-11-0xT08:49:37Z"),
		TEXT("1994-11-06T08:49:37Zjunk"),
		TEXT("1994-11-06T08:49:37+1"),
		TEXT("1994-11-06T08:49:37+00:3"),
		TEXT("1994-11-06T08:49:37+15:00"),
		TEXT("1994-13-06T08:49:37Z"),
		TEXT("1994-00-06T08:49:37Z"),
		TEXT("1994-11-32T08:49:37Z"),
		TEXT("1969-12-31T23:59:59Z"),
		TEXT("2200-01-01T00:00:00Z"),
		TEXT("1994-11-06T24:00:00Z"),
		TEXT("1994-11-06T08:60:00Z"),
		TEXT("1994-11-06T08:49:61Z"),
	};
	for (const TCHAR* Text : Cases)
	{
		Electra::FTimeValue Value;
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), Electra::ISO8601::ParseDateTime(Value, Text));
	}
	return true;
}

/*
	W3C XML Schema Part 2, 3.2.6.1 duration: 'M' before 'T' is months and after 'T' is minutes, a comma is a valid decimal
	separator for seconds, and a repeated 'T', a 'T' directly after digits, a repeated designator or a fraction on anything
	other than seconds is rejected.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingDurationDesignatorTest, "Media.Electra.Contract.TimeParsing.ISO8601DurationDesignators", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingDurationDesignatorTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	Electra::FTimeValue Value;
	TestTrue(TEXT("Months and minutes accepted"), Electra::ISO8601::ParseDuration(Value, TEXT("P1MT2M")));
	TestEqual(TEXT("Months and minutes value"), Value.GetAsHNS(-1), (30 * 86400 + 120) * HNSPerSecond);
	TestTrue(TEXT("Comma decimal accepted"), Electra::ISO8601::ParseDuration(Value, TEXT("PT1,5S")));
	TestEqual(TEXT("Comma decimal value"), Value.GetAsHNS(-1), 15 * HNSPerSecond / 10);

	const TCHAR* const Rejected[] = { TEXT("P1T1H"), TEXT("PTT1H"), TEXT("PT1M2M"), TEXT("P1M2M"), TEXT("P1.5D"), TEXT("PT1.5.5S") };
	for (const TCHAR* Text : Rejected)
	{
		Electra::FTimeValue Rejects;
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), Electra::ISO8601::ParseDuration(Rejects, Text));
	}
	return true;
}

/*
	RFC 7231 section 7.1.1.1: HTTP dates are accepted in the IMF-fixdate, the obsolete RFC 850 and the asctime() format.
	RFC 850 two digit years 70-99 are 19xx and 00-69 are 20xx.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingRFC7231FormatsTest, "Media.Electra.Contract.TimeParsing.RFC7231ThreeFormats", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingRFC7231FormatsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	const FDateCase Cases[] =
	{
		{ TEXT("Sun, 06 Nov 1994 08:49:37 GMT"), ExampleUnixSeconds, 0 },
		{ TEXT("Sunday, 06-Nov-94 08:49:37 GMT"), ExampleUnixSeconds, 0 },
		{ TEXT("Sun Nov  6 08:49:37 1994"), ExampleUnixSeconds, 0 },
		{ TEXT("Thursday, 01-Jan-70 00:00:00 GMT"), 0, 0 },
		{ TEXT("Thursday, 01-Jan-37 00:00:00 GMT"), 2114380800, 0 },
		{ TEXT("Wednesday, 31-Dec-69 23:59:59 GMT"), 3155759999, 0 },
		{ TEXT("Thu, 29 Feb 2024 12:00:00 GMT"), 1709208000, 0 },
		{ TEXT("Sat Dec 31 23:59:59 2016"), 1483228799, 0 },
	};
	for (const FDateCase& Case : Cases)
	{
		Electra::FTimeValue Value;
		TestTrue(FString::Printf(TEXT("Accepted: %s"), Case.Text), Electra::RFC7231::ParseDateTime(Value, Case.Text));
		TestEqual(FString::Printf(TEXT("Value: %s"), Case.Text), Value.GetAsHNS(-1), Case.UnixSeconds * HNSPerSecond);
	}
	return true;
}

/*
	RFC 7231 dates with the wrong number of fields, an unknown month name, a malformed RFC 850 date or an out of range
	field are rejected.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingRFC7231RejectedTest, "Media.Electra.Contract.TimeParsing.RFC7231Rejected", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingRFC7231RejectedTest::RunTest(const FString& Parameters)
{
	const TCHAR* const Cases[] =
	{
		TEXT("Sun, 06 Nov"),
		TEXT("Sun, 06 Nov 1994 08:49:37 GMT +0000"),
		TEXT("Sun, 06 Foo 1994 08:49:37 GMT"),
		TEXT("Sunday, 6-Nov-94 08:49:37 GMT"),
		TEXT("Sunday, 06-Foo-94 08:49:37 GMT"),
		TEXT("Sun Foo  6 08:49:37 1994"),
		TEXT("Wed, 31 Dec 1969 23:59:59 GMT"),
		TEXT("Sun, 06 Nov 1994 25:00:00 GMT"),
	};
	for (const TCHAR* Text : Cases)
	{
		Electra::FTimeValue Value;
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), Electra::RFC7231::ParseDateTime(Value, Text));
	}
	return true;
}

/*
	RFC 2326 section 3.6 / W3C Media Fragments: NPT times as plain seconds and as h:mm:ss with fractions are converted,
	more than three fields are rejected.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingNPTTest, "Media.Electra.Contract.TimeParsing.NPTSecondsAndHours", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingNPTTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	Electra::FTimeValue Value;
	TestTrue(TEXT("Seconds with fraction accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("10.5")));
	TestEqual(TEXT("Seconds with fraction value"), Value.GetAsHNS(-1), 105 * HNSPerSecond / 10);

	TestTrue(TEXT("Zero accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("0")));
	TestEqual(TEXT("Zero value"), Value.GetAsHNS(-1), (int64)0);

	TestTrue(TEXT("h:mm:ss.f accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("1:02:03.5")));
	TestEqual(TEXT("h:mm:ss.f value"), Value.GetAsHNS(-1), 37235 * HNSPerSecond / 10);

	TestTrue(TEXT("Hours above 24 accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("100:00:00")));
	TestEqual(TEXT("Hours above 24 value"), Value.GetAsHNS(-1), 360000 * HNSPerSecond);

	Electra::FTimeValue Untouched;
	Untouched.SetFromMilliseconds(42);
	TestFalse(TEXT("Four fields rejected"), Electra::RFC2326::ParseNPTTime(Untouched, TEXT("1:02:03:04")));
	TestEqual(TEXT("Output kept when rejected"), Untouched.GetAsMilliseconds(-1), (int64)42);
	return true;
}

/*
	RFC 2326 section 3.6 (npt-hhmmss) / W3C Media Fragments 4.2.1 (npt-mmss): in the mm:ss form the first field is minutes.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingNPTMinutesTest, "Media.Electra.Contract.TimeParsing.NPTMinutesSecondsForm", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingNPTMinutesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	Electra::FTimeValue Value;
	TestTrue(TEXT("mm:ss.f accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("1:02.25")));
	TestEqual(TEXT("mm:ss.f value"), Value.GetAsHNS(-1), 6225 * HNSPerSecond / 100);
	TestTrue(TEXT("mm:ss accepted"), Electra::RFC2326::ParseNPTTime(Value, TEXT("10:00")));
	TestEqual(TEXT("mm:ss value"), Value.GetAsHNS(-1), 600 * HNSPerSecond);
	return true;
}

/*
	Unix epoch times given as decimal seconds are converted exactly; strings with other characters are rejected
	and leave the output unchanged.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingUnixEpochTest, "Media.Electra.Contract.TimeParsing.UnixEpochFloatString", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingUnixEpochTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	Electra::FTimeValue Value;
	TestTrue(TEXT("Fractional seconds accepted"), Electra::UnixEpoch::ParseFloatString(Value, TEXT("12.5")));
	TestEqual(TEXT("Fractional seconds value"), Value.GetAsHNS(-1), 125 * HNSPerSecond / 10);

	TestTrue(TEXT("Whole seconds accepted"), Electra::UnixEpoch::ParseFloatString(Value, TEXT("1700000000")));
	TestEqual(TEXT("Whole seconds value"), Value.GetAsHNS(-1), 1700000000 * HNSPerSecond);

	const TCHAR* const Rejected[] = { TEXT("12a"), TEXT("1e3"), TEXT("abc") };
	for (const TCHAR* Text : Rejected)
	{
		Electra::FTimeValue Untouched;
		Untouched.SetFromMilliseconds(42);
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), Electra::UnixEpoch::ParseFloatString(Untouched, Text));
		TestEqual(FString::Printf(TEXT("Output kept: '%s'"), Text), Untouched.GetAsMilliseconds(-1), (int64)42);
	}
	return true;
}

/*
	RFC 5905 section 6: a 64 bit NTP timestamp (seconds since 1900 in the upper 32 bits, binary fraction in the lower 32)
	is converted to Unix epoch time. The all zero timestamp means "unknown" and is rejected.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeParsingNTPTest, "Media.Electra.Contract.TimeParsing.NTPTimestamp", ElectraTimeUtilitiesTests::TestFlags)
bool FElectraTimeParsingNTPTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTimeUtilitiesTests;
	const uint64 NtpUnixEpoch = 2208988800ULL;

	Electra::FTimeValue Untouched;
	Untouched.SetFromMilliseconds(42);
	TestFalse(TEXT("Zero timestamp rejected"), Electra::RFC5905::ParseNTPTime(Untouched, 0));
	TestEqual(TEXT("Output kept when rejected"), Untouched.GetAsMilliseconds(-1), (int64)42);

	Electra::FTimeValue Value;
	TestTrue(TEXT("Unix epoch accepted"), Electra::RFC5905::ParseNTPTime(Value, NtpUnixEpoch << 32));
	TestEqual(TEXT("Unix epoch value"), Value.GetAsHNS(-1), (int64)0);

	TestTrue(TEXT("Half second fraction accepted"), Electra::RFC5905::ParseNTPTime(Value, ((NtpUnixEpoch + 1) << 32) | 0x80000000ULL));
	TestEqual(TEXT("Half second fraction value"), Value.GetAsHNS(-1), 15 * HNSPerSecond / 10);

	// The fraction is truncated to microseconds: 0xFFFFFFFF / 2^32 s = 0.999999999767 s.
	TestTrue(TEXT("Largest fraction accepted"), Electra::RFC5905::ParseNTPTime(Value, ((NtpUnixEpoch + (uint64)ExampleUnixSeconds) << 32) | 0xFFFFFFFFULL));
	TestEqual(TEXT("Largest fraction value"), Value.GetAsHNS(-1), ExampleUnixSeconds * HNSPerSecond + 9999990);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
