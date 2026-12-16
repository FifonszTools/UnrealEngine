// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceCaptureRing.h"

#include "Math/UnrealMathUtility.h"

namespace UE::Cadence
{
	void FCadenceCaptureRing::Reset(int32 InCapacity, double InMinSpacingSeconds)
	{
		Points.Reset();
		Points.SetNum(FMath::Max(1, InCapacity));
		NewestOrdinal = INDEX_NONE;
		LastCommittedInstantSeconds = -1.0;
		MinSpacingSeconds = FMath::Max(0.0, InMinSpacingSeconds);
	}

	void FCadenceCaptureRing::Empty()
	{
		Points.Empty();
		NewestOrdinal = INDEX_NONE;
		LastCommittedInstantSeconds = -1.0;
	}

	int64 FCadenceCaptureRing::FindOrdinalAtOrPast(uint64 Frame) const
	{
		if (!HasAny())
		{
			return INDEX_NONE;
		}
		const int64 Num = static_cast<int64>(Points.Num());
		int64 Low = Oldest();
		int64 High = NewestOrdinal + 1;
		while (Low < High)
		{
			const int64 Mid = Low + (High - Low) / 2;
			if (Points[Mid % Num].Frame >= Frame)
			{
				High = Mid;
			}
			else
			{
				Low = Mid + 1;
			}
		}
		return (Low <= NewestOrdinal) ? Low : INDEX_NONE;
	}

	int64 FCadenceCaptureRing::FindOrdinal(uint64 Frame) const
	{
		const int64 Ordinal = FindOrdinalAtOrPast(Frame);
		return (Ordinal != INDEX_NONE && Points[Ordinal % Points.Num()].Frame == Frame) ? Ordinal : INDEX_NONE;
	}

	int64 FCadenceCaptureRing::FindOrdinalAtOrBefore(uint64 Frame) const
	{
		const int64 AtOrPast = FindOrdinalAtOrPast(Frame);
		if (AtOrPast == INDEX_NONE)
		{
			return NewestOrdinal;
		}
		if (Points[AtOrPast % Points.Num()].Frame == Frame)
		{
			return AtOrPast;
		}
		return (AtOrPast > Oldest()) ? AtOrPast - 1 : INDEX_NONE;
	}

	int64 FCadenceCaptureRing::FindLandingOrdinal(uint64 Frame) const
	{
		if (!HasAny() || Frame < OldestFrame())
		{
			return INDEX_NONE;
		}
		return FindOrdinalAtOrPast(Frame);
	}

	int64 FCadenceCaptureRing::Open(uint64 Frame, double InstantSeconds)
	{
		if (Points.IsEmpty())
		{
			return INDEX_NONE;
		}
		FPoint* Newest = PointAt(NewestOrdinal);
		if (Newest != nullptr && Frame == Newest->Frame)
		{
			Newest->InstantSeconds = InstantSeconds;
			return NewestOrdinal;
		}
		/** A frame before the newest point: the timeline restarted, so the points before it are no longer this one's. */
		if (Newest != nullptr && Frame < Newest->Frame)
		{
			NewestOrdinal = INDEX_NONE;
			LastCommittedInstantSeconds = -1.0;
			Newest = nullptr;
		}
		if (Newest == nullptr || Newest->bCommitted)
		{
			++NewestOrdinal;
			Newest = &Points[NewestOrdinal % Points.Num()];
			Newest->bCommitted = false;
		}
		Newest->Frame = Frame;
		Newest->InstantSeconds = InstantSeconds;
		Newest->bResimBoundary = false;
		Newest->bTimeoutBoundary = false;
		Newest->bStale = false;
		/** A clock that went back restarted (a step size change re-derives it): the spacing counts from here. */
		if (InstantSeconds < LastCommittedInstantSeconds)
		{
			LastCommittedInstantSeconds = -1.0;
		}
		if (LastCommittedInstantSeconds < 0.0 || InstantSeconds - LastCommittedInstantSeconds >= MinSpacingSeconds - 1e-9)
		{
			Newest->bCommitted = true;
			LastCommittedInstantSeconds = InstantSeconds;
		}
		return NewestOrdinal;
	}

	bool FCadenceCaptureRing::Commit(uint64 Frame)
	{
		return CommitAt(FindOrdinal(Frame));
	}

	bool FCadenceCaptureRing::CommitAt(int64 Ordinal)
	{
		FPoint* Point = PointAt(Ordinal);
		if (Point == nullptr)
		{
			return false;
		}
		if (!Point->bCommitted)
		{
			Point->bCommitted = true;
			LastCommittedInstantSeconds = FMath::Max(LastCommittedInstantSeconds, Point->InstantSeconds);
		}
		return true;
	}

	bool FCadenceCaptureRing::CommitBoundary(uint64 Frame)
	{
		return CommitBoundaryAt(FindOrdinal(Frame));
	}

	bool FCadenceCaptureRing::CommitBoundaryAt(int64 Ordinal)
	{
		if (!CommitAt(Ordinal))
		{
			return false;
		}
		Points[Ordinal % Points.Num()].bResimBoundary = true;
		return true;
	}

	bool FCadenceCaptureRing::CommitTimeoutBoundary(uint64 Frame)
	{
		return CommitTimeoutBoundaryAt(FindOrdinal(Frame));
	}

	bool FCadenceCaptureRing::CommitTimeoutBoundaryAt(int64 Ordinal)
	{
		if (!CommitBoundaryAt(Ordinal))
		{
			return false;
		}
		Points[Ordinal % Points.Num()].bTimeoutBoundary = true;
		return true;
	}

	uint64 FCadenceCaptureRing::FirstTimeoutBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const
	{
		if (FromFrame >= ToFrame)
		{
			return TNumericLimits<uint64>::Max();
		}
		for (int64 Ordinal = FindOrdinalAtOrPast(FromFrame + 1); Ordinal != INDEX_NONE && Ordinal <= NewestOrdinal; ++Ordinal)
		{
			const FPoint& Point = Points[Ordinal % Points.Num()];
			if (Point.Frame > ToFrame)
			{
				break;
			}
			if (Point.bTimeoutBoundary)
			{
				return Point.Frame;
			}
		}
		return TNumericLimits<uint64>::Max();
	}

	uint64 FCadenceCaptureRing::FirstBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const
	{
		/** An empty range holds no boundary; this also keeps FromFrame + 1 from wrapping at the largest frame. */
		if (FromFrame >= ToFrame)
		{
			return TNumericLimits<uint64>::Max();
		}
		for (int64 Ordinal = FindOrdinalAtOrPast(FromFrame + 1); Ordinal != INDEX_NONE && Ordinal <= NewestOrdinal; ++Ordinal)
		{
			const FPoint& Point = Points[Ordinal % Points.Num()];
			if (Point.Frame > ToFrame)
			{
				break;
			}
			if (Point.bResimBoundary)
			{
				return Point.Frame;
			}
		}
		return TNumericLimits<uint64>::Max();
	}

	void FCadenceCaptureRing::MarkStaleAt(int64 Ordinal, bool bInStale)
	{
		if (FPoint* Point = PointAt(Ordinal))
		{
			Point->bStale = bInStale;
		}
	}

	int32 FCadenceCaptureRing::NumCommitted() const
	{
		int32 Num = 0;
		for (int64 Ordinal = Oldest(); Ordinal != INDEX_NONE && Ordinal <= NewestOrdinal; ++Ordinal)
		{
			Num += Points[Ordinal % Points.Num()].bCommitted ? 1 : 0;
		}
		return Num;
	}
}
