// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Vector.h"
#include "NetPhysTestHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The scenario oracle: a case names phases while it ticks, and each phase is measured per tracked body and client from the
 * recorder's rows and the poses the game threads draw, logged as key=value rows, and judged against the case's ceilings table.
 */
namespace UE::NetPhysics::Tests
{

class FNetPhysFixture;
class INetPhysChecks;

/** What a phase measures of one tracked body on one client. */
enum class ENetPhysScenarioMeasure : uint8
{
	/** The farthest one resimulation moved the body at the client's newest frame, in cm. */
	HeadCorrection,
	/** The farthest one resimulation moved the body at the client's newest frame against the way it was moving, in cm. */
	PullBack,
	/** The standard deviation of the speed the client's game thread drew the body with from frame to frame, in cm/s. */
	DrawnSpeedSpread,
	/** The farthest the client's first simulation of a server frame of the phase had the body from where the server put it on that frame, in cm. */
	FirstBeliefError,
	/** The distance between the client's and the server's body on the last server frame of the phase both simulated, in cm. */
	RestDistance,
	Num,
};

/** One row of a scenario's ceilings table. */
struct FNetPhysScenarioCeiling
{
	const TCHAR* Phase = nullptr;
	const TCHAR* Body = nullptr;
	int32 ClientIndex = 0;
	ENetPhysScenarioMeasure Measure = ENetPhysScenarioMeasure::HeadCorrection;
	double Ceiling = 0.0;
};

/** A tracked body on the server at the start of one step, with the frame counted from the first frame of the scenario's first phase. */
struct FNetPhysScenarioTrajectoryRow
{
	int32 TrackedIndex = INDEX_NONE;
	int32 Frame = 0;
	FVector Position = FVector::ZeroVector;
};

/** What a phase reports of one client; nothing here is judged. */
struct FNetPhysScenarioReport
{
	int32 NumEngineFrames = 0;
	int32 NumResims = 0;
	double ResimsPerSecond = 0.0;
	int32 MaxResimDepth = 0;
	double MeanResimDepth = 0.0;
	/** How many server frames the client was ahead of the server, smallest and largest over the frames of the phase. */
	int32 MinLead = 0;
	int32 MaxLead = 0;
	/** What the client's net driver sent: everything its connection carries, packet headers included. */
	double SentBitsPerSecond = 0.0;
	/** What the server's net driver sent to all clients together over the same frames. */
	double ServerSentBitsPerSecond = 0.0;
};

class FNetPhysScenario
{
public:
	/** InCasePath is the running case's path: every row the scenario logs carries it. */
	NETPHYSICSTESTKIT_API FNetPhysScenario(FNetPhysFixture& InFixture, INetPhysChecks& InChecks, const FString& InCasePath);

	/** Measures Body under Label in every phase; call it before the first phase opens. */
	NETPHYSICSTESTKIT_API void Track(FNetPhysBodyId Body, const TCHAR* Label);

	/** Opens a phase; an open one is closed first. */
	NETPHYSICSTESTKIT_API void BeginPhase(const TCHAR* Name);

	/** Closes the open phase: measures it and logs one row per measure and one report row per client. */
	NETPHYSICSTESTKIT_API void EndPhase();

	/** Ticks the fixture frame by frame and samples after each what the game threads draw: a case ticks through the scenario while a phase is open. */
	NETPHYSICSTESTKIT_API void Tick(int32 NumEngineFrames = 1);

	/** The measure of a closed phase; negative for a phase, body or client the scenario did not measure. */
	NETPHYSICSTESTKIT_API double GetMeasure(const TCHAR* Phase, const TCHAR* Body, int32 ClientIndex, ENetPhysScenarioMeasure Measure) const;

	/** False for a phase or client the scenario did not measure. */
	NETPHYSICSTESTKIT_API bool GetReport(const TCHAR* Phase, int32 ClientIndex, FNetPhysScenarioReport& OutReport) const;

	/** Checks every row of Ceilings under the id "<IdPrefix>.<Phase>.<Body>.C<Client>.<Measure>": the measure exists and is at most its ceiling. True when all hold. */
	NETPHYSICSTESTKIT_API bool Judge(const TCHAR* IdPrefix, TConstArrayView<FNetPhysScenarioCeiling> Ceilings);

