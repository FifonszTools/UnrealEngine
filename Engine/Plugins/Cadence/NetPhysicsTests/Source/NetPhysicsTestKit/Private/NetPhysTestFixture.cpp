// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestFixture.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Engine/Engine.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestLog.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Templates/Function.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	static const TCHAR* HandshakeIntervalCVarName = TEXT("np2.TickOffsetUpdateIntervalTime");

	static Chaos::FPhysicsSolver* GetWorldSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}

	/** The environment passes of the Cadence test fixture are latched for the process and change what a driver built on it runs. */
	static FString FindSetEnvironmentPass()
	{
		static const TCHAR* PassNames[] = { TEXT("CADENCE_TEST_CVARS"), TEXT("CADENCE_COALESCE_PASS"), TEXT("CADENCE_RESIMSPREAD_PASS"), TEXT("CADENCE_VERSE_INPUT_RING") };
		for (const TCHAR* PassName : PassNames)
		{
			if (!FPlatformMisc::GetEnvironmentVariable(PassName).IsEmpty())
			{
				return PassName;
			}
		}
		return FString();
	}
}

FNetPhysScopedGWorld::FNetPhysScopedGWorld(UWorld* World)
{
	GWorld = World;
	const FWorldContext* Context = (World && GEngine) ? GEngine->GetWorldContextFromWorld(World) : nullptr;
	UE::SetPlayInEditorID(Context ? Context->PIEInstance : INDEX_NONE);
	GIsPlayInEditorWorld = Context && Context->WorldType == EWorldType::PIE;
}

FNetPhysFixture::FNetPhysFixture() = default;

FNetPhysFixture::~FNetPhysFixture()
{
	TearDown();
}

bool FNetPhysFixture::Report(const TCHAR* Id, bool bCondition, const FString& Message)
{
	return Checks ? Checks->Check(Id, bCondition, Message) : bCondition;
}

bool FNetPhysFixture::SetUp(INetPhysChecks& InChecks, const FNetPhysFixtureOptions& Options)
{
	const double StartSeconds = FPlatformTime::Seconds();
	TearDown();
	Checks = &InChecks;

	const FString EnvironmentPass = Private::FindSetEnvironmentPass();
	if (!Report(TEXT("Setup.Env"), EnvironmentPass.IsEmpty(), FString::Printf(TEXT("the environment variable %s is set; these cases run without the Cadence fixture passes"), *EnvironmentPass)))
	{
		return false;
	}

	const FName DriverName = Options.Driver.IsNone() ? GetStockDriverName() : Options.Driver;
	Driver = FNetPhysDriverRegistry::Get().Create(DriverName);
	if (!Report(TEXT("Setup.Driver"), Driver.IsValid(), FString::Printf(TEXT("no driver named %s is registered"), *DriverName.ToString())))
	{
		return false;
	}

	Settings.ApplyPhysicsSettings(Options.PhysicsSettings);
	Settings.SetFrameRatio(1);
	Settings.ApplyBaselineCVars();
	Driver->Configure(Settings);
	for (const FNetPhysCVarOverride& CVar : Options.CVars)
	{
		Settings.SetString(*CVar.Name, *CVar.Value);
	}
	/** Connecting runs plain ticks with no lag; a handshake completed in them would leave the client's lead short by the lag, so it starts with the first fixture tick. */
	const IConsoleVariable* HandshakeIntervalCVar = IConsoleManager::Get().FindConsoleVariable(Private::HandshakeIntervalCVarName, /*bTrackFrequentCalls*/ false);
	const int32 HandshakeInterval = HandshakeIntervalCVar ? HandshakeIntervalCVar->GetInt() : 0;
	Settings.SetInt(Private::HandshakeIntervalCVarName, 0);
	if (!Report(TEXT("Setup.Settings"), Settings.GetErrors().IsEmpty(), FString::Join(Settings.GetErrors(), TEXT("; "))))
	{
		return false;
	}

	StepSeconds = Options.PhysicsSettings.AsyncFixedTimeStepSize;
	FrameSeconds = Options.FrameSeconds > 0.0f ? Options.FrameSeconds : StepSeconds;
	LagFrames = Options.LagFrames;

	FNetPhysWorldOptions WorldOptions = Options.Worlds;
	if (!Options.Host.IsNone())
	{
		Host = FNetPhysHostRegistry::Get().Create(Options.Host);
		if (!Report(TEXT("Setup.Host"), Host.IsValid(), FString::Printf(TEXT("no host named %s is registered"), *Options.Host.ToString())))
		{
			Settings.SetInt(Private::HandshakeIntervalCVarName, HandshakeInterval);
			return false;
		}
		Host->PrepareWorlds(WorldOptions);
	}

	FString WorldsError;
	const bool bWorldsCreated = Driver->CreateWorlds(WorldOptions, Worlds, WorldsError);
	Settings.SetInt(Private::HandshakeIntervalCVarName, HandshakeInterval);
	if (!Report(TEXT("Setup.Worlds"), bWorldsCreated, WorldsError))
	{
		return false;
	}

	bTickOffsetAssignedDuringConnect = false;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds(); ++WorldIndex)
	{
		Frames.AddWorld(GetWorld(WorldIndex));
		Recorder.AddWorld(GetWorld(WorldIndex));
		AddWorldFrame();
	}
	for (int32 ClientIndex = 0; ClientIndex < NumClients(); ++ClientIndex)
	{
		bTickOffsetAssignedDuringConnect |= IsTickOffsetAssigned(ClientIndex);
	}
	for (int32 ClientIndex = 0; ClientIndex < Options.ClientFrameRatios.Num() && ClientIndex < NumClients(); ++ClientIndex)
	{
		if (Options.ClientFrameRatios[ClientIndex] != 1)
		{
			SetWorldFrameRatio(GetClientWorldIndex(ClientIndex), Options.ClientFrameRatios[ClientIndex]);
		}
	}
	CheckWorldsAreAsAsked(Options);
	bStandalone = Options.Worlds.bStandalone;
	if (bStandalone)
	{
		const UWorld* StandaloneWorld = GetServerWorld();
		const bool bIsStandalone = StandaloneWorld != nullptr && StandaloneWorld->GetNetMode() == NM_Standalone && NumClients() == 0 && GetLocalPlayerController(ServerWorldIndex) != nullptr;
		Report(TEXT("Setup.Standalone"), bIsStandalone, TEXT("the one world is not a standalone world with a local player's controller and no client"));
	}

	if (Host.IsValid())
	{
		Host->Initialize(*this);
	}

	UE_LOGF(LogNetPhysicsTests, Log, "FixtureSetUp Driver=%ls Clients=%d Seconds=%.3f TickOffsetAssignedDuringConnect=%d",
		*DriverName.ToString(), NumClients(), FPlatformTime::Seconds() - StartSeconds, bTickOffsetAssignedDuringConnect ? 1 : 0);
	return true;
}

