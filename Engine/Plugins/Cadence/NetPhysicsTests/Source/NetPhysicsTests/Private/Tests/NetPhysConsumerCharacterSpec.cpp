// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysConsumerStand.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestSpec.h"
#include "Templates/FunctionFwd.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, a character on the character movement component beside predicted bodies: its push forces and timestamped forces, a predicted body it stands on, and one driven into it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerCharacterSpec, "Consumer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a push case judges. */
	enum class EPushJudge : uint8
	{
		/** The scheduled push: owner and server have it on the same frame. */
		OwnerFrame,
		/** The scheduled push: the observer's last belief has it on the server's frame. */
		ObserverFrame,
		/** The push as shipped: the scene converges. */
		Converges,
		/** The push as shipped: the resimulations it costs. */
		Storm,
	};

	/** Sets the fixture up with a floor and a character of the owner and ticks until the owner controls it; false when a set-up check failed. BeforeCharacter spawns what else the scene has. */
	bool SetUpCharacter(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FVector& Location, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeCharacter, UE::NetPhysics::Tests::FNetPhysBodyId& OutCharacter);
	/** Logs what every world shows of a character under Tag. */
	void LogCharacter(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Character);
	/** Checks Id: both clients' characters are within the correction threshold of the server's, as the game threads have them now; a character is moved by its movement component, not by Resimulation. */
	void CheckCharacterConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Character);
	/** Checks Id: a body is within BoundCm of the server's on both clients over the last ten server frames. */
	void CheckBodyConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* Name, double BoundCm = UE::NetPhysics::Tests::RestRule::RestCm);
	/** Logs the stages of Watch and checks Id: in no stage did a client resimulate more often than the storm bound. */
	void CheckNoStorm(const FString& Id, const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch);
	/** Logs the stages of Watch without judging them. */
	void LogStorm(const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch);
	/** Feeds the recorder's rows, without the clients' rows of the character, and where every world has the character into the hash. */
	void HashScene(int32 BaseServerFrame, UE::NetPhysics::Tests::FNetPhysBodyId Character);

	void RunWalk(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);
	void RunPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bScheduled, EPushJudge Judge);
	void RunTimestamped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::ENetPhysCharacterAction Kind, bool bJudgeObserver);
	void RunBasedMovement(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bForcedResim);
	void RunDrivenInto(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);

	static constexpr int32 OwnerClient = UE::NetPhysics::Tests::ConsumerStand::OwnerClient;
	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerStand::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerStand::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerStand::ObserverWorld;
	/** The console variable that sends a character's push forces as timestamped forces through the server; off as shipped. */
	static constexpr const TCHAR* ScheduledPushCVar = TEXT("np2.CMC.EnableClientAuthScheduledPushForces");
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerCharacterSpec)

void FNetPhysConsumerCharacterSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-CMC-01a Scheduled push forces of a walking character are applied on the stamped frame"), [this, Context]()
		{
			RunPush(Context, TEXT("CON-CMC-01a"), /*bScheduled*/ true, EPushJudge::OwnerFrame);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("CON-CMC-01a"), { TEXT("CON-CMC-01a.1") }, [this, Context]()
		{
			RunPush(Context, TEXT("CON-CMC-01a"), /*bScheduled*/ false, EPushJudge::OwnerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-01b Scheduled push forces of a walking character reach an observer on the stamped frame"), [this, Context]()
		{
			RunPush(Context, TEXT("CON-CMC-01b"), /*bScheduled*/ true, EPushJudge::ObserverFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-02a Timestamped velocity change of a character is applied on the stamped frame"), [this, Context]()
		{
			RunTimestamped(Context, TEXT("CON-CMC-02a"), ENetPhysCharacterAction::AddLinearVelocity, /*bJudgeObserver*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-02b Timestamped force of a character is applied on the stamped frame"), [this, Context]()
		{
			RunTimestamped(Context, TEXT("CON-CMC-02b"), ENetPhysCharacterAction::AddAcceleration, /*bJudgeObserver*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-02c Timestamped velocity change of a character reaches an observer once, on the stamped frame"), [this, Context]()
		{
			RunTimestamped(Context, TEXT("CON-CMC-02c"), ENetPhysCharacterAction::AddLinearVelocity, /*bJudgeObserver*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-03a Character carried by a Resimulation body it stands on"), [this, Context]()
		{
			RunBasedMovement(Context, TEXT("CON-CMC-03a"), /*bForcedResim*/ false);
		}, ENetPhysHostCapability::Body);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("CON-CMC-03a")))
		{
			Case(TEXT("CON-CMC-03ar Character carried by a Resimulation body it stands on, the body rests where the server has it"), [this, Context]()
			{
				RunBasedMovement(Context, TEXT("CON-CMC-03ar"), /*bForcedResim*/ false);
			}, ENetPhysHostCapability::Body);
		}

		Case(TEXT("CON-CMC-03b Character carried by a Resimulation body across a resim of that body"), [this, Context]()
		{
			RunBasedMovement(Context, TEXT("CON-CMC-03b"), /*bForcedResim*/ true);
		}, ENetPhysHostCapability::Body);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("CON-CMC-03b")))
		{
			Case(TEXT("CON-CMC-03br Character carried by a Resimulation body across a resim of that body, the body rests where the server has it"), [this, Context]()
			{
				RunBasedMovement(Context, TEXT("CON-CMC-03br"), /*bForcedResim*/ true);
			}, ENetPhysHostCapability::Body);
		}

		Case(TEXT("CON-CMC-04 Resimulation body driven into a standing character"), [this, Context]()
		{
			RunDrivenInto(Context, TEXT("CON-CMC-04"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-05 Character walks beside predicted bodies"), [this, Context]()
		{
			RunWalk(Context, TEXT("CON-CMC-05"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-06 Character walks into a predicted box with the push forces as shipped"), [this, Context]()
		{
			RunPush(Context, TEXT("CON-CMC-06"), /*bScheduled*/ false, EPushJudge::Converges);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CMC-06b A character's push forces as shipped cost its owner no resimulation storm"), [this, Context]()
		{
			RunPush(Context, TEXT("CON-CMC-06b"), /*bScheduled*/ false, EPushJudge::Storm);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysConsumerCharacterSpec::SetUpCharacter(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FVector& Location, TFunctionRef<void(UE::NetPhysics::Tests::IHost&)> BeforeCharacter, UE::NetPhysics::Tests::FNetPhysBodyId& OutCharacter)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	BeforeCharacter(Host);
	FNetPhysCharacterParams CharacterParams;
	CharacterParams.Location = Location;
	CharacterParams.OwnerClient = OwnerClient;
	OutCharacter = Host.SpawnCharacter(CharacterParams);
	if (!Check(TEXT("Setup.Character"), OutCharacter.IsValid(), TEXT("the host spawned the character")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Character = OutCharacter;
	const bool bControlled = Fixture.TickUntil([&Host, Character]()
	{
		return Host.GetCharacterState(Character, ConsumerStand::OwnerWorld).bLocallyControlled && Host.GetCharacterState(Character, ConsumerStand::ObserverWorld).bExists;
	}, 120);
	if (!Check(TEXT("Setup.Controlled"), bControlled, TEXT("the owner controls its character locally and the observer has it within 120 engine frames")))
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

void FNetPhysConsumerCharacterSpec::LogCharacter(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Character)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysCharacterState State = Fixture.GetHost().GetCharacterState(Character, WorldIndex);
		const FString Prefix = FString::Printf(TEXT("%s.Character.%s"), Tag, ConsumerStand::GetWorldName(WorldIndex));
		LogValue(*(Prefix + TEXT(".X")), State.Location.X);
		LogValue(*(Prefix + TEXT(".Y")), State.Location.Y);
		LogValue(*(Prefix + TEXT(".Z")), State.Location.Z);
		LogValue(*(Prefix + TEXT(".Walking")), State.bWalking ? 1.0 : 0.0);
		LogValue(*(Prefix + TEXT(".BaseBody")), State.BaseBodyIndex);
	}
}

void FNetPhysConsumerCharacterSpec::CheckCharacterConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Character)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	const FVector ServerLocation = Host.GetCharacterState(Character, ServerWorld).Location;
	const double OwnerCm = FVector::Dist(ServerLocation, Host.GetCharacterState(Character, OwnerWorld).Location);
	const double ObserverCm = FVector::Dist(ServerLocation, Host.GetCharacterState(Character, ObserverWorld).Location);
	LogValue(TEXT("Rest.Character.OwnerCm"), OwnerCm);
	LogValue(TEXT("Rest.Character.ObserverCm"), ObserverCm);
	Check(*Id, OwnerCm <= RestRule::ThresholdCm && ObserverCm <= RestRule::ThresholdCm,
		FString::Printf(TEXT("at the end the owner's character is %.2f cm and the observer's %.2f cm from the server's (at most %.0f cm expected)"), OwnerCm, ObserverCm, RestRule::ThresholdCm));
}

void FNetPhysConsumerCharacterSpec::CheckBodyConverged(const FString& Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* Name, double BoundCm)
{
	using namespace UE::NetPhysics::Tests;

	const double OwnerCm = ConsumerStand::MeasureRestError(Fixture.GetRecorder(), OwnerWorld, Body);
	const double ObserverCm = ConsumerStand::MeasureRestError(Fixture.GetRecorder(), ObserverWorld, Body);
	LogValue(*FString::Printf(TEXT("Rest.%s.OwnerCm"), Name), OwnerCm);
	LogValue(*FString::Printf(TEXT("Rest.%s.ObserverCm"), Name), ObserverCm);
	Check(*Id, OwnerCm >= 0.0 && ObserverCm >= 0.0 && OwnerCm <= BoundCm && ObserverCm <= BoundCm,
		FString::Printf(TEXT("over the last ten server frames the %s is at most %.2f cm from the server's on the owner and %.2f cm on the observer (at most %.0f cm expected)"), Name, OwnerCm, ObserverCm, BoundCm));
}

void FNetPhysConsumerCharacterSpec::LogStorm(const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch)
{
	for (int32 StageIndex = 0; StageIndex < Watch.Names.Num(); ++StageIndex)
	{
		LogValue(*FString::Printf(TEXT("Resims.%s.Owner"), *Watch.Names[StageIndex]), Watch.NumOwnerResims[StageIndex]);
		LogValue(*FString::Printf(TEXT("Resims.%s.Observer"), *Watch.Names[StageIndex]), Watch.NumObserverResims[StageIndex]);
	}
	LogValue(TEXT("WorstResimsPerSecond"), Watch.WorstRate);
}

void FNetPhysConsumerCharacterSpec::CheckNoStorm(const FString& Id, const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch)
{
	using namespace UE::NetPhysics::Tests;

	LogStorm(Watch);
	Check(*Id, Watch.WorstRate <= ConsumerStand::StormResimsPerSecond,
		FString::Printf(TEXT("owner and observer resimulated, stage by stage: %s (at most %.0f per second in any stage expected: no resimulation storm)"), *Watch.Describe(), ConsumerStand::StormResimsPerSecond));
}

void FNetPhysConsumerCharacterSpec::HashScene(int32 BaseServerFrame, UE::NetPhysics::Tests::FNetPhysBodyId Character)
{
	/** A character moves on its machine's own clock, not on a server frame: its clients' rows are judged by where it ends. */
	const int32 Skipped[] = { Character.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, Skipped);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FVector Location = Fixture.GetHost().GetCharacterState(Character, WorldIndex).Location;
		RecorderHash.Add(Location.X);
		RecorderHash.Add(Location.Y);
		RecorderHash.Add(Location.Z);
	}
}

void FNetPhysConsumerCharacterSpec::RunWalk(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	/** Two predicted boxes rest beside the character's way, a metre clear of it. */
	FNetPhysBodyId Character;
	FNetPhysBodyId Boxes[2];
	if (!SetUpCharacter(MakeFixtureOptions(Context), FVector(0.0, 0.0, ConsumerStand::CharacterStandZ), [&Boxes](IHost& Host)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(200.0, 200.0, 51.0);
		Boxes[0] = Host.SpawnBody(BoxParams);
		BoxParams.Location = FVector(400.0, -200.0, 51.0);
		Boxes[1] = Host.SpawnBody(BoxParams);
	}, Character))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const FNetPhysCharacterState ServerStart = Host.GetCharacterState(Character, ServerWorld);
	const FNetPhysCharacterState OwnerStart = Host.GetCharacterState(Character, OwnerWorld);
	const FNetPhysCharacterState ObserverStart = Host.GetCharacterState(Character, ObserverWorld);
	Check(*ConsumerStand::MakeId(Id, TEXT("Roles")), ServerStart.LocalRole == ROLE_Authority && OwnerStart.LocalRole == ROLE_AutonomousProxy && ObserverStart.LocalRole == ROLE_SimulatedProxy,
		FString::Printf(TEXT("the character has local role %d on the server, %d on the owner and %d on the observer (authority 3, autonomous proxy 2 and simulated proxy 1 expected)"),
			static_cast<int32>(ServerStart.LocalRole), static_cast<int32>(OwnerStart.LocalRole), static_cast<int32>(ObserverStart.LocalRole)));

	/** The owner holds a direction for three seconds and lets go. */
	Host.SetCharacterMoveInput(Character, FVector2D(1.0, 0.0));
	int32 FirstMoveFrames[ConsumerStand::NumWorlds] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 FrameIndex = 0; FrameIndex < 90; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
		{
			if (FirstMoveFrames[WorldIndex] == INDEX_NONE && Host.GetCharacterState(Character, WorldIndex).Location.X >= 1.0)
			{
				FirstMoveFrames[WorldIndex] = FrameIndex;
			}
		}
	}
	Host.SetCharacterMoveInput(Character, FVector2D::ZeroVector);
	Fixture.TickFrames(90);
	LogCharacter(TEXT("End"), Character);
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerStand::MakeKey(TEXT("FirstMoveFrame"), WorldIndex), FirstMoveFrames[WorldIndex]);
	}
	const double ServerTravelCm = Host.GetCharacterState(Character, ServerWorld).Location.X - ServerStart.Location.X;
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), ServerTravelCm >= 500.0 && FirstMoveFrames[ServerWorld] != INDEX_NONE, FString::Printf(TEXT("the server's character walked %.1f cm (500 cm or more expected)"), ServerTravelCm)))
	{
		return;
	}
	/** As for a predicted pawn: the lag one way and the buffer the tick offset keeps, 90 ms at 30 Hz. */
	const int32 MaxDelayFrames = static_cast<int32>(Fixture.GetLagFrames()) + 3;
	const int32 ObserverDelay = FirstMoveFrames[ObserverWorld] - FirstMoveFrames[ServerWorld];
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), FirstMoveFrames[ObserverWorld] != INDEX_NONE && ObserverDelay <= MaxDelayFrames,
		FString::Printf(TEXT("the observer shows the character's start %d engine frames after the server does (at most %d expected: the lag and the buffer)"), ObserverDelay, MaxDelayFrames));
	CheckCharacterConverged(ConsumerStand::MakeId(Id, TEXT("2")), Character);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	Check(*ConsumerStand::MakeId(Id, TEXT("3")), NumOwnerResims == 0 && NumObserverResims == 0,
		FString::Printf(TEXT("while the character walked past two predicted boxes it never touched, the owner resimulated %d times and the observer %d times (none expected)"), NumOwnerResims, NumObserverResims));
	CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("4")), Boxes[0], TEXT("box"));
	HashScene(StartFrame, Character);
}

