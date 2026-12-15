// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WMF.h"

REGISTER_TYPEID(FWMF);

bool FWMF::IsValid() const
{
	return true;
}

FString FWMF::GetName() const
{
	return TEXT("WMF");
}
