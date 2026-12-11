// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Object.h"

#include "ChaosVDTracedStructTestTypes.generated.h"

// Structs used by the CVD traced struct tests only.

UENUM()
enum class EChaosVDTracedStructTestEnum : uint8
{
	First,
	Second,
	Third,
};

UENUM()
enum class EChaosVDTracedStructTestCountedEnum : uint8
{
	A,
	B,
	MAX,
};

UENUM(Flags)
enum class EChaosVDTracedStructTestFlags : uint8
{
	None = 0,
	A = 1 << 0,
	B = 1 << 1,
};
ENUM_CLASS_FLAGS(EChaosVDTracedStructTestFlags);

/** An enum with entries named like a count that are values. */
UENUM()
enum class EChaosVDTracedStructTestNamedMax : uint8
{
	Min,
	Max,
	X_MAX,
};

USTRUCT()
struct FChaosVDTracedStructTestNamedMax
{
	GENERATED_BODY()

	UPROPERTY()
	EChaosVDTracedStructTestNamedMax Mode = EChaosVDTracedStructTestNamedMax::Min;
};

/** Enum fields, which a recording can fill with any number. */
USTRUCT()
struct FChaosVDTracedStructTestEnums
{
	GENERATED_BODY()

	UPROPERTY()
	EChaosVDTracedStructTestEnum Enum = EChaosVDTracedStructTestEnum::First;

	UPROPERTY()
	EChaosVDTracedStructTestCountedEnum Counted = EChaosVDTracedStructTestCountedEnum::A;

	UPROPERTY()
	EChaosVDTracedStructTestFlags Flags = EChaosVDTracedStructTestFlags::None;

	UPROPERTY()
	TArray<EChaosVDTracedStructTestEnum> Enums;
};

/** FChaosVDTracedStructTestEnums with plain numbers, so a recording of it holds any value for the enums. */
USTRUCT()
struct FChaosVDTracedStructTestEnumsAsNumbers
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 Enum = 0;

	UPROPERTY()
	uint8 Counted = 0;

	UPROPERTY()
	uint8 Flags = 0;

	UPROPERTY()
	TArray<uint8> Enums;
};

USTRUCT()
struct FChaosVDTracedStructTestInner
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Count = 0;

	UPROPERTY()
	float Weight = 0.0f;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;

	UPROPERTY()
	FString Label;
};

/** Never passed to a typed AddEntry, so CVD must not create it from a recording. */
USTRUCT()
struct FChaosVDTracedStructTestUnregistered
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;
};

USTRUCT()
struct FChaosVDTracedStructTestAllKinds
{
	GENERATED_BODY()

	FChaosVDTracedStructTestAllKinds()
		: bBitA(false)
		, bBitB(false)
	{
	}

	UPROPERTY()
	int8 SmallInt = 0;

	UPROPERTY()
	uint16 UnsignedShort = 0;

	UPROPERTY()
	int64 BigInt = 0;

	UPROPERTY()
	double Precise = 0.0;

	UPROPERTY()
	bool bNativeBool = false;

	UPROPERTY()
	uint8 bBitA : 1;

	UPROPERTY()
	uint8 bBitB : 1;

	UPROPERTY()
	EChaosVDTracedStructTestEnum Enum = EChaosVDTracedStructTestEnum::First;

	UPROPERTY()
	FName Name;

	UPROPERTY()
	FString String;

	UPROPERTY()
	FChaosVDTracedStructTestInner Inner;

	UPROPERTY()
	int32 Fixed[3] = { 0, 0, 0 };

	UPROPERTY()
	TArray<int32> Ints;

	UPROPERTY()
	TArray<FVector> Vectors;

	UPROPERTY()
	TArray<FChaosVDTracedStructTestInner> Inners;

	UPROPERTY()
	TArray<FString> Strings;

	UPROPERTY(meta = (BaseStruct = "/Script/ChaosVD.ChaosVDTracedStructTestInner"))
	FInstancedStruct Instanced;

	/** Holds an FChaosVDTracedStructTestUnregistered in the tests, which the reader skips. */
	UPROPERTY()
	FInstancedStruct InstancedUnregistered;

	UPROPERTY()
	TObjectPtr<UObject> Object;

	UPROPERTY()
	TMap<int32, int32> Map;

	UPROPERTY()
	TMap<FName, FChaosVDTracedStructTestInner> InnerMap;

	UPROPERTY()
	TSet<FName> NameSet;

	UPROPERTY()
	TOptional<FVector> OptionalVector;

	UPROPERTY()
	TOptional<int32> UnsetOptional;
};

/** Large in memory, but an unset optional of it takes one byte in a recording. */
USTRUCT()
struct FChaosVDTracedStructTestLarge
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 Bytes[1024] = {};
};

USTRUCT()
struct FChaosVDTracedStructTestLargeOptionals
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<TOptional<FChaosVDTracedStructTestLarge>> Values;
};

USTRUCT()
struct FChaosVDTracedStructTestArrayOnly
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<int32> Ints;
};

USTRUCT()
struct FChaosVDTracedStructTestStringOnly
{
	GENERATED_BODY()

	UPROPERTY()
	FString String;
};

/** Contains itself through an instanced struct, to nest as deep as a test wants. */
USTRUCT()
struct FChaosVDTracedStructTestNested
{
	GENERATED_BODY()

	UPROPERTY(meta = (BaseStruct = "/Script/ChaosVD.ChaosVDTracedStructTestNested"))
	FInstancedStruct Next;

	UPROPERTY()
	int32 Depth = 0;
};