void FNetPhysConsumerCharacterSpec::RunPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bScheduled, EPushJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ ScheduledPushCVar, bScheduled ? TEXT("1") : TEXT("0") });
	/** A predicted box of 100 kg stands in the character's way, two thirds of a metre ahead of it. */
	FNetPhysBodyId Character;
	FNetPhysBodyId Box;
	if (!SetUpCharacter(Options, FVector(0.0, 0.0, ConsumerStand::CharacterStandZ), [&Box](IHost& Host)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(150.0, 0.0, 51.0);
		Box = Host.SpawnBody(BoxParams);
	}, Character))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	FNetPhysStateRow BoxStart;
	const bool bHasStart = ConsumerStand::FindLatestState(Recorder, ServerWorld, Box, BoxStart);

	Host.SetCharacterMoveInput(Character, FVector2D(1.0, 0.0));
	Fixture.TickFrames(45);
	Host.SetCharacterMoveInput(Character, FVector2D::ZeroVector);
	Watch.EndStage(Fixture, TEXT("push"));
	Fixture.TickFrames(120);
	Watch.EndStage(Fixture, TEXT("tail"));
	LogCharacter(TEXT("End"), Character);

	/** The push is the first step that takes the box's velocity up by 3 cm/s or more along the character's way. */
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Box.Index);
	const FVector Way(1.0, 0.0, 0.0);
	const int32 ServerPushFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ServerWorld, Box, ENetPhysPass::Last, Way, 3.0, StartFrame, LastFrame);
	const int32 OwnerFirstPushFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, OwnerWorld, Box, ENetPhysPass::First, Way, 3.0, StartFrame, LastFrame);
	const int32 ObserverFirstPushFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Box, ENetPhysPass::First, Way, 3.0, StartFrame, LastFrame);
	const int32 ObserverLastPushFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Box, ENetPhysPass::Last, Way, 3.0, StartFrame, LastFrame);
	FNetPhysStateRow BoxEnd;
	const double BoxTravelCm = bHasStart && ConsumerStand::FindLatestState(Recorder, ServerWorld, Box, BoxEnd) ? BoxEnd.Position.X - BoxStart.Position.X : 0.0;
	int32 NumFramesCompared = 0;
	const double OwnerFirstBeliefCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Box.Index, StartFrame, LastFrame, ENetPhysPass::First, NumFramesCompared);
	const double ObserverFirstBeliefCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Box.Index, StartFrame, LastFrame, ENetPhysPass::First, NumFramesCompared);
	LogValue(TEXT("ServerPushFrame"), ServerPushFrame == INDEX_NONE ? -1 : ServerPushFrame - StartFrame);
	LogValue(TEXT("OwnerFirstPushFrame"), OwnerFirstPushFrame == INDEX_NONE ? -1 : OwnerFirstPushFrame - StartFrame);
	LogValue(TEXT("ObserverFirstPushFrame"), ObserverFirstPushFrame == INDEX_NONE ? -1 : ObserverFirstPushFrame - StartFrame);
	LogValue(TEXT("ObserverLastPushFrame"), ObserverLastPushFrame == INDEX_NONE ? -1 : ObserverLastPushFrame - StartFrame);
	LogValue(TEXT("ServerBoxTravelCm"), BoxTravelCm);
	LogValue(TEXT("OwnerBoxFirstBeliefCm"), OwnerFirstBeliefCm);
	LogValue(TEXT("ObserverBoxFirstBeliefCm"), ObserverFirstBeliefCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), ServerPushFrame != INDEX_NONE && BoxTravelCm >= 20.0, FString::Printf(TEXT("on the server the character pushed the box %.1f cm along its way (20 cm or more expected)"), BoxTravelCm)))
	{
		return;
	}
	if (Judge == EPushJudge::OwnerFrame)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), OwnerFirstPushFrame != INDEX_NONE && FMath::Abs(OwnerFirstPushFrame - ServerPushFrame) <= 1,
			FString::Printf(TEXT("the push first moves the box on script frame %d on the server and on script frame %d in the owner's first simulation (the same frame within one step expected)"), ServerPushFrame - StartFrame, OwnerFirstPushFrame == INDEX_NONE ? -1 : OwnerFirstPushFrame - StartFrame));
		CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("2")), Box, TEXT("box"));
		CheckCharacterConverged(ConsumerStand::MakeId(Id, TEXT("3")), Character);
		LogStorm(Watch);
	}
	else if (Judge == EPushJudge::ObserverFrame)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), ObserverLastPushFrame != INDEX_NONE && FMath::Abs(ObserverLastPushFrame - ServerPushFrame) <= 1,
			FString::Printf(TEXT("the push first moves the box on script frame %d on the server and on script frame %d in the observer's last belief, %d in its first simulation (the same frame as the server within one step expected of its last belief)"),
				ServerPushFrame - StartFrame, ObserverLastPushFrame == INDEX_NONE ? -1 : ObserverLastPushFrame - StartFrame, ObserverFirstPushFrame == INDEX_NONE ? -1 : ObserverFirstPushFrame - StartFrame));
		CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("2")), Watch);
	}
	else if (Judge == EPushJudge::Storm)
	{
		CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("1")), Watch);
	}
	else
	{
		CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("1")), Box, TEXT("box"));
		CheckCharacterConverged(ConsumerStand::MakeId(Id, TEXT("2")), Character);
		LogStorm(Watch);
	}
	HashScene(StartFrame, Character);
}

