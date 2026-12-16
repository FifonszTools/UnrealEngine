// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Component.h"
#include "Containers/Array.h"

#include "Tests.predicts_tick_events_probe.gen.h"

enum class EPredictsTickSide : uint8 { Server, Client };
enum class EPredictsTickKind : uint8 { Predicts, Heartbeat, Dictates, Post };

// One run of a probe handler: the side it ran on, whether its frame was a resimulation and that world's simulation frame.
struct FPredictsTickRun
{
	EPredictsTickSide Side = EPredictsTickSide::Server;
	EPredictsTickKind Kind = EPredictsTickKind::Predicts;
	bool bResimulating = false;
	uint64 SimulationFrame = 0;
};

namespace verse
{

class predicts_tick_events_probe : public component
{
	PREDICTS_TICK_EVENTS_PROBE_BODY();

public:
	// Every run of this instance's handlers, in order.
	// The server's instance only ever logs the server side, a client's instance only its own.
	TArray<FPredictsTickRun> Runs;

	// Run from every forward (not resimulated) run of the PostPhysics handler, inside that execution phase:
	// a spec's way to act on a forward frame after the PrePhysics work ran and outside any Cadence walk.
	TFunction<void()> OnForwardPostRun;

	int32 CountRuns(EPredictsTickKind Kind, bool bResimulating) const;

	// Runs of Kind, forward or resimulated, on one frame.
	int32 RunsOnFrame(EPredictsTickKind Kind, bool bResimulating, uint64 Frame) const;

	// The most runs of Kind, forward or resimulated, that share one frame at or past FromFrame; 0 when there is none.
	int32 MaxRunsOnOneFrame(EPredictsTickKind Kind, bool bResimulating, uint64 FromFrame = 0) const;

	// True when every frame at or past FromFrame with a run of Kind, forward or resimulated, has exactly Expected of them.
	// OutFramesChecked counts those frames.
	bool RunsPerFrameEqual(EPredictsTickKind Kind, bool bResimulating, uint64 FromFrame, int32 Expected, int32& OutFramesChecked) const;

	// True when, on every replayed frame at or past FromFrame, Kind ran Expected times per replay of that frame,
	// the replays counted by the runs of Reference, a handler registered once.
	// OutFramesChecked counts those frames.
	bool ResimulatedRunsPerResimEqual(EPredictsTickKind Kind, EPredictsTickKind Reference, uint64 FromFrame, int32 Expected, int32& OutFramesChecked) const;

	// True when every resimulated run of Kind is at a frame Kind ran forward.
	bool ResimulatedRunsAreForwardFrames(EPredictsTickKind Kind) const;

	// True when, on every resimulated frame that ran both kinds, every run of First came before every run of Second.
	// OutFramesChecked counts those frames.
	bool ResimulatedRunsPrecede(EPredictsTickKind First, EPredictsTickKind Second, int32& OutFramesChecked) const;

	// One line per run: "frame side kind forward|resim".
	FString Dump() const;

	void RecordPredictsRun();
	void RecordHeartbeatRun();
	void RecordDictatesRun();
	void RecordPostRun();

private:
	void Record(EPredictsTickKind Kind);
};

} // namespace verse
