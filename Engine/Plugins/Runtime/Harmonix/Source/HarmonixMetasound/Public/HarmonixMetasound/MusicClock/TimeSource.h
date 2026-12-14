// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "CoreTypes.h"
#include "Math/Vector.h"
#include "HarmonixMidi/MusicTimeRange.h"

namespace Harmonix
{
	enum class ESourceState : uint8
	{
		Stopped,
		Preparing,
		Paused,
		Running
	};

	/** A change of position that playback didn't reach by advancing. */
	enum class ESourceJump : uint8
	{
		None,
		/** Moved to a requested position. */
		Seek,
		/** Wrapped back to the start of the loop region. */
		Loop
	};

	/**
	 * How a source changed over one Update. Every transport request made in a frame folds into one
	 * transition, so Pause then Seek reports Running to Paused with a Seek.
	 */
	struct FSourceTransition
	{
		ESourceState From = ESourceState::Stopped;
		ESourceState To = ESourceState::Stopped;

		/** None when starting or stopping, which move the position but are not jumps. */
		ESourceJump Jump = ESourceJump::None;
	};

	/**
	 * Base class for Time Sources used by the Runtime Music Clock
	 */
	class ITimeSource
	{
	public:
		virtual ~ITimeSource() {}

		/** @return DisplayName of this time source for debugging */
		virtual FString GetDisplayName() const = 0;

		/** @return The location of the Audio Source for this Time Source */
		virtual TOptional<FVector> TryGetAudioSourceLocation() const = 0;

		/**
		 * Used to update the time source once per frame
		 *
		 * CurrentTime, CurrentSourceState, and LatestTransition
		 * Should all be updated & valid for this frame when Update is called
		 */
		virtual void Update() = 0;

		/**
		 * Get the current tme of this time source
		 * Is updated every frame via Update
		 * 
		 * @return Current Time in Seconds
		 */
		virtual double GetCurrentTime() const = 0;

		/**
		 * Get the speed at which time is advancing
		 * 
		 * @return Speed
		 */
		virtual float GetSpeed() const = 0;

		/**
		 * Get whether the source is Running, Stopped, or Paused
		 * 
		 * @return The Current State of the Source
		 */
		virtual ESourceState GetCurrentSourceState() const = 0;

		/**
		 * How the source changed over the last Update: its state before and after, and whether its time jumped.
		 */
		virtual FSourceTransition GetLatestTransition() const = 0;

		// ---- Optional Transport ----
		// Default implementations are no-ops. Override in time sources
		// that support direct transport control (e.g., FWorldTimeSourceController).

		virtual void RequestStart(float StartTime = 0.f) {}
		virtual void RequestStop() {}
		virtual void RequestPause() {}
		virtual void RequestContinue() {}

		/** Seek to an absolute time position in seconds. Default is no-op. */
		virtual void RequestSeek(float TimeInSeconds) {}

		/** Set the playback speed multiplier. Default is no-op. */
		virtual void RequestSetSpeed(float InSpeed) {}

		// ---- Optional Looping ----
		// A looping time source wraps its own time within [StartSeconds, StartSeconds + LengthSeconds)
		// and reports ESourceJump::Loop on the frame it wraps.

		/**
		 * Requesting a loop can "no-op" for sources that don't support direct loop control
		 * @param StartSeconds 
		 * @param LengthSeconds 
		 */
		virtual void RequestSetLoop(float StartSeconds, float LengthSeconds) {}

		/**
		 * clearing a loop can "no-op" for sources that don't support direct loop control
		 */
		virtual void RequestClearLoop() {}

		/**
		 * Return the active loop range actively used by this source
		 */
		virtual TOptional<FTimeRange> GetLoopRange() const { return {}; }
	};
}