void FNetPhysFixture::CheckWorldsAreAsAsked(const FNetPhysFixtureOptions& Options)
{
	const bool bAskedForFixedStep = Options.bExpectFixedStep.Get(Options.PhysicsSettings.bTickPhysicsAsync);
	const bool bAskedForCallback = Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction || Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsHistoryCapture;

	bool bFixedStepAsAsked = UsesFixedStep(GetServerWorld()) == bAskedForFixedStep;
	bool bCallbackAsAsked = HasRewindCallback(GetServerWorld()) == bAskedForCallback;
	for (int32 ClientIndex = 0; ClientIndex < NumClients(); ++ClientIndex)
	{
		bFixedStepAsAsked &= UsesFixedStep(GetClientWorld(ClientIndex)) == bAskedForFixedStep;
		bCallbackAsAsked &= HasRewindCallback(GetClientWorld(ClientIndex)) == bAskedForCallback;
	}
	Report(TEXT("Setup.FixedStep"), bFixedStepAsAsked, FString::Printf(TEXT("a solver does not step as the settings asked (fixed step asked: %d)"), bAskedForFixedStep ? 1 : 0));
	Report(TEXT("Setup.Callback"), bCallbackAsAsked, FString::Printf(TEXT("a solver's rewind callback is not as the settings asked (callback asked: %d)"), bAskedForCallback ? 1 : 0));
}

void FNetPhysFixture::TearDown()
{
	const double StartSeconds = FPlatformTime::Seconds();
	const bool bHadWorlds = Worlds.TestWorlds != nullptr;
	if (Host.IsValid())
	{
		Host->Shutdown();
	}
	Recorder.Reset();
	Frames.Reset();
	StatusSummaries.Reset();
	if (Driver.IsValid())
	{
		Driver->DestroyWorlds(Worlds);
	}
	if (Host.IsValid())
	{
		Host->OnWorldsDestroyed();
		Host.Reset();
	}
	Worlds = FNetPhysWorlds();
	WorldFrames.Reset();
	TickCadences.Reset();
	WorldCVars.Reset();
	if (WorldTickStartHandle.IsValid())
	{
		FWorldDelegates::OnWorldTickStart.Remove(WorldTickStartHandle);
		FWorldDelegates::OnWorldTickEnd.Remove(WorldTickEndHandle);
		WorldTickStartHandle.Reset();
		WorldTickEndHandle.Reset();
	}
	WorldFrameRatios.Reset();
	FrameRatioReads.Reset();
	bLeaveFrameRatioAfterTick = false;
	Driver.Reset();
	Settings.RestoreAll();
	Checks = nullptr;
	EngineFrame = 0;
	LagFrames = 0;
	bTickOffsetAssignedDuringConnect = false;
	bStandalone = false;
	if (bHadWorlds)
	{
		UE_LOGF(LogNetPhysicsTests, Log, "FixtureTearDown Seconds=%.3f", FPlatformTime::Seconds() - StartSeconds);
	}
}

