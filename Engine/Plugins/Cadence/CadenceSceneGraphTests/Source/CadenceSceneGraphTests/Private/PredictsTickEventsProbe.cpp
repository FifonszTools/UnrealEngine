// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTickEventsProbe.h"

#include "Cadence/CadenceSubsystem.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/World.h"
#include "WorldTickDriver.h"

#include "Tests.predicts_tick_events_probe.gen.ipp"

namespace UE::CadenceSceneGraphTests::Private
{
	const TCHAR* KindName(EPredictsTickKind Kind)
	{
		switch (Kind)
		{
		case EPredictsTickKind::Predicts: return TEXT("Predicts");
		case EPredictsTickKind::Heartbeat: return TEXT("Heartbeat");
		case EPredictsTickKind::Post: return TEXT("Post");
		default: return TEXT("Dictates");
		}
	}
}

namespace verse
{

int32 predicts_tick_events_probe::CountRuns(EPredictsTickKind Kind, bool bResimulating) const
{
	int32 Total = 0;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && Run.bResimulating == bResimulating)
		{
			++Total;
		}
	}
	return Total;
}

int32 predicts_tick_events_probe::RunsOnFrame(EPredictsTickKind Kind, bool bResimulating, uint64 Frame) const
{
	int32 Total = 0;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && Run.bResimulating == bResimulating && Run.SimulationFrame == Frame)
		{
			++Total;
		}
	}
	return Total;
}

int32 predicts_tick_events_probe::MaxRunsOnOneFrame(EPredictsTickKind Kind, bool bResimulating, uint64 FromFrame) const
{
	TMap<uint64, int32> RunsPerFrame;
	int32 Max = 0;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && Run.bResimulating == bResimulating && Run.SimulationFrame >= FromFrame)
		{
			const int32 Count = ++RunsPerFrame.FindOrAdd(Run.SimulationFrame);
			Max = Count > Max ? Count : Max;
		}
	}
	return Max;
}

bool predicts_tick_events_probe::RunsPerFrameEqual(EPredictsTickKind Kind, bool bResimulating, uint64 FromFrame, int32 Expected, int32& OutFramesChecked) const
{
	TMap<uint64, int32> RunsPerFrame;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && Run.bResimulating == bResimulating && Run.SimulationFrame >= FromFrame)
		{
			++RunsPerFrame.FindOrAdd(Run.SimulationFrame);
		}
	}
	OutFramesChecked = RunsPerFrame.Num();
	for (const TPair<uint64, int32>& Pair : RunsPerFrame)
	{
		if (Pair.Value != Expected)
		{
			return false;
		}
	}
	return true;
}

bool predicts_tick_events_probe::ResimulatedRunsPerResimEqual(EPredictsTickKind Kind, EPredictsTickKind Reference, uint64 FromFrame, int32 Expected, int32& OutFramesChecked) const
{
	TMap<uint64, int32> KindRuns;
	TMap<uint64, int32> ReferenceRuns;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (!Run.bResimulating || Run.SimulationFrame < FromFrame)
		{
			continue;
		}
		if (Run.Kind == Kind)
		{
			++KindRuns.FindOrAdd(Run.SimulationFrame);
		}
		else if (Run.Kind == Reference)
		{
			++ReferenceRuns.FindOrAdd(Run.SimulationFrame);
		}
	}
	OutFramesChecked = ReferenceRuns.Num();
	for (const TPair<uint64, int32>& Pair : ReferenceRuns)
	{
		const int32* Count = KindRuns.Find(Pair.Key);
		if ((Count != nullptr ? *Count : 0) != Expected * Pair.Value)
		{
			return false;
		}
	}
	return KindRuns.Num() == ReferenceRuns.Num();
}

