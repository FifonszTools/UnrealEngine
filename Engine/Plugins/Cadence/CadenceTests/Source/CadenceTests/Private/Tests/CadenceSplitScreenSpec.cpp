// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"
#include "Cadence/CadenceClientManager.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/ChildConnection.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Net/OnlineEngineInterface.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Under cadence.AllowSplitScreen 0 a client connection that carries splitscreen players gets no Cadence client manager, so its client runs the stock tick, while other connections keep Cadence. */
BEGIN_DEFINE_SPEC(FCadenceSplitScreenSpec, "Cadence.Tests.SplitScreen", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	static constexpr int32 MaxWaitTicks = 300;
	bool SetUpWorlds(UE::Cadence::Tests::ECadenceMode Mode);
	/** Joins a second local player on the client's connection and waits for the server's child connection to have its controller. */
	bool AddSecondLocalPlayer();
	/** The client's splitscreen player leaves, and the server removes its child connection. */
	bool RemoveSecondLocalPlayer();
	UNetConnection* ServerConnectionOf(uint32 ClientId) const;
	ACadenceClientManager* ServerManagerOf(uint32 ClientId) const;
	static bool IsEngaged(UWorld* World)
	{
		return UCadenceSubsystem::GetActiveFor(World) != nullptr;
	}
END_DEFINE_SPEC(FCadenceSplitScreenSpec)

bool FCadenceSplitScreenSpec::SetUpWorlds(UE::Cadence::Tests::ECadenceMode Mode)
{
	// The <predicts> splitscreen cut-off would also disengage the client, through the circuit breaker Cadence follows.
	Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 0);
	Fixture.CVars.SetInt(TEXT("cadence.AllowSplitScreen"), 0);
	UE::Cadence::Tests::FFixtureOptions Options;
	Options.bConnectObserver = true;
	Options.CadenceMode = Mode;
	return Fixture.SetUp(*this, Options);
}

bool FCadenceSplitScreenSpec::AddSecondLocalPlayer()
{
	UGameInstance* ClientGameInstance = Fixture.ClientContext.World->GetGameInstance();
	if (!TestNotNull(TEXT("the client world has a game instance"), ClientGameInstance))
	{
		return false;
	}
	{
		UE::Cadence::Tests::FScopedGWorld ClientScope(Fixture.ClientContext.World);
		FString Error;
		ULocalPlayer* SecondPlayer = ClientGameInstance->CreateLocalPlayer(FPlatformMisc::GetPlatformUserForUserIndex(1), Error, /*bSpawnPlayerController*/ false);
		if (!TestNotNull(FString::Printf(TEXT("a second local player was created (%s)"), *Error), SecondPlayer))
		{
			return false;
		}
		SecondPlayer->SetCachedUniqueNetId(FUniqueNetIdRepl(UOnlineEngineInterface::Get()->CreateUniquePlayerIdWrapper(TEXT("CadenceSplitScreenPlayer"), FName(TEXT("NULL")))));
		TArray<FString> JoinOptions;
		SecondPlayer->SendSplitJoin(JoinOptions);
	}

	return TestTrue(TEXT("the server spawned a controller for the splitscreen player"), Fixture.TickUntil([this]()
	{
		const UNetConnection* Parent = ServerConnectionOf(Fixture.ClientId);
		const UNetDriver* ClientDriver = Fixture.ClientContext.World->GetNetDriver();
		const UNetConnection* ClientServerConnection = ClientDriver ? ClientDriver->ServerConnection.Get() : nullptr;
		return Parent && Parent->Children.Num() == 1 && Parent->Children[0] && Parent->Children[0]->PlayerController
			&& ClientServerConnection && ClientServerConnection->Children.Num() == 1;
	}, MaxWaitTicks));
}

bool FCadenceSplitScreenSpec::RemoveSecondLocalPlayer()
{
	const UNetDriver* ClientDriver = Fixture.ClientContext.World->GetNetDriver();
	UNetConnection* ServerConnection = ClientDriver ? ClientDriver->ServerConnection.Get() : nullptr;
	if (ServerConnection == nullptr || ServerConnection->Children.Num() != 1)
	{
		AddError(TEXT("The client's connection has no splitscreen child to remove"));
		return false;
	}
	{
		UE::Cadence::Tests::FScopedGWorld ClientScope(Fixture.ClientContext.World);
		ServerConnection->Children[0]->CloseAndRemoveChild(UE::Net::ECloseChildFlags::SendCloseMessage);
	}

	return TestTrue(TEXT("the server removed the splitscreen player's child connection"), Fixture.TickUntil([this]()
	{
		const UNetConnection* Parent = ServerConnectionOf(Fixture.ClientId);
		return Parent && Parent->Children.IsEmpty();
	}, MaxWaitTicks));
}

UNetConnection* FCadenceSplitScreenSpec::ServerConnectionOf(uint32 ClientId) const
{
	const APlayerController* PC = Fixture.TestWorld ? Fixture.TestWorld->GetServerPlayerControllerOfClient(ClientId) : nullptr;
	return PC ? PC->GetNetConnection() : nullptr;
}

ACadenceClientManager* FCadenceSplitScreenSpec::ServerManagerOf(uint32 ClientId) const
{
	const UCadenceSubsystem* Server = Fixture.ServerContext.World ? Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	const UNetConnection* Connection = ServerConnectionOf(ClientId);
	return Server && Connection ? Server->FindManagerForConnection(Connection) : nullptr;
}

void FCadenceSplitScreenSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	It("turns Cadence off for a connection when a splitscreen player joins it, and keeps it on the other connection", [this]()
	{
		if (!SetUpWorlds(ECadenceMode::VariableTick) || !TestTrue(TEXT("Cadence engaged everywhere"), Fixture.TickUntilEngaged(MaxWaitTicks)))
		{
			return;
		}
		TestNotNull(TEXT("the client's connection has a manager before the splitscreen player joins"), ServerManagerOf(Fixture.ClientId));

		if (!AddSecondLocalPlayer())
		{
			return;
		}
		TestTrue(TEXT("the client returns to the stock tick"), Fixture.TickUntil([this]() { return !IsEngaged(Fixture.ClientContext.World); }, MaxWaitTicks));
		TestNull(TEXT("the server has no manager for the splitscreen connection"), ServerManagerOf(Fixture.ClientId));

		Fixture.Tick(60);
		TestFalse(TEXT("the client stays on the stock tick"), IsEngaged(Fixture.ClientContext.World));
		TestTrue(TEXT("the server stays engaged"), IsEngaged(Fixture.ServerContext.World));
		TestTrue(TEXT("the observer stays engaged"), IsEngaged(Fixture.ObserverContext.World));
		TestNotNull(TEXT("the observer's connection keeps its manager"), ServerManagerOf(static_cast<uint32>(Fixture.ObserverId)));
	});

	It("never engages a connection that carries splitscreen players when Cadence turns on", [this]()
	{
		if (!SetUpWorlds(ECadenceMode::Off) || !AddSecondLocalPlayer())
		{
			return;
		}
		Fixture.Tick(10);
		if (!TestFalse(TEXT("Cadence is off on the server before it turns on"), IsEngaged(Fixture.ServerContext.World)))
		{
			return;
		}
		ApplyCadenceCVars(Fixture.CVars, ECadenceMode::VariableTick);
		const bool bObserverEngaged = Fixture.TickUntil([this]() { return IsEngaged(Fixture.ServerContext.World) && IsEngaged(Fixture.ObserverContext.World); }, MaxWaitTicks);
		if (!TestTrue(TEXT("the server and the observer engage"), bObserverEngaged))
		{
			return;
		}
		Fixture.Tick(60);
		TestFalse(TEXT("the splitscreen client never engages"), IsEngaged(Fixture.ClientContext.World));
		TestNull(TEXT("the server has no manager for the splitscreen connection"), ServerManagerOf(Fixture.ClientId));
	});

	It("never engages a connection whose splitscreen player joined and left while Cadence was off", [this]()
	{
		if (!SetUpWorlds(ECadenceMode::Off) || !AddSecondLocalPlayer())
		{
			return;
		}
		if (!RemoveSecondLocalPlayer())
		{
			return;
		}

		Fixture.Tick(10);
		if (!TestFalse(TEXT("Cadence is off on the server before it turns on"), IsEngaged(Fixture.ServerContext.World)))
		{
			return;
		}
		ApplyCadenceCVars(Fixture.CVars, ECadenceMode::VariableTick);
		const bool bObserverEngaged = Fixture.TickUntil([this]() { return IsEngaged(Fixture.ServerContext.World) && IsEngaged(Fixture.ObserverContext.World); }, MaxWaitTicks);
		if (!TestTrue(TEXT("the server and the observer engage"), bObserverEngaged))
		{
			return;
		}
		Fixture.Tick(60);
		TestFalse(TEXT("the client never engages"), IsEngaged(Fixture.ClientContext.World));
		TestNull(TEXT("the server has no manager for the connection"), ServerManagerOf(Fixture.ClientId));
	});

	It("keeps the connection off after its splitscreen player leaves, through a re-engagement", [this]()
	{
		if (!SetUpWorlds(ECadenceMode::VariableTick) || !TestTrue(TEXT("Cadence engaged everywhere"), Fixture.TickUntilEngaged(MaxWaitTicks)) || !AddSecondLocalPlayer())
		{
			return;
		}
		if (!TestTrue(TEXT("the client returns to the stock tick"), Fixture.TickUntil([this]() { return !IsEngaged(Fixture.ClientContext.World); }, MaxWaitTicks)))
		{
			return;
		}

		if (!RemoveSecondLocalPlayer())
		{
			return;
		}

		// The worlds share one process, so the observer still holds the server's config when its own cadence.Enable goes to 0.
		AddExpectedMessagePlain(TEXT("but this client has cadence.Enable 0"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
		Fixture.CVars.SetInt(TEXT("cadence.Enable"), 0);
		Fixture.Tick(10);
		Fixture.CVars.SetInt(TEXT("cadence.Enable"), 1);
		const bool bObserverEngaged = Fixture.TickUntil([this]() { return IsEngaged(Fixture.ServerContext.World) && IsEngaged(Fixture.ObserverContext.World); }, MaxWaitTicks);
		if (!TestTrue(TEXT("the server and the observer engage again"), bObserverEngaged))
		{
			return;
		}
		Fixture.Tick(60);
		TestFalse(TEXT("the client stays on the stock tick"), IsEngaged(Fixture.ClientContext.World));
		TestNull(TEXT("the server has no manager for the connection"), ServerManagerOf(Fixture.ClientId));
	});

	It("keeps Cadence on a splitscreen connection under cadence.AllowSplitScreen 1", [this]()
	{
		if (!SetUpWorlds(ECadenceMode::VariableTick) || !TestTrue(TEXT("Cadence engaged everywhere"), Fixture.TickUntilEngaged(MaxWaitTicks)))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.AllowSplitScreen"), 1);
		if (!AddSecondLocalPlayer())
		{
			return;
		}
		Fixture.Tick(60);
		TestTrue(TEXT("the client stays engaged"), IsEngaged(Fixture.ClientContext.World));
		TestNotNull(TEXT("the client's connection keeps its manager"), ServerManagerOf(Fixture.ClientId));
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
