// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "GameplayTagContainer.h"
#include "Kismet/BlueprintFunctionLibrary.h"

#include "GameplayMessageTypes.generated.h"

#define UE_API GAMEPLAYMESSAGES_API

class UGameplayMessageRouter;

// Match rule for message receivers
UENUM(BlueprintType)
enum class EGameplayMessageMatchType : uint8
{
	// An exact match will only receive messages with exactly the same channel
	// (e.g., registering for "A.B" will match a broadcast of A.B but not A.B.C)
	ExactMatch,

	// A partial match will receive any messages rooted in the same channel
	// (e.g., registering for "A.B" will match a broadcast of A.B as well as A.B.C)
	PartialMatch
};


/**
* Wrapper of FGameplayTag for use in GameplayMessages which enforces a root prefix in the tag's hierarchy.
* Automatically filters searches in blueprint to only contain tags with this prefix.
* Required prefix: EventMessage
*/
USTRUCT(BlueprintType, meta = (Categories = "EventMessage", HasNativeMake))
struct FEventMessageTag : public FGameplayTag
{
	GENERATED_BODY()

public:

	/**
	 * Adds the required prefix to the provided tag string if it doesn't already have it and registers a new native tag.
	 * This can only be called during engine initialization, the table needs to be locked down before replication.
	 *
	 * @param	TagString The string of the tag to add. The required prefix will be automatically added if not already present.
	 * @return	Will return the corresponding FEventMessageTag
	 */
	static UE_API FEventMessageTag AddNativeTag(const FString& TagString);

	/**
	 * Searches for the FGameplayTag that corresponds to the TagName and converts to an FEventMessageTag.
	 * Ideally we will remove this and exclusively use AddNativeTag but this is required for now because plugins are mounted too late.
	 *
	 * @param	TagName The Name of the tag to search for.
	 * @param	ErrorIfNotfound: ensure() that tag exists.
	 * @return	Will return the corresponding FEventMessageTag or an empty one if not found or if found without the required prefix.
	 */
	static UE_API FEventMessageTag RequestGameplayTag(FName TagName, bool ErrorIfNotFound = true);

	/**
	 * Converts an FGameplayTag to an FEventMessageTag.
	 * This is intended to support calling base FGameplayTag functions which have the base return type on an already existing FEventMessageTag.
	 * This SHOULD NOT be used as a way to cast from random other FGameplayTags. 
	 *
	 * @param	InTag The tag to convert
	 * @return	Will return the corresponding FEventMessageTag or an empty one if InTag does not contain the required prefix.
	 */
	static UE_API FEventMessageTag FromGameplayTag(FGameplayTag InTag);

	static const FString& GetRequiredPrefix() { return RequiredPrefix; }

	FEventMessageTag() { }

private:

	// Should keep any conversion from the base FGameplayTag explicit and within this class to reinforce the idea of a required root prefix.
	UE_API FEventMessageTag(FGameplayTag InTag);

	static UE_API const FString RequiredPrefix;
};

template<>
struct TStructOpsTypeTraits<FEventMessageTag> : public TStructOpsTypeTraitsBase2<FEventMessageTag>
{
	enum
	{
		WithNetSerializer = true,
		WithNetSharedSerialization = true,
		WithPostSerialize = true,
		WithStructuredSerializeFromMismatchedTag = true,
		WithImportTextItem = true,
	};
};


UCLASS(MinimalAPI, meta = (ScriptName = "EventMessageTagLibrary"))
class UBlueprintEventMessageTagLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:

	/**
	 * Converts an FGameplayTag to an FEventMessageTag.
	 * This is intended to support calling base FGameplayTag functions which have the base return type on an already existing FEventMessageTag.
	 * This SHOULD NOT be used as a way to cast from random other FGameplayTags.
	 *
	 * @param	InTag The tag to convert
	 * @return	Will return the corresponding FEventMessageTag or an empty one if InTag does not contain the required prefix.
	 */
	UFUNCTION(BlueprintPure, Category="GameplayMessages")
	static UE_API FEventMessageTag GetEventMessageTagFromGameplayTag(FGameplayTag InTag);
};

/**
* Struct used to specify advanced behaviour when registering a receiver for gameplay messages
*/
template<typename FMessageStructType>
struct FGameplayMessageReceiverParams
{
	/** Whether Callback should be called for broadcasts of more derived channels or if it will only be called for exact matches. */
	EGameplayMessageMatchType MatchType = EGameplayMessageMatchType::ExactMatch;

	/** ***Not functional yet*** Rather than every message being sent globally, it is possible to broadcast a message with an optional actor context. Only message receivers that have registered with the same actor's context will receive that message. */
	TWeakObjectPtr<AActor> ActorContext = nullptr;

	/** If bound this callback will trigger when a message is broadcast on the specified channel. */
	TDelegate<void(FEventMessageTag, const FMessageStructType&), FTransactionallySafeDelegateUserPolicy> OnMessageReceivedCallback;

	/** If bound this callback will trigger when a message is broadcast on the specified channel without a payload. */
	TDelegate<void(FEventMessageTag), FTransactionallySafeDelegateUserPolicy> OnMessageReceivedNoPayloadCallback;

	/** If bound this callback will trigger during receiver registration if there is any already existing state saved to the specified channel. Can only occur once. */
	TDelegate<void(FEventMessageTag, const FMessageStructType&), FTransactionallySafeDelegateUserPolicy> HandleSavedStateCallback;

	/** If bound this callback will trigger when saved state is manually cleared from the specified channel. */
	TDelegate<void(FEventMessageTag), FTransactionallySafeDelegateUserPolicy> HandleStateClearedCallback;

	/** Helper to bind weak member function to OnMessageReceivedCallback */
	template<typename TOwner = UObject>
	void SetMessageReceivedCallback(TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag, const FMessageStructType&))
	{
		OnMessageReceivedCallback.BindUObject(Object, Function);
	}

	/** Helper to bind weak member function to OnMessageReceivedNoPayloadCallback */
	template<typename TOwner = UObject>
	void SetMessageReceivedNoPayloadCallback(TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag))
	{
		OnMessageReceivedNoPayloadCallback.BindUObject(Object, Function);
	}

	/** Helper to bind weak member function to HandleSavedStateCallback */
	template<typename TOwner = UObject>
	void SetHandleSavedStateCallback(TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag, const FMessageStructType&))
	{
		HandleSavedStateCallback.BindUObject(Object, Function);
	}

	/** Helper to bind weak member function to HandleStateClearedCallback */
	template<typename TOwner = UObject>
	void SetHandleStateClearedCallback(TOwner* Object, AUTORTFM_ARG_MUST_BE_ENABLED void(TOwner::* Function)(FEventMessageTag))
	{
		HandleStateClearedCallback.BindUObject(Object, Function);
	}
};

#undef UE_API
