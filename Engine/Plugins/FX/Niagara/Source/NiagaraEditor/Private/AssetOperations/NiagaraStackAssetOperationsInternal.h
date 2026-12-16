// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "NiagaraNodeFunctionCall.h"

namespace UE::Niagara::AssetOperations::Private
{
	/** The one type the handles befriend, so that handles are assembled in one place: the conversions in NiagaraHandleConversions.h. */
	struct FHandleAccess
	{
		static FNiagaraScriptCallHandle MakeScriptCall(const FNiagaraStackHandle& Stack, const FGuid& NodeId)
		{
			return FNiagaraScriptCallHandle(Stack, NodeId);
		}

		static FNiagaraModuleHandle MakeModule(const FNiagaraStackHandle& Stack, const FGuid& NodeId)
		{
			return FNiagaraModuleHandle(Stack, NodeId);
		}

		static FNiagaraDynamicInputHandle MakeDynamicInput(const FNiagaraStackHandle& Stack, const FGuid& NodeId)
		{
			return FNiagaraDynamicInputHandle(Stack, NodeId);
		}

		static const FGuid& GetNodeId(const FNiagaraScriptCallHandle& ScriptCall)
		{
			return ScriptCall.NodeId;
		}

		static FNiagaraScriptCallInputHandle MakeInput(const FNiagaraScriptCallHandle& ScriptCall, const FNiagaraVariableBase& Variable)
		{
			FNiagaraScriptCallInputHandle Input;
			Input.ScriptCall = ScriptCall;
			Input.Variable = Variable;
			return Input;
		}

		static const FGuid& GetEmitterId(const FNiagaraStackHandle& Stack)
		{
			return Stack.EmitterId;
		}
	};

	/**
	 * The input operations on the node that makes a call, which the handle operations run once they have found it. HandleSystem is the system
	 * the handle was looked up in, which OnInputValueChanged is broadcast with. Null broadcasts nothing: for a call no handle reaches, one in
	 * an emitter outside a system or in a version of an emitter its system does not use, and for a call being placed, which the operation
	 * placing it announces.
	 */
	bool SetLocalInputValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, FConstStructView Value, bool bShouldTransact, UNiagaraSystem* HandleSystem);
	bool SetDataInterfaceInputValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, const UNiagaraDataInterface& Source, bool bShouldTransact, UNiagaraSystem* HandleSystem);
	bool SetExpressionInputValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, const FString& Expression, bool bShouldTransact, UNiagaraSystem* HandleSystem);

	/**
	 * Places the call without the checks CanSetDynamicInputValue makes, for a caller that offered Script itself. SuggestedName is kept, as the
	 * stack's paste keeps it, only when it derives from the script's name; Options.CallName names the call whatever it is. Null, with nothing
	 * changed, for a static switch.
	 */
	UNiagaraNodeFunctionCall* SetDynamicInputValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, UNiagaraScript& Script, const FSetDynamicInputOptions& Options, const FString& SuggestedName, bool bShouldTransact, UNiagaraSystem* HandleSystem);

	/**
	 * Links Input to Parameter whether or not GetLinkableParameters lists it, for a caller that is about to make the parameter. The link is resolved
	 * among System's parameters, and System is the one OnInputValueChanged is broadcast with. False, with nothing changed, for a static switch.
	 */
	bool SetLinkedInputValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, const FNiagaraVariableBase& Parameter, bool bShouldTransact, UNiagaraSystem& System);

	bool ResetInput(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, bool bShouldTransact, UNiagaraSystem* HandleSystem);
	bool CanResetInput(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, bool bIncludeBranchesCulledBySwitch);
	/** Without bIncludeBranchesCulledBySwitch an input the call's static switches cull has no default, so it cannot be reset: what the stack shows. */
	bool CanResetInput(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, bool bIncludeBranchesCulledBySwitch);
	bool CanResetInputToBase(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input);

	bool ValidateInputLocalValue(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, FConstStructView Value);

	/**
	 * Has every input of a function call just placed in a system/emitter stack hold the default its called script declares, in the form it is
	 * edited through: an object input gets its override, a data interface input gets its own copy of a default the script authored, and a value
	 * left behind under the call's name is reset. Part of placing a call, so an operation that places one runs it itself. Opens no transaction
	 * of its own. Without bIncludeInputsCulledBySwitch an input the call's static switches cull is left as placed. Such an input can still be
	 * read, set and reset, and an operation that fails on one for being culled has a bug.
	 */
	void ApplyInputDefaults(UNiagaraNodeFunctionCall& FunctionCall, bool bIncludeInputsCulledBySwitch = false);

	/** ApplyInputDefaults for one input, for an operation that adds a single input to a call already in a stack. */
	void ApplyInputDefault(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input);
}
