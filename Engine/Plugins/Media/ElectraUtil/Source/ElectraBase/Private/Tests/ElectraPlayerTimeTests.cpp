// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Timespan.h"
#include "PlayerTime.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraPlayerTimeTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
	constexpr int64 MaxHNS = 0x7fffffffffffffffLL;
}

/*
	The unit helpers convert units to hundred nanoseconds.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeConstantsTest, "Media.ElectraCodecs.Contract.PlayerTime.ConstantsAndUnitHelpers", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeConstantsTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	TestEqual(TEXT("Milliseconds to HNS"), FTimeValue::MillisecondsToHNS(25), (int64)250000);
	TestEqual(TEXT("Microseconds to HNS"), FTimeValue::MicrosecondsToHNS(7), (int64)70);
	TestEqual(TEXT("90 kHz ticks to HNS"), FTimeValue::NinetykHzToHNS(90000), (int64)10000000);
	return true;
}

/*
	The getters convert finite values, return the caller default for an invalid value and saturate for infinity.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeGettersTest, "Media.ElectraCodecs.Contract.PlayerTime.GettersConvertAndSaturate", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeGettersTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraPlayerTimeTests;
	const FTimeValue OneAndHalf((int64)15000000);
	const FTimeValue Invalid;
	const FTimeValue PosInf = FTimeValue::GetPositiveInfinity();
	const FTimeValue NegInf = FTimeValue::GetNegativeInfinity();

	TestEqual(TEXT("Seconds"), OneAndHalf.GetAsSeconds(), 1.5);
	TestEqual(TEXT("Milliseconds"), OneAndHalf.GetAsMilliseconds(), (int64)1500);
	TestEqual(TEXT("Microseconds"), OneAndHalf.GetAsMicroseconds(), (int64)1500000);
	TestEqual(TEXT("HNS"), OneAndHalf.GetAsHNS(), (int64)15000000);
	TestEqual(TEXT("90 kHz"), OneAndHalf.GetAs90kHz(), (int64)135000);
	TestEqual(TEXT("Timespan ticks"), OneAndHalf.GetAsTimespan().GetTicks(), (int64)15000000);

	TestEqual(TEXT("Invalid seconds use default"), Invalid.GetAsSeconds(-1.0), -1.0);
	TestEqual(TEXT("Invalid milliseconds use default"), Invalid.GetAsMilliseconds(-2), (int64)-2);
	TestEqual(TEXT("Invalid microseconds use default"), Invalid.GetAsMicroseconds(-3), (int64)-3);
	TestEqual(TEXT("Invalid HNS use default"), Invalid.GetAsHNS(-4), (int64)-4);
	TestEqual(TEXT("Invalid 90 kHz use default"), Invalid.GetAs90kHz(-5), (int64)-5);
	TestTrue(TEXT("Invalid timespan is MinValue"), Invalid.GetAsTimespan() == FTimespan::MinValue());

	TestTrue(TEXT("Positive infinity seconds is positive and not finite"), PosInf.GetAsSeconds() > 0.0 && !FMath::IsFinite(PosInf.GetAsSeconds()));
	TestTrue(TEXT("Negative infinity seconds is negative and not finite"), NegInf.GetAsSeconds() < 0.0 && !FMath::IsFinite(NegInf.GetAsSeconds()));
	TestEqual(TEXT("Positive infinity milliseconds saturate"), PosInf.GetAsMilliseconds(), MaxHNS);
	TestEqual(TEXT("Negative infinity milliseconds saturate"), NegInf.GetAsMilliseconds(), -MaxHNS);
	TestEqual(TEXT("Positive infinity microseconds saturate"), PosInf.GetAsMicroseconds(), MaxHNS);
	TestEqual(TEXT("Negative infinity microseconds saturate"), NegInf.GetAsMicroseconds(), -MaxHNS);
	TestEqual(TEXT("Positive infinity HNS saturate"), PosInf.GetAsHNS(), MaxHNS);
	TestEqual(TEXT("Negative infinity HNS saturate"), NegInf.GetAsHNS(), -MaxHNS);
	TestEqual(TEXT("Positive infinity 90 kHz saturate"), PosInf.GetAs90kHz(), MaxHNS);
	TestEqual(TEXT("Negative infinity 90 kHz saturate"), NegInf.GetAs90kHz(), -MaxHNS);
	TestTrue(TEXT("Positive infinity timespan is MaxValue"), PosInf.GetAsTimespan() == FTimespan::MaxValue());
	TestTrue(TEXT("Negative infinity timespan is MinValue"), NegInf.GetAsTimespan() == FTimespan::MinValue());
	return true;
}

/*
	The setters store the value, the validity and the infinity state they are given.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeSettersTest, "Media.ElectraCodecs.Contract.PlayerTime.SettersKeepValueAndSequenceIndex", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeSettersTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FTimeValue Value((int64)1234, (int64)9);

	Value.SetToInvalid();
	TestFalse(TEXT("SetToInvalid clears validity"), Value.IsValid());
	TestEqual(TEXT("SetToInvalid clears sequence index"), Value.GetSequenceIndex(), (int64)0);

	Value.SetToZero(5);
	TestTrue(TEXT("SetToZero makes zero"), Value.IsZero());

	Value.SetToPositiveInfinity(6);
	TestTrue(TEXT("SetToPositiveInfinity"), Value.IsPositiveInfinity());

	Value.SetToNegativeInfinity(7);
	TestTrue(TEXT("SetToNegativeInfinity"), Value.IsNegativeInfinity());

	Value.SetFromSeconds(2.5, 8);
	TestEqual(TEXT("SetFromSeconds HNS"), Value.GetAsHNS(), (int64)25000000);
	TestFalse(TEXT("SetFromSeconds finite is not infinity"), Value.IsInfinity());

	const FTimeValue FromFraction((int64)3, (uint32)2, (int64)4);
	TestEqual(TEXT("Fraction constructor HNS"), FromFraction.GetAsHNS(), (int64)15000000);
	TestTrue(TEXT("Fraction constructor with zero denominator is positive infinity"), FTimeValue((int64)1, (uint32)0).IsPositiveInfinity());

	Value.SetFromMilliseconds(-25, 1);
	TestEqual(TEXT("SetFromMilliseconds HNS"), Value.GetAsHNS(), (int64)-250000);
	TestTrue(TEXT("SetFromMilliseconds valid"), Value.IsValid() && !Value.IsInfinity());

	Value.SetFromMicroseconds(7, 2);
	TestEqual(TEXT("SetFromMicroseconds HNS"), Value.GetAsHNS(), (int64)70);

	Value.SetFromHNS(42, 4);
	TestEqual(TEXT("SetFromHNS HNS"), Value.GetAsHNS(), (int64)42);

	Value.SetFrom90kHz(9, 5);
	TestEqual(TEXT("SetFrom90kHz HNS"), Value.GetAsHNS(), (int64)1000);

	Value.SetFromTimespan(FTimespan(12345), 6);
	TestEqual(TEXT("SetFromTimespan HNS"), Value.GetAsHNS(), (int64)12345);
	TestFalse(TEXT("SetFromTimespan finite is not infinity"), Value.IsInfinity());
	Value.SetFromTimespan(FTimespan::MaxValue());
	TestTrue(TEXT("SetFromTimespan MaxValue is positive infinity"), Value.IsPositiveInfinity());

	FTimeValue Assigned;
	Assigned = FTimeValue((int64)77, (int64)12);
	TestEqual(TEXT("Assignment HNS"), Assigned.GetAsHNS(), (int64)77);
	return true;
}

/*
	Relational operators order finite values and infinities, ignore the sequence index and are false when a side is invalid.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeCompareTest, "Media.ElectraCodecs.Contract.PlayerTime.RelationalOperators", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeCompareTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const FTimeValue Three((int64)3);
	const FTimeValue Five((int64)5);
	const FTimeValue FiveOtherSequence((int64)5, (int64)2);
	const FTimeValue PosInf = FTimeValue::GetPositiveInfinity();
	const FTimeValue NegInf = FTimeValue::GetNegativeInfinity();
	FTimeValue InvalidA;
	FTimeValue InvalidB;
	InvalidB.SetSequenceIndex(3);

	TestTrue(TEXT("Two invalid values are equal"), InvalidA == InvalidB);
	TestTrue(TEXT("Sequence index is ignored by =="), Five == FiveOtherSequence);
	TestTrue(TEXT("Valid and invalid differ"), Five != InvalidA);
	TestTrue(TEXT("Finite differs from infinity"), Five != PosInf);

	TestTrue(TEXT("3 < 5"), Three < Five);
	TestFalse(TEXT("5 < 3"), Five < Three);
	TestTrue(TEXT("Finite < +inf"), Five < PosInf);
	TestFalse(TEXT("Finite < -inf"), Five < NegInf);
	TestFalse(TEXT("+inf < finite"), PosInf < Five);
	TestTrue(TEXT("-inf < finite"), NegInf < Five);
	TestTrue(TEXT("-inf < +inf"), NegInf < PosInf);
	TestFalse(TEXT("+inf < +inf"), PosInf < PosInf);
	TestFalse(TEXT("Invalid < finite"), InvalidA < Five);
	TestFalse(TEXT("Finite < invalid"), Five < InvalidA);

	TestTrue(TEXT("5 <= 5"), Five <= FiveOtherSequence);
	TestTrue(TEXT("3 <= 5"), Three <= Five);
	TestFalse(TEXT("5 <= 3"), Five <= Three);
	TestFalse(TEXT("Invalid <= finite"), InvalidA <= Five);

	TestTrue(TEXT("5 > 3"), Five > Three);
	TestFalse(TEXT("5 > 5"), Five > FiveOtherSequence);
	TestTrue(TEXT("+inf > finite"), PosInf > Five);
	TestFalse(TEXT("Finite > invalid"), Five > InvalidA);

	TestTrue(TEXT("5 >= 5"), Five >= FiveOtherSequence);
	TestFalse(TEXT("3 >= 5"), Three >= Five);
	TestTrue(TEXT("+inf >= finite"), PosInf >= Five);
	TestFalse(TEXT("Invalid >= finite"), InvalidA >= Five);
	return true;
}

/*
	Compound assignment operators keep invalid values invalid and turn overflow, infinity and division by zero into positive infinity.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeCompoundTest, "Media.ElectraCodecs.Contract.PlayerTime.CompoundArithmetic", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeCompoundTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const FTimeValue Invalid;
	const FTimeValue PosInf = FTimeValue::GetPositiveInfinity();

	FTimeValue Value((int64)100);
	Value += FTimeValue((int64)50);
	TestEqual(TEXT("100 += 50"), Value.GetAsHNS(), (int64)150);

	Value.SetFromHNS(0x7ffffffffffffff0LL);
	Value += FTimeValue((int64)0x100);
	TestTrue(TEXT("Overflowing += gives positive infinity"), Value.IsPositiveInfinity());

	Value.SetFromHNS(100);
	Value += PosInf;
	TestTrue(TEXT("Finite += +inf gives positive infinity"), Value.IsPositiveInfinity());

	Value.SetFromHNS(100);
	Value += Invalid;
	TestFalse(TEXT("Finite += invalid gives invalid"), Value.IsValid());

	FTimeValue InvalidValue;
	InvalidValue += FTimeValue((int64)100);
	TestFalse(TEXT("Invalid += finite stays invalid"), InvalidValue.IsValid());

	Value.SetFromHNS(100);
	Value -= FTimeValue((int64)30);
	TestEqual(TEXT("100 -= 30"), Value.GetAsHNS(), (int64)70);
	Value -= Invalid;
	TestFalse(TEXT("Finite -= invalid gives invalid"), Value.IsValid());
	Value.SetToPositiveInfinity();
	Value -= FTimeValue((int64)30);
	TestTrue(TEXT("+inf -= finite stays positive infinity"), Value.IsPositiveInfinity());

	Value.SetFromHNS(100);
	Value /= 4;
	TestEqual(TEXT("100 /= 4"), Value.GetAsHNS(), (int64)25);
	Value /= 0;
	TestTrue(TEXT("Division by zero gives positive infinity"), Value.IsPositiveInfinity());
	InvalidValue.SetToInvalid();
	InvalidValue /= 2;
	TestFalse(TEXT("Invalid /= 2 stays invalid"), InvalidValue.IsValid());

	Value.SetFromHNS(100);
	Value *= 3;
	TestEqual(TEXT("100 *= 3"), Value.GetAsHNS(), (int64)300);
	Value.SetToPositiveInfinity();
	Value *= 2;
	TestTrue(TEXT("+inf *= 2 stays positive infinity"), Value.IsPositiveInfinity());
	return true;
}

/*
	Binary and unary operators return a new value with the same rules as the compound operators and keep the sequence index.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraPlayerTimeBinaryTest, "Media.ElectraCodecs.Contract.PlayerTime.BinaryAndUnaryArithmetic", ElectraPlayerTimeTests::TestFlags)
bool FElectraPlayerTimeBinaryTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const FTimeValue Invalid;
	const FTimeValue PosInf = FTimeValue::GetPositiveInfinity();
	const FTimeValue Hundred((int64)100, (int64)4);
	const FTimeValue Thirty((int64)30);

	TestEqual(TEXT("100 + 30"), (Hundred + Thirty).GetAsHNS(), (int64)130);
	TestTrue(TEXT("Overflowing + gives positive infinity"), (FTimeValue((int64)0x7ffffffffffffff0LL) + FTimeValue((int64)0x100)).IsPositiveInfinity());
	TestTrue(TEXT("Finite + +inf gives positive infinity"), (Hundred + PosInf).IsPositiveInfinity());
	TestFalse(TEXT("Invalid + finite is invalid"), (Invalid + Thirty).IsValid());

	TestEqual(TEXT("100 - 30"), (Hundred - Thirty).GetAsHNS(), (int64)70);
	TestTrue(TEXT("+inf - finite gives positive infinity"), (PosInf - Thirty).IsPositiveInfinity());
	TestFalse(TEXT("Finite - invalid is invalid"), (Hundred - Invalid).IsValid());

	TestEqual(TEXT("100 << 2"), (Hundred << 2).GetAsHNS(), (int64)400);
	TestEqual(TEXT("<< keeps sequence index"), (Hundred << 2).GetSequenceIndex(), (int64)4);
	TestTrue(TEXT("+inf << 1 stays positive infinity"), (PosInf << 1).IsPositiveInfinity());
	TestFalse(TEXT("Invalid << 1 stays invalid"), (Invalid << 1).IsValid());

	TestEqual(TEXT("100 >> 2"), (Hundred >> 2).GetAsHNS(), (int64)25);
	TestTrue(TEXT("+inf >> 1 stays positive infinity"), (PosInf >> 1).IsPositiveInfinity());
	TestFalse(TEXT("Invalid >> 1 stays invalid"), (Invalid >> 1).IsValid());

	TestEqual(TEXT("100 * 3"), (Hundred * 3).GetAsHNS(), (int64)300);
	TestTrue(TEXT("+inf * 2 stays positive infinity"), (PosInf * 2).IsPositiveInfinity());
	TestFalse(TEXT("Invalid * 2 stays invalid"), (Invalid * 2).IsValid());

	TestEqual(TEXT("100 / 4"), (Hundred / 4).GetAsHNS(), (int64)25);
	TestTrue(TEXT("Finite / 0 gives positive infinity"), (Hundred / 0).IsPositiveInfinity());

	const FTimeValue Negated = -Hundred;
	TestEqual(TEXT("Unary minus"), Negated.GetAsHNS(), (int64)-100);
	TestEqual(TEXT("Unary minus keeps sequence index"), Negated.GetSequenceIndex(), (int64)4);
	TestEqual(TEXT("Abs of negative"), Negated.Abs().GetAsHNS(), (int64)100);
	TestEqual(TEXT("Abs of positive"), Hundred.Abs().GetAsHNS(), (int64)100);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
