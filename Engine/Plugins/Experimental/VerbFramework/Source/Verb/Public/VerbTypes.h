// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VerbListenerArray.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/SharedStruct.h"
#include "StructUtils/StructView.h"
#include "Templates/SharedPointer.h"
#include "Templates/SubclassOf.h"
#include "UObject/ObjectKey.h"
#include "VerbTypes.generated.h"

/**
 * Guards every addition that exists only for editor tooling (the VerbToolset module): observer delegates, read-only cache
 * access and listener introspection. Never put a UPROPERTY or UFUNCTION inside a block guarded by it: UHT does not know
 * this macro, so it parses the block as code that does not change code generation, and it rejects a UPROPERTY or UFUNCTION
 * there ("must not be inside preprocessor blocks"). Plain virtuals and functions inside the block are fine.
 * Defined unconditionally: it changes the vtable of FVerbListenerBase, so every module must see the same value. Do not
 * predefine it.
 */
#define UE_VERB_WITH_EDITOR_TOOLING (WITH_EDITOR && !UE_BUILD_SHIPPING)

#define UE_API VERB_API

struct FVerbFilter;
struct FVerbMessageBase;
class APlayerState;

/** Identifies one listener registration by its handle object. Weak: does not keep the handle alive. */
USTRUCT(MinimalAPI)
struct FVerbHandleKey
{
	GENERATED_BODY()
	
	FVerbHandleKey() = default;
	/**
	 * InHandleObject must be a listener handle created for this registration; the handle object's identity is the key.
	 * A handle created by a bridge module belongs to that bridge, which converts its participants before they reach the core.
	 */
	explicit UE_API FVerbHandleKey(const UObject* InHandleObject);
	
	friend uint32 GetTypeHash(const FVerbHandleKey& InVerbHandleKey)
	{
		return GetTypeHash(InVerbHandleKey.Key);
	}
	
	friend bool operator==(const FVerbHandleKey& Lhs, const FVerbHandleKey& Rhs)
	{
		return Lhs.Key == Rhs.Key;
	}
	
	/** True if this handle key points to a live source object */
	bool IsValid() const
	{
		return Key.ResolveObjectPtr() != nullptr;
	}
	
	/** Clears the key; IsValid() is false afterwards */
	void Invalidate()
	{
		Key = nullptr;
	}
	
	/** The handle object's name, or "None" if it is gone */
	FString ToString() const
	{
		return GetNameSafe(Key.ResolveObjectPtr());
	}
	
	/** The handle object cast to T, or nullptr if it is gone or is not a T */
	template <typename T = UObject>
	T* Resolve() const
	{
		return Cast<T>(Key.ResolveObjectPtr());
	}
	
protected:
	FObjectKey Key;
};

/**
 * Participant-index key. An IVerbParticipant keys to its GetVerbParticipant() result (itself if null); an object tied to a
 * player (PlayerState, controller or pawn with a PlayerState, or object outered to a PlayerState) keys to the PlayerState; anything else keys to itself.
 * Native listeners receive a broadcast only when its author, after IVerbParticipant redirection, is one of their stored
 * participants (also stored after redirection); sharing a key is not enough.
 */
USTRUCT(MinimalAPI)
struct FVerbParticipantKey
{
	GENERATED_BODY()
	
	FVerbParticipantKey() = default;
	UE_API FVerbParticipantKey(TNonNullPtr<UObject> InObject);
	
	friend uint32 GetTypeHash(const FVerbParticipantKey& InVerbHandleKey)
	{
		return GetTypeHash(InVerbHandleKey.Key);
	}
	
	friend bool operator==(const FVerbParticipantKey& Lhs, const FVerbParticipantKey& Rhs)
	{
		return Lhs.Key == Rhs.Key;
	}
	
	/** True if this key points to a live source object */
	bool IsValid() const
	{
		return Key.ResolveObjectPtr() != nullptr;
	}
	
