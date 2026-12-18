// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Vector2D.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the channels of a pawn's network physics component held in each world, sampled once per engine frame, and how two ends compare. */
namespace UE::NetPhysics::Tests::TransportRows
{

inline constexpr int32 NumChannels = static_cast<int32>(ENetPhysPawnChannel::OwnerInputCollection) + 1;

/** Everything one channel held in one world over the frames it was sampled on. */
struct FChannelLog
{
	TMap<int32, float> ValueByFrame;
	/** Entries whose server frame was sampled before with another value. */
	int32 NumRestamped = 0;
	/** Samples in which the channel held at least one entry. */
	int32 NumSamplesWithData = 0;
	/** Samples whose newest entry differs from the newest entry of the sample before. */
	int32 NumUpdates = 0;
	/** Samples whose newest entry is older than the newest entry of the sample before. */
	int32 NumStepsBack = 0;
	/** The widest jump of the newest entry between two samples, in frames. */
	int32 WidestStep = 0;
	int32 NewestFrame = INDEX_NONE;
	int32 LastSampleNewestFrame = INDEX_NONE;

	void Sample(const TArray<FNetPhysChannelEntry>& Entries)
	{
		int32 SampleNewestFrame = INDEX_NONE;
		for (const FNetPhysChannelEntry& Entry : Entries)
		{
			if (const float* Known = ValueByFrame.Find(Entry.ServerFrame))
			{
				NumRestamped += *Known != Entry.Value ? 1 : 0;
			}
			ValueByFrame.Add(Entry.ServerFrame, Entry.Value);
			SampleNewestFrame = FMath::Max(SampleNewestFrame, Entry.ServerFrame);
		}
		if (SampleNewestFrame == INDEX_NONE)
		{
			return;
		}
		++NumSamplesWithData;
		if (LastSampleNewestFrame != INDEX_NONE && SampleNewestFrame != LastSampleNewestFrame)
		{
			++NumUpdates;
			NumStepsBack += SampleNewestFrame < LastSampleNewestFrame ? 1 : 0;
			WidestStep = FMath::Max(WidestStep, SampleNewestFrame - LastSampleNewestFrame);
		}
		LastSampleNewestFrame = SampleNewestFrame;
		NewestFrame = FMath::Max(NewestFrame, SampleNewestFrame);
	}

	int32 NumFrames() const
	{
		return ValueByFrame.Num();
	}

	/** Frames from FromFrame on the channel held. */
	int32 CountFramesFrom(int32 FromFrame) const
	{
		int32 NumHeld = 0;
		for (const TPair<int32, float>& Entry : ValueByFrame)
		{
			NumHeld += Entry.Key >= FromFrame ? 1 : 0;
		}
		return NumHeld;
	}

	/** Frames of [FromFrame, ToFrame] the channel never held. */
	int32 CountMissingFrames(int32 FromFrame, int32 ToFrame) const
	{
		int32 NumMissing = 0;
		for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
		{
			NumMissing += ValueByFrame.Contains(Frame) ? 0 : 1;
		}
		return NumMissing;
	}
};

/** The channel logs of one pawn in every world. */
class FTransportLog
{
public:
	/** Reads every channel of the pawn in every world of the fixture; called once after each engine frame. */
	void Sample(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn)
	{
		const IHost& Host = Fixture.GetHost();
		const int32 NumWorlds = Fixture.NumWorlds();
		Logs.SetNum(FMath::Max(Logs.Num(), NumWorlds * NumChannels));
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
		{
			for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
			{
				Logs[WorldIndex * NumChannels + ChannelIndex].Sample(Host.GetPawnChannelEntries(Pawn, WorldIndex, static_cast<ENetPhysPawnChannel>(ChannelIndex)));
			}
		}
		++NumSamples;
	}

	const FChannelLog& Get(int32 WorldIndex, ENetPhysPawnChannel Channel) const
	{
		static const FChannelLog Empty;
		const int32 LogIndex = WorldIndex * NumChannels + static_cast<int32>(Channel);
		return Logs.IsValidIndex(LogIndex) ? Logs[LogIndex] : Empty;
	}

	int32 GetNumSamples() const
	{
		return NumSamples;
	}

private:
	TArray<FChannelLog> Logs;
	int32 NumSamples = 0;
};

/** How the entries one end held compare with the entries another end held for the same server frames. */
struct FChannelComparison
{
	/** Frames of the receiving end that the sending end held too. */
	int32 NumFrames = 0;
	/** Of those: the value differs. */
	int32 NumDifferent = 0;
	/** Frames of the receiving end the sending end never held. */
	int32 NumUnknown = 0;
	int32 NumDistinctValues = 0;
	int32 FirstBadFrame = INDEX_NONE;

