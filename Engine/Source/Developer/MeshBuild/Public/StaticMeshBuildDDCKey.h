// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API MESHBUILD_API

class FArchive;
struct FMeshReductionSettings;

namespace UE::MeshBuild
{

// Writes the reduction settings into the static mesh derived data key. The bytes are part of the key: a change to them
// changes every static mesh key, so the order and types here are fixed.
UE_API void SerializeReductionSettingsForDDC(FArchive& Ar, FMeshReductionSettings& ReductionSettings);

} // namespace UE::MeshBuild

#undef UE_API
