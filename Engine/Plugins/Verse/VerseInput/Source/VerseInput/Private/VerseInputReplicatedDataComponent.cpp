// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseInputReplicatedDataComponent.h"
#include "Input.available_input_devices.gen.ipp"

#include "Algo/Accumulate.h"
#include "Application/SlateApplicationBase.h"
#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "CadencePlayerInput.h"
#include "CommonInputBaseTypes.h"
#include "CommonInputSubsystem.h"
#include "CommonInputTypeEnum.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystemInterface.h"
#include "EnhancedInputSubsystems.h"
#include "EnhancedPlayerInput.h"
#include "ExecutionEngine.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/InputDeviceSubsystem.h"
#include "GameFramework/InputSettings.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Input.input_method.gen.h"
#include "Input.screen_orientation.gen.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "Interfaces/IPluginManager.h"
#include "ISolarisModule.h"
#include "Misc/CoreDelegates.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/UnrealNetwork.h"
#include "Player/VersePlayer.h"
#include "SpatialMath/Vector3.h"
#include "TimerManager.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "VerseEvent.h"
#include "VerseInputClientMappingState.h"
#include "VerseInputEvents.h"
#include "VerseInputLogging.h"
#include "VerseStm.h"
#include "VerseValue.h"
#include "WorldTickDriver.h"

namespace VerseInputCVars
{
	TAutoConsoleVariable<int32> CVar_InputMappingDefaultPriority(TEXT("VerseInput.InputMappingDefaultPriority"), 10000, TEXT("Default priority for Verse input mapping assets."));
	TAutoConsoleVariable<int32> CVar_MappingStackPriorityRange(TEXT("VerseInput.MappingStackPriorityRange"), 1024,
		TEXT("How many Enhanced Input priorities directly above VerseInput.InputMappingDefaultPriority the AddMapping registration stack uses. Each registration takes the next one up and the live registrations are renumbered from the bottom when the band is used up, so every priority in the band is used over a session. The band must stay clear of non-Verse mapping contexts, so that Verse contexts keep their order against them."));
	TAutoConsoleVariable<int32> CVar_InputComponentDefaultPriority(TEXT("VerseInput.InputComponentDefaultPriority"), 100, TEXT("Default priority for Verse input mapping assets."));
	TAutoConsoleVariable<float> CVar_ReplicationFrequency(TEXT("VerseInput.ReplicationFrequency"), 0.0f, TEXT("Maximum time until client Verse input batches are replicated to the server. A value of 0 or lower will send every frame."));
	TAutoConsoleVariable<bool> CVar_RemoveMappingsOnShutdownComp(TEXT("VerseInput.RemoveMappingsOnShutdownComp"), true, TEXT("If true, when the UVerseReplicatedInputDataComponent component is unregistered it will remove any verse-added IMCs"));
	TAutoConsoleVariable<bool> CVar_ReleaseAssetsOnPluginUnmount(TEXT("VerseInput.ReleaseAssetsOnPluginUnmount"), true, TEXT("If true, when a Verse plugin unmounts (such as on a Verse Push Changes) the component drops its references to that plugin's input assets so they can be garbage collected."));
	TAutoConsoleVariable<bool> CVar_AvailableInputDevicesFromPlatform(TEXT("VerseInput.Rollback.AvailableInputDevicesFromPlatform"), true,
		TEXT("If true, AvailableInputDevices is sourced from the platform: touch from the CommonInput capability settings, keyboard/mouse from that capability and, on consoles and mobile, whether one is attached (see VerseInput.Rollback.AvailableKeyboardMouseFromPresence), gamepad from IsGamepadAttached(). If false, all three are classified from the connected physical device list instead, which for touch never resolves and cannot report keyboard/mouse false."));
	TAutoConsoleVariable<bool> CVar_AvailableKeyboardMouseFromPresence(TEXT("VerseInput.Rollback.AvailableKeyboardMouseFromPresence"), true,
		TEXT("Consoles and mobile only. If true, AvailableInputDevices Keyboard and Mouse report whether one is attached, gated on the platform's CommonInput keyboard/mouse support. If false, both report that support, as before."));
	TAutoConsoleVariable<float> CVar_KeyboardMousePollSeconds(TEXT("VerseInput.KeyboardMousePollSeconds"), 10.0f,
		TEXT("Consoles and mobile only. How often to re-check keyboard/mouse attachment, since platforms raise no event when one connects or disconnects. A keyboard or mouse in use is picked up immediately through the input method change; the poll catches removal and attached but unused devices. 0 or less disables polling."));
	TAutoConsoleVariable<bool> CVar_RemoveInputMappingRemovesUnheldMappings(TEXT("VerseInput.Rollback.RemoveInputMappingRemovesUnheldMappings"), true,
		TEXT("If true, RemoveInputMapping also removes a mapping Verse did not add, such as one the game applies by default."));
	TAutoConsoleVariable<bool> CVar_AddMappingUsesRegistrationOrder(TEXT("VerseInput.Rollback.AddMappingUsesRegistrationOrder"), true,
		TEXT("If true, each AddMapping registration takes a place in the registration stack, so the most recently registered mapping wins a key it shares with another. If false, AddMapping takes no place and sends no stack priority, as AddInputMapping does: the mapping keeps the priority it is applied at, else the one it had when Verse last removed it, else VerseInput.InputMappingDefaultPriority."));
}

namespace VerseInputReplicatedDataComponent_Internal
{
	// How often a client polls for the owning controller of a component that has none yet. Another player's component
	// never gets one there; the local player's own component gets it once the controller reference replicates.
	static constexpr float OwningControllerPollSeconds = 0.25f;

	// The registration stack priorities lie in (OutBottom, OutTop]: above a Verse mapping with no place in the stack, which
	// sits at the default priority, and below the non-Verse contexts that win over every Verse one.
	static void GetMappingStackBand(int32& OutBottom, int32& OutTop)
	{
		const int32 Range = FMath::Max(1, VerseInputCVars::CVar_MappingStackPriorityRange.GetValueOnAnyThread());
		// Every priority in the band is above INDEX_NONE, which tells the client an IMC has no stack priority.
		OutBottom = FMath::Clamp(VerseInputCVars::CVar_InputMappingDefaultPriority.GetValueOnAnyThread(), INDEX_NONE, MAX_int32 - Range);
		OutTop = OutBottom + Range;
	}

	static FTickFunction* GetVersePrePhysicsTickFunction(UWorld* World)
	{
		UWorldExecutionSubsystem* Execution = World ? World->GetSubsystem<UWorldExecutionSubsystem>() : nullptr;
		return Execution ? Execution->GetPrePhysicsTickFunction() : nullptr;
	}

	static const GenericApplication* GetPlatformApplication()
	{
		return FSlateApplicationBase::IsInitialized() ? FSlateApplicationBase::Get().GetPlatformApplication().Get() : nullptr;
	}

	static bool IsAnyGamepadConnected()
	{
		const GenericApplication* PlatformApplication = GetPlatformApplication();
		return PlatformApplication && PlatformApplication->IsGamepadAttached();
	}

#if !PLATFORM_DESKTOP
	static bool IsKeyboardAttached()
	{
		const GenericApplication* PlatformApplication = GetPlatformApplication();
		return PlatformApplication && PlatformApplication->IsKeyboardAttached();
	}

	static bool IsMouseAttached()
	{
		const GenericApplication* PlatformApplication = GetPlatformApplication();
		return PlatformApplication && PlatformApplication->IsMouseAttached();
	}
#endif

#if PLATFORM_DESKTOP
	static bool IsSimulatingMobileTouch(const UWorld* World)
	{
		if (!World)
		{
			return false;
		}

		if (World->IsPlayInMobilePreview())
		{
			return true;
		}

		// Editor mobile-simulation toggles set ULevelEditorPlaySettings::UseMouseForTouch, which makes the
		// mouse generate touch events for the whole session. They do not change the preview platform, so
		// IsPlayInMobilePreview() does not see them.
		const UGameViewportClient* ViewportClient = World->GetGameViewport();
		if (ViewportClient && ViewportClient->GetUseMouseForTouch())
		{
			return true;
		}

		// Client builds fake touch through Slate instead (e.g. UEFN Mobile Session, -faketouches, -simmobile).
		// Read the raw flag: IsFakingTouchEvents() drops out while CommonInput holds faking off for gamepad or KBM.
		return FSlateApplication::IsInitialized() && FSlateApplication::Get().GetIsFakeTouch();
	}
#endif

	static Escreen_orientation ResolveScreenOrientation(const EDeviceScreenOrientation DeviceOrientation)
	{
		switch (DeviceOrientation)
		{
			case EDeviceScreenOrientation::Portrait:
			case EDeviceScreenOrientation::PortraitUpsideDown:
				return Escreen_orientation::Portrait;

			// Landscape values, plus Unknown on a device with no orientation sensor.
			default:
				return Escreen_orientation::Landscape;
		}
	}
}

UVerseReplicatedInputDataComponent::UVerseReplicatedInputDataComponent()
{
	bWantsInitializeComponent = true;
	bAutoActivate = true;

	constexpr bool bShouldTick = true;
	
	PrimaryComponentTick.bStartWithTickEnabled = bShouldTick;
	PrimaryComponentTick.bCanEverTick = bShouldTick;
	PrimaryComponentTick.bAllowTickOnDedicatedServer = bShouldTick;
	PrimaryComponentTick.bTickEvenWhenPaused = true;

	// Tick in post physics so that input is always evaluated before we attempt to replicate it
	PrimaryComponentTick.TickGroup = TG_PostPhysics;

	PrimaryComponentTick.TickInterval = VerseInputCVars::CVar_ReplicationFrequency.GetValueOnAnyThread();

	ClientMappingState = MakePimpl<FVerseInputClientMappingState>(*this);
}

FOnVersePlayerInputCreated UVerseReplicatedInputDataComponent::OnVersePlayerInputCreated;
FOnVerseInputRaised UVerseReplicatedInputDataComponent::ServerInputRaised;
FOnVerseInputRaised UVerseReplicatedInputDataComponent::ClientInputExecuted;

FOnVerseInputRaised& UVerseReplicatedInputDataComponent::OnServerInputRaised()
{
	return ServerInputRaised;
}

FOnVerseInputRaised& UVerseReplicatedInputDataComponent::OnClientInputExecuted()
{
	return ClientInputExecuted;
}

FOnVersePlayerInputCreated& UVerseReplicatedInputDataComponent::GetVersePlayerInputCreatedDelegate()
{
	return OnVersePlayerInputCreated;
}

void UVerseReplicatedInputDataComponent::GetComponentsForController(const APlayerController* Controller, TArray<UVerseReplicatedInputDataComponent*>& OutComponents)
{
	if (!Controller)
	{
		return;
	}

	// GetComponents empties its output, so each actor's components are gathered separately.
	TArray<UVerseReplicatedInputDataComponent*> FoundComponents;
	Controller->GetComponents(FoundComponents);
	OutComponents.Append(FoundComponents);

	if (const APlayerState* PlayerState = Controller->PlayerState)
	{
		PlayerState->GetComponents(FoundComponents);
		OutComponents.Append(FoundComponents);
	}
}

verse::player* UVerseReplicatedInputDataComponent::ResolveVersePlayer() const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	if (APlayerController* PC = GetOwningPlayerController())
	{
		return verse::player::GetPlayerForController(World, PC);
	}

	// Another player's controller does not exist on a client, but its PlayerState's net id still finds the agent. Only on
	// a client: on the server the net id lookup creates an agent when it finds none.
	const APlayerState* PlayerState = GetNetMode() == NM_Client ? GetOwningPlayerState() : nullptr;
	if (PlayerState)
	{
		return verse::player::GetPlayerForNetId(World, PlayerState->GetUniqueId());
	}

	return nullptr;
}

void UVerseReplicatedInputDataComponent::AddMappingContextFromVerse_Implementation(UInputMappingContext* InputMapping, const int32 Priority/* = -1 */)
{
	if (!InputMapping || ClientMappingState->ReleasedMappings.Contains(FObjectKey(InputMapping)))
	{
		return;
	}

	const bool bHadStackPriority = ClientMappingStackPriorities.Contains(InputMapping);
	if (Priority != INDEX_NONE)
	{
		ClientMappingStackPriorities.Add(InputMapping, Priority);
	}
	else
	{
		ClientMappingStackPriorities.Remove(InputMapping);
	}

	if (InputMappings.Contains(InputMapping))
	{
		// Already added for Verse, so only its place in the registration stack changed.
		if (Priority != INDEX_NONE)
		{
			ClientMappingState->RepositionInputMapping(InputMapping, Priority);
		}
		else if (bHadStackPriority)
		{
			ClientMappingState->RepositionInputMapping(InputMapping, ClientMappingState->GetUnstackedPriority(InputMapping));
		}
		return;
	}

	ClientOnInputMappingAdded(InputMapping);
}

int32 UVerseReplicatedInputDataComponent::Server_GetMappingStackPriority(const UInputMappingContext* InputMapping) const
{
	const TObjectKey<UInputMappingContext> MappingKey(InputMapping);
	for (int32 Index = ServerMappingStack.Num() - 1; Index >= 0; --Index)
	{
		if (ServerMappingStack[Index].Mapping == MappingKey)
		{
			return ServerMappingStack[Index].Priority;
		}
	}
	return INDEX_NONE;
}

void UVerseReplicatedInputDataComponent::Server_PushMappingStackEntry(const UObject* Registration, const UInputMappingContext* InputMapping)
{
	// Ties left from a smaller band would stay under the new registration.
	Server_ResolveMappingStackTies();

	int32 BandBottom = 0;
	int32 BandTop = 0;
	VerseInputReplicatedDataComponent_Internal::GetMappingStackBand(BandBottom, BandTop);

	const int32 TopPriority = ServerMappingStack.IsEmpty() ? BandBottom : ServerMappingStack.Last().Priority;
	const bool bFits = TopPriority >= BandBottom && TopPriority < BandTop;
	ServerMappingStack.Add({ FObjectKey(Registration), TObjectKey<UInputMappingContext>(InputMapping), bFits ? TopPriority + 1 : BandTop });
	if (bFits)
	{
		return;
	}

	// The band is used up, or moved since the stack was numbered.
	Server_RenumberMappingStack(BandBottom, BandTop);

	const int32 Range = BandTop - BandBottom;
	if (ServerMappingStack.Num() > Range)
	{
		UE_LOGF(LogVerseInput, Warning, "[%ls] %d live AddMapping registrations exceed VerseInput.MappingStackPriorityRange (%d); the newest ones share a priority",
			*GetNameSafe(GetOwner()), ServerMappingStack.Num(), Range);
	}
}

void UVerseReplicatedInputDataComponent::Server_RenumberMappingStack(int32 BandBottom, int32 BandTop)
{
	// Renumbering keeps the order; registrations that outnumber the band share its top. The flush sends only the mappings
	// whose newest registration got a different priority.
	const int32 Range = BandTop - BandBottom;
	for (int32 Index = 0; Index < ServerMappingStack.Num(); ++Index)
	{
		ServerMappingStack[Index].Priority = BandBottom + 1 + FMath::Min(Index, Range - 1);
	}
	for (const FMappingStackEntry& Entry : ServerMappingStack)
	{
		const UInputMappingContext* Mapping = Entry.Mapping.ResolveObjectPtr();
		if (Mapping && ServerActiveMappings.Contains(Mapping))
		{
			Server_MarkMappingStackDirty(Mapping);
		}
	}
}

