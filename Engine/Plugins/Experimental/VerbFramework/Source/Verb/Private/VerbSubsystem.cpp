// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "VerbSubsystem.h"
#include "VerbFilter.h"
#include "VerbListenerHandle.h"
#include "VerbModule.h"
#include "VerbUtils.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "VerbMessages/VerbMessageBase.h"
#include "IVerbParticipant.h"

namespace VerbFrameworkCVars
{
	static float VerbValidationFrequency = 300.0f;
	FAutoConsoleVariableRef CVarVerbValidationFrequency(
		TEXT("VerbFramework.ValidationFrequency"),
		VerbValidationFrequency,
		TEXT("Interval in seconds (real time) between passes that unregister stale verb listeners."));
}

#if UE_VERB_WITH_EDITOR_TOOLING
namespace UE::Verb::Debug
{
	FOnVerbMessageBroadcast& OnVerbMessageBroadcast()
	{
		static FOnVerbMessageBroadcast Delegate;
		return Delegate;
	}

	FOnVerbMessageDispatched& OnVerbMessageDispatched()
	{
		static FOnVerbMessageDispatched Delegate;
		return Delegate;
	}
}
#endif

UVerbSubsystem* UVerbSubsystem::Get(const UObject* WorldContextObject)
{
	if (!GEngine)
	{
		return nullptr;
	}
	
	const UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	if (!World)
	{
		return nullptr;
	}
	
	return World->GetSubsystem<UVerbSubsystem>();
}

void UVerbSubsystem::Deinitialize()
{
	ClearValidationTicker();
	
	// Unregister every listener so each gets OnUnregistered. Iterate a copy: UnregisterListener removes from the map
	TMap<FVerbHandleKey, const TSharedStruct<FVerbListenerBase>> HandleToListenerCopy = VerbListenerCache.HandleToListenerMap;
	for (const auto& KeyValuePair : HandleToListenerCopy)
	{
		UnregisterListener(KeyValuePair.Key);
	}
	
	Super::Deinitialize();
}

TSet<TObjectPtr<UObject>> UVerbSubsystem::GetVerbParticipants(const UVerbListenerHandle* InHandle) const
{
	return GetListenerParticipants(FVerbHandleKey(InHandle));
}

void UVerbSubsystem::RemoveVerbParticipant(const UVerbListenerHandle* InHandle, const TNonNullPtr<UObject>& Participant)
{
	RemoveListenerParticipant(FVerbHandleKey(InHandle), Participant);
}

void UVerbSubsystem::AddVerbParticipant(const UVerbListenerHandle* InHandle, const TNonNullPtr<UObject>& Participant)
{
	AddListenerParticipant(FVerbHandleKey(InHandle), Participant);
}

void UVerbSubsystem::UnregisterVerbFilter(const UVerbListenerHandle* InHandle)
{
	UnregisterListener(FVerbHandleKey(InHandle));
}

bool UVerbSubsystem::IsHandleRegistered(const UVerbListenerHandle* InHandle) const
{
	return IsListenerRegistered(FVerbHandleKey(InHandle));
}

UVerbListenerHandle* UVerbSubsystem::RegisterInstancedVerbFilter(const TInstancedStruct<FVerbFilter>& InstancedVerbFilter,
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback)
{
	if (!InstancedVerbFilter.IsValid() || !Callback.IsSet())
	{
		return nullptr;
	}
	
	UVerbListenerHandle* NewHandle = NewObject<UVerbListenerHandle>(this);
	check(NewHandle);
	const FNativeVerbFilterListener_Instanced NewListener(InstancedVerbFilter, Callback);
	const TSharedStruct<FNativeVerbFilterListener_Instanced> SharedListener = TSharedStruct<FNativeVerbFilterListener_Instanced>::Make(NewListener);
	if (RegisterListener(FVerbHandleKey(NewHandle), SharedListener))
	{
		return NewHandle;
	}
	
	return nullptr;
}

UVerbListenerHandle* UVerbSubsystem::RegisterWeakVerbFilter(const TConstStructView<FVerbFilter>& InVerbFilter,
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback)
{
	if (!InVerbFilter.IsValid() || !Callback.IsSet())
	{
		return nullptr;
	}
	
	UVerbListenerHandle* NewHandle = NewObject<UVerbListenerHandle>(this);
	check(NewHandle);
	const FNativeVerbFilterListener_Weak NewListener(InVerbFilter, Callback);
	const TSharedStruct<FNativeVerbFilterListener_Weak> SharedListener = TSharedStruct<FNativeVerbFilterListener_Weak>::Make(NewListener);
	if (RegisterListener(FVerbHandleKey(NewHandle), SharedListener))
	{
		return NewHandle;
	}
	
	return nullptr;
}

