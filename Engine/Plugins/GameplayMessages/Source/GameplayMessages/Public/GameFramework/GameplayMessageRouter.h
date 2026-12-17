// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "GameFramework/GameplayMessageTypes.h"
#include "GameplayTagContainer.h"
#include "Logging/LogMacros.h"
#include "UObject/StructOnScope.h"

#include "GameplayMessageRouter.generated.h"

#define UE_API GAMEPLAYMESSAGES_API

GAMEPLAYMESSAGES_API DECLARE_LOG_CATEGORY_EXTERN(LogGameplayMessageRouter, Log, All);

class AGameplayMessageReplicator;
class UAsyncAction_RegisterGameplayMessageReceiver;
class UAsyncAction_StartListeningToStatefulEvent;
class UAsyncAction_StartListeningToEvent;
struct FActorsInitializedParams;

/**
 * An opaque handle that can be used to remove a previously registered message receiver
 * @see UGameplayMessageRouter::RegisterReceiver and UGameplayMessageRouter::UnregisterReceiver
 */
USTRUCT(BlueprintType)
struct FGameplayMessageReceiverHandle
{
public:
	GENERATED_BODY()

	FGameplayMessageReceiverHandle() {}

	UE_API void Unregister();

	bool IsValid() const { return ID != 0; }

private:
	UPROPERTY(Transient)
	TWeakObjectPtr<UGameplayMessageRouter> Subsystem;

	UPROPERTY(Transient)
	FEventMessageTag Channel;

	UPROPERTY(Transient)
	int32 ID = 0;

	FDelegateHandle StateClearedHandle;

	friend UGameplayMessageRouter;

	FGameplayMessageReceiverHandle(UGameplayMessageRouter* InSubsystem, FEventMessageTag InChannel, int32 InID) : Subsystem(InSubsystem), Channel(InChannel), ID(InID) {}
};

using FGameplayMessageReceivedDelegate = TDelegate<void(FEventMessageTag, const UScriptStruct*, const void*), FTransactionallySafeDelegateUserPolicy>;
using FGameplayMessageClearedDelegate = TDelegate<void(FEventMessageTag), FTransactionallySafeDelegateUserPolicy>;

/**
 * Entry information for a single registered receiver
 */
USTRUCT()
struct FGameplayMessageReceiverData
{
	GENERATED_BODY()

	// Callback for when a message has been received
	FGameplayMessageReceivedDelegate ReceivedCallback;

	// Optional callback for when state has been cleared from the registered channel
	FGameplayMessageClearedDelegate ClearedCallback;

	int32 HandleID;
	EGameplayMessageMatchType MatchType;

	// Adding some logging and extra variables around some potential problems with this
	TWeakObjectPtr<const UScriptStruct> ReceiverStructType = nullptr;
	bool bHadValidType = false;
	bool bIgnorePayload = false;
};

/**
 * This system allows event raisers and receivers to register for messages without
 * having to know about each other directly, though they must agree on the format
 * of the message (as a USTRUCT() type).
 *
 * You can get to the message router from the game instance:
 *    UGameInstance::GetSubsystem<UGameplayMessageRouter>(GameInstance)
 * or directly from anything that has a route to a world:
 *    UGameplayMessageRouter::Get(WorldContextObject)
 *
 * Note that call order when there are multiple receivers for the same channel is
 * not guaranteed and can change over time!
 */
// NOTE: The GameplayMessageRouter is deprecated, you should use the GameplayEventRouter instead
UCLASS(MinimalAPI)
class UGameplayMessageRouter : public UGameInstanceSubsystem
{
	GENERATED_BODY()

	friend AGameplayMessageReplicator;
	friend UAsyncAction_RegisterGameplayMessageReceiver;
	friend UAsyncAction_StartListeningToStatefulEvent;
	friend UAsyncAction_StartListeningToEvent;

public:

	/** Implemented to emit object referenced embedded within saved messages */
	static UE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	/**
	 * @return the message router for the game instance associated with the world of the specified object
	 */
	static UE_API UGameplayMessageRouter& Get(const UObject* WorldContextObject);

	/**
	 * @return true if a valid GameplayMessageRouter subsystem if active in the provided world
	 */
	static UE_API bool HasInstance(const UObject* WorldContextObject);

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;

