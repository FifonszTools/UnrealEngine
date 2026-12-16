// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CommonInputTypeEnum.h"
#include "CommonUIDebuggingTypes.h"
#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Engine/DataTable.h"
#include "InputCoreTypes.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/WeakObjectPtr.h"

#include "CommonUIDebuggerSubsystem.generated.h"

class UAsyncFunctionResultVoid;
class UCommonUIActionRouterBase;
class UInputAction;

/** A key HoldUIActionAsync holds down until its release time. */
USTRUCT()
struct FCommonUIPendingHold
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TObjectPtr<UAsyncFunctionResultVoid> Result;

	TWeakObjectPtr<UCommonUIActionRouterBase> Router;
	FName ActionName;
	FKey Key;
	double ReleaseTime = 0.0;
	int32 TicksPastRelease = 0;
	bool bPressHandled = false;
	bool bConsumesInput = true;
};

/**
 * Debugs CommonUI in PIE: each local player's activatable tree, input routing, focus, action bindings and input type
 * locks, the activation and routing event log, the in-viewport overlay, the key and icon an input action shows, UI
 * actions fired by name, and the analog cursor. LocalPlayerIndex numbers players across the whole PIE session, so a
 * two-client session has players 0 and 1. Everything but the event log and the overlay switch needs a PIE session.
 */
