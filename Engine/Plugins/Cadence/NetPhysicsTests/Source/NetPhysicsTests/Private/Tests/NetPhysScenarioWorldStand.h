// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/EngineTypes.h"
#include "Math/NumericLimits.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestSpec.h"
#include "Templates/Function.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** One physics test stand of the world scenarios: its bodies in one replication mode, the checks every stand shares and the numbers it measured. */
namespace UE::NetPhysics::Tests::WorldStand
{

inline const TCHAR* GetModeName(EPhysicsReplicationMode Mode)
{
	switch (Mode)
	{
	case EPhysicsReplicationMode::Default: return TEXT("Default");
	case EPhysicsReplicationMode::PredictiveInterpolation: return TEXT("PredictiveInterpolation");
	case EPhysicsReplicationMode::Resimulation: return TEXT("Resimulation");
	default: return TEXT("None");
	}
}

/** The modes every stand runs in: the ones a mode manager switches all actors of the stands between. */
inline TConstArrayView<EPhysicsReplicationMode> GetStandModes()
{
	static const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	return Modes;
}

/** "SC-WLD-02a.Resimulation Box dropped under gravity": the mode is part of the case id, so one mode of a stand can be pending alone. */
inline FString MakeCaseName(const TCHAR* StandId, EPhysicsReplicationMode Mode, const TCHAR* Title)
{
	return FString::Printf(TEXT("%s.%s %s"), StandId, GetModeName(Mode), Title);
}

/** Parameters of a stand body at a place: it falls asleep when at rest, as a body placed in a map does. */
inline FNetPhysBodyParams MakeBodyParams(const FVector& Location)
{
	FNetPhysBodyParams Params;
	Params.Location = Location;
	Params.bAllowSleep = true;
	return Params;
}

/** Taken from the first clean run of the stands with plain bodies at 1.5 times the worst measured: a predicted body 0.76 cm and 0.62 degrees from the server's at the same server frame. */
inline constexpr double PredictedToleranceCm = 1.15;
inline constexpr double PredictedToleranceDegrees = 0.95;
/** From the same run at 1.5 times the worst measured: a body at rest in Default or PredictiveInterpolation 1.72 cm and 1.65 degrees from the server's rest pose. */
inline constexpr double RestToleranceCm = 2.6;
inline constexpr double RestToleranceDegrees = 2.5;

struct FStandValue
{
	FString Key;
	double Value = 0.0;
};

/** How far a client's body is from the server's. */
struct FStandError
{
	double PositionCm = TNumericLimits<double>::Max();
	/** The difference along each axis, in cm, of the rows PositionCm is the distance of. */
	FVector AxisCm = FVector(TNumericLimits<double>::Max());
	double AngleDegrees = TNumericLimits<double>::Max();
	/** In cm/s and degrees per second, of the client's newest row. */
	double ClientSpeed = 0.0;
	double ClientAngularSpeed = 0.0;
	bool bCompared = false;
};

class FWorldStand
{
public:
	FWorldStand(INetPhysChecks& InChecks, FNetPhysFixture& InFixture, const TCHAR* InStandId, EPhysicsReplicationMode InMode)
		: Checks(InChecks)
		, Fixture(InFixture)
		, StandId(InStandId)
		, Mode(InMode)
		, bClientsPredict(InMode == EPhysicsReplicationMode::Resimulation)
		, bClientRowsRepeat(InMode == EPhysicsReplicationMode::Resimulation)
	{
	}

	static constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
	/** A body moving slower than this counts as at rest, in cm/s and in degrees per second. */
	static constexpr double RestSpeed = 1.0;
	static constexpr double RestAngularSpeed = 2.0;

	/** The fixture options of the case; a stand changes them before SetUp. */
	FNetPhysFixtureOptions Options;
	/** False: the stand has no flat floor. */
	bool bHasFloor = true;
	/** Leads the key of every value added while it is set: the phase of a stand that judges more than once. */
	FString ValueTag;
	/** True: the bodies' copies on the clients are set to mode None when the stand begins, so nothing the server does reaches them. For a control. */
	bool bClientsIgnoreServer = false;

