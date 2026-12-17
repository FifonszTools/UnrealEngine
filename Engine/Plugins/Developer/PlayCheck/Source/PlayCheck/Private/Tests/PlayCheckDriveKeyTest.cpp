// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "Components/InputComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInput.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "InputKeyEventArgs.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "PlayCheckBurstManager.h"
#include "PlayCheckDriveManager.h"
#include "PlayCheckInputManifest.h"
#include "PlayCheckModule.h"
#include "PlayCheckPlayers.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

// The key channel and the legacy listing against a player the test sets up itself: a transient Game world registered as a
// world context, so the player resolver finds it, with a local player, a controller and a legacy player input of its own,
// and a drive manager of the test's own, so nothing a live session runs is touched. Nothing ticks, so every input a drive
// sends stays in the player input's accumulators, where the test reads it, and GFrameCounter holds still.
namespace PlayCheckDriveKeyTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	const FKey& HeldButton = EKeys::F6;
	const FKey& OtherButton = EKeys::F7;
	const FKey& BoundButton = EKeys::F8;
	const FKey& ForeignButton = EKeys::F10;

	class FScopedTestGameWorld
	{
	public:
		explicit FScopedTestGameWorld(const int32 PIEInstance)
		{
			check(GEngine);
			World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
			check(World);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			WorldContext.PIEInstance = PIEInstance;
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
		}

		~FScopedTestGameWorld()
		{
			World->EndPlay(EEndPlayReason::Quit);
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(/*bInformEngineOfWorld=*/false);
		}

		UWorld* Get() const { return World; }

	private:
		UWorld* World = nullptr;
	};

	// A local player and a player controller spawned in the world, linked both ways, the controller with a legacy player
	// input and an input component. The player input starts with none of the configured debug exec bindings, so no key a test
	// drives runs one unless the test adds it. The controller goes with its world; the game instance and local player are held
	// for the test and handed to the garbage collector after it.
	class FScopedTestPlayer
	{
	public:
		explicit FScopedTestPlayer(UWorld* const World)
		{
			check(World);
			FWorldContext* const WorldContext = GEngine->GetWorldContextFromWorld(World);
			check(WorldContext);
			GameInstance.Reset(NewObject<UGameInstance>(GEngine));
			LocalPlayer.Reset(NewObject<ULocalPlayer>(GEngine));
			WorldContext->OwningGameInstance = GameInstance.Get();
			Controller = SpawnControllerWithInput(*World);
			Controller->Player = LocalPlayer.Get();
			LocalPlayer->PlayerController = Controller;
		}

		static APlayerController* SpawnControllerWithInput(UWorld& World)
		{
			APlayerController* const SpawnedController = World.SpawnActor<APlayerController>(APlayerController::StaticClass(), FTransform::Identity);
			check(SpawnedController);
			SpawnedController->PlayerInput = NewObject<UPlayerInput>(SpawnedController);
			SpawnedController->PlayerInput->DebugExecBindings.Reset();
			SpawnedController->InputComponent = NewObject<UInputComponent>(SpawnedController);
			return SpawnedController;
		}

		APlayerController* Controller = nullptr;

	private:
		TStrongObjectPtr<UGameInstance> GameInstance;
		TStrongObjectPtr<ULocalPlayer> LocalPlayer;
	};

	// The tests add a play world to the engine's context list, which a live PIE session or a capture in flight would then see
	// as a player of its own; refuse rather than disturb either.
	bool RefuseWhileSomethingIsLive(FAutomationTestBase& Test)
	{
		const FPlayCheckBurstManager& ModuleManager = FPlayCheckModule::Get();
		if (!ModuleManager.IsIdle())
		{
			Test.AddError(FString::Printf(TEXT("a capture is in flight (token=%llu) -- run this with no capture running"), ModuleManager.GetActiveRunToken()));
			return true;
		}
		if (!UE::PlayCheck::ListLivePlayers().IsEmpty())
		{
			Test.AddError(FString::Printf(TEXT("a play session is live (%s) -- run this with no PIE session open"), *UE::PlayCheck::DescribeLivePlayers()));
			return true;
		}
		return false;
	}

	FPlayCheckDriveManager::FInjectionRequest MakeKeyRequest(const FKey& Key, const double Value, const int32 Frames, const FString& AskedName = FString())
	{
		FPlayCheckDriveManager::FInjectionRequest Request;
		Request.Key = Key;
		Request.Value = FVector(Value, 0.0, 0.0);
		Request.Frames = Frames;
		Request.AskedName = AskedName.IsEmpty() ? Key.GetFName().ToString() : AskedName;
		return Request;
	}

	// The events of one kind the player input holds for the key, unread.
	int32 CountUnreadEvents(const APlayerController& Controller, const FKey& Key, const EInputEvent Event)
	{
		const FKeyState* const KeyState = Controller.PlayerInput->GetKeyState(Key);
		return KeyState != nullptr ? KeyState->EventAccumulator[Event].Num() : 0;
	}

	void SendRawKey(APlayerController& Controller, const FKey& Key, const EInputEvent Event)
	{
		Controller.PlayerInput->InputKey(FInputKeyEventArgs::CreateSimulated(Key, Event, Event == IE_Pressed ? 1.0f : 0.0f));
	}

	// What a watch delivered; shared with the watch, so one delivered after the test has moved on writes nowhere it should not.
	struct FWatchedDrive
	{
		bool bFinished = false;
		FPlayCheckDriveResult Result;
		FString Error;
	};

	// Delivered at once when the drive has already ended; otherwise the copy returned stays unfinished.
	FWatchedDrive WatchNow(FPlayCheckDriveManager& Manager, const int32 DriveId)
	{
		const TSharedRef<FWatchedDrive> Watched = MakeShared<FWatchedDrive>();
		Manager.WatchDrive(DriveId, [Watched](const FPlayCheckDriveResult& Finished, const FString& Error)
		{
			Watched->Result = Finished;
			Watched->Error = Error;
			Watched->bFinished = true;
		});
		return *Watched;
	}

	// Tests that advance their drives do it by hand: one engine frame is counted on and the manager ticked, as its core ticker
	// does after a world tick. The player input is never processed, so what the drive sends stays queued where the test reads it.
	FWatchedDrive TickAndWatch(FPlayCheckDriveManager& Manager, const int32 DriveId)
	{
		++GFrameCounter;
		Manager.Tick();
		return WatchNow(Manager, DriveId);
	}

	bool IsHandedTo(const FPlayCheckDriveResult& Result, const int32 DriveId)
	{
		return Result.Notes.ContainsByPredicate([DriveId](const FString& Note) { return Note.Contains(FString::Printf(TEXT("handed to drive %d"), DriveId)); });
	}

	// An aim on the test player, whose look is legacy: with no Enhanced Input, it steers the MouseX and MouseY keys.
	int32 StartAim(FPlayCheckDriveManager& Manager, UWorld& World, APlayerController& Controller, const FVector& Target, const int32 Frames, FString& OutError)
	{
		FPlayCheckDriveManager::FAimRequest Request;
		Request.Location = Target;
		Request.Frames = Frames;
		TArray<FPlayCheckDriveManager::FPreparedDrive> Batch;
		if (!Manager.PrepareAim(World, Controller, Request, FString::Printf(TEXT("aim at %s"), *Target.ToCompactString()), Batch.AddDefaulted_GetRef(), OutError))
		{
			return 0;
		}
		const TArray<int32> DriveIds = Manager.BeginBatch(MoveTemp(Batch), OutError);
		return DriveIds.IsEmpty() ? 0 : DriveIds[0];
	}

	// The game an aim plays against, since nothing ticks the test world: it turns the view (the controller's own rotation, which its
	// view point reads while the camera manager has never updated) by the mouse samples the drive sent, at its own degrees per unit,
	// and leaves the key state and the world's real clock as a world tick would. The control rotation is never touched, so it shows what the aim wrote.
	struct FSimulatedLook
	{
		double YawPerUnit = 0.0;
		double PitchPerUnit = 0.0;

		void Tick(UWorld& World, APlayerController& Controller) const
		{
			World.RealTimeSeconds += 1.0 / 60.0;
			USceneComponent* const ViewComponent = Controller.GetRootComponent();
			check(ViewComponent);
			FRotator View = ViewComponent->GetComponentRotation();
			for (const FKey& Key : { EKeys::MouseX, EKeys::MouseY })
			{
				FKeyState* const KeyState = Controller.PlayerInput->GetKeyState(Key);
				check(KeyState);
				const double Sample = KeyState->RawValueAccumulator.X;
				if (Key == EKeys::MouseX)
				{
					View.Yaw += Sample * YawPerUnit;
				}
				else
				{
					View.Pitch += Sample * PitchPerUnit;
				}
				KeyState->RawValue.X = Sample;
				KeyState->RawValueAccumulator = FVector::ZeroVector;
				KeyState->ResetSampleCount();
			}
			View.Pitch = FMath::Clamp(FRotator::NormalizeAxis(View.Pitch), -89.0, 89.0);
			ViewComponent->SetWorldRotation(View);
		}
	};

	// Ticks the game and the manager until the drive ends, or MaxTicks have run.
	FWatchedDrive RunAim(FPlayCheckDriveManager& Manager, UWorld& World, APlayerController& Controller, const FSimulatedLook& Look, const int32 DriveId, const int32 MaxTicks)
	{
		FWatchedDrive Watched;
		for (int32 TickNumber = 0; TickNumber < MaxTicks && !Watched.bFinished; ++TickNumber)
		{
			Look.Tick(World, Controller);
			Watched = TickAndWatch(Manager, DriveId);
		}
		return Watched;
	}

	// The angle between the controller's view and Target, as the aim measures it.
	double ViewAngleTo(const APlayerController& Controller, const FVector& Target)
	{
		FVector ViewLocation;
		FRotator ViewRotation;
		Controller.GetPlayerViewPoint(ViewLocation, ViewRotation);
		return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(ViewRotation.Vector() | (Target - ViewLocation).GetSafeNormal(), -1.0, 1.0)));
	}
}

