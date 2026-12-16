// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CommonUIDebuggerSubsystem.h"
#include "Algo/Reverse.h"
#include "AssetScriptingUtils.h"
#include "AsyncFunctionResult/AsyncFunctionResultUtils.h"
#include "AsyncFunctionResult/AsyncFunctionResultVoid.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "CommonActivatableWidget.h"
#include "CommonInputBaseTypes.h"
#include "CommonInputSubsystem.h"
#include "CommonUIDebuggingModule.h"
#include "CommonUIEventLogger.h"
#include "CommonUIQuery.h"
#include "CommonUISymbolication.h"
#include "CommonUITreeVisualizer.h"
#include "CommonUITypes.h"
#include "Editor.h"
#include "Editor/EditorEngineDelegates.h"
#include "Engine/LocalPlayer.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Input/CommonAnalogCursor.h"
#include "Input/CommonUIActionRouterBase.h"
#include "Input/UIActionBinding.h"
#include "Input/UIActionBindingHandle.h"
#include "InputAction.h"
#include "InputTriggers.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Layout/WidgetPath.h"
#include "Misc/Optional.h"
#include "Styling/StyleDefaults.h"
#include "ToolsetCore/ToolsetPermissionProvider.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CommonUIDebuggerSubsystem)

namespace UE::CommonUIDebugging::Private
{
	constexpr int32 MaxNamesInDebuggerError = 40;

	FString FormatDebuggerError(const TCHAR* FunctionName, const FString& Reason)
	{
		return FString::Printf(TEXT("%s: %s"), FunctionName, *Reason);
	}

	void RaiseDebuggerError(const TCHAR* FunctionName, const FString& Reason)
	{
		UKismetSystemLibrary::RaiseScriptError(FormatDebuggerError(FunctionName, Reason));
	}

	/** Names joined with ", ", capped so an error message stays readable. */
	FString JoinDebuggerNames(const TArray<FString>& Names)
	{
		TArray<FString> Shown(Names.GetData(), FMath::Min(Names.Num(), MaxNamesInDebuggerError));
		FString Joined = FString::Join(Shown, TEXT(", "));
		if (Names.Num() > Shown.Num())
		{
			Joined += FString::Printf(TEXT(" ... (%d more)"), Names.Num() - Shown.Num());
		}
		return Joined;
	}

	/** True when an event passes the shared WidgetNameFilter/EventTypeFilter/PlayerId tests. */
	bool EventMatchesFilters(const FCommonUIEvent& Event, const FString& WidgetNameFilter, const FString& EventTypeFilter,
		const FCommonUIPlayerId& PlayerId)
	{
		if (PlayerId.IsValid() && Event.PlayerId != PlayerId)
		{
			return false;
		}
		if (!EventTypeFilter.IsEmpty()
			&& !FString(CommonUIDebuggingTypes::EventTypeName(Event.EventType)).Equals(EventTypeFilter, ESearchCase::IgnoreCase))
		{
			return false;
		}
		if (!WidgetNameFilter.IsEmpty()
			&& !Event.WidgetName.Contains(WidgetNameFilter, ESearchCase::IgnoreCase)
			&& !Event.WidgetClass.Contains(WidgetNameFilter, ESearchCase::IgnoreCase))
		{
			return false;
		}
		return true;
	}

	/** The id to filter the log on (unset = every player), since indices shift when a player leaves; raises when LocalPlayerIndex names nobody. */
	bool ResolveEventFilterPlayer(const TCHAR* FunctionName, int32 LocalPlayerIndex, FCommonUIPlayerId& OutPlayerId)
	{
		if (LocalPlayerIndex == INDEX_NONE)
		{
			return true;
		}

		OutPlayerId = CommonUIQuery::ResolvePlayerIdForIndex(LocalPlayerIndex);
		if (!OutPlayerId.IsValid())
		{
			RaiseDebuggerError(FunctionName,
				FString::Printf(TEXT("There is no local player %d in the session. Pass -1 to see every player's events."), LocalPlayerIndex));
			return false;
		}
		return true;
	}

	/** Validates an EventTypeFilter parameter, raising with the accepted values when it names nothing. */
	bool ValidateEventTypeFilter(const TCHAR* FunctionName, const FString& EventTypeFilter, FString& OutTrimmedFilter)
	{
		OutTrimmedFilter = EventTypeFilter.TrimStartAndEnd();
		if (OutTrimmedFilter.IsEmpty())
		{
			return true;
		}

		ECommonUIDebuggingEventType UnusedType;
		if (!CommonUIDebuggingTypes::ParseEventType(OutTrimmedFilter, UnusedType))
		{
			RaiseDebuggerError(FunctionName, FString::Printf(TEXT("Unknown EventTypeFilter '%s'. Valid values: %s."), *OutTrimmedFilter,
				*CommonUIDebuggingTypes::AllEventTypeNames()));
			return false;
		}
		return true;
	}

	/** The active binding a UI action name addresses and the key that fires it. */
	struct FDebuggerUIAction
	{
		FKey Key;
		float HoldTime = 0.f;
		bool bConsumesInput = true;
	};

