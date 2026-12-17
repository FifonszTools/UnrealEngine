// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "SolarisWeakMapLibrary.generated.h"

// These types are used as stand-ins for unknown key and value types in the below CustomThunk
// signatures. The signatures of these generic CustomThunk functions aren't used in the compiled
// code, and are only written here for the benefit of the reader.
USTRUCT()
struct FGenericKeyType
{
	GENERATED_BODY()
	// Need to declare GetTypeHash for this to be used as a key type.
	friend SIZE_T GetTypeHash(const FGenericKeyType) { return 0; }
};

USTRUCT()
struct FGenericValueType
{
	GENERATED_BODY()
};

UCLASS()
class USolarisWeakMapLibrary : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CUstomThunk) static void Type(UClass* KeyType, UClass* ValueType);
	UFUNCTION(CustomThunk) static /*TOptional<FGenericValueType>*/void Call(const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void RefCall(const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void CompletelyAssignedRefCall(const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*TOptional<FGenericValueType>*/void PersistentVarCall(const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void PersistentVarRefCall(const FString& Path, const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*FReferenceProperty*/ void CompletelyAssignedPersistentVarRefCall(const FString& Path, const TMap<FGenericKeyType, FGenericValueType>& Map, FGenericKeyType Key);
	UFUNCTION(CustomThunk) static /*FGenericValueType*/ void FitsInPlayerMap(FGenericValueType Value);

	DECLARE_FUNCTION(execType);
	DECLARE_FUNCTION(execCall);
	DECLARE_FUNCTION(execRefCall);
	DECLARE_FUNCTION(execCompletelyAssignedRefCall);
	DECLARE_FUNCTION(execPersistentVarCall);
	DECLARE_FUNCTION(execPersistentVarRefCall);
	DECLARE_FUNCTION(execCompletelyAssignedPersistentVarRefCall);
	DECLARE_FUNCTION(execFitsInPlayerMap);
};