UVerbListenerHandle* UVerbSubsystem::RegisterSharedVerbFilter(const TSharedStruct<FVerbFilter>& SharedVerbFilter,
                                                              TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& Callback)
{
	if (!Callback.IsSet() || !SharedVerbFilter.IsValid())
	{
		return nullptr;
	}
	
	UVerbListenerHandle* NewHandle = NewObject<UVerbListenerHandle>(this);
	check(NewHandle);
	const FNativeVerbFilterListener_Shared NewListener(SharedVerbFilter, Callback);
	const TSharedStruct<FNativeVerbFilterListener_Shared> SharedListener = TSharedStruct<FNativeVerbFilterListener_Shared>::Make(NewListener);
	if (RegisterListener(FVerbHandleKey(NewHandle), SharedListener))
	{
		return NewHandle;
	}
	
	return nullptr;
}

void UVerbSubsystem::UnregisterListener(const FVerbHandleKey& InKey)
{
	if (const TSharedStruct<FVerbListenerBase>* FoundData = VerbListenerCache.HandleToListenerMap.Find(InKey))
	{
		const TSharedStruct<FVerbListenerBase>& VerbListenerInstance = *FoundData;
		if (VerbListenerInstance.IsValid())
		{
			FVerbListenerBase& VerbListener = VerbListenerInstance.Get();
			
			// Remove all participants
			TSet<TObjectPtr<UObject>> ParticipantsCopy = VerbListener.GetParticipants();
			for (const TObjectPtr<UObject>& Participant : ParticipantsCopy)
			{
				if (Participant)
				{
					RemoveListenerParticipant(InKey, Participant.Get());
				}
			}
			
			VerbListener.OnUnregistered();
		}
		
		// Now remove it from the cache
		VerbListenerCache.HandleToListenerMap.Remove(InKey);

		if (VerbListenerCache.IsEmpty())
		{
			ClearValidationTicker();
		}
	}
}

bool UVerbSubsystem::IsListenerRegistered(const FVerbHandleKey& InKey) const
{
	return VerbListenerCache.HandleToListenerMap.Contains(InKey);
}

UVerbListenerHandle* UVerbSubsystem::RegisterVerbMessage(const UScriptStruct* MessageType,
	const TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)>& Callback)
{
	if (!MessageType)
	{
		return nullptr;
	}
	
	UVerbListenerHandle* NewHandle = NewObject<UVerbListenerHandle>(this);
	check(NewHandle);
	const FNativeVerbMessageTypeListener NewListener(MessageType, Callback);
	const TSharedStruct<FNativeVerbMessageTypeListener> SharedListener = TSharedStruct<FNativeVerbMessageTypeListener>::Make(NewListener);
	if (RegisterListener(FVerbHandleKey(NewHandle), SharedListener))
	{
		return NewHandle;
	}
	
	return nullptr;
}

FConstStructView UVerbSubsystem::GetOrCreateDefaultFilterStruct(const UScriptStruct* ScriptStruct)
{
	if (!ScriptStruct)
	{
		return FConstStructView();
	}
	
	if (!ScriptStruct->IsChildOf(FVerbFilter::StaticStruct()))
	{
		return FConstStructView();
	}
	
	uint8* DefaultData = VerbListenerCache.DefaultVerbFilterMap.FindRef(ScriptStruct);
	if (!DefaultData)
	{
		// Create the shared default instance for this filter type; freed in ~FVerbListenerCacheContainer
		const int32 MinAlignment = ScriptStruct->GetMinAlignment();
		const int32 RequiredSize = ScriptStruct->GetStructureSize();
		
		// Allocate exactly the struct's size and minimum alignment
		DefaultData = static_cast<uint8*>(FMemory::Malloc(FMath::Max(1, RequiredSize), MinAlignment));
		ScriptStruct->InitializeStruct(DefaultData);
		VerbListenerCache.DefaultVerbFilterMap.Add(ScriptStruct, DefaultData);
	}
	
	return FConstStructView(ScriptStruct, DefaultData);
}

TSet<TObjectPtr<UObject>> UVerbSubsystem::GetListenerParticipants(const FVerbHandleKey& InKey) const
{
	if (const TSharedStruct<FVerbListenerBase>* FoundData = VerbListenerCache.HandleToListenerMap.Find(InKey))
	{
		const TSharedStruct<FVerbListenerBase>& VerbListenerInstance = *FoundData;
		if (!VerbListenerInstance.IsValid())
		{
			return {};
		}
		
		const FVerbListenerBase& VerbListenerData = VerbListenerInstance.Get();
		return VerbListenerData.GetParticipants();
	}
	
	return {};
}

