// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AVUtility.h"
#include "Containers/UnrealString.h"

/**
 * Windows Media Foundation. The OS provides it, so there is nothing to load.
 */
class FWMF : public FAPI
{
public:
	FWMF() = default;

	WMFCODECS_API virtual bool IsValid() const override;
	WMFCODECS_API virtual FString GetName() const override;
};

DECLARE_TYPEID(FWMF, WMFCODECS_API);
