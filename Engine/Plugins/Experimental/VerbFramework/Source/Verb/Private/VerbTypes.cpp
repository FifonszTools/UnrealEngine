// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "VerbTypes.h"

#include "VerbFilter.h"
#include "VerbUtils.h"
#include "StructUtils/StructView.h"
#include "VerbModule.h"
#include "VerbMessages/VerbMessageBase.h"
#include "IVerbParticipant.h"

FVerbHandleKey::FVerbHandleKey(const UObject* InHandleObject)
	: Key(InHandleObject)
{
}

FVerbParticipantKey::FVerbParticipantKey(TNonNullPtr<UObject> InObject)
{
	if (const IVerbParticipant* VPI = Cast<IVerbParticipant>(InObject.Get()))
	{
		if (UObject* CustomParticipant = VPI->GetVerbParticipant())
		{
			// If participant implements interface, and it's valid, use that as the standard participant
			InObject = CustomParticipant;
		}
	}
	else if (UObject* StandardObject = VerbUtils::ResolveStandardizedObjectParticipant(InObject))
	{
		// Try to find a common object that we can use to represent this participant
		// This lets the objects that stand for one player (controller, pawn, PlayerState) share one key
		InObject = StandardObject;
	}

	Key = InObject;
}

void FVerbListenerBase::OnRegistered(const FVerbHandleKey& InKey)
{
	HandleKey = InKey;
}

void FVerbListenerBase::OnUnregistered()
{
	HandleKey.Invalidate();
}

bool FVerbListenerBase::IsValid() const
{
	return HandleKey.IsValid();
}

const FVerbBroadcastContext::FNativeResolution& FVerbBroadcastContext::ResolveNative()
{
	if (bNativeResolved)
	{
		return NativeResolution;
	}
	bNativeResolved = true;
	
	if (!MessageData.IsValid())
	{
		return NativeResolution;
	}
	
	// Bail early if original message does not support native listeners
	const FVerbMessageBase& ResolvedOriginalMessage = MessageData.Get();
	if (!ResolvedOriginalMessage.SupportNativeListeners())
	{
		return NativeResolution;
	}
	
	// `CustomMessageData` is a member so it outlives this call, otherwise the view below would dangle
	// With this setup, we also only allocate memory if we absolutely need to, otherwise we just view the existing message struct
	TConstStructView DesiredMessageData = TConstStructView<FVerbMessageBase>(nullptr);
	
	// Attempt to resolve the message if applicable
	// This allows custom messages to resolve into something other than themselves (or nothing at all)
	if (ResolvedOriginalMessage.WithVerbMessageResolver())
	{
		CustomMessageData = ResolvedOriginalMessage.ResolveVerbMessage();
		if (CustomMessageData.IsValid())
		{
			DesiredMessageData = CustomMessageData;
		}
	}
	else
	{
		DesiredMessageData = MessageData;
	}
	
	// If our desired message doesn't equal the original, do some additional checks to validate we're still okay to proceed
	if (DesiredMessageData != MessageData)
	{
		if (!DesiredMessageData.IsValid())
		{
			return NativeResolution;
		}
		
		// Bail early if desired message does not support native Listeners
		if (!DesiredMessageData.Get().SupportNativeListeners())
		{
			return NativeResolution;
		}
	}
	
	NativeResolution.DesiredMessageData = DesiredMessageData;
	NativeResolution.bCanDispatch = true;
	
	return NativeResolution;
}

bool FNativeVerbListenerBase::ProcessMessage(FVerbBroadcastContext& BroadcastContext) const
{
	const FVerbBroadcastContext::FNativeResolution& Resolution = BroadcastContext.ResolveNative();
	if (!Resolution.bCanDispatch)
	{
		return false;
	}
	
	// Native listeners match the exact author: another object can share the author's participant key (a controller keys to
	// its PlayerState's bucket), and an author that implements `GetVerbParticipant` may resolve to something else after registering
	UObject* ResolvedAuthor = BroadcastContext.GetAuthor().Get();
	
	// An earlier listener's callback can destroy the author: listeners after it must not receive it.
	// An author that was already invalid when the broadcast started is left as it was.
	if (BroadcastContext.WasAuthorValidAtStart() && !::IsValid(ResolvedAuthor))
	{
		return false;
	}
	
	if (!Participants.Contains(ResolvedAuthor))
	{
		return false;
	}
	
	return ProcessMessage_Internal(ResolvedAuthor, Resolution.DesiredMessageData);
}

FNativeVerbFilterListenerBase::FNativeVerbFilterListenerBase(TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback)
	: Callback(MoveTemp(InCallback))
{
	
}

bool FNativeVerbFilterListenerBase::ProcessMessage_Internal(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData) const
{
	const TConstStructView<FVerbFilter> VerbFilter = GetVerbFilter();
	if (MessageData.IsValid() && VerbFilter.IsValid() && Callback.IsSet())
	{
		// Bail early if evaluation fails
		const FVerbFilter& ResolvedVerbFilter = VerbFilter.Get();
		if (!ResolvedVerbFilter.Evaluate(MessageData))
		{
			return false;
		}
	
		const double Delta = ResolvedVerbFilter.GetDelta(MessageData);
	
		Callback(TNonNullPtr(Author), MessageData, Delta);
		UE_LOGF(LogVerbFramework, Verbose, "Successfully Processed Verb Message: Listener: %ls | Author: %ls | Message: %ls", *ToString(), *GetNameSafe(Author), *VerbUtils::GetVerbMessageDisplayName(MessageData));
		
		return true;
	}
	
	return false;
}

