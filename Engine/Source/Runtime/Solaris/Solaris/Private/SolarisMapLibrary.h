// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Object.h"

#include "SolarisWeakMapLibrary.h"

#include "SolarisMapLibrary.generated.h"

UCLASS()
class USolarisMapLibrary : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(CustomThunk) static int64 Length(const TMap<FGenericKeyType,FGenericValueType>& Map);
	UFUNCTION(CustomThunk) static void InitMap(TMap<FGenericKeyType,FGenericValueType>& Map);
	UFUNCTION(CustomThunk) static TMap<FGenericKeyType,FGenericValueType> Concat(const TMap<FGenericKeyType,FGenericValueType>& LHS, const TMap<FGenericKeyType,FGenericValueType>& RHS);
	UFUNCTION(CustomThunk) static int64 GetNextValidIndex(const TMap<FGenericKeyType,FGenericValueType>& Map, int64 InitialIndex);
	UFUNCTION(CustomThunk) static FGenericKeyType GetKeyByIndex(const TMap<FGenericKeyType,FGenericValueType>& Map, int64 Index);
	UFUNCTION(CustomThunk) static FGenericValueType GetValueByIndex(const TMap<FGenericKeyType,FGenericValueType>& Map, int64 Index);
	UFUNCTION(CustomThunk) static void Add(const TMap<FGenericKeyType, FGenericValueType>& Map, const FGenericKeyType& Key, const FGenericValueType& Value);
	UFUNCTION(CustomThunk) static void Move(TMap<FGenericKeyType, FGenericValueType>& Dest, const TMap<FGenericKeyType, FGenericValueType>& Src);
	UFUNCTION(CustomThunk) static void Remove(const TMap<FGenericKeyType, FGenericValueType>& Map, const FGenericKeyType& Key);

	DECLARE_FUNCTION(execLength);
	DECLARE_FUNCTION(execInitMap);
	DECLARE_FUNCTION(execConcat);
	DECLARE_FUNCTION(execGetNextValidIndex);
	DECLARE_FUNCTION(execGetKeyByIndex);
	DECLARE_FUNCTION(execGetValueByIndex);
	DECLARE_FUNCTION(execAdd);
	DECLARE_FUNCTION(execMove);
	DECLARE_FUNCTION(execRemove);
};