	/** The key object cast to T, or null if it is gone or is not a T. Returns UObject*, not T*: cast the result to use it as a T */
	template<typename T = UObject>
	UObject* ResolveParticipant() const
	{
		return Cast<T>(Key.ResolveObjectPtr());
	}
	
protected:
	FObjectKey Key;
};

/**
 * Message data for one broadcast, shared by every listener it reaches.
 * The native view resolves once, on first use, so a broadcast that reaches no native listener never pays for it.
 */
struct FVerbBroadcastContext : public FNoncopyable
{
	FVerbBroadcastContext(TNonNullPtr<UObject> InAuthor, const TConstStructView<FVerbMessageBase>& InMessageData)
		: Author(InAuthor)
		, MessageData(InMessageData)
		, bAuthorValidAtStart(IsValid(InAuthor.Get()))
	{
	}

	/** The author of this broadcast; UVerbSubsystem passes it after IVerbParticipant redirection */
	TNonNullPtr<UObject> GetAuthor() const { return Author; }
	
	/** True if the author was valid when the broadcast started */
	bool WasAuthorValidAtStart() const { return bAuthorValidAtStart; }
	/** The message as broadcast, before ResolveNative() */
	const TConstStructView<FVerbMessageBase>& GetMessageData() const { return MessageData; }
	
	/** Native view of this broadcast. bCanDispatch false means no native listener can match. */
	struct FNativeResolution
	{
		/** The message native listeners receive: the broadcast message, or its ResolveVerbMessage() result */
		TConstStructView<FVerbMessageBase> DesiredMessageData;
		bool bCanDispatch = false;
	};
	
	/** Resolves the native view on the first call; later calls return the same result */
	UE_API const FNativeResolution& ResolveNative();
	
protected:
	TNonNullPtr<UObject> Author;
	TConstStructView<FVerbMessageBase> MessageData;
	
	FNativeResolution NativeResolution;
	
	/** Owns the memory that NativeResolution.DesiredMessageData may only view */
	TInstancedStruct<FVerbMessageBase> CustomMessageData;
	
	bool bNativeResolved = false;
	
	bool bAuthorValidAtStart = false;
};

/** 
 * Base for listeners stored in UVerbSubsystem: one per handle, holding the authors it accepts.
 * Listeners are shared by native code and bridge modules, so a listener can respond to messages
 * broadcast natively or through a bridge
 */
USTRUCT(MinimalAPI)
struct FVerbListenerBase
{
	GENERATED_BODY()
	virtual ~FVerbListenerBase() = default;
	FVerbListenerBase() = default;
	
	// Changes only this set, not the subsystem's participant index: use UVerbSubsystem::AddListenerParticipant / RemoveListenerParticipant
	bool TryAddParticipant(TNonNullPtr<UObject> Participant)
	{
		if (!Participants.Contains(Participant))
		{
			Participants.Add(Participant);
			return true;
		}
		
		return false;
	}
	
	/** Removes from this set only, like TryAddParticipant. False if Participant was not in the set */
	bool TryRemoveParticipant(TNonNullPtr<UObject> Participant)
	{
		if (Participants.Contains(Participant))
		{
			Participants.Remove(Participant);
			return true;
		}
		
		return false;
	}
	
	/** The participants this listener accepts */
	const TSet<TObjectPtr<UObject>>& GetParticipants() const
	{
		return Participants;
	}
	
	/** The key set by OnRegistered; invalid after unregistering or once the handle is gone */
	const FVerbHandleKey& GetHandleKey() const { return HandleKey; }
	
	/** Called on registration; stores the key. Overrides must call the base, or IsValid() stays false */
	UE_API virtual void OnRegistered(const FVerbHandleKey& InKey);
	/** Called on unregistration, after the participants are removed; clears the key */
	UE_API virtual void OnUnregistered();
	/** Called per broadcast whose author shares a participant key with a participant. True if delivered */
	virtual bool ProcessMessage(FVerbBroadcastContext& BroadcastContext) const PURE_VIRTUAL(FVerbListenerBase::ProcessMessage, return false; );
	/** False once the handle is gone or unregistered. Invalid listeners are skipped and later unregistered */
	UE_API virtual bool IsValid() const;
	/** Description used in logs; empty by default */
	virtual FString ToString() const { return FString(); }
	virtual void AddStructReferencedObjects(FReferenceCollector& Collector) {}

#if UE_VERB_WITH_EDITOR_TOOLING
	/** Message type this listener matches by type, or null. For tooling only. */
	virtual const UScriptStruct* GetListenedMessageType() const { return nullptr; }