bool FNativeVerbFilterListenerBase::IsValid() const
{
	return FVerbListenerBase::IsValid() && GetVerbFilter().IsValid() && Callback.IsSet();
}

#if UE_VERB_WITH_EDITOR_TOOLING
FConstStructView FNativeVerbFilterListenerBase::GetListenedFilter() const
{
	return GetVerbFilter();
}
#endif

FNativeVerbFilterListener_Shared::FNativeVerbFilterListener_Shared(const TSharedStruct<FVerbFilter>& InVerbFilter,
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback)
		: FNativeVerbFilterListenerBase(InCallback), VerbFilter(InVerbFilter)
{
}

TConstStructView<FVerbFilter> FNativeVerbFilterListener_Shared::GetVerbFilter() const
{
	return VerbFilter;
}

FString FNativeVerbFilterListener_Shared::ToString() const
{
	return FString::Printf(TEXT("F%s (%s)"), *StaticStruct()->GetName(), *VerbUtils::GetVerbFilterDisplayName(VerbFilter));
}

FNativeVerbFilterListener_Weak::FNativeVerbFilterListener_Weak(const TConstStructView<FVerbFilter>& InVerbFilter,
                                                       TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback)
		: FNativeVerbFilterListenerBase(InCallback), VerbFilter(InVerbFilter)
{
}

TConstStructView<FVerbFilter> FNativeVerbFilterListener_Weak::GetVerbFilter() const
{
	return VerbFilter;
}

FString FNativeVerbFilterListener_Weak::ToString() const
{
	return FString::Printf(TEXT("F%s (%s)"), *StaticStruct()->GetName(), *VerbUtils::GetStructDisplayName(VerbFilter));
}

FNativeVerbFilterListener_Instanced::FNativeVerbFilterListener_Instanced(const TInstancedStruct<FVerbFilter>& InVerbFilter,
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback)
		: FNativeVerbFilterListenerBase(InCallback), VerbFilter(InVerbFilter)
{
}

TConstStructView<FVerbFilter> FNativeVerbFilterListener_Instanced::GetVerbFilter() const
{
	return VerbFilter;
}

FString FNativeVerbFilterListener_Instanced::ToString() const
{
	return FString::Printf(TEXT("F%s (%s)"), *StaticStruct()->GetName(), *VerbUtils::GetVerbFilterDisplayName(VerbFilter));
}

FNativeVerbMessageTypeListener::FNativeVerbMessageTypeListener(const UScriptStruct* InVerbMessageClass,
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> InCallback)
		: Callback(MoveTemp(InCallback)), VerbMessageClass(InVerbMessageClass)
{
}

bool FNativeVerbMessageTypeListener::IsValid() const
{
	return FVerbListenerBase::IsValid() && VerbMessageClass && Callback.IsSet();
}

FString FNativeVerbMessageTypeListener::ToString() const
{
	return FString::Printf(TEXT("F%s (%s)"), *StaticStruct()->GetName(), *GetNameSafe(VerbMessageClass));
}

#if UE_VERB_WITH_EDITOR_TOOLING
const UScriptStruct* FNativeVerbMessageTypeListener::GetListenedMessageType() const
{
	return VerbMessageClass;
}
#endif

bool FNativeVerbMessageTypeListener::ProcessMessage_Internal(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData) const
{
	if (!MessageData.IsValid())
	{
		return false;
	}
	
	// Compare Struct Type
	if (!MessageData.GetScriptStruct()->IsChildOf(VerbMessageClass))
	{
		return false;
	}
	
	Callback(TNonNullPtr(Author), MessageData);
	UE_LOGF(LogVerbFramework, Verbose, "Successfully Processed Verb Message: Listener: %ls | Author: %ls | Message: %ls", *ToString(), *GetNameSafe(Author), *VerbUtils::GetVerbMessageDisplayName(MessageData));
		
	return true;
}

FVerbListenerCacheContainer::~FVerbListenerCacheContainer()
{
	// Destroy and free the default filter instances
	for (const auto& KeyValuePair : DefaultVerbFilterMap)
	{
		if (const UScriptStruct* Struct = KeyValuePair.Key.ResolveObjectPtr())
		{
			Struct->DestroyStruct(KeyValuePair.Value);
		}
		
		FMemory::Free(KeyValuePair.Value);
	}
	DefaultVerbFilterMap.Reset();
}

void FVerbListenerCacheContainer::AddStructReferencedObjects(FReferenceCollector& Collector)
{
	for (const auto& KeyValuePair : HandleToListenerMap)
	{
		TSharedStruct<FVerbListenerBase> SharedStruct = KeyValuePair.Value;
		if (SharedStruct.IsValid())
		{
			Collector.AddPropertyReferencesWithStructARO(SharedStruct.GetScriptStruct(), SharedStruct.GetPtr());
		}
	}
	
	for (const auto& KeyValuePair : ParticipantToListenersMap)
	{
		const TVerbListenerArray<TSharedStruct<FVerbListenerBase>>& ListenerArray = *KeyValuePair.Value;
		for (TSharedStruct SharedStruct : ListenerArray)
		{
			if (SharedStruct.IsValid())
			{
				Collector.AddPropertyReferencesWithStructARO(SharedStruct.GetScriptStruct(), SharedStruct.GetPtr());
			}
		}
	}
}
