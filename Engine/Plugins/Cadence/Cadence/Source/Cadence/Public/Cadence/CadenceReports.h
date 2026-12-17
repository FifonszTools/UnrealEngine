// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

class UObject;
class UWorld;

/**
 * Why the state cache dropped an authoritative state before judging it (FCadenceCorrectionReport::Dropped).
 * Repeat: the slot already held this write under the same stamp,
 * Iris after the <predicts> payload carried it or the reverse.
 * Older: the object already holds a newer server frame,
 * so a copy that arrived late, through a stalled payload say, changes nothing.
 * A payload copy of the frame replication already delivered is late the same way, whatever state it carries.
 */
/** LeftToPayload: a replicated transform claimed but not landed, since the object's state comes along the <predicts> payload: it lands once the payload stream has passed its frame. */
enum class ECadenceDroppedArrival : uint8 { None, Repeat, Older, LeftToPayload };

/** One authoritative state a client compared with its prediction (cadence.Debug.Reports). */
struct FCadenceCorrectionReport
{
	const UWorld* World = nullptr;
	const UObject* Object = nullptr;
	uint64 LocalFrame = 0;
	int32 ServerFrame = 0;
	/** Distance between the predicted and the server's position at that frame; 0 for opaque state. */
	double PosErrCm = 0.0;
	/** Angle between the predicted and the server's rotation at that frame; 0 for opaque state. */
	double RotErrDeg = 0.0;
	/** Largest difference on one axis between the predicted and the server's scale at that frame; 0 for opaque state. */
	double ScaleErr = 0.0;
	/** Opaque state (Verse <predicts> vars): only whether it matched is known. */
	bool bOpaque = false;
	bool bOpaqueMatched = false;
	/** Past the state cache's thresholds (or, for opaque state, not matching), before ResimAlways or ForceMispredict force a resim anyway. */
	bool bAboveThreshold = false;
	/** The authoritative state was the source's last real state copied in by the misprediction timeout, applied at the head once its change went unconfirmed; nothing arrived. */
	bool bTimeoutCorrected = false;
	/** Dropped before the compare, for the reason named: the errors are 0 and nothing was judged. */
	ECadenceDroppedArrival Dropped = ECadenceDroppedArrival::None;
};

/** How far one game-thread resim moved a tracked object's head pose, from before the rewind to after the replay. */
struct FCadenceHeadCorrection
{
	const UObject* Object = nullptr;
	double PosCm = 0.0;
	double RotDeg = 0.0;
	/** The move along the object's heading before the correction (its velocity, else its forward axis): negative pulled it back against its motion. */
	double AlongHeadingCm = 0.0;
};

/** One game-thread resim a client ran, on its own or interleaved with a Cadence-driven physics resim (cadence.Debug.Reports). */
struct FCadenceResimReport
{
	const UWorld* World = nullptr;
	uint64 RewindFrame = 0;
	uint64 HeadFrame = 0;
	/** Recorded frames replayed to get back to the head; 0 when the correction landed on the live slot. A resim under the variable frame model counts the frames from the capture before RewindFrame, which it starts at. */
	int32 ResimulatedFrames = 0;
	int32 NumTargets = 0;
	/** Wall-clock time the rewind, alignment step and replay took; for a resim run as a ResimSpread, the sum over its slices. */
	double CpuSeconds = 0.0;
	/** The slices the resim ran in and the engine frames from its first slice to the one that reached the head, both 1 for a resim in one frame (cadence.Resim.ResimSpread.Enable), and its costliest slice. */
	int32 Slices = 1;
	int32 ResimSpreadFrames = 1;
	double MaxSliceCpuSeconds = 0.0;
	/** True when the aligned server state lay within cadence.Resim.SkipWithinCm, SkipWithinDeg and SkipWithinScale of the prediction and the client went back to its head. */
	bool bSkipped = false;
	/** Per tracked object, what the resim moved its head pose by: the correction seen without render smoothing. */
	TArray<FCadenceHeadCorrection> HeadCorrections;
	double MaxHeadCorrectionCm = 0.0;
	const UObject* MaxHeadCorrectionObject = nullptr;
	/** The most negative AlongHeadingCm among HeadCorrections: the largest pull back against an object's motion, 0 when none. */
	double MinAlongHeadingCm = 0.0;
	/** The largest distance between a target's server state, aligned to the rewind slot, and the prediction there; negative when not measured. */
	double RewindErrorCm = -1.0;
};

/** Reports of what Cadence corrected and replayed, for measuring how predictions hold up (cadence.Debug.Reports, default 0 = no reports). */
namespace UE::Cadence::Reports
{
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnCorrection, const FCadenceCorrectionReport&);
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnResim, const FCadenceResimReport&);

	CADENCE_API bool IsEnabled();
	CADENCE_API FOnCorrection& OnCorrection();
	CADENCE_API FOnResim& OnResim();

	/** Broadcasts when IsEnabled(). */
	CADENCE_API void BroadcastCorrection(const FCadenceCorrectionReport& Report);
	CADENCE_API void BroadcastResim(const FCadenceResimReport& Report);
}