void UVerseReplicatedInputDataComponent::Server_ResolveMappingStackTies()
{
	// Ties come only from registrations clamped to the top of the band, so they are at the top of the stack, and the
	// common case costs one comparison.
	const int32 Num = ServerMappingStack.Num();
	if (Num < 2 || ServerMappingStack[Num - 1].Priority != ServerMappingStack[Num - 2].Priority)
	{
		return;
	}

	int32 BandBottom = 0;
	int32 BandTop = 0;
	VerseInputReplicatedDataComponent_Internal::GetMappingStackBand(BandBottom, BandTop);
	if (Num <= BandTop - BandBottom)
	{
		Server_RenumberMappingStack(BandBottom, BandTop);
	}
}

void UVerseReplicatedInputDataComponent::Server_MarkMappingStackDirty(const UInputMappingContext* InputMapping)
{
	ServerMappingSendStates.FindOrAdd(InputMapping).bDirty = true;
	if (bMappingStackFlushPending)
	{
		return;
	}

	// The flag and the timer follow the transaction: under the AutoRTFM runtime an aborted AddMapping or Cancel schedules
	// nothing. Outside a transaction OnCommit runs the work immediately. The timer, unlike the component tick, runs every frame whatever
	// VerseInput.ReplicationFrequency or the tick interval is, except while the world is paused, when TickComponent flushes.
	bMappingStackFlushPending = true;
	AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<UVerseReplicatedInputDataComponent>(this)]
	{
		UVerseReplicatedInputDataComponent* This = WeakThis.Get();
		if (!This)
		{
			return;
		}
		if (UWorld* World = This->GetWorld())
		{
			This->MappingStackFlushTimer = World->GetTimerManager().SetTimerForNextTick(This, &UVerseReplicatedInputDataComponent::Server_FlushMappingStack);
		}
		else
		{
			This->bMappingStackFlushPending = false;
		}
	});
}

void UVerseReplicatedInputDataComponent::Server_FlushMappingStack()
{
	bMappingStackFlushPending = false;
	if (UWorld* World = GetWorld())
	{
		// The tick flushes while the world is paused, before the timer can run.
		World->GetTimerManager().ClearTimer(MappingStackFlushTimer);
	}
	TArray<UInputMappingContext*, TInlineAllocator<8>> Sends;
	for (TPair<TObjectKey<UInputMappingContext>, FMappingStackSendState>& SendState : ServerMappingSendStates)
	{
		if (!SendState.Value.bDirty)
		{
			continue;
		}
		SendState.Value.bDirty = false;

		UInputMappingContext* Mapping = SendState.Key.ResolveObjectPtr();
		if (Mapping && ServerActiveMappings.Contains(Mapping) && Server_GetMappingStackPriority(Mapping) != SendState.Value.SentPriority)
		{
			Sends.Add(Mapping);
		}
	}

	// After the loop: where the client is local, the RPC runs its listeners at once, and they may change the map and the
	// stack. So each mapping's priority is read when it is sent. A listener can also remove a mapping still to be sent,
	// or have it sent at once by adding it back.
	for (UInputMappingContext* Mapping : Sends)
	{
		FMappingStackSendState* SendState = ServerMappingSendStates.Find(Mapping);
		const int32 Priority = Server_GetMappingStackPriority(Mapping);
		if (!SendState || SendState->SentPriority == Priority || !ServerActiveMappings.Contains(Mapping))
		{
			continue;
		}
		SendState->SentPriority = Priority;
#if WITH_DEV_AUTOMATION_TESTS
		++TestMappingContextAddSendCount;
#endif
		AddMappingContextFromVerse(Mapping, Priority);
	}
}

void UVerseReplicatedInputDataComponent::Server_SendMappingContextAdd(const UInputMappingContext* InputMapping, int32 Priority)
{
	FMappingStackSendState& SendState = ServerMappingSendStates.FindOrAdd(InputMapping);
	SendState.SentPriority = Priority;
	SendState.bDirty = false;
#if WITH_DEV_AUTOMATION_TESTS
	++TestMappingContextAddSendCount;
#endif
	// The RPC only sends a reference to the asset.
	AddMappingContextFromVerse(const_cast<UInputMappingContext*>(InputMapping), Priority);
}

void UVerseReplicatedInputDataComponent::NotifyServerOfMappingContextAdd(UInputMappingContext* InputMapping, EMappingHold Hold, const UObject* Registration)
{
	check(Hold != EMappingHold::Handle || Registration);
	if (!InputMapping)
	{
		return;
	}

	const bool bTakesStackPlace = Hold == EMappingHold::Handle && VerseInputCVars::CVar_AddMappingUsesRegistrationOrder.GetValueOnAnyThread();
	int32& HolderCount = ServerActiveMappings.FindOrAdd(InputMapping);
	++HolderCount;
	if (Hold == EMappingHold::Legacy)
	{
		++ServerLegacyMappingHolds.FindOrAdd(InputMapping);
	}
	else if (bTakesStackPlace)
	{
		// After the holder count, so that a renumbering marks this mapping too when it is already active.
		Server_PushMappingStackEntry(Registration, InputMapping);
	}
	if (HolderCount != 1)
	{
		// Already active, so the client has it and listeners have heard it added. A new registration makes it the most
		// recent mapping.
		if (bTakesStackPlace)
		{
			Server_MarkMappingStackDirty(InputMapping);
		}
		return;
	}

	// The client is told before listeners hear it, so anything a listener changes in response
	// reaches the client after this. A hold with no stack place, as AddInputMapping's, sends no stack priority: the IMC
	// keeps the one it was applied or last removed at, otherwise CVar_InputMappingDefaultPriority.
	Server_SendMappingContextAdd(InputMapping, Server_GetMappingStackPriority(InputMapping));
	OnServerMappingContextAdded.Broadcast(InputMapping);
}

void UVerseReplicatedInputDataComponent::NotifyServerOfMappingContextRemove(UInputMappingContext* InputMapping, EMappingHold Hold, const UObject* Registration)
{
	check(Hold != EMappingHold::Handle || Registration);
	int32* HolderCount = InputMapping ? ServerActiveMappings.Find(InputMapping) : nullptr;
	if (!HolderCount)
	{
		// RemoveInputMapping still turns off a mapping Verse did not add, such as one the game applies by default.
		// Server listeners only hear about mappings Verse made active, so they are not told.
		if (InputMapping && Hold == EMappingHold::Legacy && VerseInputCVars::CVar_RemoveInputMappingRemovesUnheldMappings.GetValueOnGameThread())
		{
			RemoveMappingContextFromVerse(InputMapping);
		}
		return;
	}

	const int32 PreviousStackPriority = Server_GetMappingStackPriority(InputMapping);
	if (Hold == EMappingHold::Handle)
	{
		const FObjectKey RegistrationKey(Registration);
		const int32 EntryIndex = ServerMappingStack.IndexOfByPredicate([&RegistrationKey](const FMappingStackEntry& Entry)
		{
			return Entry.Registration == RegistrationKey;
		});
		if (EntryIndex != INDEX_NONE)
		{
			ServerMappingStack.RemoveAt(EntryIndex);
			Server_ResolveMappingStackTies();
		}
	}

	switch (Hold)
	{
	case EMappingHold::Handle:
		--(*HolderCount);
		break;
	case EMappingHold::Legacy:
		*HolderCount -= ServerLegacyMappingHolds.FindRef(InputMapping);
		ServerLegacyMappingHolds.Remove(InputMapping);
		break;
	}
	if (*HolderCount > 0)
	{
		// Still held, so the client keeps it and listeners must not hear it removed. It moves back to its newest
		// remaining registration, or loses its place when only AddInputMapping holds it.
		if (Server_GetMappingStackPriority(InputMapping) != PreviousStackPriority)
		{
			Server_MarkMappingStackDirty(InputMapping);
		}
		return;
	}

	ServerActiveMappings.Remove(InputMapping);
	ServerLegacyMappingHolds.Remove(InputMapping);
	const TObjectKey<UInputMappingContext> MappingKey(InputMapping);
	ServerMappingStack.RemoveAll([&MappingKey](const FMappingStackEntry& Entry)
	{
		return Entry.Mapping == MappingKey;
	});
	ServerMappingSendStates.Remove(MappingKey);
	// Client first, then listeners, for the same reason as in NotifyServerOfMappingContextAdd.
	RemoveMappingContextFromVerse(InputMapping);
	OnServerMappingContextRemoved.Broadcast(InputMapping);
}

void UVerseReplicatedInputDataComponent::Server_RestoreMappingHoldOnRollback(UInputMappingContext* InputMapping, const UObject* Registration)
{
	if (!InputMapping || !ServerActiveMappings.Contains(InputMapping))
	{
		return;
	}

	const FObjectKey RegistrationKey(Registration);
	const int32 StackIndex = ServerMappingStack.IndexOfByPredicate([&RegistrationKey](const FMappingStackEntry& Entry)
	{
		return Entry.Registration == RegistrationKey;
	});
	const int32 StackPriority = StackIndex != INDEX_NONE ? ServerMappingStack[StackIndex].Priority : INDEX_NONE;
	::Verse::Stm::OnRollback([WeakThis = TWeakObjectPtr<UVerseReplicatedInputDataComponent>(this), WeakMapping = TWeakObjectPtr<UInputMappingContext>(InputMapping), RegistrationKey, StackIndex, StackPriority]()
	{
		UVerseReplicatedInputDataComponent* This = WeakThis.Get();
		UInputMappingContext* Mapping = WeakMapping.Get();
		if (This && Mapping)
		{
			This->Server_RestoreMappingHold(Mapping, RegistrationKey, StackIndex, StackPriority);
		}
	});
}

void UVerseReplicatedInputDataComponent::Server_RestoreMappingHold(UInputMappingContext* InputMapping, FObjectKey Registration, int32 StackIndex, int32 StackPriority)
{
	// The failed transaction's later changes rolled back first, so the stack is as the release left it, and the registration
	// goes back where it was. The release may have renumbered the stack since.
	const int32 PreviousStackPriority = Server_GetMappingStackPriority(InputMapping);
	int32& HolderCount = ServerActiveMappings.FindOrAdd(InputMapping);
	++HolderCount;
	if (StackIndex != INDEX_NONE)
	{
		const int32 Index = FMath::Min(StackIndex, ServerMappingStack.Num());
		ServerMappingStack.Insert({ Registration, TObjectKey<UInputMappingContext>(InputMapping), StackPriority }, Index);
		const bool bAboveOlder = Index == 0 || ServerMappingStack[Index - 1].Priority < StackPriority;
		const bool bBelowNewer = Index == ServerMappingStack.Num() - 1 || StackPriority < ServerMappingStack[Index + 1].Priority;
		if (!bAboveOlder || !bBelowNewer)
		{
			int32 BandBottom = 0;
			int32 BandTop = 0;
			VerseInputReplicatedDataComponent_Internal::GetMappingStackBand(BandBottom, BandTop);
			Server_RenumberMappingStack(BandBottom, BandTop);
		}
	}
	if (HolderCount != 1)
	{
		if (Server_GetMappingStackPriority(InputMapping) != PreviousStackPriority)
		{
			Server_MarkMappingStackDirty(InputMapping);
		}
		return;
	}

	// The release made it inactive, and the client and listeners heard so; they hear it added back the same way.
	Server_SendMappingContextAdd(InputMapping, Server_GetMappingStackPriority(InputMapping));
	OnServerMappingContextAdded.Broadcast(InputMapping);
}

void UVerseReplicatedInputDataComponent::ClientOnInputMappingAdded(const UInputMappingContext* InputMapping)
{
	if (!InputMapping)
	{
		return;
	}

	InputMappings.AddUnique(InputMapping);

	// The RPC can arrive before the reference to the owning controller does. InitializeInputComponent applies
	// InputMappings once the controller is known.
	if (!HasInputLocallyAvailable())
	{
		return;
	}

	FVerseInputClientMappingState& State = *ClientMappingState;

	if (State.FindChangingMapping(InputMapping))
	{
		// A listener added it back while Verse changes it in Enhanced Input; that change applies the hold when it ends. The
		// hold can have lost its stack place, as when the listener swapped the last AddMapping handle for AddInputMapping.
		const int32* StackPriority = ClientMappingStackPriorities.Find(InputMapping);
		State.DeferredRepositions.Add(InputMapping, StackPriority ? *StackPriority : State.GetUnstackedPriority(InputMapping));
		return;
	}

	UEnhancedInputLocalPlayerSubsystem* Subsystem = ULocalPlayer::GetSubsystemFromController<UEnhancedInputLocalPlayerSubsystem>(GetOwningPlayerController());
	if (!Subsystem)
	{
		UE_LOGF(LogVerseInput, Warning, "[%ls] Cannot apply Verse mapping %ls: the player controller has no Enhanced Input subsystem", *GetNameSafe(GetOwner()), *GetNameSafe(InputMapping));
		return;
	}
	State.ObserveInputSubsystem(*Subsystem);

	int32 Priority = INDEX_NONE;
	const bool bApplied = Subsystem->HasMappingContext(InputMapping, Priority);
	if (bApplied && State.AppliedMappings.Contains(InputMapping))
	{
		// Still applied for Verse, as when InitializeInputComponent runs again for the same local player: adding it again
		// would add a second registration, and its priority is not native code's.
		if (const int32* StackPriority = ClientMappingStackPriorities.Find(InputMapping))
		{
			State.RepositionInputMapping(InputMapping, *StackPriority);
		}
		OnVerseMappingContextAdded.Broadcast(InputMapping);
		return;
	}
	State.AppliedMappings.Remove(InputMapping);

	{
		FVerseInputClientMappingState::FChangingMappingScope ChangingScope(State, InputMapping, Priority);

		// A registration stack priority wins. Otherwise keep the priority of an IMC that is already applied or that Verse
		// removed; anything else gets the default.
		// Native code applied it before Verse did, unless another component's Verse code did.
		if (bApplied && !State.FindOtherVerseHolder(InputMapping))
		{
			State.NativeMappings.Add(InputMapping, { Priority });
		}
		if (const int32* FoundStackPriority = ClientMappingStackPriorities.Find(InputMapping))
		{
			// A copy: the move broadcasts to listeners.
			const int32 StackPriority = *FoundStackPriority;
			if (bApplied)
			{
				State.MoveMappingContext(*Subsystem, InputMapping, StackPriority);
			}
			Priority = StackPriority;
		}
		else if (!bApplied)
		{
			const int32* RemovedPriority = RemovedInputMappingPriorities.Find(InputMapping);
			Priority = RemovedPriority ? *RemovedPriority : VerseInputCVars::CVar_InputMappingDefaultPriority.GetValueOnAnyThread();
			State.UnstackedPriorities.Add(InputMapping, Priority);
		}
		RemovedInputMappingPriorities.Remove(InputMapping);

		// An applied untracked context has its one registration already, so adding it again would only broadcast an Added
		// that no Removed matches.
		if (!bApplied || InputMapping->GetRegistrationTrackingMode() != EMappingContextRegistrationTrackingMode::Untracked)
		{
			ChangingScope.SetVersePriority(Priority);
			State.AddVerseMappingContext(*Subsystem, InputMapping, Priority);
		}
		State.AppliedMappings.Add(InputMapping);
	}
	UE_LOGF(LogVerseInput, Verbose, "[%ls] Applied Verse mapping %ls at priority %d", *GetNameSafe(GetOwner()), *GetNameSafe(InputMapping), Priority);
	const bool bHeldBeforeBroadcast = InputMappings.Contains(InputMapping);
	const bool bAppliedBeforeBroadcast = State.AppliedMappings.Contains(InputMapping);
	OnVerseMappingContextAdded.Broadcast(InputMapping);
	// A listener's add or removal from here on was applied at once, and already applied what came before it.
	if (InputMappings.Contains(InputMapping) == bHeldBeforeBroadcast && State.AppliedMappings.Contains(InputMapping) == bAppliedBeforeBroadcast)
	{
		State.ApplyListenerChanges(InputMapping, /*bVerseHeldBefore*/ true);
	}
}