// A cancel lands while the press it sent is still queued for the next tick, so the release waits until that tick has run, and
// the key is refused to a new drive until then; the release still owed goes out at shutdown. An axis key's zero sample waits
// the same way.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveKeyCancelDefersReleaseTest, "PlayCheck.Drive.KeyCancelDefersRelease", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveKeyCancelDefersReleaseTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	FPlayCheckDriveManager Manager;

	FString Error;
	const int32 ButtonDrive = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6"), Error);
	if (!TestTrue(FString::Printf(TEXT("the button drive starts (error: %s)"), *Error), ButtonDrive > 0))
	{
		return false;
	}
	TestEqual(TEXT("its press is queued"), CountUnreadEvents(Controller, HeldButton, IE_Pressed), 1);

	TestEqual(TEXT("Cancel ends the drive"), Manager.Cancel({ ButtonDrive }), 1);
	TestEqual(TEXT("no release is sent onto the press's own tick"), CountUnreadEvents(Controller, HeldButton, IE_Released), 0);
	TestFalse(TEXT("the release still owed keeps the manager busy"), Manager.IsIdle());

	const int32 Redrive = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6 again"), Error);
	TestEqual(TEXT("the key is refused until the game has read its release"), Redrive, 0);
	TestTrue(FString::Printf(TEXT("the refusal says how long to wait (got: %s)"), *Error), Error.Contains(TEXT("has not read the release yet")) && Error.Contains(TEXT("WaitFrames 2")));

	const int32 AxisDrive = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(EKeys::MouseX, 2.5, 10) }, TEXT("hold MouseX"), Error);
	if (!TestTrue(FString::Printf(TEXT("the axis drive starts (error: %s)"), *Error), AxisDrive > 0))
	{
		return false;
	}
	TestEqual(TEXT("Cancel ends the axis drive"), Manager.Cancel({ AxisDrive }), 1);
	const FKeyState* const HeldMouseState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX has key state"), HeldMouseState))
	{
		TestEqual(TEXT("only the held sample is queued: a zero now would be summed with it"), static_cast<int32>(HeldMouseState->GetSampleCount()), 1);
	}

	Manager.Shutdown();
	TestTrue(TEXT("shutdown sends the releases still owed"), Manager.IsIdle());
	TestEqual(TEXT("the button's release is sent once"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	const FKeyState* const ReleasedMouseState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX still has key state"), ReleasedMouseState))
	{
		TestEqual(TEXT("the axis gets its zero sample"), static_cast<int32>(ReleasedMouseState->GetSampleCount()), 2);
		TestEqual(TEXT("the zero sample adds nothing"), ReleasedMouseState->RawValueAccumulator.X, 2.5);
	}
	return true;
}

// A key a running drive holds is taken over by a new drive on it with no release between them: the key is not pressed again,
// the old drive completes at once with a note saying where its key went, and the new drive's budget decides when the key is
// released. A one-frame tap of a held key is refused, naming the holding drive, and a batch with one refused drive applies no
// input and hands nothing over; so is a batch two of whose drives hold the same key.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveHeldKeyAndAtomicBatchTest, "PlayCheck.Drive.HeldKeyAndAtomicBatch", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveHeldKeyAndAtomicBatchTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	const int64 StartFrame = static_cast<int64>(GFrameCounter);
	FString Error;
	const int32 HoldingDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6"), Error);
	if (!TestTrue(FString::Printf(TEXT("the first drive starts (error: %s)"), *Error), HoldingDrive > 0))
	{
		return false;
	}

	TArray<FPlayCheckDriveManager::FPreparedDrive> Batch;
	TestTrue(FString::Printf(TEXT("a drive on another key prepares (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(OtherButton, 1.0, 10) }, TEXT("hold F7"), Batch.AddDefaulted_GetRef(), Error));
	TestTrue(FString::Printf(TEXT("a tap of the held key prepares, the hold being checked as the batch begins (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 1) }, TEXT("tap F6"), Batch.AddDefaulted_GetRef(), Error));
	const TArray<int32> BatchIds = Manager.BeginBatch(MoveTemp(Batch), Error);
	TestTrue(TEXT("the batch is refused"), BatchIds.IsEmpty());
	TestTrue(FString::Printf(TEXT("the refusal names the holding drive and why a tap cannot take the key over (got: %s)"), *Error),
		Error.Contains(FString::Printf(TEXT("in drive %d"), HoldingDrive)) && Error.Contains(TEXT("already holds F6")) && Error.Contains(TEXT("one-frame")));
	TestEqual(TEXT("the other key of the refused batch was never pressed"), CountUnreadEvents(Controller, OtherButton, IE_Pressed), 0);

	TArray<FPlayCheckDriveManager::FPreparedDrive> TakeOverTwice;
	TestTrue(FString::Printf(TEXT("a drive taking the held key over prepares (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 5) }, TEXT("take F6"), TakeOverTwice.AddDefaulted_GetRef(), Error));
	TestTrue(FString::Printf(TEXT("a second drive taking it over prepares (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 8) }, TEXT("take F6 too"), TakeOverTwice.AddDefaulted_GetRef(), Error));
	TestTrue(TEXT("two drives of one batch taking over one key are refused"), Manager.BeginBatch(MoveTemp(TakeOverTwice), Error).IsEmpty());
	TestTrue(FString::Printf(TEXT("the refusal names the shared key (got: %s)"), *Error), Error.Contains(TEXT("F6 is held by two drives of one batch")));
	const TArray<FPlayCheckActiveDriveInfo> Active = Manager.GetActiveDrives();
	TestTrue(TEXT("the refused batch handed nothing over: the first drive still holds the key"),
		Active.Num() == 1 && Active[0].DriveId == HoldingDrive && Active[0].Inputs == TArray<FString>({ HeldButton.GetFName().ToString() }));

	FPlayCheckDriveManager::FPreparedDrive Twice;
	TestFalse(TEXT("a key named twice in one drive is refused"),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(OtherButton, 1.0, 10), MakeKeyRequest(OtherButton, 1.0, 5) }, TEXT("twice"), Twice, Error));
	TestTrue(FString::Printf(TEXT("the refusal says so (got: %s)"), *Error), Error.Contains(TEXT("named more than once")));

	TArray<FPlayCheckDriveManager::FPreparedDrive> SameKeyBatch;
	TestTrue(FString::Printf(TEXT("a drive on a free key prepares (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(OtherButton, 1.0, 10) }, TEXT("hold F7"), SameKeyBatch.AddDefaulted_GetRef(), Error));
	TestTrue(FString::Printf(TEXT("a second drive on the same key prepares, the batch being checked as it begins (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(OtherButton, 1.0, 5) }, TEXT("hold F7 again"), SameKeyBatch.AddDefaulted_GetRef(), Error));
	TestTrue(TEXT("two drives of one batch on one key are refused"), Manager.BeginBatch(MoveTemp(SameKeyBatch), Error).IsEmpty());
	TestTrue(FString::Printf(TEXT("the refusal names the shared key (got: %s)"), *Error), Error.Contains(TEXT("F7 is held by two drives of one batch")));
	TestEqual(TEXT("neither drive of that batch pressed the key"), CountUnreadEvents(Controller, OtherButton, IE_Pressed), 0);

	// Taken over a tick in, once the first drive has advanced on that tick.
	TestFalse(TEXT("the first drive runs on through its first tick"), TickAndWatch(Manager, HoldingDrive).bFinished);
	const int32 TakingDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 5) }, TEXT("hold F6 on"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive on the held key takes it over (error: %s)"), *Error), TakingDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	TestEqual(TEXT("the key is not pressed again"), CountUnreadEvents(Controller, HeldButton, IE_Pressed), 1);
	TestEqual(TEXT("nor released between the drives"), CountUnreadEvents(Controller, HeldButton, IE_Released), 0);
	const FWatchedDrive Handed = WatchNow(Manager, HoldingDrive);
	TestTrue(FString::Printf(TEXT("the first drive has completed (error: %s)"), *Handed.Error), Handed.bFinished && Handed.Error.IsEmpty());
	TestTrue(FString::Printf(TEXT("its result says where its key went (notes: %s)"), *FString::Join(Handed.Result.Notes, TEXT(" | "))),
		IsHandedTo(Handed.Result, TakingDrive));

	// The first drive's budget would have held the key nine ticks more; the new one releases it five ticks after it began.
	for (int32 TickNumber = 1; TickNumber < 5; ++TickNumber)
	{
		TestFalse(FString::Printf(TEXT("the new drive holds the key through its tick %d"), TickNumber), TickAndWatch(Manager, TakingDrive).bFinished);
	}
	TestEqual(TEXT("the key is still down"), CountUnreadEvents(Controller, HeldButton, IE_Released), 0);
	const FWatchedDrive Taken = TickAndWatch(Manager, TakingDrive);
	TestTrue(FString::Printf(TEXT("the new drive completes on its own budget (error: %s, frames: %d)"), *Taken.Error, Taken.Result.Frames),
		Taken.bFinished && Taken.Error.IsEmpty() && Taken.Result.Frames == 5);
	TestEqual(TEXT("and releases the key once"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);

	// Only F6 was ever recorded, so the record's events are its own: the live display reads them as they come, so a release and a
	// new press between the drives would show there even though the collapsed events merge them.
	FPlayCheckPlayer Player;
	TestTrue(TEXT("the test world is a player"), UE::PlayCheck::FindPlayerForWorld(World, Player));
	const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Player.Number);
	if (TestNotNull(TEXT("the player has a record"), Record) && TestEqual(TEXT("the record holds one press and one release"), Record->Events.Num(), 2))
	{
		TestTrue(TEXT("pressed on the first drive's first tick"), Record->Events[0].Kind == EPlayCheckInputEventKind::Press && Record->Events[0].Frame == StartFrame + 1);
		TestTrue(TEXT("released after the new drive's last tick"), Record->Events[1].Kind == EPlayCheckInputEventKind::Release && Record->Events[1].Frame == StartFrame + 7);
		TestEqual(TEXT("and the collapsed events agree"), UE::PlayCheck::CollapseInputEvents(*Record).Num(), 2);
	}
	Manager.Shutdown();
	return true;
}

// An axis key taken over on the frame its drive queued a sample: that sample still carries the next tick, so the new drive sends
// nothing for it and its own value follows on the tick after, while its budget counts from when it began. The record reads one
// hold changing value, with no release between the drives.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveHeldAxisKeyHandOverTest, "PlayCheck.Drive.HeldAxisKeyHandOver", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveHeldAxisKeyHandOverTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;
	// Nothing processes the player input here, so the key state never reads the samples the new drive sends.
	AddExpectedMessagePlain(TEXT("the key state read something other than"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const int64 StartFrame = static_cast<int64>(GFrameCounter);
	FString Error;
	const int32 FirstDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseX, 2.5, 10) }, TEXT("hold MouseX"), Error);
	if (!TestTrue(FString::Printf(TEXT("the first drive starts (error: %s)"), *Error), FirstDrive > 0))
	{
		return false;
	}
	const int32 SecondDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseX, -1.0, 3) }, TEXT("hold MouseX back"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive on the held axis takes it over (error: %s)"), *Error), SecondDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	const FKeyState* const QueuedState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX has key state"), QueuedState))
	{
		TestEqual(TEXT("the sample the first drive queued is not summed with a second"), static_cast<int32>(QueuedState->GetSampleCount()), 1);
		TestEqual(TEXT("it carries the first drive's value"), QueuedState->RawValueAccumulator.X, 2.5);
	}
	const FWatchedDrive Handed = WatchNow(Manager, FirstDrive);
	TestTrue(FString::Printf(TEXT("the first drive has completed (error: %s)"), *Handed.Error), Handed.bFinished && Handed.Error.IsEmpty());
	TestTrue(FString::Printf(TEXT("its result says where its key went (notes: %s)"), *FString::Join(Handed.Result.Notes, TEXT(" | "))),
		IsHandedTo(Handed.Result, SecondDrive));
	const TArray<FString> StartNotes = Manager.GetStartNotes(SecondDrive);
	TestTrue(FString::Printf(TEXT("the new drive notes that its first tick still carries the first drive's value (notes: %s)"), *FString::Join(StartNotes, TEXT(" | "))),
		StartNotes.ContainsByPredicate([FirstDrive, StartFrame](const FString& Note)
		{
			return Note.Contains(FString::Printf(TEXT("frame %lld still carried drive %d's value"), StartFrame + 1, FirstDrive));
		}));

	FPlayCheckPlayer Player;
	TestTrue(TEXT("the test world is a player"), UE::PlayCheck::FindPlayerForWorld(World, Player));
	const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Player.Number);
	if (!TestNotNull(TEXT("the player has a record"), Record))
	{
		Manager.Shutdown();
		return false;
	}
	TestFalse(TEXT("no release is recorded before the new drive's own first tick"),
		Record->Events.ContainsByPredicate([](const FPlayCheckInputEvent& Event) { return Event.Kind == EPlayCheckInputEventKind::Release; }));

	TestFalse(TEXT("the new drive runs through the tick the first drive's sample carries"), TickAndWatch(Manager, SecondDrive).bFinished);
	const FKeyState* const FollowedState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX still has key state"), FollowedState))
	{
		TestEqual(TEXT("the new drive's own sample follows, for the tick after"), static_cast<int32>(FollowedState->GetSampleCount()), 2);
		TestEqual(TEXT("at its own value"), FollowedState->RawValueAccumulator.X, 1.5);
	}
	TestFalse(TEXT("the new drive runs through its second tick"), TickAndWatch(Manager, SecondDrive).bFinished);
	const FWatchedDrive Taken = TickAndWatch(Manager, SecondDrive);
	TestTrue(FString::Printf(TEXT("the new drive completes on its own budget (error: %s, frames %lld..%lld)"), *Taken.Error, Taken.Result.StartFrame, Taken.Result.EndFrame),
		Taken.bFinished && Taken.Error.IsEmpty() && Taken.Result.StartFrame == StartFrame && Taken.Result.EndFrame == StartFrame + 3);

	// The raw events, as the live display reads them: one span, held on from the first drive into the second.
	const TArray<FPlayCheckInputEvent>& Events = Record->Events;
	if (TestEqual(TEXT("the record reads one hold: a press, a change of value and a release"), Events.Num(), 3))
	{
		TestTrue(TEXT("pressed at the first drive's value on its first tick"),
			Events[0].Kind == EPlayCheckInputEventKind::Press && Events[0].Frame == StartFrame + 1 && Events[0].Value.X == 2.5);
		TestTrue(TEXT("changed to the new drive's value on the tick its own sample carried"),
			Events[1].Kind == EPlayCheckInputEventKind::Change && Events[1].Frame == StartFrame + 2 && Events[1].Value.X == -1.0);
		TestTrue(TEXT("released after the new drive's last tick"), Events[2].Kind == EPlayCheckInputEventKind::Release && Events[2].Frame == StartFrame + 4);
	}
	Manager.Shutdown();
	return true;
}

// A key taken over after a world tick its drive has not advanced on yet (a console command runs there, before the manager's own
// tick): that tick carried the old drive's input, so it is the old drive's last, in its result as in the record.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveHandOverBeforeAdvanceTest, "PlayCheck.Drive.HandOverBeforeAdvance", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveHandOverBeforeAdvanceTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	const int64 StartFrame = static_cast<int64>(GFrameCounter);
	FString Error;
	const int32 FirstDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6"), Error);
	if (!TestTrue(FString::Printf(TEXT("the first drive starts (error: %s)"), *Error), FirstDrive > 0))
	{
		return false;
	}
	// The world ticks a frame; the manager has not yet.
	++GFrameCounter;
	const int32 SecondDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 5) }, TEXT("hold F6 on"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive on the held key takes it over (error: %s)"), *Error), SecondDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	const FWatchedDrive Handed = WatchNow(Manager, FirstDrive);
	TestTrue(FString::Printf(TEXT("the first drive has completed (error: %s)"), *Handed.Error), Handed.bFinished && Handed.Error.IsEmpty());
	TestTrue(FString::Printf(TEXT("its result ends on the tick its input carried before the hand-over (frames %lld..%lld, %d)"),
		Handed.Result.StartFrame, Handed.Result.EndFrame, Handed.Result.Frames),
		Handed.Result.EndFrame == StartFrame + 1 && Handed.Result.Frames == 1);
	TestFalse(TEXT("its press had been read by that tick, so the new drive's first tick is its own, with no note"),
		Manager.GetStartNotes(SecondDrive).ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("still carried")); }));

	FPlayCheckPlayer Player;
	TestTrue(TEXT("the test world is a player"), UE::PlayCheck::FindPlayerForWorld(World, Player));
	const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Player.Number);
	if (!TestNotNull(TEXT("the player has a record"), Record))
	{
		Manager.Shutdown();
		return false;
	}
	if (TestEqual(TEXT("the record holds the press alone"), Record->Events.Num(), 1))
	{
		TestTrue(TEXT("on the tick the first drive's input carried"), Record->Events[0].Kind == EPlayCheckInputEventKind::Press && Record->Events[0].Frame == StartFrame + 1);
		const FPlayCheckRecordedDrive* const RecordedDrive = Record->Drives.FindByPredicate([FirstDrive](const FPlayCheckRecordedDrive& Drive) { return Drive.DriveId == FirstDrive; });
		TestTrue(TEXT("which is the first drive's recorded end too"), RecordedDrive != nullptr && RecordedDrive->EndFrame == StartFrame + 1);
	}
	Manager.Cancel({ SecondDrive });
	TestEqual(TEXT("cancelling the new drive releases the key once"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	TestTrue(TEXT("and closes the one span after its last tick"), Record->Events.Num() == 2
		&& Record->Events[1].Kind == EPlayCheckInputEventKind::Release && Record->Events[1].Frame == StartFrame + 2);
	Manager.Shutdown();
	return true;
}

// A cancel right after a hand-over, on the frame the old drive queued its input: that input still lands on the next tick, so the
// button's release and the axis key's zero sample wait for it, as for any cancel, and the key is refused until the game has read
// the release. The record closes the one span after the queued tick.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveCancelAfterHandOverTest, "PlayCheck.Drive.CancelAfterHandOver", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveCancelAfterHandOverTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	const int64 StartFrame = static_cast<int64>(GFrameCounter);
	FString Error;
	const int32 HeldButtonDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6"), Error);
	const int32 TakenButtonDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 5) }, TEXT("hold F6 on"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive takes over the button whose press is still queued (error: %s)"), *Error), HeldButtonDrive > 0 && TakenButtonDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	TestEqual(TEXT("Cancel ends the new drive"), Manager.Cancel({ TakenButtonDrive }), 1);
	TestEqual(TEXT("the button was pressed once"), CountUnreadEvents(Controller, HeldButton, IE_Pressed), 1);
	TestEqual(TEXT("and its release waits for the tick that reads the press"), CountUnreadEvents(Controller, HeldButton, IE_Released), 0);
	const int32 Redrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6 again"), Error);
	TestTrue(FString::Printf(TEXT("the button is refused until the game has read its release (got: %s)"), *Error), Redrive == 0 && Error.Contains(TEXT("WaitFrames 2")));

	const int32 HeldAxisDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseX, 2.5, 10) }, TEXT("hold MouseX"), Error);
	const int32 TakenAxisDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseX, -1.0, 5) }, TEXT("hold MouseX back"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive takes over the axis key whose sample is still queued (error: %s)"), *Error), HeldAxisDrive > 0 && TakenAxisDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	TestEqual(TEXT("Cancel ends the new axis drive"), Manager.Cancel({ TakenAxisDrive }), 1);
	const FKeyState* const QueuedState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX has key state"), QueuedState))
	{
		TestEqual(TEXT("only the first drive's sample is queued: a zero now would be summed with it"), static_cast<int32>(QueuedState->GetSampleCount()), 1);
	}

	FPlayCheckPlayer Player;
	TestTrue(TEXT("the test world is a player"), UE::PlayCheck::FindPlayerForWorld(World, Player));
	const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Player.Number);
	if (TestNotNull(TEXT("the player has a record"), Record))
	{
		for (const FString& InputName : { HeldButton.GetFName().ToString(), EKeys::MouseX.GetFName().ToString() })
		{
			const int32 InputIndex = Record->Inputs.IndexOfByPredicate([&InputName](const FPlayCheckRecordedInputDesc& Input) { return Input.Name == InputName; });
			const TArray<FPlayCheckInputEvent> InputEvents = Record->Events.FilterByPredicate([InputIndex](const FPlayCheckInputEvent& Event) { return Event.InputIndex == InputIndex; });
			TestTrue(FString::Printf(TEXT("%s is pressed on the queued tick and released after it, once"), *InputName), InputEvents.Num() == 2
				&& InputEvents[0].Kind == EPlayCheckInputEventKind::Press && InputEvents[0].Frame == StartFrame + 1
				&& InputEvents[1].Kind == EPlayCheckInputEventKind::Release && InputEvents[1].Frame == StartFrame + 2);
		}
	}

	Manager.Shutdown();
	TestTrue(TEXT("shutdown sends the releases still owed"), Manager.IsIdle());
	TestEqual(TEXT("the button's release is sent once"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	const FKeyState* const ReleasedState = Controller.PlayerInput->GetKeyState(EKeys::MouseX);
	if (TestNotNull(TEXT("MouseX still has key state"), ReleasedState))
	{
		TestEqual(TEXT("the axis gets its zero sample"), static_cast<int32>(ReleasedState->GetSampleCount()), 2);
		TestEqual(TEXT("the zero sample adds nothing"), ReleasedState->RawValueAccumulator.X, 2.5);
	}
	return true;
}

// A drive holding two keys hands one over and runs on with the other; its later failure ends only what it still holds, and its
// result still says where the other key went.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDrivePartialHandOverTest, "PlayCheck.Drive.PartialHandOver", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDrivePartialHandOverTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;
	AddExpectedMessagePlain(TEXT("something other than PlayCheck released the key"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FString Error;
	const int32 BothDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10), MakeKeyRequest(OtherButton, 1.0, 10) },
		TEXT("hold F6 and F7"), Error);
	const int32 TakingDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6 on"), Error);
	if (!TestTrue(FString::Printf(TEXT("a drive takes over one of the two keys (error: %s)"), *Error), BothDrive > 0 && TakingDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	TestFalse(TEXT("the first drive runs on with the key it still holds"), WatchNow(Manager, BothDrive).bFinished);
	const TArray<FPlayCheckActiveDriveInfo> Active = Manager.GetActiveDrives();
	const FPlayCheckActiveDriveInfo* const BothInfo = Active.FindByPredicate([BothDrive](const FPlayCheckActiveDriveInfo& Info) { return Info.DriveId == BothDrive; });
	const FPlayCheckActiveDriveInfo* const TakingInfo = Active.FindByPredicate([TakingDrive](const FPlayCheckActiveDriveInfo& Info) { return Info.DriveId == TakingDrive; });
	TestTrue(TEXT("each drive carries its own key"), BothInfo != nullptr && TakingInfo != nullptr
		&& BothInfo->Inputs == TArray<FString>({ OtherButton.GetFName().ToString() }) && TakingInfo->Inputs == TArray<FString>({ HeldButton.GetFName().ToString() }));

	// Something else releases the key the first drive still holds, which fails it on its next tick.
	SendRawKey(Controller, OtherButton, IE_Released);
	const FWatchedDrive Failed = TickAndWatch(Manager, BothDrive);
	TestTrue(FString::Printf(TEXT("the first drive fails for the key it still held (error: %s)"), *Failed.Error),
		Failed.bFinished && Failed.Error.Contains(TEXT("something other than PlayCheck released the key")));
	TestTrue(FString::Printf(TEXT("its result still says where the other key went (notes: %s)"), *FString::Join(Failed.Result.Notes, TEXT(" | "))),
		IsHandedTo(Failed.Result, TakingDrive));
	TestEqual(TEXT("the key it handed over is not released"), CountUnreadEvents(Controller, HeldButton, IE_Released), 0);
	const TArray<FPlayCheckActiveDriveInfo> StillActive = Manager.GetActiveDrives();
	TestTrue(TEXT("the drive that took it over holds it on"), StillActive.Num() == 1 && StillActive[0].DriveId == TakingDrive);

	Manager.Cancel({ TakingDrive });
	TestEqual(TEXT("cancelling that drive releases the key once"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	Manager.Shutdown();
	return true;
}

// What PrepareInjection refuses before any drive begins: a controller with no local player, an action with no Enhanced Input
// subsystem, a key with no player input, and a button something else holds down until it is up again.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDrivePrepareKeyRefusalsTest, "PlayCheck.Drive.PrepareKeyRefusals", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDrivePrepareKeyRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;
	FString Error;

	// The shape a controller is left in once the debug camera has taken its local player.
	APlayerController* const Orphan = FScopedTestPlayer::SpawnControllerWithInput(World);
	FPlayCheckDriveManager::FPreparedDrive Refused;
	TestFalse(TEXT("a controller with no local player is refused"),
		Manager.PrepareInjection(World, *Orphan, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("orphan"), Refused, Error));
	TestTrue(FString::Printf(TEXT("the refusal says why (got: %s)"), *Error), Error.Contains(TEXT("has no local player")));

	FPlayCheckDriveManager::FInjectionRequest ActionRequest;
	TStrongObjectPtr<UInputAction> Action(NewObject<UInputAction>());
	ActionRequest.Action = Action.Get();
	ActionRequest.Value = FVector(1.0, 0.0, 0.0);
	ActionRequest.Frames = 1;
	TestFalse(TEXT("an action with no Enhanced Input subsystem is refused"),
		Manager.PrepareInjection(World, Controller, { ActionRequest }, TEXT("action"), Refused, Error));
	TestTrue(FString::Printf(TEXT("the refusal says why (got: %s)"), *Error), Error.Contains(TEXT("no Enhanced Input subsystem")));

	UPlayerInput* const PlayerInput = Controller.PlayerInput;
	Controller.PlayerInput = nullptr;
	TestFalse(TEXT("a key with no player input is refused"),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("no input"), Refused, Error));
	TestTrue(FString::Printf(TEXT("the refusal says why (got: %s)"), *Error), Error.Contains(TEXT("no player input")));
	Controller.PlayerInput = PlayerInput;

	SendRawKey(Controller, ForeignButton, IE_Pressed);
	TestFalse(TEXT("a button something else pressed is refused"),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(ForeignButton, 1.0, 10) }, TEXT("foreign"), Refused, Error));
	TestTrue(FString::Printf(TEXT("the refusal says why (got: %s)"), *Error), Error.Contains(TEXT("already held down by something other than PlayCheck")));
	SendRawKey(Controller, ForeignButton, IE_Released);
	FPlayCheckDriveManager::FPreparedDrive Allowed;
	TestTrue(FString::Printf(TEXT("once released it can be driven (error: %s)"), *Error),
		Manager.PrepareInjection(World, Controller, { MakeKeyRequest(ForeignButton, 1.0, 10) }, TEXT("foreign released"), Allowed, Error));

	FVector Value;
	TestFalse(TEXT("a key value a float cannot hold is refused"), FPlayCheckDriveManager::KeyValueFromComponents(EKeys::MouseX, FVector(1.0e40, 0.0, 0.0), Value, Error));
	Manager.Shutdown();
	return true;
}

