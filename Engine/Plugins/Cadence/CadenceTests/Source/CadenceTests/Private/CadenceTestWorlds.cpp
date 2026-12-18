// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Cadence/CadenceSubsystem.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/InputSettings.h"
#include "GameFramework/PlayerInput.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AutomationTest.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VersePredictsTypes.h"
#include "WorldTickDriver.h"

DEFINE_LOG_CATEGORY_STATIC(LogCadenceTestWorlds, Log, All);

namespace UE::Cadence::Tests
{

FScopedGWorld::FScopedGWorld(UWorld* World)
{
	GWorld = World;
	const FWorldContext* Context = (World && GEngine) ? GEngine->GetWorldContextFromWorld(World) : nullptr;
	UE::SetPlayInEditorID(Context ? Context->PIEInstance : INDEX_NONE);
	GIsPlayInEditorWorld = Context && Context->WorldType == EWorldType::PIE;
}

FScopedCVars::~FScopedCVars()
{
	RestoreAll();
}

void FScopedCVars::SetInt(const TCHAR* Name, int32 Value)
{
	Set(Name, *FString::FromInt(Value));
}

void FScopedCVars::SetString(const TCHAR* Name, const TCHAR* Value)
{
	Set(Name, Value);
}

void FScopedCVars::Set(const TCHAR* Name, const TCHAR* Value)
{
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
	if (!CVar)
	{
		/** An error on the running test itself, so it fails where log errors are not captured too: a spec that sets a variable that no longer exists tests something else than it says. */
		if (FAutomationTestBase* Test = FAutomationTestFramework::Get().GetCurrentTest())
		{
			Test->AddError(FString::Printf(TEXT("FScopedCVars: the console variable %s does not exist"), Name));
		}
		else
		{
			UE_LOGF(LogCadenceTestWorlds, Error, "FScopedCVars: the console variable %ls does not exist", Name);
		}
		return;
	}
	const EConsoleVariableFlags SetPriority = GetSetPriority(*CVar);
	if (!Saved.ContainsByPredicate([Name](const FSaved& Entry) { return Entry.Name == Name; }))
	{
		Saved.Add({ Name, CVar->GetString(), static_cast<EConsoleVariableFlags>(static_cast<uint32>(CVar->GetFlags()) & ECVF_SetByMask), SetPriority });
	}
	CVar->Set(Value, SetPriority);
}

EConsoleVariableFlags FScopedCVars::GetSetPriority(const IConsoleVariable& CVar)
{
	// The priority it was last set at, and at least code priority: high enough to override whoever set it, and never higher, so code that
	// sets it at code priority after the restore still can (a console-priority set would pin it for the rest of the session).
	const uint32 Current = static_cast<uint32>(CVar.GetFlags()) & ECVF_SetByMask;
	return static_cast<EConsoleVariableFlags>(FMath::Max(Current, static_cast<uint32>(ECVF_SetByCode)));
}

void FScopedCVars::RestoreAll()
{
	for (int32 Index = Saved.Num() - 1; Index >= 0; --Index)
	{
		const FSaved& Entry = Saved[Index];
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*Entry.Name, /*bTrackFrequentCalls*/ false);
		if (CVar == nullptr)
		{
			continue;
		}
		// Set raised the priority: remove its entry, so the cvar falls back to the value and priority it had and lower-priority
		// settings (project settings, device profiles, scalability) still apply afterwards. Whatever is left wins, including a value set
		// at a higher priority (the console) while it was overridden.
		if (static_cast<uint32>(Entry.SetPriority) > static_cast<uint32>(Entry.Priority))
		{
			CVar->Unset(Entry.SetPriority);
			continue;
		}
		CVar->Set(*Entry.Value, Entry.SetPriority);
	}
	Saved.Reset();
}

const TCHAR* LexToString(ECadenceMode Mode)
{
	switch (Mode)
	{
	case ECadenceMode::FixedTick: return TEXT("FixedTick");
	case ECadenceMode::VariableTick: return TEXT("VariableTick");
	default: return TEXT("Off");
	}
}