FVerseInputClientMappingState::FVerseInputClientMappingState(UVerseReplicatedInputDataComponent& InComponent)
	: Component(InComponent)
{
}

FVerseInputClientMappingState::FChangingMappingScope::FChangingMappingScope(FVerseInputClientMappingState& InState, const UInputMappingContext* InputMapping, int32 VersePriority)
	: State(InState)
	, Index(State.ChangingMappings.Add({ InputMapping, VersePriority }))
{
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = State.InputSubsystem.Get();
	State.ChangingMappings[Index].bUnapplied = !Subsystem || !Subsystem->HasMappingContext(InputMapping);
}

FVerseInputClientMappingState::FChangingMappingScope::~FChangingMappingScope()
{
	const UInputMappingContext* InputMapping = State.ChangingMappings[Index].Mapping;
	State.ChangingMappings.Pop(EAllowShrinking::No);
	// Once Verse's calls on the IMC end, and before anything Verse broadcasts about them, whose listeners can change it
	// natively again.
	if (!State.FindChangingMapping(InputMapping))
	{
		State.ApplyNativeChanges(InputMapping);
	}
}

void FVerseInputClientMappingState::FChangingMappingScope::SetVersePriority(int32 VersePriority)
{
	State.ChangingMappings[Index].VersePriority = VersePriority;
}

void FVerseInputClientMappingState::FChangingMappingScope::TakeOutRegistration()
{
	++State.ChangingMappings[Index].TakenOutRegistrations;
}

void FVerseInputClientMappingState::RepositionInputMapping(const UInputMappingContext* InputMapping, int32 Priority)
{
	if (FindChangingMapping(InputMapping))
	{
		// A listener moved it while Verse changes it in Enhanced Input; that change moves it when it ends.
		DeferredRepositions.Add(InputMapping, Priority);
		return;
	}

	// Before the owning controller is known, InitializeInputComponent applies the mapping at its stack priority.
	if (IEnhancedInputSubsystemInterface* Subsystem = Component.HasInputLocallyAvailable() ? Component.GetLocalInputSubsystem() : nullptr)
	{
		const bool bVerseHeldBefore = Component.InputMappings.Contains(InputMapping);
		MoveMappingContext(*Subsystem, InputMapping, Priority);
		ApplyListenerChanges(InputMapping, bVerseHeldBefore);
	}
}

void FVerseInputClientMappingState::MoveMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping, int32 Priority)
{
	int32 AppliedPriority = INDEX_NONE;
	if (!Subsystem.HasMappingContext(InputMapping, AppliedPriority) || AppliedPriority == Priority)
	{
		return;
	}

	FChangingMappingScope ChangingScope(*this, InputMapping, AppliedPriority);

	// The rebuild these calls request runs once, later, and sees the context present at both ends, so key mappings
	// that keep their winner keep their trigger state.
	// Enhanced Input keeps the priority of a counted context that is added again, so every registration is removed and
	// added back; the count is how many removals it takes to unapply it, one for an untracked context. Enhanced Input
	// broadcasts Removed and Added for each call, so listeners that count them stay balanced.
	// The cap bounds the loop against a listener that adds the context back on every removal.
	constexpr int32 MaxRegistrations = 1024;
	const FNativeMappingChange* NativeChangeBefore = DeferredNativeChanges.Find(InputMapping);
	const int32 NativeNoOpRemovalsBefore = NativeChangeBefore ? NativeChangeBefore->NoOpRemovals : 0;
	int32 RegistrationCount = 0;
	while (RegistrationCount < MaxRegistrations && Subsystem.HasMappingContext(InputMapping))
	{
		ChangingScope.TakeOutRegistration();
		RemoveVerseMappingContext(Subsystem, InputMapping);
		++RegistrationCount;
	}
	// Past the cap, the registrations added back join the ones left, which keep their priority.
	const bool bAllRemoved = !Subsystem.HasMappingContext(InputMapping);
	UE_CLOGF(!bAllRemoved, LogVerseInput, Warning, "[%ls] Verse mapping %ls has more than %d Enhanced Input registrations; the ones left keep their priority instead of moving to %d",
		*GetNameSafe(Component.GetOwner()), *GetNameSafe(InputMapping), MaxRegistrations, Priority);

	// Native code's changes so far are in the count; DeferredNativeChanges applies the later ones.
	const FNativeMappingChange* NativeChangeSoFar = DeferredNativeChanges.Find(InputMapping);
	const int32 NativeRegistrationsSoFar = NativeChangeSoFar ? NativeChangeSoFar->Registrations : 0;
	const int32 NativeNoOpRemovals = (NativeChangeSoFar ? NativeChangeSoFar->NoOpRemovals : 0) - NativeNoOpRemovalsBefore;
	const bool bCounted = InputMapping->GetRegistrationTrackingMode() == EMappingContextRegistrationTrackingMode::CountRegistrations;
	const int32 VerseRegistrations = AppliedMappings.Contains(InputMapping) ? 1 : 0;
	const int32 OtherVerseRegistrations = bCounted ? CountOtherVerseHolders(InputMapping) : 0;

	// A native removal while the loop had the context unapplied found nothing to remove, yet gave back one of native
	// code's registrations, which the loop took out; those stay out. Verse's and other components' go back.
	const int32 ReAddCount = bCounted && bAllRemoved
		? RegistrationCount - FMath::Clamp(NativeNoOpRemovals, 0, RegistrationCount - VerseRegistrations - OtherVerseRegistrations)
		: RegistrationCount;
	ChangingScope.SetVersePriority(bAllRemoved ? Priority : AppliedPriority);
	for (int32 Index = 0; Index < ReAddCount; ++Index)
	{
		AddVerseMappingContext(Subsystem, InputMapping, Priority);
	}

	// The move counted the registrations, so native code's are known from here on: all but this component's and the other
	// components' own.
	FNativeMappingState* Native = NativeMappings.Find(InputMapping);
	if (Native && bCounted)
	{
		Native->Registrations = bAllRemoved ? ReAddCount - VerseRegistrations - OtherVerseRegistrations - NativeRegistrationsSoFar : INDEX_NONE;
		if (bAllRemoved && Native->Registrations <= 0)
		{
			NativeMappings.Remove(InputMapping);
		}
	}
	UE_LOGF(LogVerseInput, Verbose, "[%ls] Moved Verse mapping %ls from priority %d to %d", *GetNameSafe(Component.GetOwner()), *GetNameSafe(InputMapping), AppliedPriority, Priority);
}

void FVerseInputClientMappingState::ApplyListenerChanges(const UInputMappingContext* InputMapping, bool bVerseHeldBefore)
{
	// Listeners ran during Verse's Enhanced Input calls on InputMapping. What they changed about Verse's hold on it reached
	// the component's InputMappings and DeferredRepositions only, and is applied now.
	int32 DeferredPriority = INDEX_NONE;
	const bool bDeferredReposition = DeferredRepositions.RemoveAndCopyValue(InputMapping, DeferredPriority);
	const bool bVerseHolds = Component.InputMappings.Contains(InputMapping);
	if (bVerseHeldBefore && !bVerseHolds)
	{
		Component.ClientOnInputMappingRemoved(InputMapping);
	}
	else if (!bVerseHeldBefore && bVerseHolds)
	{
		Component.ClientOnInputMappingAdded(InputMapping);
	}
	else if (bVerseHolds && bDeferredReposition)
	{
		RepositionInputMapping(InputMapping, DeferredPriority);
	}
}

void FVerseInputClientMappingState::AddVerseMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping, int32 Priority)
{
	TGuardValue<FVerseMappingCall> VerseCall(VerseMappingCall, { InputMapping, /*bAdd*/ true });
	Subsystem.AddMappingContext(InputMapping, Priority);
}

void FVerseInputClientMappingState::RemoveVerseMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping)
{
	TGuardValue<FVerseMappingCall> VerseCall(VerseMappingCall, { InputMapping, /*bAdd*/ false });
	Subsystem.RemoveMappingContext(InputMapping);
}

bool FVerseInputClientMappingState::IsVerseBroadcast(const UInputMappingContext* MappingContext, bool bAdded)
{
	// A listener bound before this component makes its call of the same kind inside Verse's, and that broadcast reaches
	// this first; both carry only the IMC, so they can't be told apart. Either way one of the two is taken as native
	// code's, and RecordNativeChange records the same for either.
	FVerseMappingCall& Call = VerseMappingCall;
	if (Call.Mapping != MappingContext || Call.bAdd != bAdded || Call.bBroadcastSeen)
	{
		return false;
	}
	Call.bBroadcastSeen = true;
	return true;
}

FVerseInputClientMappingState::FChangingMapping* FVerseInputClientMappingState::FindChangingMapping(const UInputMappingContext* InputMapping)
{
	return const_cast<FChangingMapping*>(static_cast<const FVerseInputClientMappingState*>(this)->FindChangingMapping(InputMapping));
}

const FVerseInputClientMappingState::FChangingMapping* FVerseInputClientMappingState::FindChangingMapping(const UInputMappingContext* InputMapping) const
{
	for (int32 Index = ChangingMappings.Num() - 1; Index >= 0; --Index)
	{
		if (ChangingMappings[Index].Mapping == InputMapping)
		{
			return &ChangingMappings[Index];
		}
	}
	return nullptr;
}

void FVerseInputClientMappingState::RecordNativeChange(const UInputMappingContext* MappingContext, bool bAdded, int32 VersePriority, int32 TakenOutRegistrations,
	bool bWasUnapplied)
{
	const bool bUntracked = MappingContext->GetRegistrationTrackingMode() == EMappingContextRegistrationTrackingMode::Untracked;
	FNativeMappingChange& Change = DeferredNativeChanges.FindOrAdd(MappingContext);
	Change.Registrations += bAdded ? 1 : -1;
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
	int32 Priority = INDEX_NONE;
	const bool bApplied = Subsystem && Subsystem->HasMappingContext(MappingContext, Priority);
	if (bUntracked)
	{
		// The state, not the call's kind: when the broadcast taken for Verse's was a listener's, this is Verse's own, and
		// the state is still what native code's latest call left.
		Change.bRemoved = !bApplied;
		Change.Priority = bApplied ? TOptional<int32>(Priority) : TOptional<int32>();
		return;
	}

	if (!bAdded && !bApplied && bWasUnapplied)
	{
		++Change.NoOpRemovals;
	}

	// A counted add sets the priority only when it applies the context, which Verse's change can leave unapplied for a
	// moment, and native code held none before it; one that joins registrations already applied takes their priority,
	// which is Verse's. Until a move counts native code's registrations, they are the ones it took out so far, but for
	// this component's and the other components' own.
	const FNativeMappingState* Native = NativeMappings.Find(MappingContext);
	const int32 NativeRegistrations = !Native ? 0 : Native->Registrations != INDEX_NONE ? Native->Registrations
		: TakenOutRegistrations - (AppliedMappings.Contains(MappingContext) ? 1 : 0) - CountOtherVerseHolders(MappingContext);
	const bool bNativeHeldNone = !Native || NativeRegistrations + Change.Registrations - 1 <= 0;
	if (bAdded && bApplied && Priority != VersePriority && bNativeHeldNone)
	{
		Change.Priority = Priority;
	}
}

void FVerseInputClientMappingState::ApplyNativeChanges(const UInputMappingContext* InputMapping)
{
	FNativeMappingChange Change;
	if (!DeferredNativeChanges.RemoveAndCopyValue(InputMapping, Change))
	{
		return;
	}
	ApplyNativeChange(InputMapping, Change);

	// The other components took native code's calls during this change for this one's Verse calls, so they would keep a
	// native priority native code has replaced. One that is changing the IMC itself, from a listener, is left as it was.
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
	TArray<UVerseReplicatedInputDataComponent*> PlayerComponents;
	UVerseReplicatedInputDataComponent::GetComponentsForController(Component.GetOwningPlayerController(), PlayerComponents);
	for (UVerseReplicatedInputDataComponent* Other : PlayerComponents)
	{
		if (Other != &Component && Subsystem && Other->ClientMappingState->InputSubsystem.Get() == Subsystem
			&& !Other->ClientMappingState->FindChangingMapping(InputMapping))
		{
			Other->ClientMappingState->ApplyNativeChange(InputMapping, Change);
		}
	}
}

void FVerseInputClientMappingState::ApplyNativeChange(const UInputMappingContext* InputMapping, const FNativeMappingChange& Change)
{
	// Native priorities are kept only for the IMCs Verse applied.
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
	if (!Subsystem || !AppliedMappings.Contains(InputMapping))
	{
		return;
	}
	if (!Subsystem->HasMappingContext(InputMapping))
	{
		// Native code removed every registration, Verse's own too.
		NativeMappings.Remove(InputMapping);
		return;
	}

	if (InputMapping->GetRegistrationTrackingMode() == EMappingContextRegistrationTrackingMode::Untracked)
	{
		// Native code's latest call decides: an add replaced the priority, a removal unapplied it for everyone.
		if (Change.Priority.IsSet())
		{
			NativeMappings.FindOrAdd(InputMapping).Priority = Change.Priority.GetValue();
		}
		else if (Change.bRemoved)
		{
			NativeMappings.Remove(InputMapping);
		}
	}
	else if (FNativeMappingState* Native = NativeMappings.Find(InputMapping))
	{
		if (Change.Priority.IsSet())
		{
			Native->Priority = Change.Priority.GetValue();
		}
		if (Native->Registrations != INDEX_NONE)
		{
			Native->Registrations += Change.Registrations;
			if (Native->Registrations <= 0)
			{
				NativeMappings.Remove(InputMapping);
			}
		}
	}
	else if (Change.Priority.IsSet() && Change.Registrations > 0)
	{
		// Native code held none, and its add applied the context while Verse's change had it unapplied.
		NativeMappings.Add(InputMapping, { Change.Priority.GetValue(), Change.Registrations });
	}
}

void FVerseInputClientMappingState::ObserveInputSubsystem(UEnhancedInputLocalPlayerSubsystem& Subsystem)
{
	UEnhancedPlayerInput* SubsystemPlayerInput = Subsystem.GetPlayerInput();
	if (InputSubsystem.Get() != &Subsystem || PlayerInput.Get() != SubsystemPlayerInput)
	{
		// What Verse applied, and what native code applies, was in the previous local player's subsystem or controller's
		// PlayerInput. A new PlayerInput starts with nothing applied, so an IMC applied there is not Verse's.
		StopObservingInputSubsystem();
		AppliedMappings.Reset();
		NativeMappings.Reset();
		DeferredNativeChanges.Reset();
		InputSubsystem = &Subsystem;
		PlayerInput = SubsystemPlayerInput;
	}
	Subsystem.OnMappingContextAdded.AddUniqueDynamic(&Component, &UVerseReplicatedInputDataComponent::Client_OnSubsystemMappingContextAdded);
	Subsystem.OnMappingContextRemoved.AddUniqueDynamic(&Component, &UVerseReplicatedInputDataComponent::Client_OnSubsystemMappingContextRemoved);
}

