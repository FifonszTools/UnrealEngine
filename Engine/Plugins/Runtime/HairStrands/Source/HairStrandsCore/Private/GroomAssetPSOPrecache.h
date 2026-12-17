// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PSOPrecache.h"

namespace UE::Groom::Private
{
	/** The params a groom asset precaches its PSOs with when it loads. Default params, but marked movable, since grooms draw through movable components. */
	inline FPSOPrecacheParams MakeAssetPSOPrecacheParams()
	{
		FPSOPrecacheParams Params;
		Params.SetMovable(IsMovableForPSOPrecache(EComponentMobility::Movable));
		return Params;
	}
}
