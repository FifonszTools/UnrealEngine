// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceInputLog.h"
#include "CadencePlayerInput.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "InputAction.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogCadenceInput);

IMPLEMENT_MODULE(FDefaultModuleImpl, CadenceInput)

namespace UE::CadenceInput
{
	/** Calls Callback for each local player whose controller has a Cadence player input. */
	static void ForEachCadencePlayerInput(const UWorld* World, TFunctionRef<void(ULocalPlayer*, UCadencePlayerInput*)> Callback)
	{
		const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
		if (GameInstance == nullptr)
		{
			return;
		}

		for (ULocalPlayer* LocalPlayer : GameInstance->GetLocalPlayers())
		{
			const APlayerController* PlayerController = LocalPlayer ? ToRawPtr(LocalPlayer->PlayerController) : nullptr;
			if (UCadencePlayerInput* CadencePlayerInput = PlayerController ? Cast<UCadencePlayerInput>(PlayerController->PlayerInput) : nullptr)
			{
				Callback(LocalPlayer, CadencePlayerInput);
			}
		}
	}

	static FAutoConsoleCommandWithWorldAndArgs CmdDumpRecordedFrames(
		TEXT("CadenceInput.DumpRecordedFrames"),
		TEXT("Logs the record buffer of each Cadence player input. Optional argument: the number of newest frames to list event by event (default 10)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
			{
				const int32 NumFramesToDetail = (Args.Num() > 0) ? FCString::Atoi(*Args[0]) : 10;

				ForEachCadencePlayerInput(World, [NumFramesToDetail](ULocalPlayer* LocalPlayer, UCadencePlayerInput* PlayerInput)
					{
						uint64 OldestFrame = 0;
						uint64 NewestFrame = 0;
						if (!PlayerInput->GetRecordedFrameRange(OldestFrame, NewestFrame))
						{
							UE_LOGF(LogCadenceInput, Log, "%ls / %ls: record buffer is empty.",
								*GetNameSafe(LocalPlayer), *GetNameSafe(PlayerInput));
							return;
						}

						const TArray<FCadenceInputFrameRecord>& Frames = PlayerInput->GetRecordedFrames();
						int32 TotalEvents = 0;
						for (const FCadenceInputFrameRecord& Frame : Frames)
						{
							TotalEvents += Frame.Events.Num();
						}

						UE_LOGF(LogCadenceInput, Log, "%ls / %ls: %d frames buffered [%llu..%llu], %d events total.",
							*GetNameSafe(LocalPlayer), *GetNameSafe(PlayerInput), Frames.Num(), OldestFrame, NewestFrame, TotalEvents);

						for (int32 FrameIndex = FMath::Max(0, Frames.Num() - NumFramesToDetail); FrameIndex < Frames.Num(); ++FrameIndex)
						{
							const FCadenceInputFrameRecord& Frame = Frames[FrameIndex];
							UE_LOGF(LogCadenceInput, Log, "  Frame %llu: %d events", Frame.CadenceFrame, Frame.Events.Num());
							for (const FCadenceInputEventRecord& Event : Frame.Events)
							{
								UE_LOGF(LogCadenceInput, Log, "    %ls %ls value=%ls handle=%u",
									*GetNameSafe(Event.Action),
									*UEnum::GetValueAsString(Event.TriggerEvent),
									*Event.ActionInstance.GetValue().ToString(),
									Event.BindingHandle);
							}
						}
					});
			}),
		ECVF_Cheat);
}