void FVerseInputClientMappingState::StopObservingInputSubsystem()
{
	if (UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get())
	{
		Subsystem->OnMappingContextAdded.RemoveAll(&Component);
		Subsystem->OnMappingContextRemoved.RemoveAll(&Component);
	}
}

UVerseReplicatedInputDataComponent* FVerseInputClientMappingState::FindOtherVerseHolder(const UInputMappingContext* InputMapping) const
{
	// The components of one player share its local player's subsystem, and each knows only its own Verse code's holds.
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = Component.GetLocalInputSubsystem();
	TArray<UVerseReplicatedInputDataComponent*> PlayerComponents;
	UVerseReplicatedInputDataComponent::GetComponentsForController(Component.GetOwningPlayerController(), PlayerComponents);
	for (UVerseReplicatedInputDataComponent* Other : PlayerComponents)
	{
		if (Other != &Component && Subsystem && Other->ClientMappingState->InputSubsystem.Get() == Subsystem && Other->ClientMappingState->AppliedMappings.Contains(InputMapping))
		{
			return Other;
		}
	}
	return nullptr;
}

int32 FVerseInputClientMappingState::GetUnstackedPriority(const UInputMappingContext* InputMapping) const
{
	// Another component's Verse hold is applied over this one's, as this component's AddInputMapping kept the priority
	// that hold applied it at; native code's priority comes next, as for AddInputMapping.
	if (const UVerseReplicatedInputDataComponent* OtherHolder = FindOtherVerseHolder(InputMapping))
	{
		if (const int32* OtherStackPriority = OtherHolder->ClientMappingStackPriorities.Find(InputMapping))
		{
			return *OtherStackPriority;
		}
		if (const int32* OtherUnstackedPriority = OtherHolder->ClientMappingState->UnstackedPriorities.Find(InputMapping))
		{
			return *OtherUnstackedPriority;
		}
		if (const FNativeMappingState* OtherNative = OtherHolder->ClientMappingState->NativeMappings.Find(InputMapping))
		{
			return OtherNative->Priority;
		}
	}
	if (const FNativeMappingState* Native = NativeMappings.Find(InputMapping))
	{
		return Native->Priority;
	}
	if (const int32* UnstackedPriority = UnstackedPriorities.Find(InputMapping))
	{
		return *UnstackedPriority;
	}
	return VerseInputCVars::CVar_InputMappingDefaultPriority.GetValueOnAnyThread();
}

int32 FVerseInputClientMappingState::CountOtherVerseHolders(const UInputMappingContext* InputMapping) const
{
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = Component.GetLocalInputSubsystem();
	TArray<UVerseReplicatedInputDataComponent*> PlayerComponents;
	UVerseReplicatedInputDataComponent::GetComponentsForController(Component.GetOwningPlayerController(), PlayerComponents);
	int32 Count = 0;
	for (const UVerseReplicatedInputDataComponent* Other : PlayerComponents)
	{
		if (Other != &Component && Subsystem && Other->ClientMappingState->InputSubsystem.Get() == Subsystem && Other->ClientMappingState->AppliedMappings.Contains(InputMapping))
		{
			++Count;
		}
	}
	return Count;
}

bool FVerseInputClientMappingState::IsOtherComponentChanging(const UInputMappingContext* MappingContext) const
{
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = Component.GetLocalInputSubsystem();
	TArray<UVerseReplicatedInputDataComponent*> PlayerComponents;
	UVerseReplicatedInputDataComponent::GetComponentsForController(Component.GetOwningPlayerController(), PlayerComponents);
	for (const UVerseReplicatedInputDataComponent* Other : PlayerComponents)
	{
		if (Other != &Component && Subsystem && Other->ClientMappingState->InputSubsystem.Get() == Subsystem && Other->ClientMappingState->FindChangingMapping(MappingContext))
		{
			return true;
		}
	}
	return false;
}

void FVerseInputClientMappingState::OnChangingMappingBroadcast(FChangingMapping& Changing, bool bAdded, bool bNativeCall)
{
	if (bNativeCall)
	{
		RecordNativeChange(Changing.Mapping, bAdded, Changing.VersePriority, Changing.TakenOutRegistrations, Changing.bUnapplied);
	}
	// Whoever made the call, the next native removal is one that found nothing to remove if the context is unapplied now.
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
	Changing.bUnapplied = !Subsystem || !Subsystem->HasMappingContext(Changing.Mapping);
}

void FVerseInputClientMappingState::OnSubsystemMappingContextAdded(const UInputMappingContext* MappingContext)
{
	if (!MappingContext)
	{
		return;
	}
	// Every IMC add and removal is broadcast, so the ones Verse neither holds nor is changing return before the scan of the
	// player's components. Verse's own calls are made inside a change.
	FChangingMapping* Changing = FindChangingMapping(MappingContext);
	if (!Changing && !AppliedMappings.Contains(MappingContext))
	{
		return;
	}
	// Only native code's calls on a context Verse holds; another component's Verse calls are not native code's.
	const bool bNativeCall = !IsVerseBroadcast(MappingContext, /*bAdded*/ true) && !IsOtherComponentChanging(MappingContext);
	if (Changing)
	{
		OnChangingMappingBroadcast(*Changing, /*bAdded*/ true, bNativeCall);
		return;
	}
	if (!bNativeCall)
	{
		return;
	}

	// An untracked add replaces the priority in place. Enhanced Input keeps the priority of a counted context that is
	// added again, so a counted add only adds a registration.
	if (MappingContext->GetRegistrationTrackingMode() == EMappingContextRegistrationTrackingMode::Untracked)
	{
		const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
		int32 Priority = INDEX_NONE;
		if (Subsystem && Subsystem->HasMappingContext(MappingContext, Priority))
		{
			NativeMappings.FindOrAdd(MappingContext).Priority = Priority;
		}
	}
	else if (FNativeMappingState* Native = NativeMappings.Find(MappingContext); Native && Native->Registrations != INDEX_NONE)
	{
		++Native->Registrations;
	}
}

void FVerseInputClientMappingState::OnSubsystemMappingContextRemoved(const UInputMappingContext* MappingContext)
{
	if (!MappingContext)
	{
		return;
	}
	// As for an add: native priorities are kept only for the IMCs Verse applied.
	FChangingMapping* Changing = FindChangingMapping(MappingContext);
	if (!Changing && !AppliedMappings.Contains(MappingContext))
	{
		return;
	}
	const bool bNativeCall = !IsVerseBroadcast(MappingContext, /*bAdded*/ false) && !IsOtherComponentChanging(MappingContext);
	if (Changing)
	{
		OnChangingMappingBroadcast(*Changing, /*bAdded*/ false, bNativeCall);
		return;
	}
	if (!bNativeCall)
	{
		return;
	}
	FNativeMappingState* Native = NativeMappings.Find(MappingContext);
	if (!Native)
	{
		return;
	}

	// Any removal unapplies an untracked context. A counted one stays applied for Verse's own registration, so native code
	// holds none once its count runs out; until a move counts them, its registrations are not known.
	const UEnhancedInputLocalPlayerSubsystem* Subsystem = InputSubsystem.Get();
	if (!Subsystem || !Subsystem->HasMappingContext(MappingContext) || (Native->Registrations != INDEX_NONE && --Native->Registrations <= 0))
	{
		NativeMappings.Remove(MappingContext);
	}
}

void UVerseReplicatedInputDataComponent::Client_OnSubsystemMappingContextAdded(const UInputMappingContext* MappingContext)
{
	ClientMappingState->OnSubsystemMappingContextAdded(MappingContext);
}

void UVerseReplicatedInputDataComponent::Client_OnSubsystemMappingContextRemoved(const UInputMappingContext* MappingContext)
{
	ClientMappingState->OnSubsystemMappingContextRemoved(MappingContext);
}

void UVerseReplicatedInputDataComponent::RemoveMappingContextFromVerse_Implementation(UInputMappingContext* InputMapping)
{
	// A released IMC was removed when it was released.
	if (!InputMapping || ClientMappingState->ReleasedMappings.Contains(FObjectKey(InputMapping)))
	{
		return;
	}

	ClientOnInputMappingRemoved(InputMapping);
}

void UVerseReplicatedInputDataComponent::ClientOnInputMappingRemoved(const UInputMappingContext* InputMapping)
{
	if (!InputMapping)
	{
		return;
	}

	// Keep track of which mappings have been removed via Verse
	const bool bVerseHeld = InputMappings.Remove(InputMapping) > 0;

	FVerseInputClientMappingState& State = *ClientMappingState;

	if (State.FindChangingMapping(InputMapping))
	{
		// A listener released it while Verse changes it in Enhanced Input; that change releases it when it ends.
		return;
	}

	const bool bHadStackPriority = ClientMappingStackPriorities.Remove(InputMapping) > 0;
	State.UnstackedPriorities.Remove(InputMapping);
	State.DeferredRepositions.Remove(InputMapping);
	FVerseInputClientMappingState::FNativeMappingState Native;
	const bool bNativeApplied = State.NativeMappings.RemoveAndCopyValue(InputMapping, Native);
	const bool bVerseApplied = State.AppliedMappings.Remove(InputMapping) > 0;

	IEnhancedInputSubsystemInterface* Subsystem = GetLocalInputSubsystem();
	if (!Subsystem)
	{
		return;
	}

	// Not applied when native code removed an untracked context Verse held: removing it again would broadcast a Removed
	// that no Added matches.
	int32 Priority = INDEX_NONE;
	if (Subsystem->HasMappingContext(InputMapping, Priority))
	{
		if (!bHadStackPriority)
		{
			RemovedInputMappingPriorities.Add(InputMapping, Priority);
		}

		FVerseInputClientMappingState::FChangingMappingScope ChangingScope(State, InputMapping, Priority);

		// Another component's Verse code or native code still applies it, so it goes back to their priority. An untracked
		// context's one registration is theirs too, so it is moved, not removed. RemoveInputMapping still turns off a
		// mapping no Verse code holds, such as one the game applies by default.
		UVerseReplicatedInputDataComponent* OtherHolder = State.FindOtherVerseHolder(InputMapping);
		const bool bCounted = InputMapping->GetRegistrationTrackingMode() == EMappingContextRegistrationTrackingMode::CountRegistrations;
		const bool bUnheld = !bVerseHeld && !bVerseApplied && !OtherHolder;
		if ((bVerseApplied && (bCounted || (!bNativeApplied && !OtherHolder))) || bUnheld)
		{
			State.RemoveVerseMappingContext(*Subsystem, InputMapping);
		}
		if (OtherHolder)
		{
			// The other component returns it to native code's priority once it releases it.
			if (bNativeApplied && !OtherHolder->ClientMappingState->NativeMappings.Contains(InputMapping))
			{
				OtherHolder->ClientMappingState->NativeMappings.Add(InputMapping, Native);
			}
			State.MoveMappingContext(*Subsystem, InputMapping, State.GetUnstackedPriority(InputMapping));
		}
		else if (bNativeApplied)
		{
			State.MoveMappingContext(*Subsystem, InputMapping, Native.Priority);

			// A listener's native add that set the priority during the release, or its removal of an untracked context, is
			// native code's latest call, which the move undid.
			const FVerseInputClientMappingState::FNativeMappingChange* NativeChange = State.DeferredNativeChanges.Find(InputMapping);
			if (NativeChange && NativeChange->Priority.IsSet())
			{
				State.MoveMappingContext(*Subsystem, InputMapping, NativeChange->Priority.GetValue());
			}
			else if (!bCounted && NativeChange && NativeChange->bRemoved)
			{
				State.RemoveVerseMappingContext(*Subsystem, InputMapping);
			}
		}
	}
	const bool bHeldBeforeBroadcast = InputMappings.Contains(InputMapping);
	const bool bAppliedBeforeBroadcast = State.AppliedMappings.Contains(InputMapping);
	OnVerseMappingContextRemoved.Broadcast(InputMapping);
	// A listener's add or removal from here on was applied at once, and already applied what came before it.
	if (InputMappings.Contains(InputMapping) == bHeldBeforeBroadcast && State.AppliedMappings.Contains(InputMapping) == bAppliedBeforeBroadcast)
	{
		State.ApplyListenerChanges(InputMapping, /*bVerseHeldBefore*/ false);
	}
}

UVerseInputEventsBase* UVerseReplicatedInputDataComponent::FindCurrentInputEvents(const UInputAction* InputAction)
{
	const TObjectPtr<UObject>* InputEventsPtr = InputAction ? InputEventMap.Find(InputAction) : nullptr;
	return InputEventsPtr ? Cast<UVerseInputEventsBase>(InputEventsPtr->Get()) : nullptr;
}

void UVerseReplicatedInputDataComponent::Server_UpdateCurrentInputEvents()
{
	TArray<FVerseCurrentInputEvents> Current;
	Current.Reserve(InputEventMap.Num());
	for (const TPair<TObjectPtr<const UInputAction>, TObjectPtr<UObject>>& Pair : InputEventMap)
	{
		const UVerseInputEventsBase* Events = Cast<UVerseInputEventsBase>(Pair.Value.Get());
		if (Pair.Key && Events && Events->GetSerial() != 0)
		{
			FVerseCurrentInputEvents& Entry = Current.AddDefaulted_GetRef();
			Entry.Action = FSoftObjectPath(Pair.Key.Get());
			Entry.Serial = Events->GetSerial();
		}
	}

	// The map has no order of its own, and a list that did not change must compare equal.
	Current.Sort([](const FVerseCurrentInputEvents& Left, const FVerseCurrentInputEvents& Right)
	{
		return Left.Serial < Right.Serial;
	});
	if (Current == CurrentInputEvents)
	{
		return;
	}

	CurrentInputEvents = MoveTemp(Current);
	MARK_PROPERTY_DIRTY_FROM_NAME(UVerseReplicatedInputDataComponent, CurrentInputEvents, this);

	// The owning actor can update rarely, and until the list arrives a client raises input through the previous input_events.
	if (AActor* Owner = GetOwner())
	{
		Owner->ForceNetUpdate();
	}
}

void UVerseReplicatedInputDataComponent::OnRep_CurrentInputEvents()
{
	ClientInputEventsSerialByAction.Reset();
}

uint32 UVerseReplicatedInputDataComponent::FindCurrentInputEventsSerial(const UInputAction* InputAction)
{
	if (!InputAction)
	{
		return 0;
	}

	if (const uint32* CachedSerial = ClientInputEventsSerialByAction.Find(InputAction))
	{
		return *CachedSerial;
	}

	const FSoftObjectPath ActionPath(InputAction);
	uint32 Serial = 0;
	if (ActionPath.IsValid())
	{
		for (const FVerseCurrentInputEvents& Current : CurrentInputEvents)
		{
			if (Current.Action == ActionPath)
			{
				Serial = Current.Serial;
				break;
			}
		}
	}
	ClientInputEventsSerialByAction.Add(InputAction, Serial);
	return Serial;
}