	/** The player's first active binding named ActionName, with its first key for the current input type, else its first key. */
	bool ResolveDebuggerUIAction(const UCommonUIActionRouterBase& Router, FName ActionName, int32 LocalPlayerIndex, FDebuggerUIAction& OutAction,
		FString& OutError)
	{
		TSharedPtr<FUIActionBinding> Match;
		TArray<FString> ActiveNames;
		for (const FUIActionBindingHandle& Handle : Router.GatherActiveBindings())
		{
			if (TSharedPtr<FUIActionBinding> Binding = FUIActionBinding::FindBinding(Handle))
			{
				if (Binding->ActionName == ActionName)
				{
					Match = Binding;
					break;
				}
				ActiveNames.AddUnique(Binding->ActionName.ToString());
			}
		}

		if (!Match)
		{
			OutError = ActiveNames.IsEmpty()
				? FString::Printf(TEXT("No active UI action named '%s': local player %d has no active UI action."), *ActionName.ToString(),
					LocalPlayerIndex)
				: FString::Printf(TEXT("No active UI action named '%s' for local player %d. Active actions: %s. GetActionBindings lists them."),
					*ActionName.ToString(), LocalPlayerIndex, *JoinDebuggerNames(ActiveNames));
			return false;
		}

		TArray<FKey> Keys;
		if (CommonUI::IsEnhancedInputSupportEnabled() && Match->InputAction.IsValid())
		{
			CommonUI::GetEnhancedInputActionKeys(Router.GetLocalPlayer(), Match->InputAction.Get(), Keys);
		}
		for (const FUIActionKeyMapping& Mapping : Match->NormalMappings)
		{
			Keys.AddUnique(Mapping.Key);
		}
		for (const FUIActionKeyMapping& Mapping : Match->HoldMappings)
		{
			Keys.AddUnique(Mapping.Key);
		}

		if (Keys.IsEmpty())
		{
			OutError = FString::Printf(TEXT("'%s' has no key in local player %d's active input mapping contexts."), *ActionName.ToString(),
				LocalPlayerIndex);
			return false;
		}

		const ECommonInputType CurrentInputType = Router.GetInputSubsystem().GetCurrentInputType();
		const FKey* KeyForInputType = Keys.FindByPredicate([CurrentInputType](const FKey& Key)
		{
			return CommonUI::IsKeyValidForInputType(Key, CurrentInputType);
		});
		OutAction.Key = KeyForInputType ? *KeyForInputType : Keys[0];
		OutAction.bConsumesInput = Match->bConsumesInput;
		for (const FUIActionKeyMapping& Mapping : Match->HoldMappings)
		{
			if (Mapping.Key.IsSameResolvedKey(OutAction.Key))
			{
				OutAction.HoldTime = Mapping.HoldTime;
				break;
			}
		}

		// With this CVar on, the router builds an Enhanced Input action's hold mappings from its hold trigger only when a key is pressed
		static const IConsoleVariable* DynamicHoldKeys =
			IConsoleManager::Get().FindConsoleVariable(TEXT("CommonUI.bEnhancedInputDynamicallyResolveHoldKeysForInputAction"));
		if (OutAction.HoldTime <= 0.f && DynamicHoldKeys && DynamicHoldKeys->GetBool() && CommonUI::IsEnhancedInputSupportEnabled()
			&& Match->InputAction.IsValid())
		{
			for (const TObjectPtr<UInputTrigger>& Trigger : Match->InputAction->Triggers)
			{
				const UInputTriggerHold* HoldTrigger = Cast<UInputTriggerHold>(Trigger);
				if (HoldTrigger && HoldTrigger->HoldTimeThreshold > 0.f)
				{
					OutAction.HoldTime = HoldTrigger->HoldTimeThreshold;
					break;
				}
			}
		}
		return true;
	}

	/** Whether the player or a pending HoldUIActionAsync call holds Key, or a key that resolves to it, down; Shipping sees pending holds only. */
	bool IsDebuggerKeyHeld(const UCommonUIActionRouterBase& Router, const FKey& Key, const TArray<FCommonUIPendingHold>& PendingHolds)
	{
#if !UE_BUILD_SHIPPING
		if (Router.GetHeldKeysDebug().ContainsByPredicate([&Key](const FKey& HeldKey) { return HeldKey.IsSameResolvedKey(Key); }))
		{
			return true;
		}
#endif // !UE_BUILD_SHIPPING
		return PendingHolds.ContainsByPredicate([&Router, &Key](const FCommonUIPendingHold& Hold)
		{
			return Hold.Router.Get() == &Router && Hold.Key.IsSameResolvedKey(Key);
		});
	}

	FString DescribeUnhandledUIActionKey(const FKey& Key, FName ActionName)
	{
		return FString::Printf(TEXT("The CommonUI router did not handle %s for '%s': its widget may be unreachable for input, ")
			TEXT("or the active input mode may block it."), *Key.ToString(), *ActionName.ToString());
	}

	/** Raises for Count and for a gamepad the Common Input controller data does not register. */
	bool ValidateDisplayInputType(const TCHAR* FunctionName, ECommonInputType InputType, FName GamepadName)
	{
		if (InputType == ECommonInputType::Count)
		{
			RaiseDebuggerError(FunctionName, FString::Printf(TEXT("InputType Count is not an input type. Valid values: %s."),
				*CommonUIQuery::AllInputTypeNames()));
			return false;
		}

		const TArray<FName>& RegisteredGamepads = UCommonInputBaseControllerData::GetRegisteredGamepads();
		if (InputType == ECommonInputType::Gamepad && !GamepadName.IsNone() && !RegisteredGamepads.Contains(GamepadName))
		{
			TArray<FString> GamepadNames;
			for (const FName& Gamepad : RegisteredGamepads)
			{
				GamepadNames.Add(Gamepad.ToString());
			}
			RaiseDebuggerError(FunctionName, FString::Printf(TEXT("Unknown gamepad '%s'. Valid values: %s."), *GamepadName.ToString(),
				*JoinDebuggerNames(GamepadNames)));
			return false;
		}
		return true;
	}