void FNetPhysFixture::TickFrames(int32 NumEngineFrames)
{
	if (!Driver.IsValid() || Worlds.TestWorlds == nullptr)
	{
		return;
	}
	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		for (int32 WorldIndex = 0; WorldIndex < WorldFrames.Num(); ++WorldIndex)
		{
			const FTickCadence Cadence = TickCadences.IsValidIndex(WorldIndex) ? TickCadences[WorldIndex] : FTickCadence();
			WorldFrames[WorldIndex].NumTicks = (EngineFrame % Cadence.FramePeriod == Cadence.Phase) ? Cadence.TicksPerFrame : 0;
		}
		FNetPhysFrameTimes Times;
		Times.Server = WorldFrames[ServerWorldIndex];
		Times.Clients.Append(WorldFrames.GetData() + 1, WorldFrames.Num() - 1);
		if (Host.IsValid())
		{
			Host->OnBeforeFrame();
		}
		TrackBodies();
		Driver->TickFrame(Worlds, Times);
		++EngineFrame;
		Frames.SampleGameThread(EngineFrame);
		PollStatuses();
	}
}

void FNetPhysFixture::AddWorldFrame()
{
	FNetPhysWorldFrame& WorldFrame = WorldFrames.AddDefaulted_GetRef();
	WorldFrame.Seconds = FrameSeconds;
	WorldFrame.SendDelayFrames = LagFrames;
}

void FNetPhysFixture::SetFrameSeconds(int32 WorldIndex, float Seconds)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		WorldFrames[WorldIndex].Seconds = Seconds;
	}
}

float FNetPhysFixture::GetFrameSeconds(int32 WorldIndex) const
{
	return WorldFrames.IsValidIndex(WorldIndex) ? WorldFrames[WorldIndex].Seconds : FrameSeconds;
}

void FNetPhysFixture::SetTickCadence(int32 WorldIndex, int32 TicksPerFrame, int32 FramePeriod)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		TickCadences.SetNum(FMath::Max(TickCadences.Num(), WorldIndex + 1));
		TickCadences[WorldIndex] = FTickCadence{ FMath::Max(TicksPerFrame, 0), FMath::Max(FramePeriod, 1) };
	}
}

void FNetPhysFixture::SetTickCadencePhase(int32 WorldIndex, int32 Phase)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		TickCadences.SetNum(FMath::Max(TickCadences.Num(), WorldIndex + 1));
		TickCadences[WorldIndex].Phase = FMath::Clamp(Phase, 0, TickCadences[WorldIndex].FramePeriod - 1);
	}
}

void FNetPhysFixture::SetLagFrames(int32 WorldIndex, uint32 NumFrames)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		WorldFrames[WorldIndex].SendDelayFrames = NumFrames;
	}
}

void FNetPhysFixture::SetDropPackets(int32 WorldIndex, bool bDropPackets)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		/** The loss emulation draws a random number per packet and lets a packet through when it draws exactly 1; a fixed seed makes every run draw the same. */
		if (bDropPackets && !WorldFrames[WorldIndex].bDropPackets)
		{
			FMath::RandInit(0x4E505431);
		}
		WorldFrames[WorldIndex].bDropPackets = bDropPackets;
	}
}

void FNetPhysFixture::SetDropIncomingPackets(int32 WorldIndex, bool bDropPackets)
{
#if DO_ENABLE_NET_TEST
	const UWorld* World = GetWorld(WorldIndex);
	if (UNetDriver* NetDriver = World ? World->GetNetDriver() : nullptr)
	{
		/** The loss emulation lets a packet through when it draws exactly 1, so the draws start from a fixed seed, as for packets sent. */
		if (bDropPackets && NetDriver->PacketSimulationSettings.PktIncomingLoss == 0)
		{
			FMath::RandInit(0x4E505432);
		}
		NetDriver->PacketSimulationSettings.PktIncomingLoss = bDropPackets ? 100 : 0;
		NetDriver->OnPacketSimulationSettingsChanged();
	}
#endif
}

