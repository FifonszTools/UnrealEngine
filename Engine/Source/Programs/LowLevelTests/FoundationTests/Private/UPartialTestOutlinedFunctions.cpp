// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UPartialTestPartials.h"
#include "UObject/AssetRegistryTagsContext.h"

// Implementation of FTestOutlinedFunctionPartial functions
// These are outlined (not inline) to test that UHT properly generates
// function registration for non-inline partial functions

int32 FTestOutlinedFunctionPartial::GetStoredValue() const
{
	return StoredValue;
}

void FTestOutlinedFunctionPartial::SetStoredValue(int32 NewValue)
{
	StoredValue = NewValue;
}

int32 FTestOutlinedFunctionPartial::MultiplyStoredValue(int32 Multiplier)
{
	StoredValue *= Multiplier;
	return StoredValue;
}

int32 FTestOutlinedFunctionPartial::GetOwnerNativeValue() const
{
	return GetOwner().NativeValue;
}

void UPartialFunctionKindsObject::PostInitProperties()
{
	Super::PostInitProperties();
	GetPartial<FFunctionKindsPartial>().bPostInitPropertiesForwarded = true;
}

UConstructedPartialObject::UConstructedPartialObject()
{
	OwnerCtorValue = 2;

	// The partial is already constructed, like a member would be
	FConstructedPartial& Partial = GetPartial<FConstructedPartial>();
	SeenPartialNativeValue = Partial.NativeValue;
	Partial.OwnerWrittenValue = 4;
	// The owner can create the partial's default subobjects too, partials create their own in CreateDefaultSubobjects
	Partial.Subobject = CreateDefaultSubobject<UPartialDefaultSubobject>(TEXT("PartialSubobject"));
	OwnerSubobject = CreateDefaultSubobject<UPartialDefaultSubobject>(TEXT("OwnerSubobject"));
}

FConstructedPartial::FConstructedPartial()
	: NativeValue(3)
{
}

void FConstructedPartial::PostInitProperties()
{
	SeenOwnerCtorValue = GetOwner().OwnerCtorValue;
}

ULifecyclePartialObject::ULifecyclePartialObject()
{
	OwnerCtorValue = 7;
	GetPartialLifecycleEvents().Add(TEXT("Owner.Constructor"));

	FLifecyclePartial& Partial = GetPartial<FLifecyclePartial>();
	Partial.OwnerWrittenValue = OwnerCtorValue;
	Partial.Subobject = CreateDefaultSubobject<UPartialDefaultSubobject>(TEXT("LifecycleSubobject"));
	Partial.Subobject->SubobjectValue = OwnerCtorValue;
}

UDerivedLifecyclePartialObject::UDerivedLifecyclePartialObject()
{
	GetPartialLifecycleEvents().Add(TEXT("DerivedOwner.Constructor"));
	GetPartial<FLifecyclePartial>().OwnerWrittenValue = 8;
}

void UForwardingPartialObject::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	GetPartialLifecycleEvents().Add(TEXT("Owner.Serialize"));
	Ar << OwnerHead;
	const int64 PartialsStart = Ar.Tell();
	UE::CoreUObject::Partials::Serialize(*StaticClass(), *this, Ar);
	PartialBytes = Ar.Tell() - PartialsStart;
	Ar << OwnerTail;
}

void UForwardingPartialObject::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);
	GetPartialLifecycleEvents().Add(TEXT("Owner.PreSave"));
	UE::CoreUObject::Partials::PreSave(*StaticClass(), *this, SaveContext);
}

void UForwardingPartialObject::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);
	GetPartialLifecycleEvents().Add(TEXT("Owner.GetAssetRegistryTags"));
	UE::CoreUObject::Partials::GetAssetRegistryTags(*StaticClass(), *this, Context);
}

bool UForwardingPartialObject::IsReadyForFinishDestroy()
{
	GetPartialLifecycleEvents().Add(TEXT("Owner.IsReadyForFinishDestroy"));
	const bool bPartialsReady = UE::CoreUObject::Partials::IsReadyForFinishDestroy(*StaticClass(), *this);
	return Super::IsReadyForFinishDestroy() && bPartialsReady;
}

void UDerivedForwardingPartialObject::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	GetPartialLifecycleEvents().Add(TEXT("DerivedOwner.Serialize"));
	UE::CoreUObject::Partials::Serialize(*StaticClass(), *this, Ar);
}

void UPartialHookSubobject::PostInitProperties()
{
	Super::PostInitProperties();
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		GetPartialLifecycleEvents().Add(GetName() + TEXT(".PostInitProperties"));
	}
	if (const USubobjectHookObject* Owner = Cast<USubobjectHookObject>(GetOuter()))
	{
		SeenOwnerCtorValue = Owner->OwnerCtorValue;
	}
}

USubobjectHookObject::USubobjectHookObject(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetPartialLifecycleEvents().Add(TEXT("HookOwner.Constructor"));
	OwnerCtorValue = 7;
	OwnerSubobject = CreateDefaultSubobject<UPartialDefaultSubobject>(TEXT("HookOwnerSubobject"));
	// Not created yet: the partial creates it once all the owner's constructors have run
	bPartialSubobjectInConstructor = GetPartial<FSubobjectHookPartial>().Subobject != nullptr;
}

UDerivedSubobjectHookObject::UDerivedSubobjectHookObject(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetPartialLifecycleEvents().Add(TEXT("DerivedHookOwner.Constructor"));
	OwnerCtorValue = 8;
}

UNoSubobjectHookObject::UNoSubobjectHookObject(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.DoNotCreateDefaultSubobject(TEXT("HookSubobject")))
{
}

USubclassSubobjectHookObject::USubclassSubobjectHookObject(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.SetDefaultSubobjectClass<UPartialHookSubobjectSubclass>(TEXT("HookSubobject")))
{
}
