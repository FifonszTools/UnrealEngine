// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Assets/AssetTypes.h"
#include "Containers/Ticker.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/World.h"
#include "FieldNotificationId.h"
#include "LocalizableMessage.h"
#include "Net/Serialization/FastArraySerializer.h"
#include "PropertyInterface/PropertyInterfaceKey.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakFieldPtr.h"
#include "VerseContentScope.h"
#include "VerseField.h"
#include "VerseVM/VVMNames.h"

#include "Assets.property_interface_UE5_definition.gen.h"
#include "Assets.parameterized_property_interface.gen.h"

#include "VerseParameterizedPropertyInterface.generated.h"

#define UE_API VERSEASSETS_API

struct FEdGraphPinType;
struct FVerseValue;
class AVersePerPlayerDataReplication;
class APlayerController;
class UPropertyInterface;

namespace verse { class parameterized_property_interface; }

USTRUCT()
struct FPropertyInterfaceMessageReplicatorItem : public FFastArraySerializerItem
{
	GENERATED_BODY()

public:
	FPropertyInterfaceMessageReplicatorItem() = default;
	FPropertyInterfaceMessageReplicatorItem(FName InPropertyName, int32 InArrayIndex, FLocalizableMessage& InMessage);

	UPROPERTY()
	FName PropertyName = NAME_None;

	UPROPERTY()
	int32 ArrayIndex = 0;

	UPROPERTY()
	FLocalizableMessage Message;
};

USTRUCT()
struct FPropertyInterfaceMessageReplicatorArray : public FFastArraySerializer
{
	GENERATED_BODY()

public:
	//~ Begin of FFastArraySerializer
	void PostReplicatedAdd(const TArrayView<int32> AddedIndices, int32 FinalSize);
	void PostReplicatedChange(const TArrayView<int32>& ChangedIndices, int32 FinalSize);
	//~ End of FFastArraySerializer

	void AddOrReplace(FName PropertyName, FLocalizableMessage Message, int32 ArrayIndex = 0);

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParms);

	TWeakObjectPtr<verse::parameterized_property_interface> OwningPropertyInterface;

	UPROPERTY()
	TArray<FPropertyInterfaceMessageReplicatorItem> Items;
};

template<>
struct TStructOpsTypeTraits<FPropertyInterfaceMessageReplicatorArray> : public TStructOpsTypeTraitsBase2<FPropertyInterfaceMessageReplicatorArray>
{
	enum
	{
		WithNetDeltaSerializer = true,
	};
};

/**
 * Base class used for 2 way properties replication.
 * This class is necessary for 2 reasons:
 * - it allows to force a replication to the client, even if network layer judge that it is not necessary because the value didn't change. It can be wrong because the client
 *   can ask for a value change via an RPC, and the server has to confirm/correct the value to the client, to ensure both are in synch with a valid value.
 * - (still to implement in an upcoming CL=>) it will ensure that we don't push outdated value to client (or at least allows the client to filter out those values),
 *   in the case the client change the value a first time, then change it a second time before getting the answer back from the server. The typical use case for that
 *   is if a slider is moved with auto repeat: without this system, the slider may jump back to a previous position when receiving the correction from the server.
 * A good optimization would be to use a USTRUCT instead of a UCLASS, but some limitation of USTRUCT prevented that. Would be good to try again to do that.
 */
UCLASS(MinimalAPI, abstract)
class UPropertyInterfaceValueBase : public UObject
{
	GENERATED_BODY()

protected:
	UPropertyInterfaceValueBase() = default;
	UE_API UPropertyInterfaceValueBase(FName InPropertyName, int32 InID);
	virtual ~UPropertyInterfaceValueBase() = default;

	UE_API void UpdateProperty();

public:
	static UE_API const TArray<TSubclassOf<UPropertyInterfaceValueBase>>& GetPropertyInterfaceValueTypes();

	virtual bool IsSupportedForNetworking() const override
	{
		return true;
	}

