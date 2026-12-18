// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysCadenceDriver.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Containers/Map.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/InputSettings.h"
#include "GameFramework/PlayerInput.h"
#include "HAL/IConsoleManager.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSettings.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Tests/NetTestHelpers.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	/** Fixed Tick calibrates the tick offset with a handshake of its own, at this interval. */
	static const TCHAR* HandshakeIntervalCVarName = TEXT("cadence.TickOffset.UpdateIntervalTime");

	static void VisitCadenceCVars(TFunctionRef<void(const TCHAR*, const FString&)> Visit)
	{
		IConsoleManager::Get().ForEachConsoleObjectThatStartsWith(FConsoleObjectVisitor::CreateLambda([Visit](const TCHAR* Name, IConsoleObject* Object)
		{
			if (const IConsoleVariable* Variable = Object ? Object->AsVariable() : nullptr)
			{
				Visit(Name, Variable->GetString());
			}
		}), TEXT("cadence."));
	}

	/** The console variables the fixture's own list for Mode gives another value than they have now: the list is applied to a scope of its own, read back and undone, so it stays the one place the mode's variables are written down. */
	static TArray<FNetPhysCVarOverride> ReadFixtureCVars(UE::Cadence::Tests::ECadenceMode Mode)
	{
		TMap<FString, FString> ValuesBefore;
		VisitCadenceCVars([&ValuesBefore](const TCHAR* Name, const FString& Value)
		{
			ValuesBefore.Add(Name, Value);
		});

		TArray<FNetPhysCVarOverride> Changed;
		UE::Cadence::Tests::FScopedCVars FixtureCVars;
		UE::Cadence::Tests::ApplyCadenceCVars(FixtureCVars, Mode, UE::Cadence::Tests::ECadenceTestProfile::Isolated);
		VisitCadenceCVars([&ValuesBefore, &Changed](const TCHAR* Name, const FString& Value)
		{
			const FString* ValueBefore = ValuesBefore.Find(Name);
			if (ValueBefore == nullptr || *ValueBefore != Value)
			{
				Changed.Add({ Name, Value });
			}
		});
		FixtureCVars.RestoreAll();
		return Changed;
	}

#if DO_ENABLE_NET_TEST
	using FPacketOverrides = TArray<TUniquePtr<UE::Net::FScopedNetEmulationOverride>, TInlineAllocator<3>>;

	/** Loses or holds back what one world sends in the frame where the fixture's one lag for every world cannot say it. */
	static void OverridePacketEmulation(FPacketOverrides& Overrides, UNetDriver* NetDriver, const FNetPhysWorldFrame& Frame, bool bFixtureDelays)
	{
		const bool bOwnDelay = !bFixtureDelays && Frame.SendDelayFrames > 0;
		if (NetDriver == nullptr || (!Frame.bDropPackets && !bOwnDelay))
		{
			return;
		}
		FPacketSimulationSettings Settings = NetDriver->PacketSimulationSettings;
		if (Frame.bDropPackets)
		{
			Settings.PktLoss = 100;
		}
		if (bOwnDelay)
		{
			Settings.PktFrameDelay = static_cast<int32>(Frame.SendDelayFrames);
		}
		Overrides.Add(MakeUnique<UE::Net::FScopedNetEmulationOverride>(NetDriver, Settings));
	}
#endif
}

FName GetCadenceOffDriverName()
{
	static const FName Name(TEXT("CadenceOff"));
	return Name;
}

FName GetCadenceFixedDriverName()
{
	static const FName Name(TEXT("CadenceFixed"));
	return Name;
}

FName GetCadenceVariableDriverName()
{
	static const FName Name(TEXT("CadenceVariable"));
	return Name;
}

FNetPhysCadenceDriver::FNetPhysCadenceDriver(UE::Cadence::Tests::ECadenceMode InMode)
	: Mode(InMode)
{
}

FNetPhysCadenceDriver::~FNetPhysCadenceDriver()
{
	ReleaseFixtureWorlds();
	WorldsDriver.Reset();
	RestorePlayerInputClass();
}

