// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Materials/MaterialExpression.h"
#include "UObject/ObjectMacros.h"

#include "MaterialExpressionTranslation.generated.h"

#define UE_API MATERIALBUILD_API

class FMaterialCompiler;
class FMaterialEmitter;
struct FSubstrateMaterialInfo;
struct FSubstrateOperator;
struct FSubstrateTranslatorDataInterface;

#if WITH_EDITOR

/**
 * How a material expression translates: Compile and CompilePreview for the legacy HLSL translator, Build for the material IR
 * emitter, and the Substrate topology for both. The UMaterialExpression members of the same names call it unless the
 * expression class overrides them. A MaterialBuild expression class
 * whose translation needs the legacy compiler or the emitter, which are Engine's, overrides it in Engine with a partial of its
 * own class that derives from this one; that partial is constructed in place of this one in the class and its subclasses.
 * Get it with GetPartial<FMaterialExpressionTranslation>(). An override must not call its owner's member of the same name,
 * which would call the override again.
 *
 * Every expression object in editor builds carries it: one vtable pointer, whether or not its class overrides Compile and Build.
 *
 * The Engine overrides are a stopgap. Once the emitter is in MaterialBuild, each class overrides Build itself next to its
 * other members, and once the legacy compiler and the Substrate translator are below Engine, the other members too. This partial is then removed, and its defaults
 * become the bodies of UMaterialExpression::Compile and Build.
 */
UPARTIAL(UMaterialExpression)
struct FMaterialExpressionTranslation
{
	GENERATED_BODY()

	// Out of line and exported so the vtable is emitted in MaterialBuild, where partials in other modules link to it
	UE_API virtual ~FMaterialExpressionTranslation();

	/** The legacy translator's code chunk for output OutputIndex. Classes made for the new translator report themselves unsupported. */
	UE_API virtual int32 Compile(FMaterialCompiler* Compiler, int32 OutputIndex);

	/** Emits the expression's material IR. Reports the expression as unsupported. */
	UE_API virtual void Build(FMaterialEmitter& Emitter);

	/** The legacy translator's code chunk for output OutputIndex in the expression's preview. Calls the owner's Compile. */
	UE_API virtual int32 CompilePreview(FMaterialCompiler* Compiler, int32 OutputIndex);

	/** Adds the Substrate shading models that output OutputIndex can produce. Adds none. */
	UE_API virtual void GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex);

	/** The Substrate operator for output OutputIndex under Parent. Reports that the expression has no Substrate data. */
	UE_API virtual FSubstrateOperator* SubstrateGenerateMaterialTopologyTree(FSubstrateTranslatorDataInterface& SubstrateTranslatorData, UMaterialExpression* Parent, int32 OutputIndex);
};

#endif // WITH_EDITOR

#undef UE_API
