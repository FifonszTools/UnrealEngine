// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Cadence/CadenceSubsystem.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Predicted game code of a case: a function the game thread of one world runs once per simulated frame, at the start
 * of the world's forward tick and again on every frame a Cadence resimulation replays.
 */
namespace UE::NetPhysics::Tests
{

class FNetPhysPredictedCode
{
public:
	/** ServerFrame is the frame the code runs for; bReplayed is true on a frame a resimulation replays. */
	using FCode = TFunction<void(int32 ServerFrame, bool bReplayed)>;

	FNetPhysPredictedCode() = default;

	~FNetPhysPredictedCode()
	{
		Stop();
	}

	FNetPhysPredictedCode(const FNetPhysPredictedCode&) = delete;
	FNetPhysPredictedCode& operator=(const FNetPhysPredictedCode&) = delete;

	void Start(UWorld* World, FCode Code)
	{
		Stop();
		const TSharedRef<FState> NewState = MakeShared<FState>();
		NewState->World = World;
		NewState->Code = MoveTemp(Code);
		State = NewState;
		ForwardHandle = FWorldDelegates::OnWorldTickStart.AddLambda([NewState](UWorld* TickedWorld, ELevelTick TickType, float DeltaSeconds)
		{
			if (TickedWorld == nullptr || TickedWorld != NewState->World.Get() || UCadenceSubsystem::IsResimulatingFrame(TickedWorld))
			{
				return;
			}
			/** A world tick that follows one whose step is still to be dispatched is the same frame again. */
			const int32 Frame = GetFrame(TickedWorld);
			if (Frame != NewState->LastForwardFrame)
			{
				NewState->LastForwardFrame = Frame;
				NewState->Code(Frame, /*bReplayed*/ false);
			}
		});
		if (UCadenceSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
		{
			Cadence = Subsystem;
			ReplayHandle = Subsystem->OnPredictedStep().AddLambda([NewState](float DeltaTime)
			{
				UWorld* ReplayedWorld = NewState->World.Get();
				if (ReplayedWorld != nullptr && UCadenceSubsystem::IsResimulatingFrame(ReplayedWorld))
				{
					NewState->Code(GetFrame(ReplayedWorld), /*bReplayed*/ true);
				}
			});
		}
	}

	void Stop()
	{
		if (ForwardHandle.IsValid())
		{
			FWorldDelegates::OnWorldTickStart.Remove(ForwardHandle);
			ForwardHandle.Reset();
		}
		if (UCadenceSubsystem* Subsystem = Cadence.Get())
		{
			Subsystem->OnPredictedStep().Remove(ReplayHandle);
		}
		ReplayHandle.Reset();
		Cadence.Reset();
		State.Reset();
	}

private:
	struct FState
	{
		TWeakObjectPtr<UWorld> World;
		FCode Code;
		int32 LastForwardFrame = INDEX_NONE;
	};

	/** The server frame of the step the game thread is on: the frame Cadence simulates or replays where it runs, else the step the world dispatches next. */
	static int32 GetFrame(UWorld* World)
	{
		if (const UCadenceSubsystem* Subsystem = UCadenceSubsystem::GetActiveFor(World); Subsystem != nullptr && Subsystem->GetFrameModel() == ECadenceFrameModel::FixedSubTick)
		{
			return static_cast<int32>(UCadenceSubsystem::GetCadenceServerFrameNumber(World));
		}
		return UE::NetworkPhysicsUtils::GetUpcomingServerFrame_External(World);
	}

	TSharedPtr<FState> State;
	TWeakObjectPtr<UCadenceSubsystem> Cadence;
	FDelegateHandle ForwardHandle;
	FDelegateHandle ReplayHandle;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
