// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTranslation.h"
#endif

#include "MaterialExpressionTextureSampleTranslation.generated.h"

#define UE_API ENGINE_API

class FMaterialCompiler;

#if WITH_EDITOR

/**
 * The legacy translation of UMaterialExpressionTextureSample and its subclasses, which needs Engine's legacy compiler. It is
 * public so that subclasses in other modules can compile the mip inputs. The bodies are in MaterialExpressions.cpp.
 */
UPARTIAL(UMaterialExpressionTextureSample)
struct FMaterialExpressionTextureSampleTranslation : public FMaterialExpressionTranslation
{
	GENERATED_BODY()

	UE_API virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex) override;

	/** The code chunk of the mip value: the MipValue input or ConstMipValue, or CoordinatesDX in derivative mode. INDEX_NONE when there is none. */
	UE_API int32 CompileMipValue0(FMaterialCompiler* Compiler);

	/** The code chunk of CoordinatesDY in derivative mode. INDEX_NONE otherwise. */
	UE_API int32 CompileMipValue1(FMaterialCompiler* Compiler);
};

#endif // WITH_EDITOR

#undef UE_API