	/** Filter this listener evaluates, if it holds one as a struct; empty otherwise. For tooling only. */
	virtual FConstStructView GetListenedFilter() const { return FConstStructView(); }
#endif

protected:
	/** Authors this listener accepts, stored after IVerbParticipant redirection */
	UPROPERTY()
	TSet<TObjectPtr<UObject>> Participants;
	
	/** 
	 * Handle this listener was registered against. Once the handle is garbage collected the listener is invalid:
	 * dispatch skips it, and the next validation pass unregisters it.
	 */
	FVerbHandleKey HandleKey;
};

template<>
struct TStructOpsTypeTraits<FVerbListenerBase> : public TStructOpsTypeTraitsBase2<FVerbListenerBase>
{
	enum
	{
		WithAddStructReferencedObjects = true,
		WithPureVirtual = true
	};
};

/** Base listener for Verb messages delivered to native code. Matches the exact author, whether the message was broadcast natively or through a bridge */
USTRUCT()
struct FNativeVerbListenerBase : public FVerbListenerBase
{
	GENERATED_BODY()
	
	// Uses the native message view (resolved once per broadcast) and requires the exact author to be a participant
	virtual bool ProcessMessage(FVerbBroadcastContext& BroadcastContext) const override;
	
protected:
	/** Called after the base checks pass (native resolution, exact author); derived listeners apply their own matching and run the callback. Returns true if delivered. */
	virtual bool ProcessMessage_Internal(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData) const PURE_VIRTUAL(FNativeVerbListenerBase::ProcessMessage_Internal, return false; );
};

template<>
struct TStructOpsTypeTraits<FNativeVerbListenerBase> : public TStructOpsTypeTraitsBase2<FNativeVerbListenerBase>
{
	enum
	{
		WithPureVirtual = true
	};
};

/** Base Verb Listener to evaluate incoming native messages against a Verb Filter */
USTRUCT()
struct FNativeVerbFilterListenerBase : public FNativeVerbListenerBase
{
	GENERATED_BODY()
	
	FNativeVerbFilterListenerBase() = default;
	FNativeVerbFilterListenerBase(TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback);
	
	/** The filter this listener evaluates. An invalid view makes the listener invalid */
	virtual TConstStructView<FVerbFilter> GetVerbFilter() const PURE_VIRTUAL(FNativeVerbFilterListenerBase::GetVerbFilter, return TConstStructView<FVerbFilter>(););
	virtual bool IsValid() const override;
#if UE_VERB_WITH_EDITOR_TOOLING
	virtual FConstStructView GetListenedFilter() const override;
#endif

protected:
	virtual bool ProcessMessage_Internal(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData) const override;
	
	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> Callback = TFunction<void(
		TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>(nullptr);
};

template<>
struct TStructOpsTypeTraits<FNativeVerbFilterListenerBase> : public TStructOpsTypeTraitsBase2<FNativeVerbFilterListenerBase>
{
	enum
	{
		WithPureVirtual = true
	};
};

/** Filter listener that stores its filter as a shared struct */
USTRUCT()
struct FNativeVerbFilterListener_Shared : public FNativeVerbFilterListenerBase
{
	GENERATED_BODY()
	FNativeVerbFilterListener_Shared() = default;
	FNativeVerbFilterListener_Shared(const TSharedStruct<FVerbFilter>& InVerbFilter, TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback);
	