namespace VerseInputReplicatedDataComponent_Internal
{
	/** Rounds what every trigger and listener of a Verse-bound action reads on the owning client (VerseInput.QuantizeInput). A Boolean's value
	 *  is left as evaluated: its Verse value is X > 0.5, and Cadence's levels read the raw value. */
	FCadenceInputActionProcessor MakeQuantizeProcessor(const UInputAction& Action)
	{
		FCadenceInputActionProcessor Processor;
		if (Action.ValueType != EInputActionValueType::Boolean)
		{
			Processor.ProcessValue = [](const UInputAction&, const FInputActionValue& Value)
			{
				return FInputActionValue(Value.GetValueType(), UCadenceInputReplicationComponent::QuantizeInputValue(Value.Get<FVector>()));
			};
		}
		Processor.ProcessElapsedTime = [](const UInputAction&, float ElapsedTime)
		{
			return UCadenceInputReplicationComponent::QuantizeHoldTime(ElapsedTime);
		};
		return Processor;
	}
}

UCadencePlayerInput* UVerseReplicatedInputDataComponent::GetLocalCadencePlayerInput() const
{
	const APlayerController* PC = LocalInputController.Get();
	return PC ? Cast<UCadencePlayerInput>(PC->PlayerInput) : nullptr;
}

void UVerseReplicatedInputDataComponent::Client_ClearActionProcessorIfUnbound(UCadencePlayerInput& PlayerInput, const UInputAction* Action) const
{
	TArray<UVerseReplicatedInputDataComponent*> PlayerComponents;
	GetComponentsForController(LocalInputController.Get(), PlayerComponents);
	for (const UVerseReplicatedInputDataComponent* Other : PlayerComponents)
	{
		if (Other != this && Other->ClientInputActionBindingHandles.Contains(Action) && Other->GetLocalCadencePlayerInput() == &PlayerInput)
		{
			return;
		}
	}
	PlayerInput.ClearActionProcessor(Action);
}

void UVerseReplicatedInputDataComponent::Client_HandleInputEvent(const FInputActionInstance& Instance)
{
	const FVector InputValue = Instance.GetValue().ConvertToType(EInputActionValueType::Axis3D).Get<FVector>();

	// Signal any local Verse subscribers immediately, before the server RPC round-trip. input_events
	// carries <predicts>, so its events are dispatched here on the client too, through the client's copy
	// of the server's current input_events. InputMappingActionTriggered no-ops for any action the
	// client has no usable copy for.
	InputMappingActionTriggered(
		Instance.GetSourceAction(),
		InputValue,
		Instance.GetTriggerEvent(),
		Instance.GetElapsedTime());

	/** A resimulated frame re-executes input the server already has: it is signalled again, never sent or recorded again. */
	if (UE::WorldTickDriver::IsResimulatingFrame(GetWorld()))
	{
		return;
	}

	ClientInputExecuted.Broadcast(*this, Instance.GetSourceAction(), InputValue, Instance.GetTriggerEvent(), Instance.GetElapsedTime());

	// Buffer the event for the server RPC.
	ClientAddAggregatedInput(
		Instance.GetSourceAction(),
		InputValue,
		Instance.GetTriggerEvent(),
		Instance.GetElapsedTime());
}

void UVerseReplicatedInputDataComponent::Client_SignalExternallyDeliveredInput(const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime)
{
	/** Client only: on the server every input arrives through the RPC or the owner's own input stack. */
	const AActor* MyOwner = GetOwner();
	if (MyOwner == nullptr || !ensure(!MyOwner->HasAuthority()))
	{
		return;
	}

	InputMappingActionTriggered(InputAction, InputValue, TriggerEvent, ElapsedTime);
}

void UVerseReplicatedInputDataComponent::InputMappingActionTriggered(const UInputAction* InputAction, const FVector InputValue, ETriggerEvent TriggerEvent, float ElapsedTime)
{
	AActor* MyOwner = GetOwner();
	if (!MyOwner)
	{
		return;
	}

	// A release the owner reports only for the other clients' copies: nothing on the server listens to it.
	if (MyOwner->HasAuthority())
	{
		const ETriggerEvent* ForwardOnlyEvents = ServerForwardOnlyEvents.Find(InputAction);
		if (ForwardOnlyEvents && EnumHasAnyFlags(*ForwardOnlyEvents, TriggerEvent))
		{
			Server_QueueSimulatedProxyInput(InputAction, InputValue, TriggerEvent, ElapsedTime);
			return;
		}
	}

	verse::player* Player = ResolveVersePlayer();

	/** Whatever delivered the input, the RPC, the frame raise or the host's own input stack, the server applies it here. */
	if (MyOwner->HasAuthority())
	{
		ServerInputRaised.Broadcast(*this, InputAction, InputValue, TriggerEvent, ElapsedTime);
	}

	// Scene Graph subscribers see the event first; a consumed event never reaches the input_events
	// delegates. Server-only; the client-local predicts path is untouched.
	if (Player && MyOwner->HasAuthority())
	{
		if (DispatchSceneGraphInputEvent(Player, InputAction, InputValue, TriggerEvent, ElapsedTime))
		{
			return;
		}
	}

	// Whatever reaches the server's input_events for the player, the clients that do not control the player raise too.
	if (MyOwner->HasAuthority())
	{
		Server_QueueSimulatedProxyInput(InputAction, InputValue, TriggerEvent, ElapsedTime);
	}

	UVerseInputEventsBase* RegularEvents = FindCurrentInputEvents(InputAction);

	// The input_events listenable type is `tuple(player, t)` — non-null player required. On
	// NM_Client the verse::player entity may not be resolved yet; in that case we skip dispatch
	// rather than tripping the TNonNullPtr<verse::player> check, and the client falls back to the
	// server round-trip for this event.
	if (RegularEvents && Player)
	{
		switch (TriggerEvent)
		{
		case ETriggerEvent::Triggered:
			if (verse::subscribable_event_intrnl* Event = RegularEvents->GetActivationTriggeredEvent())
			{
				FVerseValue Result = MakeVerseValueForInput(Player, InputAction, InputValue);
				Event->Signal(Result);
			}
			break;

		case ETriggerEvent::Canceled:
			if (verse::subscribable_event_intrnl* Event = RegularEvents->GetActivationCanceledEvent())
			{
				FVerseValue Result = MakeVerseValueForInput(Player, InputAction, InputValue, ElapsedTime);
				Event->Signal(FVerseValue(Result));
			}
			break;

		case ETriggerEvent::Started:
			if (verse::subscribable_event_intrnl* Event = RegularEvents->GetDetectionBeginEvent())
			{
				FVerseValue Result = MakeVerseValueForInput(Player, InputAction, InputValue);
				Event->Signal(FVerseValue(Result));
			}
			break;

		case ETriggerEvent::Ongoing:
			if (verse::subscribable_event_intrnl* Event = RegularEvents->GetDetectionOngoingEvent())
			{
				FVerseValue Result = MakeVerseValueForInput(Player, InputAction, InputValue, ElapsedTime);
				Event->Signal(FVerseValue(Result));
			}
			break;

		case ETriggerEvent::Completed:
			if (verse::subscribable_event_intrnl* Event = RegularEvents->GetDetectionEndEvent())
			{
				verse::tuple<TNonNullPtr<verse::player>, double> Result(Player, ElapsedTime);
				Event->Signal(FVerseValue(Result));
			}
			break;

		default:
			break;
		}
	}
}

FVerseValue UVerseReplicatedInputDataComponent::MakeVerseValueForInput(verse::player* Player, const UInputAction* InputAction, const FVector& InputValue, const float ElapsedTime) const
{
	switch (InputAction->ValueType)
	{
	case EInputActionValueType::Boolean:
		if (ElapsedTime >= 0.0f)
		{
			verse::tuple<TNonNullPtr<verse::player>, bool, double> Result(Player, InputValue.X > 0.5f, ElapsedTime);
			return FVerseValue(Result);
		}
		else
		{
			verse::tuple<TNonNullPtr<verse::player>, bool> Result(Player, InputValue.X > 0.5f);
			return FVerseValue(Result);
		}

	case EInputActionValueType::Axis1D:
		if (ElapsedTime >= 0.0f)
		{
			verse::tuple<TNonNullPtr<verse::player>, double, double> Result(Player, InputValue.X, ElapsedTime);
			return FVerseValue(Result);
		}
		else
		{
			verse::tuple<TNonNullPtr<verse::player>, double> Result(Player, InputValue.X);
			return FVerseValue(Result);
		}

	// TODO: The spatial math API for Vector2 is still WIP, so just shove any vector2 values into the approved vector3 one for now
	//case EInputActionValueType::Axis2D:
		// if (ElapsedTime >= 0.0f)
		// {
		// 	verse::tuple<TNonNullPtr<verse::player>, verse::vector2, double> Result(Player, verse::SpatialMath::CreateVector2(InputValue.X, InputValue.Y), ElapsedTime);
		// 	return FVerseValue(Result);
		// }
		// else
		// {
		// 	verse::tuple<TNonNullPtr<verse::player>, verse::vector2> Result(Player, verse::SpatialMath::CreateVector2(InputValue.X, InputValue.Y));
		// 	return FVerseValue(Result);
		// }

	case EInputActionValueType::Axis2D:
	case EInputActionValueType::Axis3D:
		if (ElapsedTime >= 0.0f)
		{
			verse::tuple<TNonNullPtr<verse::player>, FVVector3, double> Result(Player, VerseSpatialMath::FromScalarFVector(InputValue), ElapsedTime);
			return FVerseValue(Result);
		}
		else
		{
			verse::tuple<TNonNullPtr<verse::player>, FVVector3> Result(Player, VerseSpatialMath::FromScalarFVector(InputValue));
			return FVerseValue(Result);
		}

	default:
		ensureMsgf(false, TEXT("Unknown InputAction type: %d"), EnumToUnderlyingType(InputAction->ValueType));
		return FVerseValue{FVerseValue::EConstruct::UninitializedValue};
	}
}

void UVerseReplicatedInputDataComponent::Server_HandleInputActionEventBindingChange(const UInputAction* ActionWithNewEvents)
{
	ActionsPendingBindingUpdate.Add(ActionWithNewEvents);
}

void UVerseReplicatedInputDataComponent::Server_ProcessPendingInputActionBindingChanges()
{
	const int32 PreviousBindingReplicationKey = InputActionBindingData.ArrayReplicationKey;
	ON_SCOPE_EXIT
	{
		// The owning actor can update rarely (an engine PlayerState updates once a second), and the client cannot receive
		// input for an action until its binding arrives.
		if (InputActionBindingData.ArrayReplicationKey != PreviousBindingReplicationKey)
		{
			GetOwner()->ForceNetUpdate();
		}
	};

	
	// We need to re-evaluate every input action with a binding because the verse code may have
	// CANCELLED the listening because the events return a subscribable event handler.
	TSet<TObjectPtr<const UInputAction>> ActionsToEvaluate;
	ActionsToEvaluate.Reserve(InputEventMap.Num());

	for (const TPair<TObjectPtr<const UInputAction>, TObjectPtr<UObject>>& Pair : InputEventMap)
	{
		ActionsToEvaluate.Add(Pair.Key);
	}

	// Get which events are subscribed to for each of these input actions, and replicate that data
	// so that we can bind to those events on the client.
	// Defensive: also pick up any action with a stale replicated entry but no live events
	// container (e.g. if the events object was GC'd and pruned from the maps). Without this,
	// the entry would never get cleared.
	for (const FVerseReplicatedInputBindingData& Binding : InputActionBindingData.GetBindings())
	{
		if (Binding.BoundAction)
		{
			ActionsToEvaluate.Add(Binding.BoundAction);
		}
	}

	// Scene Graph subscribers observe the full input lifecycle rather than one input_events
	// container, so every action of every active mapping is bound for all five trigger events.
	const bool bHasSceneGraphSubscribers = HasAnySceneGraphInputSubscribers();
	TSet<TObjectPtr<const UInputAction>> ActiveMappingActions;
	if (bHasSceneGraphSubscribers)
	{
		for (const TPair<TObjectPtr<const UInputMappingContext>, int32>& ActiveMapping : ServerActiveMappings)
		{
			const UInputMappingContext* IMC = ActiveMapping.Key;
			if (!IMC)
			{
				continue;
			}

			for (const FEnhancedActionKeyMapping& Mapping : IMC->GetMappings())
			{
				if (const UInputAction* Action = Mapping.Action)
				{
					ActiveMappingActions.Add(Action);
					ActionsToEvaluate.Add(Action);
				}
			}
		}
	}

	const bool bForwardReleases = Server_ShouldForwardToSimulatedProxies();
	ServerForwardOnlyEvents.Reset();

	for (const UInputAction* Action : ActionsToEvaluate)
	{
		if (!Action)
		{
			continue;
		}

		ETriggerEvent SubscribedEvents = ETriggerEvent::None;

		if (const TObjectPtr<UObject>* EventData = InputEventMap.Find(Action))
		{
			if (const UVerseInputEventsBase* InputEvents = Cast<UVerseInputEventsBase>(*EventData))
			{
				SubscribedEvents |= InputEvents->GetTriggerEventMask();
			}
		}

		// Scene Graph subscribers need the full lifecycle for any action in an active mapping.
		if (bHasSceneGraphSubscribers && ActiveMappingActions.Contains(Action))
		{
			SubscribedEvents |= (ETriggerEvent::Started | ETriggerEvent::Ongoing | ETriggerEvent::Triggered | ETriggerEvent::Canceled | ETriggerEvent::Completed);
		}

		// Nothing listens to this action any more, so its replicated binding goes and the client unbinds it.
		if (SubscribedEvents == ETriggerEvent::None)
		{
			InputActionBindingData.SetTriggerEventsForAction(Action, ETriggerEvent::None);

			// The unbound owner can no longer report the release of an input it holds, so the server ends it on the other
			// clients, as a reset does.
			if (bForwardReleases)
			{
				FServerForwardedInput* Forwarded = ServerForwardedInputs.Find(Action);
				if (Forwarded && Forwarded->bHeld && Forwarded->TriggerEvent != ETriggerEvent::Completed && Forwarded->TriggerEvent != ETriggerEvent::Canceled)
				{
					const UWorld* World = GetWorld();
					Server_ForwardRelease(Action, *Forwarded, World ? World->GetTimeSeconds() : 0.0);
					UpdateTickInterval();
				}
			}
			continue;
		}

		// The other clients' copies only learn that a held input ended from a forwarded release; without one they keep
		// raising it until verse.input.simproxy.ReleaseSeconds. So while forwarding is on, the owner reports the release of
		// every action Verse listens to, even when nothing subscribes to it; the server only forwards those.
		if (bForwardReleases)
		{
			const ETriggerEvent ForwardOnlyEvents = (ETriggerEvent::Canceled | ETriggerEvent::Completed) & ~SubscribedEvents;
			if (ForwardOnlyEvents != ETriggerEvent::None)
			{
				ServerForwardOnlyEvents.Add(Action, ForwardOnlyEvents);
				SubscribedEvents |= ForwardOnlyEvents;
			}
		}

		// This will handle marking the array values as dirty
		InputActionBindingData.SetTriggerEventsForAction(Action, SubscribedEvents);
	}

	// The client reconciles its native bindings with InputActionBindingData when the array replicates.
	ActionsPendingBindingUpdate.Empty();
}

