// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PropertyInterface/VerseParameterizedPropertyInterface.h"

#include "Algo/AnyOf.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/LocalPlayer.h"
#include "Engine/NetConnection.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "ILocalizableMessageModule.h"
#include "IVerseModule.h"
#include "LocalizableMessageProcessor.h"
#include "LocalizationContext.h"
#include "Localization/VerseLocalizationProcessor.h"
#include "Localization/VerseMessage.h"
#include "Net/NetPushModelHelpers.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/UnrealNetwork.h"
#include "PropertyInterface/PropertyInterface.h"
#include "PropertyConversion.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/ObjectInstancingGraph.h"
#include "Assets.property_interface_UE5_definition.gen.ipp"
#include "Assets.parameterized_property_interface_base.gen.ipp"
#include "Assets.parameterized_property_interface.gen.ipp"
#include "Replication/VersePerPlayerDataReplicationSubsystem.h"
#include "Replication/VersePropertyInterfaceClientRegistrySubsystem.h"
#include "TimerManager.h"
#include "UObject/PropertyOptional.h"
#include "UObject/TextProperty.h"
#include "VerseAssetsModule.h"
#include "VerseRuntimeType.h"
#include "VerseValue.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/VVMVerseClass.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseParameterizedPropertyInterface)

TAutoConsoleVariable<bool> CVarVerseClientAsyncLoadPropertyInterfaces(
	TEXT("verse.ClientAsyncLoadPropertyInterfaces"), true,
	TEXT("Whether or not to async load parameter collections on clients"),
	ECVF_Default);

TAutoConsoleVariable<float> CVarVerseClientAsyncLoadPropertyInterfacesDelay(
	TEXT("verse.ClientAsyncLoadPropertyInterfacesDelay"), 0.f,
	TEXT("How long to artificially extend the async load time"),
	ECVF_Default);

FPropertyInterfaceMessageReplicatorItem::FPropertyInterfaceMessageReplicatorItem(FName InPropertyName, int32 InArrayIndex, FLocalizableMessage& InMessage)
	: PropertyName(InPropertyName)
	, ArrayIndex(InArrayIndex)
	, Message(InMessage)
{ }

void FPropertyInterfaceMessageReplicatorArray::PostReplicatedAdd(const TArrayView<int32> AddedIndices, int32 FinalSize)
{
	for (int32 Index : AddedIndices)
	{
		if (ensure(Items.IsValidIndex(Index)))
		{
			if (OwningPropertyInterface.IsValid())
			{
				OwningPropertyInterface->OnMessageReplicated(Items[Index].PropertyName, Items[Index].ArrayIndex, Items[Index].Message);
			}
		}
	}
}

void FPropertyInterfaceMessageReplicatorArray::PostReplicatedChange(const TArrayView<int32>& ChangedIndices, int32 FinalSize)
{
	for (int32 Index : ChangedIndices)
	{
		if (ensure(Items.IsValidIndex(Index)))
		{
			if (OwningPropertyInterface.IsValid())
			{
				OwningPropertyInterface->OnMessageReplicated(Items[Index].PropertyName, Items[Index].ArrayIndex, Items[Index].Message);
			}
		}
	}
}

void FPropertyInterfaceMessageReplicatorArray::AddOrReplace(FName PropertyName, FLocalizableMessage Message, int32 ArrayIndex)
{
	if (FPropertyInterfaceMessageReplicatorItem* Item = Items.FindByPredicate([PropertyName, ArrayIndex](const FPropertyInterfaceMessageReplicatorItem& Other) { return (Other.PropertyName == PropertyName) && (Other.ArrayIndex == ArrayIndex); }))
	{
		Item->Message = Message;
		MarkItemDirty(*Item);
	}
	else
	{
		Items.Emplace(PropertyName, ArrayIndex, Message);
		MarkArrayDirty();
	}
}

bool FPropertyInterfaceMessageReplicatorArray::NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParms)
{
	return FFastArraySerializer::FastArrayDeltaSerialize<FPropertyInterfaceMessageReplicatorItem, FPropertyInterfaceMessageReplicatorArray>(Items, DeltaParms, *this);
}

void UPropertyInterfaceValueBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceValueBase, PropertyName, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceValueBase, ClientID, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceValueBase, ServerID, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceValueBase, Owner, Params);
}

const TArray<TSubclassOf<UPropertyInterfaceValueBase>>& UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes()
{
	static const TArray<TSubclassOf<UPropertyInterfaceValueBase>> PropertyInterfaceValueTypes = []()
	{
		TArray<UClass*> Classes;
		GetDerivedClasses(UPropertyInterfaceValueBase::StaticClass(), Classes);

		TArray<TSubclassOf<UPropertyInterfaceValueBase>> Result;
		for (UClass* Class : Classes)
		{
			if (Class != nullptr && !Class->HasAnyClassFlags(CLASS_Abstract|CLASS_Deprecated))
			{
				Result.Add(Class);
			}
		}

		return Result;
	}();

	return PropertyInterfaceValueTypes;
}

void UPropertyInterfaceValueBase::UpdateProperty()
{
	if (verse::parameterized_property_interface* PropertyInterface = CastChecked<verse::parameterized_property_interface>(Owner, ECastCheckedType::NullAllowed))
	{
		PropertyInterface->OnTwoWayPropertyReplicated(this);
	}
}

void UPropertyInterfaceBoolValue::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceBoolValue, Value, Params);
}

bool UPropertyInterfaceBoolValue::IsTypeSubscribable(const FEdGraphPinType& Type) const
{
	return Type.PinCategory == TEXT("bool");
}

bool UPropertyInterfaceBoolValue::CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const
{
	if (const FBoolProperty* VerseBoolProperty = CastField<FBoolProperty>(ValueProperty))
	{
		AuthoritativeCopy->SubscribablePropertyChanged<UPropertyInterfaceBoolValue>(ReplicationCopy, VerseBoolProperty);
		return true;
	}

	return false;
}

UPropertyInterfaceValueBase* UPropertyInterfaceBoolValue::ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(ValueProperty))
	{
		UPropertyInterfaceBoolValue* PropertyInterfaceBoolValue = NewObject<UPropertyInterfaceBoolValue>(Collection);
		PropertyInterfaceBoolValue->Value = BoolProperty->GetPropertyValue_InContainer(Collection);
		return PropertyInterfaceBoolValue;
	}

	return nullptr;
}

FString UPropertyInterfaceBoolValue::GetVerseValueTypeNameString(const FProperty* ValueProperty) const
{
	if (ValueProperty)
	{
		if (ValueProperty->IsA<FBoolProperty>())
		{
			return TEXT("logic");
		}
	}

	return TEXT("");
}

bool UPropertyInterfaceBoolValue::CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	check(!IsTemplate());
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(ValueProperty))
	{
		BoolProperty->SetPropertyValue_InContainer(Collection, Value);
		return true;
	}

	return false;
}

bool UPropertyInterfaceBoolValue::SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(ValueProperty))
	{
		if (AVersePerPlayerDataReplication* ClientRepData = Cast<AVersePerPlayerDataReplication>(Collection->GetOuter()))
		{
			ClientRepData->ServerPropertyInterfaceValueChangedBool(Key, FieldId, BoolProperty->GetPropertyValue_InContainer(Collection));
			return true;
		}
	}

	return false;
}

void UPropertyInterfaceDoubleValue::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceDoubleValue, Value, Params);
}

bool UPropertyInterfaceDoubleValue::IsTypeSubscribable(const FEdGraphPinType& Type) const
{
	return Type.PinCategory == TEXT("real");
}

bool UPropertyInterfaceDoubleValue::CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const
{
	if (const FDoubleProperty* VerseFloatProperty = CastField<FDoubleProperty>(ValueProperty))
	{
		AuthoritativeCopy->SubscribablePropertyChanged<UPropertyInterfaceDoubleValue>(ReplicationCopy, VerseFloatProperty);
		return true;
	}

	return false;
}

UPropertyInterfaceValueBase* UPropertyInterfaceDoubleValue::ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(ValueProperty))
	{
		UPropertyInterfaceDoubleValue* PropertyInterfaceDoubleValue = NewObject<UPropertyInterfaceDoubleValue>(Collection);
		PropertyInterfaceDoubleValue->Value = DoubleProperty->GetPropertyValue_InContainer(Collection);
		return PropertyInterfaceDoubleValue;
	}

	return nullptr;
}

FString UPropertyInterfaceDoubleValue::GetVerseValueTypeNameString(const FProperty* ValueProperty) const
{
	if (ValueProperty && ValueProperty->IsA<FDoubleProperty>())
	{
		return TEXT("float");
	}

	return TEXT("");
}

bool UPropertyInterfaceDoubleValue::CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	check(!IsTemplate());
	if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(ValueProperty))
	{
		DoubleProperty->SetPropertyValue_InContainer(Collection, Value);
		return true;
	}

	return false;		
}

bool UPropertyInterfaceDoubleValue::SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(ValueProperty))
	{
		if (AVersePerPlayerDataReplication* ClientRepData = Cast<AVersePerPlayerDataReplication>(Collection->GetOuter()))
		{
			ClientRepData->ServerPropertyInterfaceValueChangedDouble(Key, FieldId, DoubleProperty->GetPropertyValue_InContainer(Collection));
			return true;
		}
	}

	return false;
}

void UPropertyInterfaceInt64Value::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UPropertyInterfaceInt64Value, Value, Params);
}

bool UPropertyInterfaceInt64Value::IsTypeSubscribable(const FEdGraphPinType& Type) const
{
	return Type.PinCategory == TEXT("int64");
}

