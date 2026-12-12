// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/IToonProfileHost.h"

namespace UE::RenderAssets
{

/** The toon profile host of the process: the one set with SetToonProfileHost(), or the default host. */
IToonProfileHost& GetToonProfileHost();

} // namespace UE::RenderAssets