// A driven key is recorded under the engine's name for it, with what the agent asked for, as a key with no game reading; a
// trigger axis key is marked as one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveKeyRecordDescriptionTest, "PlayCheck.Drive.KeyRecordDescription", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveKeyRecordDescriptionTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	FPlayCheckDriveManager Manager;

	FString Error;
	const int32 DriveId = Manager.StartInjection(*TestWorld.Get(), Controller,
		{ MakeKeyRequest(HeldButton, 1.0, 3, TEXT("f6")), MakeKeyRequest(EKeys::Gamepad_LeftTriggerAxis, 0.5, 3) }, TEXT("record"), Error);
	if (!TestTrue(FString::Printf(TEXT("the drive starts (error: %s)"), *Error), DriveId > 0))
	{
		return false;
	}
	FPlayCheckPlayer Player;
	TestTrue(TEXT("the test world is a player"), UE::PlayCheck::FindPlayerForWorld(*TestWorld.Get(), Player));
	const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Player.Number);
	if (TestNotNull(TEXT("the player has a record"), Record) && TestEqual(TEXT("both keys are described"), Record->Inputs.Num(), 2))
	{
		const FPlayCheckRecordedInputDesc& Button = Record->Inputs[0];
		TestEqual(TEXT("the button is named as the engine names it"), Button.Name, FString(TEXT("F6")));
		TestEqual(TEXT("with what was asked for"), Button.AskedName, FString(TEXT("f6")));
		TestEqual(TEXT("its source is key"), Button.Source, FString(TEXT("key")));
		TestTrue(TEXT("it has no asset path"), Button.Path.IsEmpty());
		TestEqual(TEXT("a button is Boolean"), Button.ValueType, EPlayCheckInputValueType::Boolean);
		TestFalse(TEXT("a key has no game reading"), Button.bReadsGameRegistration);
		TestTrue(TEXT("with no Enhanced Input, the key reaches no action"), Button.ReachedActionPaths.IsEmpty());
		const FPlayCheckRecordedInputDesc& Trigger = Record->Inputs[1];
		TestEqual(TEXT("an axis key is Axis1D"), Trigger.ValueType, EPlayCheckInputValueType::Axis1D);
		TestTrue(TEXT("a trigger axis key is marked as one"), Trigger.bTriggerAxis);
		TestFalse(TEXT("a button is not a trigger axis"), Button.bTriggerAxis);
	}
	Manager.Cancel({ DriveId });
	Manager.Shutdown();
	return true;
}