void ApplyCadenceCVars(FScopedCVars& CVars, ECadenceMode Mode, ECadenceTestProfile Profile)
{
	static const TPair<const TCHAR*, int32> FixedTick[] = {
		{ TEXT("cadence.Enable"), 1 }, { TEXT("cadence.FrameModel"), 0 }, { TEXT("cadence.Input.Enable"), 1 },
		{ TEXT("cadence.Input.FilterBySubscription"), 0 }, { TEXT("cadence.ClientPrediction"), 1 }, { TEXT("cadence.CoupledPhysics"), 1 },
		{ TEXT("cadence.Resim.Coalescing.Enable"), 0 }, { TEXT("cadence.Perf.FrameBudgetMs"), 0 },
		{ TEXT("cadence.Resim.ResimSpread.Enable"), 0 }, { TEXT("cadence.Debug.SlowFrameFromDelta"), 1 }, { TEXT("cadence.Perf.SlowFrameMs"), 50 },
		{ TEXT("cadence.Debug.BaseFrameFromDelta"), 1 }, { TEXT("cadence.Resim.Coalescing.MaxGroupFrames"), 0 },
	};
	static const TPair<const TCHAR*, int32> VariableTick[] = {
		{ TEXT("cadence.Enable"), 1 }, { TEXT("cadence.FrameModel"), 1 }, { TEXT("cadence.Input.Enable"), 1 },
		{ TEXT("cadence.Input.FilterBySubscription"), 0 }, { TEXT("cadence.ClientPrediction"), 1 }, { TEXT("cadence.CoupledPhysics"), 0 },
		{ TEXT("cadence.VariableFrame.ResimAlways"), 1 },
		{ TEXT("cadence.Resim.Coalescing.Enable"), 0 }, { TEXT("cadence.Perf.FrameBudgetMs"), 0 },
		{ TEXT("cadence.Resim.ResimSpread.Enable"), 0 }, { TEXT("cadence.Debug.SlowFrameFromDelta"), 1 }, { TEXT("cadence.Perf.SlowFrameMs"), 50 },
		{ TEXT("cadence.Debug.BaseFrameFromDelta"), 1 }, { TEXT("cadence.Resim.Coalescing.MaxGroupFrames"), 0 },
	};
	/** AsConfigured: Cadence on as the network prediction system in the mode's frame model and physics coupling, and the simulated frame delta in place of measured frame time; beside these and the fixed costs below every cvar stays as the project has it configured. */
	static const TPair<const TCHAR*, int32> AsConfiguredFixedTick[] = {
		{ TEXT("cadence.Enable"), 1 }, { TEXT("cadence.FrameModel"), 0 }, { TEXT("cadence.CoupledPhysics"), 1 }, { TEXT("cadence.ClientPrediction"), 1 },
		{ TEXT("cadence.Debug.SlowFrameFromDelta"), 1 }, { TEXT("cadence.Debug.BaseFrameFromDelta"), 1 },
	};
	static const TPair<const TCHAR*, int32> AsConfiguredVariableTick[] = {
		{ TEXT("cadence.Enable"), 1 }, { TEXT("cadence.FrameModel"), 1 }, { TEXT("cadence.CoupledPhysics"), 0 }, { TEXT("cadence.ClientPrediction"), 1 },
		{ TEXT("cadence.Debug.SlowFrameFromDelta"), 1 }, { TEXT("cadence.Debug.BaseFrameFromDelta"), 1 },
	};
	/** AsConfigured: what a resimulated step, a slice and its head restore cost the ResimSpread planner, in place of the clock, so its slicing does not move with the machine. */
	static const TPair<const TCHAR*, const TCHAR*> AsConfiguredFixedCosts[] = {
		{ TEXT("cadence.Debug.ResimVirtualStepMs"), TEXT("1") }, { TEXT("cadence.Debug.ResimVirtualSliceOverheadMs"), TEXT("0.3") },
		{ TEXT("cadence.Debug.ResimVirtualHeadRestoreMs"), TEXT("0.1") },
	};

	const bool bAsConfigured = (Profile == ECadenceTestProfile::AsConfigured);
	TConstArrayView<TPair<const TCHAR*, int32>> ModeCVars;
	switch (Mode)
	{
	case ECadenceMode::FixedTick:
		ModeCVars = bAsConfigured ? MakeArrayView(AsConfiguredFixedTick) : MakeArrayView(FixedTick);
		break;
	case ECadenceMode::VariableTick:
		ModeCVars = bAsConfigured ? MakeArrayView(AsConfiguredVariableTick) : MakeArrayView(VariableTick);
		break;
	case ECadenceMode::Off:
		break;
	}
	for (const TPair<const TCHAR*, int32>& CVar : ModeCVars)
	{
		CVars.SetInt(CVar.Key, CVar.Value);
	}
	if (bAsConfigured && Mode != ECadenceMode::Off)
	{
		for (const TPair<const TCHAR*, const TCHAR*>& CVar : AsConfiguredFixedCosts)
		{
			CVars.SetString(CVar.Key, CVar.Value);
		}
	}
	/** Under Isolated the resim guards that depend on real time (coalescing by the frame budget) are off, so a judged row never moves with the machine; a spec that tests them turns them on itself. CADENCE_COALESCE_PASS=N in the environment folds N recorded frames into every resimulated step instead: the coalesced pass the rows are compared across. */
	static const int32 CoalescePassFrames = FCString::Atoi(*FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_COALESCE_PASS")));
	if (Mode != ECadenceMode::Off && CoalescePassFrames > 1)
	{
		CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
		CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), CoalescePassFrames);
	}
	/** ResimSpread, which reads real time too, is off under Isolated for the same reason. CADENCE_RESIMSPREAD_PASS=N in the environment runs every game-thread resim of three frames or more in N slices instead: the pass that shows what a correction shown N - 1 frames later costs each judged row. */
	static const int32 ResimSpreadPassSlices = FCString::Atoi(*FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_RESIMSPREAD_PASS")));
	if (Mode == ECadenceMode::VariableTick && ResimSpreadPassSlices > 1)
	{
		CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), 1);
		CVars.SetInt(TEXT("cadence.Resim.ResimSpread.ForceSlices"), ResimSpreadPassSlices);
	}
	/** CADENCE_TEST_CVARS="name=value;name=value" in the environment sets those cvars on the worlds of every spec after the mode set, whatever their defaults: the passes a change of a default is judged by. */
	static const FString PassCVars = FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_TEST_CVARS"));
	if (Mode != ECadenceMode::Off && !PassCVars.IsEmpty())
	{
		TArray<FString> Pairs;
		PassCVars.ParseIntoArray(Pairs, TEXT(";"));
		for (const FString& Pair : Pairs)
		{
			FString Name;
			FString Value;
			if (Pair.Split(TEXT("="), &Name, &Value))
			{
				CVars.SetString(*Name.TrimStartAndEnd(), *Value.TrimStartAndEnd());
			}
		}
	}
}

