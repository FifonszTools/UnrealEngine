// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseTestScriptCmd.mutable_array_struct.gen.h"
#include "VerseTestScriptCmd.mutable_struct.gen.h"
#include "VerseTestScriptCmd.mutable_wrapper_struct.gen.h"
#include "VerseTestScriptCmd.native_deeply_mutable.gen.h"
#include "VerseTestScriptCmd.native_persistable_fields.gen.h"
#include "VerseTestScriptCmd.mutable_map_struct.gen.h"
#include "VerseTestScriptCmd.native_map_override.gen.h"

#include "Persistence.h"

namespace verse {
struct mutable_struct
{
    MUTABLE_STRUCT_BODY()
    int64 X = 0;
    // Deliberately absent from the Verse declaration: copying only reflected fields loses this owned storage.
    TArray<int64> UnreflectedValues;
};

struct mutable_wrapper_struct
{
    MUTABLE_WRAPPER_STRUCT_BODY()
    mutable_struct Struct;
};

struct mutable_array_struct
{
    MUTABLE_ARRAY_STRUCT_BODY()
    TArray<int64> Values;
};

struct native_persistable_fields
{
    NATIVE_PERSISTABLE_FIELDS_BODY()
    bool Logic = false;
    int64 Integer = 0;
    double Float = 0.0;
    verse::char8 Char = 'a';
    verse::char32 Char32 = 'A';
    verse::string String;
    TOptional<int64> Option;
    verse::tuple<int64, double> Tuple;
    verse::tuple<verse::char8, verse::char8> CharPair;
    Enative_persistable_enum1 Enum = Enative_persistable_enum1::A;
    TArray<int64> Array;
    TMap<verse::string, int64> Map;
    mutable_struct Struct;
    TArray<mutable_struct> StructArray;
};

class native_deeply_mutable : public UObject
{
    NATIVE_DEEPLY_MUTABLE_BODY()
public:
    TPtr<TArray<int64>> Array;
    TPtr<verse::string> String;
    TPtr<TMap<int64, int64>> Map;
    TPtr<mutable_struct> Struct;

    TPtr<TArray<TArray<int64>>> ArrayArray;
    TPtr<TMap<int64, TArray<int64>>> MapArray;
    TPtr<TMap<int64, TMap<int64, int64>>> MapMap;
    TPtr<TMap<int64, TMap<int64, TMap<int64, int64>>>> MapMapMap;
    TPtr<TMap<TOptional<int64>, int64>> OptionMap;
    TPtr<mutable_wrapper_struct> StructStruct;

    void MakeStructWithUnreflectedValue(int64 Value, mutable_struct& Result);
    int64 GetUnreflectedValue(const mutable_struct& Value);

    void RemoveArrayElement(int64 Index);
    void RemoveStringChar(int64 Index);
    void RemoveMapKey(int64 Key);
    void RemoveArrayArrayElement(int64 Index);
    void RemoveMapArrayKey(int64 Key);

    void ReserveArray(int64 Capacity);
    void AppendArrayElement(int64 Value, bool Reallocate);
};

struct mutable_map_struct
{
    MUTABLE_MAP_STRUCT_BODY()
    TMap<int64, TMap<int64, int64>> MapMap;
};

class native_map_override : public UObject
{
    NATIVE_MAP_OVERRIDE_BODY()
public:
    TPtr<TMap<int64, int64>> Map;
    TPtr<TMap<int64, TMap<int64, int64>>> MapMap;
    TPtr<mutable_map_struct> Struct;
};
}
