// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NetSerializer.h"
#include "UObject/ObjectMacros.h"
#include "StringNetSerializers.generated.h"

USTRUCT()
struct FNameNetSerializerConfig : public FNetSerializerConfig
{
	GENERATED_BODY()
};

USTRUCT()
struct FNameAsNetTokenNetSerializerConfig : public FNetSerializerConfig
{
	GENERATED_BODY()
};

USTRUCT()
struct FStringNetSerializerConfig : public FNetSerializerConfig
{
	GENERATED_BODY()
};

USTRUCT()
struct FUtf8StringNetSerializerConfig : public FNetSerializerConfig
{
	GENERATED_BODY()
};

USTRUCT()
struct FAnsiStringNetSerializerConfig : public FNetSerializerConfig
{
	GENERATED_BODY()
};

namespace UE::Net
{

UE_NET_DECLARE_SERIALIZER(FNameNetSerializer, IRISCORE_API)
UE_NET_DECLARE_SERIALIZER(FNameAsNetTokenNetSerializer, IRISCORE_API)
UE_NET_DECLARE_SERIALIZER(FStringNetSerializer, IRISCORE_API)
// FUtf8String and FAnsiString bytes arrive unchanged, with no text conversion or validation.
UE_NET_DECLARE_SERIALIZER(FUtf8StringNetSerializer, IRISCORE_API)
UE_NET_DECLARE_SERIALIZER(FAnsiStringNetSerializer, IRISCORE_API)

constexpr SIZE_T GetNameNetSerializerSafeQuantizedSize() { return 24; }
}