	UE_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	virtual bool IsTypeSubscribable(const FEdGraphPinType& Type) const PURE_VIRTUAL(UPropertyInterfaceValueBase::GatherSubscribableTypes, return false;)
	virtual bool CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const PURE_VIRTUAL(UPropertyInterfaceValueBase::CheckHandleSubscribablePropertyValueChanged, return false;)
	virtual UPropertyInterfaceValueBase* ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const PURE_VIRTUAL(UPropertyInterfaceValueBase::ConstructValue, return nullptr;)
	virtual FString GetVerseValueTypeNameString(const FProperty* ValueProperty) const PURE_VIRTUAL(UPropertyInterfaceValueBase::GetVerseValueTypeNameString, return TEXT("");)
	virtual bool CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const PURE_VIRTUAL(UPropertyInterfaceValueBase::GatherSubscribableTypes, return false;)
	virtual bool SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const PURE_VIRTUAL(UPropertyInterfaceValueBase::SendLocalValueToServer, return false;)

	UPROPERTY(Replicated)
	FName PropertyName = NAME_None;

	/**
	 * An ID to ensure that when this info is replicated to the client we can know if it is still relevant: it could be the result of a change sent by the client to the server, 
	 * and more recent changes could be on their way. The goal of that is to avoid the client slider to change back to a value it had in the past, resulting in jump when using auto repeat.
	 */
	//TODO: for this initial version, a new ClientID will be sent to the client at each server change. This will be change in an upcoming CL.
	UPROPERTY(ReplicatedUsing = OnRep_ClientID)
	int32 ClientID = 0;

	/**
	 * An ID to ensure that when this info is send back to the server, we can know if it is still relevant: if it was send by an outdated client,
	 * we will ignore it to avoid overriding a value set from server Verse UI code.
	 */
	 //TODO: for this initial version, ServerID is not used yet. This will be change in an upcoming CL.
	UPROPERTY(Replicated)
	int32 ServerID = 0;

	UPROPERTY(Replicated)
	TObjectPtr<UParameterizePropertyInterfaceBase> Owner;

private:
	UFUNCTION()
	void OnRep_ClientID() { UpdateProperty(); }
};

UCLASS()
class UPropertyInterfaceBoolValue : public UPropertyInterfaceValueBase 
{
	GENERATED_BODY()

public:
	UPropertyInterfaceBoolValue() = default;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual bool IsTypeSubscribable(const FEdGraphPinType& Type) const override;
	virtual bool CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const override;
	virtual UPropertyInterfaceValueBase* ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual FString GetVerseValueTypeNameString(const FProperty* ValueProperty) const override;
	virtual bool CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual bool SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;

	UPROPERTY(ReplicatedUsing = OnRep_Value)
	bool Value = false;

private:
	UFUNCTION()
	void OnRep_Value() { UpdateProperty(); }
};

UCLASS()
class UPropertyInterfaceDoubleValue : public UPropertyInterfaceValueBase 
{
	GENERATED_BODY()

public:
	UPropertyInterfaceDoubleValue() = default;
	
	virtual bool IsTypeSubscribable(const FEdGraphPinType& Type) const override;
	virtual bool CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const override;
	virtual UPropertyInterfaceValueBase* ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual FString GetVerseValueTypeNameString(const FProperty* ValueProperty) const override;
	virtual bool CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual bool SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;

	UPROPERTY(ReplicatedUsing = OnRep_Value)
	double Value = 0.0;

private:
	UFUNCTION()
	void OnRep_Value() { UpdateProperty(); }
};

UCLASS()
class UPropertyInterfaceInt64Value : public UPropertyInterfaceValueBase 
{
	GENERATED_BODY()

public:
	UPropertyInterfaceInt64Value() = default;
	
	virtual bool IsTypeSubscribable(const FEdGraphPinType& Type) const override;
	virtual bool CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const override;
	virtual UPropertyInterfaceValueBase* ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual FString GetVerseValueTypeNameString(const FProperty* ValueProperty) const override;
	virtual bool CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;
	virtual bool SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const override;

	UPROPERTY(ReplicatedUsing = OnRep_Value)
	int64 Value = 0;

private:
	UFUNCTION()
	void OnRep_Value() { UpdateProperty(); }
};

UCLASS(MinimalAPI)
class UParameterizePropertyInterfaceBase : public UObject
{
	GENERATED_BODY()
	REPLICATED_BASE_CLASS(UParameterizePropertyInterfaceBase)

public:
	VERSEASSETS_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

protected:
	UPROPERTY(Replicated)
	FPropertyInterfaceMessageReplicatorArray MessageReplicatorArray;

	// Key of the client's replication copy of the authoritative property interface
	UPROPERTY(Replicated)
	FPropertyInterfaceKey Key;