// A key reaches every action that maps it, or maps the paired 2D axis it feeds; a key nothing maps reaches nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveKeyReachTest, "PlayCheck.Drive.KeyReach", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveKeyReachTest::RunTest(const FString& Parameters)
{
	const TStrongObjectPtr<UInputAction> Move(NewObject<UInputAction>());
	const TStrongObjectPtr<UInputAction> Look(NewObject<UInputAction>());
	const TStrongObjectPtr<UInputAction> Fire(NewObject<UInputAction>());
	const TStrongObjectPtr<UInputAction> FireAuto(NewObject<UInputAction>());
	const auto MakeAction = [](const UInputAction* const Action, TArray<FKey> Keys)
	{
		FPlayCheckInputAction Info;
		Info.Action = Action;
		Info.Keys = MoveTemp(Keys);
		return Info;
	};
	const TArray<FPlayCheckInputAction> Actions = {
		MakeAction(Move.Get(), { EKeys::W, EKeys::Gamepad_Left2D }),
		MakeAction(Look.Get(), { EKeys::Mouse2D }),
		MakeAction(Fire.Get(), { EKeys::LeftMouseButton }),
		MakeAction(FireAuto.Get(), { EKeys::LeftMouseButton }),
	};
	TestTrue(TEXT("W reaches Move"), FPlayCheckDriveManager::FindReachedActions(Actions, EKeys::W) == TArray<int32>({ 0 }));
	TestTrue(TEXT("Gamepad_LeftY reaches Move through Gamepad_Left2D"), FPlayCheckDriveManager::FindReachedActions(Actions, EKeys::Gamepad_LeftY) == TArray<int32>({ 0 }));
	TestTrue(TEXT("MouseX reaches Look through Mouse2D"), FPlayCheckDriveManager::FindReachedActions(Actions, EKeys::MouseX) == TArray<int32>({ 1 }));
	TestTrue(TEXT("the left mouse button reaches both fire actions"), FPlayCheckDriveManager::FindReachedActions(Actions, EKeys::LeftMouseButton) ==
		TArray<int32>({ 2, 3 }));
	TestTrue(TEXT("F6 reaches nothing"), FPlayCheckDriveManager::FindReachedActions(Actions, EKeys::F6).IsEmpty());
	return true;
}

// The legacy listing: an action and an axis of one name are bound apart, an axis key keeps its scale, an action key its
// modifiers, an inverted axis says so, the engine's own mappings are listed as such, keys bound straight to the input
// component are listed too, and a binding on a component pushed onto the input stack counts.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveLegacyMappingsTest, "PlayCheck.Drive.LegacyMappings", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveLegacyMappingsTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UPlayerInput& PlayerInput = *Controller.PlayerInput;
	const FName LookName(TEXT("PlayCheckTestLook"));
	const FName UseName(TEXT("PlayCheckTestUse"));
	PlayerInput.AxisMappings.Add(FInputAxisKeyMapping(LookName, EKeys::MouseY, -1.0f));
	PlayerInput.ActionMappings.Add(FInputActionKeyMapping(LookName, EKeys::F12));
	PlayerInput.ActionMappings.Add(FInputActionKeyMapping(UseName, EKeys::E, /*bInShift=*/true));
	PlayerInput.InvertedAxis.Add(LookName);
	Controller.InputComponent->BindAxis(LookName);
	Controller.InputComponent->KeyBindings.Add(FInputKeyBinding(FInputChord(BoundButton), IE_Pressed));
	Controller.InputComponent->AxisKeyBindings.Add(FInputAxisKeyBinding(EKeys::Gamepad_LeftX));

	const TArray<FPlayCheckLegacyMapping> Mappings = FPlayCheckDriveManager::GetLegacyMappings(Controller);
	const auto FindMapping = [&Mappings](const FName Name, const bool bAxis, const bool bEngineDefined)
	{
		return Mappings.FindByPredicate([Name, bAxis, bEngineDefined](const FPlayCheckLegacyMapping& Mapping)
		{
			return Mapping.Name == Name && Mapping.bAxis == bAxis && Mapping.bEngineDefined == bEngineDefined;
		});
	};
	const FPlayCheckLegacyMapping* const LookAxis = FindMapping(LookName, true, false);
	if (TestNotNull(TEXT("the axis mapping is listed"), LookAxis) && TestEqual(TEXT("with its one key"), LookAxis->Keys.Num(), 1))
	{
		TestTrue(TEXT("the axis is bound"), LookAxis->bBound);
		TestTrue(TEXT("the axis is inverted"), LookAxis->bInverted);
		TestTrue(TEXT("its key is MouseY"), LookAxis->Keys[0].Key == EKeys::MouseY);
		TestEqual(TEXT("with its scale"), LookAxis->Keys[0].Scale, -1.0f);
	}
	const FPlayCheckLegacyMapping* const LookAction = FindMapping(LookName, false, false);
	if (TestNotNull(TEXT("the action mapping of the same name is listed apart"), LookAction))
	{
		TestFalse(TEXT("binding the axis does not bind the action"), LookAction->bBound);
		TestFalse(TEXT("an action is never inverted"), LookAction->bInverted);
	}
	const FPlayCheckLegacyMapping* const Use = FindMapping(UseName, false, false);
	if (!TestNotNull(TEXT("the chorded action is listed"), Use))
	{
		return false;
	}
	if (TestEqual(TEXT("with its one key"), Use->Keys.Num(), 1))
	{
		TestTrue(TEXT("its key is E"), Use->Keys[0].Key == EKeys::E);
		TestTrue(TEXT("it needs LeftShift held"), Use->Keys[0].Modifiers == TArray<FKey>({ EKeys::LeftShift }));
		TestEqual(TEXT("an action key's scale is 1"), Use->Keys[0].Scale, 1.0f);
	}
	// The engine's own mappings are process-wide and added only when a DefaultPawn first spawns, so the test lists whichever exist.
	for (const FInputAxisKeyMapping& EngineMapping : UPlayerInput::GetEngineDefinedAxisMappings())
	{
		TestNotNull(FString::Printf(TEXT("the engine's %s is listed as engine-defined"), *EngineMapping.AxisName.ToString()), FindMapping(EngineMapping.AxisName, true, true));
	}

	const TArray<FKey> BoundKeys = FPlayCheckDriveManager::GetBoundKeys(Controller);
	TestTrue(TEXT("a key binding's key is listed"), BoundKeys.Contains(BoundButton));
	TestTrue(TEXT("an axis key binding's key is listed"), BoundKeys.Contains(EKeys::Gamepad_LeftX));

	// A binding only a component pushed onto the controller's input stack carries, as an actor or widget that enabled input
	// pushes one, binds the action too.
	TestFalse(TEXT("the chorded action is not bound by the controller or pawn"), Use->bBound);
	// Owned by no actor, so only the input stack can make it the player's.
	UInputComponent* const PushedComponent = NewObject<UInputComponent>(GetTransientPackage());
	PushedComponent->AddActionBinding(FInputActionBinding(UseName, IE_Pressed));
	Controller.PushInputComponent(PushedComponent);
	const TArray<FPlayCheckLegacyMapping> MappingsWithPushed = FPlayCheckDriveManager::GetLegacyMappings(Controller);
	Controller.PopInputComponent(PushedComponent);
	const FPlayCheckLegacyMapping* const PushedUse = MappingsWithPushed.FindByPredicate([UseName](const FPlayCheckLegacyMapping& Mapping)
	{
		return Mapping.Name == UseName && !Mapping.bAxis && !Mapping.bEngineDefined;
	});
	TestTrue(TEXT("an action bound by a pushed input component is bound"), PushedUse != nullptr && PushedUse->bBound);

	// The controller's own component is read only while its input is enabled, so its bindings stop counting when it is disabled.
	Controller.DisableInput(&Controller);
	const TArray<FPlayCheckLegacyMapping> MappingsWhileDisabled = FPlayCheckDriveManager::GetLegacyMappings(Controller);
	const TArray<FKey> BoundKeysWhileDisabled = FPlayCheckDriveManager::GetBoundKeys(Controller);
	Controller.EnableInput(&Controller);
	const FPlayCheckLegacyMapping* const DisabledLookAxis = MappingsWhileDisabled.FindByPredicate([LookName](const FPlayCheckLegacyMapping& Mapping)
	{
		return Mapping.Name == LookName && Mapping.bAxis && !Mapping.bEngineDefined;
	});
	TestTrue(TEXT("the axis bound by the controller's component is not bound while the controller's input is disabled"),
		DisabledLookAxis != nullptr && !DisabledLookAxis->bBound);
	TestFalse(TEXT("nor is its key binding's key listed"), BoundKeysWhileDisabled.Contains(BoundButton));
	return true;
}