void FNetPhysFixture::SetWorldCVar(int32 WorldIndex, const TCHAR* Name, const TCHAR* Value)
{
	const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
	if (!Report(TEXT("Setup.WorldCVar"), CVar != nullptr && WorldFrames.IsValidIndex(WorldIndex), FString::Printf(TEXT("console variable %s does not exist, or the fixture has no world %d"), Name, WorldIndex)))
	{
		return;
	}
	CA_ASSUME(CVar != nullptr);
	if (FWorldCVar* Existing = WorldCVars.FindByPredicate([WorldIndex, Name](const FWorldCVar& Entry) { return Entry.WorldIndex == WorldIndex && Entry.Name == Name; }))
	{
		Existing->Value = Value;
		return;
	}
	const FWorldCVar* OtherWorld = WorldCVars.FindByPredicate([Name](const FWorldCVar& Entry) { return Entry.Name == Name; });
	FWorldCVar NewEntry;
	NewEntry.WorldIndex = WorldIndex;
	NewEntry.Name = Name;
	NewEntry.Value = Value;
	NewEntry.ValueElsewhere = OtherWorld ? OtherWorld->ValueElsewhere : CVar->GetString();
	/** Through the settings scope, so the variable is put back when the fixture goes. */
	const bool bSet = Settings.SetString(Name, *NewEntry.ValueElsewhere);
	Report(TEXT("Setup.WorldCVar"), bSet, FString::Join(Settings.GetErrors(), TEXT("; ")));
	WorldCVars.Add(MoveTemp(NewEntry));
	InstallWorldTickHooks(WorldIndex);
}

void FNetPhysFixture::InstallWorldTickHooks(int32 WorldIndex)
{
	WorldFrames[WorldIndex].OnBeforeTick = [this, WorldIndex]() { BeginWorldTick(WorldIndex); };
	WorldFrames[WorldIndex].OnAfterTick = [this, WorldIndex]() { EndWorldTick(WorldIndex); };
}

void FNetPhysFixture::BeginWorldTick(int32 WorldIndex)
{
	if (WorldFrameRatios.IsValidIndex(WorldIndex))
	{
		if (WorldFrameRatios[WorldIndex] > 1)
		{
			ApplyWorldStep(WorldIndex);
		}
		UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(WorldFrameRatios[WorldIndex]);
	}
	ApplyWorldCVars(WorldIndex, /*bTickBegins*/ true);
}

void FNetPhysFixture::EndWorldTick(int32 WorldIndex)
{
	ApplyWorldCVars(WorldIndex, /*bTickBegins*/ false);
	if (WorldFrameRatios.IsValidIndex(WorldIndex) && !bLeaveFrameRatioAfterTick)
	{
		UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(1);
	}
}

bool FNetPhysFixture::SetWorldFrameRatio(int32 WorldIndex, int32 Ratio)
{
	if (!Driver.IsValid() || !Driver->SupportsWorldFrameRatio())
	{
		UE_LOGF(LogNetPhysicsTests, Error, "the %ls driver cannot do SetWorldFrameRatio", Driver.IsValid() ? *Driver->GetName().ToString() : TEXT("missing"));
		return false;
	}
	const Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(GetWorld(WorldIndex));
	const bool bCanStep = WorldFrames.IsValidIndex(WorldIndex) && Ratio >= 1 && Ratio <= UE::NetworkPhysicsUtils::MaxNetworkPhysicsFrameRatio
		&& Solver != nullptr && Solver->IsUsingFixedDt() && !WorldFrames[WorldIndex].bLeaveStepsInFlight;
	if (!Report(TEXT("Setup.FrameRatio"), bCanStep, FString::Printf(TEXT("world %d cannot step at a frame ratio of %d: the ratio is 1 to %d and the world needs a solver with a fixed step whose steps the driver waits for"),
		WorldIndex, Ratio, UE::NetworkPhysicsUtils::MaxNetworkPhysicsFrameRatio)))
	{
		return false;
	}
	if (WorldFrameRatios.IsEmpty())
	{
		WorldTickStartHandle = FWorldDelegates::OnWorldTickStart.AddRaw(this, &FNetPhysFixture::ReadFrameRatioInTick);
		WorldTickEndHandle = FWorldDelegates::OnWorldTickEnd.AddRaw(this, &FNetPhysFixture::ReadFrameRatioInTick);
		/** Through the settings scope, so the process-wide ratio is put back when the fixture goes, also when a world's ratio was left in place after its tick. */
		Settings.SetFrameRatio(UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio());
		/** Set with the ratio, as the engine asks: what a client moves a replication target between two server frames by. */
		Settings.SetServerDeltaTime(StepSeconds);
	}
	while (WorldFrameRatios.Num() < WorldFrames.Num())
	{
		WorldFrameRatios.Add(1);
	}
	WorldFrameRatios[WorldIndex] = Ratio;
	Frames.SetWorldFrameRatio(WorldIndex, Ratio);
	Recorder.SetWorldFrameRatio(WorldIndex, Ratio);
	ApplyWorldStep(WorldIndex);
	InstallWorldTickHooks(WorldIndex);

	const float WorldStepSeconds = GetWorldStepSeconds(WorldIndex);
	UPhysicsSettings* PhysicsSettings = UPhysicsSettings::Get();
	if (PhysicsSettings->MaxPhysicsDeltaTime > UE_SMALL_NUMBER && PhysicsSettings->MaxPhysicsDeltaTime < WorldStepSeconds)
	{
		/** One frame of the slowest world has to fit under the process-wide cap; the settings scope puts the cap back. */
		PhysicsSettings->MaxPhysicsDeltaTime = WorldStepSeconds;
	}
	const float ServerFrameSeconds = WorldFrames[ServerWorldIndex].Seconds;
	const int32 FramePeriod = FMath::RoundToInt32(WorldStepSeconds / ServerFrameSeconds);
	if (FramePeriod >= 1 && FMath::IsNearlyEqual(static_cast<float>(FramePeriod) * ServerFrameSeconds, WorldStepSeconds, 1.e-6f))
	{
		SetFrameSeconds(WorldIndex, WorldStepSeconds);
		SetTickCadence(WorldIndex, 1, FramePeriod);
	}
	return true;
}

