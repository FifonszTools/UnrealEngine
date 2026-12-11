// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraHandleConversions.h"
#include "UObject/NameTypes.h"

class UNiagaraNodeAssignment;
class UNiagaraNodeFunctionCall;
class UNiagaraNodeInput;
class UNiagaraNodeOutput;

namespace NiagaraAssetOperationsTests
{

UNiagaraNodeAssignment* AddAssignment(UNiagaraNodeOutput& Output, FName Name);
UNiagaraNodeInput* AddCurveInput(UNiagaraNodeFunctionCall& Module, FName Name);

/** The stack a test names by its raw values; invalid when they name none. */
inline FNiagaraStackHandle StackOf(const FNiagaraEmitterHandle& EmitterHandle, ENiagaraScriptUsage Usage, const FGuid& UsageId)
{
	return UE::Niagara::AssetOperations::Private::MakeStackHandle(EmitterHandle, Usage, UsageId);
}

/** The handle of a module a test holds as a node; invalid when it is a dynamic input or in no stack of the system. */
inline FNiagaraModuleHandle ModuleOf(const UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall)
{
	return UE::Niagara::AssetOperations::Private::MakeModuleHandle(System, FunctionCall);
}

/** The handle of a dynamic input a test holds as a node; invalid when it is a module or in no stack of the system. */
inline FNiagaraDynamicInputHandle DynamicInputOf(const UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall)
{
	return UE::Niagara::AssetOperations::Private::MakeDynamicInputHandle(System, FunctionCall);
}

/** The node of a call a test holds as a handle; null when the system does not have the call. */
inline UNiagaraNodeFunctionCall* NodeOf(UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall)
{
	return UE::Niagara::AssetOperations::Private::FindScriptCall(System, ScriptCall);
}

}
