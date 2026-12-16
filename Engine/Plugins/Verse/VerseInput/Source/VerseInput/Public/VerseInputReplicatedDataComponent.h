// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CadenceInputReplicationComponent.h"
#include "Containers/Map.h"
#include "Engine/TimerHandle.h"
#include "EnhancedInputComponent.h"
#include "Input.available_input_devices.gen.h"
#include "Input.screen_orientation.gen.h"
#include "UObject/ObjectKey.h"
#include "Templates/PimplPtr.h"
#include "UObject/SoftObjectPath.h"
#include "VerseInputReplicatedBindingData.h"
#include "VerseInputEventsBase.h"
#include "VerseInputBoundInputActionData.h"
#include "VerseValue.h"

#include "VerseInputReplicatedDataComponent.generated.h"

#define UE_API VERSEINPUT_API

struct FInputActionInstance;
struct FInputDeviceId;
struct FPlatformUserId;
struct FVerseInputClientMappingState;
class APlayerController;
class IPlugin;
class UEnhancedInputLocalPlayerSubsystem;
class UCadencePlayerInput;
class ULocalPlayer;
class UInputMappingContext;
class UVerseReplicatedInputDataComponent;
enum class ECommonInputType : uint8;
enum class EInputDeviceConnectionState : uint8;

/**
 * Struct used for ServerSetAvailableInputDevices RPC. Mirrors verse::available_input_devices field-for-field;
 * the server-side RPC handler copies straight across into the Verse runtime representation.
 */
USTRUCT()
struct FVerseAvailableInputDevices
{
	GENERATED_BODY()

	UPROPERTY()
	bool Gamepad = false;
	UPROPERTY()
	bool Keyboard = false;
	UPROPERTY()
	bool Mouse = false;
	UPROPERTY()
	bool Touch = false;

	bool operator==(const FVerseAvailableInputDevices& Other) const
	{
		return Gamepad  == Other.Gamepad
			&& Keyboard == Other.Keyboard
			&& Mouse    == Other.Mouse
			&& Touch    == Other.Touch;
	}
};

/** Which of a component's input_events the server currently raises an Input Action's input through. */
USTRUCT()
struct FVerseCurrentInputEvents
{
	GENERATED_BODY()

	/** A path, so that an entry names the same action on a client after a Verse Push Changes replaces the loaded asset. */
	UPROPERTY()
	FSoftObjectPath Action;

	/** UVerseInputEventsBase::GetSerial of the input_events. */
	UPROPERTY()
	uint32 Serial = 0;

	bool operator==(const FVerseCurrentInputEvents& Other) const
	{
		return Action == Other.Action && Serial == Other.Serial;
	}
};

namespace verse
{
	class player;

	// C++ binding for the Verse `available_input_devices` struct declared in PlayerInput.native.verse.
	struct available_input_devices
	{
		AVAILABLE_INPUT_DEVICES_BODY()
		bool Gamepad = false;
		bool Keyboard = false;
		bool Mouse = false;
		bool Touch = false;
	};
}

DECLARE_MULTICAST_DELEGATE_OneParam(FOnVerseMappingContextChanged, const UInputMappingContext*)
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnVersePlayerInputCreated, const APlayerController*, UVerseReplicatedInputDataComponent*)

/** One input event of the player a UVerseReplicatedInputDataComponent serves: raised on the server from any source, or executed by the owning client in a forward frame. */
DECLARE_MULTICAST_DELEGATE_FiveParams(FOnVerseInputRaised, UVerseReplicatedInputDataComponent& /*Component*/, const UInputAction* /*Action*/, const FVector& /*Value*/, ETriggerEvent /*TriggerEvent*/, float /*ElapsedTime*/)

/**
* Component responsible for the replication of input data from the client to the server so that Verse code can respond to player input.
* The replication itself is UCadenceInputReplicationComponent's; this component raises the input to Verse.
*
* Verse code only executes on the server (until <predicts>) so there will be noticeable network latency when using input in Verse.
*/
UCLASS(Abstract, MinimalAPI)
class UVerseReplicatedInputDataComponent : public UCadenceInputReplicationComponent
{
	GENERATED_BODY()

public:
	UE_API UVerseReplicatedInputDataComponent();