/** A struct as a recording wrote it, before it became FChaosVDTracedStructTestNew. */
USTRUCT()
struct FChaosVDTracedStructTestOld
{
	GENERATED_BODY()

	UPROPERTY()
	float Speed = 0.0f;

	UPROPERTY()
	int32 Count = 0;

	UPROPERTY()
	FString Label;

	UPROPERTY()
	FName Removed;

	UPROPERTY()
	TArray<int16> Values;

	UPROPERTY()
	FChaosVDTracedStructTestInner Inner;

	UPROPERTY()
	bool bFlag = false;

	UPROPERTY()
	EChaosVDTracedStructTestEnum Enum = EChaosVDTracedStructTestEnum::First;

	UPROPERTY()
	FVector Direction = FVector::ZeroVector;

	UPROPERTY()
	TMap<FName, int32> Scores;

	UPROPERTY()
	TSet<int32> Ids;

	UPROPERTY()
	TOptional<float> Limit;
};

/** FChaosVDTracedStructTestOld after it changed: fields moved, added, removed, and some of a bigger type. */
USTRUCT()
struct FChaosVDTracedStructTestNew
{
	GENERATED_BODY()

	UPROPERTY()
	FChaosVDTracedStructTestInner Inner;

	UPROPERTY()
	double Speed = 0.0;

	UPROPERTY()
	int64 Count = 0;

	UPROPERTY()
	FString Label;

	UPROPERTY()
	int32 Added = 7;

	UPROPERTY()
	TArray<int32> Values;

	UPROPERTY()
	bool bFlag = false;

	UPROPERTY()
	EChaosVDTracedStructTestEnum Enum = EChaosVDTracedStructTestEnum::First;

	UPROPERTY()
	TMap<FName, int64> Scores;

	UPROPERTY()
	TSet<int64> Ids;

	UPROPERTY()
	TOptional<double> Limit;
};

/** A nested struct holding a reference. */
USTRUCT()
struct FChaosVDTracedStructTestNestedReference
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Count = 0;

	UPROPERTY()
	TObjectPtr<UObject> Object;
};

/** Object references, which recordings hold by name. */
USTRUCT()
struct FChaosVDTracedStructTestReferences
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	UPROPERTY()
	TObjectPtr<UObject> Object;

	UPROPERTY()
	TWeakObjectPtr<UObject> Weak;

	UPROPERTY()
	TObjectPtr<UObject> Null;

	UPROPERTY()
	TArray<TObjectPtr<UObject>> Objects;

	UPROPERTY()
	TMap<FName, TObjectPtr<UObject>> ByName;

	UPROPERTY()
	TSet<TObjectPtr<UObject>> Set;

	UPROPERTY()
	FChaosVDTracedStructTestInner Inner;

	UPROPERTY()
	FChaosVDTracedStructTestNestedReference Nested;
};

/** A nested struct of FChaosVDExtraDataTestRecord. */
USTRUCT()
struct FChaosVDExtraDataTestRecordPart
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Count = 0;

	UPROPERTY()
	FString Label;
};

/**
 * What the frozen payload of the ExtraData backwards compatibility test holds. Its fields can change: the frozen payload
 * is read into it by name, as an older recording is.
 */
USTRUCT()
struct FChaosVDExtraDataTestRecord
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Count = 0;

	UPROPERTY()
	double Speed = 0.0;

	UPROPERTY()
	bool bActive = false;

	UPROPERTY()
	EChaosVDTracedStructTestEnum Mode = EChaosVDTracedStructTestEnum::First;

	UPROPERTY()
	FName Tag;

	UPROPERTY()
	FString Label;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;

	UPROPERTY()
	FChaosVDExtraDataTestRecordPart Part;

	UPROPERTY()
	TArray<int32> Ids;

	UPROPERTY()
	TMap<FName, float> Weights;

	UPROPERTY()
	TOptional<float> Limit;
};

/** A nested struct of FChaosVDExtraDataTestLicenseeRecord, under another path in the recording. */
USTRUCT()
struct FChaosVDExtraDataTestLicenseePart
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Level = 0;

	UPROPERTY()
	FString Note;
};

UENUM()
enum class EChaosVDExtraDataTestLicenseeMode : uint8
{
	Idle,
	Walking,
	Flying,
};

/** Stands in for a licensee's struct: the test records it under paths this editor doesn't have. */
USTRUCT()
struct FChaosVDExtraDataTestLicenseeRecord
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Health = 0;

	UPROPERTY()
	EChaosVDExtraDataTestLicenseeMode Mode = EChaosVDExtraDataTestLicenseeMode::Idle;

	UPROPERTY()
	FName Team;

	UPROPERTY()
	FVector Velocity = FVector::ZeroVector;

	UPROPERTY()
	FChaosVDExtraDataTestLicenseePart Part;

	UPROPERTY()
	TArray<FChaosVDExtraDataTestLicenseePart> Parts;

	UPROPERTY()
	TMap<FName, int32> Scores;
};

/** Has a native serializer, which a recording must never get CVD to run. */
USTRUCT()
struct FChaosVDExtraDataTestCustomSerializer
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	static inline bool bSerializerRan = false;

	bool Serialize(FArchive& Ar)
	{
		bSerializerRan = true;
		Ar << Value;
		return true;
	}
};

template<>
struct TStructOpsTypeTraits<FChaosVDExtraDataTestCustomSerializer> : public TStructOpsTypeTraitsBase2<FChaosVDExtraDataTestCustomSerializer>
{
	enum
	{
		WithSerializer = true,
	};
};
