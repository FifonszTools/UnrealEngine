// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestChecks.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Hash/CityHash.h"

namespace UE::NetPhysics::Tests
{

void FNetPhysRecorderHash::Add(int32 InValue)
{
	AddBytes(&InValue, sizeof(InValue));
}

void FNetPhysRecorderHash::Add(double InValue)
{
	AddBytes(&InValue, sizeof(InValue));
}

void FNetPhysRecorderHash::Add(FStringView InValue)
{
	AddBytes(InValue.GetData(), InValue.Len() * sizeof(TCHAR));
}

void FNetPhysRecorderHash::AddBytes(const void* Data, int32 NumBytes)
{
	Value = CityHash64WithSeed(static_cast<const char*>(Data), static_cast<uint32>(NumBytes), Value);
	++NumRows;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
