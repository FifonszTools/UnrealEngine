// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace UE::Online::Trace
{

/** What the drain reads the time from. GetCycles must count in the platform's cycle counter, which spans stamp. */
class ITracingClock
{
public:
	virtual ~ITracingClock() = default;

	virtual uint64 GetCycles() const = 0;

	virtual double GetSecondsPerCycle() const = 0;

	/** Nanoseconds since 1970-01-01 UTC; negative when it cannot be read. */
	virtual int64 GetUnixNanoseconds() const = 0;
};

/** Lives as long as the process. */
ITracingClock& GetPlatformTracingClock();

/**
 * Converts cycles to epoch nanoseconds from one cycle count and wall time read together. Drain only; not thread-safe.
 */
class FTracingTimeAnchor
{
public:
	/** What a conversion noticed. */
	enum class EResult : uint8
	{
		Exact,
		/** Raised to no earlier than a time converted before, or a duration was negative. */
		Clamped,
	};

	/**
	 * A failed read keeps the old anchor; false then. A new anchor never maps a later cycle count earlier than one
	 * converted already: it is raised and marked clamped until the next re-sync.
	 */
	bool Resync(const ITracingClock& Clock);

	bool IsValid() const
	{
		return bValid;
	}

	/** Raised at its last re-sync, because the wall clock went backwards. */
	bool IsClamped() const
	{
		return bClamped;
	}

	/** Notes nothing: for a time reported beside spans, never stamped on one. */
	int64 Peek(const uint64 Cycles) const
	{
		return Map(Cycles);
	}

	/** Noted, so no later re-sync maps a later count earlier. */
	int64 Convert(uint64 Cycles);

	/** From one anchor, so the end is never before the start. */
	EResult ConvertSpan(uint64 StartCycles, uint64 EndCycles, int64& OutStart, int64& OutEnd);

private:
	/** Cycle reads further apart than this around the wall read are read again. */
	static constexpr double MaxResyncGapSeconds = 100e-6;
	static constexpr int32 MaxResyncTries = 4;

	int64 Map(uint64 Cycles) const;

	uint64 AnchorCycles = 0;
	int64 AnchorNanoseconds = 0;
	double NanosecondsPerCycle = 0.0;
	/** The latest cycle count converted, and the latest time any anchor mapped it to since: no time given passes it. */
	uint64 LastCycles = 0;
	int64 LastNanoseconds = 0;
	bool bConverted = false;
	bool bValid = false;
	bool bClamped = false;
};

} // UE::Online::Trace