void UVerseReplicatedInputDataComponent::ReconcileInputBindings()
{
	// Desired bindings reach a client by replication; nothing binds native input with authority.
	const AActor* Owner = GetOwner();
	if (!InputComponent || !Owner || Owner->HasAuthority())
	{
		return;
	}

	TSet<const UInputAction*> ActionsToRemove;
	ActionsToRemove.Reserve(ClientInputActionBindingHandles.Num());
	for (const TPair<TObjectPtr<const UInputAction>, FVerseInputBoundInputActionData>& Binding : ClientInputActionBindingHandles)
	{
		ActionsToRemove.Add(Binding.Key.Get());
	}

	bool bChanged = false;
	for (const FVerseReplicatedInputBindingData& Binding : InputActionBindingData.GetBindings())
	{
		if (const UInputAction* Action = Binding.BoundAction.Get())
		{
			ActionsToRemove.Remove(Action);
			bChanged |= Client_HandleInputActionBindingChange(Action, static_cast<ETriggerEvent>(Binding.BoundEventTypesInt));
		}
	}
	for (const UInputAction* Action : ActionsToRemove)
	{
		bChanged |= Client_HandleInputActionBindingChange(Action, ETriggerEvent::None);
	}

	if (bChanged)
	{
		OnVerseInputActionsBoundInVerseChanged.Broadcast();
	}
}

TArray<UInputAction*> UVerseReplicatedInputDataComponent::Client_GetInputActionsBoundInVerse() const
{
	TArray<TObjectPtr<const UInputAction>> OutArray;
	ClientInputActionBindingHandles.GetKeys(OutArray);

	return TArray<UInputAction*> { OutArray };
}

bool UVerseReplicatedInputDataComponent::Client_HandleInputActionBindingChange(const UInputAction* Action, const ETriggerEvent UpdatedEvents)
{
	// Without an input component the owning controller is not known yet; InitializeInputComponent applies the bindings.
	if (!Action || !InputComponent)
	{
		return false;
	}

	const bool bWasBound = ClientInputActionBindingHandles.Contains(Action);
	FVerseInputBoundInputActionData& BindingData = ClientInputActionBindingHandles.FindOrAdd(Action);
	bool bChanged = false;

	for (int32 TriggerIndex = 0; TriggerIndex < 5; ++TriggerIndex)
	{
		ensure(BindingData.BoundHandles.IsValidIndex(TriggerIndex));

		const ETriggerEvent CurrentTrigger = static_cast<ETriggerEvent>(1 << TriggerIndex);
		
		// Sanity check to ensure that the cast to event trigger works, and also to catch 
		ensure(
			CurrentTrigger == ETriggerEvent::Triggered ||
			CurrentTrigger == ETriggerEvent::Started ||
			CurrentTrigger == ETriggerEvent::Ongoing ||
			CurrentTrigger == ETriggerEvent::Canceled ||
			CurrentTrigger == ETriggerEvent::Completed);

		uint32& Handle = BindingData.BoundHandles[TriggerIndex];
		const bool bShouldBind = EnumHasAllFlags(UpdatedEvents, CurrentTrigger);
		if (bShouldBind == (Handle != 0))
		{
			continue;
		}

		if (bShouldBind)
		{
			Handle = InputComponent->BindAction(Action, CurrentTrigger, this,
				&UVerseReplicatedInputDataComponent::Client_HandleInputEvent).GetHandle();
		}
		else
		{
			InputComponent->RemoveBindingByHandle(Handle);
			Handle = 0;
		}
		bChanged = true;
	}

	UE_LOGF(LogVerseInput, Verbose, "[%ls] Bound %ls to Verse for trigger events %d", *GetNameSafe(GetOwner()), *GetNameSafe(Action), static_cast<int32>(UpdatedEvents));

	// If there are no longer any events bound to this input action, we can remove any of them from our map entirely
	if (UpdatedEvents == ETriggerEvent::None)
	{
		// All the values in the BoundHandles array should have been unbound in the loop above 		
		ensureMsgf(Algo::Accumulate(BindingData.BoundHandles, 0u) == 0u, TEXT("Not all bound handles have been removed!"));
		
		ClientInputActionBindingHandles.Remove(Action);
		if (UCadencePlayerInput* PlayerInput = GetLocalCadencePlayerInput())
		{
			Client_ClearActionProcessorIfUnbound(*PlayerInput, Action);
		}
	}
	else if (!bWasBound)
	{
		if (UCadencePlayerInput* PlayerInput = GetLocalCadencePlayerInput())
		{
			PlayerInput->SetActionProcessor(Action, VerseInputReplicatedDataComponent_Internal::MakeQuantizeProcessor(*Action));
		}
	}

	return bChanged;
}

void UVerseReplicatedInputDataComponent::Client_OnInputTypeChanged(const ECommonInputType NewInputType)
{
	if (NewInputType == ECommonInputType::Count)
	{
		return;
	}

	Einput_method VerseInputMethod;
	switch (NewInputType)
	{
		case ECommonInputType::Gamepad:
			VerseInputMethod = Einput_method::Gamepad;
			break;
		case ECommonInputType::Touch:
			VerseInputMethod = Einput_method::Touch;
			break;
		case ECommonInputType::MouseAndKeyboard:
			VerseInputMethod = Einput_method::KeyboardAndMouse;
			break;
		default:
			UE_LOGF(LogVerseInput, Error, "Client_OnInputTypeChanged - Unhandled ECommonInputType value %d", static_cast<int32>(NewInputType));
			VerseInputMethod = Einput_method::KeyboardAndMouse;
			break;
	}

	ServerSetPreferredInputMethod(static_cast<uint8>(VerseInputMethod));

	// A newly connected keyboard or mouse raises no connection event, but using it changes the input method.
	bAvailableInputDevicesDirty = true;
}

bool UVerseReplicatedInputDataComponent::ServerSetPreferredInputMethod_Validate(uint8 NewMethod)
{
	switch (static_cast<Einput_method>(NewMethod))
	{
		case Einput_method::KeyboardAndMouse:
		case Einput_method::Gamepad:
		case Einput_method::Touch:
			return true;
		default:
			return false;
	}
}

void UVerseReplicatedInputDataComponent::ServerSetPreferredInputMethod_Implementation(uint8 NewMethod)
{
	Server_OnPreferredInputMethodReceived(NewMethod);
}

void UVerseReplicatedInputDataComponent::Client_RefreshAvailableInputDevices()
{
	if (!HasInputLocallyAvailable())
	{
		return;
	}

	FVerseAvailableInputDevices Devices;

	// Report from the platform
	if (VerseInputCVars::CVar_AvailableInputDevicesFromPlatform.GetValueOnGameThread())
	{
		if (const UCommonInputPlatformSettings* PlatformSettings = UCommonInputPlatformSettings::Get())
		{  	
			Devices.Touch = PlatformSettings->SupportsInputType(ECommonInputType::Touch);
#if PLATFORM_DESKTOP
			// Desktop platforms report touch support so a touchscreen laptop can drive the UI, but touch
			// only counts as a way to play on mobile.
			Devices.Touch = Devices.Touch && VerseInputReplicatedDataComponent_Internal::IsSimulatingMobileTouch(GetWorld());
#endif

			const bool bSupportsKeyboardAndMouse = PlatformSettings->SupportsInputType(ECommonInputType::MouseAndKeyboard);
#if PLATFORM_DESKTOP
			// Desktop presence checks over-report (built-in keyboards and touchpads, devices that expose a keyboard or
			// mouse interface, virtual devices) or aren't implemented (Mac; Linux keyboard), so the capability stands.
			Devices.Keyboard = bSupportsKeyboardAndMouse;
			Devices.Mouse = bSupportsKeyboardAndMouse;
#else
			// Report presence, gated on capability
			const bool bUsePresence = VerseInputCVars::CVar_AvailableKeyboardMouseFromPresence.GetValueOnGameThread();
			Devices.Keyboard = bSupportsKeyboardAndMouse && (!bUsePresence || VerseInputReplicatedDataComponent_Internal::IsKeyboardAttached());
			Devices.Mouse = bSupportsKeyboardAndMouse && (!bUsePresence || VerseInputReplicatedDataComponent_Internal::IsMouseAttached());
#endif
		}

		// Gamepads genuinely come and go, so ask the platform directly
		Devices.Gamepad = VerseInputReplicatedDataComponent_Internal::IsAnyGamepadConnected();
	}
	else if (const UInputDeviceSubsystem* DeviceSubsystem = UInputDeviceSubsystem::Get())
	{
		TArray<FInputDeviceId> ConnectedDevices;
		IPlatformInputDeviceMapper::Get().GetAllConnectedInputDevices(ConnectedDevices);

		for (const FInputDeviceId& DeviceId : ConnectedDevices)
		{
			switch (DeviceSubsystem->GetInputDeviceHardwareIdentifier(DeviceId).PrimaryDeviceType)
			{
				// KBM is modeled as a single capability — both flags move together.
				case EHardwareDevicePrimaryType::KeyboardAndMouse:
					Devices.Keyboard = true;
					Devices.Mouse    = true;
					break;
				case EHardwareDevicePrimaryType::Gamepad:
					Devices.Gamepad = true;
					break;
				case EHardwareDevicePrimaryType::Touch:
					Devices.Touch = true;
					break;
				default:
					// Unresolved (Unspecified) or unmodeled hardware (MotionTracking, RacingWheel,
					// FlightStick, Camera, Instrument, CustomTypeA..D). Expected — not an error.
					break;
			}
		}
	}

	if (Devices == LastReportedDevices)
	{
		return;
	}

	LastReportedDevices = Devices;

	UE_LOGF(LogVerseInput, Verbose, "Refreshed input devices: Gamepad=%d Kbd=%d Mouse=%d Touch=%d",
		Devices.Gamepad, Devices.Keyboard, Devices.Mouse, Devices.Touch);

	ServerSetAvailableInputDevices(Devices);
}

void UVerseReplicatedInputDataComponent::Client_OnInputDeviceConnectionChanged(EInputDeviceConnectionState, FPlatformUserId, FInputDeviceId)
{
	// Do not sample the device set here. This delegate is broadcast mid-transition - a platform reports the
	// connection change before it finishes updating the state that IsGamepadAttached() reads - so a value read
	// now can still describe the departing device. Sample next tick, once every handler has run.
	bAvailableInputDevicesDirty = true;
}

void UVerseReplicatedInputDataComponent::ServerSetAvailableInputDevices_Implementation(const FVerseAvailableInputDevices& NewDevices)
{
	Server_OnAvailableInputDevicesReceived(NewDevices);
}

void UVerseReplicatedInputDataComponent::Server_ProcessSupportsPortraitRequest()
{
	bool bSupportsPortrait = false;
	if (!Server_TryReadSupportsPortrait(bSupportsPortrait))
	{
		return;
	}

	if (bSupportsPortrait == bLastPushedSupportsPortrait)
	{
		return;
	}

	bLastPushedSupportsPortrait = bSupportsPortrait;

	UE_LOGF(LogVerseInput, Verbose, "[%ls] Pushing portrait support: %d", *GetNameSafe(GetOwner()), bSupportsPortrait);

	ClientSetSupportsPortrait(bSupportsPortrait);
}

void UVerseReplicatedInputDataComponent::ClientSetSupportsPortrait_Implementation(const bool bNewSupportsPortrait)
{
	Client_ApplySupportsPortrait(bNewSupportsPortrait);
}

bool UVerseReplicatedInputDataComponent::HasLocalOrientationControl() const
{
	return IsLocallyControlled();
}

void UVerseReplicatedInputDataComponent::Client_ApplySupportsPortrait(const bool bNewSupportsPortrait)
{
	if (!HasLocalOrientationControl())
	{
		// The RPC can arrive before the reference to the owning controller does. InitializeInputComponent applies it.
		if (!GetOwningPlayerController())
		{
			PendingSupportsPortrait = bNewSupportsPortrait;
		}
		return;
	}

	// TODO: route through UFortScreenOrientationManager (needs a bridge, since this engine plugin cannot depend on FortniteGame); the allowed orientation is one process-global slot that other writers (minigame orientation component, UI-state widgets) can clobber, and nothing re-applies this request.
	FPlatformMisc::SetAllowedDeviceOrientation(
		bNewSupportsPortrait ? EDeviceScreenOrientation::FullSensor : EDeviceScreenOrientation::LandscapeSensor);

	// The platform may raise no notification, in particular when the device is already in an allowed orientation.
	Client_RefreshScreenOrientation();
}

void UVerseReplicatedInputDataComponent::Client_OnScreenOrientationChanged(int32 /*NewDeviceOrientation*/)
{
	// Ignore the payload and re-read through FPlatformMisc, so there is one conversion path rather than two.
	Client_RefreshScreenOrientation();
}

void UVerseReplicatedInputDataComponent::Client_RefreshScreenOrientation()
{
	if (!HasLocalOrientationControl())
	{
		return;
	}

	const Escreen_orientation ResolvedOrientation =
		VerseInputReplicatedDataComponent_Internal::ResolveScreenOrientation(FPlatformMisc::GetDeviceOrientation());

	if (ResolvedOrientation == LastReportedOrientation)
	{
		return;
	}

	LastReportedOrientation = ResolvedOrientation;

	UE_LOGF(LogVerseInput, Verbose, "[%ls] Reporting screen orientation: %d", *GetNameSafe(GetOwner()), static_cast<int32>(ResolvedOrientation));

	ServerSetScreenOrientation(static_cast<uint8>(ResolvedOrientation));
}

bool UVerseReplicatedInputDataComponent::ServerSetScreenOrientation_Validate(const uint8 NewOrientation)
{
	switch (static_cast<Escreen_orientation>(NewOrientation))
	{
		case Escreen_orientation::Landscape:
		case Escreen_orientation::Portrait:
			return true;

		default:
			return false;
	}
}

void UVerseReplicatedInputDataComponent::ServerSetScreenOrientation_Implementation(const uint8 NewOrientation)
{
	const Escreen_orientation NewScreenOrientation = static_cast<Escreen_orientation>(NewOrientation);

	// The server decides what is new: each accepted report dispatches creator Verse code.
	if (NewScreenOrientation == LastAcceptedReportedOrientation)
	{
		return;
	}

	LastAcceptedReportedOrientation = NewScreenOrientation;

	Server_OnScreenOrientationReceived(NewOrientation);
}

void UVerseReplicatedInputDataComponent::InitializeComponent()
{
	Super::InitializeComponent();

	UE_LOGF(LogVerseInput, Verbose, "[%ls] Verse input component initialized, owning controller %ls", *GetNameSafe(GetOwner()), *GetNameSafe(GetOwningPlayerController()));

	RefreshOwningController();

	// RefreshOwningController only sets up a changed controller; this covers initializing again with the same one.
	if (OwningController.IsValid())
	{
		InitializeInputComponent();
	}

	// The component outlives a Verse Push Changes, which unmounts the project's plugin and then needs its assets collected.
	if (!VersePluginDismountedHandle.IsValid() && ISolarisModule::IsAvailable())
	{
		VersePluginDismountedHandle = ISolarisModule::Get().OnVersePluginDismounted().AddUObject(this, &UVerseReplicatedInputDataComponent::OnVersePluginDismounted);
	}
	if (!VersePluginMountedHandle.IsValid() && ISolarisModule::IsAvailable())
	{
		VersePluginMountedHandle = ISolarisModule::Get().OnVersePluginMounted().AddUObject(this, &UVerseReplicatedInputDataComponent::OnVersePluginMounted);
	}
}

void UVerseReplicatedInputDataComponent::UninitializeComponent()
{
	if (VersePluginDismountedHandle.IsValid())
	{
		if (ISolarisModule::IsAvailable())
		{
			ISolarisModule::Get().OnVersePluginDismounted().Remove(VersePluginDismountedHandle);
		}
		VersePluginDismountedHandle.Reset();
	}
	if (VersePluginMountedHandle.IsValid())
	{
		if (ISolarisModule::IsAvailable())
		{
			ISolarisModule::Get().OnVersePluginMounted().Remove(VersePluginMountedHandle);
		}
		VersePluginMountedHandle.Reset();
	}

	ShutdownInputComponent();

	Super::UninitializeComponent();
}