bool UPropertyInterfaceInt64Value::CheckHandleSubscribablePropertyValueChanged(verse::parameterized_property_interface* AuthoritativeCopy, verse::parameterized_property_interface* ReplicationCopy, const FProperty* ValueProperty) const
{
	if (const FInt64Property* VerseIntProperty = CastField<FInt64Property>(ValueProperty))
	{
		AuthoritativeCopy->SubscribablePropertyChanged<UPropertyInterfaceInt64Value>(ReplicationCopy, VerseIntProperty);
		return true;
	}

	return false;
}

UPropertyInterfaceValueBase* UPropertyInterfaceInt64Value::ConstructValue(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FInt64Property* Int64Property = CastField<FInt64Property>(ValueProperty))
	{
		UPropertyInterfaceInt64Value* PropertyInterfaceInt64Value = NewObject<UPropertyInterfaceInt64Value>(Collection);
		PropertyInterfaceInt64Value->Value = Int64Property->GetPropertyValue_InContainer(Collection);
		return PropertyInterfaceInt64Value;
	}

	return nullptr;
}

FString UPropertyInterfaceInt64Value::GetVerseValueTypeNameString(const FProperty* ValueProperty) const
{
	if (ValueProperty && ValueProperty->IsA<FInt64Property>())
	{
		return TEXT("int");
	}

	return TEXT("");
}

bool UPropertyInterfaceInt64Value::CopyValueToCollection(verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	check(!IsTemplate());
	if (const FInt64Property* Int64Property = CastField<FInt64Property>(ValueProperty))
	{
		Int64Property->SetPropertyValue_InContainer(Collection, Value);
		return true;
	}

	return false;
}

bool UPropertyInterfaceInt64Value::SendLocalValueToServer(const FPropertyInterfaceKey& Key, const FName& FieldId, verse::parameterized_property_interface* Collection, const FProperty* ValueProperty) const
{
	if (const FInt64Property* Int64Property = CastField<FInt64Property>(ValueProperty))
	{
		if (AVersePerPlayerDataReplication* ClientRepData = Cast<AVersePerPlayerDataReplication>(Collection->GetOuter()))
		{
			ClientRepData->ServerPropertyInterfaceValueChangedInt(Key, FieldId, Int64Property->GetPropertyValue_InContainer(Collection));
			return true;
		}
	}

	return false;
}

void UParameterizePropertyInterfaceBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UParameterizePropertyInterfaceBase, MessageReplicatorArray, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UParameterizePropertyInterfaceBase, Key, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UParameterizePropertyInterfaceBase, AuthoritativeKey, Params);
}

FPropertyInterfaceKey FPropertyInterfaceKey::MakeKey()
{
	static int64 GeneratedKey = 0;
	++GeneratedKey;
	check(GeneratedKey != 0);

	FPropertyInterfaceKey Value;
	Value.Id = GeneratedKey;
	return Value;
}

namespace
{
TSharedPtr<const FUniqueNetId> GetControllerUniqueNetId(APlayerController* InPlayerController)
{
	if (!IsValid(InPlayerController))
	{
		return nullptr;
	}

	if (InPlayerController->IsLocalPlayerController())
	{
		ULocalPlayer* LocalPlayer = InPlayerController->GetLocalPlayer();
		if (IsValid(LocalPlayer))
		{
			return LocalPlayer->GetPreferredUniqueNetId().GetUniqueNetId();
		}
	}

	UNetConnection* RemoteNetConnection = Cast<UNetConnection>(InPlayerController->Player);
	if (IsValid(RemoteNetConnection))
	{
		return RemoteNetConnection->PlayerId.GetUniqueNetId();
	}

	return nullptr;
}

FString GetControllerUniqueNetIdDebugString(APlayerController* InPlayerController)
{
	TSharedPtr<const FUniqueNetId> UniqueNetIdSPtr = GetControllerUniqueNetId(InPlayerController);
	if (const FUniqueNetId* UniqueNetId = UniqueNetIdSPtr.Get())
	{
		return UniqueNetId->ToDebugString();
	}

	return FString();
}
}

namespace verse
{

//////////////////////////////////////////////////////////////////////////

UClass* property_interface_UE5_definition::GetAssetStaticClass() const
{
	// Handled by instanced reflection override
	return nullptr;
}

//////////////////////////////////////////////////////////////////////////

void parameterized_property_interface::FClientEntry::ForEachChild(TFunctionRef<void(const FChildPropertyInterface&)> Predicate) const
{
	for (const TPair<FName, FChildPropertyInterface>& ChildPropertyInterface : PropertyInterfaceChildrenByPropertyName)
	{
		Predicate(ChildPropertyInterface.Value);
	}

	for (const TPair<FName, TArray<FChildPropertyInterface>>& PropertyInterfaceArrayEntry : PropertyInterfaceArraysByPropertyName)
	{
		const TArray<FChildPropertyInterface>& PropertyInterfaceArray = PropertyInterfaceArrayEntry.Value;
		for (const FChildPropertyInterface& ElementPropertyInterface : PropertyInterfaceArray)
		{
			Predicate(ElementPropertyInterface);
		}
	}
}

void parameterized_property_interface::FClientEntry::CleanUpSubObjects()
{
	if (ReplicationOwner.IsValid() && ReplicationCopy)
	{
		ReplicationOwner->RemoveReplicatedSubObject(ReplicationCopy);
		ReplicationOwner->UnregisterPropertyInterface(Key);

		for (UPropertyInterfaceValueBase* PropertyInterfaceValueBase : ReplicationCopy->TwoWayProperties)
		{
			ReplicationOwner->RemoveReplicatedSubObject(PropertyInterfaceValueBase);
		}
		ReplicationCopy->TwoWayProperties.Empty();
	}
}

//////////////////////////////////////////////////////////////////////////

parameterized_property_interface::FClientInstanceCreatedDelegate parameterized_property_interface::LocalOnClientInstanceCreated;

FPropertyInterfaceKey parameterized_property_interface::AuthorityAddUser(APlayerController* Client, FObjectKey Referencer)
{
	check(Client);

	AVersePerPlayerDataReplication* ReplicationOwner = UVersePerPlayerDataReplicationSubsystem::GetOrCreateReplicationActorForPlayer(Client);
	if (!ensureMsgf(ReplicationOwner, TEXT("No per-player replication actor for [%s]; [%s] is not replicated to it."), *GetNameSafe(Client), *GetName()))
	{
		return FPropertyInterfaceKey();
	}

	return AuthorityAddUser(*ReplicationOwner, Referencer);
}

FPropertyInterfaceKey parameterized_property_interface::AuthorityAddUser(AVersePerPlayerDataReplication& ReplicationOwner, FObjectKey Referencer)
{
	// An actor being destroyed has broadcast, or is about to broadcast, OnPerPlayerDataReplicationDestroyed: an entry added to it now would never be cleaned up.
	// IsValid alone does not reject it while its destruction callbacks run.
	if (!ensureMsgf(IsValid(&ReplicationOwner) && !ReplicationOwner.IsActorBeingDestroyed(), TEXT("[%s] cannot be replicated through [%s], which is being destroyed."), *GetName(), *GetNameSafe(&ReplicationOwner)))
	{
		return FPropertyInterfaceKey();
	}

	const FPropertyInterfaceKey ResultKey = FindOrAddClientEntry(ReplicationOwner);
	if (FClientEntry* ClientEntry = AuthorityEntries.FindByPredicate([ResultKey](const FClientEntry& Other) { return Other.Key == ResultKey; }))
	{
		bool bIsAlreadyReferenced = false;
		ClientEntry->DirectReferences.Add(Referencer, &bIsAlreadyReferenced);
		if (!bIsAlreadyReferenced)
		{
			UE_LOGF(LogVerseAssets, Verbose, "Added Direct Reference from [%ls] direct reference count is [%d] for [%ls] client [%ls]", *GetNameSafe(Referencer.ResolveObjectPtr()), ClientEntry->DirectReferences.Num(), *Verse::Names::UEPropToVerseName(GetName()), *GetControllerUniqueNetIdDebugString(ReplicationOwner.GetPlayerController()));
		}
	}

	return ResultKey;
}

void parameterized_property_interface::AuthorityRemoveUser(FPropertyInterfaceKey InKey, FObjectKey Referencer)
{
	FClientEntry* ClientEntry = AuthorityEntries.FindByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	if (ClientEntry != nullptr && ClientEntry->DirectReferences.Remove(Referencer) > 0)
	{
		UE_LOGF(LogVerseAssets, Verbose, "Removed Direct Reference from [%ls] direct reference count is [%d] for [%ls] client [%ls]", *GetNameSafe(Referencer.ResolveObjectPtr()), ClientEntry->DirectReferences.Num(), *Verse::Names::UEPropToVerseName(GetName()), ClientEntry->ReplicationOwner.IsValid() ? *GetControllerUniqueNetIdDebugString(ClientEntry->ReplicationOwner->GetPlayerController()) : TEXT("invalid"));

		if (ClientEntry->DirectReferences.IsEmpty())
		{
			RequestSweep(*ClientEntry);
		}
	}
}

void parameterized_property_interface::RequestSweep(const FClientEntry& ClientEntry)
{
	if (AVersePerPlayerDataReplication* ReplicationOwner = ClientEntry.ReplicationOwner.Get())
	{
		ReplicationOwner->RequestPropertyInterfaceSweep();
	}
}

parameterized_property_interface* parameterized_property_interface::GetReplicationCopy(FPropertyInterfaceKey InKey) const
{
	const FClientEntry* FoundEntry = AuthorityEntries.FindByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	return FoundEntry ? FoundEntry->ReplicationCopy : nullptr;
}

bool parameterized_property_interface::AuthorityHasDirectReference(FPropertyInterfaceKey InKey) const
{
	const FClientEntry* FoundEntry = AuthorityEntries.FindByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	return FoundEntry != nullptr && !FoundEntry->DirectReferences.IsEmpty();
}

void parameterized_property_interface::AuthorityForEachChildKey(FPropertyInterfaceKey InKey, TFunctionRef<void(FPropertyInterfaceKey)> Predicate) const
{
	// Called once per reachable node per sweep.
	TRACE_CPUPROFILER_EVENT_SCOPE(parameterized_property_interface::AuthorityForEachChildKey);

	const FClientEntry* FoundEntry = AuthorityEntries.FindByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	if (FoundEntry == nullptr || !FoundEntry->ReplicationOwner.IsValid())
	{
		return;
	}

	const AVersePerPlayerDataReplication* ReplicationOwner = FoundEntry->ReplicationOwner.Get();
	FoundEntry->ForEachChild([&Predicate, ReplicationOwner](const FChildPropertyInterface& ChildPropertyInterface)
	{
		const parameterized_property_interface* Child = ChildPropertyInterface.PropertyInterface.Get();
		FPropertyInterfaceKey ChildKey = ChildPropertyInterface.Key;
		// The recorded key is the child's live entry unless the child's entry was replaced; checking it against the replication actor's registry
		// avoids scanning every client's entry of widely shared view models on each sweep.
		if (Child != nullptr && !ReplicationOwner->IsPropertyInterfaceRegistered(ChildKey, Child))
		{
			ChildKey = Child->GetClientKey(ReplicationOwner);
		}
		if (ChildKey.IsValid())
		{
			Predicate(ChildKey);
		}
	});
}

void parameterized_property_interface::AuthorityDestroyClientEntry(FPropertyInterfaceKey InKey)
{
	const int32 EntryIndex = AuthorityEntries.IndexOfByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	if (EntryIndex == INDEX_NONE)
	{
		return;
	}

	FClientEntry& ClientEntry = AuthorityEntries[EntryIndex];
	if (ClientEntry.ReplicationOwner.IsValid())
	{
		UE_LOGF(LogVerseAssets, Verbose, "Destroying unreachable replicated copy of [%ls] for client [%ls]", *Verse::Names::UEPropToVerseName(GetName()), *GetControllerUniqueNetIdDebugString(ClientEntry.ReplicationOwner->GetPlayerController()));
		ClientEntry.ReplicationOwner->OnPerPlayerDataReplicationDestroyed.RemoveAll(this);
	}

	ClientEntry.CleanUpSubObjects();
	AuthorityEntries.RemoveAtSwap(EntryIndex, EAllowShrinking::No);
}

bool parameterized_property_interface::HasCompletedLoading() const
{
	return LocalClientInstance != nullptr;
}

bool parameterized_property_interface::HasAnyReplicationCopies() const
{
	return !AuthorityEntries.IsEmpty();
}

FPropertyInterfaceKey parameterized_property_interface::GetOrCreateAuthoritativeKey()
{
	// A client-minted key would come from this process's counter and could collide with a
	// genuine server key in the client registry.
	if (!ensureMsgf(!IsClientReplicationCopy(), TEXT("GetOrCreateAuthoritativeKey is server-only; returning the replicated key unchanged")))
	{
		return AuthoritativeKey;
	}

	if (!AuthoritativeKey.IsValid())
	{
		AuthoritativeKey = FPropertyInterfaceKey::MakeKey();
		MARK_PROPERTY_DIRTY_FROM_NAME(parameterized_property_interface, AuthoritativeKey, this);
	}
	return AuthoritativeKey;
}

void parameterized_property_interface::OnPropertyChangedFromVerse(verse::string const& PropertyName)
{
	if (const FProperty* Property = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(FString(PropertyName))))
	{
		MARK_PROPERTY_DIRTY(this, Property);

		OnPropertyChanged(Property);
	}
}