	EPhysicsReplicationMode GetMode() const
	{
		return Mode;
	}

	const TCHAR* GetStandId() const
	{
		return StandId;
	}

	/** True while the clients' bodies are expected on the server's timeline: predicted and corrected by resimulation. */
	bool DoClientsPredict() const
	{
		return bClientsPredict;
	}

	int32 GetBaseServerFrame() const
	{
		return BaseServerFrame;
	}

	/** Makes the worlds and, unless the stand brings its own ground, the floor, whose top is at height 0. */
	bool SetUp()
	{
		bIsSetUp = Fixture.SetUp(Checks, Options);
		if (bIsSetUp && bHasFloor)
		{
			Fixture.GetHost().SpawnFloor(0.0f);
		}
		return bIsSetUp;
	}

	/** Spawns a body of the stand in the stand's mode: every shared check judges it. */
	FNetPhysBodyId SpawnBody(const TCHAR* Name, FNetPhysBodyParams Params)
	{
		Params.Mode = Mode;
		const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(Params);
		Bodies.Add(Body);
		BodyNames.Add(Name);
		/** A body the clients receive after the stand began takes its first state without a server frame, and that state is interpolated by the measured ping whatever the mode. */
		bClientRowsRepeat &= !bHasBegun;
		return Body;
	}

	/** Takes a body the stand's case spawned itself, a pawn: every shared check judges it. */
	void AddBody(const TCHAR* Name, FNetPhysBodyId Body)
	{
		Bodies.Add(Body);
		BodyNames.Add(Name);
	}

	/** Spawns a part of the stand that is not simulated (a wall): replicated in the stand's mode and left out of the shared checks. */
	FNetPhysBodyId SpawnProp(FNetPhysBodyParams Params)
	{
		Params.Mode = Mode;
		Params.bSimulatePhysics = false;
		Params.bEnableGravity = false;
		return Fixture.GetHost().SpawnBody(Params);
	}

	/** Sets the mode of every body spawned so far on every machine, as a mode manager placed in a map does; the shared checks judge by the new mode from here on. */
	void SwitchMode(EPhysicsReplicationMode NewMode)
	{
		SwitchMode(NewMode, NewMode == EPhysicsReplicationMode::Resimulation);
	}

	/** As above, for a mode the clients are expected not to run as given: bClientsPredict says whether their bodies are expected on the server's timeline. */
	void SwitchMode(EPhysicsReplicationMode NewMode, bool bInClientsPredict)
	{
		for (int32 BodyIndex = 0; BodyIndex < Fixture.GetHost().NumBodies(); ++BodyIndex)
		{
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Fixture.GetHost().SetBodyMode(FNetPhysBodyId{ BodyIndex }, WorldIndex, NewMode);
			}
		}
		Mode = NewMode;
		bClientsPredict = bInClientsPredict;
		bClientRowsRepeat &= bInClientsPredict;
	}

	int32 NumBodies() const
	{
		return Bodies.Num();
	}

	FNetPhysBodyId GetBody(int32 BodyIndex) const
	{
		return Bodies[BodyIndex];
	}

	const FString& GetBodyName(int32 BodyIndex) const
	{
		return BodyNames[BodyIndex];
	}

