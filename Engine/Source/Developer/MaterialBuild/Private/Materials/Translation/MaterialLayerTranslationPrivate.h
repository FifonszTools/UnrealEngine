// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/IndirectArray.h"
#include "Containers/StringView.h"
#include "MaterialExpressionIO.h"
#include "Materials/Translation/MaterialLayerTranslation.h"
#include "MIR/MIRValues.h"

class FMaterialEmitter;
class FMaterialUniformTable;
class FMaterialUniformTableData;
class UMaterialExpression;
class UMaterialFunctionInterface;

namespace UE::MaterialLayers { struct FLayerSignature; }

namespace MaterialTranslation::Private
{

struct FTranslation;

// A layer or blend function built as a material layer by BuildMaterialLayerBody. The expression graph refers to it
// until the translation ends, so it stays where it is until then.
struct FMaterialLayerBody
{
	FMaterialLayerBody() = default;
	UE_NONCOPYABLE(FMaterialLayerBody);

	// The graph function of the layer, null when its body did not complete.
	MIR::FFunction* Function = nullptr;

	// The value the function root produced when it is a poison value, which carries its own deferred error. Function is
	// null then.
	MIR::FValueRef PoisonValue;

	// The table data of the uniforms of the layer, null when the layer was not begun.
	FMaterialUniformTableData* TableData = nullptr;

	// Whether the function is a blend, called with a bottom and a top value, and not a layer, called with one payload.
	bool bIsBlend = false;

	// The aggregate of the payloads the function is called with and of the value it returns: the one its output
	// declares, MaterialAttributes when it declares none. Null when the layer was not begun.
	MIR::FAggregate const* PayloadAggregate = nullptr;

	// The aggregate of the read-only value the function is called with last, null when it reads none or the layer was
	// not begun.
	MIR::FAggregate const* ReadOnlyAggregate = nullptr;

	// Plays the part the property pins of a material play for the output of the function.
	FExpressionInput RootInput;
};

// The layers and blends of the material layer palette of the material being translated, built on demand when the
// Dynamic Layers expression builds. Kept in the build user data. Their uniform tables hold the parameter values of the
// entries at the time of the translation, which nothing fills a layer buffer from: the layout is what matters here.
struct FMaterialLayerPaletteBuild
{
	// The Dynamic Layers expression that registered at root scope, null until one builds.
	UMaterialExpression const* Expression = nullptr;

	// Whether EnsureMaterialLayerPaletteBuilt has already run for this build.
	bool bAttemptedBuild = false;

	// Whether the palette bodies were built (false when the platform cannot dispatch or building failed).
	bool bBodiesBuilt = false;

	// One material layer per layer and per blend of the palette, in the order of the palette.
	TIndirectArray<FMaterialLayerBody> Layers;
	TIndirectArray<FMaterialLayerBody> Blends;

	// The function each one was built from.
	TArray<UMaterialFunctionInterface*> LayerFunctions;
	TArray<UMaterialFunctionInterface*> BlendFunctions;
};

// Builds the layer or blend function InLayerRoot as the body of the material layer "InName", see BeginMaterialLayer. A
// layer is "InName(int Buffer, Payload[, ReadOnly])" and a blend "InName(int Buffer, Bottom, Top[, ReadOnly])". The payloads
// and the value returned are of the aggregate the output of the function declares, MaterialAttributes when it declares
// none. ReadOnly is a parameter only when the function has a read-only input, of the aggregate that input declares. The
// body reads its parameters wherever the function reads the matching function input, and returns the value the
// function outputs.
// The parameters and the uniform table of the layer only depend on the function, so a layer translated on its own
// (TranslateMaterialLayer) and the same layer in the palette of a material have the same table.
// Returns whether the module is still valid, with either the function or the poison value of OutBody set.
bool BuildMaterialLayerBody(FMaterialEmitter& InOutEm, UMaterialFunctionInterface& InLayerRoot, FStringView InName, FMaterialLayerBody& OutBody);

// Emits a call to the layer InBody reading the layer buffer InBuffer, with the default value of each of its other parameters.
MIR::FValueRef CallMaterialLayerWithDefaults(FMaterialEmitter& InOutEm, FMaterialLayerBody const& InBody, MIR::FValueRef InBuffer);

// Returns whether the uniform tables of two layers fill a layer buffer the same way: the same numeric parameters and
// packed values at the same offsets, computed by the same preshader, the same texture parameters in the same order, and
// as many texture values, texture collections and virtual texture stacks.
bool HaveSameMaterialLayerUniformLayout(FMaterialUniformTable const& InA, FMaterialUniformTable const& InB);

// Reports every read the body of the layer InBody makes that a layer cannot make. Called once the module is analyzed.
void CheckMaterialLayerBodyReads(FTranslation& InOutT, FMaterialLayerBody const& InBody);

// Builds every layer and blend of the material layer palette on demand for the Dynamic Layers expression with signature
// InSignature, if not built yet. Does nothing when the material has no palette or the shader platform cannot run one.
// Returns whether the module is still valid.
bool EnsureMaterialLayerPaletteBuilt(FMaterialEmitter& InOutEm, UE::MaterialLayers::FLayerSignature const& InSignature);

// Verifies after building the material expression graph that a material with a material layer palette built a Dynamic
// Layers expression at root scope. Returns whether the module is still valid.
bool CheckMaterialLayerPaletteBuilt(FTranslation& InOutT);

// Checks the layers and blends of the palette once the module is analyzed, whether the analysis succeeded or not
// (bInAnalyzed), with the uniforms of the module registered when it did: reports every read a layer cannot make, then
// that each one got the uniform table it gets when translated on its own, which its layer buffers are filled from.
void CheckMaterialLayerPalette(FTranslation& InOutT, bool bInAnalyzed);

} // namespace MaterialTranslation::Private

#endif // WITH_EDITOR
