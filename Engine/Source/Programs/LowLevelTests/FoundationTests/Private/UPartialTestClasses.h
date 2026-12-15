// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Templates/SubclassOf.h"
#include "UObject/Object.h"
#include "UObject/UObjectPartials.h"
#include "UObject/Class.h"
#include "UObject/Interface.h"
#include "UObject/CoreNet.h"
#include "UPartialTestClasses.generated.h"

UCLASS(Partial)
class UTestPartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 NativeValue = 100;

	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		// TODO: We want to support AddReferencedObjects on Partials
		// solution should be to add the Partials ARO directly to the schema
		// when there are Partials found that has the function
		Super::AddReferencedObjects(InThis, Collector);
	}


	UFUNCTION(BlueprintPure, Category = "PartialTest")
	int32 GetFooooo() const
	{
		return 32;
	}
};

UCLASS(Partial)
class UDerivedTestPartialObject : public UTestPartialObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 DerivedValue = 200;
};

UCLASS() // On purpose skip Partial attribute
class UDerivedDerivedTestPartialObject : public UDerivedTestPartialObject
{
	GENERATED_BODY()
};

UCLASS(Blueprintable, Partial)
class UBlueprintablePartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY(BlueprintReadWrite, Category = "PartialTest")
	int32 BlueprintValue = 500;
};

UCLASS(Partial)
class UPartialTestObject : public UObject
{
	GENERATED_BODY()
};

UCLASS(Partial)
class USerializationTestObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 NativeProperty = 100;

	UPROPERTY()
	FString NativeString = TEXT("Native");
};

UCLASS(Partial)
class UDerivedSerializationTestObject : public USerializationTestObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 DerivedProperty = 200;
};

// Same reflected layout as UMovedPropertyPartialObject, but with the properties declared on the class itself.
// Data saved from this class stands in for data saved before the properties moved into FMovedPropertyPartial.
UCLASS()
class UMovedPropertyNativeObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 StayingValue = 1;

	UPROPERTY()
	int32 MovedValue = 2;

	UPROPERTY()
	FString MovedString = TEXT("Default");
};

UCLASS(Partial)
class UMovedPropertyPartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 StayingValue = 1;
};

// Interfaces implemented by FTestInterfacePartial instead of by the owner class itself
UINTERFACE(NotBlueprintable)
class UTestPartialCallableInterface : public UInterface
{
	GENERATED_BODY()
};

class ITestPartialCallableInterface
{
	GENERATED_BODY()
public:
	virtual int32 GetPlainValue() const = 0;

	UFUNCTION(BlueprintCallable, Category = "PartialTest")
	virtual int32 GetCallableValue() const = 0;
};

UINTERFACE(Blueprintable)
class UTestPartialEventInterface : public UInterface
{
	GENERATED_BODY()
};

class ITestPartialEventInterface
{
	GENERATED_BODY()
public:
	UFUNCTION(BlueprintNativeEvent, Category = "PartialTest")
	int32 GetNativeEventValue() const;
};

UCLASS(Partial)
class UPartialInterfaceOwnerObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 OwnerValue = 7;
};

UCLASS(Partial)
class UDerivedPartialInterfaceOwnerObject : public UPartialInterfaceOwnerObject
{
	GENERATED_BODY()
};

// Owner of a partial with native members only, used to check that such partials still get memory reserved
UCLASS(Partial)
class UNativeOnlyPartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 OwnerValue = 3;
};

// Owners of partials aligned to more than the class, used to check that such a partial doesn't overlap the partials of the base class
UCLASS(Partial)
class UAlignmentBasePartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 OwnerValue = 4;
};

UCLASS(Partial)
class UAlignmentDerivedPartialObject : public UAlignmentBasePartialObject
{
	GENERATED_BODY()
};

// Adds a partial smaller than the over-aligned one of its base class, so its partials only end on that alignment if the
// class keeps it
UCLASS(Partial)
class UAlignmentMoreDerivedPartialObject : public UAlignmentDerivedPartialObject
{
	GENERATED_BODY()
};

// Owner of partials with bitfields and native bools, which must be reached through reflection at the partial's location
UCLASS(Partial)
class UBitfieldPartialObject : public UObject
{
	GENERATED_BODY()
public:
	UBitfieldPartialObject()
		: bOwnerBitA(true)
		, bOwnerBitB(false)
	{
	}

	UPROPERTY()
	uint8 bOwnerBitA : 1;

	UPROPERTY()
	uint8 bOwnerBitB : 1;

	UPROPERTY()
	int32 OwnerValue = 21;
};

// Adds a partial of its own, placed after the base class's partials
UCLASS(Partial)
class UDerivedBitfieldPartialObject : public UBitfieldPartialObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	uint8 bDerivedOwnerBit : 1;
};

