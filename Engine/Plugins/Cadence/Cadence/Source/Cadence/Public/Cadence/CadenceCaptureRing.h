// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// The capture points of a state cache: the frames captured at consecutive ordinals, the newest one provisional until the spacing since the last committed point passes or a state lands in it.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Math/NumericLimits.h"

#define UE_API CADENCE_API

namespace UE::Cadence
{
	/** Capacity points by ordinal; frames grow with the ordinal, so a frame is found by bisection. */
	struct FCadenceCaptureRing
	{
		struct FPoint
		{
			uint64 Frame = TNumericLimits<uint64>::Max();
			double InstantSeconds = 0.0;
			bool bCommitted = false;
			/** A server state or an timeout-corrected state landed in some source's slot here: a coalesced resim never steps across it, since only the recapture after the frame before it restores them. */
			bool bResimBoundary = false;
			/** A timeout-corrected state landed here: a group ends before it, since only its recapture restores the correction. */
			bool bTimeoutBoundary = false;
			/** A coalesced resim stepped over this point without recapturing it: its predictions are the forward pass's, not the resim's. */
			bool bStale = false;
		};

		/** Sizes the ring for Capacity points at least MinSpacingSeconds apart once committed, forgetting every point. */
		UE_API void Reset(int32 InCapacity, double InMinSpacingSeconds);
		UE_API void Empty();

		int32 Capacity() const
		{
			return Points.Num();
		}

		bool HasAny() const
		{
			return NewestOrdinal != INDEX_NONE;
		}

		int64 Newest() const
		{
			return NewestOrdinal;
		}

		/** The oldest ordinal the ring still holds; INDEX_NONE while empty. */
		int64 Oldest() const
		{
			if (NewestOrdinal == INDEX_NONE)
			{
				return INDEX_NONE;
			}
			const int64 Depth = static_cast<int64>(Points.Num());
			return (NewestOrdinal + 1 > Depth) ? (NewestOrdinal + 1 - Depth) : 0;
		}

		/** The point at Ordinal while the ring holds it. */
		const FPoint* PointAt(int64 Ordinal) const
		{
			return (Ordinal != INDEX_NONE && Ordinal >= Oldest() && Ordinal <= NewestOrdinal) ? &Points[Ordinal % Points.Num()] : nullptr;
		}

		FPoint* PointAt(int64 Ordinal)
		{
			return const_cast<FPoint*>(const_cast<const FCadenceCaptureRing*>(this)->PointAt(Ordinal));
		}

		/** The frame of the oldest held point, Max while empty. */
		uint64 OldestFrame() const
		{
			const FPoint* Point = PointAt(Oldest());
			return Point ? Point->Frame : TNumericLimits<uint64>::Max();
		}

		uint64 NewestFrame() const
		{
			const FPoint* Point = PointAt(NewestOrdinal);
			return Point ? Point->Frame : TNumericLimits<uint64>::Max();
		}

		/** The ordinal whose point captured Frame, or INDEX_NONE. */
		UE_API int64 FindOrdinal(uint64 Frame) const;

		/** The first ordinal whose point captured Frame or a later frame, or INDEX_NONE when every point is older. */
		UE_API int64 FindOrdinalAtOrPast(uint64 Frame) const;

		/** The last ordinal whose point captured Frame or an earlier frame, or INDEX_NONE when every point is newer. */
		UE_API int64 FindOrdinalAtOrBefore(uint64 Frame) const;

		/** The point a frame lands in: the one that captured it or the first after it, while the frame is inside the held span; INDEX_NONE before the oldest point or past the newest. */
		UE_API int64 FindLandingOrdinal(uint64 Frame) const;

		/** Captures Frame at InstantSeconds: into the newest point while it is provisional, else into a new one; a frame at or before the newest point's starts the ring over. Returns the ordinal written. */
		UE_API int64 Open(uint64 Frame, double InstantSeconds);

		/** Marks Frame's point committed, as a landed state or a timeout correction does; false when no point holds Frame. */
		UE_API bool Commit(uint64 Frame);
		/** Commit for a point already found by ordinal. */
		UE_API bool CommitAt(int64 Ordinal);
		/** Commit as a landed var payload or an timeout-corrected state does, which also makes the point a resim boundary. */
		UE_API bool CommitBoundary(uint64 Frame);
		UE_API bool CommitBoundaryAt(int64 Ordinal);
		/** CommitBoundary for a timeout-corrected state: a resim boundary that also marks the point a timeout boundary. */
		UE_API bool CommitTimeoutBoundary(uint64 Frame);
		UE_API bool CommitTimeoutBoundaryAt(int64 Ordinal);

		/** The frame of the first resim boundary after FromFrame and at or before ToFrame, Max when there is none. */
		UE_API uint64 FirstBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const;
		/** The frame of the first timeout boundary after FromFrame and at or before ToFrame, Max when there is none. */
		UE_API uint64 FirstTimeoutBoundaryFrameAfter(uint64 FromFrame, uint64 ToFrame) const;

		UE_API void MarkStaleAt(int64 Ordinal, bool bInStale);
		bool IsStaleAt(int64 Ordinal) const
		{
			const FPoint* Point = PointAt(Ordinal);
			return Point != nullptr && Point->bStale;
		}

		/** Committed points among those held. */
		UE_API int32 NumCommitted() const;

		double MinSpacingSeconds = 0.0;

	private:
		TArray<FPoint> Points;
		int64 NewestOrdinal = INDEX_NONE;
		double LastCommittedInstantSeconds = -1.0;
	};
}

#undef UE_API