void FNetPhysConsumerCharacterSpec::RunTimestamped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::ENetPhysCharacterAction Kind, bool bJudgeObserver)
{
	using namespace UE::NetPhysics::Tests;

	/** A predicted box floats 3 m from the character: nothing but the action moves it. */
	FNetPhysBodyId Character;
	FNetPhysBodyId Box;
	if (!SetUpCharacter(MakeFixtureOptions(Context), FVector(0.0, 0.0, ConsumerStand::CharacterStandZ), [&Box](IHost& Host)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(0.0, 300.0, 300.0);
		BoxParams.bEnableGravity = false;
		BoxParams.LinearDamping = 0.0f;
		Box = Host.SpawnBody(BoxParams);
	}, Character))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	/** Either way the action is worth 300 cm/s upwards: a velocity change, or an acceleration over one step of a thirtieth of a second. */
	const double Speed = 300.0;
	FNetPhysCharacterAction Action;
	Action.Kind = Kind;
	Action.Vector = Kind == ENetPhysCharacterAction::AddLinearVelocity ? FVector(0.0, 0.0, Speed) : FVector(0.0, 0.0, Speed / Fixture.GetStepSeconds());
	const int32 StampFrame = Host.ApplyCharacterAction(Character, Box, Action);
	Fixture.TickFrames(90);

	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Box.Index);
	const FVector Up(0.0, 0.0, 1.0);
	const int32 ServerFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ServerWorld, Box, ENetPhysPass::Last, Up, 0.5 * Speed, StartFrame, LastFrame);
	const int32 OwnerFirstFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, OwnerWorld, Box, ENetPhysPass::First, Up, 0.5 * Speed, StartFrame - 10, LastFrame);
	const int32 ObserverFirstFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Box, ENetPhysPass::First, Up, 0.5 * Speed, StartFrame - 10, LastFrame);
	const int32 ObserverLastFrame = ConsumerStand::FindVelocityChangeFrame(Recorder, ObserverWorld, Box, ENetPhysPass::Last, Up, 0.5 * Speed, StartFrame - 10, LastFrame);
	double EndSpeeds[ConsumerStand::NumWorlds] = { 0.0, 0.0, 0.0 };
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		FNetPhysStateRow Row;
		EndSpeeds[WorldIndex] = ConsumerStand::FindLatestState(Recorder, WorldIndex, Box, Row) ? Row.LinearVelocity.Z : 0.0;
		LogValue(*ConsumerStand::MakeKey(TEXT("EndSpeed"), WorldIndex), EndSpeeds[WorldIndex]);
	}
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	int32 NumFramesCompared = 0;
	const double ObserverFirstBeliefCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Box.Index, StartFrame, LastFrame, ENetPhysPass::First, NumFramesCompared);
	LogValue(TEXT("StampFrame"), StampFrame == INDEX_NONE ? -1 : StampFrame - StartFrame);
	LogValue(TEXT("ServerFrame"), ServerFrame == INDEX_NONE ? -1 : ServerFrame - StartFrame);
	LogValue(TEXT("OwnerFirstFrame"), OwnerFirstFrame == INDEX_NONE ? -1 : OwnerFirstFrame - StartFrame);
	LogValue(TEXT("ObserverFirstFrame"), ObserverFirstFrame == INDEX_NONE ? -1 : ObserverFirstFrame - StartFrame);
	LogValue(TEXT("ObserverLastFrame"), ObserverLastFrame == INDEX_NONE ? -1 : ObserverLastFrame - StartFrame);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("ObserverBoxFirstBeliefCm"), ObserverFirstBeliefCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), StampFrame != INDEX_NONE && ServerFrame != INDEX_NONE && FMath::IsNearlyEqual(EndSpeeds[ServerWorld], Speed, 1.0),
		FString::Printf(TEXT("the owner stamped the action and the server's box ends at %.1f cm/s upwards (%.0f cm/s expected: the action applied once)"), EndSpeeds[ServerWorld], Speed)))
	{
		return;
	}
	if (bJudgeObserver)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), ObserverLastFrame != INDEX_NONE && FMath::Abs(ObserverLastFrame - StampFrame) <= 1,
			FString::Printf(TEXT("the action is stamped for script frame %d; the observer's last belief has it on script frame %d, its first simulation on %d (the stamped frame within one step expected of its last belief)"),
				StampFrame - StartFrame, ObserverLastFrame == INDEX_NONE ? -1 : ObserverLastFrame - StartFrame, ObserverFirstFrame == INDEX_NONE ? -1 : ObserverFirstFrame - StartFrame));
		Check(*ConsumerStand::MakeId(Id, TEXT("2")), FMath::IsNearlyEqual(EndSpeeds[ObserverWorld], Speed, 1.0) && NumObserverResims <= 1,
			FString::Printf(TEXT("the observer's box ends at %.1f cm/s upwards after %d resimulations (%.0f cm/s after at most one expected: the action reaches it once, late, and one correction puts it on its frame)"), EndSpeeds[ObserverWorld], NumObserverResims, Speed));
		/** The box still travels when it is judged: held to the correction threshold, not to the rest rule. */
		CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("3")), Box, TEXT("box"), RestRule::ThresholdCm);
	}
	else
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), FMath::Abs(ServerFrame - StampFrame) <= 1,
			FString::Printf(TEXT("the action is stamped for script frame %d and changes the box's velocity on script frame %d on the server (the stamped frame within one step expected)"), StampFrame - StartFrame, ServerFrame - StartFrame));
		Check(*ConsumerStand::MakeId(Id, TEXT("2")), OwnerFirstFrame != INDEX_NONE && FMath::Abs(OwnerFirstFrame - StampFrame) <= 1 && FMath::IsNearlyEqual(EndSpeeds[OwnerWorld], Speed, 1.0) && NumOwnerResims == 0,
			FString::Printf(TEXT("the owner's first simulation has the action on script frame %d, its box ends at %.1f cm/s and it resimulated %d times (the stamped frame %d within one step, %.0f cm/s and no resimulation expected)"),
				OwnerFirstFrame == INDEX_NONE ? -1 : OwnerFirstFrame - StartFrame, EndSpeeds[OwnerWorld], NumOwnerResims, StampFrame - StartFrame, Speed));
	}
	HashScene(StartFrame, Character);
}

