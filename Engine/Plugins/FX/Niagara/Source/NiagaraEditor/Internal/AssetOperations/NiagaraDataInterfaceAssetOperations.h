// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "UObject/NameTypes.h"

class UNiagaraDataInterface;
class UNiagaraNode;
class UNiagaraNodeFunctionCall;
class UNiagaraSystem;
class UObject;
struct FNiagaraVariableBase;

/**
 * Bringing a system's compiled data in line with an edited data interface or object input without a recompile. Compiled data is rebuilt
 * by the next compile and is not part of undo, so these neither transact nor record it.
 */
namespace UE::Niagara::AssetOperations
{
	/**
	 * A stack input's data interface is copied to the copy the system's compiled scripts resolved, an exposed User one refreshes the exposed
	 * store, then the system is told once. One removed from its graph has no compiled copy, so only the notification remains. Does nothing
	 * for an empty list.
	 */
	void PropagateDataObjectChange(UNiagaraSystem& System, TConstArrayView<UNiagaraDataInterface*> DataInterfaces);

	/**
	 * Points every cached default object the system's compiled scripts read as VariableReadName under the node's stack, and the runtime
	 * objects resolved from it, at NewValue, then tells the system.
	 */
	void PropagateObjectAssetChange(UNiagaraSystem& System, UNiagaraNode& OwningNode, FName VariableReadName, UObject* NewValue);

	/**
	 * PropagateObjectAssetChange for a system/emitter stack object input's current asset. SetObjectInputValue and ResetInput run it for the
	 * system owning the call; a system that does not own it, such as the placeholder an emitter asset is edited in, runs it itself. Does
	 * nothing when the input has no object override.
	 */
	void PropagateObjectInputChange(UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input);
}