void parameterized_property_interface::SetPredicts(verse::string const& PropertyName, FVerseValue const& NewValue)
{
#if WITH_VERSE_BPVM
	FProperty* Property = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(FString(PropertyName)));
	if (!ensureMsgf(Property != nullptr, TEXT("SetPredicts: property [%s] on [%s] is missing; call ignored."),
		*FString(PropertyName), *GetName()))
	{
		return;
	}

	// A Verse `any` property stores an FDynamicallyTypedValue, not raw value data, so the direct
	// copy below would write the wrong representation.
	if (!ensureMsgf(!CastField<FVerseDynamicProperty>(Property),
			TEXT("SetPredicts: property [%s] on [%s] is dynamically typed, which is not supported; call ignored."), *FString(PropertyName), *GetName()))
	{
		return;
	}

	// FVerseValue and the property share a layout for every supported property kind (this is the
	// inverse of FVerseValue::MakeFromProperty); a mismatched value type would copy the wrong layout.
	if (!ensureMsgf(&NewValue.GetType() == &UE::Verse::GetRuntimeTypeFromProperty(Property),
			TEXT("SetPredicts: value type does not match property [%s] on [%s]; call ignored."), *FString(PropertyName), *GetName()))
	{
		return;
	}

	void* Dest = Property->ContainerPtrToValuePtr<void>(this);

	// skip if value is unchanged so repeated calls during resimulation are no-ops
	if (Property->Identical(Dest, NewValue.GetDataPointer()))
	{
		return;
	}

	Property->CopySingleValue(Dest, NewValue.GetDataPointer());
	MARK_PROPERTY_DIRTY(this, Property);
	OnPropertyChanged(Property);
#else
	unimplemented();
#endif
}