// A button with a debug exec binding says so in the drive's notes whatever modifiers the binding needs, and the log warns once
// per binding, not once per drive.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveDebugBindingNoteTest, "PlayCheck.Drive.DebugBindingNote", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveDebugBindingNoteTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("NoDebugExecBindings")))
	{
		AddInfo(TEXT("-NoDebugExecBindings turns debug exec bindings off, so there is nothing to note"));
		return true;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	FPlayCheckDriveManager Manager;
	// Needing Control, which nothing holds here, it is noted without running.
	FKeyBind Binding;
	Binding.Key = BoundButton;
	Binding.Command = TEXT("PlayCheckDriveKeyTestCommand");
	Binding.Control = true;
	Controller.PlayerInput->DebugExecBindings.Add(Binding);

	const TArray<FPlayCheckDebugBinding> Bindings = FPlayCheckDriveManager::GetDebugBindings(Controller);
	const FPlayCheckDebugBinding* const Listed = Bindings.FindByPredicate([](const FPlayCheckDebugBinding& Candidate) { return Candidate.Command == TEXT("PlayCheckDriveKeyTestCommand"); });
	if (TestNotNull(TEXT("the binding is listed"), Listed))
	{
		TestTrue(TEXT("on its key"), Listed->Key == BoundButton);
		TestTrue(TEXT("needing LeftControl"), Listed->Modifiers == TArray<FKey>({ EKeys::LeftControl }));
	}

	AddExpectedMessagePlain(TEXT("has the debug exec binding 'PlayCheckDriveKeyTestCommand'"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	for (int32 DriveNumber = 1; DriveNumber <= 2; ++DriveNumber)
	{
		FString Error;
		const int32 DriveId = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(BoundButton, 1.0, 5) }, TEXT("press F8"), Error);
		if (!TestTrue(FString::Printf(TEXT("drive %d starts (error: %s)"), DriveNumber, *Error), DriveId > 0))
		{
			return false;
		}
		const TArray<FString> Notes = Manager.GetStartNotes(DriveId);
		TestTrue(FString::Printf(TEXT("drive %d notes the binding (notes: %s)"), DriveNumber, *FString::Join(Notes, TEXT(" | "))),
			Notes.ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("PlayCheckDriveKeyTestCommand")) && Note.Contains(TEXT("LeftControl")); }));
		Manager.Cancel({ DriveId });
		// The release still owed goes out here, so the next drive finds the key up.
		Manager.Shutdown();
	}
	return true;
}

// A key drive whose controller another controller takes the local player from (the debug camera does) fails on its next tick
// rather than drive a controller nobody plays, and its release still reaches that controller's player input.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveOrphanedControllerTest, "PlayCheck.Drive.OrphanedControllerFailsKeyDrive", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveOrphanedControllerTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	FPlayCheckDriveManager Manager;
	AddExpectedMessagePlain(TEXT("no longer has the local player"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FString Error;
	const int32 DriveId = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(HeldButton, 1.0, 10) }, TEXT("hold F6"), Error);
	if (!TestTrue(FString::Printf(TEXT("the drive starts (error: %s)"), *Error), DriveId > 0))
	{
		return false;
	}
	UPlayer* const LocalPlayer = Controller.Player;
	Controller.Player = nullptr;
	const FWatchedDrive Watched = TickAndWatch(Manager, DriveId);
	Controller.Player = LocalPlayer;
	TestTrue(TEXT("the drive has ended"), Watched.bFinished);
	TestTrue(FString::Printf(TEXT("it failed for losing the local player (got: %s)"), *Watched.Error), Watched.Error.Contains(TEXT("no longer has the local player")));
	TestEqual(TEXT("the release reached the player input"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	Manager.Shutdown();
	return true;
}

// A button something else releases during the drive's last tick is not released a second time, and the drive completes with a
// note saying so. The release a drive sends keeps the key refused until the game has read it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveReleasedButtonTest, "PlayCheck.Drive.ReleasedButtonNotedOnce", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveReleasedButtonTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	FPlayCheckDriveManager Manager;
	AddExpectedMessagePlain(TEXT("released the button during its last tick"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FString Error;
	const int32 TapId = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(OtherButton, 1.0, 1) }, TEXT("tap F7"), Error);
	if (!TestTrue(FString::Printf(TEXT("the tap starts (error: %s)"), *Error), TapId > 0))
	{
		return false;
	}
	SendRawKey(Controller, OtherButton, IE_Released);
	const FWatchedDrive Tap = TickAndWatch(Manager, TapId);
	TestTrue(TEXT("the tap has ended"), Tap.bFinished);
	TestTrue(FString::Printf(TEXT("it completed (error: %s)"), *Tap.Error), Tap.Error.IsEmpty());
	TestEqual(TEXT("only the other release is queued"), CountUnreadEvents(Controller, OtherButton, IE_Released), 1);
	TestTrue(FString::Printf(TEXT("the result notes it (notes: %s)"), *FString::Join(Tap.Result.Notes, TEXT(" | "))),
		Tap.Result.Notes.ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("released the button during its last tick")); }));
	TestTrue(TEXT("a button has no game reading, so no unregistered frames"), Tap.Result.UnregisteredFrames == TArray<int32>({ 0 }));

	const int32 HoldId = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(HeldButton, 1.0, 1) }, TEXT("tap F6"), Error);
	TestTrue(FString::Printf(TEXT("a second tap starts (error: %s)"), *Error), HoldId > 0);
	const FWatchedDrive SecondTap = TickAndWatch(Manager, HoldId);
	TestTrue(FString::Printf(TEXT("and completes (error: %s)"), *SecondTap.Error), SecondTap.bFinished && SecondTap.Error.IsEmpty());
	TestEqual(TEXT("its own release is sent"), CountUnreadEvents(Controller, HeldButton, IE_Released), 1);
	const int32 Redrive = Manager.StartInjection(*TestWorld.Get(), Controller, { MakeKeyRequest(HeldButton, 1.0, 1) }, TEXT("tap F6 again"), Error);
	TestEqual(TEXT("re-driving it before the game reads the release is refused"), Redrive, 0);
	TestTrue(FString::Printf(TEXT("for one frame (got: %s)"), *Error), Error.Contains(TEXT("WaitFrames 1")));
	Manager.Shutdown();
	return true;
}

// The two tests below drive an input recorder by hand, as the drive manager does across a hand-over, so they can read the game's
// registration of an action the test world has no Enhanced Input to inject.
namespace PlayCheckDriveKeyTest
{
	const TCHAR* const RecordedWorld = TEXT("/Game/UEDPIE_1_Map");

	FPlayCheckRecordedInputDesc MakeRecordedAction(const TCHAR* const Name, const int32 DeclarationIndex)
	{
		FPlayCheckRecordedInputDesc Input;
		Input.Name = Name;
		Input.AskedName = Name;
		Input.Path = FString::Printf(TEXT("/Game/Input/%s.%s"), Name, Name);
		Input.Source = TEXT("enhanced_input");
		Input.ValueType = EPlayCheckInputValueType::Axis1D;
		Input.DeclarationIndex = DeclarationIndex;
		Input.bReadsGameRegistration = true;
		return Input;
	}

	FPlayCheckRecordedInputState MakeHeldState(const TOptional<bool> GameRegistered)
	{
		return FPlayCheckRecordedInputState{ FVector(1.0, 0.0, 0.0), GameRegistered };
	}
}