	/** How many resimulations a client ran since the stand began. */
	int32 CountResims(int32 ClientIndex) const
	{
		return NumResimsAtBegin.IsValidIndex(ClientIndex) ? Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(ClientIndex)) - NumResimsAtBegin[ClientIndex] : 0;
	}

	/** Ticks until the clients are synced and have every body spawned so far, then lets the stand settle. */
	bool Begin(int32 NumSettleFrames = 30)
	{
		if (!Fixture.TickUntilSynced() || !WaitForBodies() || !Fixture.TickPhysicsFrames(NumSettleFrames))
		{
			return false;
		}
		BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
		NumResimsAtBegin.Reset();
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			NumResimsAtBegin.Add(Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(ClientIndex)));
		}
		Fixture.ResetStatusSummaries();
		bHasBegun = true;
		return true;
	}

	/** Ticks until every body spawned so far is on every client and was recorded there. */
	bool WaitForBodies()
	{
		if (!Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(2))
		{
			return false;
		}
		if (bClientsIgnoreServer)
		{
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
				{
					Fixture.GetHost().SetBodyMode(Bodies[BodyIndex], FNetPhysFixture::GetClientWorldIndex(ClientIndex), EPhysicsReplicationMode::None);
				}
			}
		}
		return true;
	}

	bool Tick(int32 NumFrames)
	{
		return Fixture.TickPhysicsFrames(NumFrames);
	}

	/** "<stand>.<suffix>": the mode is in the case's path, not in the check's id. */
	bool Check(const TCHAR* Suffix, bool bCondition, const FString& Message)
	{
		return Checks.Check(*FString::Printf(TEXT("%s.%s"), StandId, Suffix), bCondition, Message);
	}

	void AddValue(const FString& Key, double Value)
	{
		Values.Add({ ValueTag.IsEmpty() ? Key : FString::Printf(TEXT("%s.%s"), *ValueTag, *Key), Value });
	}

	int32 NumValues() const
	{
		return Values.Num();
	}

	const FStandValue& GetValue(int32 ValueIndex) const
	{
		return Values[ValueIndex];
	}

	static const TCHAR* GetClientName(int32 ClientIndex)
	{
		return ClientIndex == 0 ? TEXT("Owner") : (ClientIndex == 1 ? TEXT("Observer") : TEXT("Client"));
	}

	/** The newest row a world has of a body, as it believes it now; false without one. */
	bool FindLatest(int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow) const
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
		return LatestServerFrame != INDEX_NONE && Recorder.FindState(WorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, OutRow);
	}

	/** Check 1: every body of the stand exists in every world and is simulated there. */
	void JudgeBodiesSimulate()
	{
		int32 NumMissing = 0;
		int32 NumNotSimulated = 0;
		FString FirstFailure;
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				FNetPhysStateRow Row;
				const bool bExists = Fixture.GetHost().DoesBodyExist(Bodies[BodyIndex], WorldIndex) && Fixture.GetHost().GetPhysicsObject(Bodies[BodyIndex], WorldIndex) != nullptr && FindLatest(WorldIndex, Bodies[BodyIndex], Row);
				const bool bSimulated = bExists && !Row.bKinematic && !Row.bStatic;
				NumMissing += bExists ? 0 : 1;
				NumNotSimulated += (bExists && !bSimulated) ? 1 : 0;
				if (!bSimulated && FirstFailure.IsEmpty())
				{
					FirstFailure = FString::Printf(TEXT(" (first: %s in world %d)"), *BodyNames[BodyIndex], WorldIndex);
				}
			}
		}
		Check(TEXT("1"), NumMissing == 0 && NumNotSimulated == 0, FString::Printf(TEXT("of the %d bodies of the stand in %d worlds, %d are missing or unrecorded and %d are not simulated (none expected)%s"), Bodies.Num(), Fixture.NumWorlds(), NumMissing, NumNotSimulated, *FirstFailure));
	}

	/** Check 2: the stand has settled on the server, so its end state can be judged. */
	void JudgeServerAtRest(const TCHAR* CheckSuffix = TEXT("2"), double MaxRestSpeed = RestSpeed, double MaxRestAngularSpeed = RestAngularSpeed)
	{
		double MaxSpeed = 0.0;
		double MaxAngularSpeed = 0.0;
		int32 NumFound = 0;
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			FNetPhysStateRow Row;
			if (FindLatest(ServerWorld, Bodies[BodyIndex], Row))
			{
				++NumFound;
				MaxSpeed = FMath::Max(MaxSpeed, Row.LinearVelocity.Size());
				MaxAngularSpeed = FMath::Max(MaxAngularSpeed, FMath::RadiansToDegrees(Row.AngularVelocity.Size()));
			}
		}
		AddValue(TEXT("ServerRestSpeed"), MaxSpeed);
		AddValue(TEXT("ServerRestAngularSpeed"), MaxAngularSpeed);
		Check(CheckSuffix, NumFound == Bodies.Num() && MaxSpeed <= MaxRestSpeed && MaxAngularSpeed <= MaxRestAngularSpeed,
			FString::Printf(TEXT("after the settling time the fastest of the server's %d bodies (%d recorded) moves at %.4f cm/s and turns at %.4f deg/s; at rest is at most %.1f cm/s and %.1f deg/s"), Bodies.Num(), NumFound, MaxSpeed, MaxAngularSpeed, MaxRestSpeed, MaxRestAngularSpeed));
	}

	/** A predicted body is compared at the same server frames; a Default or PredictiveInterpolation body trails the server, so its newest row is compared with the server's newest. */
	FStandError MeasureError(FNetPhysBodyId Body, int32 ClientIndex) const
	{
		FStandError Error;
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow ClientRow;
		if (LatestServerFrame == INDEX_NONE || !Recorder.FindState(ServerWorld, Body.Index, LatestServerFrame, ENetPhysPass::Last, ServerRow))
		{
			return Error;
		}
		if (DoClientsPredict())
		{
			int32 NumFramesCompared = 0;
			const double PositionCm = Recorder.MeasureMaxPositionError(ClientWorld, ServerWorld, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
			if (NumFramesCompared == 0 || !Recorder.FindState(ClientWorld, Body.Index, LatestServerFrame, ENetPhysPass::Last, ClientRow))
			{
				return Error;
			}
			Error.PositionCm = PositionCm;
			Error.AxisCm = FVector::ZeroVector;
			for (int32 ServerFrame = LatestServerFrame - 4; ServerFrame <= LatestServerFrame; ++ServerFrame)
			{
				FNetPhysStateRow ClientFrameRow;
				FNetPhysStateRow ServerFrameRow;
				if (Recorder.FindState(ClientWorld, Body.Index, ServerFrame, ENetPhysPass::Last, ClientFrameRow) && Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, ServerFrameRow))
				{
					Error.AxisCm = Error.AxisCm.ComponentMax((ClientFrameRow.Position - ServerFrameRow.Position).GetAbs());
				}
			}
		}
		else
		{
			if (!FindLatest(ClientWorld, Body, ClientRow))
			{
				return Error;
			}
			Error.PositionCm = FVector::Dist(ClientRow.Position, ServerRow.Position);
			Error.AxisCm = (ClientRow.Position - ServerRow.Position).GetAbs();
		}
		Error.AngleDegrees = FMath::RadiansToDegrees(ClientRow.Rotation.AngularDistance(ServerRow.Rotation));
		Error.ClientSpeed = ClientRow.LinearVelocity.Size();
		Error.ClientAngularSpeed = FMath::RadiansToDegrees(ClientRow.AngularVelocity.Size());
		Error.bCompared = true;
		return Error;
	}

	/** Check 3 per client with the tolerances of the stands with plain bodies. */
	void JudgeClientsAgree(const TCHAR* CheckSuffix = TEXT("3"))
	{
		JudgeClientsAgree(bClientsPredict ? PredictedToleranceCm : RestToleranceCm, bClientsPredict ? PredictedToleranceDegrees : RestToleranceDegrees, CheckSuffix);
	}

	/** Check 3 per client: its bodies are where the server's are, at the same server frame (Resimulation) or at rest (the other modes). bPositionPerAxis holds each axis difference to ToleranceCm instead of the distance. */
	void JudgeClientsAgree(double ToleranceCm, double ToleranceDegrees, const TCHAR* CheckSuffix = TEXT("3"), bool bClientsMustRest = true, bool bPositionPerAxis = false)
	{
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const TCHAR* ClientName = GetClientName(ClientIndex);
			double MaxPositionCm = 0.0;
			double MaxAxisCm = 0.0;
			double MaxAngleDegrees = 0.0;
			double MaxClientSpeed = 0.0;
			double MaxClientAngularSpeed = 0.0;
			int32 NumFailed = 0;
			FString FirstFailure;
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				const FStandError Error = MeasureError(Bodies[BodyIndex], ClientIndex);
				AddValue(FString::Printf(TEXT("ErrorCm.%s.%s"), ClientName, *BodyNames[BodyIndex]), Error.PositionCm);
				AddValue(FString::Printf(TEXT("ErrorDeg.%s.%s"), ClientName, *BodyNames[BodyIndex]), Error.AngleDegrees);
				if (bPositionPerAxis)
				{
					AddValue(FString::Printf(TEXT("ErrorAxisCm.X.%s.%s"), ClientName, *BodyNames[BodyIndex]), Error.AxisCm.X);
					AddValue(FString::Printf(TEXT("ErrorAxisCm.Y.%s.%s"), ClientName, *BodyNames[BodyIndex]), Error.AxisCm.Y);
					AddValue(FString::Printf(TEXT("ErrorAxisCm.Z.%s.%s"), ClientName, *BodyNames[BodyIndex]), Error.AxisCm.Z);
				}
				MaxAxisCm = FMath::Max(MaxAxisCm, Error.AxisCm.GetMax());
				MaxPositionCm = FMath::Max(MaxPositionCm, Error.PositionCm);
				MaxAngleDegrees = FMath::Max(MaxAngleDegrees, Error.AngleDegrees);
				MaxClientSpeed = FMath::Max(MaxClientSpeed, Error.ClientSpeed);
				MaxClientAngularSpeed = FMath::Max(MaxClientAngularSpeed, Error.ClientAngularSpeed);
				const bool bAtRest = DoClientsPredict() || !bClientsMustRest || (Error.ClientSpeed <= RestSpeed && Error.ClientAngularSpeed <= RestAngularSpeed);
				const bool bPositionAgrees = bPositionPerAxis ? Error.AxisCm.GetMax() <= ToleranceCm : Error.PositionCm <= ToleranceCm;
				const bool bAgrees = Error.bCompared && bPositionAgrees && Error.AngleDegrees <= ToleranceDegrees && bAtRest;
				NumFailed += bAgrees ? 0 : 1;
				if (!bAgrees && FirstFailure.IsEmpty())
				{
					FirstFailure = FString::Printf(TEXT(" (first: %s, %.3f cm and %.3f deg off, %.3f, %.3f and %.3f cm along X, Y and Z, at %.3f cm/s and %.3f deg/s)"), *BodyNames[BodyIndex], Error.PositionCm, Error.AngleDegrees, Error.AxisCm.X, Error.AxisCm.Y, Error.AxisCm.Z, Error.ClientSpeed, Error.ClientAngularSpeed);
				}
			}
			const FString Tolerance = FString::Printf(TEXT("tolerance %.2f cm %s and %.2f deg"), ToleranceCm, bPositionPerAxis ? TEXT("on each axis") : TEXT("of distance"), ToleranceDegrees);
			const FString Rule = DoClientsPredict()
				? FString::Printf(TEXT("at the same server frames; %s"), *Tolerance)
				: FString::Printf(TEXT("newest rows, the client's %s (fastest %.3f cm/s, %.3f deg/s); %s"), bClientsMustRest ? *FString::Printf(TEXT("at rest below %.1f cm/s and %.1f deg/s"), RestSpeed, RestAngularSpeed) : TEXT("not held to rest"), MaxClientSpeed, MaxClientAngularSpeed, *Tolerance);
			AddValue(FString::Printf(TEXT("ClientSpeed.%s"), ClientName), MaxClientSpeed);
			Check(*FString::Printf(TEXT("%s.%s"), CheckSuffix, ClientName), NumFailed == 0,
				FString::Printf(TEXT("%d of the %d bodies on the %s disagree with the server's; the worst are %.3f cm and %.3f deg off, %.3f cm along one axis, %s%s"), NumFailed, Bodies.Num(), ClientName, MaxPositionCm, MaxAngleDegrees, MaxAxisCm, *Rule, *FirstFailure));
		}
	}

	/** The largest distance in cm of a client's body from the server's at the same server frames since the stand began: what the correction let through on the way. */
	double MeasureMaxErrorSinceBegin(FNetPhysBodyId Body, int32 ClientIndex) const
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		int32 NumFramesCompared = 0;
		const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), ServerWorld, Body.Index, BaseServerFrame, Recorder.GetLatestServerFrame(ServerWorld, Body.Index), ENetPhysPass::Last, NumFramesCompared);
		return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
	}

	/** Reports the resimulations of every client since the stand began and feeds the rows into the hash of the case. */
	void Finish(FNetPhysRecorderHash& Hash)
	{
		if (!bIsSetUp || !bHasBegun)
		{
			return;
		}
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			AddValue(FString::Printf(TEXT("Resims.%s"), GetClientName(ClientIndex)), CountResims(ClientIndex));
		}
		if (bClientRowsRepeat)
		{
			Recorder.AddRowsToHash(Hash, BaseServerFrame);
			return;
		}
		/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
		TArray<int32> PingDependentBodies;
		for (int32 BodyIndex = 0; BodyIndex < Fixture.GetHost().NumBodies(); ++BodyIndex)
		{
			PingDependentBodies.Add(BodyIndex);
		}
		Recorder.AddRowsToHash(Hash, BaseServerFrame, PingDependentBodies);
	}