void UVerseReplicatedInputDataComponent::RefreshOwningController()
{
	APlayerController* PC = GetOwningPlayerController();

	// A controller that is being destroyed still counts as the previous one, so its setup is released.
	if (PC == OwningController.Get(/*bEvenIfPendingKill*/ true))
	{
		return;
	}

	RemoveControllerTickDependencies();
	Client_ReleaseLocalInput();

	// The previous controller's client is gone with it, so no release of its own will end what the simulated proxies hold.
	if (bHasHadOwningController && GetOwner()->HasAuthority())
	{
		Server_ReleaseSimulatedProxyInputs();
	}

	OwningController = PC;
	if (!PC)
	{
		return;
	}

	AddControllerTickDependencies();

	const bool bReplacesController = bHasHadOwningController;
	bHasHadOwningController = true;

	OnVersePlayerInputCreated.Broadcast(PC, this);

	// After the broadcast, so that listeners bound for the new controller hear the mappings it re-sends.
	if (bReplacesController && GetOwner()->HasAuthority())
	{
		Server_ResetForNewOwningController();
	}

	InitializeInputComponent();
}

void UVerseReplicatedInputDataComponent::Server_ResetForNewOwningController()
{
	// A PlayerState that outlives its controller gets a new one on reconnect, which is a new client connection. Its
	// component counts sends from zero and has none of the mappings, which reached the previous client as one-shot RPCs.
	// Bindings are replicated state and reach it without help.
	// LastAcceptedReportedOrientation is kept: it matches the orientation Verse still holds, so the new client's first
	// report raises a change event only when the orientation actually changed.
	ServerSendIndex = 0;
	PendingInputs.Empty();

	// Pushed even when unchanged: a client reconnecting in the same process may still have the previous allowance.
	bool bSupportsPortrait = false;
	if (Server_TryReadSupportsPortrait(bSupportsPortrait))
	{
		bLastPushedSupportsPortrait = bSupportsPortrait;
		ClientSetSupportsPortrait(bSupportsPortrait);
	}

	for (const TPair<TObjectPtr<const UInputMappingContext>, int32>& ActiveMapping : ServerActiveMappings)
	{
		if (const UInputMappingContext* Mapping = ActiveMapping.Key)
		{
			// Also settles any pending reposition: the new client gets the current priority.
			Server_SendMappingContextAdd(Mapping, Server_GetMappingStackPriority(Mapping));

			// Server-side listeners for the new controller react to active mappings, such as a touch mapping, as if added now.
			OnServerMappingContextAdded.Broadcast(Mapping);
		}
	}
}

void UVerseReplicatedInputDataComponent::UpdateTickInterval()
{
	// On a client, a component with no owning controller only polls for one (see OwningControllerPollSeconds), unless it
	// is extrapolating another player's held input, which it raises every frame. On the server, VerseInput.ReplicationFrequency
	// paces the tick except while there is input to forward to the simulated proxies, which goes out the frame it is raised.
	const bool bHasAuthority = GetOwner()->HasAuthority();
	const bool bRaisingForSimulatedProxy = !bHasAuthority && HasActiveSimulatedProxyInput();
	const bool bPollingForController = !OwningController.IsValid() && !bHasAuthority && !bRaisingForSimulatedProxy;
	bool bForwardingToSimulatedProxies = bHasAuthority && (!ServerQueuedSimulatedProxyInputs.IsEmpty() || !ServerRepeatedForwards.IsEmpty());
	if (bHasAuthority && !bForwardingToSimulatedProxies)
	{
		for (const TPair<TObjectKey<UInputAction>, FServerForwardedInput>& Pair : ServerForwardedInputs)
		{
			if (Pair.Value.ReleaseResendsLeft > 0)
			{
				bForwardingToSimulatedProxies = true;
				break;
			}
		}
	}
	float DesiredInterval = VerseInputCVars::CVar_ReplicationFrequency.GetValueOnGameThread();
	if (bPollingForController)
	{
		DesiredInterval = VerseInputReplicatedDataComponent_Internal::OwningControllerPollSeconds;
	}
	else if (bRaisingForSimulatedProxy || bForwardingToSimulatedProxies)
	{
		DesiredInterval = 0.0f;
	}

#if !PLATFORM_DESKTOP
	// Tick at least as often as the keyboard/mouse poll, so a longer ReplicationFrequency can't stretch it.
	if (IsLocallyControlled() && VerseInputCVars::CVar_AvailableKeyboardMouseFromPresence.GetValueOnGameThread())
	{
		const float PollSeconds = VerseInputCVars::CVar_KeyboardMousePollSeconds.GetValueOnGameThread();
		if (PollSeconds > 0.0f && DesiredInterval > PollSeconds)
		{
			if (GetComponentTickInterval() != PollSeconds)
			{
				UE_LOGF(LogVerseInput, Warning, "[%ls] Ticking every %.2fs instead of %.2fs so the keyboard/mouse poll (VerseInput.KeyboardMousePollSeconds) keeps its interval.",
					*GetNameSafe(GetOwner()), PollSeconds, DesiredInterval);
			}
			DesiredInterval = PollSeconds;
		}
	}
#endif

	if (GetComponentTickInterval() != DesiredInterval)
	{
		// With the cooldown too, so a copy that just started holding an input does not wait out the rest of its poll.
		SetComponentTickIntervalAndCooldown(DesiredInterval);
	}
}

void UVerseReplicatedInputDataComponent::RegisterComponentTickFunctions(bool bRegister)
{
	if (bRegister)
	{
		// Registers the input frame tick.
		Super::RegisterComponentTickFunctions(bRegister);

		if (InputFrameTick.IsTickFunctionRegistered())
		{
			if (FTickFunction* PrePhysicsTick = VerseInputReplicatedDataComponent_Internal::GetVersePrePhysicsTickFunction(GetWorld()))
			{
				// The Verse PrePhysics phase reads the inputs raised here.
				PrePhysicsTick->AddPrerequisite(this, InputFrameTick);
			}
		}

		AddControllerTickDependencies();
	}
	else
	{
		RemoveControllerTickDependencies();

		if (InputFrameTick.IsTickFunctionRegistered())
		{
			if (FTickFunction* PrePhysicsTick = VerseInputReplicatedDataComponent_Internal::GetVersePrePhysicsTickFunction(GetWorld()))
			{
				PrePhysicsTick->RemovePrerequisite(this, InputFrameTick);
			}
		}

		// Unregisters the input frame tick and drops the replication state.
		Super::RegisterComponentTickFunctions(bRegister);
	}
}

void UVerseReplicatedInputDataComponent::OnRegister()
{
	Super::OnRegister();

	// Set owner of the binding data so that we can be notified of when bindings change
	InputActionBindingData.SetOwner(this);
}

void UVerseReplicatedInputDataComponent::TickComponent(float DeltaTime, enum ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	RefreshOwningController();
	UpdateTickInterval();

	// The client needs to notify the server of any pending changes
	if (HasInputLocallyAvailable())
	{
		Client_ProcessTick();
	}

	// Another player's copy raises the inputs the server forwarded this frame, and keeps raising the held ones.
	if (IsSimulatedProxyCopy())
	{
		SimulatedProxy_ApplyReceivedInputs();
		SimulatedProxy_ExtrapolateInputs();
	}
	else if (!SimulatedProxyReceivedInputs.IsEmpty() || !SimulatedProxyInputs.IsEmpty())
	{
		// A copy that received forwards before it turned out to be the local player's own drops them: that player's input
		// was raised here already, and the queue would otherwise keep the tick at every frame.
		SimulatedProxyReceivedInputs.Reset();
		SimulatedProxyInputs.Reset();
		SimulatedProxyForwardMarks.Reset();
	}

	// On the server, we need to process those new pending changes and bindings in verse code
	if (GetOwner()->HasAuthority())
	{
		// The world's timers don't run while it is paused, but this component still ticks.
		if (bMappingStackFlushPending && GetWorld()->IsPaused())
		{
			Server_FlushMappingStack();
		}
		Server_ProcessPendingInputActionBindingChanges();
		Server_ProcessSupportsPortraitRequest();
		// After the frame's inputs were raised: on arrival, and by the input frame tick, which this tick follows.
		Server_SendSimulatedProxyInputs();
	}
}

void UVerseReplicatedInputDataComponent::Client_ProcessTick()
{
#if !PLATFORM_DESKTOP
	// Platforms currently raise no event when a keyboard or mouse connects or disconnects, so re-check on an interval.
	const float PollSeconds = VerseInputCVars::CVar_KeyboardMousePollSeconds.GetValueOnGameThread();
	// The poll reads this machine's devices, so only a locally controlled player's component may run it.
	if (PollSeconds > 0.0f && VerseInputCVars::CVar_AvailableKeyboardMouseFromPresence.GetValueOnGameThread() && IsLocallyControlled())
	{
		const double Now = FPlatformTime::Seconds();
		if (Now >= NextKeyboardMousePollTime)
		{
			NextKeyboardMousePollTime = Now + PollSeconds;
			bAvailableInputDevicesDirty = true;
		}
	}
#endif

	if (bAvailableInputDevicesDirty)
	{
		bAvailableInputDevicesDirty = false;
		Client_RefreshAvailableInputDevices();
	}

	ClientSendAggregatedInput();
}

void UVerseReplicatedInputDataComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	
	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	// Every client: another player's copy of the component raises that player's forwarded input.
	DOREPLIFETIME_WITH_PARAMS_FAST(UVerseReplicatedInputDataComponent, CurrentInputEvents, Params);

	// Only the owning client binds input. Every other client has a copy of the component but never reads the bindings.
	Params.Condition = COND_OwnerOnly;
	DOREPLIFETIME_WITH_PARAMS_FAST(UVerseReplicatedInputDataComponent, InputActionBindingData, Params);
}

void UVerseReplicatedInputDataComponent::InitializeInputComponent()
{
	// If we have already made a component, then we don't need to do anything
	if (InputComponent)
	{
		return;
	}

	// Input delegates are only actually be processed on the client, no need to make this on the server
	if (!HasInputLocallyAvailable())
	{
		return;
	}

	APlayerController* PC = GetOwningPlayerController();
	check(PC);
	
	// Grab the input component class that we should use from the project settings
	// Note: In the future, we could make a specific subclass for the Verse input component if we would like to
	// better encapsulate any specific "bind" functions that it may have
	const UClass* InputClass = PC->InputComponent ? PC->InputComponent->GetClass() : UInputSettings::GetDefaultInputComponentClass();
	
	// Verse input will only support enhanced input.
	check(InputClass->IsChildOf(UEnhancedInputComponent::StaticClass()));
	
	InputComponent = NewObject<UEnhancedInputComponent>(this, InputClass, TEXT("VerseReplicatedInputComponent"), RF_Transient);
	InputComponent->RegisterComponent();
	
	InputComponent->Priority = VerseInputCVars::CVar_InputComponentDefaultPriority.GetValueOnAnyThread();

	PC->PushInputComponent(InputComponent);
	LocalInputController = PC;
	LocalInputPlayer = PC->GetLocalPlayer();

	if (UCommonInputSubsystem* Subsystem = UCommonInputSubsystem::Get(PC->GetLocalPlayer()))
	{
		Subsystem->OnInputMethodChangedNative.AddUObject(this, &UVerseReplicatedInputDataComponent::Client_OnInputTypeChanged);
		Client_OnInputTypeChanged(Subsystem->GetCurrentInputType());
	}

	// Re-fire device detection whenever the platform reports a device connection change.
	IPlatformInputDeviceMapper::Get().GetOnInputDeviceConnectionChange().AddUObject(this,
		&UVerseReplicatedInputDataComponent::Client_OnInputDeviceConnectionChanged);

	Client_RefreshAvailableInputDevices();

	// Only bind where a Verse surface could observe the report, and only for the local player.
	if (HasVerseScreenOrientationSurface() && HasLocalOrientationControl())
	{
		ScreenOrientationChangedHandle =
			FCoreDelegates::ApplicationReceivedScreenOrientationChangedNotificationDelegate.AddUObject(this,
				&UVerseReplicatedInputDataComponent::Client_OnScreenOrientationChanged);

		Client_RefreshScreenOrientation();
	}

	if (PendingSupportsPortrait.IsSet())
	{
		const bool bSupportsPortrait = PendingSupportsPortrait.GetValue();
		PendingSupportsPortrait.Reset();
		Client_ApplySupportsPortrait(bSupportsPortrait);
	}

	// Mappings and bindings received before the owning controller was known could not be applied then.
	const TArray<TObjectPtr<const UInputMappingContext>> MappingsToApply = InputMappings;
	for (const TObjectPtr<const UInputMappingContext>& Mapping : MappingsToApply)
	{
		ClientOnInputMappingAdded(Mapping);
	}

	ReconcileInputBindings();
}

void UVerseReplicatedInputDataComponent::AddControllerTickDependencies()
{
	APlayerController* PC = OwningController.Get();
	if (!PC)
	{
		return;
	}

	// The input timing below assumes the controller raises input before physics. A controller ticking in a later group
	// delays the inputs it raises, and with them the server inputs that InputFrameTick raises before it.
	ensureMsgf(PC->PrimaryActorTick.TickGroup == TG_PrePhysics,
		TEXT("Verse input expects player controller %s to tick in TG_PrePhysics, but it ticks in %s. Its input reaches Verse and physics late."),
		*GetNameSafe(PC),
		*UEnum::GetValueAsString(PC->PrimaryActorTick.TickGroup.GetValue()));

	// The player controller raises its inputs in its tick, so ticking after it sends them in the frame they happen.
	PrimaryComponentTick.AddPrerequisite(PC, PC->PrimaryActorTick);

	if (InputFrameTick.IsTickFunctionRegistered())
	{
		// On the client the inputs are raised inside the player controller tick, and AController::AddPawnTickDependency
		// makes the pawn and its movement component tick after it. Raising the server's inputs before that same tick
		// gives the movement code the same view of the frame's inputs on both sides.
		PC->PrimaryActorTick.AddPrerequisite(this, InputFrameTick);
	}

	FTickFunction* PrePhysicsTick = VerseInputReplicatedDataComponent_Internal::GetVersePrePhysicsTickFunction(GetWorld());
	if (PrePhysicsTick && HasInputLocallyAvailable() && ShouldRaiseInputsOnServerFrame())
	{
		// The Verse PrePhysics phase reads the inputs the player controller raises in its tick.
		PrePhysicsTick->AddPrerequisite(PC, PC->PrimaryActorTick);
	}
}

void UVerseReplicatedInputDataComponent::RemoveControllerTickDependencies()
{
	if (APlayerController* PC = OwningController.Get(/*bEvenIfPendingKill*/ true))
	{
		PrimaryComponentTick.RemovePrerequisite(PC, PC->PrimaryActorTick);
		PC->PrimaryActorTick.RemovePrerequisite(this, InputFrameTick);

		if (FTickFunction* PrePhysicsTick = VerseInputReplicatedDataComponent_Internal::GetVersePrePhysicsTickFunction(GetWorld()))
		{
			PrePhysicsTick->RemovePrerequisite(PC, PC->PrimaryActorTick);
		}
	}
}

