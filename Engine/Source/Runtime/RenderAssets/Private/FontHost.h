// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/IFontHost.h"

namespace UE::RenderAssets
{

/** The font host of the process: the one set with SetFontHost(), or the default host. */
IFontHost& GetFontHost();

} // namespace UE::RenderAssets