FName FNetPhysCadenceDriver::GetName() const
{
	switch (Mode)
	{
	case UE::Cadence::Tests::ECadenceMode::FixedTick:
		return GetCadenceFixedDriverName();
	case UE::Cadence::Tests::ECadenceMode::VariableTick:
		return GetCadenceVariableDriverName();
	default:
		return GetCadenceOffDriverName();
	}
}

FNetPhysDriverCapabilities FNetPhysCadenceDriver::GetCapabilitiesOf(UE::Cadence::Tests::ECadenceMode Mode)
{
	FNetPhysDriverCapabilities Capabilities;
	if (Mode == UE::Cadence::Tests::ECadenceMode::FixedTick)
	{
		Capabilities.bPhysicsResimDriven = true;
		Capabilities.bGameThreadReplay = true;
		Capabilities.bSolverOnGameThread = true;
		Capabilities.bOwnsTickOffset = true;
		/** A driven resimulation is refused while bubble resimulation is on, steps every recorded frame, and a sub-tick is one step. */
		Capabilities.bSupportsBubbleResim = false;
		Capabilities.bSupportsAdaptiveCoalescing = false;
		Capabilities.bSupportsSubStepping = false;
	}
	else if (Mode == UE::Cadence::Tests::ECadenceMode::VariableTick)
	{
		/** The solver keeps its own step, thread and resimulation; Cadence replays the game thread after the world tick. */
		Capabilities.bGameThreadReplay = true;
	}
	return Capabilities;
}

FNetPhysDriverCapabilities FNetPhysCadenceDriver::GetCapabilities() const
{
	return GetCapabilitiesOf(Mode);
}

void FNetPhysCadenceDriver::Configure(FScopedNetPhysicsSettings& Settings)
{
	ConfiguredSettings = &Settings;
	const TArray<FNetPhysCVarOverride> FixtureCVars = Private::ReadFixtureCVars(Mode);
	for (int32 Index = 0; Index < FixtureCVars.Num(); ++Index)
	{
		Settings.SetString(*FixtureCVars[Index].Name, *FixtureCVars[Index].Value);
	}
	if (Mode == UE::Cadence::Tests::ECadenceMode::FixedTick)
	{
		/** Fixed Tick steps at its own console variable, whatever the physics settings say: the step the case asked for goes there. */
		Settings.SetFloat(TEXT("cadence.FixedDeltaTime"), UPhysicsSettings::Get()->AsyncFixedTimeStepSize);
	}
}

bool FNetPhysCadenceDriver::CreateWorlds(const FNetPhysWorldOptions& Options, FNetPhysWorlds& OutWorlds, FString& OutError)
{
	if (!Options.bStandalone && Options.NumClients > MaxClients)
	{
		OutError = FString::Printf(TEXT("the Cadence test fixture cannot tick %d clients: it ticks a server, a client and one observer"), Options.NumClients);
		return false;
	}
	if (Options.bSetAppDeltaTime)
	{
		OutError = TEXT("the Cadence test fixture cannot set the application's delta time around a world tick");
		return false;
	}
	if (Mode == UE::Cadence::Tests::ECadenceMode::FixedTick && !Options.bStandalone && Options.ReplicationSystem != EReplicationSystem::Iris)
	{
		/** Refused, so the case fails here and the process lives: with its connection gone a client's world has no net driver left for the kit to ask. */
		OutError = TEXT("under Fixed Tick with the generic replication system a client loses its connection on the first replicated movement it receives (ReceiveProperties fails on ReplicatedMovement with a bit reader overflow): the worlds are not made");
		return false;
	}
	WorldsDriver = FNetPhysDriverRegistry::Get().Create(GetStockDriverName());
	if (!WorldsDriver.IsValid())
	{
		OutError = TEXT("the kit's own driver, which makes the worlds, is not registered");
		return false;
	}
	/** As the fixture's own set-up does in every mode: the clients' player input is the class Cadence records and replays. */
	SavedPlayerInputClass = UE::Cadence::Tests::SwapInCadencePlayerInput();
	if (!SavedPlayerInputClass.IsSet())
	{
		OutError = TEXT("the Cadence player input class could not be loaded");
		return false;
	}
	/** As the kit does for the engine's handshake: one completed in the lag-free ticks of connecting would leave the client's lead short by the lag. */
	const IConsoleVariable* HandshakeIntervalCVar = IConsoleManager::Get().FindConsoleVariable(Private::HandshakeIntervalCVarName, /*bTrackFrequentCalls*/ false);
	const int32 HandshakeInterval = HandshakeIntervalCVar ? HandshakeIntervalCVar->GetInt() : 0;
	if (ConfiguredSettings != nullptr && HandshakeIntervalCVar != nullptr)
	{
		ConfiguredSettings->SetInt(Private::HandshakeIntervalCVarName, 0);
	}
	const bool bWorldsCreated = WorldsDriver->CreateWorlds(Options, OutWorlds, OutError);
	if (ConfiguredSettings != nullptr && HandshakeIntervalCVar != nullptr)
	{
		ConfiguredSettings->SetInt(Private::HandshakeIntervalCVarName, HandshakeInterval);
	}
	if (!bWorldsCreated)
	{
		return false;
	}
	/** The fixture ticks the worlds it is pointed at; the kit's own driver keeps owning them. */
	CadenceFixture.TestWorld = TSharedPtr<UE::Net::FTestWorlds>(OutWorlds.TestWorlds, [](UE::Net::FTestWorlds*) {});
	CadenceFixture.ServerContext = OutWorlds.TestWorlds->Server.GetTestContext();
	WorldTickStartHandle = FWorldDelegates::OnWorldTickStart.AddRaw(this, &FNetPhysCadenceDriver::HandleWorldTickStart);
	return true;
}

