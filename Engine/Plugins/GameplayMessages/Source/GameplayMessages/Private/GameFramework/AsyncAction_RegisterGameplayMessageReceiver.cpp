// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameFramework/AsyncAction_RegisterGameplayMessageReceiver.h"
#include "Engine/Engine.h"
#include "GameFramework/GameplayMessageRouter.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AsyncAction_RegisterGameplayMessageReceiver)

UAsyncAction_RegisterGameplayMessageReceiver* UAsyncAction_RegisterGameplayMessageReceiver::RegisterGameplayMessageReceiver(UObject* WorldContextObject, FEventMessageTag Channel, UScriptStruct* PayloadType, EGameplayMessageMatchType MatchType, AActor* ActorContext)
{
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	if (!World)
	{
		return nullptr;
	}

	// Use the name of the passed in ContextObject to generate a more unique base name for this Action 
	// by concatenating that UObject's name with our classname.  This is to avoid spinning inside MakeUniqueObjectName 
	// probing for a valid name since they're all just ClassName_x, where x can get pretty large
	UPackage* TransientPackage = GetTransientPackage();
	const UClass* ThisClass = UAsyncAction_RegisterGameplayMessageReceiver::StaticClass();
	const FName ActionNameConcat = FName(*FString::Printf(TEXT("%s_%s"), *WorldContextObject->GetName(), *ThisClass->GetName()));
	const FName UniqueActionName = ::MakeUniqueObjectName(TransientPackage, ThisClass, ActionNameConcat);

	UAsyncAction_RegisterGameplayMessageReceiver* Action = NewObject<UAsyncAction_RegisterGameplayMessageReceiver>(TransientPackage, UniqueActionName);
	Action->WorldPtr = World;
	Action->ChannelToRegister = Channel;
	Action->MessageStructType = PayloadType;
	Action->MessageMatchType = MatchType;
	Action->RegisterWithGameInstance(World);

	return Action;
}

void UAsyncAction_RegisterGameplayMessageReceiver::Activate()
{
	if (UWorld* World = WorldPtr.Get())
	{
		if (UGameplayMessageRouter::HasInstance(World))
		{
			UGameplayMessageRouter& Router = UGameplayMessageRouter::Get(World);

			TWeakObjectPtr<UAsyncAction_RegisterGameplayMessageReceiver> WeakThis(this);
			ReceiverHandle = Router.RegisterReceiverInternal(ChannelToRegister,
				FGameplayMessageReceivedDelegate::CreateUObject(this, &ThisClass::HandleMessageReceived)
				, MessageStructType.Get(), MessageMatchType, false,
				FGameplayMessageClearedDelegate::CreateUObject(this, &ThisClass::HandleMessageStateCleared));

			// Check for existing saved state
			const UScriptStruct* SavedStruct = nullptr;
			const void* SavedPtr = nullptr;
			if (Router.GetSavedMessageInternal(ChannelToRegister, SavedStruct, SavedPtr))
			{
				HandleMessageSavedState(ChannelToRegister, SavedStruct, SavedPtr);
			}		

			return;
		}
	}

	SetReadyToDestroy();
}

void UAsyncAction_RegisterGameplayMessageReceiver::SetReadyToDestroy()
{
	ReceiverHandle.Unregister();

	Super::SetReadyToDestroy();
}

bool UAsyncAction_RegisterGameplayMessageReceiver::GetPayload(int32& OutPayload)
{
	check(0);
	return false;
}

DEFINE_FUNCTION(UAsyncAction_RegisterGameplayMessageReceiver::execGetPayload)
{
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	void* MessagePtr = Stack.MostRecentPropertyAddress;
	FStructProperty* StructProp = CastField<FStructProperty>(Stack.MostRecentProperty);
	P_FINISH;

	bool bSuccess = false;

	// Make sure the type we are trying to get through the blueprint node matches the type of the message payload received.
	if ((StructProp != nullptr) && (StructProp->Struct != nullptr) && (MessagePtr != nullptr) && (StructProp->Struct == P_THIS->MessageStructType.Get()) && (P_THIS->ReceivedMessagePayloadPtr != nullptr))
	{
		StructProp->Struct->CopyScriptStruct(MessagePtr, P_THIS->ReceivedMessagePayloadPtr);
		bSuccess = true;
	}

	*(bool*)RESULT_PARAM = bSuccess;
}

void UAsyncAction_RegisterGameplayMessageReceiver::Unregister()
{
	SetReadyToDestroy();
}

void UAsyncAction_RegisterGameplayMessageReceiver::HandleMessageReceived(FEventMessageTag Channel, const UScriptStruct* StructType, const void* Payload)
{
	if (!MessageStructType.Get() || (MessageStructType.Get() == StructType))
	{
		ReceivedMessagePayloadPtr = Payload;

		OnMessageReceived.Broadcast(this);

		ReceivedMessagePayloadPtr = nullptr;
	}

	if (!OnMessageReceived.IsBound())
	{
		// If the BP object that created the async node is destroyed, OnMessageReceived will be unbound after calling the broadcast.
		// In this case we can safely mark this receiver as ready for destruction.
		// Need to support a more proactive mechanism for cleanup FORT-340994
		SetReadyToDestroy();
	}
}

void UAsyncAction_RegisterGameplayMessageReceiver::HandleMessageSavedState(FEventMessageTag Channel, const UScriptStruct* StructType, const void* Payload)
{
	if (!MessageStructType.Get() || (MessageStructType.Get() == StructType))
	{
		ReceivedMessagePayloadPtr = Payload;

		HandleSavedState.Broadcast(this);

		ReceivedMessagePayloadPtr = nullptr;
	}
}

void UAsyncAction_RegisterGameplayMessageReceiver::HandleMessageStateCleared(FEventMessageTag Channel)
{
	ReceivedMessagePayloadPtr = nullptr;
	
	HandleStateCleared.Broadcast(this);
}

