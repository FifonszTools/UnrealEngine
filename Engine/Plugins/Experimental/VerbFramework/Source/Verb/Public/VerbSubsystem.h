// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Subsystems/WorldSubsystem.h"

#include "VerbListenerHandle.h"
#include "VerbTypes.h"
#include "Containers/Ticker.h"
#include "VerbFilter.h"

#include "VerbSubsystem.generated.h"

#define UE_API VERB_API

/**
 * Per-world router for verb messages. An author (any UObject) broadcasts a struct derived from FVerbMessageBase, and every
 * listener that has the author among its participants receives it. Not thread-safe.
 * A bridge module is an optional module that adapts another system (for example a scripting layer) to verbs; none ships
 * with this plugin. A bridge module uses the FVerbHandleKey entry points below.
 */
UCLASS(MinimalAPI)
class UVerbSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()
	
public:
	/** The verb subsystem of WorldContextObject's world, or nullptr if there is none */
	[[nodiscard]] UE_API static UVerbSubsystem* Get(const UObject* WorldContextObject);
	
	virtual void Deinitialize() override;
	
	/** Gets the participants of this handle's listener, as stored (after IVerbParticipant redirection) */
	[[nodiscard]] UE_API TSet<TObjectPtr<UObject>> GetVerbParticipants(const UVerbListenerHandle* InHandle) const;
	
	/** Removes a participant from this handle's listener. An IVerbParticipant is first replaced by its GetVerbParticipant() result */
	UE_API void RemoveVerbParticipant(const UVerbListenerHandle* InHandle, const TNonNullPtr<UObject>& Participant);
	
	/** Adds a participant to this handle's listener. An IVerbParticipant is first replaced by its GetVerbParticipant() result */
	UE_API void AddVerbParticipant(const UVerbListenerHandle* InHandle, const TNonNullPtr<UObject>& Participant);

	/** 
	 * Registers a callback for messages of type T or a struct derived from T.
	 * The handle starts with no participants: the callback runs only for authors added with UVerbListenerHandle::AddParticipant.
	 **/
	template<typename T>
	requires (std::is_base_of_v<FVerbMessageBase, std::decay_t<T>>)
	[[nodiscard]] UVerbListenerHandle* RegisterVerbMessage(TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)>& Callback)
	{
		const UScriptStruct* MessageType = TBaseStructure<T>::Get();
		return RegisterVerbMessage(MessageType, Callback);
	}

	/**
	 * Registers a callback against a given Verb Message Type using a runtime UScriptStruct.
	 * Use this when the message type is determined at runtime rather than compile time.
	 **/
	[[nodiscard]] UE_API UVerbListenerHandle* RegisterVerbMessage(const UScriptStruct* MessageType, const TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)>& Callback);
	
	/** 
	 * Registers filter type T using one default-constructed T, created by this subsystem on first use and shared read-only
	 * by every RegisterVerbFilter<T>. Use it for filters that need no runtime data.
	 * The callback runs for messages from the handle's participants that pass Evaluate; its third argument is GetDelta.
	 * Callback is moved from: the caller's TFunction is left empty unless the inputs are invalid.
	 **/
	template<typename T>
	requires (std::is_base_of_v<FVerbFilter, std::decay_t<T>>)
	[[nodiscard]] UVerbListenerHandle* RegisterVerbFilter(TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback)
	{
		TConstStructView<FVerbFilter> DefaultStructView = GetOrCreateDefaultFilterStruct(T::StaticStruct()).template Get<T>();
		
		// Weak is safe: this subsystem owns the default instance, so it outlives every listener viewing it
		return RegisterWeakVerbFilter(DefaultStructView, Callback);
	}
	
	/** 
	 * Registers a Shared Verb Filter. Shared Verb Filters are mutable before and after registration
	 * All registrations against the same filter will be impacted by any mutations the filter undergoes
	 * This should be used for filters that require runtime data, but do not need unique instancing
	 * The callback runs for messages from the handle's participants that pass Evaluate; its third argument is GetDelta.
	 * Callback is moved from: the caller's TFunction is left empty unless the inputs are invalid.
	 **/
	[[nodiscard]] UE_API UVerbListenerHandle* RegisterSharedVerbFilter(const TSharedStruct<FVerbFilter>& SharedVerbFilter,
		TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback);
	
	/** 
	 * Registers an instanced Verb Filter: each registration copies the filter, and the copy cannot be changed afterwards.
	 * This should be used for filters that require runtime data that also needs to be unique per filter
	 * The callback runs for messages from the handle's participants that pass Evaluate; its third argument is GetDelta.
	 * Callback is moved from: the caller's TFunction is left empty unless the inputs are invalid.
	 **/
	[[nodiscard]] UE_API UVerbListenerHandle* RegisterInstancedVerbFilter(const TInstancedStruct<FVerbFilter>& InstancedVerbFilter,
		TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback);
	
	/**
	 * Registers a filter by non-owning view ("weak" means not owned, not a GC weak pointer): only a pointer to InVerbFilter's memory is kept.
	 * The caller must keep that memory alive, at the same address, until the handle is unregistered; freed memory is not detected.
	 * Changes to the filter apply from the next evaluation.
	 * The callback runs for messages from the handle's participants that pass Evaluate; its third argument is GetDelta.
	 * Callback is moved from: the caller's TFunction is left empty unless the inputs are invalid.
	 **/
	[[nodiscard]] UE_API UVerbListenerHandle* RegisterWeakVerbFilter(const TConstStructView<FVerbFilter>& InVerbFilter, 
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback);
	
	/** Unregisters the listener behind this handle, removing its participants. Despite the name, this unregisters any listener kind, including RegisterVerbMessage listeners */
	UE_API void UnregisterVerbFilter(const UVerbListenerHandle* InHandle);
	
	/** True while a listener is registered for this handle */
	UE_API bool IsHandleRegistered(const UVerbListenerHandle* InHandle) const;
	
	/**
	 * Synchronously delivers MessageData to every listener that has Author as a participant.
	 * An IVerbParticipant author is first replaced by its GetVerbParticipant() result. Native listeners match the author exactly:
	 * a listener on a PlayerState does not hear messages authored by that player's controller or pawn.
	 **/
	UE_API void BroadcastVerbMessage(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData);
	
	/*
	 * Listener entry points keyed by handle object. A handle created by a bridge module belongs to that bridge, which converts
	 * every participant before it reaches these functions: change a bridged handle's listener and participants through its bridge.
	 */

	/**
	 * Registers a listener against a handle key. False if the key or listener is invalid, or the key is already registered.
	 * The key must come from a handle object created for this registration: reusing an unregistered handle's key lets that old handle drive this listener.
	 */
	UE_API bool RegisterListener(const FVerbHandleKey& DesiredKey, const TSharedStruct<FVerbListenerBase>& SharedListener);

	/** Unregisters the listener for this key, removing all of its participants first. Unregister a bridged handle through its bridge */
	UE_API void UnregisterListener(const FVerbHandleKey& InKey);

	/** Returns true if a listener is registered against this key (bridged handles included) */
	UE_API bool IsListenerRegistered(const FVerbHandleKey& InKey) const;

	/** Gets the participants of the listener registered against this key, as stored: after the bridge's conversion (bridged handles), then IVerbParticipant redirection */
	[[nodiscard]] UE_API TSet<TObjectPtr<UObject>> GetListenerParticipants(const FVerbHandleKey& InKey) const;

	/** Adds a participant to the listener registered against this key. An IVerbParticipant is first replaced by its GetVerbParticipant() result. Add to a bridged handle through its bridge */
	UE_API void AddListenerParticipant(const FVerbHandleKey& InKey, TNonNullPtr<UObject> Participant);

	/** Removes a participant from the listener registered against this key. An IVerbParticipant is first replaced by its GetVerbParticipant() result. Remove from a bridged handle through its bridge */
	UE_API void RemoveListenerParticipant(const FVerbHandleKey& InKey, TNonNullPtr<UObject> Participant);

