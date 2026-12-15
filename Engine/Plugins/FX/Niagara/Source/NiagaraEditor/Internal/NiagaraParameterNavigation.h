// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "NiagaraTypes.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API NIAGARAEDITOR_API

class FMenuBuilder;
class FNiagaraSystemViewModel;
class UNiagaraStackEntry;

/** One place in the stack that reads or writes a parameter. */
struct FNiagaraParameterUsageLocation
{
	TWeakObjectPtr<UNiagaraStackEntry> Entry;
	TWeakObjectPtr<UNiagaraStackEntry> Row;

	bool bRead = false;
	bool bWrite = false;

	/** "Read Emitter - Module", matching how the Parameters panel describes a reference. */
	FText GetDisplayText() const;
};

/**
 * Navigates to the places in the stack that read or write a parameter.
 *
 * Gathered from the stack itself rather than the Parameters panel's cached items, because that
 * cache is scoped to the panel's active section and current selection, so it under-reports.
 */
namespace FNiagaraParameterNavigation
{
	TArray<FNiagaraParameterUsageLocation> GatherUsages(FNiagaraSystemViewModel& SystemViewModel, const FNiagaraVariableBase& Parameter);

	void SelectUsage(TSharedRef<FNiagaraSystemViewModel> SystemViewModel, const FNiagaraParameterUsageLocation& Usage);

	/** One entry per usage, each selecting it in the stack. */
	void BuildUsageMenu(FMenuBuilder& MenuBuilder, TSharedRef<FNiagaraSystemViewModel> SystemViewModel, const FNiagaraVariableBase& Parameter);

	/** The parameters a stack selection reads, which for a lightweight emitter row are its bindings. */
	TArray<FNiagaraVariableBase> GetParametersForSelection(TConstArrayView<UNiagaraStackEntry*> SelectedEntries);

	/** Adds "Jump to X" for a single parameter, otherwise "Jump To" with a submenu per parameter. */
	UE_API void BuildSelectionJumpMenu(FMenuBuilder& MenuBuilder, TConstArrayView<UNiagaraStackEntry*> SelectedEntries);

	UE_API bool CanJumpToUsage(TConstArrayView<UNiagaraStackEntry*> SelectedEntries);

	/** Selects the first write without asking, for the unmodified chord. */
	UE_API void JumpToFirstWrite(TConstArrayView<UNiagaraStackEntry*> SelectedEntries);

	/** Opens the usage menu at the cursor so the user picks which usage to jump to. */
	UE_API void JumpToUsage(TConstArrayView<UNiagaraStackEntry*> SelectedEntries);
}

#undef UE_API