	/** The brush an action widget draws for the display's key, input type and gamepad. */
	void ResolveDisplayIcon(FCommonUIInputActionDisplay& Display)
	{
		Display.bHasIcon = Display.DisplayedKey.IsValid()
			&& UCommonInputPlatformSettings::Get()->TryGetInputBrush(Display.Icon, Display.DisplayedKey, Display.InputType, Display.GamepadName);
		if (!Display.bHasIcon)
		{
			Display.Icon = *FStyleDefaults::GetNoBrush();
		}
	}
}

// ---- Snapshots ----

TArray<FCommonUITreeSnapshot> UCommonUIDebuggerSubsystem::GetActivatableTree(int32 LocalPlayerIndex, bool bIncludeFullDump) const
{
	TArray<int32> PlayerIndices;
	FString Error;
	if (!CommonUIQuery::ResolvePlayerIndices(LocalPlayerIndex, PlayerIndices, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	TArray<FCommonUITreeSnapshot> Snapshots;
	for (int32 PlayerIndex : PlayerIndices)
	{
		FCommonUITreeSnapshot Snapshot = CommonUIQuery::BuildTreeSnapshot(PlayerIndex, bIncludeFullDump, Error);
		if (!Error.IsEmpty())
		{
			UKismetSystemLibrary::RaiseScriptError(Error);
			return {};
		}
		Snapshots.Add(MoveTemp(Snapshot));
	}
	return Snapshots;
}

TArray<FCommonUIInputRoutingState> UCommonUIDebuggerSubsystem::GetInputRoutingState(int32 LocalPlayerIndex) const
{
	TArray<int32> PlayerIndices;
	FString Error;
	if (!CommonUIQuery::ResolvePlayerIndices(LocalPlayerIndex, PlayerIndices, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	TArray<FCommonUIInputRoutingState> States;
	for (int32 PlayerIndex : PlayerIndices)
	{
		FCommonUIInputRoutingState State = CommonUIQuery::BuildInputRoutingState(PlayerIndex, Error);
		if (!Error.IsEmpty())
		{
			UKismetSystemLibrary::RaiseScriptError(Error);
			return {};
		}
		States.Add(MoveTemp(State));
	}
	return States;
}

FCommonUIFocusState UCommonUIDebuggerSubsystem::GetFocusState(int32 LocalPlayerIndex) const
{
	FString Error;
	FCommonUIFocusState FocusState = CommonUIQuery::BuildFocusState(LocalPlayerIndex, Error);
	if (!Error.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return FCommonUIFocusState();
	}
	return FocusState;
}

TArray<FCommonUIActionBindingInfo> UCommonUIDebuggerSubsystem::GetActionBindings(int32 LocalPlayerIndex) const
{
	TArray<int32> PlayerIndices;
	FString Error;
	if (!CommonUIQuery::ResolvePlayerIndices(LocalPlayerIndex, PlayerIndices, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	TArray<FCommonUIActionBindingInfo> Bindings;
	for (int32 PlayerIndex : PlayerIndices)
	{
		if (!CommonUIQuery::GatherActionBindings(PlayerIndex, Bindings, Error))
		{
			UKismetSystemLibrary::RaiseScriptError(Error);
			return {};
		}
	}
	return Bindings;
}

// ---- Event log ----

void UCommonUIDebuggerSubsystem::StartEventLogging(bool bCaptureCallstacks, int32 BufferSize)
{
	using namespace UE::CommonUIDebugging::Private;

	if (BufferSize <= 0)
	{
		RaiseDebuggerError(TEXT("StartEventLogging"), FString::Printf(TEXT("BufferSize must be at least 1, got %d."), BufferSize));
		return;
	}

	if (BufferSize > CommonUIDebuggingTypes::MaxEventBufferSize)
	{
		RaiseDebuggerError(TEXT("StartEventLogging"), FString::Printf(TEXT("BufferSize can be at most %d, got %d."),
			CommonUIDebuggingTypes::MaxEventBufferSize, BufferSize));
		return;
	}

	FCommonUIEventLoggerConfig Config;
	Config.bCaptureCallstacks = bCaptureCallstacks;
	Config.BufferSize = BufferSize;
	FCommonUIEventLogger::Get().Start(Config);
	UE_LOGF(LogCommonUIDebugging, Log, "Event logging started (buffer=%d, callstacks=%ls)", BufferSize,
		bCaptureCallstacks ? TEXT("on") : TEXT("off"));
}

void UCommonUIDebuggerSubsystem::StopEventLogging()
{
	FCommonUIEventLogger::Get().Stop();
}

void UCommonUIDebuggerSubsystem::ClearEventLog()
{
	FCommonUIEventLogger::Get().Clear();
}

FCommonUIEventLoggerStatus UCommonUIDebuggerSubsystem::GetEventLoggingStatus() const
{
	return FCommonUIEventLogger::Get().GetStatus();
}

TArray<FCommonUIEvent> UCommonUIDebuggerSubsystem::GetLoggedEvents(const FString& WidgetNameFilter, const FString& EventTypeFilter,
	int32 LocalPlayerIndex, int32 MaxCount, bool bIncludeCallstacks) const
{
	using namespace UE::CommonUIDebugging::Private;

	FString TypeFilter;
	if (!ValidateEventTypeFilter(TEXT("GetLoggedEvents"), EventTypeFilter, TypeFilter))
	{
		return {};
	}

	FCommonUIPlayerId FilterPlayerId;
	if (!ResolveEventFilterPlayer(TEXT("GetLoggedEvents"), LocalPlayerIndex, FilterPlayerId))
	{
		return {};
	}

	TArray<FCommonUIEvent> All;
	FCommonUIEventLogger::Get().GetEventsNewestFirst(All);

	TArray<FCommonUIEvent> Matched;
	for (FCommonUIEvent& Event : All)
	{
		if (!EventMatchesFilters(Event, WidgetNameFilter, TypeFilter, FilterPlayerId))
		{
			continue;
		}

		if (bIncludeCallstacks)
		{
			CommonUISymbolication::SymbolicateInPlace(Event);
		}
		else
		{
			// Captured addresses are not reflected, so only symbolicated names would reach the caller anyway
			Event.Callstack.Reset();
		}

		Matched.Add(MoveTemp(Event));
		if (MaxCount > 0 && Matched.Num() >= MaxCount)
		{
			break;
		}
	}
	return Matched;
}

TArray<FCommonUIEvent> UCommonUIDebuggerSubsystem::GetEventTimeline(int32 MaxCount, const FString& EventTypeFilter, int32 LocalPlayerIndex) const
{
	using namespace UE::CommonUIDebugging::Private;

	FString TypeFilter;
	if (!ValidateEventTypeFilter(TEXT("GetEventTimeline"), EventTypeFilter, TypeFilter))
	{
		return {};
	}

	FCommonUIPlayerId FilterPlayerId;
	if (!ResolveEventFilterPlayer(TEXT("GetEventTimeline"), LocalPlayerIndex, FilterPlayerId))
	{
		return {};
	}

	TArray<FCommonUIEvent> All;
	FCommonUIEventLogger::Get().GetEventsNewestFirst(All);

	TArray<FCommonUIEvent> Entries;
	for (FCommonUIEvent& Event : All)
	{
		if (!EventMatchesFilters(Event, FString(), TypeFilter, FilterPlayerId))
		{
			continue;
		}

		// The digest never symbolicates, so it drops the frames rather than imply it carries them
		Event.Callstack.Reset();

		Entries.Add(MoveTemp(Event));
		if (MaxCount > 0 && Entries.Num() >= MaxCount)
		{
			break;
		}
	}

	// MaxCount keeps the most recent entries, so the window is cut newest-first and only then put in reading order
	Algo::Reverse(Entries);
	return Entries;
}

// ---- Control ----

void UCommonUIDebuggerSubsystem::ActivateWidget(const FString& WidgetName, int32 LocalPlayerIndex)
{
	FString Error;
	UCommonActivatableWidget* Widget = CommonUIQuery::FindLiveActivatableWidget(WidgetName, LocalPlayerIndex,
		ECommonUIActivationRequirement::MustBeInactive, Error);
	if (!Widget)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return;
	}

	Widget->ActivateWidget();
	UE_LOGF(LogCommonUIDebugging, Log, "Activated %ls (%ls)", *Widget->GetName(), *Widget->GetClass()->GetName());
}

void UCommonUIDebuggerSubsystem::DeactivateWidget(const FString& WidgetName, int32 LocalPlayerIndex)
{
	FString Error;
	UCommonActivatableWidget* Widget = CommonUIQuery::FindLiveActivatableWidget(WidgetName, LocalPlayerIndex,
		ECommonUIActivationRequirement::MustBeActive, Error);
	if (!Widget)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return;
	}

	Widget->DeactivateWidget();
	UE_LOGF(LogCommonUIDebugging, Log, "Deactivated %ls (%ls)", *Widget->GetName(), *Widget->GetClass()->GetName());
}

void UCommonUIDebuggerSubsystem::RefreshActiveRootFocus(int32 LocalPlayerIndex)
{
	FString Error;
	UCommonUIActionRouterBase* Router = CommonUIQuery::FindRouterForPlayer(LocalPlayerIndex, Error);
	if (!Router)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return;
	}

	Router->RefreshActiveRootFocus();
}

void UCommonUIDebuggerSubsystem::SetInputTypeLock(ECommonInputType InputType, const FString& Reason, int32 LocalPlayerIndex)
{
	using namespace UE::CommonUIDebugging::Private;

	if (InputType == ECommonInputType::Count)
	{
		RaiseDebuggerError(TEXT("SetInputTypeLock"), FString::Printf(TEXT("InputType Count is not an input type. Valid values: %s."),
			*CommonUIQuery::AllInputTypeNames()));
		return;
	}

	if (Reason.IsEmpty())
	{
		RaiseDebuggerError(TEXT("SetInputTypeLock"),
			TEXT("Reason is empty. The lock is keyed by reason, so RemoveInputTypeLock could not address it."));
		return;
	}

	FString Error;
	UCommonInputSubsystem* InputSubsystem = CommonUIQuery::FindInputSubsystemForPlayer(LocalPlayerIndex, Error);
	if (!InputSubsystem)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return;
	}

	const FName ReasonName(*Reason);
	TOptional<ECommonInputType> PreviousInputType;
	if (const ECommonInputType* PreviousLock = InputSubsystem->GetCurrentInputLocks().Find(ReasonName))
	{
		PreviousInputType = *PreviousLock;
	}
	InputSubsystem->AddOrRemoveInputTypeLock(ReasonName, InputType, /*bAddLock=*/true);

	// AddOrRemoveInputTypeLock removes the reason's lock instead when the platform does not support the type
	if (!InputSubsystem->GetCurrentInputLocks().Contains(ReasonName))
	{
		if (PreviousInputType.IsSet())
		{
			InputSubsystem->AddOrRemoveInputTypeLock(ReasonName, PreviousInputType.GetValue(), /*bAddLock=*/true);
		}
		RaiseDebuggerError(TEXT("SetInputTypeLock"),
			FString::Printf(TEXT("This platform does not support input type '%s', so the lock was rejected."),
			*CommonUIQuery::InputTypeToString(InputType)));
		return;
	}

	UE_LOGF(LogCommonUIDebugging, Log, "Locked input type to %ls for player %d (reason '%ls')", *CommonUIQuery::InputTypeToString(InputType),
		LocalPlayerIndex, *Reason);
}

void UCommonUIDebuggerSubsystem::RemoveInputTypeLock(const FString& Reason, int32 LocalPlayerIndex)
{
	using namespace UE::CommonUIDebugging::Private;

	FString Error;
	UCommonInputSubsystem* InputSubsystem = CommonUIQuery::FindInputSubsystemForPlayer(LocalPlayerIndex, Error);
	if (!InputSubsystem)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return;
	}

	// Silently removing a lock that was never added would hide a mistyped reason
	const FName ReasonName(*Reason);
	if (!InputSubsystem->GetCurrentInputLocks().Contains(ReasonName))
	{
		RaiseDebuggerError(TEXT("RemoveInputTypeLock"),
			FString::Printf(TEXT("Player %d holds no input type lock with reason '%s'. Call GetInputTypeLocks to list the active locks."),
			LocalPlayerIndex, *Reason));
		return;
	}

	// The input type argument is ignored on removal; the reason is the whole key
	InputSubsystem->AddOrRemoveInputTypeLock(ReasonName, ECommonInputType::Count, /*bAddLock=*/false);
	UE_LOGF(LogCommonUIDebugging, Log, "Removed input type lock '%ls' for player %d", *Reason, LocalPlayerIndex);
}

TArray<FCommonUIInputTypeLock> UCommonUIDebuggerSubsystem::GetInputTypeLocks(int32 LocalPlayerIndex) const
{
	FString Error;
	const UCommonInputSubsystem* InputSubsystem = CommonUIQuery::FindInputSubsystemForPlayer(LocalPlayerIndex, Error);
	if (!InputSubsystem)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	TArray<FCommonUIInputTypeLock> Locks;
	for (const TPair<FName, ECommonInputType>& Lock : InputSubsystem->GetCurrentInputLocks())
	{
		FCommonUIInputTypeLock& Entry = Locks.AddDefaulted_GetRef();
		Entry.Reason = Lock.Key;
		Entry.InputType = Lock.Value;
	}
	return Locks;
}

// ---- Visualization ----

void UCommonUIDebuggerSubsystem::SetTreeVisualization(bool bEnabled, bool bIncludeInactive, bool bShowLabels, bool bLeafmostOnly, bool bShowLegend)
{
	FCommonUITreeVisualizer& Visualizer = FCommonUITreeVisualizer::Get();
	if (!bEnabled)
	{
		Visualizer.Disable();
		return;
	}

	FCommonUIVisualizerConfig Config;
	Config.bIncludeInactive = bIncludeInactive;
	Config.bShowLabels = bShowLabels;
	Config.bLeafmostOnly = bLeafmostOnly;
	Config.bShowLegend = bShowLegend;

	FString Error;
	// No instance of its own to mean, so the whole session: every client window gets an overlay
	if (!Visualizer.Enable(/*TargetWorld=*/nullptr, Config, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
	}
}

bool UCommonUIDebuggerSubsystem::IsTreeVisualizationEnabled() const
{
	return FCommonUITreeVisualizer::Get().IsEnabled();
}

// ---- Input ----

FCommonUIInputActionDisplay UCommonUIDebuggerSubsystem::GetInputActionDisplay(const UInputAction* InputAction, ECommonInputType InputType,
	FName GamepadName, int32 LocalPlayerIndex) const
{
	using namespace UE::CommonUIDebugging::Private;
	const TCHAR* FunctionName = TEXT("GetInputActionDisplay");

	// UEFN: an action a user cannot see is reported as missing; transient actions have no folder to check
	if (!InputAction
		|| (InputAction->GetPackage() != GetTransientPackage()
			&& AssetScriptingUtils::GetAssetAccess(*InputAction, /*bRequireWritable=*/false) != AssetScriptingUtils::EAssetAccess::Allowed))
	{
		RaiseDebuggerError(FunctionName,
			TEXT("InputAction is null or not visible. Pass an Enhanced Input action asset, e.g. /Game/Input/IA_Back.IA_Back."));
		return {};
	}

	if (!ValidateDisplayInputType(FunctionName, InputType, GamepadName))
	{
		return {};
	}

	if (!CommonUI::IsEnhancedInputSupportEnabled())
	{
		RaiseDebuggerError(FunctionName,
			TEXT("Enhanced Input support is off in the Common Input settings, so CommonUI shows no Enhanced Input action."));
		return {};
	}

	FString Error;
	const UCommonInputSubsystem* InputSubsystem = CommonUIQuery::FindInputSubsystemForPlayer(LocalPlayerIndex, Error);
	if (!InputSubsystem)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	// The action widget's icon lookups, for the given input type and gamepad instead of the player's
	const ULocalPlayer* LocalPlayer = InputSubsystem->GetLocalPlayer();
	FCommonUIInputActionDisplay Display;
	Display.InputType = InputType;
	Display.GamepadName = GamepadName.IsNone() ? InputSubsystem->GetCurrentGamepadName() : GamepadName;
	Display.DisplayText = InputAction->ActionDescription;
	CommonUI::GetEnhancedInputActionKeys(LocalPlayer, InputAction, Display.MappedKeys);
	Display.DisplayedKey = CommonUI::GetFirstKeyForInputType(LocalPlayer, InputType, InputAction);
	ResolveDisplayIcon(Display);
	return Display;
}

FCommonUIInputActionDisplay UCommonUIDebuggerSubsystem::GetInputActionDisplayForRow(const FDataTableRowHandle& InputActionRow,
	ECommonInputType InputType, FName GamepadName, int32 LocalPlayerIndex) const
{
	using namespace UE::CommonUIDebugging::Private;
	const TCHAR* FunctionName = TEXT("GetInputActionDisplayForRow");

	// UEFN: a table a user cannot see is reported as missing; transient tables have no folder to check
	const UDataTable* DataTable = InputActionRow.DataTable;
	if (!DataTable
		|| (DataTable->GetPackage() != GetTransientPackage()
			&& AssetScriptingUtils::GetAssetAccess(*DataTable, /*bRequireWritable=*/false) != AssetScriptingUtils::EAssetAccess::Allowed))
	{
		RaiseDebuggerError(FunctionName, TEXT("The row's DataTable is null or not visible. Pass a data table of CommonUI input actions."));
		return {};
	}

	// FindRow logs an error for a table without a row struct
	const UScriptStruct* RowStruct = DataTable->GetRowStruct();
	if (!RowStruct || !RowStruct->IsChildOf(FCommonInputActionDataBase::StaticStruct()))
	{
		RaiseDebuggerError(FunctionName, FString::Printf(TEXT("DataTable %s has row struct %s. Pass a table of CommonInputActionDataBase rows."),
			*DataTable->GetPathName(), RowStruct ? *RowStruct->GetName() : TEXT("None")));
		return {};
	}

	const FCommonInputActionDataBase* InputActionData = DataTable->FindRow<FCommonInputActionDataBase>(InputActionRow.RowName, FunctionName,
		/*bWarnIfRowMissing=*/false);
	if (!InputActionData)
	{
		RaiseDebuggerError(FunctionName, FString::Printf(TEXT("DataTable %s has no row '%s'."), *DataTable->GetPathName(),
			*InputActionRow.RowName.ToString()));
		return {};
	}

	if (!ValidateDisplayInputType(FunctionName, InputType, GamepadName))
	{
		return {};
	}

	FString Error;
	const UCommonInputSubsystem* InputSubsystem = CommonUIQuery::FindInputSubsystemForPlayer(LocalPlayerIndex, Error);
	if (!InputSubsystem)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	FCommonUIInputActionDisplay Display;
	Display.InputType = InputType;
	Display.GamepadName = GamepadName.IsNone() ? InputSubsystem->GetCurrentGamepadName() : GamepadName;
	Display.DisplayText = InputActionData->DisplayName;
	for (const ECommonInputType KeyInputType : { ECommonInputType::MouseAndKeyboard, ECommonInputType::Gamepad, ECommonInputType::Touch })
	{
		for (const FKey& Key : InputActionData->GetInputTypeInfo(KeyInputType, Display.GamepadName).GetAllKeys())
		{
			if (Key.IsValid())
			{
				Display.MappedKeys.AddUnique(Key);
			}
		}
	}
	Display.DisplayedKey = InputActionData->GetInputTypeInfo(InputType, Display.GamepadName).GetKey();
	ResolveDisplayIcon(Display);
	return Display;
}

FKey UCommonUIDebuggerSubsystem::TriggerUIAction(FName ActionName, int32 LocalPlayerIndex)
{
	using namespace UE::CommonUIDebugging::Private;
	const TCHAR* FunctionName = TEXT("TriggerUIAction");

	FString Error;
	UCommonUIActionRouterBase* Router = CommonUIQuery::FindRouterForPlayer(LocalPlayerIndex, Error);
	if (!Router)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return FKey();
	}

	FDebuggerUIAction Action;
	if (!ResolveDebuggerUIAction(*Router, ActionName, LocalPlayerIndex, Action, Error))
	{
		RaiseDebuggerError(FunctionName, Error);
		return FKey();
	}

	// The tap's release would end a hold already in progress on the same key
	if (IsDebuggerKeyHeld(*Router, Action.Key, PendingHolds))
	{
		RaiseDebuggerError(FunctionName,
			FString::Printf(TEXT("%s is already held down, by the player or by a HoldUIActionAsync call that has not finished."),
			*Action.Key.ToString()));
		return FKey();
	}

	const ERouteUIInputResult PressResult = Router->ProcessInput(Action.Key, IE_Pressed);
	const ERouteUIInputResult ReleaseResult = Router->ProcessInput(Action.Key, IE_Released);

	// A binding fires on its press or on its release, and one that does not consume its key fires unreported
	if (Action.bConsumesInput && PressResult != ERouteUIInputResult::Handled && ReleaseResult != ERouteUIInputResult::Handled)
	{
		RaiseDebuggerError(FunctionName, DescribeUnhandledUIActionKey(Action.Key, ActionName));
		return FKey();
	}
	return Action.Key;
}

UAsyncFunctionResultVoid* UCommonUIDebuggerSubsystem::HoldUIActionAsync(FName ActionName, float HoldSeconds, int32 LocalPlayerIndex)
{
	using namespace UE::CommonUIDebugging::Private;
	const TCHAR* FunctionName = TEXT("HoldUIActionAsync");

	if (!FMath::IsFinite(HoldSeconds) || HoldSeconds < 0.f)
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UAsyncFunctionResultVoid>(FormatDebuggerError(FunctionName,
			FString::Printf(TEXT("HoldSeconds must be 0 or more, got %g."), HoldSeconds)));
	}

	FString Error;
	UCommonUIActionRouterBase* Router = CommonUIQuery::FindRouterForPlayer(LocalPlayerIndex, Error);
	if (!Router)
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UAsyncFunctionResultVoid>(Error);
	}

	FDebuggerUIAction Action;
	if (!ResolveDebuggerUIAction(*Router, ActionName, LocalPlayerIndex, Action, Error))
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UAsyncFunctionResultVoid>(FormatDebuggerError(FunctionName, Error));
	}

	if (HoldSeconds == 0.f && Action.HoldTime <= 0.f)
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UAsyncFunctionResultVoid>(FormatDebuggerError(FunctionName,
			FString::Printf(TEXT("'%s' is not a hold action. Pass HoldSeconds to hold its key anyway, or call TriggerUIAction."),
				*ActionName.ToString())));
	}

	if (IsDebuggerKeyHeld(*Router, Action.Key, PendingHolds))
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UAsyncFunctionResultVoid>(FormatDebuggerError(FunctionName,
			FString::Printf(TEXT("%s is already held down, by the player or by an earlier call that has not finished."), *Action.Key.ToString())));
	}

	UAsyncFunctionResultVoid* Result = NewObject<UAsyncFunctionResultVoid>();
	const bool bPressHandled = Router->ProcessInput(Action.Key, IE_Pressed) == ERouteUIInputResult::Handled;

	FCommonUIPendingHold& Hold = PendingHolds.AddDefaulted_GetRef();
	Hold.Result = Result;
	Hold.Router = Router;
	Hold.ActionName = ActionName;
	Hold.Key = Action.Key;
	Hold.ReleaseTime = FPlatformTime::Seconds() + (HoldSeconds > 0.f ? HoldSeconds : Action.HoldTime);
	Hold.bPressHandled = bPressHandled;
	Hold.bConsumesInput = Action.bConsumesInput;

	if (!HoldTickerHandle.IsValid())
	{
		HoldTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UCommonUIDebuggerSubsystem::TickPendingHolds));
	}
	if (!EndPIEHandle.IsValid())
	{
		EndPIEHandle = UE::Editor::PIE::OnEnd.AddUObject(this, &UCommonUIDebuggerSubsystem::HandleEndPIE);
	}
	return Result;
}