void parameterized_property_interface::OnPropertyChanged(const FProperty* VerseProperty)
{
	for (FClientEntry& ClientEntry : AuthorityEntries)
	{
		UE_LOGF(LogVerseAssets, VeryVerbose, "Server: Parameter Collection with Id [%ls], named [%ls]. Value [%ls] change at [%ls] for PlayerController [%ls]", *ClientEntry.Key.ToString(), *Verse::Names::UEPropToVerseName(GetName()), *Verse::Names::UEPropToVerseName(VerseProperty->GetName()), *FDateTime::UtcNow().ToIso8601(), *GetControllerUniqueNetIdDebugString(ClientEntry.ReplicationOwner->GetPlayerController()));
	}

	// Additional help to deal with optional properties
	const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(VerseProperty);
	const void* OptionalValuePtr = nullptr;
	if (OptionalProperty)
	{
		const uint8* OptionalDataPtr = OptionalProperty->ContainerPtrToValuePtr<uint8>(this);
		OptionalValuePtr = OptionalProperty->GetValuePointerForReadIfSet(OptionalDataPtr);
	}
	const bool bIsOptionalValueUnset = OptionalProperty && (OptionalValuePtr == nullptr);

	if (LocalClientInstance)
	{
		CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UI);
		AVersePerPlayerDataReplication* ClientRepData = Cast<AVersePerPlayerDataReplication>(GetOuter());
		check(ClientRepData);
		UE_LOGF(LogVerseAssets, VeryVerbose, "Client: Parameter Collection with Id [%ls] of type [%ls]. Value [%ls] changed by server, received at [%ls] for PlayerController [%ls]", *Key.ToString(), *LocalClientInstance->GetClass()->GetName(), *Verse::Names::UEPropToVerseName(VerseProperty->GetName()), *FDateTime::UtcNow().ToIso8601(), *GetControllerUniqueNetIdDebugString(ClientRepData->GetPlayerController()));

		// translate from verse to ue5 type and set the property to ClientInstance
		FUE5PropertyEntry* PropertyEntry = LocalPropertyMapping.Find(VerseProperty->GetFName());
		if (ensureMsgf(PropertyEntry, TEXT("We've received a property changed event for a property [%s] that we're not tracking"), *VerseProperty->GetFName().ToString()))
		{
			// If the changed property is a child parameter collection, we must wait for it to initialize before passing it to LocalClientInstance
			auto CheckChildNeedsInitialize = [this, VerseProperty](const FObjectProperty* ObjectProperty, const void* ValuePtr)
			{
				UObject* PropertyValue = ObjectProperty->GetObjectPropertyValue(ValuePtr);
				if (parameterized_property_interface* Child = Cast<parameterized_property_interface>(PropertyValue))
				{
					if (!Child->HasCompletedLoading())
					{
						Child->OnInitialized.AddUObject(this, &parameterized_property_interface::OnChangedPropertyWeak, MakeWeakFieldPtr(VerseProperty));
						return true;
					}
				}

				return false;
			};
			if (const FObjectProperty* ObjectProperty = CastField<const FObjectProperty>(VerseProperty))
			{
				if (ObjectProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
				{
					const void* ValuePtr = ObjectProperty->ContainerPtrToValuePtr<void>(this);
					if (CheckChildNeedsInitialize(ObjectProperty, ValuePtr))
					{
						return;
					}
				}
				//TODO: The following code was added to fix FORT-1052539. It could eventually be removed in the future.
				//Note: GetOnAssetPathNameReplicated in verse asset should probably removed at the same time.
				else if (ObjectProperty->PropertyClass->IsChildOf(UVerseAssetPtr::StaticClass()))
				{
					void const* SourceAddress = ObjectProperty->ContainerPtrToValuePtr<void>(this);
					UObject* ObjectInstance = ObjectProperty->GetObjectPropertyValue(SourceAddress);
					if (UVerseAssetPtr* VerseAssetPtr = Cast<UVerseAssetPtr>(ObjectInstance))
					{
						VerseAssetPtr->GetOnAssetPathNameReplicated().RemoveAll(this);
						VerseAssetPtr->GetOnAssetPathNameReplicated().AddUObject(this, &parameterized_property_interface::OnChangedPropertyWeak, MakeWeakFieldPtr(VerseProperty));
					}
				}
			}
			else if (const FArrayProperty* ArrayProperty = CastField<const FArrayProperty>(VerseProperty))
			{
				const FObjectProperty* InnerObjectProperty = CastField<const FObjectProperty>(ArrayProperty->Inner);
				if (InnerObjectProperty && InnerObjectProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
				{
					void* ArrayValuePtr = ArrayProperty->ContainerPtrToValuePtr<void>(this);
					FScriptArrayHelper ArrayHelper = FScriptArrayHelper(ArrayProperty, ArrayValuePtr);
					for (int32 i = 0; i < ArrayHelper.Num(); ++i)
					{
						const void* ValuePtr = ArrayHelper.GetElementPtr(i);
						if (CheckChildNeedsInitialize(InnerObjectProperty, ValuePtr))
						{
							return;
						}
					}
				}
			}
			else if (OptionalProperty && !bIsOptionalValueUnset)
			{
				if (const FObjectProperty* OptionalObjectProperty = CastField<FObjectProperty>(OptionalProperty->GetValueProperty()))
				{
					if (OptionalObjectProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
					{
						if (CheckChildNeedsInitialize(OptionalObjectProperty, OptionalValuePtr))
						{
							return;
						}
					}
				}
				else if (const FArrayProperty* OptionalArrayProperty = CastField<const FArrayProperty>(OptionalProperty->GetValueProperty()))
				{
					const FObjectProperty* InnerObjectProperty = CastField<const FObjectProperty>(OptionalArrayProperty->Inner);
					if (InnerObjectProperty)
					{
						ensureMsgf(!InnerObjectProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()), TEXT("Optional array properties are not currently supported by parameterized_property_interface"));
					}
				}
			}

			if (Private::FPropertyConversion::CopyCompleteValue_InContainer_VerseToUnreal(GetWorld(), this, LocalClientInstance, VerseProperty, PropertyEntry->Property))
			{
				TGuardValue<UE::FieldNotification::FFieldId> Guard(FieldModifiedFromServer, PropertyEntry->FieldId);
				LocalClientInstance->BroadcastFieldValueChanged(PropertyEntry->FieldId);
			}
		}
	}

	bool bDefaultCopy = true;
	// A child PropertyInterface value changed? need to remove an old child and add a new child.
	const FObjectProperty* VerseObjectProperty = OptionalProperty ? CastField<const FObjectProperty>(OptionalProperty->GetValueProperty()) : CastField<FObjectProperty>(VerseProperty);
	if (VerseObjectProperty)
	{
		if (VerseObjectProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
		{
			bDefaultCopy = false;
			for (FClientEntry& ClientEntry : AuthorityEntries)
			{
				bool bMarkAsRepDirty = false;
				if (ClientEntry.PropertyInterfaceChildrenByPropertyName.Remove(VerseProperty->GetFName()) > 0)
				{
					// The previous child may now be unreachable for this client.
					RequestSweep(ClientEntry);
					bMarkAsRepDirty = true;
				}

				if (bIsOptionalValueUnset && OptionalProperty && ClientEntry.ReplicationCopy)
				{
					// Leaving the copy set would keep the client on the previous child's copy, which the sweep may destroy.
					OptionalProperty->MarkUnset(OptionalProperty->ContainerPtrToValuePtr<void>(ClientEntry.ReplicationCopy.Get()));
					bMarkAsRepDirty = true;
				}

				if (ensure(ClientEntry.ReplicationOwner.IsValid()) && !bIsOptionalValueUnset)
				{
					// NB. they are TNonNullPtr. Null value will not be set
					if (parameterized_property_interface* Child = Cast<parameterized_property_interface>(VerseObjectProperty->GetObjectPropertyValue_InContainer(OptionalValuePtr ? OptionalValuePtr : this)))
					{
						CreateChild(ClientEntry, Child, VerseProperty);
						bMarkAsRepDirty = true;
					}
				}

				if (bMarkAsRepDirty)
				{
					UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(ClientEntry.ReplicationCopy.Get(), VerseProperty->RepIndex, VerseProperty->GetFName());

					if (ClientEntry.ReplicationOwner.IsValid())
					{
						ClientEntry.ReplicationOwner->ForceNetUpdate();
					}
				}
			}
		}
		else if (VerseObjectProperty->PropertyClass->IsChildOf(message::StaticClass()))
		{
			// An unset optional has no value to read: reading the value property from the object itself would read unrelated memory.
			if (message* VerseMessage = bIsOptionalValueUnset ? nullptr : Cast<message>(VerseObjectProperty->GetObjectPropertyValue_InContainer(OptionalValuePtr ? OptionalValuePtr : this)))
			{
				FLocalizableMessage LocalizableMessage = IVerseModule::Get().GetLocalizationProcessor().ToLocalizableMessage(VerseMessage, this);

				for (FClientEntry& ClientEntry : AuthorityEntries)
				{
					check(ClientEntry.ReplicationCopy);
					ClientEntry.ReplicationCopy->MessageReplicatorArray.AddOrReplace(VerseProperty->GetFName(), LocalizableMessage);

					if (ClientEntry.ReplicationOwner.IsValid())
					{
						ClientEntry.ReplicationOwner->ForceNetUpdate();
					}
				}
			}

			bDefaultCopy = false;
		}
	}

	// An array of PropertyInterfaces changed? need to remove old elements and add new elements.
	const FArrayProperty* VerseArrayProperty = OptionalProperty ? CastField<const FArrayProperty>(OptionalProperty->GetValueProperty()) : CastField<FArrayProperty>(VerseProperty);
	if (VerseArrayProperty)
	{
		if (const FObjectProperty* ElementProperty = CastField<const FObjectProperty>(VerseArrayProperty->Inner))
		{
			if (ElementProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
			{
				ensureMsgf(!OptionalProperty, TEXT("Optional child arrays of property_interfaces are not currently supported in parameterized_property_interface"));

				bDefaultCopy = false;

				for (FClientEntry& ClientEntry : AuthorityEntries)
				{
					// copy the array property itself
					check(ClientEntry.ReplicationCopy);
					VerseProperty->CopyCompleteValue_InContainer(ClientEntry.ReplicationCopy.Get(), this);

					// replicate each property interface element
					void* SourceAddressReplicated = VerseArrayProperty->ContainerPtrToValuePtr<void>(ClientEntry.ReplicationCopy.Get());
					FScriptArrayHelper VerseArrayReplicated = FScriptArrayHelper(VerseArrayProperty, SourceAddressReplicated);

					// Convert the replicated script array to TArray for ease of use
					TArray<parameterized_property_interface*> NewReplicatedArray;
					NewReplicatedArray.Reserve(VerseArrayReplicated.Num());
					for (int32 ArrayIndex = 0; ArrayIndex < VerseArrayReplicated.Num(); ++ArrayIndex)
					{
						void* ValuePtr = VerseArrayReplicated.GetElementPtr(ArrayIndex);
						parameterized_property_interface* ReplicatedElement = Cast<parameterized_property_interface>(ElementProperty->GetObjectPropertyValue(ValuePtr));

						// We add elements here even if they're null to maintain the original index.
						NewReplicatedArray.Add(ReplicatedElement);
					}
					
					// Elements to keep from the previous array and their reference count.
					TMap<parameterized_property_interface*, int32> ElementsToKeep;

					if (TArray<FChildPropertyInterface>* ExistingArray = ClientEntry.PropertyInterfaceArraysByPropertyName.Find(VerseArrayProperty->GetFName()))
					{
						// Step 1. detect all elements that are the same between old and new array and their reference counts in the new array.
						for (const parameterized_property_interface* ReplicatedElement : NewReplicatedArray)
						{
							if (ReplicatedElement)
							{
								FChildPropertyInterface* FoundElement = ExistingArray->FindByPredicate([ReplicatedElement](const FChildPropertyInterface& Other) { return Other.PropertyInterface.Get() == ReplicatedElement; });
								if (FoundElement)
								{
									if (parameterized_property_interface* FoundPropertyInterface = FoundElement->PropertyInterface.Get())
									{
										int32* Count = ElementsToKeep.Find(FoundPropertyInterface);
										if (Count == nullptr)
										{
											ElementsToKeep.Add(TTuple<parameterized_property_interface*, int32>(FoundPropertyInterface, 1));
										}
										else
										{
											*Count += 1;
										}
									}
								}
							}
						}

						// Step 2. clear out the array; elements no longer in it may now be unreachable for this client.
						for (const FChildPropertyInterface& ExistingElement : *ExistingArray)
						{
							int32* Count = ElementsToKeep.Find(ExistingElement.PropertyInterface.Get());
							if (Count == nullptr || *Count < 1)
							{
								RequestSweep(ClientEntry);
							}
							if (Count)
							{
								*Count -= 1;
							}
						}
						ExistingArray->Reset();

					}

					// Step 3. Create the new replicated elements
					if (ensure(ClientEntry.ReplicationOwner.IsValid()))
					{
						for (int32 Index = 0; Index < NewReplicatedArray.Num(); ++Index)
						{
							// NB. they are TNonNullPtr. Null value will not be set
							if (parameterized_property_interface* ReplicatedElement = NewReplicatedArray[Index])
							{
								CreateArrayElement(ClientEntry, ReplicatedElement, ElementProperty, VerseArrayReplicated.GetElementPtr(Index), VerseArrayProperty->GetFName(), Index);
							}
						}
					}
					UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(ClientEntry.ReplicationCopy.Get(), VerseProperty->RepIndex, VerseProperty->GetFName());

					if (ClientEntry.ReplicationOwner.IsValid())
					{
						ClientEntry.ReplicationOwner->ForceNetUpdate();
					}
				}
			}
			else if (ElementProperty->PropertyClass->IsChildOf(message::StaticClass()))
			{
				void* SourceAddressReplicated = VerseArrayProperty->ContainerPtrToValuePtr<void>(this);
				FScriptArrayHelper VerseArrayReplicated = FScriptArrayHelper(VerseArrayProperty, SourceAddressReplicated);

				for (int32 Index = 0; Index < VerseArrayReplicated.Num(); ++Index)
				{
					void* ValuePtr = VerseArrayReplicated.GetElementPtr(Index);
					if (message* VerseMessage = Cast<message>(ElementProperty->GetObjectPropertyValue(ValuePtr)))
					{
						FLocalizableMessage LocalizableMessage = IVerseModule::Get().GetLocalizationProcessor().ToLocalizableMessage(VerseMessage, this);

						for (FClientEntry& ClientEntry : AuthorityEntries)
						{
							check(ClientEntry.ReplicationCopy);
							ClientEntry.ReplicationCopy->MessageReplicatorArray.AddOrReplace(VerseArrayProperty->GetFName(), LocalizableMessage, Index);

							if (ClientEntry.ReplicationOwner.IsValid())
							{
								ClientEntry.ReplicationOwner->ForceNetUpdate();
							}
						}
					}
				}

				bDefaultCopy = false;
			}
		}
	}
	else if (!AuthorityEntries.IsEmpty() && IsSubscribable(VerseProperty))
	{
		for (FClientEntry& ClientEntry : AuthorityEntries)
		{
			bool bDidHandlePropertyChange = false;
			for (const TSubclassOf<UPropertyInterfaceValueBase>& PropertyInterfaceValueType : UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes())
			{
				if (PropertyInterfaceValueType.GetDefaultObject()->CheckHandleSubscribablePropertyValueChanged(this, ClientEntry.ReplicationCopy, VerseProperty))
				{
					bDidHandlePropertyChange = true;
					break;
				}
			}

			if (!bDidHandlePropertyChange)
			{
				//If you are there, it means that an unsupported type was used. Investigate why we are here, or add support for this new type everywhere if desired.
				checkNoEntry();
			}

			if (ClientEntry.ReplicationOwner.IsValid())
			{
				ClientEntry.ReplicationOwner->ForceNetUpdate();
			}
		}
	}

	// (If not PropertyInterface, then) Copy the value of each entry to the child that will be replicated.
	if (bDefaultCopy)
	{
		for (FClientEntry& ClientEntry : AuthorityEntries)
		{
			check(ClientEntry.ReplicationCopy);
			VerseProperty->CopyCompleteValue_InContainer(ClientEntry.ReplicationCopy.Get(), this);
			UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(ClientEntry.ReplicationCopy.Get(), VerseProperty->RepIndex, VerseProperty->GetFName());

			if (ClientEntry.ReplicationOwner.IsValid())
			{
				ClientEntry.ReplicationOwner->ForceNetUpdate();
			}
		}
	}
}

void parameterized_property_interface::PostLoadSubobjects(FObjectInstancingGraph* OuterInstanceGraph)
{
	FObjectInstancingGraph InstanceGraph;

	bool bEnablePostLoadHack = true;
	if (UVerseClass* VerseClass = Cast<UVerseClass>(GetClass()))
	{
		bEnablePostLoadHack &= VerseClass->HasInstancedSemantics();
	}

	// Note: Do not remove this code - it is required for backwards compatibility.
	if (bEnablePostLoadHack)
	{
		if (OuterInstanceGraph == nullptr)
		{
			// Same as graph init in UObject::PostLoadSubobjects
			InstanceGraph.SetDestinationRoot(this);
			InstanceGraph.SetLoadingObject(true);
			OuterInstanceGraph = &InstanceGraph;
		}

		for (FProperty* Property = GetClass()->PropertyLink; Property; Property = Property->PropertyLinkNext)
		{
			FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property);
			if (ObjectProperty && ObjectProperty->PropertyClass && ObjectProperty->HasAnyPropertyFlags(CPF_InstancedReference) && (
				ObjectProperty->PropertyClass->IsChildOf(verse::message::StaticClass()) ||
				ObjectProperty->PropertyClass->IsChildOf(UVerseAssetPtr::StaticClass())))
			{
				const UObject* Object = ObjectProperty->GetObjectPropertyValue_InContainer(this);
				const UObject* Outer = Object ? Object->GetOuter() : nullptr;
				const UObject* Archetype = GetArchetype();
				if (Object && (Outer != this) && (Outer != Archetype))
				{
					OuterInstanceGraph->AddPropertyToSubobjectExclusionList(ObjectProperty);
				}
			}
		}
	}

	Super::PostLoadSubobjects(OuterInstanceGraph);
}

void parameterized_property_interface::BeginDestroy()
{
	Super::BeginDestroy();

	FTSTicker::RemoveTicker(RelocalizeMessagesTickerHandle);

	if (bPostNetReceived && AuthoritativeKey.IsValid())
	{
		if (UWorld* World = GetWorld())
		{
			if (UVersePropertyInterfaceClientRegistrySubsystem* Registry = World->GetSubsystem<UVersePropertyInterfaceClientRegistrySubsystem>())
			{
				Registry->UnregisterReplicationCopy(AuthoritativeKey, this);
			}
		}
	}

	MessageReplicatorArray.Items.Empty();

	for (FClientEntry& ClientEntry : AuthorityEntries)
	{
		if (ClientEntry.ReplicationOwner.IsValid())
		{
			ClientEntry.ReplicationOwner->OnPerPlayerDataReplicationDestroyed.RemoveAll(this);
		}
		ClientEntry.CleanUpSubObjects();

		// Children only this entry reached are now unreachable, and nothing else will ask for a sweep.
		RequestSweep(ClientEntry);
	}
}

#if WITH_VERSE_BPVM
FName parameterized_property_interface::GetSubscribableFunctionName(const FProperty* Property)
{
	//TODO: implement a better way to get the verse path than stealing it from the Replication notification function!
	FString PackageVersePath = Verse::Names::UEFuncToVerseName(Property->GetRepNotifyFunc().ToString());
	const int32 EndOfPath = PackageVersePath.Find(")");
	if (EndOfPath == INDEX_NONE || EndOfPath == PackageVersePath.Len())
	{
		return FName();
	}

	PackageVersePath = PackageVersePath.Left(EndOfPath + 1);

	const FString VariableName = Verse::Names::UEPropToVerseName(Property->GetName());
	const FString VariableType = [Property]() -> FString
	{
		for (const TSubclassOf<UPropertyInterfaceValueBase>& PropertyInterfaceValueType : UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes())
		{
			const FString Result = PropertyInterfaceValueType.GetDefaultObject()->GetVerseValueTypeNameString(Property);
			if (!Result.IsEmpty())
			{
				return Result;
			}
		}

		//If you are there, it means that an unsupported type was used. Investigate why we are here, or add support for this new type everywhere if desired.
		checkNoEntry();
		return TEXT("");
	}
	();

	TStringBuilder<1024> FunctionName;
	FunctionName.Append(PackageVersePath);
	FunctionName.Append("Set");
	FunctionName.Append(VariableName);
	FunctionName.Append("(:");
	FunctionName.Append(VariableType);
	FunctionName.Append(")");

	return Verse::Names::VerseFuncToUEFName(FunctionName);
}
#else
FUtf8String parameterized_property_interface::GetDecoratedFunctionName(const FProperty* Property)
{
	//TODO: implement a better way to get the verse path than stealing it from the Replication notification function!
	FString PackageVersePath = Verse::Names::UEFuncToVerseName(Property->GetRepNotifyFunc().ToString());
	const int32 EndOfPath = PackageVersePath.Find(")");
	if (EndOfPath == INDEX_NONE || EndOfPath == PackageVersePath.Len())
	{
		return FUtf8String();
	}

	PackageVersePath = PackageVersePath.Left(EndOfPath + 1);

	const FString VariableName = Verse::Names::UEPropToVerseName(Property->GetName());
	const FString VariableType = [Property]() -> FString
	{
		for (const TSubclassOf<UPropertyInterfaceValueBase>& PropertyInterfaceValueType : UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes())
		{
			const FString Result = PropertyInterfaceValueType.GetDefaultObject()->GetVerseValueTypeNameString(Property);
			if (!Result.IsEmpty())
			{
				return Result;
			}
		}

		checkNoEntry(); //Unsupported type!
		return TEXT("");
	}
	();

	TUtf8StringBuilder<1024> FunctionName;
	FunctionName.Append(PackageVersePath);
	FunctionName.Append("Set");
	FunctionName.Append(VariableName);
	FunctionName.Append("(:");
	FunctionName.Append(VariableType);
	FunctionName.Append(")");

	return FUtf8String(FunctionName.ToView());
}
#endif

bool parameterized_property_interface::IsSubscribable(const FProperty* Property) const
{
	property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
	if (UPropertyInterfaceGeneratedClass* DefinitionClass = CastChecked<UPropertyInterfaceGeneratedClass>(DefinitionPtr->Get(), ECastCheckedType::NullAllowed))
	{
		FName VerseName = Verse::Names::UEPropToVerseFName(Property->GetFName());
		FProperty* UE5Property = DefinitionClass->FindPropertyByName(VerseName);
		if (UE5Property)
		{
			if (!UE5Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly))
			{
				return true;
			}
		}
	}
	return false;
}

void parameterized_property_interface::PostNetReceive()
{
	Super::PostNetReceive();

	if (!bPostNetReceived)
	{
		bPostNetReceived = true;

		// Index this copy by AuthoritativeKey so other systems can find it (see
		// UVersePropertyInterfaceClientRegistrySubsystem::FindReplicationCopy). The key is
		// part of the initial replication payload, so it is set before this point.
		if (AuthoritativeKey.IsValid())
		{
			if (UWorld* World = GetWorld())
			{
				if (UVersePropertyInterfaceClientRegistrySubsystem* Registry = World->GetSubsystem<UVersePropertyInterfaceClientRegistrySubsystem>())
				{
					Registry->RegisterReplicationCopy(AuthoritativeKey, this);
				}
			}
		}

		OnPropertyInterfaceJustReplicated();
	}
}

void parameterized_property_interface::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	UVerseClass* CurrentClass = Cast<UVerseClass>(GetClass());
	while (CurrentClass != nullptr && !CurrentClass->IsNativeBound())
	{
		for (TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			FProperty* Prop = *It;
			if (Prop != NULL && Prop->GetPropertyFlags() & CPF_Net)
			{
#if WITH_EDITOR
				if ((GWorld && GWorld->GetNetMode() == NM_Client) || !IsSubscribable(Prop))
#elif WITH_SERVER_CODE // Server only so that client doesn't sync load the parameter collection in IsSubscribable()
				if (!IsSubscribable(Prop)) // Subscribable properties use their own replication mechanism.
#endif
				{
					OutLifetimeProps.AddUnique(FLifetimeProperty(Prop->RepIndex, COND_None, REPNOTIFY_OnChanged, true));
				}
			}
		}

		CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
	}
}