int32 FNetPhysFixture::GetWorldFrameRatio(int32 WorldIndex) const
{
	return WorldFrameRatios.IsValidIndex(WorldIndex) ? WorldFrameRatios[WorldIndex] : 1;
}

float FNetPhysFixture::GetWorldStepSeconds(int32 WorldIndex) const
{
	return static_cast<float>(GetWorldFrameRatio(WorldIndex)) * StepSeconds;
}

void FNetPhysFixture::ApplyWorldStep(int32 WorldIndex)
{
	Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(GetWorld(WorldIndex));
	const Chaos::FReal WorldStepSeconds = static_cast<Chaos::FReal>(GetWorldStepSeconds(WorldIndex));
	if (Solver != nullptr && Solver->IsUsingFixedDt() && Solver->GetAsyncDeltaTime() != WorldStepSeconds)
	{
		Solver->EnableAsyncMode(WorldStepSeconds);
	}
}

void FNetPhysFixture::RunAsWorld(int32 WorldIndex, TFunctionRef<void()> Body)
{
	if (WorldFrameRatios.IsEmpty())
	{
		Body();
		return;
	}
	const int32 RatioBetweenTicks = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
	UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(GetWorldFrameRatio(WorldIndex));
	Body();
	UE::NetworkPhysicsUtils::SetNetworkPhysicsFrameRatio(RatioBetweenTicks);
}

void FNetPhysFixture::ReadFrameRatioInTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds(); ++WorldIndex)
	{
		if (GetWorld(WorldIndex) != World)
		{
			continue;
		}
		FrameRatioReads.SetNum(FMath::Max(FrameRatioReads.Num(), WorldIndex + 1));
		FNetPhysFrameRatioReads& Reads = FrameRatioReads[WorldIndex];
		Reads.LastRatioRead = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
		++Reads.NumReads;
		Reads.NumOtherThanWorldRatio += (Reads.LastRatioRead != GetWorldFrameRatio(WorldIndex)) ? 1 : 0;
	}
}

FNetPhysFrameRatioReads FNetPhysFixture::GetFrameRatioReads(int32 WorldIndex) const
{
	return FrameRatioReads.IsValidIndex(WorldIndex) ? FrameRatioReads[WorldIndex] : FNetPhysFrameRatioReads();
}

void FNetPhysFixture::ApplyWorldCVars(int32 WorldIndex, bool bTickBegins)
{
	for (const FWorldCVar& Entry : WorldCVars)
	{
		if (Entry.WorldIndex == WorldIndex)
		{
			Settings.SetString(*Entry.Name, bTickBegins ? *Entry.Value : *Entry.ValueElsewhere);
		}
	}
}

void FNetPhysFixture::SetLeaveStepsInFlight(int32 WorldIndex, bool bLeave)
{
	if (WorldFrames.IsValidIndex(WorldIndex))
	{
		WorldFrames[WorldIndex].bLeaveStepsInFlight = bLeave;
	}
}