void UVerbSubsystem::RemoveListenerParticipant(const FVerbHandleKey& InKey, TNonNullPtr<UObject> Participant)
{
	if (const TSharedStruct<FVerbListenerBase>* FoundData = VerbListenerCache.HandleToListenerMap.Find(InKey))
	{
		const TSharedStruct<FVerbListenerBase>& VerbListenerInstance = *FoundData;
		if (!VerbListenerInstance.IsValid())
		{
			return;
		}
		
		// Check if we want to modify the incoming participant
		if (const IVerbParticipant* VPI = Cast<IVerbParticipant>(Participant.Get()))
		{
			if (UObject* CustomParticipant = VPI->GetVerbParticipant())
			{
				Participant = CustomParticipant;
			}
		}
		
		FVerbListenerBase& VerbListener = VerbListenerInstance.Get();
		if (VerbListener.TryRemoveParticipant(Participant))
		{
			// Update separate participant cache
			if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundListeners = VerbListenerCache.ParticipantToListenersMap.Find(Participant))
			{
				TVerbListenerArray<TSharedStruct<FVerbListenerBase>>& ParticipantListeners = **FoundListeners;
				if (ParticipantListeners.Contains(VerbListenerInstance))
				{
					ParticipantListeners.Remove(VerbListenerInstance);
					
					// Not while it is locked: a broadcast is iterating this array, and dropping the map entry would destroy it under that loop.
					if (ParticipantListeners.IsEmpty() && !ParticipantListeners.IsLocked())
					{
						VerbListenerCache.ParticipantToListenersMap.Remove(Participant);
					}
				}
			}
			
			UE_LOGF(LogVerbFramework, Verbose, "Removed Participant [%ls] using Verb Handle [%ls]", *GetNameSafe(Participant.Get()), *InKey.ToString());
		}
	}
}

void UVerbSubsystem::AddListenerParticipant(const FVerbHandleKey& InKey, TNonNullPtr<UObject> Participant)
{
	if (const TSharedStruct<FVerbListenerBase>* FoundData = VerbListenerCache.HandleToListenerMap.Find(InKey))
	{
		const TSharedStruct<FVerbListenerBase>& VerbListenerInstance = *FoundData;
		if (!VerbListenerInstance.IsValid())
		{
			return;
		}
		
		// Check if we want to modify the incoming participant
		if (const IVerbParticipant* VPI = Cast<IVerbParticipant>(Participant.Get()))
		{
			if (UObject* CustomParticipant = VPI->GetVerbParticipant())
			{
				Participant = CustomParticipant;
			}
		}
		
		FVerbListenerBase& VerbListenerData = VerbListenerInstance.Get();
		if (VerbListenerData.TryAddParticipant(Participant))
		{
			// Update separate cache for participants
			TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>& ParticipantListeners = VerbListenerCache.ParticipantToListenersMap.FindOrAdd(Participant);
			if (!ParticipantListeners)
			{
				ParticipantListeners = MakeShared<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>();
			}
			
			if (!ParticipantListeners->Contains(VerbListenerInstance))
			{
				ParticipantListeners->Add(VerbListenerInstance);
			}
			
			UE_LOGF(LogVerbFramework, Verbose, "Added Participant [%ls] using Verb Handle [%ls]", *GetNameSafe(Participant.Get()), *InKey.ToString());
		}
	}
}