private:
	INetPhysChecks& Checks;
	FNetPhysFixture& Fixture;
	const TCHAR* StandId = nullptr;
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;
	TArray<FNetPhysBodyId> Bodies;
	TArray<FString> BodyNames;
	TArray<FStandValue> Values;
	/** Indexed by client. */
	TArray<int32> NumResimsAtBegin;
	int32 BaseServerFrame = 0;
	bool bClientsPredict = false;
	/** False once a body was in Default or PredictiveInterpolation: those correct by the measured ping. */
	bool bClientRowsRepeat = false;
	bool bIsSetUp = false;
	bool bHasBegun = false;
};

} // namespace UE::NetPhysics::Tests::WorldStand

/** The two members every spec of the world stands has: DefineStand makes one case per mode, RunStand runs a stand, logs what it measured and hashes its rows. */
#define NETPHYS_WORLD_STAND_SPEC_MEMBERS() \
	using FWorldStand = UE::NetPhysics::Tests::WorldStand::FWorldStand; \
	void DefineStand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, const TCHAR* Title, TFunction<void(FWorldStand&)> Body); \
	void RunStand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, EPhysicsReplicationMode Mode, bool bClientsIgnoreServer, TFunctionRef<void(FWorldStand&)> Body);

#define NETPHYS_DEFINE_WORLD_STAND_SPEC_MEMBERS(TClass) \
	void TClass::DefineStand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, const TCHAR* Title, TFunction<void(FWorldStand&)> Body) \
	{ \
		for (const EPhysicsReplicationMode Mode : UE::NetPhysics::Tests::WorldStand::GetStandModes()) \
		{ \
			Case(UE::NetPhysics::Tests::WorldStand::MakeCaseName(StandId, Mode, Title), [this, Context, StandId, Mode, Body]() \
			{ \
				RunStand(Context, StandId, Mode, /*bClientsIgnoreServer*/ false, Body); \
			}, UE::NetPhysics::Tests::ENetPhysHostCapability::Body | UE::NetPhysics::Tests::ENetPhysHostCapability::ModePerBody); \
		} \
	} \
	void TClass::RunStand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* StandId, EPhysicsReplicationMode Mode, bool bClientsIgnoreServer, TFunctionRef<void(FWorldStand&)> Body) \
	{ \
		FWorldStand Stand(*this, Fixture, StandId, Mode); \
		Stand.Options = MakeFixtureOptions(Context); \
		Stand.bClientsIgnoreServer = bClientsIgnoreServer; \
		Body(Stand); \
		Stand.Finish(RecorderHash); \
		for (int32 ValueIndex = 0; ValueIndex < Stand.NumValues(); ++ValueIndex) \
		{ \
			LogValue(*Stand.GetValue(ValueIndex).Key, Stand.GetValue(ValueIndex).Value); \
		} \
	}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
