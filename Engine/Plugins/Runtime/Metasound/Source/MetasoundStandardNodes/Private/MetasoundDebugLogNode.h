// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"

#if WITH_EDITORONLY_DATA
namespace Metasound
{
	/** Registers the cook transform that removes Print Log nodes from cooked MetaSounds, except nodes set to Include in Cook. */
	void RegisterPrintLogCookTransforms();

	void UnregisterPrintLogCookTransforms();
}
#endif // WITH_EDITORONLY_DATA
