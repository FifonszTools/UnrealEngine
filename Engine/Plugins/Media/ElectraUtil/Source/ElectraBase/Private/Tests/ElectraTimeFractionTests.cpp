// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Timespan.h"
#include "TimeFraction.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraTimeFractionTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	A fraction made from a FTimespan uses the timespan ticks over TicksPerSecond. The timespan limits MinValue and MaxValue
	become negative and positive infinity (denominator 0), and converting back yields the same limits again.
	The media player loader converts its cache durations this way before it scales them to a track timescale.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeFractionTimespanLimitsTest, "Media.Electra.Contract.TimeFraction.TimespanLimitsBecomeInfinity", ElectraTimeFractionTests::TestFlags)
bool FElectraTimeFractionTimespanLimitsTest::RunTest(const FString& Parameters)
{
	const uint32 TicksPerSecond = (uint32)ETimespan::TicksPerSecond;
	const int64 MaxTimebaseValue = 0x7fffffffffffffffLL;

	// Finite positive value.
	const FTimespan OneAndAHalfSeconds(15000000);
	const Electra::FTimeFraction Finite(OneAndAHalfSeconds);
	TestTrue(TEXT("Fraction from a timespan is valid"), Finite.IsValid());
	TestEqual(TEXT("Numerator is the timespan ticks"), Finite.GetNumerator(), (int64)15000000);
	TestEqual(TEXT("Denominator is TicksPerSecond"), Finite.GetDenominator(), TicksPerSecond);
	TestFalse(TEXT("Finite value is not infinity"), Finite.IsPositiveInfinity());
	TestEqual(TEXT("Finite value converts back to the same timespan"), Finite.GetAsTimespan(), OneAndAHalfSeconds);
	TestEqual(TEXT("1.5 s in a 90 kHz timebase"), Finite.GetAsTimebase(90000), (int64)135000);

	// Finite negative value keeps its sign and a regular denominator.
	const Electra::FTimeFraction Negative(FTimespan(-25000000));
	TestEqual(TEXT("Negative numerator"), Negative.GetNumerator(), (int64)-25000000);
	TestEqual(TEXT("Negative value has a regular denominator"), Negative.GetDenominator(), TicksPerSecond);
	TestFalse(TEXT("Negative finite value is not infinity"), Negative.IsPositiveInfinity());
	TestEqual(TEXT("-2.5 s in a 1 kHz timebase"), Negative.GetAsTimebase(1000), (int64)-2500);

	// A zero timespan is a finite zero, not infinity.
	const Electra::FTimeFraction Zero(FTimespan::Zero());
	TestEqual(TEXT("Zero timespan numerator"), Zero.GetNumerator(), (int64)0);
	TestEqual(TEXT("Zero timespan has a regular denominator"), Zero.GetDenominator(), TicksPerSecond);
	TestFalse(TEXT("Zero timespan is not infinity"), Zero.IsPositiveInfinity());

	// MaxValue is positive infinity.
	const Electra::FTimeFraction Max(FTimespan::MaxValue());
	TestTrue(TEXT("MaxValue fraction is valid"), Max.IsValid());
	TestEqual(TEXT("MaxValue has denominator 0"), Max.GetDenominator(), 0U);
	TestTrue(TEXT("MaxValue is positive infinity"), Max.IsPositiveInfinity());
	TestEqual(TEXT("MaxValue converts back to MaxValue"), Max.GetAsTimespan(), FTimespan::MaxValue());
	TestEqual(TEXT("MaxValue in a 90 kHz timebase is the largest value"), Max.GetAsTimebase(90000), MaxTimebaseValue);

	// MinValue is negative infinity: denominator 0 but not positive infinity.
	const Electra::FTimeFraction Min(FTimespan::MinValue());
	TestTrue(TEXT("MinValue fraction is valid"), Min.IsValid());
	TestEqual(TEXT("MinValue has denominator 0"), Min.GetDenominator(), 0U);
	TestTrue(TEXT("MinValue keeps a negative numerator"), Min.GetNumerator() < 0);
	TestFalse(TEXT("MinValue is not positive infinity"), Min.IsPositiveInfinity());
	TestEqual(TEXT("MinValue converts back to MinValue"), Min.GetAsTimespan(), FTimespan::MinValue());
	TestEqual(TEXT("MinValue in a 90 kHz timebase is the smallest value"), Min.GetAsTimebase(90000), -MaxTimebaseValue);

	// SetFromTimespan replaces an earlier state completely, also an invalid one or an infinity.
	Electra::FTimeFraction Reused;
	Reused.SetFromTimespan(FTimespan::MaxValue());
	TestTrue(TEXT("Invalid fraction becomes valid infinity"), Reused.IsValid() && Reused.IsPositiveInfinity());
	Reused.SetFromTimespan(FTimespan(5));
	TestFalse(TEXT("Finite timespan clears the infinity"), Reused.IsPositiveInfinity());
	TestEqual(TEXT("Finite timespan sets the regular denominator again"), Reused.GetDenominator(), TicksPerSecond);
	TestEqual(TEXT("Finite timespan sets the ticks"), Reused.GetNumerator(), (int64)5);
	return true;
}

/*
	Two fractions are equal only when validity, numerator and denominator all match. An invalid fraction never equals a
	valid one, even when both hold 0/0 (invalid versus positive infinity).
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTimeFractionEqualityTest, "Media.Electra.Contract.TimeFraction.EqualityIncludesValidity", ElectraTimeFractionTests::TestFlags)
bool FElectraTimeFractionEqualityTest::RunTest(const FString& Parameters)
{
	const Electra::FTimeFraction& Invalid = Electra::FTimeFraction::GetInvalid();
	const Electra::FTimeFraction& ZeroValue = Electra::FTimeFraction::GetZero();
	const Electra::FTimeFraction& Infinity = Electra::FTimeFraction::GetPositiveInfinity();

	TestFalse(TEXT("GetZero is not infinity"), ZeroValue.IsPositiveInfinity());

	// Invalid and positive infinity hold the same numbers (0/0) and differ only in validity.
	TestFalse(TEXT("Invalid does not equal positive infinity"), Invalid == Infinity);
	TestTrue(TEXT("Invalid differs from positive infinity"), Invalid != Infinity);
	TestFalse(TEXT("Invalid does not equal zero"), Invalid == ZeroValue);

	// Same validity: numerator and denominator decide.
	TestTrue(TEXT("0/1 equals GetZero"), Electra::FTimeFraction(0, 1) == ZeroValue);
	TestFalse(TEXT("0/1 does not differ from GetZero"), Electra::FTimeFraction(0, 1) != ZeroValue);
	TestTrue(TEXT("Numerators differ"), Electra::FTimeFraction(1, 10) != Electra::FTimeFraction(2, 10));
	TestTrue(TEXT("Denominators differ"), Electra::FTimeFraction(1, 10) != Electra::FTimeFraction(1, 20));
	TestFalse(TEXT("Zero is not infinity"), ZeroValue == Infinity);

	// SetToPositiveInfinity turns a finite value into the shared infinity value.
	Electra::FTimeFraction Value(3, 4);
	Value.SetToPositiveInfinity();
	TestTrue(TEXT("Finite value set to infinity is positive infinity"), Value.IsPositiveInfinity());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
