// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Templates/Function.h"

#include "MaterialFunctionInterfaceEditorEvents.generated.h"

#define UE_API RENDERASSETS_API

class FArchive;
struct FFunctionExpressionInput;
struct FFunctionExpressionOutput;

#if WITH_EDITORONLY_DATA
/**
 * The editor steps of a material function that read its expression graph: its load, save and serialize fixups, its inputs and
 * outputs, and the functions it calls. The graph's expression classes live in MaterialBuild, which overrides these in a partial
 * of UMaterialFunction that derives from this one. These defaults behave as a function without expressions.
 */
UPARTIAL(UMaterialFunctionInterface)
struct FMaterialFunctionInterfaceEditorEvents
{
	GENERATED_BODY()

	virtual ~FMaterialFunctionInterfaceEditorEvents() = default;

	/** Records the load fixups the archive's versions need. Runs in Serialize. */
	virtual void SerializeEditor(FArchive& Ar) {}

	/** Drops null function call candidates before the function saves. */
	virtual void PreSaveEditorOnly() {}

	/** Moves legacy expressions into the editor-only data, post loads them and applies the load fixups. Runs at the end of PostLoad. */
	virtual void PostLoadEditorOnly() {}

	/** Gives the inputs of a legacy layer blend their top and bottom roles. Runs after PostLoadEditorOnly. */
	virtual void PostLoadLegacyBlendInputs() {}

	/** Recomputes the combined input and output types from the input and output expressions. */
	virtual void UpdateInputOutputTypes() {}

	/** Recollects the function call expressions that IterateDependentFunctions walks. */
	virtual void UpdateDependentFunctionCandidates() {}

	/** Refreshes the pins of the function call expressions from the functions they call. */
	virtual void UpdateFromFunctionResource() {}

	/** Refreshes the saved pins of the function call expressions, without recreating editor nodes or loading the called functions. */
	virtual void RefreshCallNodesForCook() {}

	/** The input and output expressions, each sorted by its sort priority. */
	virtual void GetInputsAndOutputs(TArray<FFunctionExpressionInput>& OutInputs, TArray<FFunctionExpressionOutput>& OutOutputs) const {}

	/** Connects the input expressions to what CallerInputs connects, for compiling one call of the function. */
	virtual void LinkIntoCaller(const TArray<FFunctionExpressionInput>& CallerInputs) {}

	/** Undoes the last LinkIntoCaller. */
	virtual void UnlinkFromCaller() {}

	/** Whether the function is OtherFunction or calls it, directly or through nested calls. */
	UE_API virtual bool IsDependent(UMaterialFunctionInterface* OtherFunction);

	/** Visits the functions this function calls, directly or through nested calls, until Predicate returns false. Returns false then. */
	virtual bool IterateDependentFunctions(TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) const { return true; }

	/** Whether most outputs are left of what they connect, the layout of functions saved before the coordinates were flipped. */
	virtual bool HasFlippedCoordinates() const { return false; }
};
#endif // WITH_EDITORONLY_DATA

#undef UE_API