bool IsAlignmentFromClientState()
{
	const IConsoleVariable* FrameModel = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.FrameModel"));
	if (FrameModel == nullptr)
	{
		UE_LOGF(LogCadenceTestWorlds, Error, "IsAlignmentFromClientState: cadence.FrameModel does not exist");
		return false;
	}
	return FrameModel->GetInt() != 0;
}

TOptional<TSubclassOf<UPlayerInput>> SwapInPlayerInputClass(const TCHAR* ClassPath)
{
	UClass* PlayerInputClass = LoadClass<UPlayerInput>(nullptr, ClassPath);
	if (!PlayerInputClass)
	{
		return {};
	}
	const TSubclassOf<UPlayerInput> Previous(UInputSettings::GetDefaultPlayerInputClass());
	UInputSettings::SetDefaultPlayerInputClass(PlayerInputClass);
	return Previous;
}

TOptional<TSubclassOf<UPlayerInput>> SwapInCadencePlayerInput()
{
	return SwapInPlayerInputClass(TEXT("/Script/CadenceInput.CadencePlayerInput"));
}

const TCHAR* FFrameTimes::Name(EMode InMode)
{
	switch (InMode)
	{
	case EMode::VariableShared: return TEXT("variable tick shared");
	case EMode::VariableIndependent: return TEXT("variable tick independent");
	case EMode::VariableJitter: return TEXT("variable tick with jitter and loss");
	case EMode::VariableFast: return TEXT("variable tick with a fast client");
	case EMode::VariableSlow: return TEXT("variable tick with slow clients");
	case EMode::HitchClient: return TEXT("variable tick with a client hitch");
	case EMode::HitchServer: return TEXT("variable tick with a server hitch");
	case EMode::ConstantSlow: return TEXT("variable tick with clients at 120 ms");
	case EMode::ServerAtStep: return TEXT("variable tick with the server at the physics step");
	default: return TEXT("fixed tick");
	}
}

void FFrameTimes::Reset(EMode InMode)
{
	Mode = InMode;
	ServerStream.Initialize(1337);
	ClientStream.Initialize(4242);
	ObserverStream.Initialize(7777);
	NetworkStream.Initialize(9001);
	FramesDrawn = 0;
}