int32 FNetPhysFixture::AddClient(int32 MaxEngineFrames)
{
	if (!Driver.IsValid() || Worlds.TestWorlds == nullptr)
	{
		return INDEX_NONE;
	}
	FString Error;
	const bool bBegan = Driver->BeginConnectClient(Worlds, Error);
	if (!Report(TEXT("Setup.Join"), bBegan, Error))
	{
		return INDEX_NONE;
	}
	const int32 ClientIndex = NumClients() - 1;
	AddWorldFrame();
	const bool bConnected = TickUntil([this, ClientIndex]() { return Driver->IsClientConnected(Worlds, ClientIndex); }, MaxEngineFrames);
	if (!Report(TEXT("Setup.Join"), bConnected, FString::Printf(TEXT("client %d had no player controller of its own after %d engine frames"), ClientIndex, MaxEngineFrames)))
	{
		return INDEX_NONE;
	}
	Driver->FinishConnectClient(Worlds, ClientIndex);
	Frames.AddWorld(GetClientWorld(ClientIndex));
	Recorder.AddWorld(GetClientWorld(ClientIndex));
	return ClientIndex;
}

bool FNetPhysFixture::TickUntil(TFunctionRef<bool()> Predicate, int32 MaxEngineFrames)
{
	for (int32 Index = 0; Index < MaxEngineFrames; ++Index)
	{
		TickFrames(1);
		if (Predicate())
		{
			return true;
		}
	}
	return false;
}

bool FNetPhysFixture::TickPhysicsFrames(int32 NumServerSteps)
{
	const UWorld* ServerWorld = GetServerWorld();
	const int32 TargetFrame = GetSolverFrame(ServerWorld) + NumServerSteps;
	/** The server steps once per frame at the default frame time; the limit leaves room for a frame time below the step. */
	const int32 MaxEngineFrames = NumServerSteps * 4 + 16;
	const bool bReached = TickUntil([ServerWorld, TargetFrame]() { return GetSolverFrame(ServerWorld) >= TargetFrame; }, MaxEngineFrames);
	return Report(TEXT("Setup.Steps"), bReached, FString::Printf(TEXT("the server solver did not run %d steps in %d engine frames"), NumServerSteps, MaxEngineFrames));
}

bool FNetPhysFixture::TickUntilSynced(int32 MaxEngineFrames)
{
	const bool bSynced = TickUntil([this]()
	{
		bool bAllAssigned = NumClients() > 0;
		for (int32 ClientIndex = 0; ClientIndex < NumClients(); ++ClientIndex)
		{
			bAllAssigned &= IsTickOffsetAssigned(ClientIndex);
		}
		return bAllAssigned;
	}, MaxEngineFrames);
	return Report(TEXT("Setup.Synced"), bSynced, FString::Printf(TEXT("not every client had its tick offset after %d engine frames"), MaxEngineFrames));
}

bool FNetPhysFixture::TickUntilBodiesReplicated(int32 MaxEngineFrames)
{
	const bool bReplicated = AreBodiesReplicated() || TickUntil([this]() { return AreBodiesReplicated(); }, MaxEngineFrames);
	/** One more frame, so every world has recorded every body at least once. */
	TickFrames(1);
	return Report(TEXT("Setup.Bodies"), bReplicated, FString::Printf(TEXT("not every body had a physics object in every world after %d engine frames"), MaxEngineFrames));
}

bool FNetPhysFixture::AreBodiesReplicated() const
{
	if (!Host.IsValid())
	{
		return false;
	}
	bool bAllReplicated = true;
	for (int32 BodyIndex = 0; BodyIndex < Host->NumBodies(); ++BodyIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds(); ++WorldIndex)
		{
			bAllReplicated &= Host->GetPhysicsObject(FNetPhysBodyId{ BodyIndex }, WorldIndex) != nullptr;
		}
	}
	return bAllReplicated;
}

void FNetPhysFixture::TrackBodies()
{
	if (!Host.IsValid())
	{
		return;
	}
	for (int32 BodyIndex = 0; BodyIndex < Host->NumBodies(); ++BodyIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < NumWorlds(); ++WorldIndex)
		{
			Recorder.SetBody(WorldIndex, BodyIndex, Host->GetPhysicsObject(FNetPhysBodyId{ BodyIndex }, WorldIndex));
		}
	}
}