	// Key of the server's authoritative property interface
	UPROPERTY(Replicated)
	FPropertyInterfaceKey AuthoritativeKey;
};

namespace verse {

class property_interface_UE5_definition : public asset
{
	PROPERTY_INTERFACE_UE5_DEFINITION_BODY();

public:
	VERSEASSETS_API UClass* GetAssetStaticClass() const override;
};

//////////////////////////////////////////////////////////////////////////

class parameterized_property_interface : public UParameterizePropertyInterfaceBase
{
	PARAMETERIZED_PROPERTY_INTERFACE_BODY()

private:
	struct FChildPropertyInterface;
	struct FClientEntry;
	struct FUE5PropertyEntry;

public:
	DECLARE_MULTICAST_DELEGATE_OneParam(FClientInstanceCreatedDelegate, parameterized_property_interface*);
	VERSEASSETS_API static FClientInstanceCreatedDelegate LocalOnClientInstanceCreated;

public:
	/** Replicate the property_interface on that specific client. */
	VERSEASSETS_API FPropertyInterfaceKey AuthorityAddUser(APlayerController* Client, FObjectKey Referencer);
	/**
	 * Replicate the property_interface through that player's replication actor.
	 * Unlike the player controller overload, this also works while the actor is parked (its player left and may come back): the copy is kept up to date
	 * and reaches the player when they return.
	 */
	VERSEASSETS_API FPropertyInterfaceKey AuthorityAddUser(AVersePerPlayerDataReplication& ReplicationOwner, FObjectKey Referencer);
	/** Remove the property_interface from the client it was registered to. */
	VERSEASSETS_API void AuthorityRemoveUser(FPropertyInterfaceKey Key, FObjectKey Referencer);

	VERSEASSETS_API parameterized_property_interface* GetReplicationCopy(FPropertyInterfaceKey Key) const;

	VERSEASSETS_API bool HasCompletedLoading() const;

	/**
	 * Server only (ensured). Returns the key that identifies this property interface and all of
	 * its replication copies across machines. Creates the key on the first call. Use this key when
	 * another system (for example, the predicts runtime) must name this object over the network.
	 */
	VERSEASSETS_API FPropertyInterfaceKey GetOrCreateAuthoritativeKey();

	/** Returns true on a client-side replication copy of a server property interface. */
	bool IsClientReplicationCopy() const
	{
		return bPostNetReceived;
	}

	/** Server only. Returns true if any player currently has a replication copy of this property interface. */
	VERSEASSETS_API bool HasAnyReplicationCopies() const;

	template<class T>
	void AuthorityValueChanged(const FName& FieldId, T NewValue)
	{
		if (AuthorityEntries.Num() > 1)
		{	//We don't accept changes from clients if there is more than one client on a given instance of a property interface.
			//TODO: do we have a way to give a notification to creators about that, instead of failing silently?
			return;
		}

		const FString PropertyName = FieldId.ToString();
		const FName UEFName = Verse::Names::VersePropToUEFName(PropertyName);

		if (const FProperty* Property = GetClass()->FindPropertyByName(UEFName))
		{
			// Content scope so we can call back into Verse
			TSharedPtr<verse::FContentScope> ContentScope = verse::MakeContentScope(GetWorld());
			verse::FContentScopeGuard ContentScopeGuard(ContentScope.ToSharedRef());

#if WITH_VERSE_BPVM
			FVerseFunction VerseFunctionDefinition(this, GetSubscribableFunctionName(Property));
			TVerseFunction<void(T)> VerseFunction(VerseFunctionDefinition);
#else
			FVerseFunction VerseFunctionDefinition(FExecutionContext::GetActiveContext(), this, GetDecoratedFunctionName(Property));
			TVerseFunction<EVerseTrue(T)> VerseFunction(VerseFunctionDefinition);
#endif
			VerseFunction(FExecutionContext::GetActiveContext(), NewValue);

			verse::FContentScopeGuard::ScheduleTerminateContentScope(MoveTemp(ContentScope).ToSharedRef());
		}
	}