void UVerbSubsystem::BroadcastVerbMessage(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData)
{
	// Check if we want to modify the broadcasting participant
	if (const IVerbParticipant* VPI = Cast<IVerbParticipant>(Author.Get()))
	{
		if (UObject* CustomParticipant = VPI->GetVerbParticipant())
		{
			Author = CustomParticipant;
		}
	}

#if UE_VERB_WITH_EDITOR_TOOLING
	UE::Verb::Debug::OnVerbMessageBroadcast().Broadcast(*this, Author, MessageData);
	int32 ToolingNumDelivered = 0;
#endif

	if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundListenerArray = VerbListenerCache.ParticipantToListenersMap.Find(Author))
	{
		// Held for the whole dispatch: a listener callback can drop this participant's map entry, and the array has to outlive that.
		const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>> ListenerArrayPtr = *FoundListenerArray;
		TVerbListenerArray<TSharedStruct<FVerbListenerBase>>& ListenerArray = *ListenerArrayPtr;
		UE_LOGF(LogVerbFramework, Verbose, "Attempting to Process Verb Message [%ls] from Participant [%ls]. Num Listeners=%d", *VerbUtils::GetVerbMessageDisplayName(MessageData), *GetNameSafe(Author.Get()), ListenerArray.Num());

		// One context per broadcast: native listeners share one lazily resolved message view and match the redirected Author exactly.
		// Bridge listeners may resolve the message and the author again themselves.
		FVerbBroadcastContext BroadcastContext(Author, MessageData);

		{
			// Locked for the whole dispatch: a listener that unregisters itself from its own callback must empty this array, not destroy it under the loop below.
			const TVerbListenerArrayLock ListenerArrayLock(ListenerArray);
			
			int32 SuccessCount = 0;
			for (const TSharedStruct<FVerbListenerBase>& ListenerDataInstance : ListenerArray)
			{
				if (!ListenerDataInstance.IsValid())
				{
					continue;
				}
				
				const FVerbListenerBase& VerbListener = ListenerDataInstance.Get();
				if (!VerbListener.IsValid())
				{
					continue;
				}
				
				if (VerbListener.ProcessMessage(BroadcastContext))
				{
					SuccessCount++;
				}
			}
			
			UE_LOGF(LogVerbFramework, Verbose, "Finished Processing Verb Message [%ls] from Author [%ls]. Delivered=%d", *VerbUtils::GetVerbMessageDisplayName(MessageData), *GetNameSafe(Author.Get()), SuccessCount);
#if UE_VERB_WITH_EDITOR_TOOLING
			ToolingNumDelivered = SuccessCount;
#endif
		}
		
		// The dispatch is over, so drop an entry a listener emptied during it, unless an outer broadcast still holds the lock.
		if (const TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>* FoundEmptiedArray = VerbListenerCache.ParticipantToListenersMap.Find(Author))
		{
			const TVerbListenerArray<TSharedStruct<FVerbListenerBase>>& EmptiedArray = **FoundEmptiedArray;
			if (EmptiedArray.IsEmpty() && !EmptiedArray.IsLocked())
			{
				VerbListenerCache.ParticipantToListenersMap.Remove(Author);
			}
		}
	}

#if UE_VERB_WITH_EDITOR_TOOLING
	UE::Verb::Debug::OnVerbMessageDispatched().Broadcast(*this, Author, MessageData, ToolingNumDelivered);
#endif
}

bool UVerbSubsystem::RegisterListener(const FVerbHandleKey& DesiredKey, const TSharedStruct<FVerbListenerBase>& SharedListener)
{
	if (!DesiredKey.IsValid() || !SharedListener.IsValid())
	{
		UE_LOGF(LogVerbFramework, Error, "Failed to register verb listener: the handle key or listener is invalid.");
		return false;
	}
	
	if (VerbListenerCache.HandleToListenerMap.Contains(DesiredKey))
	{
		// Key already registered
		UE_LOGF(LogVerbFramework, Warning, "Failed to register verb listener: handle key [%ls] is already registered", *DesiredKey.ToString());
		return false;
	}
	
	VerbListenerCache.HandleToListenerMap.Add(DesiredKey, SharedListener);
	
	FVerbListenerBase& VerbListener = SharedListener.Get();
	VerbListener.OnRegistered(DesiredKey);
	
	TryStartValidationTicker();
	
	UE_LOGF(LogVerbFramework, Verbose, "Registered verb listener [%ls] with handle [%ls]", *VerbListener.ToString(), *DesiredKey.ToString());
	
	return true;
}

void UVerbSubsystem::TryStartValidationTicker()
{
	if (!ValidateListenerCacheTickerHandle.IsValid())
	{
		const FTickerDelegate NewDelegate = FTickerDelegate::CreateUObject(this, &ThisClass::OnValidationTickerElapsed);
		ValidateListenerCacheTickerHandle = FTSTicker::GetCoreTicker().AddTicker(NewDelegate, VerbFrameworkCVars::VerbValidationFrequency);
	}
}
void UVerbSubsystem::ClearValidationTicker()
{
	FTSTicker::GetCoreTicker().RemoveTicker(ValidateListenerCacheTickerHandle);
	ValidateListenerCacheTickerHandle.Reset();
}

bool UVerbSubsystem::OnValidationTickerElapsed(float DeltaTime)
{
	// Check for Stale Handles or Listeners. Collected first so we only read the live map while iterating it
	TArray<FVerbHandleKey> StaleKeys;
	for (const auto& KeyValuePair : VerbListenerCache.HandleToListenerMap)
	{
		if (!KeyValuePair.Key.IsValid() || !KeyValuePair.Value.IsValid() || !KeyValuePair.Value.Get().IsValid())
		{
			StaleKeys.Add(KeyValuePair.Key);
		}
	}

	for (const FVerbHandleKey& StaleKey : StaleKeys)
	{
		UnregisterListener(StaleKey);
	}

	if (VerbListenerCache.IsEmpty())
	{
		ClearValidationTicker();
		return false;
	}
	
	return true;
}