FFrameTimes::FFrameSet FFrameTimes::NextSet()
{
	FFrameSet Set;
	++FramesDrawn;
	if (Mode == EMode::Fixed)
	{
		return Set;
	}
	if (Mode == EMode::VariableFast)
	{
		/** The server's frame; the fixture runs the clients through it in frames of their own, drawn as it goes. */
		Set.Server = ServerStream.FRandRange(FastServerMinSeconds, FastServerMaxSeconds);
		Set.Client = FastMinSeconds;
		Set.Observer = FastMinSeconds;
		return Set;
	}
	if (Mode == EMode::VariableSlow || Mode == EMode::ConstantSlow)
	{
		/** The server at a game server's frame times; the clients slow, drawn or flat. */
		Set.Server = ServerStream.FRandRange(FastServerMinSeconds, FastServerMaxSeconds);
		Set.Client = (Mode == EMode::VariableSlow) ? ClientStream.FRandRange(SlowMinSeconds, SlowMaxSeconds) : ConstantSlowFrameSeconds();
		Set.Observer = (Mode == EMode::VariableSlow) ? ObserverStream.FRandRange(SlowMinSeconds, SlowMaxSeconds) : ConstantSlowFrameSeconds();
		return Set;
	}
	if (Mode == EMode::ServerAtStep)
	{
		/** The server at the physics rate, one step a frame; the fixture runs the clients through its frame in frames of their own. */
		Set.Server = ServerStepSeconds;
		Set.Client = ClientStream.FRandRange(MinSeconds, MaxSeconds);
		Set.Observer = ObserverStream.FRandRange(MinSeconds, MaxSeconds);
		return Set;
	}
	const bool bIndependent = (Mode == EMode::VariableIndependent || Mode == EMode::HitchClient || Mode == EMode::HitchServer);
	Set.Server = ServerStream.FRandRange(MinSeconds, MaxSeconds);
	Set.Client = bIndependent ? ClientStream.FRandRange(MinSeconds, MaxSeconds) : Set.Server;
	Set.Observer = bIndependent ? ObserverStream.FRandRange(MinSeconds, MaxSeconds) : Set.Client;
	/** One long frame on one side at a fixed cadence: the world clamp lets 0.4 s through, which asks the solver for 12 steps at 30 Hz. */
	if (FramesDrawn % HitchEveryFrames == 0)
	{
		if (Mode == EMode::HitchClient)
		{
			Set.Client = HitchFrameSeconds();
			Set.Observer = HitchFrameSeconds();
		}
		else if (Mode == EMode::HitchServer)
		{
			Set.Server = HitchFrameSeconds();
		}
	}
	return Set;
}

TPair<float, float> FFrameTimes::Next()
{
	const FFrameSet Set = NextSet();
	return { Set.Server, Set.Client };
}

FFrameTimes::FNetworkTick FFrameTimes::NextNetwork(uint32 LagFrames)
{
	FNetworkTick Tick;
	Tick.ServerDelayFrames = LagFrames;
	Tick.ClientDelayFrames = LagFrames;
	if (Mode != EMode::VariableJitter || LagFrames == 0)
	{
		return Tick;
	}
	const int32 MinFrames = FMath::Max(1, (static_cast<int32>(LagFrames) + 1) / 2);
	Tick.ServerDelayFrames = static_cast<uint32>(NetworkStream.RandRange(MinFrames, static_cast<int32>(LagFrames)));
	Tick.ClientDelayFrames = static_cast<uint32>(NetworkStream.RandRange(MinFrames, static_cast<int32>(LagFrames)));
	Tick.bServerDrop = NetworkStream.FRand() < DropChance;
	Tick.bClientDrop = NetworkStream.FRand() < DropChance;
	return Tick;
}

float FFrameTimes::NextServerFrame()
{
	if (Mode == EMode::VariableSlow || Mode == EMode::ConstantSlow)
	{
		return ServerStream.FRandRange(FastServerMinSeconds, FastServerMaxSeconds);
	}
	return ServerStream.FRandRange(MinSeconds, MaxSeconds);
}

float FFrameTimes::ConstantSlowOverrideSeconds = 0.0f;
float FFrameTimes::HitchOverrideSeconds = 0.0f;

float FFrameTimes::NextClientFrame()
{
	if (Mode == EMode::ConstantSlow)
	{
		return ConstantSlowFrameSeconds();
	}
	if (Mode == EMode::VariableSlow)
	{
		return ClientStream.FRandRange(SlowMinSeconds, SlowMaxSeconds);
	}
	return ClientStream.FRandRange(MinSeconds, MaxSeconds);
}

float FFrameTimes::NextObserverFrame()
{
	if (Mode == EMode::ConstantSlow)
	{
		return ConstantSlowFrameSeconds();
	}
	if (Mode == EMode::VariableSlow)
	{
		return ObserverStream.FRandRange(SlowMinSeconds, SlowMaxSeconds);
	}
	return ObserverStream.FRandRange(MinSeconds, MaxSeconds);
}

