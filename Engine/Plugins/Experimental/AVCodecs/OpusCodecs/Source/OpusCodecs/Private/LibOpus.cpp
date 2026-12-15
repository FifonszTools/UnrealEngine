// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LibOpus.h"

REGISTER_TYPEID(FLibOpus);

bool FLibOpus::IsValid() const
{
	return true;
}

FString FLibOpus::GetName() const
{
	return TEXT("libopus");
}
