// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Materials/MaterialSharedInternal.h"

#if WITH_EDITOR
#include "Containers/Array.h"
#include "MaterialQualityLevel.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineTypes.h"
#include "Engine/TextureDefines.h"
#include "MaterialShared.h"
#include "Materials/MaterialShaderMapBuild.h"
#include "Materials/Translation/MaterialTranslatorUtils.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "SceneTypes.h"
#include "ShaderParameterMetadata.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"

class UMaterialExpressionCustom;

/** Queues a material whose shader map predates a late type it is asked for; at most once per material per batch. Any thread. */
void QueueLateShaderMaterialRecompile(const FMaterial* Material);

/** Starts a new batch: materials may be queued once more. Call when late types arrive. */
void ResetLateShaderMaterialRecompiles();

/** Recompiles the special engine materials, which the renderer falls back to, and waits for them. Game thread. */
void RecompileSpecialEngineMaterialsForLateTypes();

/** Recompiles queued materials. Game thread, once per frame. Returns the number recompiled. */
int32 ProcessLateShaderMaterialRecompiles();

namespace UE::MaterialInterface::Private
{

/** Warn that a material or material function dropped expressions on load because their class could not be found. */
void LogDroppedMaterialExpressions(const UObject* Owner, int32 NumDropped);

} // namespace UE::MaterialInterface::Private

namespace UE::MaterialTranslatorUtils
{
	// Fixup for SceneTexture and UserSceneTexture inputs to custom HLSL. See implementation for more info.
	// OutScannedSceneTextureRefs receives inline scene-texture helper calls found in the (pre-fixup) Code.
	FString CustomExpressionSceneTextureInputFixup(
		const UMaterialExpressionCustom* Custom,
		const TCHAR* Code,
		TArray<int8>& OutSceneTextureInfo,
		TArray<FCustomHLSLSceneTextureRef>& OutScannedSceneTextureRefs);
} // namespace UE::MaterialTranslatorUtils

#endif // WITH_EDITOR