	/**
	 * Broadcast a message on the specified channel
	 *
	 * @param Channel			The message channel to broadcast on
	 * @param Message			The message to send (must be the same type of UScriptStruct expected by the receivers for this channel, otherwise an error will be logged)
	 * @param bReplicate		Should this message be replicated from the server to the client
	 * @param bSaveToChannel	Should this message be saved to the channel so it can be queried in the future
	 * @param ActorContext		***Not functional yet*** Rather than broadcasting every message globally, you can optionally specify an actor context. Only message receivers that have registered with this actor's context will receive this message
	 */
	// NOTE: The GameplayMessageRouter is deprecated, you should use the GameplayEventRouter instead
	template <typename FMessageStructType>
	UE_DEPRECATED(26.30, "Gameplay message router is now deprecated, please use the gameplay event router instead!")
	void BroadcastMessage(FEventMessageTag Channel, const FMessageStructType& Message, bool bReplicate = false, bool bSaveToChannel = false, AActor* ActorContext = nullptr)
	{
		const UScriptStruct* StructType = TBaseStructure<FMessageStructType>::Get();
		BroadcastMessageInternal(Channel, StructType, &Message, bReplicate, bSaveToChannel);
	}

	// Dynamic broadcast/receive is an experimental feature used for supporting conversion to the GameplayEventRouter
	/**
	 * Broadcast a message on the specified channel using a user-specified struct which is default constructed
	 *
	 * @param Channel			The message channel to broadcast on
	 * @param StructType		The type of the message to send, must match the type expected by receivers for this event
	 * @param bReplicate		Should this message be replicated from the server to the client
	 * @param bSaveToChannel	Should this message be saved to the channel so it can be queried in the future
	 * @param ActorContext		***Not functional yet*** Rather than broadcasting every message globally, you can optionally specify an actor context. Only message receivers that have registered with this actor's context will receive this message
	 */
	void BroadcastMessageDynamicDefault(FEventMessageTag Channel, const UScriptStruct* StructType, bool bReplicate = false, bool bSaveToChannel = false, AActor* ActorContext = nullptr)
	{
		check(StructType != nullptr);
		const int32 StructSize = StructType->GetCppStructOps() != nullptr ? StructType->GetCppStructOps()->GetSize() : StructType->GetStructureSize();
		void* MessageMem = FMemory::Malloc(StructSize);
		StructType->InitializeStruct(MessageMem);
		BroadcastMessageInternal(Channel, StructType, MessageMem, bReplicate, bSaveToChannel);
		FMemory::Free(MessageMem);
	}

	/**
	 * Broadcast a message on the specified channel using a user-specified struct which is default constructed
	 *
	 * @param Channel			The message channel to broadcast on
	 * @param StructType		The type of the message to send, must match the type expected by receivers for this event
	 * @param Message			The body of the message to send, must match the type specified in StructType
	 * @param bReplicate		Should this message be replicated from the server to the client
	 * @param bSaveToChannel	Should this message be saved to the channel so it can be queried in the future
	 * @param ActorContext		***Not functional yet*** Rather than broadcasting every message globally, you can optionally specify an actor context. Only message receivers that have registered with this actor's context will receive this message
	 */
	void BroadcastMessageDynamic(FEventMessageTag Channel, const UScriptStruct* StructType, const void* Message, bool bReplicate = false, bool bSaveToChannel = false, AActor* ActorContext = nullptr)
	{
		BroadcastMessageInternal(Channel, StructType, Message, bReplicate, bSaveToChannel);
	}

