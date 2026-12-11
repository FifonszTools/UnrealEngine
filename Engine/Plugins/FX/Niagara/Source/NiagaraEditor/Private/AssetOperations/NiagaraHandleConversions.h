// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraScriptCallHandles.h"
#include "AssetOperations/NiagaraStackHandle.h"
#include "Misc/Optional.h"

class UNiagaraNodeFunctionCall;
class UNiagaraSystem;

/** Conversions between the handles and the objects they stand for in a system, for editor code that already holds a node or an output node's usage. */
namespace UE::Niagara::AssetOperations::Private
{
	/** The handle of a call placed in one of System's stacks. Invalid when FunctionCall is in none of them. */
	FNiagaraScriptCallHandle MakeScriptCallHandle(const UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall);

	/** MakeScriptCallHandle for a module. Invalid when FunctionCall is a dynamic input or in none of System's stacks. */
	FNiagaraModuleHandle MakeModuleHandle(const UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall);

	/** MakeScriptCallHandle for a dynamic input. Invalid when FunctionCall is a module or in none of System's stacks. */
	FNiagaraDynamicInputHandle MakeDynamicInputHandle(const UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall);

	/** The node that makes the call in System. Null when System does not have the handle's stack, or that stack does not have the call. */
	UNiagaraNodeFunctionCall* FindScriptCall(UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/** FindScriptCall for reads, which change nothing but share graph utilities that only take mutable nodes. */
	UNiagaraNodeFunctionCall* FindScriptCallToRead(const UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/** Unchecked: the operations refuse a handle whose variable the called script does not declare. */
	FNiagaraScriptCallInputHandle MakeInputHandle(const FNiagaraScriptCallHandle& ScriptCall, const FNiagaraVariableBase& Variable);

	/**
	 * The stack an output node's values name, as the factories make it. Invalid when Usage is not one that has a stack, when UsageId does not
	 * fit it, or when a system usage comes with an emitter. An invalid EmitterHandle means the system's own stacks. An emitter that spawns
	 * interpolated carries its own usage on the output node; its stack is still Particle Spawn.
	 */
	FNiagaraStackHandle MakeStackHandle(const FNiagaraEmitterHandle& EmitterHandle, ENiagaraScriptUsage Usage, const FGuid& UsageId);

	/** The system's emitter a stack handle names. Null for the system's own stacks and when the system has no such emitter. */
	const FNiagaraEmitterHandle* FindEmitterHandle(const UNiagaraSystem& System, const FNiagaraStackHandle& Stack);
}
