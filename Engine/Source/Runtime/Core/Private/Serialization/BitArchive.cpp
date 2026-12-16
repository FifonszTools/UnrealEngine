// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Serialization/BitArchive.h"
#include "HAL/IConsoleManager.h"
#include "Serialization/BitWriter.h"

// Globals

static int32 GMaxNetStringSize = 16 * 1024 * 1024;
static FAutoConsoleVariableRef CVarMaxNetStringSize(TEXT("net.MaxNetStringSize"), GMaxNetStringSize, TEXT("Maximum allowed size for strings sent/received by the netcode (in bytes)."));

FBitArchive::FBitArchive()
{
	ArMaxSerializeSize = GetMaxNetStringSize();
}

int32 FBitArchive::GetMaxNetStringSize()
{
	return GMaxNetStringSize;
}
