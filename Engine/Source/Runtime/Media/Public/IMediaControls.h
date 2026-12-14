// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Timespan.h"
#include "Misc/Optional.h"


/**
 * Available media controls.
 */
enum class EMediaControl
{
	/** Block on fetch. */
	BlockOnFetch,

	/** Pause playback. */
	Pause,

	/** Resume playback. */
	Resume,

	/** Seek to playback position (while updating output). */
	Scrub,

	/** Seek to playback position. */
	Seek,

	/** Playback of a range. */
	PlaybackRange,

	/** Playback that tries to gradually match a specified time. */
	SyncPlayback
};


/**
 * Directions for seeking in media.
 */
enum class EMediaSeekDirection
{
	/** Seek backwards from current position. */
	Backward,

	/** Seek from the beginning of the media. */
	Beginning,

	/** Seek from the end of the media. */
	End,

	/** Seek forward from current position. */
	Forward
};


/**
 * Thinning modes for playback rates.
 */
enum class EMediaRateThinning
{
	/** Frames will be skipped to accommodate play rate. */
	Thinned,

	/** No frames will be skipped. */
	Unthinned
};


/**
 * Possible states of media playback.
 */
enum class EMediaState
{
	/** Media has been closed and cannot be played again. */
	Closed,

	/** Unrecoverable error occurred during playback. */
	Error,

	/** Playback has been paused, but can be resumed. */
	Paused,

	/** Media is currently playing. */
	Playing,

	/** Media is being prepared for playback. */
	Preparing,

	/** Playback has been stopped, but can be restarted. */
	Stopped
};


/**
 * Available media player status flags.
 */
enum class EMediaStatus
{
	/** No flags set. */
	None = 0x0,

	/** Player is buffering data. */
	Buffering = 0x1,

	/** Player is connecting to a media source. */
	Connecting = 0x2
};


ENUM_CLASS_FLAGS(EMediaStatus);


/**
 * Different types of media timeline ranges.
 */
enum class EMediaTimeRangeType
{
	/** Total absolute time range as defined by the media. */
	Absolute,

	/** Current time range of the media, set by media internal means or through API calls. */
	Current
};


/**
 * Parameters for synchronized playback, passed to SetSyncTime() when starting it.
 */
struct FMediaSyncParams
{
	// Static only synchronizes once while dynamic (bAsStatic = false) attempts to keep synchronization during playout.
	bool bAsStatic { false };
	// Minimum gradual time adjustment rate.
	float MinRate { 0.9f };
	// Maximum gradual time adjustment rate.
	float MaxRate { 1.1f };
	// Seconds added to the target of a seek to make up for the time the seek takes. Not applied near the start of the playback range or when it would go past its end.
	float SeekLead { 0.5f };
	// Seconds after the start of the playback range below which a seek gets no lead, so that starting playback shows the beginning.
	float LateJoinThreshold { 2.0f };
	// Difference in seconds between the target and the play position above which a seek is performed.
	float ReseekLimit { 4.0f };
	// Difference in seconds below which playback is considered in sync.
	float Deadband { 0.12f };
};


/**
 * Operation to perform with SetSyncTime().
 */
enum class EMediaSyncTimeOp
{
	/** Engage synchronized playback. If already engaged this starts it over. */
	Start,

	/** Re-anchor the synchronization to the given times. */
	Update,

	/** Leave synchronized playback at the current position. The times are ignored. */
	Stop
};


/**
 * State of synchronized playback.
 */
enum class EMediaSyncPlaybackState
{
	/** Synchronized playback is not engaged. */
	Inactive,

	/** The synchronized event has not started yet. Nothing is being played. */
	WaitingForStart,

	/** Synchronized playback is engaged but not in sync. */
	Synchronizing,

	/** Playback is in sync. */
	InSync,

	/** The synchronized event has ended. */
	Ended
};


/**
 * Additional parameters passed to Seek().
 */
struct FMediaSeekParams
{
	/** If set, the new sequence index a v2 timing enabled media player must be using now. */
	TOptional<int32> NewSequenceIndex;
};


/**
 * Interface for controlling media playback.
 *
 * @see IMediaCache, IMediaPlayer, IMediaSamples, IMediaTracks, IMediaView
 */
class IMediaControls
{
public:

	/**
	 * Whether the specified control is currently available.
	 *
	 * @return true if the control is available, false otherwise.
	 */
	virtual bool CanControl(EMediaControl Control) const = 0;

	/**
	 * Get the media's duration.
	 *
	 * @return A time span representing the duration.
	 * @see GetTime
	 */
	virtual FTimespan GetDuration() const = 0;

	/**
	 * Get the nominal playback rate, i.e. 1.0 for real time.
	 *
	 * @return Playback rate.
	 * @see Pause, Play, SetRate
	 */
	virtual float GetRate() const = 0;

	/**
	 * Get the state of the media.
	 *
	 * @return Media state.
	 * @see IsLooping
	 */
	virtual EMediaState GetState() const = 0;

	/**
	 * Get media player status flags.
	 *
	 * @return Status flags.
	 */
	virtual EMediaStatus GetStatus() const = 0;