	/**
	 * Register to receive messages on a specified channel
	 *
	 * @param Channel			The message channel to listen to
	 * @param StructType		The type of message you expect to receive
	 * @param Callback			Function to call with the message when someone broadcasts it (must be the same type of UScriptStruct provided by broadcasters for this channel, otherwise an error will be logged)
	 *
	 * @return a handle that can be used to unregister this receiver (either by calling Unregister() on the handle or calling UnregisterReceiver on the router)
	 */
	template <typename TOwner = UObject>
	FGameplayMessageReceiverHandle RegisterReceiverDynamic(FEventMessageTag Channel, const UScriptStruct* StructType, TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag, const UScriptStruct* StructType, const void* ScriptPayload))
	{
		return RegisterReceiverInternal(Channel, FGameplayMessageReceivedDelegate::CreateUObject(Object, Function), StructType);
	}
	// END Dynamic Broadcast/Receive

	/**
	 * Register to receive messages on a specified channel
	 *
	 * @param Channel			The message channel to listen to
	 * @param Callback			Function to call with the message when someone broadcasts it (must be the same type of UScriptStruct provided by broadcasters for this channel, otherwise an error will be logged)
	 *
	 * @return a handle that can be used to unregister this receiver (either by calling Unregister() on the handle or calling UnregisterReceiver on the router)
	 */
	 // NOTE: The GameplayMessageRouter is deprecated, you should use the GameplayEventRouter instead
	template <typename FMessageStructType>
	UE_DEPRECATED(26.30, "Gameplay message router is now deprecated, please use the gameplay event router instead!")
	FGameplayMessageReceiverHandle RegisterReceiver(FEventMessageTag Channel, TDelegate<void(FEventMessageTag, const FMessageStructType&), FTransactionallySafeDelegateUserPolicy>&& Callback)
	{
		FGameplayMessageReceivedDelegate ThunkCallback = FGameplayMessageReceivedDelegate::CreateLambda(
			[InnerCallback = MoveTemp(Callback)](FEventMessageTag ActualTag, const UScriptStruct* SenderStructType, const void* SenderPayload)
			{
				InnerCallback.ExecuteIfBound(ActualTag, *reinterpret_cast<const FMessageStructType*>(SenderPayload));
			});

		const UScriptStruct* StructType = TBaseStructure<FMessageStructType>::Get();
		return RegisterReceiverInternal(Channel, MoveTemp(ThunkCallback), StructType);
	}

	/**
	 * Register to receive messages on a specified channel and handle it with a specified member function
	 * Executes a weak object validity check to ensure the object registering the function still exists before triggering the callback
	 *
	 * @param Channel			The message channel to listen to
	 * @param Object			The object instance to call the function on
	 * @param Function			Member function to call with the message when someone broadcasts it (must be the same type of UScriptStruct provided by broadcasters for this channel, otherwise an error will be logged)
	 *
	 * @return a handle that can be used to unregister this receiver (either by calling Unregister() on the handle or calling UnregisterReceiver on the router)
	 */
	// NOTE: The GameplayMessageRouter is deprecated, you should use the GameplayEventRouter instead
	template <typename FMessageStructType, typename TOwner = UObject>
	UE_DEPRECATED(26.30, "Gameplay message router is now deprecated, please use the gameplay event router instead!")
	FGameplayMessageReceiverHandle RegisterReceiver(FEventMessageTag Channel, TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag, const FMessageStructType&))
	{
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		return RegisterReceiver<FMessageStructType>(Channel,
			TDelegate<void(FEventMessageTag, const FMessageStructType&), FTransactionallySafeDelegateUserPolicy>::CreateUObject(Object, Function));
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
	}

	/**
	 * Register to receive messages on a specified channel with extra parameters to support advanced behaviour
	 * The stateful part of this logic should probably be separated out to a separate system
	 *
	 * @param Channel			The message channel to listen to
	 * @param Params			Structure containing details for advanced behaviour
	 *
	 * @return a handle that can be used to unregister this receiver (either by calling Unregister() on the handle or calling UnregisterReceiver on the router)
	 */
	// NOTE: The GameplayMessageRouter is deprecated, you should use the GameplayEventRouter instead
	template <typename FMessageStructType>
	UE_DEPRECATED(26.30, "Gameplay message router is now deprecated, please use the gameplay event router instead!")
	FGameplayMessageReceiverHandle RegisterReceiver(FEventMessageTag Channel, FGameplayMessageReceiverParams<FMessageStructType>& Params)
	{
		FGameplayMessageReceiverHandle Handle;

		// Trigger immediately for any existing saved state
		if (Params.HandleSavedStateCallback.IsBound())
		{
			const UScriptStruct* SavedStruct = nullptr;
			const void* SavedPtr = nullptr;
			if (GetSavedMessageInternal(Channel, SavedStruct, SavedPtr))
			{
				Params.HandleSavedStateCallback.ExecuteIfBound(Channel, *reinterpret_cast<const FMessageStructType*>(SavedPtr));
			}
		}

		// Register to receive any future messages broadcast on this channel
		if (Params.OnMessageReceivedCallback.IsBound())
		{
			FGameplayMessageReceivedDelegate ThunkCallback = FGameplayMessageReceivedDelegate::CreateLambda(
				[InnerCallback = Params.OnMessageReceivedCallback](FEventMessageTag ActualTag, const UScriptStruct* SenderStructType, const void* SenderPayload)
				{
					InnerCallback.ExecuteIfBound(ActualTag, *reinterpret_cast<const FMessageStructType*>(SenderPayload));
				});

			const UScriptStruct* StructType = TBaseStructure<FMessageStructType>::Get();
			Handle = RegisterReceiverInternal(Channel, MoveTemp(ThunkCallback), StructType, Params.MatchType, false, Params.HandleStateClearedCallback);
		}
		else if (Params.OnMessageReceivedNoPayloadCallback.IsBound())
		{
			FGameplayMessageReceivedDelegate ThunkCallback = FGameplayMessageReceivedDelegate::CreateLambda(
				[InnerCallback = Params.OnMessageReceivedNoPayloadCallback](FEventMessageTag ActualTag, const UScriptStruct* SenderStructType, const void* SenderPayload)
				{
					InnerCallback.ExecuteIfBound(ActualTag);
				});
			Handle = RegisterReceiverInternal(Channel, MoveTemp(ThunkCallback), nullptr, Params.MatchType, true, Params.HandleStateClearedCallback);
		}
		else if (Params.HandleStateClearedCallback.IsBound())
		{
			Handle = RegisterReceiverInternal(Channel, FGameplayMessageReceivedDelegate(), nullptr, Params.MatchType, true, Params.HandleStateClearedCallback);
		}

		return Handle;
	}

	/**
	 * Remove a message receiver previously registered by RegisterReceiver
	 *
	 * @param Handle	The handle returned by RegisterReceiver
	 */
	UE_API void UnregisterReceiver(FGameplayMessageReceiverHandle Handle);

	/**
	 * Clear the message saved to a channel if there is one
	 *
	 * @param Channel	The message channel to clear of its saved message
	 */
	UFUNCTION(BlueprintCallable, Category=Messaging)
	UE_API void ClearSavedMessage(FEventMessageTag Channel);

	/**
	 * Returns whether there is a valid saved message for the specified channel or not
	 *
	 * @param Channel	The message channel to check for a saved message
	 * 
	 * @return Whether or not there is a valid saved message for the specified channel
	 */
	UFUNCTION(BlueprintCallable, Category=Messaging)
	UE_API bool HasValidSavedMessage(FEventMessageTag Channel) const;

