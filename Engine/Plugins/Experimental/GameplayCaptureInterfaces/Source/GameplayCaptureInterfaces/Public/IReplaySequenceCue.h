// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Features/IModularFeature.h"
#include "UObject/NameTypes.h"

/** Where a cued sequence sits on the replay clock. */
struct FReplaySequenceCueInfo
{
	/** Name of the cued sequence, for display. */
	FString SequenceName;

	/** Replay time, in seconds, at which the sequence starts. */
	float StartTimeSeconds = 0.0f;

	/** Length of the sequence, in seconds. */
	float DurationSeconds = 0.0f;

	/** True when the start time comes from a retime saved on this machine rather than from the sequence asset. */
	bool bHasLocalRetime = false;

	/** False when the sequence was disarmed through SetCueArmed: it keeps its place on the timeline but does not play. */
	bool bIsArmed = true;
};

/**
 * Modular feature exposing the sequence cued against a playing replay, so game UI can show where it sits on the
 * replay timeline and move it without depending on the module that plays it.
 */
class IReplaySequenceCue : public IModularFeature
{
public:
	virtual ~IReplaySequenceCue() = default;

	/** Stable name used to register and look up this modular feature. */
	static FName GetFeatureName()
	{
		static const FName Name("ReplaySequenceCue");
		return Name;
	}

	/**
	 * Describes the sequence currently cued against the replay clock.
	 *
	 * @return False when no sequence is cued that way, leaving OutCue untouched.
	 */
	virtual bool GetCue(FReplaySequenceCueInfo& OutCue) const = 0;

	/**
	 * Move the cued sequence so it starts at StartTimeSeconds on the replay clock. Playback re-aligns immediately.
	 *
	 * @param bCommit True to also save the retime on this machine, where it outlives the session and takes
	 *                precedence over the start time stored on the sequence. Pass false while a drag is in progress.
	 */
	virtual void SetCueStartTime(float StartTimeSeconds, bool bCommit) = 0;

	/** Forget the retime saved on this machine and return to the start time stored on the sequence. */
	virtual void ResetCueStartTime() = 0;

	/**
	 * Disarm the cued sequence, which stops it playing while GetCue keeps describing it, or arm it again. A sequence
	 * disarmed this way cannot be retimed until it is armed.
	 */
	virtual void SetCueArmed(bool bArmed) = 0;

	/** Drop the cued sequence, armed or not, so GetCue no longer describes it. Its saved retime is kept. */
	virtual void RemoveCue() = 0;

	/** Fired when the cued sequence, its start time, its length or its armed state changes, including when the cue is dropped. */
	virtual FSimpleMulticastDelegate& OnCueChanged() = 0;
};
