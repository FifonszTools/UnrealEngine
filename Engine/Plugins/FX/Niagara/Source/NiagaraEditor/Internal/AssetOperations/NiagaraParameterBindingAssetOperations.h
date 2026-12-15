// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "StructUtils/StructView.h"

class UObject;
struct FNiagaraParameterBindingInterface;
struct FNiagaraVariableBase;

namespace UE::Niagara::AssetOperations
{
	/**
	 * Broadcast after a binding is set or reset, so views that keep state derived from the owner follow scripted edits.
	 * Not broadcast for a refused call or for a set that leaves the binding as it was.
	 * @param Owner	The object whose binding changed. Listeners filter on it; the binding itself is not retainable across edits.
	 */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnParameterBindingChanged, UObject& /*Owner*/);
	FOnParameterBindingChanged& OnParameterBindingChanged();

	/**
	 * Gates SetParameterBinding without touching the owner.
	 * @param Owner				The object the binding is a property of. The emitter, source mode and edit conditions all come from it.
	 * @param Binding			The binding to test, which must be one of the owner's, directly or one struct or struct array deep.
	 * @param Parameter			The parameter as the graph names it, unqualified by the emitter's name (Emitter.X, not MyEmitter.X). The
	 *							emitter-qualified name is derived, not supplied.
	 * @return					False for a binding the owner's edit conditions make inapplicable, a class default owner, or a
	 *							parameter that is not one of the binding's candidates. A bool, because refusal is an expected outcome.
	 */
	bool CanSetParameterBinding(UObject& Owner, const FNiagaraParameterBindingInterface& Binding, const FNiagaraVariableBase& Parameter);

	/**
	 * Points the binding at a parameter. A refused call neither modifies, dirties nor notifies anything, except when a listener to the
	 * owner's Modify or PreEditChange removes or replaces the binding mid-edit: the owner is then already modified, and the edit is closed
	 * with PostEditChangeProperty and refused without a change notification.
	 * @param Owner				The object the binding is a property of, which is modified and notified as for a details panel edit. A
	 *							lightweight module's emitter is also finished and recompiled, as the lightweight operations do.
	 * @param Binding			The binding to change, which must be one of the owner's. Not retainable across the call: an edit to a
	 *							containing array can move it.
	 * @param Parameter			The parameter as the graph names it, unqualified by the emitter's name (Emitter.X). Must match a candidate:
	 *							written by a graph, or exposed where the binding allows it. The matching candidate is what is validated and
	 *							bound, so a static parameter stays static when requested in its non-static form.
	 * @param bShouldTransact	False lets a caller group several edits under its own transaction, as the other asset operations allow.
	 * @return					Whether the binding now holds the matching candidate: true, without a notification, when it already did.
	 */
	bool SetParameterBinding(UObject& Owner, FNiagaraParameterBindingInterface& Binding, const FNiagaraVariableBase& Parameter, bool bShouldTransact = true);

	/**
	 * Gates ResetParameterBinding.
	 * @param Owner		The object the binding is a property of. The default comes from a freshly initialized one, never its class default object.
	 * @param Binding	The binding to test, which must be one of the owner's.
	 * @return			True when there is nothing to reset.
	 */
	bool IsParameterBindingAtDefault(UObject& Owner, const FNiagaraParameterBindingInterface& Binding);

	/**
	 * Restores the binding to its default. A refused call neither modifies, dirties nor notifies anything, with the same mid-edit exception
	 * as SetParameterBinding.
	 * @param Owner				The object the binding is a property of, which is modified and notified as for a details panel edit.
	 * @param Binding			The binding to restore, which must be one of the owner's.
	 * @param bShouldTransact	False lets a caller group several edits under its own transaction.
	 * @return					Whether the binding is now at its default. False when the binding kind has none, i.e. a user parameter binding.
	 */
	bool ResetParameterBinding(UObject& Owner, FNiagaraParameterBindingInterface& Binding, bool bShouldTransact = true);

	/**
	 * Unbinds the binding, so one with a constant value uses it. A refused call neither modifies, dirties nor notifies anything, with the
	 * same mid-edit exception as SetParameterBinding.
	 * @param Owner				The object the binding is a property of, which is modified and notified as for a details panel edit.
	 * @param Binding			The binding to clear, which must be one of the owner's.
	 * @param bShouldTransact	False lets a caller group several edits under its own transaction.
	 * @return					Whether the binding is now unbound. False for a binding kind that cannot be unbound (CanClearBoundParameter).
	 */
	bool ClearParameterBinding(UObject& Owner, FNiagaraParameterBindingInterface& Binding, bool bShouldTransact = true);

	/**
	 * Sets the value an unbound binding uses. A refused call neither modifies, dirties nor notifies anything, with the same mid-edit
	 * exception as SetParameterBinding.
	 * @param Owner				The object the binding is a property of, which is modified and notified as for a details panel edit.
	 * @param Binding			The binding to change, which must be one of the owner's and allow a constant value.
	 * @param Value				Of the binding's constant type, GetConstantTypeDef, after the unbind when bUnbind is set.
	 * @param bShouldTransact	False lets a caller group several edits under its own transaction.
	 * @param bUnbind			Also unbinds a bound binding that can be unbound, in the same edit. Otherwise a bound one stays bound.
	 * @return					Whether the binding now holds the value.
	 */
	bool SetParameterBindingConstant(UObject& Owner, FNiagaraParameterBindingInterface& Binding, FConstStructView Value, bool bShouldTransact = true, bool bUnbind = false);

	/**
	 * Sets the object an unbound binding uses, for a binding whose constant type is an object. Otherwise as SetParameterBindingConstant.
	 * @param Object			Null, or an instance of the binding's constant type class.
	 * @return					Whether the binding now holds the object.
	 */
	bool SetParameterBindingConstantObject(UObject& Owner, FNiagaraParameterBindingInterface& Binding, UObject* Object, bool bShouldTransact = true, bool bUnbind = false);
}
