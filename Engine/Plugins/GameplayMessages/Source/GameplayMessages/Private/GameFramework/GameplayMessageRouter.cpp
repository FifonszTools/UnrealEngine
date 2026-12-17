// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameFramework/GameplayMessageRouter.h"
#include "GameFramework/GameplayMessageReplicator.h"
#include "Engine/Engine.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GameplayMessageRouter)

DEFINE_LOG_CATEGORY(LogGameplayMessageRouter);

namespace UE
{
	namespace GameplayMessageRouter
	{
		static int32 ShouldLogMessages = 0;
		static FAutoConsoleVariableRef CVarShouldLogMessages(TEXT("GameplayMessageRouter.LogMessages"),
			ShouldLogMessages,
			TEXT("Should messages broadcast through the gameplay message router be logged?"));
	}
}

//////////////////////////////////////////////////////////////////////
// FGameplayMessageReceiverHandle

void FGameplayMessageReceiverHandle::Unregister()
{
	if (UGameplayMessageRouter* StrongSubsystem = Subsystem.Get())
	{
		StrongSubsystem->UnregisterReceiver(*this);
		Subsystem.Reset();
		Channel = FEventMessageTag();
		ID = 0;
	}
}

//////////////////////////////////////////////////////////////////////
// UGameplayMessageRouter

void UGameplayMessageRouter::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	UGameplayMessageRouter* TypedThis = Cast<UGameplayMessageRouter>(InThis);
	check(TypedThis);

	for (TPair<FEventMessageTag, FStructOnScope>& CurPair : TypedThis->SavedMessageMap)
	{
		FStructOnScope& CurStructOnScope = CurPair.Value;
		CurStructOnScope.AddReferencedObjects(Collector);
	}
}

UGameplayMessageRouter& UGameplayMessageRouter::Get(const UObject* WorldContextObject)
{
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::Assert);
	check(World);
	UGameplayMessageRouter* Router = UGameInstance::GetSubsystem<UGameplayMessageRouter>(World->GetGameInstance());
	check(Router);
	return *Router;
}

bool UGameplayMessageRouter::HasInstance(const UObject* WorldContextObject)
{
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	UGameplayMessageRouter* Router = World != nullptr ? UGameInstance::GetSubsystem<UGameplayMessageRouter>(World->GetGameInstance()) : nullptr;
	return Router != nullptr;
}

void UGameplayMessageRouter::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	FWorldDelegates::OnWorldInitializedActors.AddUObject(this, &UGameplayMessageRouter::OnWorldActorsInitialized);
	FWorldDelegates::OnWorldCleanup.AddUObject(this, &UGameplayMessageRouter::OnWorldCleanup);
}

void UGameplayMessageRouter::Deinitialize()
{
	Super::Deinitialize();

	FWorldDelegates::OnWorldInitializedActors.RemoveAll(this);
}

