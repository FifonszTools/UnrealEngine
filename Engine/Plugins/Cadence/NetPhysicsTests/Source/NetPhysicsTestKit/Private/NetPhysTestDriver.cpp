// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestDriver.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestStockDriver.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Tests/NetTestHelpers.h"
#include "WorldTickDriver.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	/** Makes the application's delta time one world's frame time for the scope, when the driver was asked to. */
	struct FScopedAppDeltaTime
	{
		FScopedAppDeltaTime(bool bInSet, float Seconds)
			: SavedSeconds(FApp::GetDeltaTime())
			, bSet(bInSet)
		{
			if (bSet)
			{
				FApp::SetDeltaTime(static_cast<double>(Seconds));
			}
		}

		~FScopedAppDeltaTime()
		{
			if (bSet)
			{
				FApp::SetDeltaTime(SavedSeconds);
			}
		}

		FScopedAppDeltaTime(const FScopedAppDeltaTime&) = delete;
		FScopedAppDeltaTime& operator=(const FScopedAppDeltaTime&) = delete;

	private:
		double SavedSeconds = 0.0;
		bool bSet = false;
	};

	/** The on-request drivers a run names with -NetPhysicsTestDrivers=A,B on the command line: for that run every spec defines its cases for them too. */
	static const TArray<FName>& GetDriversNamedOnCommandLine()
	{
		static const TArray<FName> Names = []()
		{
			TArray<FName> Parsed;
			FString Value;
			if (FParse::Value(FCommandLine::Get(), TEXT("NetPhysicsTestDrivers="), Value, /*bShouldStopOnSeparator*/ false))
			{
				TArray<FString> Parts;
				Value.ParseIntoArray(Parts, TEXT(","));
				for (int32 PartIndex = 0; PartIndex < Parts.Num(); ++PartIndex)
				{
					Parsed.Add(FName(*Parts[PartIndex].TrimStartAndEnd()));
				}
			}
			return Parsed;
		}();
		return Names;
	}
}

FNetPhysDriverRegistry& FNetPhysDriverRegistry::Get()
{
	static FNetPhysDriverRegistry Registry;
	return Registry;
}

void FNetPhysDriverRegistry::Register(FName Name, TFunction<TUniquePtr<IDriver>()> Factory)
{
	Unregister(Name);
	Entries.Add({ Name, MoveTemp(Factory), false });
	++Generation;
}

void FNetPhysDriverRegistry::RegisterOnRequest(FName Name, TFunction<TUniquePtr<IDriver>()> Factory)
{
	Unregister(Name);
	Entries.Add({ Name, MoveTemp(Factory), true });
	++Generation;
}

void FNetPhysDriverRegistry::Unregister(FName Name)
{
	const int32 NumRemoved = Entries.RemoveAll([Name](const FEntry& Entry) { return Entry.Name == Name; });
	Generation += NumRemoved > 0 ? 1 : 0;
}

TArray<FName> FNetPhysDriverRegistry::GetNames() const
{
	TArray<FName> Names;
	Names.Reserve(Entries.Num());
	for (const FEntry& Entry : Entries)
	{
		if (!Entry.bOnRequest || Private::GetDriversNamedOnCommandLine().Contains(Entry.Name))
		{
			Names.Add(Entry.Name);
		}
	}
	return Names;
}

bool FNetPhysDriverRegistry::IsRegistered(FName Name) const
{
	return Entries.ContainsByPredicate([Name](const FEntry& Candidate) { return Candidate.Name == Name; });
}

TUniquePtr<IDriver> FNetPhysDriverRegistry::Create(FName Name) const
{
	const FEntry* Entry = Entries.FindByPredicate([Name](const FEntry& Candidate) { return Candidate.Name == Name; });
	return (Entry != nullptr && Entry->Factory) ? Entry->Factory() : nullptr;
}

FName GetStockDriverName()
{
	static const FName StockName(TEXT("Stock"));
	return StockName;
}

