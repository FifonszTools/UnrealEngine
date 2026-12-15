// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Guid.h"
#include "NiagaraCommon.h"
#include "NiagaraTypes.h"
#include "UObject/NameTypes.h"

class UNiagaraGraph;
class UNiagaraScript;
class UNiagaraSystem;

struct FNiagaraEmitterHandle;

/**
 * Code modules: module scripts written as Custom USL, whose graph is generated as MapIn -> Map Get (inputs) -> Custom USL -> Map Set (outputs)
 * -> Output, so the module is edited as its definition and never as a graph. A definition is checked and compiled before anything changes,
 * then applied in one transaction. Graph nodes open a transaction of their own for each pin they add, so a caller passing bShouldTransact
 * false is expected to have its own transaction open, as every Python script does.
 */
namespace UE::Niagara::AssetOperations
{
	/** A value a code module reads or writes, and the identifier its code uses for it. */
	struct FCodeModuleParameter
	{
		/** For an input in the Module namespace, data allocated on the variable is the input's default. */
		FNiagaraVariable Variable;

		/** None uses the last segment of the variable's name, so Particles.Velocity is Velocity. */
		FName CodeName;
	};

	struct FCodeModuleDefinition
	{
		/** Module namespace inputs are the module's inputs in the stack; any other namespace is read from the parameter map. */
		TArray<FCodeModuleParameter> Inputs;

		/** Written to the parameter map. */
		TArray<FCodeModuleParameter> Outputs;

		FString Code;

		/** The stack usages the module supports, as FVersionedNiagaraScriptData::ModuleUsageBitmask. */
		int32 ModuleUsageBitmask = 0;
	};

	/** The identifier the code uses for a parameter, filling in a CodeName left as None. */
	FName GetCodeName(const FCodeModuleParameter& Parameter);

	/**
	 * Replaces everything in Graph with the graph Definition describes, keeping the script variables of parameters it still has, so their ids and
	 * the overrides of modules calling it carry over. Does not validate, so a module whose code fails can be built.
	 */
	void BuildCodeModuleGraph(UNiagaraGraph& Graph, const FCodeModuleDefinition& Definition);

	/** Checks a definition and compiles its code against the signature it gives the code node, without building anything. False with the reasons. */
	bool CompileCodeModuleDefinition(const FCodeModuleDefinition& Definition, TArray<FText>& OutErrors);

	/** Reads back the definition of a module whose graph BuildCodeModuleGraph generated, from Version or, when invalid, the exposed version. False for any other script. */
	bool GetCodeModuleDefinition(const UNiagaraScript& Script, FCodeModuleDefinition& OutDefinition, const FGuid& Version = FGuid());

	/**
	 * Adds a scratch pad module generated from Definition to the system, named Name, and returns it. Null with the reasons, with nothing changed,
	 * when Name is taken by one of its scratch pads or the definition is refused. Broadcasts OnScratchPadListChanged.
	 */
	UNiagaraScript* CreateScratchCodeModule(UNiagaraSystem& System, FName Name, const FCodeModuleDefinition& Definition, TArray<FText>& OutErrors, bool bShouldTransact = true);

	/**
	 * Whether a simulation stage can write the code module's outputs, as the translator decides from what the stage iterates over: of the Emitter
	 * namespace, only the values of the data interface it iterates over. True for any other stack, and for a script that is not a code module.
	 * Version is the one the stack would call; invalid checks the exposed version.
	 */
	bool CanWriteCodeModuleOutputs(const UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId, const UNiagaraScript& Module, TArray<FText>& OutErrors, const FGuid& Version = FGuid());

	/**
	 * Replaces the graph of a system's scratch pad or of a module asset with the one Definition generates, in place, so modules calling it still
	 * do, and recompiles them. Their input values still at an input's old default take its new one; values changed in the stack are kept. False
	 * with the reasons, with nothing changed, when the definition is refused, a simulation stage calling the module could not write its outputs,
	 * or the script is neither (emitter scratch pads are not supported yet). A scratch pad broadcasts OnScratchPadChanged.
	 */
	bool SetCodeModule(UNiagaraScript& Script, const FCodeModuleDefinition& Definition, TArray<FText>& OutErrors, bool bShouldTransact = true);

	/** Removes one of the system's scratch pads and the modules calling it from the system's stacks, as RemoveModule does, and broadcasts OnScratchPadListChanged. False, with nothing changed, for any other script. */
	bool RemoveScratchModule(UNiagaraSystem& System, UNiagaraScript& Script, TArray<FText>& OutErrors, bool bShouldTransact = true);
}