// Each drive of a hand-over is charged only for the ticks it carried. A run within the tolerance left on the old drive's side is
// unconfirmed and charged to no one, a run already flagged stays the old drive's, and the new drive's tolerance starts afresh; a span
// that never registered owes the old drive its ticks, as if it had closed. The tick the old drive's queued input carried is read by
// the new drive, whose budget counts it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveHandOverChargesEachDriveTest, "PlayCheck.Drive.HandOverChargesEachDrive", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveHandOverChargesEachDriveTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	const IConsoleVariable* const ToleranceVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("capture.InputDisplay.MismatchToleranceFrames"));
	if (!TestNotNull(TEXT("the mismatch tolerance variable exists"), ToleranceVariable))
	{
		return false;
	}
	if (ToleranceVariable->GetInt() != 1)
	{
		AddInfo(TEXT("capture.InputDisplay.MismatchToleranceFrames is not its default of 1, which the frames below assume"));
		return true;
	}
	AddExpectedMessagePlain(TEXT("the game did not register"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	FPlayCheckInputRecorder Recorder;
	const FPlayCheckRecordedInputDesc Held = MakeRecordedAction(TEXT("IA_PlayCheckHeld"), 0);
	const FPlayCheckRecordedInputDesc Unheard = MakeRecordedAction(TEXT("IA_PlayCheckUnheard"), 1);

	// Registered, then one tick unregistered: within the tolerance when drive 1 hands it over, so unconfirmed.
	const int32 HeldIndex = Recorder.BeginDrive(1, RecordedWorld, 1, 10, TArray<FPlayCheckRecordedInputDesc>({ Held }))[0];
	Recorder.RecordTick(1, 1, HeldIndex, 11, MakeHeldState(true));
	Recorder.RecordTick(1, 1, HeldIndex, 12, MakeHeldState(false));
	TestEqual(TEXT("drive 2 holds the same input"), Recorder.BeginDrive(1, RecordedWorld, 2, 12, TArray<FPlayCheckRecordedInputDesc>({ Held }))[0], HeldIndex);
	Recorder.HandOverInput(1, 1, 2, HeldIndex);
	Recorder.RecordTick(1, 2, HeldIndex, 13, MakeHeldState(false));
	TestEqual(TEXT("the old drive's unconfirmed tick is charged to no one"), Recorder.GetUnregisteredTicks(1, 1, HeldIndex), 0);
	TestEqual(TEXT("the new drive's first unregistered tick is within its own tolerance"), Recorder.GetUnregisteredTicks(1, 2, HeldIndex), 0);
	Recorder.RecordTick(1, 2, HeldIndex, 14, MakeHeldState(false));
	TestEqual(TEXT("its second flags both of its own"), Recorder.GetUnregisteredTicks(1, 2, HeldIndex), 2);
	TestEqual(TEXT("and none of the old drive's"), Recorder.GetUnregisteredTicks(1, 1, HeldIndex), 0);

	// A run already flagged when drive 2 hands over stays drive 2's, and drive 3 starts afresh.
	Recorder.RecordTick(1, 2, HeldIndex, 15, MakeHeldState(false));
	Recorder.BeginDrive(1, RecordedWorld, 3, 15, TArray<FPlayCheckRecordedInputDesc>({ Held }));
	Recorder.HandOverInput(1, 2, 3, HeldIndex);
	Recorder.RecordTick(1, 3, HeldIndex, 16, MakeHeldState(false));
	Recorder.RecordTick(1, 3, HeldIndex, 17, MakeHeldState(true));
	TestEqual(TEXT("the flagged run is the old drive's"), Recorder.GetUnregisteredTicks(1, 2, HeldIndex), 3);
	TestEqual(TEXT("the new drive's tick within its tolerance, then registered, is not flagged"), Recorder.GetUnregisteredTicks(1, 3, HeldIndex), 0);

	// Never registered: drive 4 owes its tick when it hands over, its queued tick is recorded with no reading, and drive 5 reads that
	// tick once it has run, as the first of its own.
	const int32 UnheardIndex = Recorder.BeginDrive(1, RecordedWorld, 4, 20, TArray<FPlayCheckRecordedInputDesc>({ Unheard }))[0];
	Recorder.RecordTick(1, 4, UnheardIndex, 21, MakeHeldState(false));
	Recorder.RecordTick(1, 4, UnheardIndex, 22, MakeHeldState(TOptional<bool>()));
	Recorder.BeginDrive(1, RecordedWorld, 5, 21, TArray<FPlayCheckRecordedInputDesc>({ Unheard }));
	Recorder.HandOverInput(1, 4, 5, UnheardIndex);
	TestEqual(TEXT("a span that never registered owes the old drive its tick"), Recorder.GetUnregisteredTicks(1, 4, UnheardIndex), 1);
	Recorder.RecordRegistration(1, 5, UnheardIndex, 22, false);
	Recorder.RecordTick(1, 5, UnheardIndex, 23, MakeHeldState(false));
	TestEqual(TEXT("the new drive is charged for the queued tick it read and its own"), Recorder.GetUnregisteredTicks(1, 5, UnheardIndex), 2);
	TestEqual(TEXT("the old drive keeps its one"), Recorder.GetUnregisteredTicks(1, 4, UnheardIndex), 1);

	const FPlayCheckPlayerInputRecord Record = Recorder.CopyRecord(1);
	const TArray<FPlayCheckInputRange> HeldRanges = Record.Unregistered.FilterByPredicate([HeldIndex](const FPlayCheckInputRange& Range) { return Range.InputIndex == HeldIndex; });
	TestTrue(TEXT("the record flags the held input on frames 13..15 alone"), HeldRanges.Num() == 1 && HeldRanges[0].FirstFrame == 13 && HeldRanges[0].LastFrame == 15);
	const TArray<FPlayCheckInputRange> UnheardRanges = Record.Unregistered.FilterByPredicate([UnheardIndex](const FPlayCheckInputRange& Range) { return Range.InputIndex == UnheardIndex; });
	TestTrue(TEXT("and the input never registered on frames 21..23"), UnheardRanges.Num() == 1 && UnheardRanges[0].FirstFrame == 21 && UnheardRanges[0].LastFrame == 23);
	return true;
}

// A hold extended drive after drive at the same value adds no event, but a drive each time: the record keeps its drives bounded,
// never dropping the one that holds the input.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveHandOverDrivesBoundedTest, "PlayCheck.Drive.HandOverDrivesBounded", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveHandOverDrivesBoundedTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	FPlayCheckInputRecorder Recorder;
	FPlayCheckRecordedInputDesc Held = MakeRecordedAction(TEXT("IA_PlayCheckHeld"), 0);
	Held.bReadsGameRegistration = false;
	const FPlayCheckRecordedInputState HeldState = MakeHeldState(TOptional<bool>());
	int32 HoldingDrive = 1;
	const int32 InputIndex = Recorder.BeginDrive(1, RecordedWorld, HoldingDrive, 0, TArray<FPlayCheckRecordedInputDesc>({ Held }))[0];
	Recorder.RecordTick(1, HoldingDrive, InputIndex, 1, HeldState);
	const int32 HandOvers = FPlayCheckInputRecorder::MaxDrivesPerPlayer + 100;
	for (int32 HandOverNumber = 1; HandOverNumber <= HandOvers; ++HandOverNumber)
	{
		const int32 TakingDrive = HoldingDrive + 1;
		const int64 Frame = HandOverNumber;
		Recorder.BeginDrive(1, RecordedWorld, TakingDrive, Frame, TArray<FPlayCheckRecordedInputDesc>({ Held }));
		Recorder.HandOverInput(1, HoldingDrive, TakingDrive, InputIndex);
		Recorder.EndDrive(1, HoldingDrive, Frame, TEXT("completed"), FString());
		Recorder.RecordTick(1, TakingDrive, InputIndex, Frame + 1, HeldState);
		HoldingDrive = TakingDrive;
	}
	const FPlayCheckPlayerInputRecord* const Record = Recorder.FindRecord(1);
	if (!TestNotNull(TEXT("the player has a record"), Record))
	{
		return false;
	}
	TestTrue(FString::Printf(TEXT("the record keeps at most %d drives (has %d)"), FPlayCheckInputRecorder::MaxDrivesPerPlayer, Record->Drives.Num()),
		Record->Drives.Num() <= FPlayCheckInputRecorder::MaxDrivesPerPlayer);
	TestTrue(TEXT("the drive holding the input is kept"), Record->Drives.ContainsByPredicate([HoldingDrive](const FPlayCheckRecordedDrive& Drive)
	{
		return Drive.DriveId == HoldingDrive && Drive.Outcome == TEXT("running");
	}));
	TestEqual(TEXT("the hold is one press"), Record->Events.Num(), 1);
	Recorder.CloseInput(1, HoldingDrive, InputIndex, HandOvers + 2);
	TestEqual(TEXT("which the holding drive still closes"), Record->Events.Num(), 2);
	return true;
}

// An aim learns the game's look from how the view turns, whatever its scale and sign, and stops once on target: a mouse that
// turns 1.4 degrees a unit with its pitch inverted, one that turns 0.032 degrees a unit, a turn of almost 90 degrees of pitch, and
// an inverted pitch starting at the top limit, which a probe toward the target only pushes further into.
// The view ends within tolerance, the result says how close and what the look measured, and the control rotation is never written.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveAimSteersTheViewTest, "PlayCheck.Drive.AimSteersTheView", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveAimSteersTheViewTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	struct FAimCase
	{
		const TCHAR* Name;
		FSimulatedLook Look;
		FVector Target;
		const TCHAR* ExpectedResponse;
		FRotator Start = FRotator::ZeroRotator;
	};
	const FAimCase Cases[] = {
		{ TEXT("an inverted pitch, behind and above"), { 1.4, -1.4 }, FVector(-600.0, 400.0, 900.0), TEXT("pitch -1.4") },
		{ TEXT("a small scale, ahead and below"), { 0.032, 0.032 }, FVector(800.0, -300.0, -500.0), TEXT("yaw 0.032") },
		{ TEXT("almost straight up"), { 1.4, 1.4 }, FVector(50.0, 0.0, 2000.0), TEXT("pitch 1.4") },
		{ TEXT("an inverted pitch at the top limit, aiming well below"), { 1.4, -1.4 }, FVector(1000.0, 200.0, -577.0), TEXT("pitch -1.4"), FRotator(89.0, 0.0, 0.0) },
	};
	constexpr int32 Budget = 120;
	for (const FAimCase& Case : Cases)
	{
		Controller.GetRootComponent()->SetWorldRotation(Case.Start);
		FString Error;
		const int32 DriveId = StartAim(Manager, World, Controller, Case.Target, Budget, Error);
		if (!TestTrue(FString::Printf(TEXT("%s: the aim starts (error: %s)"), Case.Name, *Error), DriveId > 0))
		{
			Manager.Shutdown();
			return false;
		}
		const FWatchedDrive Aimed = RunAim(Manager, World, Controller, Case.Look, DriveId, Budget + 2);
		TestTrue(FString::Printf(TEXT("%s: the aim completes (error: %s)"), Case.Name, *Aimed.Error), Aimed.bFinished && Aimed.Error.IsEmpty());
		TestTrue(FString::Printf(TEXT("%s: well inside its budget (%d frames)"), Case.Name, Aimed.Result.Frames), Aimed.Result.Frames > 0 && Aimed.Result.Frames < Budget / 2);
		TestTrue(FString::Printf(TEXT("%s: its result is within the tolerance (%g degrees)"), Case.Name, Aimed.Result.AimErrorDegrees),
			Aimed.Result.AimErrorDegrees >= 0.0 && Aimed.Result.AimErrorDegrees <= 1.0);
		const double ViewAngle = ViewAngleTo(Controller, Case.Target);
		TestTrue(FString::Printf(TEXT("%s: the view is on the target (%g degrees off)"), Case.Name, ViewAngle), ViewAngle <= 1.0);
		TestTrue(FString::Printf(TEXT("%s: the notes give the response measured (%s)"), Case.Name, *FString::Join(Aimed.Result.Notes, TEXT("; "))),
			Aimed.Result.Notes.ContainsByPredicate([&Case](const FString& Note) { return Note.Contains(Case.ExpectedResponse); }));
		TestTrue(FString::Printf(TEXT("%s: it steered both mouse keys (%s)"), Case.Name, *FString::Join(Aimed.Result.Inputs, TEXT(", "))),
			Aimed.Result.Inputs == TArray<FString>({ TEXT("MouseX"), TEXT("MouseY") }));
		// The keys' last release is read on the tick after.
		Case.Look.Tick(World, Controller);
		TickAndWatch(Manager, DriveId);
	}
	TestTrue(TEXT("the control rotation was never written"), Controller.GetControlRotation().IsNearlyZero());
	Manager.Shutdown();
	return true;
}