bool FNetPhysCadenceDriver::BeginConnectClient(FNetPhysWorlds& Worlds, FString& OutError)
{
	if (!WorldsDriver.IsValid())
	{
		OutError = TEXT("there are no worlds to connect a client to");
		return false;
	}
	if (Worlds.ClientIds.Num() >= MaxClients)
	{
		OutError = FString::Printf(TEXT("the Cadence test fixture cannot tick client %d: it ticks a server, a client and one observer"), Worlds.ClientIds.Num());
		return false;
	}
	return WorldsDriver->BeginConnectClient(Worlds, OutError);
}

bool FNetPhysCadenceDriver::IsClientConnected(const FNetPhysWorlds& Worlds, int32 ClientIndex) const
{
	return WorldsDriver.IsValid() && WorldsDriver->IsClientConnected(Worlds, ClientIndex);
}

void FNetPhysCadenceDriver::FinishConnectClient(FNetPhysWorlds& Worlds, int32 ClientIndex)
{
	if (WorldsDriver.IsValid())
	{
		WorldsDriver->FinishConnectClient(Worlds, ClientIndex);
	}
}

void FNetPhysCadenceDriver::ReportUnsupported(EUnsupported Kind, const FString& What)
{
	bool& bAlreadyReported = bReported[static_cast<int32>(Kind)];
	if (!bAlreadyReported)
	{
		bAlreadyReported = true;
		UE_LOGF(LogNetPhysicsTests, Error, "Driver %ls: the Cadence test fixture cannot %ls", *GetName().ToString(), *What);
	}
}

