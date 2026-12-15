// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Misc/Guid.h"
#include "Stateless/NiagaraStatelessSpawnInfo.h"
#include "Templates/Function.h"

class FProperty;
class FText;
class UNiagaraStatelessEmitter;
class UNiagaraStatelessEmitterTemplate;
class UNiagaraStatelessModule;

struct FNiagaraEmitterStateData;

namespace UE::Niagara::AssetOperations
{
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnStatelessEmitterChanged, UNiagaraStatelessEmitter&);

	/** Broadcast inside the operation's transaction. Spawn rows borrow SpawnInfos elements, so listeners must rebuild them, not just redraw. */
	FOnStatelessEmitterChanged& OnStatelessEmitterChanged();

	/** Broadcasts and requests a compile. Callers batching several edits pass bFinishChange = false to each and call this once. */
	void FinishStatelessEmitterChange(UNiagaraStatelessEmitter& Emitter);

	/** Finishes, so rows rebuild, then posts the SpawnInfos change. Suppressing it must suppress the post too, which would read rows a resize invalidated. */
	NIAGARAEDITOR_API void FinishSpawnInfosChange(UNiagaraStatelessEmitter& Emitter);

	/** "Action: Emitter / Type", the undo title the stack also uses for spawn entry edits. */
	FText MakeSpawnInfoTransactionText(const FText& Action, const UNiagaraStatelessEmitter& Emitter, ENiagaraStatelessSpawnInfoType Type);

	/** Appends a copy of InitialValue under a new SourceId and returns that id. */
	NIAGARAEDITOR_API FGuid CreateSpawnInfo(UNiagaraStatelessEmitter& Emitter, const FNiagaraStatelessSpawnInfo& InitialValue, bool bShouldTransact = true, bool bFinishChange = true);

	/** Target must belong to Emitter and keeps its SourceId. */
	void SetSpawnInfo(UNiagaraStatelessEmitter& Emitter, FNiagaraStatelessSpawnInfo& Target, const FNiagaraStatelessSpawnInfo& NewValue, bool bShouldTransact = true, bool bFinishChange = true);

	/** False, with no edit, when no entry has SourceId. */
	bool RemoveSpawnInfo(UNiagaraStatelessEmitter& Emitter, const FGuid& SourceId, bool bShouldTransact = true, bool bFinishChange = true);

	/** Sets Emitter's template as the emitter details do, rebuilding its modules in template order even when the template is unchanged. Broadcasts OnTemplateChanged, requests no compile. */
	NIAGARAEDITOR_API void SetEmitterTemplate(UNiagaraStatelessEmitter& Emitter, UNiagaraStatelessEmitterTemplate& Template, bool bShouldTransact = true);

	NIAGARAEDITOR_API void SetEmitterState(UNiagaraStatelessEmitter& Emitter, const FNiagaraEmitterStateData& State, bool bShouldTransact = true, bool bFinishChange = true);

	/** Callers check CanDisableModule first. */
	NIAGARAEDITOR_API void SetModuleEnabled(UNiagaraStatelessModule& Module, bool bEnabled, bool bShouldTransact = true, bool bFinishChange = true);

	/** The stack's delete: resets the module to its class defaults, disables it and hides it in the stack. Callers check CanDisableModule first. */
	void RemoveModule(UNiagaraStatelessModule& Module, bool bShouldTransact = true, bool bFinishChange = true);

	/**
	 * Runs Edit, which must update the authored and runtime values together, on a distribution of Owner: a module, or the emitter for its state.
	 * RootProperty is Owner's outermost member holding it, named in the change event. The undo title is "Action: Emitter / Module / DistributionProperty".
	 */
	NIAGARAEDITOR_API void EditDistribution(UObject& Owner, FProperty& RootProperty, FProperty& DistributionProperty, const FText& Action, TFunctionRef<void()> Edit, bool bShouldTransact = true, bool bFinishChange = true);
}