/** Under p.AsyncPhysicsBlockMode 2 the solver caps its steps by the tasks still in flight; waiting them out after every world tick makes the cap exactly min(asked, p.MaxPhysicsStepsPerGameTick), so a run reproduces. */
static void WaitForSolverUnderDoNoBlock(const UWorld* World)
{
	static IConsoleVariable* BlockModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("p.AsyncPhysicsBlockMode"));
	if (World != nullptr && BlockModeCVar != nullptr && BlockModeCVar->GetInt() == 2)
	{
		if (FPhysScene* PhysScene = World->GetPhysicsScene())
		{
			if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
			{
				Solver->WaitOnPendingTasks_External();
			}
		}
	}
}

void TickFrame(UE::Net::FTestWorlds& TestWorld, UWorld* ServerWorld, UWorld* ClientWorld, uint32 LagFrames, float DeltaSeconds)
{
	TestWorld.SetTickInSeconds(DeltaSeconds);
	UE::WorldTickDriver::NotifyEngineFrameBegin();
	TestWorld.TickGlobalSystems([&]()
	{
		{
			FScopedGWorld ServerGWorld(ServerWorld);
#if DO_ENABLE_NET_TEST
			LagFrames > 0 ? TestWorld.TickServerAndDelay(LagFrames) : TestWorld.TickServer();
#else
			TestWorld.TickServer();
#endif
			FTSTicker::GetCoreTicker().Tick(DeltaSeconds);
			WaitForSolverUnderDoNoBlock(ServerWorld);
		}
		if (ClientWorld)
		{
			FScopedGWorld ClientGWorld(ClientWorld);
#if DO_ENABLE_NET_TEST
			LagFrames > 0 ? TestWorld.TickClientsAndDelay(LagFrames) : TestWorld.TickClients();
#else
			TestWorld.TickClients();
#endif
			WaitForSolverUnderDoNoBlock(ClientWorld);
		}
	});
	UE::WorldTickDriver::NotifyEngineFrameEnd();
	GFrameCounter++;
}

/** Holds off the full collection each map load of a test world makes; the fixture collects once itself when the worlds it adds are in place. */
struct FScopedMapLoadCollectionPause
{
	FScopedMapLoadCollectionPause()
		: bPaused(GEngine != nullptr && !GEngine->IsGarbageCollectionPaused())
	{
		if (bPaused)
		{
			GEngine->PauseGarbageCollection();
		}
	}

	~FScopedMapLoadCollectionPause()
	{
		if (bPaused)
		{
			GEngine->ResumeGarbageCollection();
		}
	}

	const bool bPaused;
};

void FFixture::Fail(const TCHAR* What)
{
	if (Test)
	{
		Test->AddError(FString::Printf(TEXT("Fixture setup: %s"), What));
	}
}