// Owner of FOverridablePartial, whose interface implementation subclasses override with partials of their own
UCLASS(Partial)
class UOverridablePartialObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 BaseOwnerValue = 100;
};

// Overrides FOverridablePartial with FOverridingPartial. State specific to the subclass lives here since the override can't add data
UCLASS(Partial)
class UOverridingPartialObject : public UOverridablePartialObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 DerivedOwnerValue = 200;
};

// Inherits FOverridingPartial without declaring partials of its own
UCLASS(Partial)
class UInheritedOverridePartialObject : public UOverridingPartialObject
{
	GENERATED_BODY()
};

// Overrides FOverridingPartial again with FMoreDerivedOverridingPartial
UCLASS(Partial)
class UMoreDerivedOverridingPartialObject : public UInheritedOverridePartialObject
{
	GENERATED_BODY()
};

// Non-public state that only FFriendPartial reaches, through the friend declaration UHT adds for it
UCLASS(Partial)
class UPartialFriendOwnerObject : public UObject
{
	GENERATED_BODY()
public:
	int32 GetPrivateOwnerValue() const { return PrivateOwnerValue; }

protected:
	int32 ProtectedOwnerValue = 21;

	int32 GetOwnerSum() const { return ProtectedOwnerValue + PrivateOwnerValue; }

private:
	UPROPERTY()
	int32 PrivateOwnerValue = 34;

	void SetPrivateOwnerValue(int32 NewValue) { PrivateOwnerValue = NewValue; }
};

// Non-public state that only the override FFriendOverridePartial reaches
UCLASS(Partial)
class UPartialFriendDerivedOwnerObject : public UPartialFriendOwnerObject
{
	GENERATED_BODY()

private:
	int32 DerivedPrivateValue = 89;
};

// Owner of FReplicatedPartial and FExtraReplicatedPartial, which declare their net fields after its own
UCLASS(Partial)
class UPartialReplicationOwnerObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY(Replicated)
	int32 OwnerReplicatedValue = 1;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override
	{
		Super::GetLifetimeReplicatedProps(OutLifetimeProps);
		OutLifetimeProps.Add(FLifetimeProperty((int32)ENetFields_Private::OwnerReplicatedValue));
	}
};

// Its net fields start after the ones of the partials of its base class
UCLASS()
class UDerivedPartialReplicationOwnerObject : public UPartialReplicationOwnerObject
{
	GENERATED_BODY()
public:
	UPROPERTY(Replicated)
	int32 DerivedReplicatedValue = 9;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override
	{
		Super::GetLifetimeReplicatedProps(OutLifetimeProps);
		OutLifetimeProps.Add(FLifetimeProperty((int32)ENetFields_Private::DerivedReplicatedValue));
	}
};

// Owner of FFunctionKindsPartial, which covers less common UFUNCTION kinds, property flags and delegate bindings
UCLASS(Partial, Config = Game)
class UPartialFunctionKindsObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 OwnerValue = 1;

	// Native virtuals stay on the owner and forward to the partial, defined in UPartialTestOutlinedFunctions.cpp
	virtual void PostInitProperties() override;
};

// Owner of FFunctionOnlyPartial only, so the class has partials that need no memory
UCLASS(Partial)
class UFunctionOnlyPartialObject : public UObject
{
	GENERATED_BODY()
};

// Has no partials of its own, but must still construct, find the functions of and destroy the partial of its base class
UCLASS()
class UDerivedFunctionOnlyPartialObject : public UFunctionOnlyPartialObject
{
	GENERATED_BODY()
};

// Default subobject that the owners create in their constructors and store in their partials
UCLASS()
class UPartialDefaultSubobject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 SubobjectValue = 5;
};

// Owner of FConstructedPartial, whose constructor runs after the partial's and reads and writes it like a member.
// Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class UConstructedPartialObject : public UObject
{
	GENERATED_BODY()
public:
	UConstructedPartialObject();

	int32 OwnerCtorValue = 1;
	int32 SeenPartialNativeValue = 0;

	// Created like FConstructedPartial::Subobject, so tests can check that the partial's reference is treated like the owner's
	UPROPERTY()
	TObjectPtr<UPartialDefaultSubobject> OwnerSubobject;
};

// The lifecycle steps of the owners and partials below in the order they ran
inline TArray<FString>& GetPartialLifecycleEvents()
{
	static TArray<FString> Events;
	return Events;
}

// Owner of FLifecyclePartial. Its constructor sets up the partial, which is constructed before it. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class ULifecyclePartialObject : public UObject
{
	GENERATED_BODY()
public:
	ULifecyclePartialObject();

	virtual void PostInitProperties() override
	{
		Super::PostInitProperties();
		GetPartialLifecycleEvents().Add(TEXT("Owner.PostInitProperties"));
	}

	virtual void PostLoad() override
	{
		Super::PostLoad();
		GetPartialLifecycleEvents().Add(TEXT("Owner.PostLoad"));
	}

	virtual void BeginDestroy() override
	{
		GetPartialLifecycleEvents().Add(TEXT("Owner.BeginDestroy"));
		Super::BeginDestroy();
	}

	int32 OwnerCtorValue = 1;
};

