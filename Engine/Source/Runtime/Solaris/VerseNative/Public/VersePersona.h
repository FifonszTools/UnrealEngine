// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Containers/Array.h"
#include "VerseString.h"
#include "VerseType.h"
#include "VerseValue.h"

class FJsonValue;
class UStruct;

namespace verse::Persona
{
using FCustomFromJson = TFunctionRef<UObject* (const FJsonValue&, const UClass&)>;

// Override how a Verse struct/class is represented in the generated JSON Schema.
// Return a JSON Schema fragment (expected to be an object value) to use in place of
// the default schema for `Struct`, or nullptr to fall back to default generation.
using FCustomToJson = TFunctionRef<TSharedPtr<FJsonObject>(const UStruct& Struct)>;

// What happens to a struct field that is missing or fails to parse. Classes, the structs inside them and map keys are not affected
enum class EFieldFallback : uint8
{
	None,
	// The field gets the default Verse declares for it, or the valid value closest to empty when it has none
	DefaultValue,
};

VERSENATIVE_API TOptional<string> ToJson(type);
VERSENATIVE_API TOptional<string> ToJson(TArray<type> const&);
VERSENATIVE_API TOptional<string> ToJson(FCustomToJson, type);
VERSENATIVE_API TOptional<string> ToJson(FCustomToJson, const TArray<type>&);

// Whether FromJson with EFieldFallback::DefaultValue gives a field directly inside a value of this type its default when
// the field is missing, null or fails to parse. When it doesn't, a null or unparseable field fails the whole value.
VERSENATIVE_API bool FallsBackPerField(type Type);

VERSENATIVE_API TOptional<FVerseValue> FromJson(const string&, type);
VERSENATIVE_API TOptional<TArray<TOptional<FVerseValue>>> FromJson(const string&, const TArray<type>&);
VERSENATIVE_API TOptional<FVerseValue> FromJson(FCustomFromJson, const string&, type, EFieldFallback FieldFallback = EFieldFallback::None);
VERSENATIVE_API TOptional<TArray<TOptional<FVerseValue>>> FromJson(FCustomFromJson, const string&, const TArray<type>&, EFieldFallback FieldFallback = EFieldFallback::None);

VERSENATIVE_API TOptional<FVerseValue> Cast(FVerseValue const&, verse::type t);
}