void FNetPhysFixture::PollStatuses()
{
	if (!Host.IsValid())
	{
		return;
	}
	StatusSummaries.SetNum(NumClients());
	for (int32 ClientIndex = 0; ClientIndex < NumClients(); ++ClientIndex)
	{
		TArray<FNetPhysBodyStatusSummary>& ClientSummaries = StatusSummaries[ClientIndex];
		ClientSummaries.SetNum(Host->NumBodies());
		for (int32 BodyIndex = 0; BodyIndex < Host->NumBodies(); ++BodyIndex)
		{
			FNetPhysBodyStatus Status;
			if (!Host->GetStatus(FNetPhysBodyId{ BodyIndex }, ClientIndex, Status))
			{
				continue;
			}
			FNetPhysBodyStatusSummary& Summary = ClientSummaries[BodyIndex];
			const FNetPhysBodyStatus& Last = Summary.Last;
			const bool bChanged = Summary.NumPolls == 0 || Last.bHasReplicationTarget != Status.bHasReplicationTarget || Last.EffectiveMode != Status.EffectiveMode
				|| Last.FallbackReason != Status.FallbackReason || Last.LastResult != Status.LastResult;
			if (bChanged)
			{
				UE_LOGF(LogNetPhysicsTests, Log, "Status EngineFrame=%d Client=%d Body=%d Target=%d Requested=%d Effective=%d Fallback=%d Result=%d", EngineFrame, ClientIndex, BodyIndex,
					Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.RequestedMode), static_cast<int32>(Status.EffectiveMode), static_cast<int32>(Status.FallbackReason), static_cast<int32>(Status.LastResult));
			}
			++Summary.NumPolls;
			if (Status.bHasReplicationTarget)
			{
				++Summary.NumPollsWithTarget;
				Summary.EffectiveModesSeen |= FNetPhysBodyStatusSummary::GetModeBit(Status.EffectiveMode);
				Summary.FallbackReasonsSeen |= 1u << static_cast<uint32>(Status.FallbackReason);
				Summary.ResultsSeen |= 1u << static_cast<uint32>(Status.LastResult);
			}
			Summary.Last = Status;
		}
	}
}

FNetPhysBodyStatusSummary FNetPhysFixture::GetStatusSummary(FNetPhysBodyId Body, int32 ClientIndex) const
{
	if (StatusSummaries.IsValidIndex(ClientIndex) && StatusSummaries[ClientIndex].IsValidIndex(Body.Index))
	{
		return StatusSummaries[ClientIndex][Body.Index];
	}
	return FNetPhysBodyStatusSummary();
}

void FNetPhysFixture::ResetStatusSummaries()
{
	StatusSummaries.Reset();
}

void FNetPhysFixture::DisplaceOnClient(FNetPhysBodyId Body, int32 ClientIndex, const FVector& Delta)
{
	TrackBodies();
	Recorder.DisplaceBody(GetClientWorldIndex(ClientIndex), Body.Index, Delta);
}

void FNetPhysFixture::PerturbOnClient(FNetPhysBodyId Body, int32 ClientIndex, const FNetPhysPerturbation& Perturbation)
{
	TrackBodies();
	Recorder.PerturbBody(GetClientWorldIndex(ClientIndex), Body.Index, Perturbation);
}

void FNetPhysFixture::RequestResim(FNetPhysBodyId Body, int32 ClientIndex, int32 Depth)
{
	TrackBodies();
	const int32 WorldIndex = GetClientWorldIndex(ClientIndex);
	Recorder.RequestResim(WorldIndex, Body.Index, GetUpcomingServerFrame(WorldIndex) - Depth * GetWorldFrameRatio(WorldIndex));
}

void FNetPhysFixture::DisconnectClient(int32 ClientIndex)
{
	UWorld* ClientWorld = GetClientWorld(ClientIndex);
	UNetDriver* NetDriver = ClientWorld ? ClientWorld->GetNetDriver() : nullptr;
	if (NetDriver == nullptr || NetDriver->ServerConnection == nullptr)
	{
		return;
	}
	{
		FNetPhysScopedGWorld ClientGWorld(ClientWorld);
		NetDriver->ServerConnection->Close();
	}
	SetTickCadence(GetClientWorldIndex(ClientIndex), 0, 1);
}

int32 FNetPhysFixture::GetUpcomingServerFrame(int32 WorldIndex) const
{
	const int32 SolverFrame = GetSolverFrame(GetWorld(WorldIndex));
	if (WorldIndex == ServerWorldIndex)
	{
		return SolverFrame;
	}
	const APlayerController* PlayerController = GetClientPlayerController(WorldIndex - 1);
	return SolverFrame * GetWorldFrameRatio(WorldIndex) + (PlayerController ? PlayerController->GetNetworkPhysicsTickOffset() : 0);
}

int32 FNetPhysFixture::GetTickOffset(int32 WorldIndex) const
{
	const APlayerController* PlayerController = (WorldIndex == ServerWorldIndex) ? nullptr : GetClientPlayerController(WorldIndex - 1);
	return PlayerController ? PlayerController->GetNetworkPhysicsTickOffset() : 0;
}