protected:
	/**
	 * Broadcast a message on the specified channel
	 *
	 * @param Channel			The message channel to broadcast on
	 * @param Message			The message to send (must be the same type of UScriptStruct expected by the receivers for this channel, otherwise an error will be logged)
	 * @param bReplicate		Should this message be replicated from the server to the client
	 * @param bSaveToChannel	Should this message be saved to the channel so it can be queried in the future
	 * @param ActorContext		***Not functional yet*** Rather than broadcasting every message globally, you can optionally specify an actor context. Only message receivers that have registered with this actor's context will receive this message.
	 */
	UFUNCTION(BlueprintCallable, CustomThunk, Category=Messaging, meta=(CustomStructureParam="Message", AllowAbstract="false", DisplayName="Broadcast Message"))
	UE_API void K2_BroadcastMessage(FEventMessageTag Channel, const int32& Message, bool bSaveToChannel = false, AActor* ActorContext = nullptr);

	DECLARE_FUNCTION(execK2_BroadcastMessage);

private:
	// Internal helper for broadcasting a message
	UE_API void BroadcastMessageInternal(FEventMessageTag Channel, const UScriptStruct* StructType, const void* MessageBytes, bool bReplicate = false, bool bSaveToChannel = false);

	// Internal helper for registering a message receiver
	UE_API FGameplayMessageReceiverHandle RegisterReceiverInternal(FEventMessageTag Channel, FGameplayMessageReceivedDelegate&& Callback, const UScriptStruct* StructType, EGameplayMessageMatchType MatchType = EGameplayMessageMatchType::ExactMatch, bool bIgnorePayload = false, FGameplayMessageClearedDelegate ClearedCallback = FGameplayMessageClearedDelegate());

	UE_API void UnregisterReceiverInternal(FEventMessageTag Channel, int32 HandleID);

	// Internal helper for recovering a message that has been saved to a channel, if one exists
	UE_API bool GetSavedMessageInternal(FEventMessageTag Channel, const UScriptStruct*& OutStructType, const void*& OutMessageBytes);

	UE_API void OnWorldCleanup(UWorld* OldWorld, bool bSessionEnded, bool bCleanupResources);
	UE_API void OnWorldActorsInitialized(const FActorsInitializedParams& Params);
	UE_API void HandleWorldChanged(UWorld* NewWorld);

private:
	// List of all entries for a given channel
	struct FChannelReceiverList
	{
		TArray<FGameplayMessageReceiverData> Receivers;
		int32 HandleID = 0;
	};

private:
	TMap<FEventMessageTag, FChannelReceiverList> ReceiverMap;

	TMap<FEventMessageTag, FStructOnScope> SavedMessageMap;

	UPROPERTY(Transient)
	TObjectPtr<AGameplayMessageReplicator> MessageReplicator;
};

#undef UE_API