bool predicts_tick_events_probe::ResimulatedRunsAreForwardFrames(EPredictsTickKind Kind) const
{
	TSet<uint64> ForwardFrames;
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && !Run.bResimulating)
		{
			ForwardFrames.Add(Run.SimulationFrame);
		}
	}
	for (const FPredictsTickRun& Run : Runs)
	{
		if (Run.Kind == Kind && Run.bResimulating && !ForwardFrames.Contains(Run.SimulationFrame))
		{
			return false;
		}
	}
	return true;
}

bool predicts_tick_events_probe::ResimulatedRunsPrecede(EPredictsTickKind First, EPredictsTickKind Second, int32& OutFramesChecked) const
{
	OutFramesChecked = 0;
	bool bOrdered = true;
	int32 Index = 0;
	while (Index < Runs.Num())
	{
		if (!Runs[Index].bResimulating)
		{
			++Index;
			continue;
		}
		// One resimulated frame: its runs are consecutive and share the frame.
		// Two passes that meet on one frame merge into one group, a sequence the fixture does not produce.
		const uint64 Frame = Runs[Index].SimulationFrame;
		int32 LastFirst = INDEX_NONE;
		int32 EarliestSecond = INDEX_NONE;
		for (; Index < Runs.Num() && Runs[Index].bResimulating && Runs[Index].SimulationFrame == Frame; ++Index)
		{
			if (Runs[Index].Kind == First)
			{
				LastFirst = Index;
			}
			else if (Runs[Index].Kind == Second && EarliestSecond == INDEX_NONE)
			{
				EarliestSecond = Index;
			}
		}
		if (LastFirst != INDEX_NONE && EarliestSecond != INDEX_NONE)
		{
			++OutFramesChecked;
			bOrdered &= (LastFirst < EarliestSecond);
		}
	}
	return bOrdered;
}

FString predicts_tick_events_probe::Dump() const
{
	FString Out;
	for (const FPredictsTickRun& Run : Runs)
	{
		Out += FString::Printf(TEXT("%llu %s %s %s\n"), (unsigned long long)Run.SimulationFrame,
			Run.Side == EPredictsTickSide::Server ? TEXT("Server") : TEXT("Client"),
			UE::CadenceSceneGraphTests::Private::KindName(Run.Kind),
			Run.bResimulating ? TEXT("resim") : TEXT("forward"));
	}
	return Out;
}

void predicts_tick_events_probe::RecordPredictsRun()
{
	Record(EPredictsTickKind::Predicts);
}

void predicts_tick_events_probe::RecordHeartbeatRun()
{
	Record(EPredictsTickKind::Heartbeat);
}

void predicts_tick_events_probe::RecordDictatesRun()
{
	Record(EPredictsTickKind::Dictates);
}

void predicts_tick_events_probe::RecordPostRun()
{
	Record(EPredictsTickKind::Post);
	if (OnForwardPostRun && !UE::WorldTickDriver::IsResimulatingFrame(GetWorld()))
	{
		OnForwardPostRun();
	}
}

// The probe's own world, not GWorld: with a server and a client in one process GWorld is whichever world ticked last.
// The frame is Cadence's own counter while it runs, the one a replay rewinds and re-advances.
// Under Variable Tick the driver's simulation frame is the physics-step stamp instead, which several
// frames can share; a replayed frame reports its own, but the Cadence frame is the one a replay rewinds by.
void predicts_tick_events_probe::Record(EPredictsTickKind Kind)
{
	const UWorld* World = GetWorld();
	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
	FPredictsTickRun& Run = Runs.AddDefaulted_GetRef();
	Run.Side = (World && World->GetNetMode() == NM_Client) ? EPredictsTickSide::Client : EPredictsTickSide::Server;
	Run.Kind = Kind;
	Run.bResimulating = UE::WorldTickDriver::IsResimulatingFrame(World);
	Run.SimulationFrame = Cadence ? Cadence->GetCadenceFrameNumber() : UE::WorldTickDriver::GetSimulationFrame(World);
}

} // namespace verse