	virtual TConstStructView<FVerbFilter> GetVerbFilter() const override;
	virtual FString ToString() const override;
	
protected:
	TSharedStruct<FVerbFilter> VerbFilter;
};

/** Filter listener that holds a non-owning view of its filter (not a garbage-collection weak pointer); the registrant keeps the filter memory alive until unregistering */
USTRUCT()
struct FNativeVerbFilterListener_Weak : public FNativeVerbFilterListenerBase
{
	GENERATED_BODY()
	
	FNativeVerbFilterListener_Weak() = default;
	FNativeVerbFilterListener_Weak(const TConstStructView<FVerbFilter>& InVerbFilter, TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback);
	
	virtual TConstStructView<FVerbFilter> GetVerbFilter() const override;
	virtual FString ToString() const override;
	
protected:
	TConstStructView<FVerbFilter> VerbFilter;
};

/** Filter listener that stores its filter as an instanced struct */
USTRUCT()
struct FNativeVerbFilterListener_Instanced : public FNativeVerbFilterListenerBase
{
	GENERATED_BODY()
	
	FNativeVerbFilterListener_Instanced() = default;
	FNativeVerbFilterListener_Instanced(const TInstancedStruct<FVerbFilter>& InVerbFilter, TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>& InCallback);
	
	virtual TConstStructView<FVerbFilter> GetVerbFilter() const override;
	virtual FString ToString() const override;
	
protected:
	TInstancedStruct<FVerbFilter> VerbFilter;
};

/** Listener that runs its callback for messages of VerbMessageClass or a struct derived from it. No filter, no delta. */
USTRUCT()
struct FNativeVerbMessageTypeListener : public FNativeVerbListenerBase
{
	GENERATED_BODY()
	
	FNativeVerbMessageTypeListener() = default;
	FNativeVerbMessageTypeListener(const UScriptStruct* InVerbMessageClass, TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> InCallback);
	
	virtual bool IsValid() const override;
	virtual FString ToString() const override;
#if UE_VERB_WITH_EDITOR_TOOLING
	virtual const UScriptStruct* GetListenedMessageType() const override;
#endif

protected:
	virtual bool ProcessMessage_Internal(TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData) const override;

	TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> Callback = TFunction<void(
		TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)>(nullptr);
	
	/** Message type this listener matches. Despite the name, it holds a UScriptStruct (a struct type), not a UClass */
	UPROPERTY()
	TObjectPtr<const UScriptStruct> VerbMessageClass = nullptr;
};

/** Listener storage for UVerbSubsystem: the owning handle map, the participant dispatch index and the shared default filter instances */
USTRUCT(MinimalAPI)
struct FVerbListenerCacheContainer
{
	GENERATED_BODY()
	
	FVerbListenerCacheContainer() = default;
	~FVerbListenerCacheContainer();
	
	/** True if no listener is registered and the participant index is empty */
	bool IsEmpty() const
	{
		return HandleToListenerMap.IsEmpty() && ParticipantToListenersMap.IsEmpty();
	}
	
	/** Reports the listeners' UObject references to the garbage collector */
	void AddStructReferencedObjects(FReferenceCollector& Collector);
	
	/** Owning map from handle key to its listener. A listener is registered exactly when it has an entry here. */
	TMap<FVerbHandleKey, const TSharedStruct<FVerbListenerBase>> HandleToListenerMap;
	
	/** Dispatch index: for each participant key, the listeners that added a participant under that key */
	// Indirect so an array keeps its address when map growth relocates entries, and outlives removal of its own entry mid-broadcast.
	// Every value is non-null: AddListenerParticipant's FindOrAdd is the sole producer and fills a null entry before anything else can read it.
	TMap<FVerbParticipantKey, TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>> ParticipantToListenersMap;
	
	/** Map to retrieve the default struct data for a struct based filter type */
	TMap<TObjectKey<UScriptStruct>, uint8*> DefaultVerbFilterMap;
};

template<>
struct TStructOpsTypeTraits<FVerbListenerCacheContainer> : public TStructOpsTypeTraitsBase2<FVerbListenerCacheContainer>
{
	enum
	{
		WithAddStructReferencedObjects = true,
	};
};

#undef UE_API