void UGameplayMessageRouter::BroadcastMessageInternal(FEventMessageTag Channel, const UScriptStruct* StructType, const void* MessageBytes, bool bReplicate, bool bSaveToChannel)
{
	// Log the message if enabled
	if (UE::GameplayMessageRouter::ShouldLogMessages != 0)
	{
		FString* pContextString = nullptr;
#if WITH_EDITOR
		if (GIsEditor)
		{
			extern ENGINE_API FString GPlayInEditorContextString;
			pContextString = &GPlayInEditorContextString;
		}
#endif

		FString HumanReadableMessage;
		StructType->ExportText(/*out*/ HumanReadableMessage, MessageBytes, /*Defaults=*/ nullptr, /*OwnerObject=*/ nullptr, PPF_None, /*ExportRootScope=*/ nullptr);
		UE_LOGF(LogGameplayMessageRouter, Log, "BroadcastMessage(%ls, %ls, %ls)", pContextString ? **pContextString : *GetPathNameSafe(this), *Channel.ToString(), *HumanReadableMessage);
	}

	// Broadcast the message
	bool bOnInitialTag = true;
	for (FEventMessageTag Tag = Channel; Tag.IsValid(); Tag = FEventMessageTag::FromGameplayTag(Tag.RequestDirectParent()))
	{
		if (const FChannelReceiverList* pList = ReceiverMap.Find(Tag))
		{
			// Copy in case there are removals while handling callbacks
			TArray<FGameplayMessageReceiverData> ReceiverArray(pList->Receivers);

			for (const FGameplayMessageReceiverData& Receiver : ReceiverArray)
			{
				if (bOnInitialTag || (Receiver.MatchType == EGameplayMessageMatchType::PartialMatch))
				{
					if (Receiver.bIgnorePayload)
					{
						Receiver.ReceivedCallback.ExecuteIfBound(Channel, nullptr, nullptr);
						continue;
					}

					if (Receiver.bHadValidType && !Receiver.ReceiverStructType.IsValid())
					{
						UE_LOGF(LogGameplayMessageRouter, Warning, "Receiver struct type has gone invalid on Channel %ls. Removing receiver from list", *Channel.ToString());
						UnregisterReceiverInternal(Channel, Receiver.HandleID);
						continue;
					}

					// The receiving type must be either a parent of the sending type or completely ambiguous (for internal use)
					if (!Receiver.bHadValidType || StructType->IsChildOf(Receiver.ReceiverStructType.Get()))
					{
						Receiver.ReceivedCallback.ExecuteIfBound(Channel, StructType, MessageBytes);
					}
					else
					{
						UE_LOGF(LogGameplayMessageRouter, Error, "Struct type mismatch on channel %ls (broadcast type %ls, receiver at %ls was expecting type %ls)",
							*Channel.ToString(),
							*StructType->GetPathName(),
							*Tag.ToString(),
							*Receiver.ReceiverStructType->GetPathName());
					}
				}
			}
		}
		bOnInitialTag = false;
	}

	if (bSaveToChannel)
	{
		FStructOnScope& SavedMessage = SavedMessageMap.FindOrAdd(Channel);

		if (StructType != SavedMessage.GetStruct())
		{
			// If the existing message is empty or if it currently holds a struct of a different type, we need to Initialize
			SavedMessage.Initialize(StructType);
		}

		StructType->CopyScriptStruct(SavedMessage.GetStructMemory(), MessageBytes);
	}

	if (bReplicate && MessageReplicator)
	{
		MessageReplicator->ReplicateMessage(Channel, StructType, MessageBytes);
	}
}

void UGameplayMessageRouter::K2_BroadcastMessage(FEventMessageTag Channel, const int32& Message, bool bSaveToChannel, AActor* ActorContext)
{
	// This will never be called, the exec version below will be hit instead
	check(0);
}

DEFINE_FUNCTION(UGameplayMessageRouter::execK2_BroadcastMessage)
{
	P_GET_STRUCT(FEventMessageTag, Channel);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	void* MessagePtr = Stack.MostRecentPropertyAddress;
	FStructProperty* StructProp = CastField<FStructProperty>(Stack.MostRecentProperty);

	P_GET_PROPERTY(FBoolProperty, bSaveToChannel);
	P_GET_OBJECT(AActor, ActorContext);

	P_FINISH;

	if (ensure((StructProp != nullptr) && (StructProp->Struct != nullptr) && (MessagePtr != nullptr)))
	{
		// @note: disabled the replicate bool from BP use for now
		P_THIS->BroadcastMessageInternal(Channel, StructProp->Struct, MessagePtr, false, bSaveToChannel);
	}
}

FGameplayMessageReceiverHandle UGameplayMessageRouter::RegisterReceiverInternal(FEventMessageTag Channel, FGameplayMessageReceivedDelegate&& Callback, const UScriptStruct* StructType, EGameplayMessageMatchType MatchType, bool bIgnorePayload, FGameplayMessageClearedDelegate ClearedCallback)
{
	FChannelReceiverList& List = ReceiverMap.FindOrAdd(Channel);

	FGameplayMessageReceiverData& Entry = List.Receivers.AddDefaulted_GetRef();
	Entry.ReceivedCallback = MoveTemp(Callback);
	Entry.ClearedCallback = ClearedCallback;
	Entry.ReceiverStructType = StructType;
	Entry.bHadValidType = StructType != nullptr;
	Entry.HandleID = ++List.HandleID;
	Entry.MatchType = MatchType;
	Entry.bIgnorePayload = bIgnorePayload;

	return FGameplayMessageReceiverHandle(this, Channel, Entry.HandleID);
}