	bool IsClean() const
	{
		return NumDifferent == 0 && NumUnknown == 0;
	}
};

/** Holds what the receiving end held from FromFrame on against what the sending end held. */
inline FChannelComparison Compare(const FChannelLog& Received, const FChannelLog& Sent, int32 FromFrame = MIN_int32)
{
	FChannelComparison Comparison;
	TSet<float> Values;
	for (const TPair<int32, float>& Entry : Received.ValueByFrame)
	{
		if (Entry.Key < FromFrame)
		{
			continue;
		}
		const float* SentValue = Sent.ValueByFrame.Find(Entry.Key);
		const bool bBad = SentValue == nullptr || *SentValue != Entry.Value;
		if (SentValue == nullptr)
		{
			++Comparison.NumUnknown;
		}
		else
		{
			++Comparison.NumFrames;
			Comparison.NumDifferent += *SentValue != Entry.Value ? 1 : 0;
			Values.Add(Entry.Value);
		}
		if (bBad && (Comparison.FirstBadFrame == INDEX_NONE || Entry.Key < Comparison.FirstBadFrame))
		{
			Comparison.FirstBadFrame = Entry.Key;
		}
	}
	Comparison.NumDistinctValues = Values.Num();
	return Comparison;
}

inline FString DescribeComparison(const FChannelComparison& Comparison)
{
	return FString::Printf(TEXT("%d frames held by both ends with %d values, %d of them with another value, %d frames the sending end never held (first bad frame %d)"),
		Comparison.NumFrames, Comparison.NumDistinctValues, Comparison.NumDifferent, Comparison.NumUnknown, Comparison.FirstBadFrame);
}

inline void AddToHash(FNetPhysRecorderHash& Hash, const FChannelComparison& Comparison)
{
	Hash.Add(Comparison.NumFrames);
	Hash.Add(Comparison.NumDifferent);
	Hash.Add(Comparison.NumUnknown);
}

/** A move no other engine frame has: its direction turns every frame so the pawn stays where it is, and its size grows by a step that survives the wire. */
inline float GetUniqueMove(int32 EngineFrame)
{
	const float Size = 0.125f + 0.0009765625f * static_cast<float>(EngineFrame % 768);
	return (EngineFrame % 2) == 0 ? Size : -Size;
}

/** Ticks NumEngineFrames frames, feeding the drive of one world a move no other frame has, and samples every channel after each frame. */
inline void TickWithUniqueInput(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumEngineFrames, FTransportLog& Log)
{
	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		Fixture.GetHost().SetPawnMoveInputInWorld(Pawn, WorldIndex, FVector2D(GetUniqueMove(Fixture.GetEngineFrame()), 0.0));
		Fixture.TickFrames(1);
		Log.Sample(Fixture, Pawn);
	}
}

/** Spawns a floor and the pawn, at rest on it, and samples every channel from the frame of the spawn on until every world has the pawn and its owner controls it (checks Setup.Spawn, Setup.Pawn); an invalid id when a check failed. */
inline FNetPhysBodyId SpawnPawnAndSample(FNetPhysSpecBase& Spec, FNetPhysPawnParams Params, FTransportLog& Log)
{
	FNetPhysFixture& Fixture = Spec.Fixture;
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Spec.Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")))
	{
		return FNetPhysBodyId();
	}
	const bool bHasOwner = Params.OwnerClient != INDEX_NONE;
	const bool bReady = Fixture.TickUntil([&Fixture, &Log, Pawn, bHasOwner]()
	{
		Log.Sample(Fixture, Pawn);
		bool bInEveryWorld = true;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			bInEveryWorld &= Fixture.GetHost().GetPhysicsObject(Pawn, WorldIndex) != nullptr;
		}
		return bInEveryWorld && (!bHasOwner || Fixture.GetHost().IsPawnControlledByOwner(Pawn));
	}, 240);
	/** One more frame, so every world has recorded the pawn's body at least once. */
	Fixture.TickFrames(1);
	Log.Sample(Fixture, Pawn);
	return Spec.Check(TEXT("Setup.Pawn"), bReady, TEXT("every world has the pawn and its owner controls it locally within 240 engine frames")) ? Pawn : FNetPhysBodyId();
}

} // namespace UE::NetPhysics::Tests::TransportRows

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