void parameterized_property_interface::OnPropertyInterfaceJustReplicated()
{
	check(LocalClientInstance == nullptr);
	check(AuthorityEntries.IsEmpty());
	LocalPropertyMapping.Reset();
	if (LoadHandle)
	{
		LoadHandle->CancelHandle();
		LoadHandle.Reset();
	}

	UE_LOGF(LogVerseAssets, VeryVerbose, "A property interface asset just replicated.");

	if (CVarVerseClientAsyncLoadPropertyInterfaces.GetValueOnGameThread())
	{
		if (CVarVerseClientAsyncLoadPropertyInterfacesDelay.GetValueOnGameThread() > 0.f)
		{
			FTimerHandle TimerHandle;
			GetWorld()->GetTimerManager().SetTimer(TimerHandle, FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
				LoadHandle = DefinitionPtr->AsyncLoad(FStreamableDelegate::CreateUObject(this, &parameterized_property_interface::OnPropertyInterfaceObjectLoaded));
			}), CVarVerseClientAsyncLoadPropertyInterfacesDelay.GetValueOnGameThread(), false);
		}
		else
		{
			property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
			LoadHandle = DefinitionPtr->AsyncLoad(FStreamableDelegate::CreateUObject(this, &parameterized_property_interface::OnPropertyInterfaceObjectLoaded));
		}
	}
	else
	{
		OnPropertyInterfaceObjectLoaded();
	}
}
	