	/**
	 * Get the supported playback rates.
	 *
	 * @param Thinning The desired rate thinning mode.
	 * @return The ranges of supported rates.
	 * @see SetRate, SupportsRate
	 */
	virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const = 0;

	/**
	 * Get the player's current playback time.
	 *
	 * @return Playback time.
	 * @see Seek
	 */
	virtual FTimespan GetTime() const = 0;

	/**
	 * Check whether playback is currently looping.
	 *
	 * @return true if playback is looping, false otherwise.
	 * @see GetState, SetLooping
	 */
	virtual bool IsLooping() const = 0;

	/**
	 * Change the media's playback time.
	 *
	 * @param Time The playback time to set.
	 * @return true on success, false otherwise.
	 * @see GetTime
	 */
	virtual bool Seek(const FTimespan& Time) = 0;

	/**
	 * Set whether playback should be looping.
	 *
	 * @param Looping Enables or disables looping.
	 * @see IsLooping
	 */
	virtual bool SetLooping(bool Looping) = 0;

	/**
	 * Set the current playback rate.
	 *
	 * A playback rate of 1.0 will play the media normally at real-time.
	 * A rate of 0.0 corresponds to pausing playback. A negative rate, if
	 * supported, plays the media in reverse, and a rate larger than 1.0
	 * fast forwards playback.
	 *
	 * @param Rate The playback rate to set.
	 * @return true on success, false otherwise.
	 * @see GetRate, Pause, Play
	 */
	virtual bool SetRate(float Rate) = 0;

	/**
	 * Hint for player indicating that blocked playback mode will be used / not used
	 *
	 * @param bFacadeWillUseBlockingPlayback True if blocked playback will be used, false otherwiese
	 *
	 * @note Implement as needed by the player.
	 */
	virtual void SetBlockingPlaybackHint(bool bFacadeWillUseBlockingPlayback)
	{
	}


	/**
	 * Same as Seek(), but with additional options.
	 * This default implementation just calls Seek() and ignores options.
	 */
	virtual bool Seek(const FTimespan& InNewTime, const FMediaSeekParams& InAdditionalParams)
	{
		return Seek(InNewTime);
	}

public:

	/**
	 * Pause media playback.
	 *
	 * This is the same as setting the playback rate to 0.0.
	 *
	 * @return true if the media is being paused, false otherwise.
	 * @see Play, Stop
	 */
	inline bool Pause()
	{
		return SetRate(0.0f);
	}

	/**
	 * Start media playback at the default rate of 1.0.
	 *
	 * This is the same as setting the playback rate to 1.0.
	 *
	 * @return true if playback is starting, false otherwise.
	 * @see Pause, Stop
	 */
	inline bool Play()
	{
		return SetRate(1.0f);
	}

	/**
	 * Change the playback time of the media by a relative offset in the given direction.
	 *
	 * @param TimeOffset The offset to apply to the time.
	 * @param Direction The direction to seek in.
	 * @return true on success, false otherwise.
	 * @see GetDuration, GetTime
	 */
	UE_DEPRECATED(5.6, "Use absolute seeking only. This method will be removed soon.")
	bool Seek(const FTimespan& TimeOffset, EMediaSeekDirection Direction)
	{
		FTimespan SeekTime;

		switch (Direction)
		{
		case EMediaSeekDirection::Backward:
			SeekTime = GetTime() - TimeOffset;
			break;

		case EMediaSeekDirection::Beginning:
			SeekTime = TimeOffset;
			break;

		case EMediaSeekDirection::End:
			SeekTime = GetDuration() - TimeOffset;
			break;

		case EMediaSeekDirection::Forward:
			SeekTime = GetTime() + TimeOffset;
			break;
		}

		return Seek(SeekTime);
	}

	virtual TRange<FTimespan> GetPlaybackTimeRange(EMediaTimeRangeType InRangeToGet) const
	{
		return TRange<FTimespan>(FTimespan(0), GetDuration());
	}

	virtual bool SetPlaybackTimeRange(const TRange<FTimespan>& InTimeRange)
	{
		return false;
	}

	/**
	 * Sets, updates or stops synchronized playback, in which playback tries to gradually match a specified time.
	 * The time to match is the difference between InCurrent and InStart. It is expected for the media timeline to start at zero.
	 * This is not necessarily frame accurate and how a media player's implementation achieves synchronization is player specific.
	 * Has an effect only if CanControl(EMediaControl::SyncPlayback) returns true.
	 *
	 * @param InStart The time at which the event began.
	 * @param InCurrent The current time, on the same timeline as InStart.
	 * @param InOp The operation to perform.
	 * @param InParams Parameters used by `Start`, ignored otherwise. If null the defaults are used.
	 * @return true on success, false otherwise.
	 */
	virtual bool SetSyncTime(const FTimespan& InStart, const FTimespan& InCurrent, EMediaSyncTimeOp InOp, const FMediaSyncParams* InParams = nullptr)
	{
		return false;
	}

	/**
	 * Returns the current state of synchronized playback.
	 */
	virtual EMediaSyncPlaybackState GetSyncPlaybackState() const
	{
		return EMediaSyncPlaybackState::Inactive;
	}

public:

	/** Virtual destructor. */
	virtual ~IMediaControls() = default;
};