	/** Client: signal this component's player with one input event another system delivered, such as another player's fanned-out input or the local player's recorded input in a resimulation; never sent to the server. */
	UE_API void Client_SignalExternallyDeliveredInput(const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime);

	/** Server: every input event raised for a component's player, whatever delivered it, broadcast before it is signalled. */
	UE_API static FOnVerseInputRaised& OnServerInputRaised();

	/** Owning client: every input event the local player executed in a forward frame, after it was signalled locally; a resimulated frame does not fire it. */
	UE_API static FOnVerseInputRaised& OnClientInputExecuted();

protected:
	//~ Begin UActorComponent interface
	UE_API virtual void InitializeComponent() override;
	UE_API virtual void UninitializeComponent() override;
	UE_API virtual void OnRegister() override;
	UE_API virtual void RegisterComponentTickFunctions(bool bRegister) override;
	UE_API virtual void TickComponent(float DeltaTime, enum ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	UE_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	//~ End UActorComponent interface

public:
	/**
	* Delegate fired when an IMC is added via Verse code.
	* 
	* Executes only on the client.
	*/
	inline FOnVerseMappingContextChanged& GetOnVerseMappingContextAdded() { return OnVerseMappingContextAdded; }

	/**
	* Delegate fired when an IMC is removed via Verse code.
	* 
	* Executes only on the client.
	*/
	inline FOnVerseMappingContextChanged& GetOnVerseMappingContextRemoved() { return OnVerseMappingContextRemoved; }

	/**
	* Delegate fired when the server resets this component's Verse input state, e.g. when the island's game ends,
	* after every Verse-added IMC has been removed. Bindings are replicated separately and may change before or after it.
	*
	* Executes on the owning client, including a standalone or listen-server host; never on a dedicated server.
	*/
	inline FSimpleMulticastDelegate& GetOnVerseInputStateReset()
	{
		return OnVerseInputStateReset;
	}

	/**
	* Delegate fired when an IMC added via Verse code becomes active, not on every add call.
	*
	* Executes only on the server.
	*/
	inline FOnVerseMappingContextChanged& GetOnServerMappingContextAdded() { return OnServerMappingContextAdded; }

	/**
	* Delegate fired when an IMC added via Verse code stops being active: its last hold is released,
	* or a reset clears it. Not fired for an IMC that was not active, nor when the component shuts down.
	*
	* Executes only on the server.
	*/
	inline FOnVerseMappingContextChanged& GetOnServerMappingContextRemoved() { return OnServerMappingContextRemoved; }

	/**
	* Returns an array of IMC objects which have been specifically added via Verse code.
	* 
	* Client only.
	*/
	const TArray<TObjectPtr<const UInputMappingContext>>& GetInputMappingContexts() const { return InputMappings; }

	/** Appends every component serving Controller's player, whether it is on the controller or on its PlayerState. */
	UE_API static void GetComponentsForController(const APlayerController* Controller, TArray<UVerseReplicatedInputDataComponent*>& OutComponents);

protected:

	/**
	* An RPC which is called from the Verse Code (on the server) and ran on the client when we want to add a mapping context
	* 
	* @param InputMapping	The IMC to add to the player.
	* @param Priority		The IMC's registration stack priority. If -1, the IMC has no stack position: it keeps the priority it is applied at,
	*						else the one it had when Verse last removed it, else the CVar "VerseInput.InputMappingDefaultPriority". Sent again, at most
	*						once per frame, for an IMC the client already has when its stack position changed.
	*/
	UFUNCTION(Reliable, Client)
	UE_API void AddMappingContextFromVerse(UInputMappingContext* InputMapping, const int32 Priority = -1);
	void ClientOnInputMappingAdded(const UInputMappingContext* InputMapping);

	/**
	* An RPC which is called from the verse code (on the server) and runs on the client when we want to remove a mapping context
	* 
	* @param InputMapping	The IMC to remove from the player.
	*/
	UFUNCTION(Reliable, Client)
	UE_API void RemoveMappingContextFromVerse(UInputMappingContext* InputMapping);
	void ClientOnInputMappingRemoved(const UInputMappingContext* InputMapping);

	/** The kind of hold on a Verse-added mapping. */
	enum class EMappingHold : uint8
	{
		// Taken by AddMapping and released by cancelling its handle.
		Handle,
		// Taken by the pre-existing AddInputMapping and released by RemoveInputMapping.
		Legacy,
	};

	/**
	 * Counts one more hold of the given kind on InputMapping. When this makes the mapping active,
	 * tells the client to add it and then broadcasts OnServerMappingContextAdded.
	 * A Handle hold pushes its Registration onto the top of the registration stack, which makes
	 * InputMapping the most recent mapping; an already active mapping's new priority reaches the client
	 * with the next frame's flush.
	 */
	UE_API void NotifyServerOfMappingContextAdd(UInputMappingContext* InputMapping, EMappingHold Hold, const UObject* Registration = nullptr);

	/**
	 * Releases one Handle hold, or every Legacy hold, on InputMapping. When this makes the mapping
	 * inactive, tells the client to remove it and then broadcasts OnServerMappingContextRemoved.
	 * A Handle hold's Registration leaves the registration stack; if InputMapping stays active, it moves
	 * back to its newest remaining registration, which reaches the client with the next frame's flush.
	 */
	UE_API void NotifyServerOfMappingContextRemove(UInputMappingContext* InputMapping, EMappingHold Hold, const UObject* Registration = nullptr);

	/**
	 * Server: if the Verse transaction that is about to release Registration's Handle hold on InputMapping fails, gives the
	 * hold back with its place in the registration stack. Call just before NotifyServerOfMappingContextRemove. Without the
	 * AutoRTFM runtime a failed Verse expression rolls back no native state, so nothing else gives it back.
	 */
	UE_API void Server_RestoreMappingHoldOnRollback(UInputMappingContext* InputMapping, const UObject* Registration);

	/**
	 * Server: the registration stack priority the client applies InputMapping at, which is the priority of its newest live
	 * registration, or INDEX_NONE when it has none.
	 */
	UE_API int32 Server_GetMappingStackPriority(const UInputMappingContext* InputMapping) const;

	/**
	 * Server: pushes Registration onto the top of the stack with the next priority in the band. When the band is used up,
	 * renumbers the live registrations from its bottom, which marks every active mapping in the stack dirty.
	 */
	void Server_PushMappingStackEntry(const UObject* Registration, const UInputMappingContext* InputMapping);

	/** Server: gives every registration in the stack its place from the bottom of the band, and marks every active mapping in it dirty. */
	void Server_RenumberMappingStack(int32 BandBottom, int32 BandTop);

	/** Server: Server_RestoreMappingHoldOnRollback's rollback, with Registration's stack place before the release, if it had one. */
	void Server_RestoreMappingHold(UInputMappingContext* InputMapping, FObjectKey Registration, int32 StackIndex, int32 StackPriority);

	/** Server: gives tied registrations distinct priorities once the stack fits the band, after a registration leaves it or the band grows. */
	void Server_ResolveMappingStackTies();

	/** Server: queues InputMapping's stack priority for the next flush, scheduling the flush once per batch. */
	void Server_MarkMappingStackDirty(const UInputMappingContext* InputMapping);

	/** Server: sends each dirty mapping's stack priority at send time, when it differs from the one the client last got. */
	void Server_FlushMappingStack();

	/** Server: sends InputMapping to the client at Priority and records it as the last priority sent. */
	void Server_SendMappingContextAdd(const UInputMappingContext* InputMapping, int32 Priority);

	/** Client: native code added MappingContext. Bound to the local player's subsystem by FVerseInputClientMappingState. */
	UFUNCTION()
	void Client_OnSubsystemMappingContextAdded(const UInputMappingContext* MappingContext);

	/** Client: native code removed MappingContext. Bound to the local player's subsystem by FVerseInputClientMappingState. */
	UFUNCTION()
	void Client_OnSubsystemMappingContextRemoved(const UInputMappingContext* MappingContext);

	virtual UVerseInputEventsBase* GetInputEvents_Internal(const UInputAction* NativeInputAction) PURE_VIRTUAL(UVerseReplicatedInputDataComponent::GetInputEvents_Internal, return nullptr;);

	/** Server: makes CurrentInputEvents list the numbered input_events in InputEventMap. Call after changing the map. */
	void Server_UpdateCurrentInputEvents();

	/** Client: the serial CurrentInputEvents lists for InputAction, or 0 when it lists none. */
	uint32 FindCurrentInputEventsSerial(const UInputAction* InputAction);

public:
	/**
	 * The input_events InputAction currently has on this machine, which its input is raised through. On the server that
	 * is the one GetInputEvents returns. On a client it is the client's copy of that one, and only once the client can
	 * use the copy: null before the copy has arrived, and after the server dropped or replaced the original.
	 */
	UE_API virtual UVerseInputEventsBase* FindCurrentInputEvents(const UInputAction* InputAction);

	/** Visits this player's usable client copies, including ones kept across a reset. */
	virtual void ForEachUsableClientInputEvents(TFunctionRef<void(const UVerseInputEventsBase&)> Visit) const {}

protected:
	/**
	 * Routes a native input event to Scene Graph input subscribers. Overridden by verse::player_input;
	 * the base is a no-op. Returns true if a subscriber consumed the event; the caller then skips the
	 * input_events delegates, which run after all subscribers. Server-only.
	 */
	virtual bool DispatchSceneGraphInputEvent(verse::player* Player, const UInputAction* InputAction, const FVector& InputValue, ETriggerEvent TriggerEvent, float ElapsedTime) { return false; }

	/**
	 * Called from Server_RequestResetVerseInputState so verse::player_input can drop the Scene Graph
	 * mapping registry along with the mappings themselves. Subscriptions are left alone: they are not
	 * mappings, and simply receive nothing until a mapping is added again.
	 */
	virtual void ResetSceneGraphInputState() {}

	/**
	 * Called from ReleaseAssetsUnder so verse::player_input can drop the Scene Graph mapping handles
	 * for mappings under MountedAssetPath. Their holds are already gone, so nothing is released.
	 */
	virtual void ReleaseSceneGraphAssetsUnder(FStringView MountedAssetPath) {}

	/** True when Asset's package is under MountedAssetPath, such as "/SiegeWorks/". "/Foo/" never matches "/FooBar/". */
	static bool IsAssetUnderMountedPath(const UObject* Asset, FStringView MountedAssetPath);

	/** Bound to ISolarisModule::OnVersePluginDismounted. */
	void OnVersePluginDismounted(const IPlugin& Plugin);

	/** Bound to ISolarisModule::OnVersePluginMounted. */
	void OnVersePluginMounted(const IPlugin& Plugin);

	/**
	 * Follows the owning player controller, called every tick. When it changes, releases what was set up for the previous
	 * controller and sets up the new one: tick dependencies, OnVersePlayerInputCreated, and the local input component.
	 * On a client the component can replicate before the reference to its controller does, and a PlayerState can outlive
	 * its controller and get a new one on reconnect.
	 */
	void RefreshOwningController();

	/** Readies the server for the new client connection behind a replacement owning controller. */
	UE_API void Server_ResetForNewOwningController();

	/** Slows the tick while a client has no owning controller for this component; see OwningControllerPollSeconds. */
	UE_API virtual void UpdateTickInterval() override;

	UE_API void InitializeInputComponent();
	UE_API virtual void ShutdownInputComponent();

	/** Pops the local input component and drops the local input delegates, leaving the Verse mappings applied. */
	UE_API void Client_ReleaseLocalInput();

	/**
	 * Orders ticks around the owning player controller's tick: this component ticks after it, the server's InputFrameTick
	 * before it, and the Verse PrePhysics phase after it where its input is raised locally.
	 */
	void AddControllerTickDependencies();
	void RemoveControllerTickDependencies();

	/** The Enhanced Input subsystem of the local player this component serves, even after its controller is gone. */
	UEnhancedInputLocalPlayerSubsystem* GetLocalInputSubsystem() const;

	/** The owning client's player input, where the actions Verse binds get their quantize processor; null on other machines, once the controller is gone, and for a player input class not derived from UCadencePlayerInput, whose input is sent unrounded. */
	UCadencePlayerInput* GetLocalCadencePlayerInput() const;

	/** Clears Action's quantize processor unless another of the player's Verse input components still binds it: the processor is one per player input and action, and a player's components for the old and the new Verse input module can bind the same action. */
	void Client_ClearActionProcessorIfUnbound(UCadencePlayerInput& PlayerInput, const UInputAction* Action) const;

	/** The Verse player this component serves. Null until the player's agent exists on this machine. */
	verse::player* ResolveVersePlayer() const;

	/**
	 * Called when the player's input method changes (e.g. switching from keyboard to gamepad).
	 * Converts the native input type to a Verse input method and notifies the server via RPC.
	 *
	 * Client only.
	 */
	void Client_OnInputTypeChanged(ECommonInputType NewInputType);

	/**
	 * RPC called on the client to notify the server of the player's preferred input method.
	 */
	UFUNCTION(Reliable, Server, WithValidation)
	UE_API void ServerSetPreferredInputMethod(uint8 NewMethod);

	/**
	 * Called on the server when a new preferred input method has been received from the client.
	 */
	virtual void Server_OnPreferredInputMethodReceived(uint8 NewMethod) {}

	/**
	 * RPC called on the client to notify the server of currently available input devices.
	 * Fired on component init and again whenever the set of usable devices changes
	 */
	UFUNCTION(Reliable, Server)
	UE_API void ServerSetAvailableInputDevices(const FVerseAvailableInputDevices& NewDevices);

	/**
	 * Called on the server when the client's available input devices have been received.
	 */
	virtual void Server_OnAvailableInputDevicesReceived(const FVerseAvailableInputDevices& NewDevices) {}

	void Client_RefreshAvailableInputDevices();

	/** Bound to IPlatformInputDeviceMapper::GetOnInputDeviceConnectionChange(); refreshes the device set. */
	void Client_OnInputDeviceConnectionChanged(EInputDeviceConnectionState NewConnectionState, FPlatformUserId UserId, FInputDeviceId DeviceId);

	/** Last set of devices the client reported to the server. Used to de-duplicate RPCs. Client-only. */
	FVerseAvailableInputDevices LastReportedDevices;

	/** Set when a device connection change arrives; consumed on the next tick. Client-only. */
	bool bAvailableInputDevicesDirty = false;

	/** Next time Client_ProcessTick re-checks keyboard/mouse attachment on consoles and mobile. Client-only. */
	double NextKeyboardMousePollTime = 0.0;

	/** Reads the portrait support Verse code currently requests; false when the subclass has no Verse-side screen-orientation surface. */
	virtual bool Server_TryReadSupportsPortrait(bool& bOutSupportsPortrait) const { return false; }

	/** Whether this subclass exposes a Verse-side screen-orientation surface. */
	virtual bool HasVerseScreenOrientationSurface() const { return false; }

	/** True only for a local player's component; the platform orientation is process-global, so a net-mode check alone passes remote players on a listen server. */
	bool HasLocalOrientationControl() const;

	/** Pushes the Verse-requested portrait support to the client when it changes. Polled per tick because a plain Verse var gives native code no write notification. Server only. */
	void Server_ProcessSupportsPortraitRequest();

	/** An RPC which is called from the server and runs on the client to apply the requested portrait support. */
	UFUNCTION(Reliable, Client)
	UE_API void ClientSetSupportsPortrait(bool bNewSupportsPortrait);

	/** Hands the requested portrait support to the platform and reports the orientation the device settles into. Client only. */
	void Client_ApplySupportsPortrait(bool bNewSupportsPortrait);

	/** RPC notifying the server of the orientation the client device settled into; travels as uint8 because VNI enums are not UENUMs. Validation rejects non-constants. */
	UFUNCTION(Reliable, Server, WithValidation)
	UE_API void ServerSetScreenOrientation(uint8 NewOrientation);

	/** Called on the server when a screen orientation report was accepted; NewOrientation is an Escreen_orientation value. */
	virtual void Server_OnScreenOrientationReceived(uint8 NewOrientation) {}

	/** Bound to FCoreDelegates::ApplicationReceivedScreenOrientationChangedNotificationDelegate. */
	void Client_OnScreenOrientationChanged(int32 NewDeviceOrientation);

	/** Reads the device's current orientation and reports it to the server if it changed. Client only. */
	void Client_RefreshScreenOrientation();

	/** Last portrait support pushed to the client. Seeded to the Verse-side default, so nothing is pushed until a creator opts in. Server-only. */
	bool bLastPushedSupportsPortrait = false;

	/** Last orientation the client reported to the server. Used to de-duplicate RPCs. Client-only. */
	Escreen_orientation LastReportedOrientation = Escreen_orientation::Landscape;

	/** Last orientation accepted from the client. The server decides what is new; a client cannot be trusted to. */
	Escreen_orientation LastAcceptedReportedOrientation = Escreen_orientation::Landscape;

	/** Handle for the platform orientation-changed delegate. Client-only. */
	FDelegateHandle ScreenOrientationChangedHandle;

	/** Handle for ISolarisModule::OnVersePluginDismounted, bound while the component is initialized. */
	FDelegateHandle VersePluginDismountedHandle;

	/** Handle for ISolarisModule::OnVersePluginMounted, bound while the component is initialized. */
	FDelegateHandle VersePluginMountedHandle;

	/**
	* This is the callback which we will bind any input action events to on the client to our UInputComponent.
	*/
	void Client_HandleInputEvent(const FInputActionInstance& Instance);

	//~ Begin UCadenceInputReplicationComponent interface
	UE_API virtual void InputMappingActionTriggered(const UInputAction* InputAction, const FVector InputValue, ETriggerEvent TriggerEvent, float ElapsedTime) override;
	//~ End UCadenceInputReplicationComponent interface

	FVerseValue MakeVerseValueForInput(verse::player* Player, const UInputAction* InputAction, const FVector& InputValue, const float ElapsedTime = -1.0f) const;

	/**
	 * Called when some verse code has modified its subscription to the given input action's event.
	 * 
	 * For example, when verse code first calls the "GetInputEvents" function for an input action, this will be called.
	 *
	 * This runs only on the server.
	 */
	UE_API void Server_HandleInputActionEventBindingChange(const UInputAction* ActionWithNewEvents);

	/**
	 * Processes the pending list of input actions who have had their bindings in verse code changed.
	 * 
	 * This runs only on the server.
	 */
	void Server_ProcessPendingInputActionBindingChanges();

	void Client_ProcessTick();

public:

	/** Client only: makes the native bindings on the local input component match InputActionBindingData. */
	void ReconcileInputBindings();

	/**
	 * @return An array of UInputAction's which have subscriptions in Verse code. 
	 */
	UFUNCTION(BlueprintCallable, BlueprintCosmetic, Category = "Verse Input", meta=(DisplayName="Get Input Actions Bound In Verse", ReturnDisplayName="Actions"))
	UE_API TArray<UInputAction*> Client_GetInputActionsBoundInVerse() const;

	DECLARE_DYNAMIC_MULTICAST_DELEGATE(FVerseInputActionsBoundInVerseChanged);

	/**
	 * Fired when the set of input actions bound for Verse on the local input component changes.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Verse Input")
	FVerseInputActionsBoundInVerseChanged OnVerseInputActionsBoundInVerseChanged;

	UE_API static FOnVersePlayerInputCreated& GetVersePlayerInputCreatedDelegate();

	/** Server only: drops the current input_events, so that the next GetInputEvents makes new ones, and resets Verse mappings, buffered input and bindings. */
	UE_API void Server_RequestResetVerseInputState();

	/**
	 * Drops every reference this component keeps to input assets under MountedAssetPath (such as "/SiegeWorks/"),
	 * so a Verse plugin that unmounts can be garbage collected. Each machine releases its own state, and the server
	 * also sends the client a removal of each released mapping that was active. Server listeners hear each of those
	 * removed, once. Verse code keeps its handles to released mappings; cancelling one afterwards does nothing.
	 */
	UE_API void ReleaseAssetsUnder(FStringView MountedAssetPath);

	/** Client: forgets the IMCs under MountedAssetPath that ReleaseAssetsUnder released, once their plugin is mounted again. */
	UE_API void Client_ForgetReleasedMappingsUnder(FStringView MountedAssetPath);

#if WITH_DEV_AUTOMATION_TESTS
	// Defined by the VerseInputTests plugin; gives its specs access to the Verse binding and mapping state.
	friend struct FVerseInputTestAccess;
	// Defined in VerseUISceneGraphTestSuite (VerseInputMappingStackTest.cpp); gives its spec access to the registration stack.
	friend struct FVerseInputMappingStackTestAccess;

	// Calls to AddMappingContextFromVerse made on the server.
	int32 TestMappingContextAddSendCount = 0;
#endif

	/** Overridden by verse::player_input to report whether it currently has any Scene Graph input subscribers. */
	virtual bool HasAnySceneGraphInputSubscribers() const { return false; }
	
protected:
	
	/** Reset mappings and buffered input, not handles derived from independently replicated binding state. */
	UFUNCTION(Reliable, Client)
	UE_API void ResetVerseInputState();

	/** Local teardown only; keep the desired bindings for a later input component. */
	void Client_ResetInputBindings();

	/**
	 * Removes all Input Mapping Contexts that were added to the client via Verse code.
	 * Iterates InputMappings and removes each from the Enhanced Input subsystem.
	 *
	 * Client only (no-op on dedicated server). Called automatically by ShutdownInputComponent if "VerseInput.RemoveMappingsOnShutdownComp" is true.
	 */
	void Client_RemoveInputMappingContexts();

	bool Client_HandleInputActionBindingChange(const UInputAction* Action, const ETriggerEvent Events);

	/**
	* Client only. Keeps track of IMC assets which have been added via Verse code.
	* An IMC is pushed to this array when Verse makes it active on the server, and removed when
	* nothing on the server holds it any more.
	*/
	UPROPERTY(Transient)
	TArray<TObjectPtr<const UInputMappingContext>> InputMappings;

	/**
	* Server-only count of holders per mapping context active via Verse, maintained by the
	* NotifyServerOfMappingContextAdd/Remove choke points. Each AddMapping handle and each
	* AddInputMapping call is one holder, and the mapping stays active until the last one is
	* released. RemoveInputMapping releases the AddInputMapping holders only; an AddMapping hold goes
	* only when its handle is cancelled. The client is told on the inactive-to-active and
	* active-to-inactive edges, and once per frame when the mapping's place in ServerMappingStack
	* changed. Also used to derive the binding mask for Scene Graph input subscribers, which covers
	* every action in every active mapping.
	*/
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputMappingContext>, int32> ServerActiveMappings;

	/** Server only. How many of a mapping's ServerActiveMappings holders came from AddInputMapping. */
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputMappingContext>, int32> ServerLegacyMappingHolds;

	/**
	* Client only. The priority each IMC was applied at when Verse removed it, so "AddInputMapping" restores it
	* instead of moving it to the Verse default and reordering it against contexts that share its keys.
	* An IMC removed while it had a registration stack priority is not recorded: that priority belongs to the stack.
	*/
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputMappingContext>, int32> RemovedInputMappingPriorities;

	struct FMappingStackEntry
	{
		FObjectKey Registration;
		TObjectKey<UInputMappingContext> Mapping;
		int32 Priority = 0;
	};

	/**
	* Server only. Every live AddMapping registration, oldest first, with ascending priorities in the band above
	* VerseInput.InputMappingDefaultPriority. A mapping's priority is that of its newest live registration, so the most
	* recently registered mapping wins a key it shares with another, and cancelling a re-registration moves the mapping
	* back to its previous place. AddInputMapping holds take no place.
	*/
	TArray<FMappingStackEntry> ServerMappingStack;

	struct FMappingStackSendState
	{
		int32 SentPriority = INDEX_NONE;
		bool bDirty = false;
	};

	/**
	* Server only, one entry per active mapping. Repositions are coalesced: a change marks the mapping dirty, and one flush
	* on the next frame sends its final priority unless the client already has it. Written inside Verse transactions, so
	* where the AutoRTFM runtime is on, an aborted AddMapping or Cancel drops its own mark.
	*/
	TMap<TObjectKey<UInputMappingContext>, FMappingStackSendState> ServerMappingSendStates;

	/** Server only. A flush is scheduled; set inside the transaction that marks the first dirty mapping of a batch. */
	bool bMappingStackFlushPending = false;

	/** Server only. The scheduled flush, which TickComponent runs instead while the world is paused. */
	FTimerHandle MappingStackFlushTimer;

	/**
	* Client only. The registration stack priority the server last sent for each Verse-added IMC that has a place in the
	* stack. It overrides the priority the IMC would otherwise be applied at.
	*/
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputMappingContext>, int32> ClientMappingStackPriorities;

	friend struct FVerseInputClientMappingState;

	/** Client only. Where native code and Verse apply the Verse-held IMCs, and the changes Verse is making to them in Enhanced Input. */
	TPimplPtr<FVerseInputClientMappingState> ClientMappingState;


	/**
	 * The actual input component that will get pushed to the owning Player Controller's input stack.
	 *
	 * DuplicateTransient because this should always be reset to the default value during any type of duplication (copy/paste, binary duplication, etc.)
	 *
	 * Present only where input is locally available.
	 */
	UPROPERTY(Transient, DuplicateTransient)
	TObjectPtr<UEnhancedInputComponent> InputComponent;

	/** Server only: the input_events each Input Action's input is raised through, which GetInputEvents returns. */
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputAction>, TObjectPtr<UObject>> InputEventMap;

	/**
	 * What InputEventMap holds, for every client: a client can have copies of several input_events of one Input Action,
	 * those Verse code kept across a reset as well as the current one, and raises input through the one listed here.
	 */
	UPROPERTY(ReplicatedUsing=OnRep_CurrentInputEvents)
	TArray<FVerseCurrentInputEvents> CurrentInputEvents;

	UFUNCTION()
	void OnRep_CurrentInputEvents();

	/**
	 * Client: the serial the list names for each action looked up since the list last changed, 0 for an action it does
	 * not name. The keys keep those actions loaded: the server forwards the player's input for an action to every
	 * client, and a forward waits for an action that is not loaded.
	 */
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputAction>, uint32> ClientInputEventsSerialByAction;

	/**
	 * A server only set of input actions who have had their "input_events" accessed in Verse code.
	 * On the next tick, we need to check these and process them to see if any new input events have been
	 * bound, or if the bindings to this input action can now be removed.
	 *
	 * @see Server_ProcessPendingInputActionBindingChanges
	 */
	UPROPERTY(Transient)
	TSet<TObjectPtr<const UInputAction>> ActionsPendingBindingUpdate;

	// Server: per action, the trigger events the owner reports only so they can be forwarded (the release of an action
	// Verse listens to without subscribing to its release). Nothing on the server raises them.
	TMap<TObjectKey<UInputAction>, ETriggerEvent> ServerForwardOnlyEvents;

	/**
	 * Data about what input events should be bound on the client for a given input action.
	 *
	 * Depending on the entries in this array, the client will bind/unbind to specific ETriggerEvents
	 * on the associated UInputAction.
	 */
	UPROPERTY(Replicated)
	FVerseReplicatedInputBindingDataArray InputActionBindingData;

	/**
	 * Local realization of desired bindings, by InputAction; cleared when the local input component is released.
	 */
	UPROPERTY(Transient)
	TMap<TObjectPtr<const UInputAction>, FVerseInputBoundInputActionData> ClientInputActionBindingHandles;

	// The owning controller that RefreshOwningController last set up. Kept so the setup can be released after the owner
	// no longer leads to that controller.
	TWeakObjectPtr<APlayerController> OwningController;

	// Whether there has been an owning controller before, so a later one is known to replace it.
	bool bHasHadOwningController = false;

	// The controller and local player the input component was pushed to and the local delegates were bound for. Client only.
	TWeakObjectPtr<APlayerController> LocalInputController;
	TWeakObjectPtr<ULocalPlayer> LocalInputPlayer;

	// Portrait support the server pushed before the owning controller was known. Client only.
	TOptional<bool> PendingSupportsPortrait;

	// Only broadcasted on the client
	FOnVerseMappingContextChanged OnVerseMappingContextAdded;
	FOnVerseMappingContextChanged OnVerseMappingContextRemoved;
	FSimpleMulticastDelegate OnVerseInputStateReset;

	// Only broadcasted on the server
	FOnVerseMappingContextChanged OnServerMappingContextAdded;
	FOnVerseMappingContextChanged OnServerMappingContextRemoved;

	/**
	 * Delegate fired each time a UVerseReplicatedInputDataComponent gets a new owning player controller: when it is first
	 * known, and when a PlayerState that outlived its controller gets another. Never fires for a component whose
	 * controller does not exist on this machine.
	 */
	static FOnVersePlayerInputCreated OnVersePlayerInputCreated;

	static FOnVerseInputRaised ServerInputRaised;
	static FOnVerseInputRaised ClientInputExecuted;
};

#undef UE_API