	/** Checks Id: on each of the last NumServerFrames server frames the server simulated, every tracked body is within ToleranceCm of the server's on every client. */
	NETPHYSICSTESTKIT_API bool CheckConverged(const TCHAR* Id, double ToleranceCm, int32 NumServerFrames = 10);

	/** Checks Id as CheckConverged does, with OtherToleranceCm for the tracked bodies named in OtherLabels: bodies the clients correct by another rule than the rest of the scene. */
	NETPHYSICSTESTKIT_API bool CheckConvergedByBody(const TCHAR* Id, double ToleranceCm, TConstArrayView<const TCHAR*> OtherLabels, double OtherToleranceCm, int32 NumServerFrames = 10);

	/** The server's rows of the tracked bodies from the first phase on: what a run of the same script under another driver, or a second run under the same, is held against. */
	NETPHYSICSTESTKIT_API TArray<FNetPhysScenarioTrajectoryRow> GetServerTrajectory() const;

	/** The largest distance in cm between two server trajectories over the rows both have; OutNumRowsCompared counts those rows. */
	NETPHYSICSTESTKIT_API static double CompareTrajectories(TConstArrayView<FNetPhysScenarioTrajectoryRow> First, TConstArrayView<FNetPhysScenarioTrajectoryRow> Second, int32& OutNumRowsCompared);

	NETPHYSICSTESTKIT_API static const TCHAR* GetMeasureName(ENetPhysScenarioMeasure Measure);

private:
	struct FTrackedBody
	{
		FNetPhysBodyId Body;
		FString Label;
	};

	/** What the scenario read after one fixture frame. */
	struct FFrameSample
	{
		int32 PhaseIndex = INDEX_NONE;
		/** Indexed by client. */
		TArray<int32> Leads;
		/** Indexed by client, then by tracked body; a body that is not there has no valid position. */
		TArray<FVector> DrawnPositions;
		TArray<bool> DrawnValid;
	};

	struct FPhase
	{
		FString Name;
		bool bClosed = false;
		int32 FirstSample = 0;
		int32 NumSamples = 0;
		/** The server frames the server simulated while the phase was open: [FirstServerFrame, EndServerFrame). */
		int32 FirstServerFrame = 0;
		int32 EndServerFrame = 0;
		/** Indexed by client: how many resim rows and head rows its recorder had when the phase opened. */
		TArray<int32> FirstResims;
		TArray<int32> FirstHeads;
		/** Indexed by world: the bytes its net driver had sent when the phase opened. */
		TArray<uint32> FirstSentBytes;
		/** Indexed by client, then by tracked body, then by measure; negative where nothing was measured. */
		TArray<double> Measures;
		/** Indexed by client. */
		TArray<FNetPhysScenarioReport> Reports;
	};

	int32 GetMeasureIndex(int32 ClientIndex, int32 TrackedIndex, ENetPhysScenarioMeasure Measure) const;
	int32 FindClosedPhase(const TCHAR* Name) const;
	int32 FindTracked(const TCHAR* Label) const;
	void MeasurePhase(FPhase& Phase) const;
	/** The largest head correction and pull-back among the head rows of one body from FirstHead on. */
	void MeasureHeads(int32 WorldIndex, int32 BodyIndex, int32 FirstHead, double& OutHeadCorrectionCm, double& OutPullBackCm) const;
	/** Negative without two consecutive samples of the body in the phase. */
	double MeasureDrawnSpeedSpread(const FPhase& Phase, int32 ClientIndex, int32 TrackedIndex) const;
	void MeasureReport(const FPhase& Phase, int32 ClientIndex, FNetPhysScenarioReport& OutReport) const;
	void LogPhase(const FPhase& Phase) const;
	uint32 GetSentBytes(int32 WorldIndex) const;

	FNetPhysFixture& Fixture;
	INetPhysChecks& Checks;
	FString CasePath;
	TArray<FTrackedBody> Tracked;
	TArray<FPhase> Phases;
	TArray<FFrameSample> Samples;
	int32 OpenPhase = INDEX_NONE;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