UCLASS()
class UCommonUIDebuggerSubsystem : public UEditorSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:
	// ---- Snapshots ----

	/**
	 * Snapshot of the CommonUI activatable tree: root nodes, action-domain roots with children and bindings, active
	 * root, leafmost active widget, every node at full depth, and optionally the indented tree dump text.
	 * @param LocalPlayerIndex -1 = all local players (one snapshot each).
	 * @param bIncludeFullDump Include the full-depth tree text (as the CommonUI.DumpActivatableTree console command prints it).
	 * @return One snapshot per matching player. Raises when there is no PIE session, or when LocalPlayerIndex names a
	 *         player with no CommonUI action router.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Snapshot")
	TArray<FCommonUITreeSnapshot> GetActivatableTree(int32 LocalPlayerIndex = -1, bool bIncludeFullDump = true) const;

	/**
	 * Everything governing whether input reaches game vs UI for a player: active input mode and config (mouse
	 * capture/lock, move/look ignore), the viewport and player controller flags that can block input regardless of
	 * CommonUI state, current input device type, input type locks, held keys, leafmost widget, and current Slate focus.
	 * @param LocalPlayerIndex -1 = all local players.
	 * @return One state per matching player. Raises when there is no PIE session, or when LocalPlayerIndex names a
	 *         player with no CommonUI action router.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Snapshot")
	TArray<FCommonUIInputRoutingState> GetInputRoutingState(int32 LocalPlayerIndex = -1) const;

	/**
	 * Where Slate focus actually is for a player and where CommonUI intends it to be: the focused Slate widget, its UMG
	 * and owning-activatable identity, the leafmost widget's desired focus target, and whether focus sits inside the
	 * active root and the leafmost hierarchy.
	 * @return That player's focus state. Raises when there is no PIE session or the player has no CommonUI action router.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Snapshot")
	FCommonUIFocusState GetFocusState(int32 LocalPlayerIndex = 0) const;

	/**
	 * All UI action bindings currently active (reachable by input) for a player. ActionName is what TriggerUIAction
	 * and HoldUIActionAsync take.
	 * @param LocalPlayerIndex -1 = all local players.
	 * @return The active bindings across the matching players; empty when they hold none. Raises when there is no PIE
	 *         session, or when LocalPlayerIndex names a player with no CommonUI action router.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Snapshot")
	TArray<FCommonUIActionBindingInfo> GetActionBindings(int32 LocalPlayerIndex = -1) const;

	// ---- Event log ----

	/**
	 * Begins logging CommonUI events (widget activation/deactivation/rebuild, input mode/config changes, input method
	 * changes, container displayed-widget/transition changes, focus redirects) into an in-memory ring buffer, the one
	 * the CommonUI Event Log tab shows. Restarting clears the buffer. Works with or without PIE.
	 * @param bCaptureCallstacks Capture a C++ callstack on each Activated/Deactivated event; heavier.
	 * @param BufferSize Ring buffer capacity, 1 to 1048576; the oldest events drop when it is full. Raises outside that
	 *        range and leaves the event logger untouched.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|EventLog")
	void StartEventLogging(bool bCaptureCallstacks = false, int32 BufferSize = 8192);

	/** Stops logging; the buffer is kept for querying. Does nothing when not logging. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|EventLog")
	void StopEventLogging();

	/** Discards every logged event; logging keeps running if it was. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|EventLog")
	void ClearEventLog();

	/** The logger's state: on/off, event count, dropped count, time span, subscribed players. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|EventLog")
	FCommonUIEventLoggerStatus GetEventLoggingStatus() const;

	/**
	 * Logged events, filtered.
	 * @param WidgetNameFilter Case-insensitive substring matched against widget name and class. Empty = all.
	 * @param EventTypeFilter One of Activated/Deactivated/WidgetRebuilt/InputModeChanged/InputConfigChanged/
	 *        InputMethodChanged/DisplayedWidgetChanged/TransitioningChanged/FocusRedirected. Empty = all; anything else
	 *        raises, listing the accepted values.
	 * @param LocalPlayerIndex -1 = all players.
	 * @param MaxCount Maximum events to return; 0 or less = unlimited.
	 * @param bIncludeCallstacks Symbolicate and include captured callstacks (slow; only for small result sets).
	 * @return The matching events, newest first. Empty when nothing was logged or nothing matched.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|EventLog")
	TArray<FCommonUIEvent> GetLoggedEvents(const FString& WidgetNameFilter = TEXT(""), const FString& EventTypeFilter = TEXT(""),
		int32 LocalPlayerIndex = -1, int32 MaxCount = 50, bool bIncludeCallstacks = false) const;

	/**
	 * Chronological digest of logged events, oldest first. Never carries callstacks; use GetLoggedEvents for those.
	 * @param MaxCount Maximum entries, taken from the most recent; 0 or less = unlimited.
	 * @param EventTypeFilter Same values as GetLoggedEvents. Empty = all; anything else raises, listing the accepted values.
	 * @param LocalPlayerIndex -1 = all players.
	 * @return The matching entries, oldest first. Empty when nothing was logged or nothing matched.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|EventLog")
	TArray<FCommonUIEvent> GetEventTimeline(int32 MaxCount = 200, const FString& EventTypeFilter = TEXT(""), int32 LocalPlayerIndex = -1) const;

	// ---- Control ----

	/**
	 * Activates a live activatable widget, as if the game had activated it. Not undoable.
	 * @param WidgetName Case-insensitive substring of the widget's object name or class name. Must resolve to exactly
	 *        one live inactive widget in the PIE session; when several match, the error lists them, so pass a longer
	 *        or exact name.
	 * @param LocalPlayerIndex Restrict matching to this player's widgets; -1 = any player.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Control")
	void ActivateWidget(const FString& WidgetName, int32 LocalPlayerIndex = -1);

	/**
	 * Deactivates a live activatable widget. Same addressing rules as ActivateWidget, but matches only active widgets.
	 * @param WidgetName Case-insensitive substring of object or class name; must be unambiguous.
	 * @param LocalPlayerIndex Restrict matching to this player's widgets; -1 = any player.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Control")
	void DeactivateWidget(const FString& WidgetName, int32 LocalPlayerIndex = -1);

	/** Asks the player's router to re-apply focus to the active root's desired focus target. Raises when the player has no CommonUI router. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Control")
	void RefreshActiveRootFocus(int32 LocalPlayerIndex = 0);

	/**
	 * Locks the effective input type for a player until the lock is removed. List the locks with GetInputTypeLocks.
	 * @param InputType MouseAndKeyboard, Gamepad or Touch. A type the platform does not support raises rather than
	 *        silently not applying.
	 * @param Reason Lock key; RemoveInputTypeLock must pass the same reason. Must not be empty.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Control")
	void SetInputTypeLock(ECommonInputType InputType, const FString& Reason = TEXT("CommonUIDebugger"), int32 LocalPlayerIndex = 0);

	/** Removes an input type lock added under Reason. Raises when the player holds no lock under that reason. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Control")
	void RemoveInputTypeLock(const FString& Reason = TEXT("CommonUIDebugger"), int32 LocalPlayerIndex = 0);

	/** The input type locks a player holds, from any source. Empty when there are none. Raises when there is no PIE session or no such player. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Control")
	TArray<FCommonUIInputTypeLock> GetInputTypeLocks(int32 LocalPlayerIndex = 0) const;

	// ---- Visualization ----

	/**
	 * Toggles an in-viewport overlay that outlines activatable widgets, color-coded by activation/focus state: green
	 * bold with a black halo = leafmost active node, green dashed = activated in the active-root chain, yellow dashed =
	 * activated outside the active root, dim grey = deactivated (only with bIncludeInactive), cyan = the leafmost
	 * widget's desired focus target, orange = the widget actually holding Slate focus, white dashed = active root
	 * boundary. Outlines are stacked by Slate paint layer, so the widget CommonUI treats as topmost is drawn on top.
	 * Each activatable's label ends in [ActivationFocus] or [NoActivationFocus]; labels of widgets that opt out of
	 * activation focus are drawn in magenta. A legend with the active input mode and type is drawn top-left. The
	 * overlay is hit-test-invisible, so it does not perturb the input being debugged; it is PIE-only and switches off
	 * when PIE ends. A multi-client session gets one overlay per client window, each showing only its own players.
	 * @param bEnabled Turn the overlay on or off. Enabling raises when there is no PIE session or the session has no
	 *        game viewport; disabling never raises.
	 * @param bIncludeInactive Also outline deactivated activatable widgets (dim grey).
	 * @param bShowLabels Draw widget names and state labels next to each outline.
	 * @param bLeafmostOnly Hide every activatable outline except the leafmost active node. Focus outlines are still
	 *        drawn. Overrides bIncludeInactive.
	 * @param bShowLegend Draw the colour key and per-player input mode lines in the top-left corner.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Visualization")
	void SetTreeVisualization(bool bEnabled, bool bIncludeInactive = false, bool bShowLabels = true, bool bLeafmostOnly = false,
		bool bShowLegend = true);

	/** Whether the overlay is on in any PIE window, whether SetTreeVisualization or the console command turned it on. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Visualization")
	bool IsTreeVisualizationEnabled() const;

	// ---- Input ----

	/**
	 * The keys and the icon CommonUI shows for an Enhanced Input action, for any input type and gamepad, without
	 * changing the player's input type: the brush an action widget would draw. Keys come from the player's active
	 * input mapping contexts, so an action no active context maps has no keys and no icon.
	 * @param InputAction The action, e.g. /Game/Input/IA_Back.IA_Back.
	 * @param InputType MouseAndKeyboard, Gamepad or Touch.
	 * @param GamepadName Gamepad whose icons to use for Gamepad, e.g. Generic; None uses the player's current gamepad.
	 * @param LocalPlayerIndex Player whose mapping contexts give the keys.
	 * @return Raises for a null or hidden action, Count, an unknown gamepad, Enhanced Input support turned off in the
	 *         Common Input settings, no PIE session or no such player.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Input")
	FCommonUIInputActionDisplay GetInputActionDisplay(const UInputAction* InputAction, ECommonInputType InputType, FName GamepadName = NAME_None,
		int32 LocalPlayerIndex = 0) const;

	/**
	 * The keys and the icon CommonUI shows for a data-table input action, for any input type and gamepad, without
	 * changing the player's input type. Keys come from the row, with the gamepad's override when the row has one.
	 * @param InputActionRow A row of a data table whose row struct is CommonInputActionDataBase.
	 * @param InputType MouseAndKeyboard, Gamepad or Touch.
	 * @param GamepadName Gamepad whose key override and icons to use for Gamepad; None uses the player's current gamepad.
	 * @return Raises for a null or hidden table, another row struct, a missing row, Count, an unknown gamepad, no PIE
	 *         session or no such player.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Input")
	FCommonUIInputActionDisplay GetInputActionDisplayForRow(const FDataTableRowHandle& InputActionRow, ECommonInputType InputType,
		FName GamepadName = NAME_None, int32 LocalPlayerIndex = 0) const;

	/**
	 * Presses and releases the key of an active CommonUI UI action, as a player tapping it would, so the action fires
	 * through the router's normal routing (reachability, input mode, consumption, Enhanced Input injection). The key is
	 * the action's first key for the player's current input type, else its first key; the player's input type does
	 * not change. A higher-priority binding on the same key fires instead. A hold action only taps: use
	 * HoldUIActionAsync to complete it. Editor key passthrough does not apply, so Escape reaches CommonUI. Not undoable.
	 * @param ActionName An ActionName from GetActionBindings, e.g. IA_UI_GenericBack.
	 * @return The key that was routed. Raises when no active binding of the player has that name, the binding has no
	 *         key, the key is already held down (in Shipping, only a HoldUIActionAsync hold counts), the router handled
	 *         neither the press nor the release of a consuming binding, there is no PIE session or no such player.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Input")
	FKey TriggerUIAction(FName ActionName, int32 LocalPlayerIndex = 0);

	/**
	 * Holds the key of an active CommonUI UI action down, then releases it. The router advances a hold action every
	 * frame and fires it once its hold time is reached; a press action fires on the press. The key is chosen as
	 * TriggerUIAction chooses it. Completes after the release; fails if PIE ends or the editor shuts down first, when
	 * the key is already held down (in Shipping, only a HoldUIActionAsync hold counts), or when the router handled
	 * neither the press nor the release of a consuming binding. Not undoable.
	 * @param ActionName An ActionName from GetActionBindings.
	 * @param HoldSeconds How long to hold, in seconds; the release comes two frames later so the router sees the whole
	 *        hold. 0 uses the action's hold time and fails for an action that is not a hold action.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "CommonUI|Input")
	UAsyncFunctionResultVoid* HoldUIActionAsync(FName ActionName, float HoldSeconds = 0.f, int32 LocalPlayerIndex = 0);

	/**
	 * The CommonUI analog cursor of a player: whether the virtual pointer is on and in use, whether analog movement is
	 * on, whether the cursor follows gamepad focus, where it is and which widget it is over. The cursor
	 * follows focus only on gamepad (or with the virtual pointer) while the game viewport is in the focus path without
	 * mouse capture. Raises when there is no PIE session, or the player has no router or no analog cursor with a Slate user.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "CommonUI|Input")
	FCommonUIAnalogCursorState GetAnalogCursorState(int32 LocalPlayerIndex = 0) const;

	//~ Begin USubsystem
	virtual void Deinitialize() override;
	//~ End USubsystem

	//~ Begin IToolsetProvider
	virtual bool UsesInstanceDispatch() const override { return true; }
	virtual UObject* ResolveToolDispatchTarget() const override;
	virtual bool IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	//~ End IToolsetProvider

private:
	bool TickPendingHolds(float DeltaTime);
	void HandleEndPIE(bool bIsSimulating);

	/** Fails every pending hold, releasing its key when the router is still alive. */
	void FailPendingHolds(const FString& Reason);

	UPROPERTY(Transient)
	TArray<FCommonUIPendingHold> PendingHolds;

	FTSTicker::FDelegateHandle HoldTickerHandle;
	FDelegateHandle EndPIEHandle;
};
