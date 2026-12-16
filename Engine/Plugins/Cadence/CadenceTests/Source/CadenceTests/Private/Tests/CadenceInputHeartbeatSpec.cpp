// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The server's input heartbeat: one entry a step for each player who holds something, none for a player who does not. */
BEGIN_DEFINE_SPEC(FCadenceInputHeartbeatSpec, "Cadence.Tests.Input.Heartbeat", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	TWeakObjectPtr<UEnhancedInputLocalPlayerSubsystem> OwnerInput;

	/** What the server sent over a run of frames. */
	struct FSent
	{
		uint64 Entries = 0;
		int64 Steps = 0;
	};

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode);
	/** Runs Ticks frames with the owner's stick held at Stick (zero: not held). */
	FSent Run(int32 Ticks, const FVector2D& Stick);
	/** A short hold and its release, then frames enough for its end to leave the replication window: the player has input on the server and holds nothing. */
	void HoldOnceAndSettle();
END_DEFINE_SPEC(FCadenceInputHeartbeatSpec)

bool FCadenceInputHeartbeatSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;

	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	Fixture.LagFrames = 2;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.bConnectObserver = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server, the owner and the observer within 300 ticks"));
		return false;
	}
	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Owner = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ACadenceTestPawn* Proxy = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, static_cast<uint32>(Fixture.ObserverId)) : nullptr;
		return Server != nullptr && Owner != nullptr && Proxy != nullptr && Server->IsEnrolled() && Owner->IsEnrolled() && Proxy->IsEnrolled();
	}, 300);
	if (!bPawns)
	{
		AddError(TEXT("No enrolled test pawn on the server, the owner and the observer within 300 ticks"));
		return false;
	}
	OwnerInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
	if (!OwnerInput.IsValid())
	{
		AddError(TEXT("The owner has no Enhanced Input local player subsystem"));
		return false;
	}
	Fixture.Tick(30);
	return true;
}

FCadenceInputHeartbeatSpec::FSent FCadenceInputHeartbeatSpec::Run(int32 Ticks, const FVector2D& Stick)
{
	FSent Sent;
	UWorld* ServerWorld = Fixture.ServerContext.World;
	const UCadenceInputSubsystem* CadenceInput = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
	UEnhancedInputLocalPlayerSubsystem* Input = OwnerInput.Get();
	if (CadenceInput == nullptr || Input == nullptr)
	{
		AddError(TEXT("The server has no Cadence input subsystem, or the owner no input subsystem"));
		return Sent;
	}
	const uint64 EntriesBefore = CadenceInput->GetNumHeartbeatEntriesSent();
	const int64 StepBefore = static_cast<int64>(UCadenceSubsystem::GetCadenceServerFrameNumber(ServerWorld));
	for (int32 Tick = 0; Tick < Ticks; ++Tick)
	{
		if (!Stick.IsZero())
		{
			Input->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		Fixture.Tick(1);
	}
	Sent.Entries = CadenceInput->GetNumHeartbeatEntriesSent() - EntriesBefore;
	Sent.Steps = static_cast<int64>(UCadenceSubsystem::GetCadenceServerFrameNumber(ServerWorld)) - StepBefore;
	return Sent;
}

void FCadenceInputHeartbeatSpec::HoldOnceAndSettle()
{
	Run(10, FVector2D(1.0, 0.0));
	Run(40, FVector2D::ZeroVector);
}

void FCadenceInputHeartbeatSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		OwnerInput.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));

		It(*(TEXT("it names a player while that player holds something and for a replication window after, and nobody otherwise") + Suffix), [this, Mode]()
		{
			const IConsoleVariable* WindowCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Input.ReplicationWindow"));
			if (!TestNotNull(TEXT("cadence.Input.ReplicationWindow exists"), WindowCVar) || !SetUpWorlds(Mode))
			{
				return;
			}
			HoldOnceAndSettle();

			const FSent Idle = Run(40, FVector2D::ZeroVector);
			const FSent Held = Run(40, FVector2D(1.0, 0.0));
			const FSent Ending = Run(30, FVector2D::ZeroVector);
			const FSent IdleAgain = Run(40, FVector2D::ZeroVector);
			AddInfo(FString::Printf(TEXT("HEARTBEAT|%s|idle %llu entries in %lld steps|held %llu in %lld|ending %llu in %lld|idle again %llu in %lld"), FFrameTimes::Name(Mode),
				Idle.Entries, Idle.Steps, Held.Entries, Held.Steps, Ending.Entries, Ending.Steps, IdleAgain.Entries, IdleAgain.Steps));
			const int64 Window = WindowCVar->GetInt();
			TestEqual(TEXT("with nobody holding, no entry is sent"), static_cast<int64>(Idle.Entries), static_cast<int64>(0));
			TestTrue(FString::Printf(TEXT("while the owner holds the stick it is named about once a step and nobody else is: %llu entries in %lld steps"), Held.Entries, Held.Steps),
				Held.Steps > 0 && static_cast<int64>(Held.Entries) >= Held.Steps / 2 && static_cast<int64>(Held.Entries) <= Held.Steps + Window);
			TestTrue(FString::Printf(TEXT("the end of the hold is still dated, for no more steps than the replication window and the owner's lead: %llu entries"), Ending.Entries),
				Ending.Entries >= 1 && static_cast<int64>(Ending.Entries) <= 2 * Window + 8);
			TestEqual(TEXT("and once that window has passed, no entry is sent again"), static_cast<int64>(IdleAgain.Entries), static_cast<int64>(0));
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
