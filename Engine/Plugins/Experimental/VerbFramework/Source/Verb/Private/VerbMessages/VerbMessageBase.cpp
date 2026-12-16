// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbMessages/VerbMessageBase.h"

TInstancedStruct<FVerbMessageBase> FVerbMessageBase::ResolveVerbMessage() const
{
	return TInstancedStruct<FVerbMessageBase>(nullptr);
}

UObject* FVerbMessageBase::ResolveEventObject() const
{
	return nullptr;
}