UEnhancedInputLocalPlayerSubsystem* UVerseReplicatedInputDataComponent::GetLocalInputSubsystem() const
{
	// The local player outlives the controllers it is given, so Verse mappings can still be removed from its subsystem
	// after the controller is gone.
	const APlayerController* PC = GetOwningPlayerController();
	ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : LocalInputPlayer.Get();
	return ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(LocalPlayer);
}

void UVerseReplicatedInputDataComponent::Server_RequestResetVerseInputState()
{
	// You should only call this function on the server.
	AActor* Owner = GetOwner();
	if (!Owner || !ensure(Owner->HasAuthority()))
	{
		return;
	}
	
	InputEventMap.Empty();
	Server_UpdateCurrentInputEvents();
	ActionsPendingBindingUpdate.Empty();
	PendingInputs.Empty();

	// The client's bindings go too, so no Completed of its own will end an input the other clients hold.
	Server_ReleaseSimulatedProxyInputs();

	// The client drops every Verse-added mapping below, so the server record must follow.
	TArray<TObjectPtr<const UInputMappingContext>> ReleasedMappings;
	ServerActiveMappings.GetKeys(ReleasedMappings);
	ServerActiveMappings.Empty();
	ServerLegacyMappingHolds.Empty();
	ServerMappingStack.Empty();
	ServerMappingSendStates.Empty();
	ResetSceneGraphInputState();

	// This is a replicated property and should notify the client appropriately
	InputActionBindingData.RemoveAllEntries();
	Owner->ForceNetUpdate();

	ResetVerseInputState();

	// Listeners hear each active mapping removed only after the client is told, so a mapping a
	// listener adds back reaches the client after the reset instead of being wiped by it.
	for (const UInputMappingContext* ReleasedMapping : ReleasedMappings)
	{
		if (ReleasedMapping)
		{
			OnServerMappingContextRemoved.Broadcast(ReleasedMapping);
		}
	}
}

bool UVerseReplicatedInputDataComponent::IsAssetUnderMountedPath(const UObject* Asset, FStringView MountedAssetPath)
{
	if (!Asset || MountedAssetPath.IsEmpty())
	{
		return false;
	}

	const FString PackageName = Asset->GetPackage()->GetName();
	if (!FStringView(PackageName).StartsWith(MountedAssetPath, ESearchCase::IgnoreCase))
	{
		return false;
	}

	// A path given without its trailing slash must still end at a folder boundary.
	return MountedAssetPath.EndsWith(TEXT('/'))
		|| PackageName.Len() == MountedAssetPath.Len()
		|| PackageName[MountedAssetPath.Len()] == TEXT('/');
}

void UVerseReplicatedInputDataComponent::OnVersePluginDismounted(const IPlugin& Plugin)
{
	// Read when the plugin unmounts, so the cvar can be changed at runtime.
	if (VerseInputCVars::CVar_ReleaseAssetsOnPluginUnmount.GetValueOnAnyThread())
	{
		ReleaseAssetsUnder(Plugin.GetMountedAssetPath());
	}
}

void UVerseReplicatedInputDataComponent::OnVersePluginMounted(const IPlugin& Plugin)
{
	Client_ForgetReleasedMappingsUnder(Plugin.GetMountedAssetPath());
}

void UVerseReplicatedInputDataComponent::Client_ForgetReleasedMappingsUnder(FStringView MountedAssetPath)
{
	// An IMC under the path that outlived the unmount is the mounted asset again, so a server's send of it is current. One
	// that a remount replaced was moved out of the path, and stays ignored.
	for (TSet<FObjectKey>::TIterator It = ClientMappingState->ReleasedMappings.CreateIterator(); It; ++It)
	{
		const UObject* Mapping = It->ResolveObjectPtr();
		if (!Mapping || IsAssetUnderMountedPath(Mapping, MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}
}

void UVerseReplicatedInputDataComponent::ReleaseAssetsUnder(FStringView MountedAssetPath)
{
	if (MountedAssetPath.IsEmpty())
	{
		return;
	}

	// Server: mapping holds. The client releases its own copy when it sees the same unmount; it is told as well, below.
	TArray<const UInputMappingContext*> ReleasedActiveMappings;
	for (TMap<TObjectPtr<const UInputMappingContext>, int32>::TIterator It = ServerActiveMappings.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key(), MountedAssetPath))
		{
			ReleasedActiveMappings.Add(It.Key());
			It.RemoveCurrent();
		}
	}
	for (TMap<TObjectPtr<const UInputMappingContext>, int32>::TIterator It = ServerLegacyMappingHolds.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key(), MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}
	ServerMappingStack.RemoveAll([MountedAssetPath](const FMappingStackEntry& Entry)
	{
		const UInputMappingContext* Mapping = Entry.Mapping.ResolveObjectPtrEvenIfGarbage();
		return !Mapping || IsAssetUnderMountedPath(Mapping, MountedAssetPath);
	});
	for (TMap<TObjectKey<UInputMappingContext>, FMappingStackSendState>::TIterator It = ServerMappingSendStates.CreateIterator(); It; ++It)
	{
		const UInputMappingContext* Mapping = It.Key().ResolveObjectPtrEvenIfGarbage();
		if (!Mapping || IsAssetUnderMountedPath(Mapping, MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}
	Server_ResolveMappingStackTies();
	ReleaseSceneGraphAssetsUnder(MountedAssetPath);

	AActor* Owner = GetOwner();
	const bool bHasAuthority = Owner && Owner->HasAuthority();

	// Server: the current input_events of the released actions.
	for (TMap<TObjectPtr<const UInputAction>, TObjectPtr<UObject>>::TIterator It = InputEventMap.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key(), MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}
	if (bHasAuthority)
	{
		Server_UpdateCurrentInputEvents();
	}

	// Client: the released actions the serial cache keeps loaded. The list names them by path and stays as it is.
	for (TMap<TObjectPtr<const UInputAction>, uint32>::TIterator It = ClientInputEventsSerialByAction.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key(), MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}
	for (TSet<TObjectPtr<const UInputAction>>::TIterator It = ActionsPendingBindingUpdate.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(*It, MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}

	// Binding data is replicated: the server's removal reaches the client, and a client drops its own copy too.
	TArray<const UInputAction*, TInlineAllocator<8>> ReleasedBindingActions;
	for (const FVerseReplicatedInputBindingData& Binding : InputActionBindingData.GetBindings())
	{
		if (IsAssetUnderMountedPath(Binding.BoundAction, MountedAssetPath))
		{
			ReleasedBindingActions.Add(Binding.BoundAction);
		}
	}
	const int32 PreviousBindingReplicationKey = InputActionBindingData.ArrayReplicationKey;
	for (const UInputAction* Action : ReleasedBindingActions)
	{
		InputActionBindingData.SetTriggerEventsForAction(Action, ETriggerEvent::None);
	}
	if (bHasAuthority && InputActionBindingData.ArrayReplicationKey != PreviousBindingReplicationKey)
	{
		Owner->ForceNetUpdate();
	}
	ReconcileInputBindings();

	for (TMap<TObjectKey<UInputAction>, TArray<FVerseReplicatedInputEntry>>::TIterator It = ClientAggregatedInputMap.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key().ResolveObjectPtr(), MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}

	// Forwarded inputs not yet sent (server) or raised (simulated proxy copy); both hold their actions until the next tick.
	const auto IsUnderPath = [MountedAssetPath](const FVerseReplicatedActionInputs& ActionInputs)
	{
		return IsAssetUnderMountedPath(ActionInputs.InputAction, MountedAssetPath);
	};
	ServerQueuedSimulatedProxyInputs.RemoveAll(IsUnderPath);
	SimulatedProxyReceivedInputs.RemoveAll(IsUnderPath);

	// Forwarding state is keyed weakly but resolved again later: a repeated release would queue the action again, and a
	// held input on a simulated proxy copy would keep raising it.
	const auto RemoveActionsUnderPath = [MountedAssetPath](auto& ActionMap)
	{
		for (auto It = ActionMap.CreateIterator(); It; ++It)
		{
			if (IsAssetUnderMountedPath(It.Key().ResolveObjectPtr(), MountedAssetPath))
			{
				It.RemoveCurrent();
			}
		}
	};
	RemoveActionsUnderPath(ServerForwardedInputs);
	RemoveActionsUnderPath(ServerForwardOnlyEvents);
	RemoveActionsUnderPath(SimulatedProxyInputs);
	RemoveActionsUnderPath(SimulatedProxyForwardMarks);
	ServerRepeatedForwards.RemoveAll([MountedAssetPath](const FServerRepeatedForward& Repeat)
	{
		return IsAssetUnderMountedPath(Repeat.InputAction.ResolveObjectPtr(), MountedAssetPath);
	});

	// Server: inputs held for a later frame would be raised, and forwarded again, once their frame comes.
	PendingInputs.RemoveAll([MountedAssetPath](const TPair<TObjectKey<UInputAction>, FVerseReplicatedInputEntry>& Pending)
	{
		return IsAssetUnderMountedPath(Pending.Key.ResolveObjectPtr(), MountedAssetPath);
	});

	// A key whose object is gone matches nothing a server can send.
	for (TSet<FObjectKey>::TIterator It = ClientMappingState->ReleasedMappings.CreateIterator(); It; ++It)
	{
		if (!It->ResolveObjectPtr())
		{
			It.RemoveCurrent();
		}
	}

	// Iterate a copy since ClientOnInputMappingRemoved modifies InputMappings.
	const TArray<TObjectPtr<const UInputMappingContext>> AppliedMappings = InputMappings;
	for (const TObjectPtr<const UInputMappingContext>& Mapping : AppliedMappings)
	{
		if (IsAssetUnderMountedPath(Mapping, MountedAssetPath))
		{
			// Not applied again for native code: the asset is going away.
			ClientMappingState->NativeMappings.Remove(Mapping);
			ClientMappingState->ReleasedMappings.Add(FObjectKey(Mapping));
			ClientOnInputMappingRemoved(Mapping);
		}
	}
	// After the removals above, which remember the priority of each mapping they take out.
	for (TMap<TObjectPtr<const UInputMappingContext>, int32>::TIterator It = RemovedInputMappingPriorities.CreateIterator(); It; ++It)
	{
		if (IsAssetUnderMountedPath(It.Key(), MountedAssetPath))
		{
			It.RemoveCurrent();
		}
	}

	// An add sent before this can reach a client after it mounted the plugin again, which forgets the IMC it released;
	// the removal follows that add on the reliable channel. Sent after the client release above, which it then finds done.
	for (const UInputMappingContext* ReleasedMapping : ReleasedActiveMappings)
	{
		RemoveMappingContextFromVerse(const_cast<UInputMappingContext*>(ReleasedMapping));
	}

	// Last, once nothing here holds the released mappings, as Server_RequestResetVerseInputState does.
	for (const UInputMappingContext* ReleasedMapping : ReleasedActiveMappings)
	{
		OnServerMappingContextRemoved.Broadcast(ReleasedMapping);
	}
}

void UVerseReplicatedInputDataComponent::ResetVerseInputState_Implementation()
{
	// Native handles follow the desired binding array, which may already contain state newer than this RPC.
	ClientAggregatedInputMap.Reset();
	Client_RemoveInputMappingContexts();

	if (GetNetMode() != NM_DedicatedServer)
	{
		OnVerseInputStateReset.Broadcast();
	}
}

void UVerseReplicatedInputDataComponent::Client_ResetInputBindings()
{
	UE_LOGF(LogVerseInput, Log, "[%ls] Client_ResetInputBindings: clearing %d native action bindings; %d desired bindings retained",
		*GetNameSafe(GetOwner()),
		ClientInputActionBindingHandles.Num(),
		InputActionBindingData.GetBindings().Num());

	// Clear out the client side of input event bindings
	ClientAggregatedInputMap.Reset();

	if (UCadencePlayerInput* PlayerInput = GetLocalCadencePlayerInput())
	{
		for (const TPair<TObjectPtr<const UInputAction>, FVerseInputBoundInputActionData>& Bound : ClientInputActionBindingHandles)
		{
			Client_ClearActionProcessorIfUnbound(*PlayerInput, Bound.Key);
		}
	}

	// This is what holds all of our bindings to the UInputComponent. We can just clear it out
	// and do a 'bulk' remove below because all the bindings are to this UObject instead
	// of unbinding each event handle individually
	ClientInputActionBindingHandles.Empty();

	// Remove any bound listeners from our input component
	if (InputComponent)
	{
		InputComponent->ClearBindingsForObject(this);
		InputComponent->ClearActionBindings();	
	}
}

void UVerseReplicatedInputDataComponent::Client_RemoveInputMappingContexts()
{
	UE_LOGF(LogVerseInput, Log, "[%ls] RemoveInputMappingContexts: removing %d Verse-added Input Mapping Contexts",
		*GetNameSafe(GetOwner()),
		InputMappings.Num());

	// Also runs before the owning controller is known, so that InputMappings does not keep mappings for
	// InitializeInputComponent to apply after the server removed them.
	if (GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	
	// Iterate a copy since ClientOnInputMappingRemoved modifies InputMappings
	const TArray<TObjectPtr<const UInputMappingContext>> MappingsToRemove = InputMappings;
	for (const TObjectPtr<const UInputMappingContext>& Mapping : MappingsToRemove)
	{
		// This will remove the IMC from the EI subsystem and remove it from the InputMappings array
		ClientOnInputMappingRemoved(Mapping);
	}

	ensureMsgf(InputMappings.IsEmpty(), TEXT("Failed to empty the Verse added input mappings!"));
}

void UVerseReplicatedInputDataComponent::ShutdownInputComponent()
{
	// Removes any verse-added IMC assets from the subsystem, because the EI subsystem may still be active for our
	// player after this component is removed.
	if (VerseInputCVars::CVar_RemoveMappingsOnShutdownComp.GetValueOnAnyThread())
	{
		Client_RemoveInputMappingContexts();
	}

	Client_ReleaseLocalInput();

	// Last: Verse mappings stay in the local player's subsystem after its controller goes, and native changes to them
	// are followed until here.
	ClientMappingState->StopObservingInputSubsystem();
}

void UVerseReplicatedInputDataComponent::Client_ReleaseLocalInput()
{
	if (UCommonInputSubsystem* Subsystem = UCommonInputSubsystem::Get(LocalInputPlayer.Get()))
	{
		Subsystem->OnInputMethodChangedNative.RemoveAll(this);
	}

	IPlatformInputDeviceMapper::Get().GetOnInputDeviceConnectionChange().RemoveAll(this);

	if (ScreenOrientationChangedHandle.IsValid())
	{
		FCoreDelegates::ApplicationReceivedScreenOrientationChangedNotificationDelegate.Remove(ScreenOrientationChangedHandle);
		ScreenOrientationChangedHandle.Reset();
	}

	// Clears out any bindings to our input component
	Client_ResetInputBindings();

	if (!InputComponent)
	{
		return;
	}

	if (APlayerController* PC = LocalInputController.Get())
	{
		PC->PopInputComponent(InputComponent);
	}
	else if (const UWorld* CurrentWorld = GetWorld())
	{
		// If we don't have a valid player controller on shutdown, ensure that we get removed
		// from all the current player controllers in the world
		for (FConstPlayerControllerIterator Iterator = CurrentWorld->GetPlayerControllerIterator(); Iterator; ++Iterator)
		{
			if (APlayerController* PCItr = Iterator->Get())
			{
				PCItr->PopInputComponent(InputComponent);
			}
		}
	}
	LocalInputController.Reset();

	// Actually delete the component
	InputComponent->MarkAsGarbage();
	InputComponent = nullptr;
}