void UGameplayMessageRouter::UnregisterReceiver(FGameplayMessageReceiverHandle Handle)
{
	if (Handle.IsValid())
	{
		check(Handle.Subsystem == this);

		UnregisterReceiverInternal(Handle.Channel, Handle.ID);
	}
	else
	{
		UE_LOGF(LogGameplayMessageRouter, Warning, "Trying to unregister an invalid Handle.");
	}
}

void UGameplayMessageRouter::UnregisterReceiverInternal(FEventMessageTag Channel, int32 HandleID)
{
	if (FChannelReceiverList* pList = ReceiverMap.Find(Channel))
	{
		int32 MatchIndex = pList->Receivers.IndexOfByPredicate([ID = HandleID](const FGameplayMessageReceiverData& Other) { return Other.HandleID == ID; });
		if (MatchIndex != INDEX_NONE)
		{
			pList->Receivers.RemoveAtSwap(MatchIndex);
		}

		if (pList->Receivers.Num() == 0)
		{
			ReceiverMap.Remove(Channel);
		}
	}
}

void UGameplayMessageRouter::ClearSavedMessage(FEventMessageTag Channel)
{
	int32 NumRemoved = SavedMessageMap.Remove(Channel);
	if (NumRemoved > 0)
	{
		bool bOnInitialTag = true;
		for (FEventMessageTag Tag = Channel; Tag.IsValid(); Tag = FEventMessageTag::FromGameplayTag(Tag.RequestDirectParent()))
		{
			if (const FChannelReceiverList* pList = ReceiverMap.Find(Tag))
			{
				// Copy in case there are removals while handling callbacks
				TArray<FGameplayMessageReceiverData> ReceiverArray(pList->Receivers);

				for (const FGameplayMessageReceiverData& Receiver : ReceiverArray)
				{
					if (bOnInitialTag || (Receiver.MatchType == EGameplayMessageMatchType::PartialMatch))
					{
						Receiver.ClearedCallback.ExecuteIfBound(Channel);
					}
				}
			}
			bOnInitialTag = false;
		}
	}
}

bool UGameplayMessageRouter::HasValidSavedMessage(FEventMessageTag Channel) const
{
	if (Channel.IsValid())
	{
		if (const FStructOnScope* SavedMessage = SavedMessageMap.Find(Channel))
		{
			return SavedMessage->IsValid();
		}
	}

	return false;
}

bool UGameplayMessageRouter::GetSavedMessageInternal(FEventMessageTag Channel, const UScriptStruct*& OutStructType, const void*& OutMessageBytes)
{
	if (Channel.IsValid())
	{
		if (FStructOnScope* SavedMessage = SavedMessageMap.Find(Channel))
		{
			if (SavedMessage->IsValid())
			{
				OutStructType = Cast<UScriptStruct>(SavedMessage->GetStruct());
				OutMessageBytes = SavedMessage->GetStructMemory();
				return true;
			}
			else
			{
				ClearSavedMessage(Channel);
			}
		}
	}

	OutStructType = nullptr;
	OutMessageBytes = nullptr;
	return false;
}

void UGameplayMessageRouter::OnWorldActorsInitialized(const UWorld::FActorsInitializedParams& Params)
{
	UGameInstance* GameInstance = GetGameInstance();
	check(GameInstance);

	if (Params.World && (Params.World->GetGameInstance() == GameInstance))
	{
		HandleWorldChanged(Params.World);
	}
}

void UGameplayMessageRouter::OnWorldCleanup(UWorld* OldWorld, bool bSessionEnded, bool bCleanupResources)
{
	UGameInstance* GameInstance = GetGameInstance();
	if (OldWorld && OldWorld->GetGameInstance() == GameInstance)
	{
		// Saved messages should be able to persist through world transitions but until we have a better mechanism for handling the lifetime of saved messages this is probably safest.
		SavedMessageMap.Empty();
	}
}

void UGameplayMessageRouter::HandleWorldChanged(UWorld* NewWorld)
{
	if (NewWorld && NewWorld->IsGameWorld() && NewWorld->GetNetMode() < NM_Client)
	{
		// We should not be replicating messages in release yet because work still needs to be done to optimize replication
		//MessageReplicator = NewWorld->SpawnActor<AGameplayMessageReplicator>();
	}
	else
	{
		MessageReplicator = nullptr;
	}

	// Saved messages should be able to persist through world transitions but until we have a better mechanism for handling the lifetime of saved messages this is probably safest.
	SavedMessageMap.Empty();
}