void FNetPhysConsumerCharacterSpec::RunBasedMovement(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bForcedResim)
{
	using namespace UE::NetPhysics::Tests;

	/** A predicted slab of 500 kg, 3 m square and half a metre high, lies on the floor; the character stands on its middle. */
	FNetPhysBodyId Character;
	FNetPhysBodyId Slab;
	if (!SetUpCharacter(MakeFixtureOptions(Context), FVector(0.0, 0.0, 50.0 + ConsumerStand::CharacterStandZ), [&Slab](IHost& Host)
	{
		FNetPhysBodyParams SlabParams;
		SlabParams.HalfExtent = FVector(150.0, 150.0, 25.0);
		SlabParams.MassKg = 500.0f;
		SlabParams.Location = FVector(0.0, 0.0, 26.0);
		Slab = Host.SpawnBody(SlabParams);
	}, Character))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	LogCharacter(TEXT("Start"), Character);
	const FVector CharacterStart = Host.GetCharacterState(Character, ServerWorld).Location;
	FNetPhysStateRow SlabStart;
	const bool bHasStart = ConsumerStand::FindLatestState(Recorder, ServerWorld, Slab, SlabStart);

	/** Every machine pushes the slab for a second with the same force on the same server frames. */
	const int32 PushFrame = Safe.PickFutureServerFrame(10);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Slab.Index;
	Push.Acceleration = FVector(1300.0, 0.0, 0.0);
	Push.StartServerFrame = PushFrame;
	Push.EndServerFrame = PushFrame + 30;
	Recorder.AddScriptedForce(Push);

	ConsumerStand::FRide Rides[ConsumerStand::NumWorlds];
	int32 NumFramesOffBase[ConsumerStand::NumWorlds] = { 0, 0, 0 };
	int32 NumOwnerResimsAtDisplace = 0;
	for (int32 FrameIndex = 0; FrameIndex < 150; ++FrameIndex)
	{
		if (bForcedResim && FrameIndex == 30)
		{
			/** The slab jumps 60 cm sideways on the owner alone, under the character's feet: the server's state puts it back by a resimulation. */
			NumOwnerResimsAtDisplace = Recorder.NumResims(OwnerWorld);
			Fixture.DisplaceOnClient(Slab, OwnerClient, FVector(0.0, 60.0, 0.0));
		}
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
		{
			const FNetPhysCharacterState State = Host.GetCharacterState(Character, WorldIndex);
			FNetPhysRenderedPose SlabPose;
			if (State.bExists && Host.GetRenderedPose(Slab, WorldIndex, SlabPose))
			{
				Rides[WorldIndex].AddSample(State.Location, SlabPose.Position);
				NumFramesOffBase[WorldIndex] += State.BaseBodyIndex == Slab.Index ? 0 : 1;
			}
		}
	}
	Watch.EndStage(Fixture, TEXT("ride"));
	Fixture.TickFrames(60);
	Watch.EndStage(Fixture, TEXT("tail"));
	LogCharacter(TEXT("End"), Character);

	FNetPhysStateRow SlabEnd;
	const double SlabTravelCm = bHasStart && ConsumerStand::FindLatestState(Recorder, ServerWorld, Slab, SlabEnd) ? SlabEnd.Position.X - SlabStart.Position.X : 0.0;
	const double CharacterTravelCm = Host.GetCharacterState(Character, ServerWorld).Location.X - CharacterStart.X;
	LogValue(TEXT("ServerSlabTravelCm"), SlabTravelCm);
	LogValue(TEXT("ServerCharacterTravelCm"), CharacterTravelCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), SlabTravelCm >= 50.0 && CharacterTravelCm >= 50.0, FString::Printf(TEXT("on the server the push took the slab %.1f cm and the character on it %.1f cm (50 cm or more of each expected)"), SlabTravelCm, CharacterTravelCm)))
	{
		return;
	}
	if (bForcedResim)
	{
		const int32 NumOwnerResimsAfterDisplace = Recorder.NumResims(OwnerWorld) - NumOwnerResimsAtDisplace;
		LogValue(TEXT("OwnerResimsAfterDisplace"), NumOwnerResimsAfterDisplace);
		if (!Check(*ConsumerStand::MakeId(Id, TEXT("Resim")), NumOwnerResimsAfterDisplace >= 1, FString::Printf(TEXT("the owner resimulated %d times after its slab was displaced (one or more expected)"), NumOwnerResimsAfterDisplace)))
		{
			return;
		}
	}
	bool bBasedAtEnd = true;
	double MaxSlipCm = 0.0;
	double MaxLiftCm = 0.0;
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		bBasedAtEnd &= Host.GetCharacterState(Character, WorldIndex).BaseBodyIndex == Slab.Index;
		LogValue(*ConsumerStand::MakeKey(TEXT("FramesOffBase"), WorldIndex), NumFramesOffBase[WorldIndex]);
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderSlipCm"), WorldIndex), Rides[WorldIndex].MaxSlipCm);
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderLiftCm"), WorldIndex), Rides[WorldIndex].MaxLiftCm);
		MaxSlipCm = FMath::Max(MaxSlipCm, Rides[WorldIndex].MaxSlipCm);
		MaxLiftCm = FMath::Max(MaxLiftCm, Rides[WorldIndex].MaxLiftCm);
	}
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), bBasedAtEnd, TEXT("at the end the character stands on the slab on the server, the owner and the observer"));
	/** The capsule is 34 cm round on a slab 150 cm to each side: 116 cm keeps all of it over the slab. */
	Check(*ConsumerStand::MakeId(Id, TEXT("2")), MaxSlipCm <= 116.0 && MaxLiftCm <= 10.0,
		FString::Printf(TEXT("as drawn, the character is at most %.1f cm from its first place on the slab and %.2f cm off its height over it, over server, owner and observer (at most 116 cm and 10 cm expected: the slab carries the character)"), MaxSlipCm, MaxLiftCm));
	CheckCharacterConverged(ConsumerStand::MakeId(Id, TEXT("3")), Character);
	if (RestRule::IsJudgedHere(Id))
	{
		CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("4")), Slab, TEXT("slab"));
	}
	CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("5")), Watch);
	HashScene(StartFrame, Character);
}

