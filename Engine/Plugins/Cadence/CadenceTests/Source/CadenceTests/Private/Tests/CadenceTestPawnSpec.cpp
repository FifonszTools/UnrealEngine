// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// The test pawn as a host of the state cache: what it does with a server state the cache declines.

#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The pawn has no stock path, so it applies a declined state itself, as the state cache assumes of every caller. */
BEGIN_DEFINE_SPEC(FCadenceTestPawnSpec, "Cadence.Tests.Fixture.TestPawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ClientPawn;

	/** Worlds under the variable tick with an enrolled pawn on both sides, settled; bChain runs the pawn's links too. */
	bool SetUpPawns(bool bChain);
END_DEFINE_SPEC(FCadenceTestPawnSpec)

bool FCadenceTestPawnSpec::SetUpPawns(bool bChain)
{
	using namespace UE::Cadence::Tests;
	FCadenceTestPawnParams Params;
	Params.bChain = bChain;
	ACadenceTestPawn::NextParams = Params;
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(400))
	{
		AddError(TEXT("Cadence did not engage on both sides within 400 ticks"));
		return false;
	}
	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Client = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ServerPawn = Server;
		ClientPawn = Client;
		return Server != nullptr && Client != nullptr && Server->IsEnrolled() && Client->IsEnrolled();
	}, 400);
	if (!bPawns)
	{
		AddError(TEXT("No enrolled test pawn on both sides within 400 ticks"));
		return false;
	}
	Fixture.Tick(60);
	return true;
}

void FCadenceTestPawnSpec::Define()
{
	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	It("applies a server state the state cache declines", [this]()
	{
		if (!SetUpPawns(false))
		{
			return;
		}
		/** With client prediction off the cache declines every state, and holds it as the pawn's last real one. */
		Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
		if (!ServerPawn.IsValid())
		{
			AddError(TEXT("The server pawn is gone after settling"));
			return;
		}
		if (!TestFalse(TEXT("client prediction reads off"), UCadenceSubsystem::IsClientPredictionEnabled()))
		{
			return;
		}
		const FVector Moved = ServerPawn->GetActorLocation() + FVector(300.0, 0.0, 0.0);
		ServerPawn->SetActorLocation(Moved);
		Fixture.Tick(30);
		if (!TestTrue(TEXT("both pawns are still there"), ServerPawn.IsValid() && ClientPawn.IsValid()))
		{
			return;
		}
		TestTrue(TEXT("the server pawn stayed where it was put"), ServerPawn->GetActorLocation().Equals(Moved, 1.0));
		const double Off = FVector::Dist(ClientPawn->GetActorLocation(), Moved);
		TestTrue(FString::Printf(TEXT("the client pawn stands where the server's state put it (%.1f cm off)"), Off), Off <= 1.0);
	});

	It("applies a link's server state the state cache declines", [this]()
	{
		if (!SetUpPawns(true))
		{
			return;
		}
		Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
		UCadenceTestLink* ServerLink = ServerPawn.IsValid() ? ServerPawn->GetLink(0) : nullptr;
		if (ServerLink == nullptr)
		{
			AddError(TEXT("The server pawn has no first link"));
			return;
		}
		if (!TestFalse(TEXT("client prediction reads off"), UCadenceSubsystem::IsClientPredictionEnabled()))
		{
			return;
		}
		/** No tick moves the first link along Z, so only the server's state can carry this to the client. */
		ServerLink->Location.Z += 500.0;
		Fixture.Tick(30);
		const UCadenceTestLink* ServerAfter = ServerPawn.IsValid() ? ServerPawn->GetLink(0) : nullptr;
		const UCadenceTestLink* ClientAfter = ClientPawn.IsValid() ? ClientPawn->GetLink(0) : nullptr;
		if (ServerAfter == nullptr || ClientAfter == nullptr)
		{
			AddError(TEXT("A pawn lost its first link"));
			return;
		}
		const double Off = FMath::Abs(ClientAfter->Location.Z - ServerAfter->Location.Z);
		TestTrue(FString::Printf(TEXT("the client's link stands at the height the server's state gave it (%.1f cm off)"), Off), Off <= 1.0);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