// An aim at an actor follows it as it moves, leading it by its own motion, so it settles on a target crossing the view and ends on it;
// an aim that starts on the moving target does not stop there, since the target has moved on by the time its first tick has run; and a
// target crossing faster than the tolerance a tick is still caught and tracked, the drive ending on it when its frames run out.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveAimLeadsAMovingTargetTest, "PlayCheck.Drive.AimLeadsAMovingTarget", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveAimLeadsAMovingTargetTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	// 1000 units out at 60 degrees of yaw, crossing the view at 0.7 degrees a tick.
	AStaticMeshActor* const Target = World.SpawnActor<AStaticMeshActor>(FVector(500.0, 866.0, 0.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("the target spawns"), Target))
	{
		return false;
	}
	Target->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
	const FVector Crossing(-10.4, 6.0, 0.0);
	const FVector FastCrossing(-52.0, 30.0, 0.0);
	const FSimulatedLook Look{ 1.4, 1.4 };
	const auto AimAtTheCrossingTarget = [this, &Manager, &World, &Controller, Target, &Look](const TCHAR* const What, const FVector& Step, const int32 MaxFrames)
	{
		FPlayCheckDriveManager::FAimRequest Request;
		Request.Actor = Target;
		Request.Frames = 120;
		TArray<FPlayCheckDriveManager::FPreparedDrive> Batch;
		FString Error;
		if (!TestTrue(FString::Printf(TEXT("%s: the aim prepares (error: %s)"), What, *Error), Manager.PrepareAim(World, Controller, Request, TEXT("aim at the crossing target"),
			Batch.AddDefaulted_GetRef(), Error)))
		{
			return;
		}
		const TArray<int32> DriveIds = Manager.BeginBatch(MoveTemp(Batch), Error);
		if (!TestEqual(FString::Printf(TEXT("%s: the aim starts (error: %s)"), What, *Error), DriveIds.Num(), 1))
		{
			return;
		}
		FWatchedDrive Aimed;
		for (int32 TickNumber = 0; TickNumber < 130 && !Aimed.bFinished; ++TickNumber)
		{
			Target->SetActorLocation(Target->GetActorLocation() + Step);
			Look.Tick(World, Controller);
			Aimed = TickAndWatch(Manager, DriveIds[0]);
		}
		TestTrue(FString::Printf(TEXT("%s: the aim completes (error: %s)"), What, *Aimed.Error), Aimed.bFinished && Aimed.Error.IsEmpty());
		TestTrue(FString::Printf(TEXT("%s: within %d frames (%d)"), What, MaxFrames, Aimed.Result.Frames), Aimed.Result.Frames > 0 && Aimed.Result.Frames <= MaxFrames);
		const double ViewAngle = ViewAngleTo(Controller, Target->GetActorLocation());
		TestTrue(FString::Printf(TEXT("%s: the view ends on the moving target (%g degrees off, the result says %g)"), What, ViewAngle, Aimed.Result.AimErrorDegrees),
			ViewAngle <= 1.0 && Aimed.Result.AimErrorDegrees <= 1.0);
		// The keys' last release is read on the tick after.
		Target->SetActorLocation(Target->GetActorLocation() + Step);
		Look.Tick(World, Controller);
		TickAndWatch(Manager, DriveIds[0]);
	};
	Controller.GetRootComponent()->SetWorldRotation(FRotator::ZeroRotator);
	AimAtTheCrossingTarget(TEXT("from 60 degrees off"), Crossing, 40);
	Controller.GetRootComponent()->SetWorldRotation(Target->GetActorLocation().Rotation());
	AimAtTheCrossingTarget(TEXT("starting on it"), Crossing, 40);
	Controller.GetRootComponent()->SetWorldRotation(FRotator::ZeroRotator);
	AimAtTheCrossingTarget(TEXT("crossing at 3.4 degrees a tick"), FastCrossing, 120);
	Manager.Shutdown();
	return true;
}

// An aim fails, naming what it found, when the view does not turn for any value it tries, and when its frames run out off target.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveAimFailsOffTargetTest, "PlayCheck.Drive.AimFailsOffTarget", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveAimFailsOffTargetTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;
	AddExpectedMessagePlain(TEXT("the view did not turn in yaw for MouseX values up to"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("its 3 frame(s) ran out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FString Error;
	const FVector Left(0.0, -1000.0, 0.0);
	Controller.GetRootComponent()->SetWorldRotation(FRotator::ZeroRotator);
	const int32 DeafDrive = StartAim(Manager, World, Controller, Left, 120, Error);
	if (!TestTrue(FString::Printf(TEXT("the aim at a view that never turns starts (error: %s)"), *Error), DeafDrive > 0))
	{
		return false;
	}
	const FWatchedDrive Deaf = RunAim(Manager, World, Controller, FSimulatedLook(), DeafDrive, 20);
	TestTrue(FString::Printf(TEXT("it fails once its probe has grown past the largest value it sends (error: %s)"), *Deaf.Error),
		Deaf.bFinished && Deaf.Error.Contains(TEXT("did not turn in yaw")));
	TestTrue(FString::Printf(TEXT("once every probe has been tried both ways (%d frames)"), Deaf.Result.Frames), Deaf.Result.Frames > 0 && Deaf.Result.Frames < 20);
	FSimulatedLook().Tick(World, Controller);
	TickAndWatch(Manager, DeafDrive);

	const FVector Behind(-1000.0, 10.0, 0.0);
	const FSimulatedLook Look{ 1.4, 1.4 };
	const int32 ShortDrive = StartAim(Manager, World, Controller, Behind, 3, Error);
	if (!TestTrue(FString::Printf(TEXT("the aim with too few frames starts (error: %s)"), *Error), ShortDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	const FWatchedDrive Short = RunAim(Manager, World, Controller, Look, ShortDrive, 10);
	TestTrue(FString::Printf(TEXT("it fails as its frames run out, saying how far off it is (error: %s)"), *Short.Error),
		Short.bFinished && Short.Error.Contains(TEXT("its 3 frame(s) ran out")) && Short.Error.Contains(TEXT("degrees from")));
	Manager.Shutdown();
	return true;
}

// An aim's look is neither taken over nor handed over: a drive on a mouse key it steers is refused, and an aim on a key another drive
// holds is too. Cancelling an aim releases its keys and is no failure: nothing is logged as a warning.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDriveAimKeepsItsLookTest, "PlayCheck.Drive.AimKeepsItsLook", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDriveAimKeepsItsLookTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	UWorld& World = *TestWorld.Get();
	FPlayCheckDriveManager Manager;

	FString Error;
	const FVector Behind(-1000.0, 10.0, 0.0);
	const FSimulatedLook Look{ 1.4, 1.4 };
	Controller.GetRootComponent()->SetWorldRotation(FRotator::ZeroRotator);
	const int32 AimDrive = StartAim(Manager, World, Controller, Behind, 60, Error);
	if (!TestTrue(FString::Printf(TEXT("the aim starts (error: %s)"), *Error), AimDrive > 0))
	{
		return false;
	}
	Look.Tick(World, Controller);
	TickAndWatch(Manager, AimDrive);
	const int32 TakingDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseX, 2.0, 10) }, TEXT("hold MouseX"), Error);
	TestTrue(FString::Printf(TEXT("a drive on a key the aim steers is refused (got: %s)"), *Error), TakingDrive == 0 && Error.Contains(TEXT("an aim steers its look")));

	TestEqual(TEXT("Cancel ends the aim"), Manager.Cancel({ AimDrive }), 1);
	const FWatchedDrive Cancelled = WatchNow(Manager, AimDrive);
	TestTrue(FString::Printf(TEXT("its watchers hear it was cancelled (error: %s)"), *Cancelled.Error), Cancelled.bFinished && Cancelled.Error.Contains(TEXT("was cancelled")));
	Look.Tick(World, Controller);
	TickAndWatch(Manager, AimDrive);
	Look.Tick(World, Controller);
	TickAndWatch(Manager, AimDrive);

	const int32 HoldDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::MouseY, 1.0, 10) }, TEXT("hold MouseY"), Error);
	if (!TestTrue(FString::Printf(TEXT("a key hold starts once the aim's release is read (error: %s)"), *Error), HoldDrive > 0))
	{
		Manager.Shutdown();
		return false;
	}
	const int32 RefusedAim = StartAim(Manager, World, Controller, Behind, 60, Error);
	TestTrue(FString::Printf(TEXT("an aim on a key another drive holds is refused (got: %s)"), *Error), RefusedAim == 0 && Error.Contains(TEXT("an aim steers its look")));
	TestEqual(TEXT("Cancel ends the hold"), Manager.Cancel({ HoldDrive }), 1);
	Manager.Shutdown();
	return true;
}

// A drive counts the ticks its input reached the game while a real player's could not, and why, as the mode stood when each tick
// began: none in a game input mode; every tick under a UI-only input mode; from the tick a mode set between ticks first meets, but not
// on the tick whose own input made the game set it; and every tick while the game viewport ignores input, with the input mode named
// too once it is set. GetActiveDrives reports the count so far, and the input record and the manifest hold the same ticks as ranges.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckDrivePlayerBlockedFramesTest, "PlayCheck.Drive.PlayerBlockedFrames", PlayCheckDriveKeyTest::Flags)