FName GetStockThreadedDriverName()
{
	static const FName StockThreadedName(TEXT("StockThreaded"));
	return StockThreadedName;
}

FName FNetPhysStockDriver::GetName() const
{
	return GetStockDriverName();
}

FNetPhysDriverCapabilities FNetPhysStockDriver::GetCapabilities() const
{
	return FNetPhysDriverCapabilities();
}

void FNetPhysStockDriver::Configure(FScopedNetPhysicsSettings& Settings)
{
	/** Nothing beyond the baseline, which already stands the Cadence tick driver down where that plugin is loaded. */
}

bool FNetPhysStockDriver::CreateWorlds(const FNetPhysWorldOptions& Options, FNetPhysWorlds& OutWorlds, FString& OutError)
{
	ReplicationSystem = Options.ReplicationSystem;
	bStandalone = Options.bStandalone;
	bSetAppDeltaTime = Options.bSetAppDeltaTime;
	TestWorlds = MakeUnique<UE::Net::FTestWorlds>(FString(Options.MapName), FString(Options.GameModeName), UE::Net::FTestWorldEngineParams(Options.ReplicationSystem));
	TestWorlds->SetDescription(Options.Description);
	if (bStandalone && !ReplaceServerWithStandaloneWorld(Options, OutError))
	{
		return false;
	}
	if (!TestWorlds->Server.IsLoaded())
	{
		OutError = FString::Printf(TEXT("the server world could not load %s"), Options.MapName);
		return false;
	}
	OutWorlds.TestWorlds = TestWorlds.Get();
	SetUpSolverThreading(TestWorlds->Server.GetWorld());
	if (Options.OnServerWorldCreated)
	{
		FNetPhysScopedGWorld ServerGWorld(TestWorlds->Server.GetWorld());
		Options.OnServerWorldCreated(*TestWorlds);
	}

	const int32 NumClients = bStandalone ? 0 : Options.NumClients;
	for (int32 ClientIndex = 0; ClientIndex < NumClients; ++ClientIndex)
	{
		int32 ClientId = INDEX_NONE;
		{
			FNetPhysScopedGWorld ServerGWorld(TestWorlds->Server.GetWorld());
			ClientId = TestWorlds->ConnectNewClient();
		}
		if (ClientId == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("client %d could not connect"), ClientIndex);
			return false;
		}
		OutWorlds.ClientIds.Add(ClientId);
		SetUpSolverThreading(TestWorlds->Clients[ClientId].GetWorld());
	}
	return true;
}

bool FNetPhysStockDriver::ReplaceServerWithStandaloneWorld(const FNetPhysWorldOptions& Options, FString& OutError)
{
	/** The engine's test worlds always start with a server world: the standalone world is made beside it and takes its place, which shuts the server down. */
	const FString URL = FString::Printf(TEXT("%s?Game=%s"), Options.MapName, Options.GameModeName);
	TestWorlds->Server = UE::Net::FTestWorldInstance::CreateStandalone(*URL, UE::Net::FTestWorldEngineParams(Options.ReplicationSystem));
	UE::Net::FTestWorldInstance& Standalone = TestWorlds->Server;
	FWorldContext* WorldContext = (Standalone.IsLoaded() && Standalone.GameInstance != nullptr) ? Standalone.GetWorldContext() : nullptr;
	if (WorldContext == nullptr || Standalone.GetWorld() == nullptr)
	{
		OutError = FString::Printf(TEXT("the standalone world could not load %s"), Options.MapName);
		return false;
	}
	FNetPhysScopedGWorld StandaloneGWorld(Standalone.GetWorld());
	UGameViewportClient* ViewportClient = NewObject<UGameViewportClient>(GEngine, GEngine->GameViewportClientClass);
	ViewportClient->Init(*WorldContext, Standalone.GameInstance);
	WorldContext->GameViewport = ViewportClient;
	const int32 ControllerId = 0;
	FString PlayerError;
	if (Standalone.GameInstance->CreateLocalPlayer(ControllerId, PlayerError, /*bSpawnPlayerController*/ true) == nullptr)
	{
		OutError = FString::Printf(TEXT("the standalone world got no local player: %s"), *PlayerError);
		return false;
	}
	return true;
}