void FNetPhysCadenceDriver::ReportUnsupportedFrame(const FNetPhysFrameTimes& Times, int32 NumClientSlots)
{
	if (Times.Server.NumTicks != 1)
	{
		ReportUnsupported(EUnsupported::ServerTickCount, FString::Printf(TEXT("tick the server world %d times in an engine frame: it ticks the server once in every frame"), Times.Server.NumTicks));
	}
	bool bStepsLeftInFlight = Times.Server.bLeaveStepsInFlight;
	float SharedSeconds = 0.0f;
	bool bHasSharedSeconds = false;
	for (int32 ClientIndex = 0; ClientIndex < NumClientSlots; ++ClientIndex)
	{
		const FNetPhysWorldFrame& ClientFrame = Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server;
		bStepsLeftInFlight |= ClientFrame.bLeaveStepsInFlight;
		if (ClientFrame.NumTicks > 1)
		{
			ReportUnsupported(EUnsupported::ClientTickCount, FString::Printf(TEXT("tick client %d %d times in an engine frame: a client ticks once in a frame of the server"), ClientIndex, ClientFrame.NumTicks));
		}
		if (ClientFrame.NumTicks <= 0)
		{
			continue;
		}
		if (bHasSharedSeconds && ClientFrame.Seconds != SharedSeconds)
		{
			ReportUnsupported(EUnsupported::ClientFrameSeconds, FString::Printf(TEXT("give client %d a frame time of %.6f s beside %.6f s for the client before it: the observer's frame time is the client's"), ClientIndex, ClientFrame.Seconds, SharedSeconds));
		}
		SharedSeconds = bHasSharedSeconds ? SharedSeconds : ClientFrame.Seconds;
		bHasSharedSeconds = true;
	}
	if (bStepsLeftInFlight)
	{
		ReportUnsupported(EUnsupported::StepsLeftInFlight, TEXT("leave the physics steps of a world in flight: it waits for the solver after every world tick"));
	}
}

float FNetPhysCadenceDriver::AdoptClientSlots(const FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times)
{
	UE::Net::FTestWorlds* Target = Worlds.TestWorlds;
	CadenceFixture.ServerContext = Target->Server.GetTestContext();
	CadenceFixture.ClientContext = {};
	CadenceFixture.ClientId = 0;
	CadenceFixture.ObserverContext = {};
	CadenceFixture.ObserverId = INDEX_NONE;

	float ClientSeconds = Times.Server.Seconds;
	bool bHasClientSeconds = false;
	const int32 NumClientSlots = FMath::Min(Worlds.ClientIds.Num(), MaxClients);
	for (int32 ClientIndex = 0; ClientIndex < NumClientSlots; ++ClientIndex)
	{
		const int32 ClientId = Worlds.ClientIds[ClientIndex];
		const FNetPhysWorldFrame& ClientFrame = Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server;
		/** A slot left empty is a world the fixture leaves out of the frame. */
		if (!Target->Clients.IsValidIndex(ClientId) || ClientFrame.NumTicks <= 0)
		{
			continue;
		}
		ClientSeconds = bHasClientSeconds ? ClientSeconds : ClientFrame.Seconds;
		bHasClientSeconds = true;
		if (ClientIndex == 0)
		{
			CadenceFixture.ClientId = static_cast<uint32>(ClientId);
			CadenceFixture.ClientContext = Target->Clients[ClientId].GetTestContext();
		}
		else
		{
			CadenceFixture.ObserverId = ClientId;
			CadenceFixture.ObserverContext = Target->Clients[ClientId].GetTestContext();
		}
	}
	return ClientSeconds;
}

void FNetPhysCadenceDriver::TickFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times)
{
	UE::Net::FTestWorlds* Target = Worlds.TestWorlds;
	if (Target == nullptr || !CadenceFixture.TestWorld.IsValid())
	{
		return;
	}
	const int32 NumClientSlots = FMath::Min(Worlds.ClientIds.Num(), MaxClients);
	ReportUnsupportedFrame(Times, NumClientSlots);
	const float ClientSeconds = AdoptClientSlots(Worlds, Times);

	/** The fixture holds back what every world sends by one number of frames; a frame that asks for more than that gets it on the world's net driver, where the fixture's own lag ends up too. */
	bool bFixtureDelays = true;
	bool bHasHooks = Times.Server.OnBeforeTick || Times.Server.OnAfterTick;
	for (int32 ClientIndex = 0; ClientIndex < NumClientSlots; ++ClientIndex)
	{
		const FNetPhysWorldFrame& ClientFrame = Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server;
		bFixtureDelays &= ClientFrame.SendDelayFrames == Times.Server.SendDelayFrames;
		bHasHooks |= ClientFrame.OnBeforeTick || ClientFrame.OnAfterTick;
	}
	CadenceFixture.LagFrames = bFixtureDelays ? Times.Server.SendDelayFrames : 0;

#if DO_ENABLE_NET_TEST
	Private::FPacketOverrides PacketOverrides;
	Private::OverridePacketEmulation(PacketOverrides, Target->Server.GetNetDriver(), Times.Server, bFixtureDelays);
	for (int32 ClientIndex = 0; ClientIndex < NumClientSlots; ++ClientIndex)
	{
		const int32 ClientId = Worlds.ClientIds[ClientIndex];
		const FNetPhysWorldFrame& ClientFrame = Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server;
		if (Target->Clients.IsValidIndex(ClientId) && ClientFrame.NumTicks > 0)
		{
			Private::OverridePacketEmulation(PacketOverrides, Target->Clients[ClientId].GetNetDriver(), ClientFrame, bFixtureDelays);
		}
	}
#endif

	HookedWorldFrames.Reset();
	HookedWorldIndex = INDEX_NONE;
	if (bHasHooks)
	{
		HookedWorldFrames.Add(Times.Server);
		for (int32 ClientIndex = 0; ClientIndex < NumClientSlots; ++ClientIndex)
		{
			HookedWorldFrames.Add(Times.Clients.IsValidIndex(ClientIndex) ? Times.Clients[ClientIndex] : Times.Server);
		}
	}

	CadenceFixture.TickTimes(Times.Server.Seconds, ClientSeconds);

	EndHookedWorldTick();
	HookedWorldFrames.Reset();
}