// Overrides FLifecyclePartial with FLifecycleOverridingPartial and adds FDerivedLifecyclePartial. Its constructor overrides
// what the base class constructor wrote to the partial, like it would for an inherited member. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class UDerivedLifecyclePartialObject : public ULifecyclePartialObject
{
	GENERATED_BODY()
public:
	UDerivedLifecyclePartialObject();
};

// Const owner of FConstOwnerPartial. Its members mirror the ones of the partial, so the tests can check both get the same flags
UCLASS(Partial, Const)
class UConstPartialOwnerObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY(BlueprintReadWrite, Category = "PartialTest")
	int32 OwnerValue = 1;

	UFUNCTION(BlueprintCallable, Category = "PartialTest")
	void SetOwnerValue(int32 NewValue)
	{
		OwnerValue = NewValue;
	}
};

// Inherits the Const flag from its base class
UCLASS(Partial)
class UDerivedConstPartialOwnerObject : public UConstPartialOwnerObject
{
	GENERATED_BODY()
};

UCLASS()
class UInstancedPartialSubobject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 Value = 0;
};

// Has no instanced references of its own, only its partial has
UCLASS(Partial)
class UInstancedPartialOwnerObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	int32 OwnerValue = 1;
};

// Has neither instanced references nor partials of its own
UCLASS()
class UDerivedInstancedPartialOwnerObject : public UInstancedPartialOwnerObject
{
	GENERATED_BODY()
};

// Forwards Serialize, PreSave, GetAssetRegistryTags and IsReadyForFinishDestroy to its partials FForwardingPartialA and FForwardingPartialB
// through UE::CoreUObject::Partials, with the partials' data between its own. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class UForwardingPartialObject : public UObject
{
	GENERATED_BODY()
public:
	virtual void Serialize(FArchive& Ar) override;
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	virtual bool IsReadyForFinishDestroy() override;

	int32 OwnerHead = 1;
	int32 OwnerTail = 2;

	// Number of bytes the partials serialized in the last Serialize
	int64 PartialBytes = -1;
};

// Overrides FForwardingPartialA with FForwardingOverridingPartial and forwards Serialize to its own partial FDerivedForwardingPartial
// after the base class did. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class UDerivedForwardingPartialObject : public UForwardingPartialObject
{
	GENERATED_BODY()
public:
	virtual void Serialize(FArchive& Ar) override;
};

// Default subobject that partials create in CreateDefaultSubobjects. Its PostInitProperties records what the constructors of its owner,
// a USubobjectHookObject, left behind. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS()
class UPartialHookSubobject : public UObject
{
	GENERATED_BODY()
public:
	virtual void PostInitProperties() override;

	UPROPERTY()
	int32 SubobjectValue = 5;

	// The owner's OwnerCtorValue when this subobject ran PostInitProperties
	int32 SeenOwnerCtorValue = 0;
};

// Picked with SetDefaultSubobjectClass in place of the class the partial asks for
UCLASS()
class UPartialHookSubobjectSubclass : public UPartialHookSubobject
{
	GENERATED_BODY()
};

// Owner of FSubobjectHookPartial, which creates its default subobject once the owner's constructors have run. Its constructor creates a
// default subobject of its own and writes a value the partial's subobject reads. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class USubobjectHookObject : public UObject
{
	GENERATED_BODY()
public:
	USubobjectHookObject(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	int32 OwnerCtorValue = 1;
	bool bPartialSubobjectInConstructor = false;

	UPROPERTY()
	TObjectPtr<UPartialDefaultSubobject> OwnerSubobject;
};

// Overrides FSubobjectHookPartial with FSubobjectHookOverridingPartial, adds FDerivedSubobjectHookPartial and overrides what the base class
// constructor wrote. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS(Partial)
class UDerivedSubobjectHookObject : public USubobjectHookObject
{
	GENERATED_BODY()
public:
	UDerivedSubobjectHookObject(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

// Tells FSubobjectHookPartial not to create its optional subobject. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS()
class UNoSubobjectHookObject : public USubobjectHookObject
{
	GENERATED_BODY()
public:
	UNoSubobjectHookObject(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

// Makes FSubobjectHookPartial create UPartialHookSubobjectSubclass. Defined in UPartialTestOutlinedFunctions.cpp
UCLASS()
class USubclassSubobjectHookObject : public USubobjectHookObject
{
	GENERATED_BODY()
public:
	USubclassSubobjectHookObject(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};