FCommonUIAnalogCursorState UCommonUIDebuggerSubsystem::GetAnalogCursorState(int32 LocalPlayerIndex) const
{
	using namespace UE::CommonUIDebugging::Private;

	FString Error;
	const UCommonUIActionRouterBase* Router = CommonUIQuery::FindRouterForPlayer(LocalPlayerIndex, Error);
	if (!Router)
	{
		UKismetSystemLibrary::RaiseScriptError(Error);
		return {};
	}

	const TSharedPtr<FCommonAnalogCursor> AnalogCursor = Router->GetCommonAnalogCursor();
	const TSharedPtr<FSlateUser> SlateUser = AnalogCursor && FSlateApplication::IsInitialized()
		? FSlateApplication::Get().GetUser(AnalogCursor->GetOwnerUserIndex())
		: nullptr;
	if (!SlateUser)
	{
		RaiseDebuggerError(TEXT("GetAnalogCursorState"),
			FString::Printf(TEXT("Local player %d has no CommonUI analog cursor with a Slate user to read."), LocalPlayerIndex));
		return {};
	}

	FCommonUIAnalogCursorState State;
	State.LocalPlayerIndex = LocalPlayerIndex;
	State.bVirtualPointerEnabled = AnalogCursor->IsVirtualPointerEnabled();
	State.bUsingVirtualPointer = AnalogCursor->IsUsingVirtualPointer();
	State.bUsingFakeTouch = AnalogCursor->IsUsingFakeTouch();
	State.bAnalogMovementEnabled = AnalogCursor->IsAnalogMovementEnabled();
	State.bFollowsFocus = AnalogCursor->IsCursorLinkedToFocus();
	State.bCursorVisible = SlateUser->IsCursorVisible();

	const FVector2f CursorPosition = SlateUser->GetCursorPosition();
	State.ScreenPosition = FVector2D(CursorPosition);
	if (const ULocalPlayer* LocalPlayer = Router->GetLocalPlayer())
	{
		State.ViewportPosition = FVector2D(UWidgetLayoutLibrary::GetViewportWidgetGeometry(LocalPlayer->GetWorld()).AbsoluteToLocal(CursorPosition));
	}

	const FWeakWidgetPath WidgetsUnderCursor = SlateUser->GetLastWidgetsUnderCursor();
	if (WidgetsUnderCursor.IsValid())
	{
		State.HoveredWidget = CommonUIQuery::GetFocusedWidgetDebugName(WidgetsUnderCursor.GetLastWidget().Pin());
	}
	// The cursor keeps its last target after it stops following focus
	if (State.bFollowsFocus)
	{
		State.CursorTarget = CommonUIQuery::GetFocusedWidgetDebugName(AnalogCursor->GetLastCursorTarget().Pin());
	}
	return State;
}

