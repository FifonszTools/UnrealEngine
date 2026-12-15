// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/IConsoleManager.h"

#define UE_API RENDERASSETS_API

namespace UE::StaticMesh::Private
{

/**
 * r.StaticMesh.KeepMobileMinLODSettingOnDesktop: whether desktop cooked render data stores the mobile MinLOD. A cooked
 * desktop build reads it when it loads the render data, and the static mesh derived data key records it.
 */
extern UE_API TAutoConsoleVariable<int32> CVarStaticMeshKeepMobileMinLODSettingOnDesktop;

} // namespace UE::StaticMesh::Private

#undef UE_API