void FNetPhysConsumerCharacterSpec::RunDrivenInto(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	/** A predicted box of 100 kg rests 4 m from the standing character. */
	FNetPhysBodyId Character;
	FNetPhysBodyId Box;
	if (!SetUpCharacter(MakeFixtureOptions(Context), FVector(0.0, 0.0, ConsumerStand::CharacterStandZ), [&Box](IHost& Host)
	{
		FNetPhysBodyParams BoxParams;
		BoxParams.Location = FVector(-400.0, 0.0, 51.0);
		Box = Host.SpawnBody(BoxParams);
	}, Character))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	const FVector CharacterStart = Host.GetCharacterState(Character, ServerWorld).Location;

	/** Every machine drives the box at the character with the same force on the same server frames. */
	const int32 PushFrame = Safe.PickFutureServerFrame(10);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Box.Index;
	Push.Acceleration = FVector(1500.0, 0.0, 0.0);
	Push.StartServerFrame = PushFrame;
	Push.EndServerFrame = PushFrame + 20;
	Recorder.AddScriptedForce(Push);
	Fixture.TickFrames(90);
	Watch.EndStage(Fixture, TEXT("drive"));
	Fixture.TickFrames(90);
	Watch.EndStage(Fixture, TEXT("tail"));
	LogCharacter(TEXT("End"), Character);

	/** The box touches the capsule when its centre is 84 cm from the character's: half the box and the capsule's radius. */
	double MaxBoxX = -1.0e9;
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Box.Index);
	for (int32 ServerFrame = StartFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, Box.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			MaxBoxX = FMath::Max(MaxBoxX, Row.Position.X);
		}
	}
	LogValue(TEXT("ServerMaxBoxX"), MaxBoxX);
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerStand::MakeKey(TEXT("CharacterPushedCm"), WorldIndex), FVector::Dist(CharacterStart, Host.GetCharacterState(Character, WorldIndex).Location));
	}
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), MaxBoxX >= CharacterStart.X - 86.0, FString::Printf(TEXT("on the server the box's centre got to x %.1f (%.1f or more expected: the box reached the character's capsule)"), MaxBoxX, CharacterStart.X - 86.0)))
	{
		return;
	}
	CheckCharacterConverged(ConsumerStand::MakeId(Id, TEXT("1")), Character);
	CheckBodyConverged(ConsumerStand::MakeId(Id, TEXT("2")), Box, TEXT("box"));
	CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("3")), Watch);
	HashScene(StartFrame, Character);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