bool FFixture::SetUp(FAutomationTestBase& InTest, const FFixtureOptions& Options)
{
	Test = &InTest;
	ClientId = 0;
	ApplyCadenceCVars(CVars, Options.CadenceMode, Options.Profile);
	/** CADENCE_VERSE_INPUT_RING=1 in the environment gives every fixture the plain player input class, so a local player's Verse input is recorded and re-fired by the scene graph's own ring, as in a game that does not use UCadencePlayerInput. */
	static const bool bPlainPlayerInputOnly = FCString::Atoi(*FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_VERSE_INPUT_RING"))) != 0;
	const TCHAR* PlayerInputClassPath = (Options.bSwapPlayerInput && !bPlainPlayerInputOnly) ? TEXT("/Script/CadenceInput.CadencePlayerInput") : TEXT("/Script/EnhancedInput.EnhancedPlayerInput");
	SavedPlayerInputClass = SwapInPlayerInputClass(PlayerInputClassPath);
	if (!SavedPlayerInputClass.IsSet())
	{
		Fail(*FString::Printf(TEXT("%s could not be loaded"), PlayerInputClassPath));
		return false;
	}

	{
		FScopedMapLoadCollectionPause CollectionPause;
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(Options.MapName, Options.GameModeName, EReplicationSystem::Iris);
	}
	TestWorld->SetDescription(InTest.GetTestFullName());
	if (!TestWorld->Server.IsLoaded())
	{
		Fail(*FString::Printf(TEXT("the server world could not load %s"), Options.MapName));
		return false;
	}
	ServerContext = TestWorld->Server.GetTestContext();
	if (Options.OnWorldsCreated)
	{
		Options.OnWorldsCreated(*TestWorld);
	}
	if (!Options.bConnectClient)
	{
		/** What the last test left is collected here, as the server's map load would have done. */
		UEngine::TrimMemory();
		return true;
	}
	return ConnectClient() && (!Options.bConnectObserver || ConnectObserver());
}

bool FFixture::ConnectClient()
{
	int32 NewClientId = INDEX_NONE;
	{
		FScopedGWorld ServerGWorld(TestWorld->Server.GetWorld());
		FScopedMapLoadCollectionPause CollectionPause;
		NewClientId = TestWorld->ConnectNewClient();
	}
	/** One collection for the map loads above: it takes the default map's world the client left for the server's, whose objects would otherwise run on. */
	UEngine::TrimMemory();
	if (NewClientId == INDEX_NONE)
	{
		Fail(TEXT("FTestWorlds::ConnectNewClient() failed to connect a client"));
		return false;
	}
	ClientId = static_cast<uint32>(NewClientId);
	ClientContext = TestWorld->Clients[ClientId].GetTestContext();
	Tick();
	return true;
}

bool FFixture::ConnectObserver()
{
	int32 NewClientId = INDEX_NONE;
	{
		FScopedGWorld ServerGWorld(TestWorld->Server.GetWorld());
		FScopedMapLoadCollectionPause CollectionPause;
		NewClientId = TestWorld->ConnectNewClient();
	}
	/** One collection for the map loads above: it takes the default map's world the client left for the server's, whose objects would otherwise run on. */
	UEngine::TrimMemory();
	if (NewClientId == INDEX_NONE)
	{
		Fail(TEXT("FTestWorlds::ConnectNewClient() failed to connect the observer"));
		return false;
	}
	ObserverId = NewClientId;
	ObserverContext = TestWorld->Clients[ObserverId].GetTestContext();
	Tick();
	return true;
}

void FFixture::Tick(int32 NumTicks)
{
	for (int32 Index = 0; Index < NumTicks; ++Index)
	{
		const FFrameTimes::FFrameSet Times = FrameTimes.NextSet();
		LastFrameSet = Times;
		FFrameTimes::FNetworkTick Network = FrameTimes.NextNetwork(LagFrames);
		Network.bServerDrop |= ServerDropChance > 0.0f && ServerDropStream.FRand() < ServerDropChance;
		TickOnce(Times.Server, Times.Client, Times.Observer, Network);
	}
}

void FFixture::TickTimes(float ServerSeconds, float ClientSeconds)
{
	FFrameTimes::FNetworkTick Network;
	Network.ServerDelayFrames = LagFrames;
	Network.ClientDelayFrames = LagFrames;
	LastFrameSet = { ServerSeconds, ClientSeconds, ClientSeconds };
	TickOnce(ServerSeconds, ClientSeconds, ClientSeconds, Network);
}

void FFixture::TickClientWorld(UE::Net::FTestWorldInstance::FContext& Context, int32 Id, float Seconds, const FFrameTimes::FNetworkTick& Network)
{
	if (Context.World == nullptr || Id == INDEX_NONE)
	{
		return;
	}
	FScopedGWorld ClientGWorld(Context.World);
	TestWorld->SetTickInSeconds(Seconds);
	UE::Net::FTestWorlds::FTickParams Params;
#if DO_ENABLE_NET_TEST
	Params.bDropPackets = Network.bClientDrop;
	/** A long client frame would hold a packet far longer than a server frame does; the delay scales to about the real time the server's frames take. */
	const uint32 DelayFrames = (Network.ClientDelayFrames > 0 && FrameTimes.IsSpanned() && Seconds > FFrameTimes::MaxSeconds)
		? FMath::Max<uint32>(1, static_cast<uint32>(FMath::RoundToInt(static_cast<float>(Network.ClientDelayFrames) * FFrameTimes::MaxSeconds / Seconds)))
		: Network.ClientDelayFrames;
	Params.NumFramesToDelay = Network.bClientDrop ? 0 : DelayFrames;
#endif
	const TWeakObjectPtr<UWorld> TickedWorld(Context.World);
	TestWorld->TickClient(Id, Params);
	/** A client that lost its connection in the tick has left this world for another map, and everything the context points at went with it. */
	if (!TickedWorld.IsValid())
	{
		Context = TestWorld->Clients[Id].GetTestContext();
	}
	WaitForSolverUnderDoNoBlock(Context.World);
}

void FFixture::TickServerWorld(float Seconds, const FFrameTimes::FNetworkTick& Network)
{
	FScopedGWorld ServerGWorld(ServerContext.World);
	TestWorld->SetTickInSeconds(Seconds);
#if DO_ENABLE_NET_TEST
	const bool bDropThisSend = ServerSendsToDrop.Contains(ServerSendIndex);
	const uint64 PacketsBefore = ServerSendsToDrop.IsEmpty() ? 0 : CountServerPacketsSent();
	if (Network.bServerDrop || bDropThisSend)
	{
		TestWorld->TickServerAndDrop();
	}
	else
	{
		Network.ServerDelayFrames > 0 ? TestWorld->TickServerAndDelay(Network.ServerDelayFrames) : TestWorld->TickServer();
	}
	if (!ServerSendsToDrop.IsEmpty() && CountServerPacketsSent() != PacketsBefore)
	{
		if (bDropThisSend)
		{
			ServerSendsToDrop.Remove(ServerSendIndex);
			++ServerSendsDropped;
		}
		++ServerSendIndex;
	}
#else
	TestWorld->TickServer();
#endif
	FTSTicker::GetCoreTicker().Tick(Seconds);
	WaitForSolverUnderDoNoBlock(ServerContext.World);
}

void FFixture::TickOnce(float ServerSeconds, float ClientSeconds, float ObserverSeconds, const FFrameTimes::FNetworkTick& Network)
{
	FScopedPredictsDebugFrame PredictsFrame;
	UE::WorldTickDriver::NotifyEngineFrameBegin();
	/** Global systems tick once per frame, at the server's frame time. */
	TestWorld->SetTickInSeconds(ServerSeconds);
	TestWorld->TickGlobalSystems([&]()
	{
		/** Unequal frame lengths: the tick spans the longest frame, and a side with shorter frames runs several inside it, each its own engine frame, as a machine does while the other side's long frame runs. */
		const bool bSpanned = FrameTimes.IsSpanned();
		/** With the server at the physics step its one frame is the span, whatever the clients drew. */
		const float Span = (bSpanned && FrameTimes.Mode != FFrameTimes::EMode::ServerAtStep) ? FMath::Max3(ServerSeconds, ClientSeconds, ObserverSeconds) : ServerSeconds;
		for (float Remaining = Span, Dt = FMath::Min(Span, ServerSeconds); Remaining > UE_KINDA_SMALL_NUMBER; Dt = FMath::Min(Remaining, FrameTimes.NextServerFrame()))
		{
			TickServerWorld(Dt, Network);
			Remaining -= Dt;
			if (!bSpanned)
			{
				break;
			}
			if (Remaining > UE_KINDA_SMALL_NUMBER)
			{
				GFrameCounter++;
			}
		}
		if (FrameTimes.Mode == FFrameTimes::EMode::VariableFast)
		{
			/** A fast client runs several frames inside one of the server's: 2 to 5 ms frames until the server's time is spent, the observer likewise from its own stream. */
			for (float Remaining = ServerSeconds; Remaining > 0.0f;)
			{
				const float Dt = FMath::Min(Remaining, FrameTimes.ClientStream.FRandRange(FFrameTimes::FastMinSeconds, FFrameTimes::FastMaxSeconds));
				if (BeforeFastClientFrame)
				{
					BeforeFastClientFrame();
				}
				TickClientWorld(ClientContext, static_cast<int32>(ClientId), Dt, Network);
				/** Each fast frame is its own engine frame: a world ticked twice on one GFrameCounter skips every tick function it already ran. */
				GFrameCounter++;
				Remaining -= Dt;
			}
			for (float Remaining = ServerSeconds; Remaining > 0.0f;)
			{
				const float Dt = FMath::Min(Remaining, FrameTimes.ObserverStream.FRandRange(FFrameTimes::FastMinSeconds, FFrameTimes::FastMaxSeconds));
				TickClientWorld(ObserverContext, ObserverId, Dt, Network);
				GFrameCounter++;
				Remaining -= Dt;
			}
		}
		else if (bSpanned)
		{
			int32 ClientFrames = 0;
			for (float Remaining = Span, Dt = FMath::Min(Span, ClientSeconds); Remaining > UE_KINDA_SMALL_NUMBER; Dt = FMath::Min(Remaining, FrameTimes.NextClientFrame()))
			{
				/** The tick's first client frame has the spec's own injection; the frames beyond it get the hook, as every fast client frame does. */
				if (ClientFrames++ > 0 && BeforeFastClientFrame)
				{
					BeforeFastClientFrame();
				}
				TickClientWorld(ClientContext, static_cast<int32>(ClientId), Dt, Network);
				Remaining -= Dt;
				if (Remaining > UE_KINDA_SMALL_NUMBER)
				{
					GFrameCounter++;
				}
			}
			for (float Remaining = Span, Dt = FMath::Min(Span, ObserverSeconds); Remaining > UE_KINDA_SMALL_NUMBER; Dt = FMath::Min(Remaining, FrameTimes.NextObserverFrame()))
			{
				TickClientWorld(ObserverContext, ObserverId, Dt, Network);
				Remaining -= Dt;
				if (Remaining > UE_KINDA_SMALL_NUMBER)
				{
					GFrameCounter++;
				}
			}
		}
		else
		{
			TickClientWorld(ClientContext, static_cast<int32>(ClientId), ClientSeconds, Network);
			TickClientWorld(ObserverContext, ObserverId, ObserverSeconds, Network);
		}
		TestWorld->SetTickInSeconds(ServerSeconds);
	});
	UE::WorldTickDriver::NotifyEngineFrameEnd();
	GFrameCounter++;
}

bool FFixture::TickUntil(TFunctionRef<bool()> Predicate, int32 MaxTicks)
{
	for (int32 Index = 0; Index < MaxTicks; ++Index)
	{
		Tick();
		if (Predicate())
		{
			return true;
		}
	}
	return false;
}

bool FFixture::TickUntilEngaged(int32 MaxTicks)
{
	return TickUntil([this]()
	{
		return UCadenceSubsystem::GetActiveFor(ServerContext.World) != nullptr && (ClientContext.World == nullptr || UCadenceSubsystem::GetActiveFor(ClientContext.World) != nullptr)
			&& (ObserverContext.World == nullptr || UCadenceSubsystem::GetActiveFor(ObserverContext.World) != nullptr);
	}, MaxTicks);
}

void FFixture::DropServerSends(TConstArrayView<uint32> Indices)
{
#if DO_ENABLE_NET_TEST
	ServerSendsToDrop = TArray<uint32>(Indices);
	ServerSendIndex = 0;
	ServerSendsDropped = 0;
#else
	Fail(TEXT("DropServerSends needs DO_ENABLE_NET_TEST"));
#endif
}

uint64 FFixture::CountServerPacketsSent() const
{
	const UNetDriver* Driver = ServerContext.World ? ServerContext.World->GetNetDriver() : nullptr;
	uint64 Count = 0;
	if (Driver != nullptr)
	{
		for (const UNetConnection* Connection : Driver->ClientConnections)
		{
			Count += Connection ? Connection->OutTotalPackets : 0;
		}
	}
	return Count;
}

void FFixture::TearDown()
{
	ServerSendsToDrop.Reset();
	ServerSendIndex = 0;
	ServerSendsDropped = 0;
	BeforeFastClientFrame = nullptr;
	if (TestWorld.IsValid() && ServerContext.World)
	{
		Tick();
	}
	TestWorld = nullptr;
	ServerContext = {};
	ClientContext = {};
	ObserverContext = {};
	ClientId = 0;
	ObserverId = INDEX_NONE;
	LagFrames = 0;
	ServerDropChance = 0.0f;
	if (SavedPlayerInputClass.IsSet())
	{
		UInputSettings::SetDefaultPlayerInputClass(SavedPlayerInputClass.GetValue());
		SavedPlayerInputClass.Reset();
	}
	CVars.RestoreAll();
	Test = nullptr;
}

FSpecBase::FSpecBase(const FString& InName)
	: FAutomationSpecBase(InName, false)
{
}

void FSpecBase::DefineForEachCadenceMode(TFunction<void()> InnerTests)
{
	DefineForCadenceModes({ ECadenceMode::FixedTick, ECadenceMode::VariableTick }, MoveTemp(InnerTests));
}

void FSpecBase::DefineForCadenceMode(ECadenceMode Mode, TFunction<void()> InnerTests)
{
	DefineForCadenceModes({ Mode }, MoveTemp(InnerTests));
}

void FSpecBase::DefineForCadenceModes(TConstArrayView<ECadenceMode> Modes, TFunction<void()> InnerTests)
{
	TArray<FString> Names;
	for (ECadenceMode Mode : Modes)
	{
		Names.Add(LexToString(Mode));
	}
	Describe(Names, [this, Modes, InnerTests](int32 Iteration)
	{
		const ECadenceMode Mode = Modes[Iteration];
		BeforeEach([this, Mode]()
		{
			CadenceMode = Mode;
			BeforeEachModeTest();
		});
		InnerTests();
	});
}

FFixtureOptions FSpecBase::FixtureOptions() const
{
	FFixtureOptions Options;
	Options.CadenceMode = CadenceMode;
	return Options;
}

FWorldsSpecBase::FWorldsSpecBase(const FString& InName)
	: FSpecBase(InName)
{
}

bool FWorldsSpecBase::SetUpWorlds()
{
	return Fixture.SetUp(*this, FixtureOptions());
}

void FWorldsSpecBase::BeforeEachModeTest()
{
	SetUpWorlds();
}

} // namespace UE::Cadence::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
