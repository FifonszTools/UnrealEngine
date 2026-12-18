// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawnFlow.h"
#include "NetPhysTestRecorder.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Steps that cases of Flow.Error and Flow.NpcState script, lifted out of their specs so the frame ratio rows run the same steps with a client that steps slower than the server. */
namespace UE::NetPhysics::Tests::ErrorPoses
{

/** What the game threads of the owner and the observer show of one body after one sample. */
struct FPoseSample
{
	FNetPhysRenderedPose Owner;
	FNetPhysRenderedPose Observer;
	int32 NumOwnerResims = 0;
	int32 NumObserverResims = 0;
};

/** What a row of samples says about the error offset one world showed. */
struct FOffsetSummary
{
	int32 FirstSmoothingIndex = INDEX_NONE;
	int32 LastSmoothingIndex = INDEX_NONE;
	/** The offset at the start of the first tick it was shown on. */
	FVector FirstOffset = FVector::ZeroVector;
	double MaxOffsetCm = 0.0;
	/** The largest move of the shown position between two consecutive samples, from FromIndex on. */
	double MaxRenderedStepCm = 0.0;
};

/** Ticks NumSamples times FramesPerSample engine frames and appends what both clients show of the body after each FramesPerSample frames: one frame for clients that tick on every engine frame. */
inline void SamplePoses(FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 OwnerWorld, int32 ObserverWorld, int32 NumSamples, TArray<FPoseSample>& OutSamples, int32 FramesPerSample = 1)
{
	for (int32 SampleIndex = 0; SampleIndex < NumSamples; ++SampleIndex)
	{
		Fixture.TickFrames(FramesPerSample);
		FPoseSample Sample;
		Fixture.GetHost().GetRenderedPose(Body, OwnerWorld, Sample.Owner);
		Fixture.GetHost().GetRenderedPose(Body, ObserverWorld, Sample.Observer);
		Sample.NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld);
		Sample.NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld);
		OutSamples.Add(Sample);
	}
}

inline FOffsetSummary SummarizeOffset(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex)
{
	FOffsetSummary Summary;
	for (int32 SampleIndex = FMath::Max(FromIndex, 0); SampleIndex < Samples.Num(); ++SampleIndex)
	{
		const FNetPhysRenderedPose& Pose = bOwner ? Samples[SampleIndex].Owner : Samples[SampleIndex].Observer;
		if (Pose.bIsErrorSmoothing)
		{
			if (Summary.FirstSmoothingIndex == INDEX_NONE)
			{
				Summary.FirstSmoothingIndex = SampleIndex;
				Summary.FirstOffset = Pose.ErrorOffsetAtTickStart;
			}
			Summary.LastSmoothingIndex = SampleIndex;
		}
		Summary.MaxOffsetCm = FMath::Max3(Summary.MaxOffsetCm, Pose.ErrorOffsetAtTickStart.Size(), Pose.ErrorOffsetAtTickEnd.Size());
		if (SampleIndex > 0)
		{
			const FNetPhysRenderedPose& PreviousPose = bOwner ? Samples[SampleIndex - 1].Owner : Samples[SampleIndex - 1].Observer;
			Summary.MaxRenderedStepCm = FMath::Max(Summary.MaxRenderedStepCm, FVector::Dist(Pose.Position, PreviousPose.Position));
		}
	}
	return Summary;
}

/** The index of the first sample taken after the owner (or the observer) ran one more resimulation than at FromIndex; INDEX_NONE without one. */
inline int32 FindResimSample(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex)
{
	if (!Samples.IsValidIndex(FromIndex))
	{
		return INDEX_NONE;
	}
	const int32 NumResimsAtStart = bOwner ? Samples[FromIndex].NumOwnerResims : Samples[FromIndex].NumObserverResims;
	for (int32 SampleIndex = FromIndex + 1; SampleIndex < Samples.Num(); ++SampleIndex)
	{
		if ((bOwner ? Samples[SampleIndex].NumOwnerResims : Samples[SampleIndex].NumObserverResims) > NumResimsAtStart)
		{
			return SampleIndex;
		}
	}
	return INDEX_NONE;
}

} // namespace UE::NetPhysics::Tests::ErrorPoses

namespace UE::NetPhysics::Tests::StateLoss
{

/** Loses every packet the server sends for NumLost engine frames and counts the frames around the loss the owner's state history has no received entry for; of an owner that steps slower than the server only the server frames that start one of its local frames are judged. OutFirstLostStamp: the stamp of the first state that was lost. */
inline void LoseServerPackets(FNetPhysFixture& Fixture, NpcFlow::FSampler& Sampler, FNetPhysBodyId Pawn, int32 ServerWorld, int32 OwnerWorld, int32 NumLost, int32& OutNumMissing, int32& OutNumJudged, int32* OutFirstLostStamp = nullptr)
{
	/** The server stamps the state it builds on a step with the next frame. */
	const int32 FirstLostStamp = Fixture.GetUpcomingServerFrame(ServerWorld) + 1;
	Fixture.SetDropPackets(ServerWorld, true);
	Sampler.Tick(NumLost);
	Fixture.SetDropPackets(ServerWorld, false);
	Sampler.Tick(12);
	OutNumMissing = 0;
	OutNumJudged = 0;
	const bool bSlowerOwner = Fixture.GetWorldFrameRatio(OwnerWorld) > 1;
	for (int32 Stamp = FirstLostStamp - 3; Stamp < FirstLostStamp + NumLost + 3; ++Stamp)
	{
		if (bSlowerOwner && Fixture.LocalToServerFrame(OwnerWorld, Fixture.ServerToLocalFrame(OwnerWorld, Stamp)) != Stamp)
		{
			continue;
		}
		const FNetPhysPawnHistoryEntry Entry = Fixture.GetHost().GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ true, Stamp);
		++OutNumJudged;
		OutNumMissing += (Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0) ? 0 : 1;
	}
	if (OutFirstLostStamp != nullptr)
	{
		*OutFirstLostStamp = FirstLostStamp;
	}
}

} // namespace UE::NetPhysics::Tests::StateLoss

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