bool FNetPhysStockDriver::BeginConnectClient(FNetPhysWorlds& Worlds, FString& OutError)
{
	if (!TestWorlds.IsValid())
	{
		OutError = TEXT("there are no worlds to connect a client to");
		return false;
	}
	if (bStandalone)
	{
		OutError = TEXT("a standalone world takes no client");
		return false;
	}
	FNetPhysScopedGWorld ServerGWorld(TestWorlds->Server.GetWorld());
	TestWorlds->Clients.Emplace(UE::Net::FTestWorldInstance::CreateClient(TestWorlds->Server.GetPort(), /*NumLocalPlayers*/ 1, UE::Net::FTestWorldEngineParams(ReplicationSystem)));
	Worlds.ClientIds.Add(TestWorlds->Clients.Num() - 1);
	return true;
}

bool FNetPhysStockDriver::IsClientConnected(const FNetPhysWorlds& Worlds, int32 ClientIndex) const
{
	if (!TestWorlds.IsValid() || !Worlds.ClientIds.IsValidIndex(ClientIndex) || !TestWorlds->Clients.IsValidIndex(Worlds.ClientIds[ClientIndex]))
	{
		return false;
	}
	const UWorld* ClientWorld = TestWorlds->Clients[Worlds.ClientIds[ClientIndex]].GetWorld();
	const APlayerController* PlayerController = ClientWorld ? ClientWorld->GetFirstPlayerController() : nullptr;
	return IsValid(PlayerController) && PlayerController->GetLocalRole() == ROLE_AutonomousProxy;
}

void FNetPhysStockDriver::FinishConnectClient(FNetPhysWorlds& Worlds, int32 ClientIndex)
{
	if (TestWorlds.IsValid() && Worlds.ClientIds.IsValidIndex(ClientIndex) && TestWorlds->Clients.IsValidIndex(Worlds.ClientIds[ClientIndex]))
	{
		SetUpSolverThreading(TestWorlds->Clients[Worlds.ClientIds[ClientIndex]].GetWorld());
	}
}

void FNetPhysStockDriver::SetUpSolverThreading(const UWorld* World)
{
	/** A step on a worker thread races the game-thread code of the same world tick that sends what the step produced, so a run would not repeat. */
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr)
	{
		Solver->SetThreadingMode_External(Chaos::EThreadingModeTemp::SingleThread);
	}
}

void FNetPhysStockDriver::TickFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times)
{
	UE::Net::FTestWorlds* Target = Worlds.TestWorlds;
	if (Target == nullptr)
	{
		return;
	}
	/** A world that ticks more than once in the frame gets an engine frame of its own for every further tick, as it would in its own process. */
	int32 NumEngineFrames = Times.Server.NumTicks;
	for (const FNetPhysWorldFrame& ClientFrame : Times.Clients)
	{
		NumEngineFrames = FMath::Max(NumEngineFrames, ClientFrame.NumTicks);
	}
	for (int32 TickIndex = 0; TickIndex < NumEngineFrames; ++TickIndex)
	{
		TickEngineFrame(Worlds, Times, TickIndex);
	}
}

