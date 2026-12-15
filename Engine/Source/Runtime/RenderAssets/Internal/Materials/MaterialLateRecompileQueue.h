// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "UObject/WeakObjectPtr.h"

#define UE_API RENDERASSETS_API

class FMaterial;

/**
 * Materials whose shader map predates a shader type registered late (after the map was built).
 * A complete shader map never compiles missing shaders on demand, so such a material is recompiled instead:
 * the shader map code queues it here, and Engine drains the queue once per frame to recompile it.
 */

/** Queues a material whose shader map predates a late type it is asked for; at most once per material per batch. Any thread. */
UE_API void QueueLateShaderMaterialRecompile(const FMaterial* Material);

/** Starts a new batch: materials may be queued once more. Call when late types arrive. */
UE_API void ResetLateShaderMaterialRecompiles();

/** Takes the queued materials, leaving the queue empty. Any thread. */
UE_API TArray<FWeakObjectPtr> TakeLateShaderMaterialRecompiles();

#undef UE_API

#endif // WITH_EDITOR