namespace ParameterizedPropertyInterfacePrivate
{
	bool IsTextOrTextArray(const FProperty* Property)
	{
		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
		return CastField<FTextProperty>(ArrayProperty ? ArrayProperty->Inner : Property) != nullptr;
	}

	FText* FindText(UObject& Container, const FProperty& Property, int32 ArrayIndex)
	{
		if (const FTextProperty* TextProperty = CastField<FTextProperty>(&Property))
		{
			return ArrayIndex == 0 ? TextProperty->ContainerPtrToValuePtr<FText>(&Container) : nullptr;
		}

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property);
		if (ArrayProperty && CastField<FTextProperty>(ArrayProperty->Inner))
		{
			FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(&Container));
			return ArrayHelper.IsValidIndex(ArrayIndex) ? reinterpret_cast<FText*>(ArrayHelper.GetRawPtr(ArrayIndex)) : nullptr;
		}

		return nullptr;
	}
}

void parameterized_property_interface::OnPropertyInterfaceObjectLoaded()
{
	LoadHandle.Reset();
	property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
	UPropertyInterfaceGeneratedClass* DefinitionClass = CastChecked<UPropertyInterfaceGeneratedClass>(DefinitionPtr->Get(), ECastCheckedType::NullAllowed);
	ensureMsgf(DefinitionClass, TEXT("Failed to load property interface class [%s]"), *DefinitionPtr->GetSoftObjectPath().ToString());
	if (DefinitionClass == nullptr)
	{
		UE_LOGF(LogVerseAssets, Error, "Failed to load property interface class [%ls]", *DefinitionPtr->GetSoftObjectPath().ToString());
		return;
	}
	LocalClientInstance = NewObject<UPropertyInterface>(this, DefinitionClass);
	UE_LOGF(LogVerseAssets, VeryVerbose, "Local Instance created for property interface %ls]", *LocalClientInstance->GetName());

	// Initialize the property mapping and copy the default values
	for (TFieldIterator<FProperty> VersePropertyIt(GetClass()); VersePropertyIt; ++VersePropertyIt)
	{
		FName VerseName = Verse::Names::UEPropToVerseFName(VersePropertyIt->GetFName());
		FProperty* UE5Property = DefinitionClass->FindPropertyByName(VerseName);
		UE::FieldNotification::FFieldId FieldId = LocalClientInstance->GetFieldNotificationDescriptor().GetField(DefinitionClass, VerseName);
		if (UE5Property)
		{
			LocalPropertyMapping.Add(VersePropertyIt->GetFName(), {FieldId, UE5Property});
			OnPropertyChanged(*VersePropertyIt);

			if (IsSubscribable(*VersePropertyIt))
			{
				//Only add the delegate on the properties that are 2 way / subscribable.
				LocalClientInstance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateUObject(this, &parameterized_property_interface::OnLocalClientPropertyChanged));
			}
		}
	}

	MessageReplicatorArray.OwningPropertyInterface = this;
	for (const FPropertyInterfaceMessageReplicatorItem& Item : MessageReplicatorArray.Items)
	{
		OnMessageReplicated(Item.PropertyName, Item.ArrayIndex, Item.Message);
	}

	const bool bHasText = Algo::AnyOf(LocalPropertyMapping, [](const TPair<FName, FUE5PropertyEntry>& Pair) { return ParameterizedPropertyInterfacePrivate::IsTextOrTextArray(Pair.Value.Property); });
	if (bHasText && !LocalizedValuesInvalidatedHandle.IsValid())
	{
		LocalizedValuesInvalidatedHandle = ILocalizableMessageModule::Get().GetLocalizableMessageProcessor().OnLocalizedValuesInvalidated()
			.AddUObject(this, &parameterized_property_interface::HandleLocalizedValuesInvalidated);
	}

	OnInitialized.Broadcast();
	OnInitialized.Clear();
	LocalOnClientInstanceCreated.Broadcast(this);
}

void parameterized_property_interface::HandleLocalizedValuesInvalidated()
{
	if (RelocalizeMessagesTickerHandle.IsValid())
	{
		return;
	}

	// Many player states replicate at once on join, so re-localizing is coalesced into one pass.
	RelocalizeMessagesTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float)
	{
		RelocalizeMessagesTickerHandle.Reset();
		RelocalizeMessages();
		return false;
	}));
}

void parameterized_property_interface::RelocalizeMessages()
{
	if (!LocalClientInstance)
	{
		return;
	}

	FLocalizableMessageProcessor& Processor = ILocalizableMessageModule::Get().GetLocalizableMessageProcessor();
	const FLocalizationContext Context(GetWorld());
	TArray<UE::FieldNotification::FFieldId, TInlineAllocator<8>> ChangedFields;

	// The replicated messages, rather than the Verse messages rebuilt from them, still identify players whose agents weren't resolvable on arrival.
	for (const FPropertyInterfaceMessageReplicatorItem& Item : MessageReplicatorArray.Items)
	{
		// Optional messages are never applied on the client (see OnMessageReplicated), so their items are skipped too.
		const FUE5PropertyEntry* PropertyEntry = Item.Message.Substitutions.IsEmpty() || CastField<FOptionalProperty>(GetClass()->FindPropertyByName(Item.PropertyName))
			? nullptr
			: LocalPropertyMapping.Find(Item.PropertyName);
		FText* DisplayedText = PropertyEntry ? ParameterizedPropertyInterfacePrivate::FindText(*LocalClientInstance, *PropertyEntry->Property, Item.ArrayIndex) : nullptr;
		if (!DisplayedText)
		{
			continue;
		}

		// Format arguments are compared too, since a culture change rebuilds text from them.
		FText Text = Processor.Relocalize(Item.Message, *DisplayedText, Context);
		if (!Text.IdenticalTo(*DisplayedText, ETextIdenticalModeFlags::DeepCompare | ETextIdenticalModeFlags::LexicalCompareInvariants))
		{
			*DisplayedText = MoveTemp(Text);
			ChangedFields.AddUnique(PropertyEntry->FieldId);
		}
	}

	for (const UE::FieldNotification::FFieldId& FieldId : ChangedFields)
	{
		TGuardValue<UE::FieldNotification::FFieldId> Guard(FieldModifiedFromServer, FieldId);
		LocalClientInstance->BroadcastFieldValueChanged(FieldId);
	}
}

void parameterized_property_interface::OnChangedPropertyWeak(TWeakFieldPtr<const FProperty> Property)
{
	if (const FProperty* ChangedProperty = Property.Get())
	{
		OnPropertyChanged(ChangedProperty);
	}
}

void parameterized_property_interface::OnReplicationOwnerDestroyed(FPropertyInterfaceKey InKey)
{
	const int32 EntryIndex = AuthorityEntries.IndexOfByPredicate([InKey](const FClientEntry& Other) { return Other.Key == InKey; });
	if (EntryIndex != INDEX_NONE)
	{
		FClientEntry& FoundEntry = AuthorityEntries[EntryIndex];
		FoundEntry.CleanUpSubObjects();
		AuthorityEntries.RemoveAtSwap(EntryIndex);
	}
}

