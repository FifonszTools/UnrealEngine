// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Features/IModularFeature.h"
#include "UObject/NameTypes.h"

class UMovieSceneSequencePlayer;

/** Where a cued sequence sits on the replay timeline. */
struct FReplaySequenceCueInfo
{
	/** Identifies the cue to the IReplaySequenceCue calls. Stable for as long as the sequence stays on the timeline. */
	FString CueId;

	/** Name of the cued sequence, for display. */
	FString SequenceName;

	/** Timeline time, in seconds, at which the sequence starts. */
	float StartTimeSeconds = 0.0f;

	/** Length of the sequence, in seconds. */
	float DurationSeconds = 0.0f;

	/** True when the start time comes from a retime saved on this machine rather than from the sequence asset. */
	bool bHasLocalRetime = false;

	/** False when the sequence was disarmed through SetCueArmed: it keeps its place on the timeline but does not play. */
	bool bIsArmed = true;

	/** True when the sequence is a recorded camera move, which takes the view while the timeline is inside it. */
	bool bIsCameraRecording = false;
};

/**
 * Modular feature exposing the sequences cued against a playing replay, so game UI can show where they sit on the
 * replay timeline and move them without depending on the module that plays them.
 *
 * The timeline is the replay's, or the base sequence's own when one is played with no replay. Times are in the
 * timeline's seconds either way.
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

	/** Describes the sequences currently cued against the timeline, in the order they were cued. Empties OutCues when there are none. */
	virtual void GetCues(TArray<FReplaySequenceCueInfo>& OutCues) const = 0;

	/**
	 * Move a cued sequence so it starts at StartTimeSeconds on the timeline. Playback re-aligns immediately.
	 *
	 * @param bCommit True to also save the retime on this machine, where it outlives the session and takes
	 *                precedence over the start time stored on the sequence. Pass false while a drag is in progress.
	 */
	virtual void SetCueStartTime(const FString& CueId, float StartTimeSeconds, bool bCommit) = 0;

	/** Forget the retime saved on this machine and return to the start time stored on the sequence. */
	virtual void ResetCueStartTime(const FString& CueId) = 0;

	/**
	 * Disarm a cued sequence, which stops it playing while GetCues keeps describing it, or arm it again. A sequence
	 * disarmed this way cannot be retimed until it is armed.
	 */
	virtual void SetCueArmed(const FString& CueId, bool bArmed) = 0;

	/** Drop a cued sequence, armed or not, so GetCues no longer describes it. Its saved retime is kept. */
	virtual void RemoveCue(const FString& CueId) = 0;

	/**
	 * The player of the base sequence that is playing with no replay and that the cued sequences are layered on, or
	 * nullptr over a replay. Its position is the timeline.
	 */
	virtual UMovieSceneSequencePlayer* GetBaseSequencePlayer() const = 0;

	/** Fired when a sequence is cued or dropped, or a cue's start time, length or armed state changes. */
	virtual FSimpleMulticastDelegate& OnCueChanged() = 0;
};