	template<typename U, typename T>
	void SubscribablePropertyChanged(parameterized_property_interface* ReplicationCopy, T VerseProperty)
	{
		const FName PropertyName = VerseProperty->GetFName();
		TObjectPtr<UPropertyInterfaceValueBase>* Result = ReplicationCopy->TwoWayProperties.FindByPredicate([PropertyName](const UPropertyInterfaceValueBase* Other) { return (Other->PropertyName == PropertyName); });
		U* PropertyInterfaceValue = Result ? Cast<U>(*Result) : nullptr;
		if (PropertyInterfaceValue != nullptr)
		{
			//TODO: with correct support for client/server value correction, we won't just increment the ClientID anymore at each change.
			static int32 DummyID = 0;
			PropertyInterfaceValue->ClientID = ++DummyID;
			PropertyInterfaceValue->Value = VerseProperty->GetPropertyValue_InContainer(this);
			MARK_PROPERTY_DIRTY_FROM_NAME(U, Value, PropertyInterfaceValue);
			MARK_PROPERTY_DIRTY_FROM_NAME(UPropertyInterfaceValueBase, ClientID, PropertyInterfaceValue);
		}

	}

	/** */
	UPropertyInterface* LocalGetClientInstance() const
	{
		return LocalClientInstance;
	}

	VERSEASSETS_API virtual void PostLoadSubobjects(FObjectInstancingGraph* OuterInstanceGraph) override;
	VERSEASSETS_API virtual void BeginDestroy() override;
	virtual bool IsSupportedForNetworking() const override { return true; }
	VERSEASSETS_API virtual void PostNetReceive() override;
	VERSEASSETS_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	VERSEASSETS_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	VERSEASSETS_API void OnPropertyChangedFromVerse(verse::string const& PropertyName);

	/**
	 * Scalar setters callable from <predicts> contexts, where plain Verse `set` is not legal.
	 * On the server, the write replicates to clients through the normal per-client fan-out.
	 * On a client replication copy, the write updates the local value only and never goes to the server.
	 * A call with an unchanged value does nothing, so repeated calls during resimulation are safe.
	 */
	VERSEASSETS_API void SetPredicts(verse::string const& PropertyName, FVerseValue const& NewValue);

	VERSEASSETS_API void CleanUpClientEntries();

	/** True if the entry replicating under InKey is held by at least one direct reference, i.e. it is a root of the replicated view model graph. */
	bool AuthorityHasDirectReference(FPropertyInterfaceKey InKey) const;

	/** Invokes Predicate with the entry key of every child property interface the entry replicating under InKey currently points at. */
	void AuthorityForEachChildKey(FPropertyInterfaceKey InKey, TFunctionRef<void(FPropertyInterfaceKey)> Predicate) const;

	/** Destroys the entry replicating under InKey. Called by the replication actor's sweep once the entry can no longer be reached from a direct reference. */
	void AuthorityDestroyClientEntry(FPropertyInterfaceKey InKey);

private:
	void OnPropertyChanged(const FProperty* Property);
	void OnLocalClientPropertyChanged(UObject* Source, UE::FieldNotification::FFieldId FieldId);

	void OnPropertyInterfaceJustReplicated();
	
	void CreateChild(FClientEntry& ClientEntry, parameterized_property_interface* Child, const FProperty* Property);
	void CreateArrayElement(FClientEntry& ClientEntry, parameterized_property_interface* Child, const FObjectProperty* ArrayElementProperty, void* ElementSourceAddress, const FName& ArrayPropertyName, int32 SourceArrayIndex);

	/** Points the replicated copy of Property at Child's replication copy for the same client and refreshes ChildEntry.Key. */
	bool SetChildReplicatedPointer(FClientEntry& ClientEntry, FChildPropertyInterface& ChildEntry, parameterized_property_interface* Child, const FProperty* Property);
	bool SetArrayElementReplicatedPointer(FClientEntry& ClientEntry, FChildPropertyInterface& ChildEntry, parameterized_property_interface* Child, const FObjectProperty* ArrayElementProperty, void* ElementSourceAddress);

	void OnMessageReplicated(FName PropertyName, int32 ArrayIndex, const FLocalizableMessage& Message);
	void OnTwoWayPropertyReplicated(UPropertyInterfaceValueBase* PropertyInterfaceValueBase);

	/** Asks ClientEntry's replication actor to sweep, because something ClientEntry pointed at or was held by may no longer be reachable. */
	static void RequestSweep(const FClientEntry& ClientEntry);