//TODO FORT-800693: ensure we handle properly arrays, vector,...
void parameterized_property_interface::OnLocalClientPropertyChanged(UObject* InSourceObject, UE::FieldNotification::FFieldId InFieldId)
{
	if (FieldModifiedFromServer == InFieldId)
	{
		return; //The current modification come from the server, we must not notify the server in return.
	}

	check(AuthorityEntries.IsEmpty()); //Validate we are not called on the server.

	property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
	UPropertyInterfaceGeneratedClass* DefinitionClass = CastChecked<UPropertyInterfaceGeneratedClass>(DefinitionPtr->Get(), ECastCheckedType::NullAllowed);
	if (DefinitionClass == nullptr)
	{
		UE_LOGF(LogVerseAssets, Error, "Failed to load property interface class [%ls]", *DefinitionPtr->GetSoftObjectPath().ToString());
		return;
	}

	FProperty* UE5Property = DefinitionClass->FindPropertyByName(InFieldId.GetName());
	FProperty* VerseProperty = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(*InFieldId.GetName().ToString()));

	if (UE5Property != nullptr && VerseProperty != nullptr)
	{
		if (!UE5Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly))
		{
			if (Private::FPropertyConversion::CopyCompleteValue_InContainer_UnrealToVerse(GetWorld(), LocalClientInstance, this, UE5Property, VerseProperty))
			{
				AVersePerPlayerDataReplication* ClientRepData = Cast<AVersePerPlayerDataReplication>(GetOuter());
				if (ClientRepData)
				{
					UE_LOGF(LogVerseAssets, VeryVerbose, "Client: Sending to server Parameter Collection [%ls - %ls]'s Value [%ls] change at [%ls] for PlayerController [%ls]", *Key.ToString(), *Verse::Names::UEPropToVerseName(GetName()), *InFieldId.GetName().ToString(), *FDateTime::UtcNow().ToIso8601(), *GetControllerUniqueNetIdDebugString(ClientRepData->GetPlayerController()));

					bool bDidSendValueToServer = false;
					for (const TSubclassOf<UPropertyInterfaceValueBase>& PropertyInterfaceValueType : UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes())
					{
						if (PropertyInterfaceValueType.GetDefaultObject()->SendLocalValueToServer(Key, InFieldId.GetName(), this, VerseProperty))
						{
							bDidSendValueToServer = true;
							break;
						}
					}

					if (!bDidSendValueToServer)
					{
						//If you are there, it means that an unsupported type was used. Investigate why we are here, or add support for this new type everywhere if desired.
						checkNoEntry();
					}
				}
			}
		}
	}
}

void parameterized_property_interface::CreateChild(FClientEntry& ClientEntry, parameterized_property_interface* Child, const FProperty* Property)
{
	if (AVersePerPlayerDataReplication* ReplicationOwner = ClientEntry.ReplicationOwner.Get(); ensure(ReplicationOwner))
	{
		// Only adds entries to other property interfaces (a cycle leads back to ClientEntry, which already exists), so ClientEntry stays valid.
		Child->FindOrAddClientEntry(*ReplicationOwner);

		FChildPropertyInterface& NewChildPropertyInterface = ClientEntry.PropertyInterfaceChildrenByPropertyName.FindOrAdd(Property->GetFName());
		NewChildPropertyInterface.PropertyInterface = Child;
		ensureMsgf(SetChildReplicatedPointer(ClientEntry, NewChildPropertyInterface, Child, Property), TEXT("Child [%s] of [%s] has no replication copy to point at"), *Child->GetName(), *GetName());
	}
}

bool parameterized_property_interface::SetChildReplicatedPointer(FClientEntry& ClientEntry, FChildPropertyInterface& ChildEntry, parameterized_property_interface* Child, const FProperty* Property)
{
	if (!ClientEntry.ReplicationOwner.IsValid() || !ClientEntry.ReplicationCopy)
	{
		return false;
	}

	ChildEntry.Key = Child->GetClientKey(ClientEntry.ReplicationOwner.Get());
	UObject* NewReplicatedValue = Child->GetReplicationCopy(ChildEntry.Key);
	if (NewReplicatedValue == nullptr)
	{
		return false;
	}

	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		uint8* OptionalValuePtr = OptionalProperty->ContainerPtrToValuePtr<uint8>(ClientEntry.ReplicationCopy.Get());
		void* ValuePtr = OptionalProperty->MarkSetAndGetInitializedValuePointerToReplace(OptionalValuePtr);
		if (!ensure(ValuePtr))
		{
			return false;
		}

		const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(OptionalProperty->GetValueProperty());
		ObjectProperty->SetObjectPropertyValue_InContainer(ValuePtr, NewReplicatedValue, 0);
	}
	else
	{
		const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property);
		ObjectProperty->SetObjectPropertyValue_InContainer(ClientEntry.ReplicationCopy.Get(), NewReplicatedValue, 0);
	}

	return true;
}

bool parameterized_property_interface::SetArrayElementReplicatedPointer(FClientEntry& ClientEntry, FChildPropertyInterface& ChildEntry, parameterized_property_interface* Child, const FObjectProperty* ArrayElementProperty, void* ElementSourceAddress)
{
	if (!ClientEntry.ReplicationOwner.IsValid())
	{
		return false;
	}

	ChildEntry.Key = Child->GetClientKey(ClientEntry.ReplicationOwner.Get());
	UObject* NewReplicatedValue = Child->GetReplicationCopy(ChildEntry.Key);
	if (NewReplicatedValue == nullptr)
	{
		return false;
	}

	ArrayElementProperty->SetObjectPropertyValue(ElementSourceAddress, NewReplicatedValue);
	return true;
}

void parameterized_property_interface::CreateArrayElement(FClientEntry& ClientEntry, parameterized_property_interface* Child, const FObjectProperty* ArrayElementProperty, void* ElementSourceAddress, const FName& ArrayPropertyName, int32 SourceArrayIndex)
{
	if (AVersePerPlayerDataReplication* ReplicationOwner = ClientEntry.ReplicationOwner.Get(); ensure(ReplicationOwner))
	{
		// Only adds entries to other property interfaces (a cycle leads back to ClientEntry, which already exists), so ClientEntry stays valid.
		Child->FindOrAddClientEntry(*ReplicationOwner);

		TArray<FChildPropertyInterface>& Array = ClientEntry.PropertyInterfaceArraysByPropertyName.FindOrAdd(ArrayPropertyName);
		FChildPropertyInterface& NewChildPropertyInterface = Array.AddDefaulted_GetRef();
		NewChildPropertyInterface.PropertyInterface = Child;
		NewChildPropertyInterface.SourceArrayIndex = SourceArrayIndex;
		ensureMsgf(SetArrayElementReplicatedPointer(ClientEntry, NewChildPropertyInterface, Child, ArrayElementProperty, ElementSourceAddress), TEXT("Element [%d] [%s] of [%s] has no replication copy to point at"), SourceArrayIndex, *Child->GetName(), *GetName());
	}
}

void parameterized_property_interface::OnMessageReplicated(FName PropertyName, int32 ArrayIndex, const FLocalizableMessage& Message)
{
	if (const FProperty* Property = GetClass()->FindPropertyByName(PropertyName))
	{
		if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
		{
			if (ObjectProperty->PropertyClass->IsChildOf(message::StaticClass()))
			{
				TNonNullPtr<message> VerseMessage = IVerseModule::Get().GetLocalizationProcessor().ToMessage(Message, this);
				ObjectProperty->SetObjectPropertyValue_InContainer(this, VerseMessage.Get());
				
			}
		}
		else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
		{
			if (const FObjectProperty* ElementProperty = CastField<const FObjectProperty>(ArrayProperty->Inner))
			{
				if (ElementProperty->PropertyClass->IsChildOf(message::StaticClass()))
				{
					FScriptArrayHelper ArrayHelper = FScriptArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(this));
					ArrayHelper.ExpandForIndex(ArrayIndex);

					TNonNullPtr<message> VerseMessage = IVerseModule::Get().GetLocalizationProcessor().ToMessage(Message, this);
					ElementProperty->SetObjectPropertyValue(ArrayHelper.GetElementPtr(ArrayIndex), VerseMessage.Get());
				}
			}
		}

		OnPropertyChanged(Property);
	}
}

void parameterized_property_interface::OnTwoWayPropertyReplicated(UPropertyInterfaceValueBase* PropertyInterfaceValueBase)
{
	//TODO: for server/client replication delay handing, compare ids here to not replicate a value from server that would be too old (because the client changed the value in the meantime)
	if (const FProperty* Property = GetClass()->FindPropertyByName(PropertyInterfaceValueBase->PropertyName))
	{
		const bool bDidCopySuccessfully = PropertyInterfaceValueBase->CopyValueToCollection(this, Property);
		if (!bDidCopySuccessfully)
		{	//If you are there, it means that an unsupported type was used. Investigate why we are here, or add support for this new type everywhere if desired.
			checkNoEntry();
		}

		OnPropertyChanged(Property);
	}
}

void parameterized_property_interface::CleanUpClientEntries()
{
	for (int32 i = AuthorityEntries.Num() - 1; i >= 0; --i)
	{
		FClientEntry& ClientEntry = AuthorityEntries[i];

		if (ClientEntry.ReplicationOwner.IsValid())
		{
			ClientEntry.ReplicationOwner->OnPerPlayerDataReplicationDestroyed.RemoveAll(this);
		}

		ClientEntry.CleanUpSubObjects();
	}

	AuthorityEntries.Empty();
}

