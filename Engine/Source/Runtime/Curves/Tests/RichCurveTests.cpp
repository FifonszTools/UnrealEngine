// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Curves/RichCurve.h"
#include "TestHarness.h"

#include <catch2/catch_approx.hpp>

namespace UE::Curves::Tests
{

namespace
{
	constexpr float GRichCurveTolerance = 1.e-4f;

	// Keys at times and values, each joining the next with the interpolation given.
	FRichCurve MakeCurve(std::initializer_list<TPair<float, float>> Keys, ERichCurveInterpMode InterpMode = RCIM_Linear)
	{
		FRichCurve Curve;
		for (const TPair<float, float>& Key : Keys)
		{
			Curve.SetKeyInterpMode(Curve.AddKey(Key.Key, Key.Value), InterpMode);
		}
		return Curve;
	}

	// The handle of the key at the index, in time order.
	FKeyHandle KeyHandleAt(const FRichCurve& Curve, int32 Index)
	{
		auto It = Curve.GetKeyHandleIterator();
		for (int32 Skip = 0; Skip < Index; ++Skip)
		{
			++It;
		}
		return *It;
	}
}

TEST_CASE("Curves::RichCurve::A curve with no keys gives the default value", "[Curves][RichCurve]")
{
	const FRichCurve Curve;
	CHECK(Curve.IsEmpty());
	CHECK(Curve.GetNumKeys() == 0);
	CHECK(Curve.Eval(0.5f) == 0.f);
	CHECK(Curve.Eval(0.5f, 7.f) == 7.f);
}

TEST_CASE("Curves::RichCurve::A curve with one key gives its value at any time", "[Curves][RichCurve]")
{
	const FRichCurve Curve = MakeCurve({ { 2.f, 3.f } });
	CHECK(Curve.Eval(-10.f) == 3.f);
	CHECK(Curve.Eval(2.f) == 3.f);
	CHECK(Curve.Eval(10.f) == 3.f);
}

TEST_CASE("Curves::RichCurve::Keys are kept in time order", "[Curves][RichCurve]")
{
	FRichCurve Curve;
	Curve.AddKey(1.f, 10.f);
	Curve.AddKey(-1.f, -10.f);
	Curve.AddKey(0.f, 0.f);

	REQUIRE(Curve.GetNumKeys() == 3);
	const TArray<FRichCurveKey>& Keys = Curve.GetConstRefOfKeys();
	CHECK(Keys[0].Time == -1.f);
	CHECK(Keys[1].Time == 0.f);
	CHECK(Keys[2].Time == 1.f);
	CHECK(Curve.GetFirstKey().Value == -10.f);
	CHECK(Curve.GetLastKey().Value == 10.f);
}

TEST_CASE("Curves::RichCurve::Linear keys give straight lines between them", "[Curves][RichCurve]")
{
	const FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f }, { 3.f, 0.f } });
	CHECK(Curve.Eval(0.f) == Catch::Approx(0.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(0.25f) == Catch::Approx(2.5f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(1.f) == Catch::Approx(10.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(2.f) == Catch::Approx(5.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(3.f) == Catch::Approx(0.f).margin(GRichCurveTolerance));
}

TEST_CASE("Curves::RichCurve::A constant key holds its value until the next key", "[Curves][RichCurve]")
{
	const FRichCurve Curve = MakeCurve({ { 0.f, 1.f }, { 1.f, 5.f } }, RCIM_Constant);
	CHECK(Curve.Eval(0.f) == 1.f);
	CHECK(Curve.Eval(0.99f) == 1.f);
	CHECK(Curve.Eval(1.f) == 5.f);
}

TEST_CASE("Curves::RichCurve::Cubic keys with flat tangents ease in and out", "[Curves][RichCurve]")
{
	FRichCurve Curve;
	for (const TPair<float, float> Key : { TPair<float, float>(0.f, 0.f), TPair<float, float>(1.f, 1.f) })
	{
		const FKeyHandle Handle = Curve.AddKey(Key.Key, Key.Value);
		Curve.SetKeyInterpMode(Handle, RCIM_Cubic);
		Curve.SetKeyTangentMode(Handle, RCTM_User, false);
		Curve.GetKey(Handle).ArriveTangent = 0.f;
		Curve.GetKey(Handle).LeaveTangent = 0.f;
	}

	// 3t^2 - 2t^3
	CHECK(Curve.Eval(0.25f) == Catch::Approx(0.15625f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(0.5f) == Catch::Approx(0.5f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(0.75f) == Catch::Approx(0.84375f).margin(GRichCurveTolerance));
}

TEST_CASE("Curves::RichCurve::Auto tangents are flat at a peak", "[Curves][RichCurve]")
{
	FRichCurve Curve;
	for (const TPair<float, float> Key : { TPair<float, float>(0.f, 0.f), TPair<float, float>(1.f, 1.f), TPair<float, float>(2.f, 0.f) })
	{
		const FKeyHandle Handle = Curve.AddKey(Key.Key, Key.Value);
		Curve.SetKeyInterpMode(Handle, RCIM_Cubic);
		Curve.SetKeyTangentMode(Handle, RCTM_Auto, false);
	}
	const FKeyHandle Peak = KeyHandleAt(Curve, 1);
	// Start from tangents that are not flat, so a pass that leaves them alone shows
	Curve.GetKey(Peak).ArriveTangent = 5.f;
	Curve.GetKey(Peak).LeaveTangent = 5.f;
	Curve.AutoSetTangents();

	CHECK(Curve.GetKey(Peak).ArriveTangent == Catch::Approx(0.f).margin(GRichCurveTolerance));
	CHECK(Curve.GetKey(Peak).LeaveTangent == Catch::Approx(0.f).margin(GRichCurveTolerance));
	// The curve never goes over the peak, and mirrors itself around it
	CHECK(Curve.Eval(1.f) == Catch::Approx(1.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(0.5f) == Catch::Approx(Curve.Eval(1.5f)).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(0.9f) <= 1.f + GRichCurveTolerance);
}

TEST_CASE("Curves::RichCurve::Before the first key and after the last the curve extrapolates", "[Curves][RichCurve]")
{
	FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });

	// Constant is the default
	CHECK(Curve.PreInfinityExtrap == RCCE_Constant);
	CHECK(Curve.PostInfinityExtrap == RCCE_Constant);
	CHECK(Curve.Eval(-1.f) == Catch::Approx(0.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(2.f) == Catch::Approx(10.f).margin(GRichCurveTolerance));

	// Linear carries on along the slope of the end key
	Curve.PreInfinityExtrap = RCCE_Linear;
	Curve.PostInfinityExtrap = RCCE_Linear;
	CHECK(Curve.Eval(-1.f) == Catch::Approx(-10.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(2.f) == Catch::Approx(20.f).margin(GRichCurveTolerance));

	// Cycle repeats the curve over its time range
	Curve.PreInfinityExtrap = RCCE_Cycle;
	Curve.PostInfinityExtrap = RCCE_Cycle;
	CHECK(Curve.Eval(1.5f) == Catch::Approx(5.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(2.25f) == Catch::Approx(2.5f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(-0.25f) == Catch::Approx(7.5f).margin(GRichCurveTolerance));

	// CycleWithOffset starts every repeat where the one before ended
	Curve.PreInfinityExtrap = RCCE_CycleWithOffset;
	Curve.PostInfinityExtrap = RCCE_CycleWithOffset;
	CHECK(Curve.Eval(1.5f) == Catch::Approx(15.f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(-0.25f) == Catch::Approx(-2.5f).margin(GRichCurveTolerance));

	// Oscillate plays it back and forth
	Curve.PreInfinityExtrap = RCCE_Oscillate;
	Curve.PostInfinityExtrap = RCCE_Oscillate;
	CHECK(Curve.Eval(1.25f) == Catch::Approx(7.5f).margin(GRichCurveTolerance));
	CHECK(Curve.Eval(2.f) == Catch::Approx(0.f).margin(GRichCurveTolerance));
}

TEST_CASE("Curves::RichCurve::A key handle keeps naming its key as other keys come and go", "[Curves][RichCurve]")
{
	FRichCurve Curve;
	const FKeyHandle Late = Curve.AddKey(2.f, 20.f);
	Curve.AddKey(0.f, 0.f);
	Curve.AddKey(1.f, 10.f);

	CHECK(Curve.GetKeyTime(Late) == 2.f);
	CHECK(Curve.GetKeyValue(Late) == 20.f);
	Curve.SetKeyValue(Late, 30.f);
	CHECK(Curve.Eval(2.f) == Catch::Approx(30.f).margin(GRichCurveTolerance));

	Curve.DeleteKey(Late);
	CHECK(Curve.GetNumKeys() == 2);
	CHECK(!Curve.IsKeyHandleValid(Late));
}

TEST_CASE("Curves::RichCurve::A key at a time that is taken replaces its value", "[Curves][RichCurve]")
{
	FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });
	const FKeyHandle Existing = KeyHandleAt(Curve, 1);

	const FKeyHandle Updated = Curve.UpdateOrAddKey(1.f, 12.f);
	CHECK(Curve.GetNumKeys() == 2);
	CHECK(Updated == Existing);
	CHECK(Curve.GetKeyValue(Existing) == 12.f);

	// Within the tolerance counts as the same time
	Curve.UpdateOrAddKey(1.0005f, 13.f, false, 0.001f);
	CHECK(Curve.GetNumKeys() == 2);
	CHECK(Curve.GetKeyValue(Existing) == 13.f);

	Curve.UpdateOrAddKey(2.f, 1.f);
	CHECK(Curve.GetNumKeys() == 3);
}

TEST_CASE("Curves::RichCurve::A curve reports the range of its keys", "[Curves][RichCurve]")
{
	const FRichCurve Curve = MakeCurve({ { -1.f, 3.f }, { 0.5f, -2.f }, { 4.f, 5.f } });

	float MinTime = 0.f, MaxTime = 0.f, MinValue = 0.f, MaxValue = 0.f;
	Curve.GetTimeRange(MinTime, MaxTime);
	Curve.GetValueRange(MinValue, MaxValue);
	CHECK(MinTime == -1.f);
	CHECK(MaxTime == 4.f);
	CHECK(MinValue == -2.f);
	CHECK(MaxValue == 5.f);
}

TEST_CASE("Curves::RichCurve::A curve is constant when all its keys are within the tolerance", "[Curves][RichCurve]")
{
	CHECK(FRichCurve().IsConstant(0.f));
	CHECK(MakeCurve({ { 0.f, 2.f }, { 1.f, 2.f }, { 5.f, 2.f } }).IsConstant(0.f));

	const FRichCurve Nearly = MakeCurve({ { 0.f, 2.f }, { 1.f, 2.05f } });
	CHECK(!Nearly.IsConstant(0.01f));
	CHECK(Nearly.IsConstant(0.1f));
}

TEST_CASE("Curves::RichCurve::Curves compare by their keys and their extrapolation", "[Curves][RichCurve]")
{
	const FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });
	FRichCurve Other = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });
	CHECK(Curve == Other);

	Other.PostInfinityExtrap = RCCE_Linear;
	CHECK(!(Curve == Other));

	Other = MakeCurve({ { 0.f, 0.f }, { 1.f, 11.f } });
	CHECK(!(Curve == Other));
}

TEST_CASE("Curves::RichCurve::Resetting a curve takes all its keys", "[Curves][RichCurve]")
{
	FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });
	Curve.Reset();
	CHECK(Curve.IsEmpty());
	CHECK(Curve.Eval(0.5f, 4.f) == 4.f);
}

TEST_CASE("Curves::RichCurve::Setting the keys replaces them", "[Curves][RichCurve]")
{
	FRichCurve Curve = MakeCurve({ { 0.f, 0.f }, { 1.f, 10.f } });
	TArray<FRichCurveKey> Keys;
	Keys.Add(FRichCurveKey(0.f, 4.f));
	Keys.Add(FRichCurveKey(2.f, 8.f));
	Curve.SetKeys(Keys);

	CHECK(Curve.GetNumKeys() == 2);
	CHECK(Curve.Eval(1.f) == Catch::Approx(6.f).margin(GRichCurveTolerance));
	CHECK(Curve.GetCopyOfKeys().Num() == 2);
}

} // namespace UE::Curves::Tests

#endif // WITH_LOW_LEVEL_TESTS
