// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceCaptureRing.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

/** The commit rule alone: committed points keep the spacing at any frame rate, the newest point always holds the newest frame, landings commit, and a restart empties. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceCaptureRingTest, "Cadence.CaptureRing",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceCaptureRingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence;
	constexpr double Depth = 0.9;
	constexpr int32 Slots = 128;
	constexpr double Spacing = Depth / Slots;

	/** Three seconds of frames at each rate: the committed rate never exceeds one per spacing, and the held points cover the depth once the ring filled. */
	for (const int32 Fps : { 30, 60, 142, 144, 240, 1000 })
	{
		FCadenceCaptureRing Ring;
		Ring.Reset(Slots, Spacing);
		const double Dt = 1.0 / Fps;
		int32 NumCommittedInSecond = 0;
		int32 MaxCommittedPerSecond = 0;
		int64 LastOrdinal = INDEX_NONE;
		bool bLastCommitted = false;
		double Instant = 0.0;
		for (int32 Frame = 1; Frame <= 3 * Fps; ++Frame, Instant += Dt)
		{
			const int64 Ordinal = Ring.Open(static_cast<uint64>(Frame), Instant);
			TestTrue(FString::Printf(TEXT("%d fps: the ordinal never goes down"), Fps), Ordinal >= LastOrdinal);
			TestEqual(FString::Printf(TEXT("%d fps: the newest point holds the newest frame"), Fps), Ring.NewestFrame(), static_cast<uint64>(Frame));
			TestEqual(FString::Printf(TEXT("%d fps: the newest frame is found"), Fps), Ring.FindOrdinal(static_cast<uint64>(Frame)), Ordinal);
			const bool bCommitted = Ring.PointAt(Ordinal)->bCommitted;
			if (bCommitted && (Ordinal != LastOrdinal || !bLastCommitted))
			{
				++NumCommittedInSecond;
			}
			LastOrdinal = Ordinal;
			bLastCommitted = bCommitted;
			if (Frame % Fps == 0)
			{
				MaxCommittedPerSecond = FMath::Max(MaxCommittedPerSecond, NumCommittedInSecond);
				NumCommittedInSecond = 0;
			}
		}
		TestTrue(FString::Printf(TEXT("%d fps: at most one committed point per spacing (%d per second)"), Fps, MaxCommittedPerSecond), MaxCommittedPerSecond <= FMath::CeilToInt32(1.0 / Spacing) + 1);
		const double Covered = Ring.PointAt(Ring.Newest())->InstantSeconds - Ring.PointAt(Ring.Oldest())->InstantSeconds;
		const double Expected = FMath::Min(Depth - 2.0 * Spacing, 3.0 - 2.0 * Dt);
		TestTrue(FString::Printf(TEXT("%d fps: the held points cover %.3f s, at least %.3f"), Fps, Covered, Expected), Covered >= Expected);
		if (Fps <= 142)
		{
			TestEqual(FString::Printf(TEXT("%d fps: every frame commits, so the ring holds one point per frame"), Fps), Ring.NumCommitted(), FMath::Min(Slots, 3 * Fps));
		}
	}

	/** The provisional point: overwritten by the next frame, kept once a state lands in it. */
	{
		FCadenceCaptureRing Ring;
		Ring.Reset(Slots, Spacing);
		const int64 First = Ring.Open(10, 0.0);
		TestTrue(TEXT("the first point commits at once"), Ring.PointAt(First)->bCommitted);
		const int64 Second = Ring.Open(11, 0.002);
		TestEqual(TEXT("a frame inside the spacing opens a provisional point"), Second, First + 1);
		TestFalse(TEXT("which is not committed"), Ring.PointAt(Second)->bCommitted);
		const int64 Third = Ring.Open(12, 0.004);
		TestEqual(TEXT("the next frame inside the spacing overwrites the provisional point"), Third, Second);
		TestEqual(TEXT("so frame 11 is no longer held"), Ring.FindOrdinal(11), static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("and the earliest point at or past 11 is frame 12's"), Ring.FindOrdinalAtOrPast(11), Third);
		TestEqual(TEXT("the last point at or before 11 is frame 10's"), Ring.FindOrdinalAtOrBefore(11), First);
		TestEqual(TEXT("at or before 12 is frame 12's own"), Ring.FindOrdinalAtOrBefore(12), Third);
		TestEqual(TEXT("at or before 99 is the newest"), Ring.FindOrdinalAtOrBefore(99), Third);
		TestEqual(TEXT("nothing is at or before 9"), Ring.FindOrdinalAtOrBefore(9), static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("frame 11 lands in frame 12's point"), Ring.FindLandingOrdinal(11), Third);
		TestEqual(TEXT("a frame before the oldest point lands nowhere"), Ring.FindLandingOrdinal(9), static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("nor does one past the newest"), Ring.FindLandingOrdinal(99), static_cast<int64>(INDEX_NONE));
		TestTrue(TEXT("a landing commits the provisional point"), Ring.Commit(12));
		const int64 Fourth = Ring.Open(13, 0.005);
		TestEqual(TEXT("so the next frame opens a new point"), Fourth, Third + 1);
		TestFalse(TEXT("provisional again inside the spacing"), Ring.PointAt(Fourth)->bCommitted);
		const int64 Fifth = Ring.Open(14, 0.012);
		TestEqual(TEXT("a frame past the spacing writes the provisional point"), Fifth, Fourth);
		TestTrue(TEXT("and commits it"), Ring.PointAt(Fifth)->bCommitted);
		TestFalse(TEXT("a frame nothing captured commits nothing"), Ring.Commit(99));
		TestEqual(TEXT("the oldest frame is the first"), Ring.OldestFrame(), static_cast<uint64>(10));
		const int64 Sixth = Ring.Open(15, 0.006);
		TestEqual(TEXT("a clock that went back opens a new point"), Sixth, Fifth + 1);
		TestTrue(TEXT("committed, the spacing counting from it"), Ring.PointAt(Sixth)->bCommitted);
		Ring.Open(3, 0.013);
		TestEqual(TEXT("a frame before the newest starts the ring over"), Ring.Newest(), static_cast<int64>(0));
		TestEqual(TEXT("with that frame alone"), Ring.OldestFrame(), static_cast<uint64>(3));
		Ring.Empty();
		TestFalse(TEXT("empty holds nothing"), Ring.HasAny());
	}

	/** The boundary searches a coalesced group ends its step at: the first landing after a frame (the group ends before it). */
	{
		constexpr uint64 None = TNumericLimits<uint64>::Max();
		FCadenceCaptureRing Ring;
		Ring.Reset(Slots, Spacing);
		for (uint64 Frame = 10; Frame <= 20; ++Frame)
		{
			Ring.Open(Frame, static_cast<double>(Frame - 10) * 0.01);
		}
		TestTrue(TEXT("frame 13 lands"), Ring.CommitBoundary(13));
		TestTrue(TEXT("frame 17 lands"), Ring.CommitBoundary(17));
		TestEqual(TEXT("the first boundary after 10 up to 20 is 13"), Ring.FirstBoundaryFrameAfter(10, 20), static_cast<uint64>(13));
		TestEqual(TEXT("the range start does not count: the first boundary after 13 up to 20 is 17"), Ring.FirstBoundaryFrameAfter(13, 20), static_cast<uint64>(17));
		TestEqual(TEXT("no timeout boundary yet"), Ring.FirstTimeoutBoundaryFrameAfter(10, 20), None);
		TestTrue(TEXT("a timeout correction lands at 15"), Ring.CommitTimeoutBoundary(15));
		TestEqual(TEXT("the first timeout boundary after 10 is 15"), Ring.FirstTimeoutBoundaryFrameAfter(10, 20), static_cast<uint64>(15));
		TestEqual(TEXT("and none after 15"), Ring.FirstTimeoutBoundaryFrameAfter(15, 20), None);
		TestEqual(TEXT("a timeout boundary is a resim boundary too"), Ring.FirstBoundaryFrameAfter(13, 20), static_cast<uint64>(15));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