	/**
	 * Returns the key of ReplicationOwner's entry, creating the entry, and recursively the entries of every child property interface it points at, if there is none.
	 * A child always gets its entry before its parent points at it, so that every pointer between replication copies targets a live copy.
	 * Entries are looked up by replication actor rather than by player controller: the actor stays the same while its player is away (parked) and after they
	 * return, so a parked entry is updated like any other.
	 */
	FPropertyInterfaceKey FindOrAddClientEntry(AVersePerPlayerDataReplication& ReplicationOwner);
	FClientEntry& AddClientEntry(AVersePerPlayerDataReplication& ReplicationOwner);

	FPropertyInterfaceKey GetClientKey(const AVersePerPlayerDataReplication* ReplicationOwner) const;

	void AsyncLoadPropertyInterface(FStreamableDelegate AsyncLoadDelegte);
	void ReplicatePropertyInterfaceForClient(FPropertyInterfaceKey InKey);

#if WITH_VERSE_BPVM
	static FName GetSubscribableFunctionName(const FProperty* Property);
#else
	static FUtf8String GetDecoratedFunctionName(const FProperty* Property);
#endif
	bool IsSubscribable(const FProperty* Property) const;

	void OnPropertyInterfaceObjectLoaded();

	void OnChangedPropertyWeak(TWeakFieldPtr<const FProperty> Property);

	void OnReplicationOwnerDestroyed(FPropertyInterfaceKey InKey);

	void HandleLocalizedValuesInvalidated();
	void RelocalizeMessages();

private:
	struct FChildPropertyInterface
	{
		FPropertyInterfaceKey Key;
		TWeakObjectPtr<parameterized_property_interface> PropertyInterface;
		/** Element this child was written to for array properties, INDEX_NONE otherwise. Array entries are not densely packed because null elements are skipped, so position in the owning array cannot be used. */
		int32 SourceArrayIndex = INDEX_NONE;
	};

	/**
	 * One client's replication copy. Entries are kept alive by reachability, not by reference counting: the replication actor's sweep destroys
	 * every entry that cannot be reached by following child pointers down from an entry with a direct reference. Counting references across a
	 * cyclic view model graph (agent -> match state -> team -> agents) cannot be kept balanced while the graph changes, and an unbalanced
	 * count either destroys a copy a live parent still points at or keeps a whole cycle replicating forever.
	 */
	struct FClientEntry
	{
		FPropertyInterfaceKey Key;
		TWeakObjectPtr<AVersePerPlayerDataReplication> ReplicationOwner;
		TMap<FName, FChildPropertyInterface> PropertyInterfaceChildrenByPropertyName;
		TMap<FName, TArray<FChildPropertyInterface>> PropertyInterfaceArraysByPropertyName;
		TObjectPtr<parameterized_property_interface> ReplicationCopy;
		// Referencers that are requesting this PI replicates to ReplicationOwner. They are the roots of the reachability walk.
		TSet<FObjectKey> DirectReferences;

		void ForEachChild(TFunctionRef<void(const FChildPropertyInterface&)> Predicate) const;
		void CleanUpSubObjects();
	};

	struct FUE5PropertyEntry
	{
		FUE5PropertyEntry(UE::FieldNotification::FFieldId InFieldId, FProperty* InProperty)
			: FieldId(InFieldId)
			, Property(InProperty)
		{}
		UE::FieldNotification::FFieldId FieldId;
		FProperty* Property = nullptr;
	};

	TVal<TNonNullPtr<property_interface_UE5_definition>> UE5Class{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

	/** Create a copy of the property_interface for each client we want to replicate to. */
	TArray<FClientEntry> AuthorityEntries;
	TObjectPtr<UPropertyInterface> LocalClientInstance;
	TMap<FName, FUE5PropertyEntry> LocalPropertyMapping;
	TArray<TObjectPtr<UPropertyInterfaceValueBase>> TwoWayProperties;
	UE::FieldNotification::FFieldId FieldModifiedFromServer;
	bool bPostNetReceived = false;
	TSharedPtr<FStreamableHandle> LoadHandle;
	FSimpleMulticastDelegate OnInitialized;
	FDelegateHandle LocalizedValuesInvalidatedHandle;
	FTSTicker::FDelegateHandle RelocalizeMessagesTickerHandle;

	friend FPropertyInterfaceMessageReplicatorArray;
	friend UPropertyInterfaceValueBase;
};
} // namespace

#undef UE_API
