// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressionGoogleARCorePassthroughCamera.h"
#include "Engine/Engine.h"
#include "EngineGlobals.h"
#include "GoogleARCorePassthroughCameraExternalTextureGuid.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#endif

#if WITH_EDITOR
UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera::UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

int32 UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera::Compile(class FMaterialCompiler* Compiler, int32 OutputIndex)
{
	return Compiler->TextureSample(
		Compiler->ExternalTexture(GoogleARCorePassthroughCameraExternalTextureGuid),
		Coordinates.GetTracedInput().Expression ? Coordinates.Compile(Compiler) : Compiler->TextureCoordinate(ConstCoordinate, false, false),
		EMaterialSamplerType::SAMPLERTYPE_Color);
}

int32 UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera::CompilePreview(class FMaterialCompiler* Compiler, int32 OutputIndex)
{
	return INDEX_NONE;
}

void UDEPRECATED_MaterialExpressionGoogleARCorePassthroughCamera::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("DEPRECATED, USE UARBlueprintLibrary::GetARTexture - GoogleARCore Passthrough Camera"));
}
#endif
