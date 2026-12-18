// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Serialization/Archive.h"
#include "UObject/CoreNet.h"
#include "UObject/ObjectPtr.h"

#include "NetPhysUnitLegTypes.generated.h"

/** Reflected types of the legacy serialization unit cases: data with and without a native NetSerialize, and a package map for one object. */
namespace UE::NetPhysics::Tests::Private
{
	/** One float: in full without a delta source, else one "same as the source" bit and the float only when it differs. */
	inline void SerializeUnitLegValue(FArchive& Ar, float& Value, const float* SourceValue)
	{
		if (SourceValue == nullptr)
		{
			Ar << Value;
			return;
		}
		bool bSameAsSource = Ar.IsSaving() && Value == *SourceValue;
		Ar.SerializeBits(&bSameAsSource, 1);
		if (bSameAsSource)
		{
			Value = *SourceValue;
		}
		else
		{
			Ar << Value;
		}
	}
}

USTRUCT()
struct FNetPhysUnitLegInput : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
	{
		SerializeFrames(Ar);
		const FNetPhysUnitLegInput* Source = static_cast<const FNetPhysUnitLegInput*>(DeltaSourceData);
		UE::NetPhysics::Tests::Private::SerializeUnitLegValue(Ar, Value, Source ? &Source->Value : nullptr);
		bOutSuccess = true;
		return true;
	}
};

template<>
struct TStructOpsTypeTraits<FNetPhysUnitLegInput> : public TStructOpsTypeTraitsBase2<FNetPhysUnitLegInput>
{
	enum
	{
		WithNetSerializer = true,
	};
};

USTRUCT()
struct FNetPhysUnitLegState : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
	{
		SerializeFrames(Ar);
		const FNetPhysUnitLegState* Source = static_cast<const FNetPhysUnitLegState*>(DeltaSourceData);
		UE::NetPhysics::Tests::Private::SerializeUnitLegValue(Ar, Value, Source ? &Source->Value : nullptr);
		bOutSuccess = true;
		return true;
	}
};

template<>
struct TStructOpsTypeTraits<FNetPhysUnitLegState> : public TStructOpsTypeTraitsBase2<FNetPhysUnitLegState>
{
	enum
	{
		WithNetSerializer = true,
	};
};

/** Legacy data that declares no native NetSerialize. */
USTRUCT()
struct FNetPhysUnitLegPlain : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;
};

struct FNetPhysUnitLegTraits
{
	using InputsType = FNetPhysUnitLegInput;
	using StatesType = FNetPhysUnitLegState;
};

/** Stands in for a connection's package map: an object reference travels as one bit, and a set bit resolves to Object on the reading end. */
UCLASS(Transient)
class UNetPhysUnitLegPackageMap : public UPackageMap
{
	GENERATED_BODY()

public:
	virtual bool SerializeObject(FArchive& Ar, UClass* InClass, UObject*& Obj, FNetworkGUID* OutNetGUID = nullptr) override
	{
		bool bHasObject = Ar.IsSaving() && Obj != nullptr;
		Ar.SerializeBits(&bHasObject, 1);
		if (Ar.IsLoading())
		{
			Obj = bHasObject ? Object.Get() : nullptr;
		}
		return true;
	}

	UPROPERTY(Transient)
	TObjectPtr<UObject> Object;
};