// ---- Lifetime ----

void UCommonUIDebuggerSubsystem::Deinitialize()
{
	FailPendingHolds(UE::CommonUIDebugging::Private::FormatDebuggerError(TEXT("HoldUIActionAsync"), TEXT("the editor is shutting down.")));
	UE::Editor::PIE::OnEnd.Remove(EndPIEHandle);
	EndPIEHandle.Reset();

	Super::Deinitialize();
}

UObject* UCommonUIDebuggerSubsystem::ResolveToolDispatchTarget() const
{
	return GEditor ? GEditor->GetEditorSubsystem<UCommonUIDebuggerSubsystem>() : nullptr;
}

bool UCommonUIDebuggerSubsystem::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}

bool UCommonUIDebuggerSubsystem::TickPendingHolds(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();

	// Completing a result runs script callbacks, which may start new holds, so complete them after the sweep
	TArray<TPair<TObjectPtr<UAsyncFunctionResultVoid>, FString>> Finished;
	for (int32 Index = PendingHolds.Num() - 1; Index >= 0; --Index)
	{
		FCommonUIPendingHold& PendingHold = PendingHolds[Index];
		UCommonUIActionRouterBase* Router = PendingHold.Router.Get();
		// A Python cancel completes the result, a tool call cancel only flags it
		const bool bCanceled = !PendingHold.Result || PendingHold.Result->bIsComplete || PendingHold.Result->IsCanceled();
		// Two frames past the hold time, so the router has advanced the hold to its end
		const bool bReleaseDue = Now >= PendingHold.ReleaseTime && ++PendingHold.TicksPastRelease >= 2;
		if (Router && !bCanceled && !bReleaseDue)
		{
			continue;
		}

		// Removed before the release, whose action may run script that starts another hold
		const FCommonUIPendingHold Hold = PendingHold;
		PendingHolds.RemoveAt(Index);
		if (!Router)
		{
			Finished.Emplace(Hold.Result, UE::CommonUIDebugging::Private::FormatDebuggerError(TEXT("HoldUIActionAsync"),
				TEXT("the player's CommonUI router went away before the release.")));
			continue;
		}

		const bool bReleaseHandled = Router->ProcessInput(Hold.Key, IE_Released) == ERouteUIInputResult::Handled;
		if (bCanceled)
		{
			Finished.Emplace(Hold.Result, UE::AsyncFunctionResult::CancelError);
		}
		else if (Hold.bConsumesInput && !Hold.bPressHandled && !bReleaseHandled)
		{
			Finished.Emplace(Hold.Result, UE::CommonUIDebugging::Private::FormatDebuggerError(TEXT("HoldUIActionAsync"),
				UE::CommonUIDebugging::Private::DescribeUnhandledUIActionKey(Hold.Key, Hold.ActionName)));
		}
		else
		{
			Finished.Emplace(Hold.Result, FString());
		}
	}

	for (const TPair<TObjectPtr<UAsyncFunctionResultVoid>, FString>& Hold : Finished)
	{
		if (!Hold.Key || Hold.Key->bIsComplete)
		{
			continue;
		}
		if (Hold.Value.IsEmpty())
		{
			Hold.Key->SetCompleted();
		}
		else
		{
			Hold.Key->SetError(Hold.Value);
		}
	}

	if (PendingHolds.IsEmpty())
	{
		HoldTickerHandle.Reset();
		return false;
	}
	return true;
}

void UCommonUIDebuggerSubsystem::HandleEndPIE(bool bIsSimulating)
{
	FailPendingHolds(UE::CommonUIDebugging::Private::FormatDebuggerError(TEXT("HoldUIActionAsync"), TEXT("PIE ended before the release.")));
}

void UCommonUIDebuggerSubsystem::FailPendingHolds(const FString& Reason)
{
	FTSTicker::RemoveTicker(HoldTickerHandle);
	HoldTickerHandle.Reset();

	const TArray<FCommonUIPendingHold> Holds = MoveTemp(PendingHolds);
	PendingHolds.Reset();
	for (const FCommonUIPendingHold& Hold : Holds)
	{
		if (UCommonUIActionRouterBase* Router = Hold.Router.Get())
		{
			Router->ProcessInput(Hold.Key, IE_Released);
		}
		if (Hold.Result && !Hold.Result->bIsComplete)
		{
			Hold.Result->SetError(Reason);
		}
	}
}
