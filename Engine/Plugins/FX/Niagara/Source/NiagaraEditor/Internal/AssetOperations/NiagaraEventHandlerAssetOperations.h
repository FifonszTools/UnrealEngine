// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NiagaraEventHandlerHandle.h"
#include "NiagaraEmitter.h"

#define UE_API NIAGARAEDITOR_API

struct FNiagaraEmitterHandle;

namespace UE::Niagara::AssetOperations
{

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnEventHandlerListChanged, const FVersionedNiagaraEmitter&);

	/** Broadcasts within the transaction after the handler list and its graph are consistent. */
	FOnEventHandlerListChanged& OnEventHandlerListChanged();

	/**
	 * Creates the script and output graph. Only authored settings are copied from Properties. A valid UsageId keys the script, refused when another event or simulation stage script of the
	 * emitter has it; invalid gives a new one.
	 */
	UE_API FNiagaraEventHandlerHandle CreateEventHandler(const FNiagaraEmitterHandle& EmitterHandle, const FNiagaraEventScriptProperties& Properties = FNiagaraEventScriptProperties(), bool bShouldTransact = true, const FGuid& UsageId = FGuid());

	/** Removes the handler and its graph traversal; inherited and detached scripts are refused. */
	bool RemoveEventHandler(const FNiagaraEventHandlerHandle& EventHandler, bool bShouldTransact = true);

	/** Writes authored settings, preserving the script and generated dataset information. */
	bool SetEventHandlerProperties(const FNiagaraEventHandlerHandle& EventHandler, const FNiagaraEventScriptProperties& Properties, bool bShouldTransact = true);

	bool IsEventHandlerInherited(const FNiagaraEventHandlerHandle& EventHandler);

	/** Restores the parent handler's settings without replacing the child's script or modules. */
	bool ResetEventHandlerToBase(const FNiagaraEventHandlerHandle& EventHandler, bool bShouldTransact = true);

}

#undef UE_API
