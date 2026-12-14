// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace UE::Engine::Private
{
/** [Kismet] bEnableInheritableComponents from the engine ini, cached for the process; provides the read to the package being cooked. */
bool IsInheritableComponentsEnabled();
}