#if UE_VERB_WITH_EDITOR_TOOLING
	/** Read-only view of every listener and the participant index, for tooling. Do not hold past the call; game thread only. */
	[[nodiscard]] const FVerbListenerCacheContainer& GetListenerCacheForTooling() const { return VerbListenerCache; }
#endif

protected:
	UE_API FConstStructView GetOrCreateDefaultFilterStruct(const UScriptStruct* ScriptStruct);
	
	void TryStartValidationTicker();
	void ClearValidationTicker();
	bool OnValidationTickerElapsed(float DeltaTime);

	UPROPERTY()
	FVerbListenerCacheContainer VerbListenerCache;
	
	FTSTicker::FDelegateHandle ValidateListenerCacheTickerHandle;
};

#if UE_VERB_WITH_EDITOR_TOOLING
namespace UE::Verb::Debug
{
	DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnVerbMessageBroadcast, const UVerbSubsystem& /*Subsystem*/,
		TNonNullPtr<UObject> /*Author, after IVerbParticipant redirection*/, const TConstStructView<FVerbMessageBase>& /*MessageData*/);

	DECLARE_MULTICAST_DELEGATE_FourParams(FOnVerbMessageDispatched, const UVerbSubsystem& /*Subsystem*/,
		TNonNullPtr<UObject> /*Author, after IVerbParticipant redirection*/, const TConstStructView<FVerbMessageBase>& /*MessageData*/,
		int32 /*NumDelivered: listeners whose ProcessMessage returned true; 0 if the author had no listener bucket*/);

	/**
	 * Fires for every broadcast in every world, after IVerbParticipant redirection and before dispatch. Game thread only.
	 * For tooling: observers must not broadcast, register or unregister listeners, or add or remove participants.
	 */
	UE_API FOnVerbMessageBroadcast& OnVerbMessageBroadcast();

	/**
	 * Fires once per broadcast after dispatch, whether or not the author had listeners. Nested broadcasts pair with
	 * OnVerbMessageBroadcast in last-in-first-out order. Same rules as OnVerbMessageBroadcast.
	 */
	UE_API FOnVerbMessageDispatched& OnVerbMessageDispatched();
}
#endif

#undef UE_API