int32 FNetPhysFixture::LocalToServerFrame(int32 WorldIndex, int32 LocalFrame) const
{
	return LocalFrame * GetWorldFrameRatio(WorldIndex) + GetTickOffset(WorldIndex);
}

int32 FNetPhysFixture::ServerToLocalFrame(int32 WorldIndex, int32 ServerFrame) const
{
	const int32 Ratio = GetWorldFrameRatio(WorldIndex);
	const int32 Numerator = ServerFrame - GetTickOffset(WorldIndex);
	return (Numerator >= 0) ? (Numerator / Ratio) : -((-Numerator + Ratio - 1) / Ratio);
}

UWorld* FNetPhysFixture::GetWorld(int32 WorldIndex) const
{
	return WorldIndex == ServerWorldIndex ? GetServerWorld() : GetClientWorld(WorldIndex - 1);
}

int32 FNetPhysFixture::NumWorlds() const
{
	return Worlds.TestWorlds ? 1 + NumClients() : 0;
}

int32 FNetPhysFixture::GetClientId(int32 ClientIndex) const
{
	return Worlds.ClientIds.IsValidIndex(ClientIndex) ? Worlds.ClientIds[ClientIndex] : INDEX_NONE;
}

UWorld* FNetPhysFixture::GetServerWorld() const
{
	return Worlds.TestWorlds ? Worlds.TestWorlds->Server.GetWorld() : nullptr;
}

UWorld* FNetPhysFixture::GetClientWorld(int32 ClientIndex) const
{
	if (Worlds.TestWorlds == nullptr || !Worlds.ClientIds.IsValidIndex(ClientIndex))
	{
		return nullptr;
	}
	const int32 ClientId = Worlds.ClientIds[ClientIndex];
	return Worlds.TestWorlds->Clients.IsValidIndex(ClientId) ? Worlds.TestWorlds->Clients[ClientId].GetWorld() : nullptr;
}

int32 FNetPhysFixture::NumClients() const
{
	return Worlds.ClientIds.Num();
}

APlayerController* FNetPhysFixture::GetClientPlayerController(int32 ClientIndex) const
{
	const UWorld* World = GetClientWorld(ClientIndex);
	return World ? World->GetFirstPlayerController() : nullptr;
}

APlayerController* FNetPhysFixture::GetServerPlayerController(int32 ClientIndex) const
{
	const int32 ClientId = GetClientId(ClientIndex);
	return (Worlds.TestWorlds != nullptr && ClientId != INDEX_NONE) ? Worlds.TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId)) : nullptr;
}

APlayerController* FNetPhysFixture::GetLocalPlayerController(int32 WorldIndex) const
{
	const UWorld* World = GetWorld(WorldIndex);
	if (World == nullptr)
	{
		return nullptr;
	}
	for (FConstPlayerControllerIterator Iterator = World->GetPlayerControllerIterator(); Iterator; ++Iterator)
	{
		APlayerController* PlayerController = Iterator->Get();
		if (PlayerController != nullptr && PlayerController->IsLocalController())
		{
			return PlayerController;
		}
	}
	return nullptr;
}

bool FNetPhysFixture::IsTickOffsetAssigned(int32 ClientIndex) const
{
	const APlayerController* PlayerController = GetClientPlayerController(ClientIndex);
	return PlayerController != nullptr && PlayerController->GetNetworkPhysicsTickOffsetAssigned();
}

bool FNetPhysFixture::HasRewindCallback(const UWorld* World)
{
	const Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(World);
	return Solver != nullptr && Solver->GetRewindCallback() != nullptr;
}

bool FNetPhysFixture::HasRewindData(const UWorld* World)
{
	const Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(World);
	return Solver != nullptr && Solver->GetRewindData() != nullptr;
}

bool FNetPhysFixture::UsesFixedStep(const UWorld* World)
{
	const Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(World);
	return Solver != nullptr && Solver->IsUsingFixedDt();
}

int32 FNetPhysFixture::GetSolverFrame(const UWorld* World)
{
	Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(World);
	return Solver ? Solver->GetCurrentFrame() : INDEX_NONE;
}

int32 FNetPhysFixture::GetRewindCapacity(const UWorld* World)
{
	const Chaos::FPhysicsSolver* Solver = Private::GetWorldSolver(World);
	const Chaos::FRewindData* RewindData = Solver ? Solver->GetRewindData() : nullptr;
	return RewindData ? RewindData->Capacity() : 0;
}

FNetPhysDriverCapabilities FNetPhysFixture::GetDriverCapabilities() const
{
	return Driver.IsValid() ? Driver->GetCapabilities() : FNetPhysDriverCapabilities();
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