bool FPlayCheckDrivePlayerBlockedFramesTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckDriveKeyTest;
	if (RefuseWhileSomethingIsLive(*this))
	{
		return false;
	}
	const FScopedTestGameWorld TestWorld(7);
	const FScopedTestPlayer TestPlayer(TestWorld.Get());
	APlayerController& Controller = *TestPlayer.Controller;
	ULocalPlayer* const LocalPlayer = Controller.GetLocalPlayer();
	check(LocalPlayer);
	FWorldContext* const WorldContext = GEngine->GetWorldContextFromWorld(TestWorld.Get());
	check(WorldContext);
	// A game viewport client with no viewport widget: SetInputMode records the mode's legacy suppression on the controller and leaves
	// the viewport's ignore-input flag to the test.
	const TStrongObjectPtr<UGameViewportClient> ViewportClient(NewObject<UGameViewportClient>(GEngine));
	WorldContext->GameViewport = ViewportClient.Get();
	LocalPlayer->ViewportClient = ViewportClient.Get();
	ON_SCOPE_EXIT
	{
		LocalPlayer->ViewportClient = nullptr;
		WorldContext->GameViewport = nullptr;
	};
	FPlayCheckDriveManager Manager;
	// The UI-only drive's start note and the twice-ticked drive's.
	AddExpectedMessagePlain(TEXT("keeps a real player's input from the game"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	AddExpectedMessagePlain(TEXT("the game viewport ignores input"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	// Ticks the drive to its end as the engine does: each world tick begins (BeforeTickStart runs first, as code between ticks does),
	// the game runs (DuringTick, as game code reacting to the input does), then the manager advances. Ticks are numbered from 1.
	UWorld& World = *TestWorld.Get();
	const auto RunDrive = [this, &Manager, &World](const int32 DriveId, const TFunctionRef<void(int32)> BeforeTickStart, const TFunctionRef<void(int32)> DuringTick)
	{
		FWatchedDrive Watched;
		for (int32 TickNumber = 1; TickNumber <= 20 && !Watched.bFinished; ++TickNumber)
		{
			BeforeTickStart(TickNumber);
			++GFrameCounter;
			Manager.OnWorldTickStart(World);
			DuringTick(TickNumber);
			Manager.Tick();
			Watched = WatchNow(Manager, DriveId);
		}
		TestTrue(FString::Printf(TEXT("drive %d completed (error: %s)"), DriveId, *Watched.Error), Watched.bFinished && Watched.Error.IsEmpty());
		return Watched;
	};
	const auto NoChange = [](int32) {};
	const auto FindRecorded = [&Manager](const FPlayCheckDriveResult& Result) -> const FPlayCheckRecordedDrive*
	{
		const FPlayCheckPlayerInputRecord* const Record = Manager.GetInputRecorder().FindRecord(Result.PlayerNumber);
		return Record != nullptr ? Record->Drives.FindByPredicate([&Result](const FPlayCheckRecordedDrive& Drive) { return Drive.DriveId == Result.DriveId; }) : nullptr;
	};

	FString Error;
	Controller.SetInputMode(FInputModeGameOnly());
	const int32 GameDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(HeldButton, 1.0, 4) }, TEXT("hold F6"), Error);
	if (!TestTrue(FString::Printf(TEXT("the game-mode drive starts (error: %s)"), *Error), GameDrive > 0))
	{
		return false;
	}
	const FWatchedDrive Game = RunDrive(GameDrive, NoChange, NoChange);
	TestEqual(TEXT("a game input mode blocks no tick"), Game.Result.PlayerBlockedFrames, 0);
	TestTrue(TEXT("and names no reason"), Game.Result.PlayerBlockedReasons.IsEmpty());

	Controller.SetInputMode(FInputModeUIOnly());
	const int32 MenuDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(OtherButton, 1.0, 4) }, TEXT("hold F7"), Error);
	if (!TestTrue(FString::Printf(TEXT("the UI-only drive starts (error: %s)"), *Error), MenuDrive > 0))
	{
		return false;
	}
	TestTrue(TEXT("its start notes name the input mode and the count"), Manager.GetStartNotes(MenuDrive).ContainsByPredicate([](const FString& Note)
	{
		return Note.Contains(TEXT("input mode")) && Note.Contains(TEXT("PlayerBlockedFrames"));
	}));
	const FWatchedDrive Menu = RunDrive(MenuDrive, NoChange, NoChange);
	TestEqual(TEXT("a UI-only input mode blocks every tick"), Menu.Result.PlayerBlockedFrames, Menu.Result.Frames);
	TestEqual(TEXT("over its four frames"), Menu.Result.Frames, 4);
	TestTrue(TEXT("for the input mode"), Menu.Result.PlayerBlockedReasons == TArray<EPlayCheckPlayerBlock>({ EPlayCheckPlayerBlock::InputMode }));
	if (const FPlayCheckRecordedDrive* const Recorded = FindRecorded(Menu.Result); TestNotNull(TEXT("the record holds the UI-only drive"), Recorded))
	{
		TestTrue(TEXT("as one range over its input frames, named input_mode"), Recorded->PlayerBlocked.Num() == 1
			&& Recorded->PlayerBlocked[0].FirstFrame == Menu.Result.StartFrame + 1 && Recorded->PlayerBlocked[0].LastFrame == Menu.Result.EndFrame
			&& Recorded->PlayerBlocked[0].Reasons == TArray<FString>({ TEXT("input_mode") }));
	}

	Controller.SetInputMode(FInputModeGameOnly());
	const int32 SwitchDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(BoundButton, 1.0, 6) }, TEXT("hold F8"), Error);
	if (!TestTrue(FString::Printf(TEXT("the switching drive starts (error: %s)"), *Error), SwitchDrive > 0))
	{
		return false;
	}
	int32 ActiveAfterSwitch = INDEX_NONE;
	const FWatchedDrive Switch = RunDrive(SwitchDrive, [&Controller, &Manager, &ActiveAfterSwitch, SwitchDrive](const int32 TickNumber)
	{
		if (TickNumber == 3)
		{
			Controller.SetInputMode(FInputModeUIOnly());
		}
		else if (TickNumber == 4)
		{
			const TArray<FPlayCheckActiveDriveInfo> Active = Manager.GetActiveDrives();
			const FPlayCheckActiveDriveInfo* const Info = Active.FindByPredicate([SwitchDrive](const FPlayCheckActiveDriveInfo& Candidate) { return Candidate.DriveId == SwitchDrive; });
			ActiveAfterSwitch = Info != nullptr ? Info->PlayerBlockedFrames : INDEX_NONE;
		}
	}, NoChange);
	TestEqual(TEXT("a mode set between ticks blocks from the next tick on"), Switch.Result.PlayerBlockedFrames, Switch.Result.Frames - 2);
	TestEqual(TEXT("GetActiveDrives counts the blocked tick so far"), ActiveAfterSwitch, 1);

	// The game reacting to the drive's own press: the tick that carried it was read in a game mode.
	Controller.SetInputMode(FInputModeGameOnly());
	const int32 OpeningDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::F9, 1.0, 6) }, TEXT("hold F9"), Error);
	if (!TestTrue(FString::Printf(TEXT("the menu-opening drive starts (error: %s)"), *Error), OpeningDrive > 0))
	{
		return false;
	}
	const FWatchedDrive Opening = RunDrive(OpeningDrive, NoChange, [&Controller](const int32 TickNumber)
	{
		if (TickNumber == 3)
		{
			Controller.SetInputMode(FInputModeUIOnly());
		}
	});
	TestEqual(TEXT("a mode the game sets during a tick blocks only the ticks after it"), Opening.Result.PlayerBlockedFrames, Opening.Result.Frames - 3);

	Controller.SetInputMode(FInputModeGameOnly());
	ViewportClient->SetIgnoreInput(true);
	const int32 IgnoredDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(ForeignButton, 1.0, 4) }, TEXT("hold F10"), Error);
	if (!TestTrue(FString::Printf(TEXT("the ignored-viewport drive starts (error: %s)"), *Error), IgnoredDrive > 0))
	{
		return false;
	}
	const FWatchedDrive Ignored = RunDrive(IgnoredDrive, [&Controller](const int32 TickNumber)
	{
		if (TickNumber == 3)
		{
			Controller.SetInputMode(FInputModeUIOnly());
		}
	}, NoChange);
	Controller.SetInputMode(FInputModeGameOnly());
	ViewportClient->SetIgnoreInput(false);
	TestEqual(TEXT("a viewport ignoring input blocks every tick"), Ignored.Result.PlayerBlockedFrames, 4);
	TestTrue(TEXT("naming the viewport, then the input mode once it is set"),
		Ignored.Result.PlayerBlockedReasons == TArray<EPlayCheckPlayerBlock>({ EPlayCheckPlayerBlock::ViewportIgnoresInput, EPlayCheckPlayerBlock::InputMode }));
	if (const FPlayCheckRecordedDrive* const Recorded = FindRecorded(Ignored.Result); TestNotNull(TEXT("the record holds the ignored-viewport drive"), Recorded))
	{
		TestTrue(TEXT("as two ranges, split where the reasons change"), Recorded->PlayerBlocked.Num() == 2
			&& Recorded->PlayerBlocked[0].LastFrame == Ignored.Result.StartFrame + 2 && Recorded->PlayerBlocked[0].Reasons == TArray<FString>({ TEXT("viewport_ignores_input") })
			&& Recorded->PlayerBlocked[1].FirstFrame == Ignored.Result.StartFrame + 3
			&& Recorded->PlayerBlocked[1].Reasons == TArray<FString>({ TEXT("input_mode"), TEXT("viewport_ignores_input") }));
	}
	const FPlayCheckPlayerInputRecord Record = Manager.GetInputRecorder().CopyRecord(Ignored.Result.PlayerNumber);
	const TSharedRef<FJsonObject> Manifest = UE::PlayCheck::MakeInputManifestJson(Record, Ignored.Result.StartFrame, Ignored.Result.EndFrame);
	const TArray<TSharedPtr<FJsonValue>>* Drives = nullptr;
	const TSharedPtr<FJsonValue>* const Row = Manifest->TryGetArrayField(TEXT("drives"), Drives)
		? Drives->FindByPredicate([IgnoredDrive](const TSharedPtr<FJsonValue>& Value) { return Value->AsObject()->GetIntegerField(TEXT("drive_id")) == IgnoredDrive; })
		: nullptr;
	if (TestNotNull(TEXT("the manifest lists the ignored-viewport drive"), Row))
	{
		const TSharedPtr<FJsonObject> RowObject = (*Row)->AsObject();
		const TArray<TSharedPtr<FJsonValue>>* Ranges = nullptr;
		TestEqual(TEXT("with its blocked frames"), static_cast<int32>(RowObject->GetIntegerField(TEXT("player_blocked_frames"))), 4);
		const FPlayCheckRecordedDrive* const Recorded = FindRecorded(Ignored.Result);
		// Left null when the field is missing.
		RowObject->TryGetArrayField(TEXT("player_blocked_ranges"), Ranges);
		const bool bRangesMatch = Recorded != nullptr && Ranges != nullptr && Ranges->Num() == Recorded->PlayerBlocked.Num();
		TestTrue(TEXT("and as many ranges as the record"), bRangesMatch);
		if (Recorded != nullptr && Ranges != nullptr && bRangesMatch)
		{
			for (int32 RangeIndex = 0; RangeIndex < Ranges->Num(); ++RangeIndex)
			{
				const TSharedPtr<FJsonObject> RangeObject = (*Ranges)[RangeIndex]->AsObject();
				const FPlayCheckBlockedRange& Expected = Recorded->PlayerBlocked[RangeIndex];
				TArray<FString> Reasons;
				RangeObject->TryGetStringArrayField(TEXT("reasons"), Reasons);
				TestTrue(FString::Printf(TEXT("range %d matches the record's frames and reasons"), RangeIndex),
					static_cast<int64>(RangeObject->GetNumberField(TEXT("first_engine_frame"))) == Expected.FirstFrame
					&& static_cast<int64>(RangeObject->GetNumberField(TEXT("last_engine_frame"))) == Expected.LastFrame && Reasons == Expected.Reasons);
			}
		}
	}

	// A world ticked twice before the drive advances: each tick is judged as it began, not only the last.
	Controller.SetInputMode(FInputModeUIOnly());
	const int32 SubTickDrive = Manager.StartInjection(World, Controller, { MakeKeyRequest(EKeys::F11, 1.0, 4) }, TEXT("hold F11"), Error);
	if (!TestTrue(FString::Printf(TEXT("the twice-ticked drive starts (error: %s)"), *Error), SubTickDrive > 0))
	{
		return false;
	}
	++GFrameCounter;
	Manager.OnWorldTickStart(World);
	Controller.SetInputMode(FInputModeGameOnly());
	++GFrameCounter;
	Manager.OnWorldTickStart(World);
	Manager.Tick();
	const TArray<FPlayCheckActiveDriveInfo> Active = Manager.GetActiveDrives();
	const FPlayCheckActiveDriveInfo* const SubTickInfo = Active.FindByPredicate([SubTickDrive](const FPlayCheckActiveDriveInfo& Candidate) { return Candidate.DriveId == SubTickDrive; });
	TestTrue(TEXT("the blocked first tick is counted, the second is not"), SubTickInfo != nullptr && SubTickInfo->PlayerBlockedFrames == 1);
	const FWatchedDrive SubTick = RunDrive(SubTickDrive, NoChange, NoChange);
	TestEqual(TEXT("and only it, once the drive has ended"), SubTick.Result.PlayerBlockedFrames, 1);
	Manager.Shutdown();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
