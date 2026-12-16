// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/Guid.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#define UE_API NIAGARAEDITOR_API

class FText;
class UNiagaraScript;
class UNiagaraSystem;
class UObject;

struct FNiagaraEmitterHandle;

/** Scratch pads: module, function and dynamic input scripts a system or emitter owns, edited in place so the calls to them still resolve. */
namespace UE::Niagara::AssetOperations
{
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnScratchPadListChanged, UObject&);
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnScratchPadChanged, UNiagaraScript&);

	/**
	 * Broadcasts with the owner once an operation has finished adding or removing its scratch pads, before the operation's transaction scope ends.
	 * AddScratchPad and RemoveScratchPad do not, as their callers go on to edit the list or the new script; the operations built on them do.
	 */
	FOnScratchPadListChanged& OnScratchPadListChanged();

	/** Broadcasts after an operation changed a scratch pad's contents outside its editor, before the operation's transaction scope ends. Copies taken before, such as an open editor's, are stale. */
	FOnScratchPadChanged& OnScratchPadChanged();

	/**
	 * Whether a new scratch pad of Owner can be named Name, and if not, why: a listed scratch pad or another object of Owner has it. A removed
	 * scratch pad keeps its name in Owner for undo, and does not count.
	 */
	bool CanNameScratchPad(const UObject& Owner, const TArray<TObjectPtr<UNiagaraScript>>& Scripts, FName Name, FText& OutReason);

	/**
	 * Adds a copy of Source to Owner's scratch pads, named Name, and returns it; a removed scratch pad holding Name is renamed aside. When
	 * CanNameScratchPad refuses Name, the copy takes a unique name based on it if bMakeUnique, else nothing changes and the result is null.
	 */
	UE_API UNiagaraScript* AddScratchPad(UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, const UNiagaraScript& Source, FName Name, bool bMakeUnique, bool bShouldTransact = true);

	/** Removes a scratch pad from its owner's list and has the function calls to it call nothing, leaving the stacks that held them as they are. */
	UE_API void RemoveScratchPad(UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, UNiagaraScript& Script, bool bShouldTransact = true);

	/**
	 * Deletes a scratch pad of System or of one of its emitters, as the scratch pad panel does: the modules calling it leave System's stacks, the
	 * inputs it is the dynamic input of are reset, any other call is left calling nothing, and System recompiles. Broadcasts OnScratchPadListChanged.
	 */
	void RemoveScratchPadAndCallers(UNiagaraSystem& System, UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, UNiagaraScript& Script, bool bShouldTransact = true);

	/**
	 * The list holding Script, a scratch pad of System or of one of its emitters, and the object that owns it; null when neither lists it.
	 * OutEmitterHandleId is the emitter's handle, invalid for a scratch pad of System itself. An emitter without a parent also owns the scratch
	 * pads a former parent left it.
	 */
	TArray<TObjectPtr<UNiagaraScript>>* FindScratchPadList(UNiagaraSystem& System, const UNiagaraScript& Script, UObject*& OutOwner, FGuid& OutEmitterHandleId);

	/**
	 * Whether Script can become a scratch pad of the emitter, or of System for an empty handle, and if not, why. Only the stacks of an
	 * emitter and its other scratch pads can call a scratch pad of that emitter, so every call to Script has to be in one of those.
	 */
	bool CanMoveScratchPad(UNiagaraSystem& System, const UNiagaraScript& Script, const FNiagaraEmitterHandle& TargetEmitterHandle, FText& OutReason);

	/**
	 * Moves Script to the scratch pads of the emitter, or of System for an empty handle. The calls to it are kept; it takes a unique name
	 * where the target already has its name. Does nothing when CanMoveScratchPad refuses. Broadcasts OnScratchPadListChanged for both owners.
	 */
	void MoveScratchPad(UNiagaraSystem& System, UNiagaraScript& Script, const FNiagaraEmitterHandle& TargetEmitterHandle, bool bShouldTransact = true);

	/** Updates every function call to Script for a changed signature and has their graphs recompile, as applying a scratch pad does. */
	void RefreshScriptCallers(UNiagaraScript& Script, const TCHAR* Reason, bool bShouldTransact = true);
}

#undef UE_API