void FNetPhysStockDriver::TickEngineFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times, int32 TickIndex)
{
	UE::Net::FTestWorlds* Target = Worlds.TestWorlds;
	/** Global systems tick once per engine frame, at the frame time of the first world that ticks in it. */
	float GlobalSeconds = Times.Server.Seconds;
	if (Times.Server.NumTicks <= TickIndex)
	{
		for (const FNetPhysWorldFrame& ClientFrame : Times.Clients)
		{
			if (ClientFrame.NumTicks > TickIndex)
			{
				GlobalSeconds = ClientFrame.Seconds;
				break;
			}
		}
	}
	UE::WorldTickDriver::NotifyEngineFrameBegin();
	Target->SetTickInSeconds(GlobalSeconds);
	Target->TickGlobalSystems([this, Target, Times, TickIndex, GlobalSeconds, ClientIds = Worlds.ClientIds]()
	{
		if (Times.Server.NumTicks > TickIndex)
		{
			UWorld* ServerWorld = Target->Server.GetWorld();
			FNetPhysScopedGWorld ServerGWorld(ServerWorld);
			Target->SetTickInSeconds(Times.Server.Seconds);
			const Private::FScopedAppDeltaTime AppDeltaTime(bSetAppDeltaTime, Times.Server.Seconds);
			if (Times.Server.OnBeforeTick)
			{
				Times.Server.OnBeforeTick();
			}
			UE::Net::FTestWorlds::FTickParams Params;
#if DO_ENABLE_NET_TEST
			Params.NumFramesToDelay = Times.Server.SendDelayFrames;
			Params.bDropPackets = Times.Server.bDropPackets;
#endif
			Target->TickServer(Params);
			if (!Times.Server.bLeaveStepsInFlight)
			{
				SettlePhysics(ServerWorld);
			}
			if (Times.Server.OnAfterTick)
			{
				Times.Server.OnAfterTick();
			}
		}
		FTSTicker::GetCoreTicker().Tick(GlobalSeconds);
		for (int32 ClientIndex = 0; ClientIndex < ClientIds.Num(); ++ClientIndex)
		{
			const int32 ClientId = ClientIds[ClientIndex];
			const FNetPhysWorldFrame ClientFrame = Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server;
			if (!Target->Clients.IsValidIndex(ClientId) || ClientFrame.NumTicks <= TickIndex)
			{
				continue;
			}
			FNetPhysScopedGWorld ClientGWorld(Target->Clients[ClientId].GetWorld());
			Target->SetTickInSeconds(ClientFrame.Seconds);
			UE::Net::FTestWorlds::FTickParams Params;
#if DO_ENABLE_NET_TEST
			Params.NumFramesToDelay = ClientFrame.SendDelayFrames;
			Params.bDropPackets = ClientFrame.bDropPackets;
#endif
			if (ClientFrame.OnBeforeTick)
			{
				ClientFrame.OnBeforeTick();
			}
			{
				const Private::FScopedAppDeltaTime AppDeltaTime(bSetAppDeltaTime, ClientFrame.Seconds);
				Target->TickClient(ClientId, Params);
			}
			/** Read again: a client that lost its connection in the tick has left its world for another. */
			if (!ClientFrame.bLeaveStepsInFlight)
			{
				SettlePhysics(Target->Clients[ClientId].GetWorld());
			}
			if (ClientFrame.OnAfterTick)
			{
				ClientFrame.OnAfterTick();
			}
		}
		Target->SetTickInSeconds(GlobalSeconds);
	});
	UE::WorldTickDriver::NotifyEngineFrameEnd();
	GFrameCounter++;
}

void FNetPhysStockDriver::SettlePhysics(const UWorld* World)
{
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr)
	{
		Solver->WaitOnPendingTasks_External();
	}
}

void FNetPhysStockDriver::DestroyWorlds(FNetPhysWorlds& Worlds)
{
	Worlds = FNetPhysWorlds();
	TestWorlds.Reset();
}

FName FNetPhysStockThreadedDriver::GetName() const
{
	return GetStockThreadedDriverName();
}

void FNetPhysStockThreadedDriver::SetUpSolverThreading(const UWorld* World)
{
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr)
	{
		Solver->SetThreadingMode_External(Chaos::EThreadingModeTemp::TaskGraph);
	}
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
