// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AVUtility.h"
#include "Containers/UnrealString.h"

/**
 * libopus. It links statically, so there is nothing to load.
 */
class FLibOpus : public FAPI
{
public:
	FLibOpus() = default;

	OPUSCODECS_API virtual bool IsValid() const override;
	OPUSCODECS_API virtual FString GetName() const override;
};

DECLARE_TYPEID(FLibOpus, OPUSCODECS_API);