FPropertyInterfaceKey parameterized_property_interface::FindOrAddClientEntry(AVersePerPlayerDataReplication& ReplicationOwner)
{
	const FPropertyInterfaceKey ExistingKey = GetClientKey(&ReplicationOwner);
	if (ExistingKey.IsValid())
	{
		// Every direct reference and every parent edge goes through here: the entry is wanted again, so the sweep gives it a full delay.
		ReplicationOwner.KeepPropertyInterfaceAlive(ExistingKey);
		return ExistingKey;
	}
	return AddClientEntry(ReplicationOwner).Key;
}

parameterized_property_interface::FClientEntry& parameterized_property_interface::AddClientEntry(AVersePerPlayerDataReplication& InReplicationOwner)
{
	// This technically isn't the "correct" place to put this, but it guarantees this PI has an AuthoritativeKey setup before it's duplicated for replication
	GetOrCreateAuthoritativeKey();

	AVersePerPlayerDataReplication* ReplicationOwner = &InReplicationOwner;

	FClientEntry& ClientEntry = AuthorityEntries.AddDefaulted_GetRef();
	ClientEntry.Key = FPropertyInterfaceKey::MakeKey();
	ClientEntry.ReplicationOwner = ReplicationOwner;

	ReplicationOwner->OnPerPlayerDataReplicationDestroyed.AddUObject(this, &parameterized_property_interface::OnReplicationOwnerDestroyed, ClientEntry.Key);
	
	// Don't propagate flags like RF_WasLoaded because stable replication won't work
	EObjectFlags FlagMask = RF_AllFlags & ~(RF_WasLoaded | RF_LoadCompleted | RF_ArchetypeObject | RF_ClassDefaultObject);
	ClientEntry.ReplicationCopy = NewObject<parameterized_property_interface>(ReplicationOwner, GetClass(), NAME_None, GetMaskedFlags(FlagMask), this);
	ClientEntry.ReplicationCopy->Key = ClientEntry.Key;

	ensure(ClientEntry.ReplicationOwner->IsUsingRegisteredSubObjectList());

	AsyncLoadPropertyInterface(FStreamableDelegate::CreateUObject(this, &parameterized_property_interface::ReplicatePropertyInterfaceForClient, ClientEntry.Key));
	ReplicationOwner->RegisterPropertyInterface(ClientEntry.Key, this);

	// All the child PropertyInterface needs to be added and the child needs to be duplicated if needed.
	for (TPropertyValueIterator<FObjectProperty> It(this->GetClass(), this, EPropertyValueIteratorFlags::NoRecursion, EFieldIteratorFlags::ExcludeDeprecated); It; ++It)
	{
		const FObjectProperty* ObjectProperty = It.Key();
		void const* ValuePtr = It.Value();
		UObject* PropertyValue = ObjectProperty->GetObjectPropertyValue(ValuePtr);

		if (parameterized_property_interface* Child = Cast<parameterized_property_interface>(PropertyValue))
		{
			CreateChild(ClientEntry, Child, ObjectProperty);
		}
		else if (message* VerseMessage = Cast<message>(PropertyValue))
		{
			ClientEntry.ReplicationCopy->MessageReplicatorArray.AddOrReplace(ObjectProperty->GetFName(), IVerseModule::Get().GetLocalizationProcessor().ToLocalizableMessage(VerseMessage, this));
		}
	}

	for (TPropertyValueIterator<FOptionalProperty> It(this->GetClass(), this, EPropertyValueIteratorFlags::NoRecursion, EFieldIteratorFlags::ExcludeDeprecated); It; ++It)
	{
		const FOptionalProperty* OptionalProperty = It.Key();
		if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(OptionalProperty->GetValueProperty()))
		{
			const uint8* OptionalValuePtr = OptionalProperty->ContainerPtrToValuePtr<uint8>(this);
			if (const void* ValuePtr = OptionalProperty->GetValuePointerForReadIfSet(OptionalValuePtr))
			{
				UObject* PropertyValue = ObjectProperty->GetObjectPropertyValue_InContainer(ValuePtr);

				if (parameterized_property_interface* Child = Cast<parameterized_property_interface>(PropertyValue))
				{
					CreateChild(ClientEntry, Child, OptionalProperty);
				}
				else if (message* VerseMessage = Cast<message>(PropertyValue))
				{
					ClientEntry.ReplicationCopy->MessageReplicatorArray.AddOrReplace(OptionalProperty->GetFName(), IVerseModule::Get().GetLocalizationProcessor().ToLocalizableMessage(VerseMessage, this));
				}
			}
		}
	}

	// All the array elements of type PropertyInterface need to be added and the elements need to be duplicated if needed.
	for (TFieldIterator<FArrayProperty> VersePropertyIt(GetClass()); VersePropertyIt; ++VersePropertyIt)
	{
		if (const FArrayProperty* VerseArrayProperty = *VersePropertyIt)
		{
			if (const FObjectProperty* ElementProperty = CastField<const FObjectProperty>(VerseArrayProperty->Inner))
			{
				if (ElementProperty->PropertyClass->IsChildOf(parameterized_property_interface::StaticClass()))
				{
					void* SourceAddressReplicated = VersePropertyIt->ContainerPtrToValuePtr<void>(ClientEntry.ReplicationCopy.Get());
					FScriptArrayHelper VerseArrayReplicated = FScriptArrayHelper(VerseArrayProperty, SourceAddressReplicated);
					for (int32 Index = 0; Index < VerseArrayReplicated.Num(); ++Index)
					{
						void* ValuePtr = VerseArrayReplicated.GetElementPtr(Index);
						if (parameterized_property_interface* Child = Cast<parameterized_property_interface>(ElementProperty->GetObjectPropertyValue(ValuePtr)))
						{
							CreateArrayElement(ClientEntry, Child, ElementProperty, ValuePtr, VerseArrayProperty->GetFName(), Index);
						}
					}
				}
				else if (ElementProperty->PropertyClass->IsChildOf(message::StaticClass()))
				{
					void* SourceAddressReplicated = VersePropertyIt->ContainerPtrToValuePtr<void>(this);
					FScriptArrayHelper VerseArrayReplicated = FScriptArrayHelper(VerseArrayProperty, SourceAddressReplicated);
					for (int32 Index = 0; Index < VerseArrayReplicated.Num(); ++Index)
					{
						void* ValuePtr = VerseArrayReplicated.GetElementPtr(Index);
						if (message* VerseMessage = Cast<message>(ElementProperty->GetObjectPropertyValue(ValuePtr)))
						{
							ClientEntry.ReplicationCopy->MessageReplicatorArray.AddOrReplace(VerseArrayProperty->GetFName(), IVerseModule::Get().GetLocalizationProcessor().ToLocalizableMessage(VerseMessage, this), Index);
						}
					}
				}
			}
		}
	}

	return ClientEntry;
}

void parameterized_property_interface::ReplicatePropertyInterfaceForClient(FPropertyInterfaceKey InKey)
{
	FClientEntry* ClientEntry = AuthorityEntries.FindByPredicate([InKey](const FClientEntry& Other)
		{
			return Other.Key == InKey;
		});
	if (ClientEntry)
	{
		ClientEntry->ReplicationOwner->AddReplicatedSubObject(ClientEntry->ReplicationCopy);

		// Setup replication for 2 way properties (one way properties are replicated using the standard replication system).
		for (TFieldIterator<FProperty> VersePropertyIt(GetClass()); VersePropertyIt; ++VersePropertyIt)
		{
			FProperty* VerseProperty = *VersePropertyIt;
			if (IsSubscribable(VerseProperty))
			{
				UPropertyInterfaceValueBase* NewPropertyInterfaceValue = nullptr;

				for (const TSubclassOf<UPropertyInterfaceValueBase>& PropertyInterfaceValueType : UPropertyInterfaceValueBase::GetPropertyInterfaceValueTypes())
				{
					NewPropertyInterfaceValue = PropertyInterfaceValueType.GetDefaultObject()->ConstructValue(this, VerseProperty);
					if (NewPropertyInterfaceValue)
					{
						break;
					}
				}

				if (NewPropertyInterfaceValue != nullptr)
				{
					NewPropertyInterfaceValue->PropertyName = VerseProperty->GetFName();
					NewPropertyInterfaceValue->Owner = ClientEntry->ReplicationCopy;
					ClientEntry->ReplicationCopy->TwoWayProperties.Add(NewPropertyInterfaceValue);
					ClientEntry->ReplicationOwner->AddReplicatedSubObject(NewPropertyInterfaceValue);
				}
				else
				{
					//If you are there, it means that an unsupported type was used. Investigate why we are here, or add support for this new type everywhere if desired.
					checkNoEntry();
				}
			}
		}
	}
}

FPropertyInterfaceKey parameterized_property_interface::GetClientKey(const AVersePerPlayerDataReplication* ReplicationOwner) const
{
	if (ReplicationOwner == nullptr)
	{
		return FPropertyInterfaceKey();
	}

	for (const FClientEntry& ClientEntry : AuthorityEntries)
	{
		if (ClientEntry.ReplicationOwner.Get() == ReplicationOwner)
		{
			return ClientEntry.Key;
		}
	}

	return FPropertyInterfaceKey();
}

void parameterized_property_interface::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	verse::parameterized_property_interface* Instance = static_cast<verse::parameterized_property_interface*>(InThis);
	Collector.AddReferencedObject(Instance->LocalClientInstance);
	for (FClientEntry& Entry : Instance->AuthorityEntries)
	{
		Collector.AddReferencedObject(Entry.ReplicationCopy);
		Collector.AddReferencedObjects(Entry.ReplicationCopy->TwoWayProperties);
	}
}

void parameterized_property_interface::AsyncLoadPropertyInterface(FStreamableDelegate AsyncLoadDelegte)
{
	property_interface_UE5_definition* DefinitionPtr = UE5Class.Get().Get();
	DefinitionPtr->AsyncLoad(AsyncLoadDelegte);
}

} //namespace