void FNetPhysCadenceDriver::HandleWorldTickStart(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (HookedWorldFrames.IsEmpty())
	{
		return;
	}
	int32 WorldIndex = INDEX_NONE;
	if (World == CadenceFixture.ServerContext.World)
	{
		WorldIndex = 0;
	}
	else if (World == CadenceFixture.ClientContext.World)
	{
		WorldIndex = 1;
	}
	else if (World == CadenceFixture.ObserverContext.World)
	{
		WorldIndex = 2;
	}
	/** A world that ticks several times in its frame, in sub-ticks, stays inside its one pair of hooks. */
	if (WorldIndex == HookedWorldIndex || !HookedWorldFrames.IsValidIndex(WorldIndex))
	{
		return;
	}
	EndHookedWorldTick();
	HookedWorldIndex = WorldIndex;
	if (HookedWorldFrames[WorldIndex].OnBeforeTick)
	{
		HookedWorldFrames[WorldIndex].OnBeforeTick();
	}
}

void FNetPhysCadenceDriver::EndHookedWorldTick()
{
	if (HookedWorldFrames.IsValidIndex(HookedWorldIndex) && HookedWorldFrames[HookedWorldIndex].OnAfterTick)
	{
		HookedWorldFrames[HookedWorldIndex].OnAfterTick();
	}
	HookedWorldIndex = INDEX_NONE;
}

void FNetPhysCadenceDriver::SettlePhysics(const UWorld* World)
{
	if (WorldsDriver.IsValid())
	{
		WorldsDriver->SettlePhysics(World);
	}
}

void FNetPhysCadenceDriver::ReleaseFixtureWorlds()
{
	if (WorldTickStartHandle.IsValid())
	{
		FWorldDelegates::OnWorldTickStart.Remove(WorldTickStartHandle);
		WorldTickStartHandle.Reset();
	}
	HookedWorldFrames.Reset();
	HookedWorldIndex = INDEX_NONE;
	/** Without worlds the fixture's teardown ticks nothing and only puts its own members back. */
	CadenceFixture.TestWorld.Reset();
	CadenceFixture.ServerContext = {};
	CadenceFixture.ClientContext = {};
	CadenceFixture.ObserverContext = {};
	CadenceFixture.TearDown();
}

void FNetPhysCadenceDriver::RestorePlayerInputClass()
{
	if (SavedPlayerInputClass.IsSet())
	{
		UInputSettings::SetDefaultPlayerInputClass(SavedPlayerInputClass.GetValue());
		SavedPlayerInputClass.Reset();
	}
}

void FNetPhysCadenceDriver::DestroyWorlds(FNetPhysWorlds& Worlds)
{
	ReleaseFixtureWorlds();
	if (WorldsDriver.IsValid())
	{
		WorldsDriver->DestroyWorlds(Worlds);
		WorldsDriver.Reset();
	}
	Worlds = FNetPhysWorlds();
	RestorePlayerInputClass();
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
