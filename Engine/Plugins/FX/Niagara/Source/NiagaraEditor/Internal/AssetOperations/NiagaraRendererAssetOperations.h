// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Misc/Guid.h"
#include "Templates/SubclassOf.h"

#define UE_API NIAGARAEDITOR_API

class UClass;
class UNiagaraClipboardRenderer;
class UNiagaraRendererProperties;
struct FNiagaraEmitterHandle;
struct FNiagaraRendererCreationInfo;
struct FNiagaraVariable;
struct FVersionedNiagaraEmitterData;

namespace UE::Niagara::AssetOperations
{
	/** How AddRendererCopy places its copy. */
	struct FAddRendererCopyOptions
	{
		/** Where the copy goes in the renderer list; INDEX_NONE appends. */
		int32 Index = INDEX_NONE;
		/** The copy's merge id, which a child emitter matches its parent's renderers by; invalid gives a new one. */
		FGuid MergeId;
	};

	/** The renderers of the handle's stateless emitter, or of its selected version for a standard emitter; empty when it has neither. */
	TConstArrayView<UNiagaraRendererProperties*> GetRenderers(const FNiagaraEmitterHandle& EmitterHandle);

	/** A concrete renderer class the emitter's mode can run; stateless emitters need classes marked SupportsStateless. */
	bool IsRendererClassSupported(const FNiagaraEmitterHandle& EmitterHandle, const UClass* RendererClass);

	/** The classes AddRenderer accepts for this emitter, in registration order: registered with the editor, visible to it and supported. */
	TArray<UClass*> GetAddableRendererClasses(const FNiagaraEmitterHandle& EmitterHandle);

	/**
	 * Creates a renderer through its registered factory, so it gets the editor's default material or mesh, and adds it at Index in the
	 * renderer list (INDEX_NONE appends). For a standard emitter, attributes the renderer requires that the compiled spawn script does not
	 * write are added to the spawn script and listed in OutAddedAttributes. Null, with nothing changed, for a class GetAddableRendererClasses
	 * does not list or an index outside [0, NumRenderers].
	 */
	UNiagaraRendererProperties* AddRenderer(const FNiagaraEmitterHandle& EmitterHandle, TSubclassOf<UNiagaraRendererProperties> RendererClass, int32 Index = INDEX_NONE, bool bShouldTransact = true, TArray<FNiagaraVariable>* OutAddedAttributes = nullptr);

	/** AddRenderer through one specific registration, as the stack's add menu offers each; the class version uses the class's first. */
	UNiagaraRendererProperties* AddRenderer(const FNiagaraEmitterHandle& EmitterHandle, const FNiagaraRendererCreationInfo& CreationInfo, int32 Index = INDEX_NONE, bool bShouldTransact = true, TArray<FNiagaraVariable>* OutAddedAttributes = nullptr);

	/**
	 * Adds a copy of Source, which may belong to another emitter or to no emitter, at Index in the renderer list (INDEX_NONE appends). The copy
	 * and everything it owns are duplicated into the emitter, and it takes a new merge id, so it is never taken for a parent's renderer or the
	 * source's. Required attributes are added as AddRenderer adds them. The source's stack note and custom display name come with it when the
	 * source is one of this emitter's renderers or a standard emitter's; another stateless emitter's are out of reach of the renderer. Null, with
	 * nothing changed, for a class IsRendererClassSupported refuses or an index outside [0, NumRenderers].
	 */
	UNiagaraRendererProperties* AddRendererCopy(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties& Source, int32 Index = INDEX_NONE, bool bShouldTransact = true, TArray<FNiagaraVariable>* OutAddedAttributes = nullptr);

	/** AddRendererCopy placed as Options give; also null, with nothing changed, for a merge id the emitter already gives a renderer, simulation stage or graph node. */
	UE_API UNiagaraRendererProperties* AddRendererCopy(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties& Source, const FAddRendererCopyOptions& Options, bool bShouldTransact = true, TArray<FNiagaraVariable>* OutAddedAttributes = nullptr);

	/** AddRendererCopy of a copied renderer, which takes the stack note and custom display name the clipboard carries. Null, with nothing changed, as AddRendererCopy refuses, or for a clipboard entry without a renderer. */
	UNiagaraRendererProperties* PasteRenderer(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraClipboardRenderer& ClipboardRenderer, int32 Index = INDEX_NONE, bool bShouldTransact = true, TArray<FNiagaraVariable>* OutAddedAttributes = nullptr);

	/** Requires membership. Callers apply inheritance authoring restrictions, which data processing only stacks skip. */
	bool CanRemoveRenderer(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties* Renderer);

	/**
	 * Removes the renderer, clears its custom display name from the emitter's stack editor data and drops its entries from the emitter's
	 * summary view. False, with nothing changed, when CanRemoveRenderer fails.
	 */
	bool RemoveRenderer(const FNiagaraEmitterHandle& EmitterHandle, UNiagaraRendererProperties* Renderer, bool bShouldTransact = true);

	/** Attributes the renderer requires that the emitter's compiled spawn script does not write; empty until the spawn script has compiled. */
	TArray<FNiagaraVariable> GetMissingRendererAttributes(UNiagaraRendererProperties& Renderer, const FVersionedNiagaraEmitterData& EmitterData);

	/** Writes the attribute's default value in a new assignment at the end of the emitter's particle spawn stack. False when the emitter has no spawn graph. */
	bool AddMissingRendererAttribute(const FVersionedNiagaraEmitterData& EmitterData, const FNiagaraVariable& Attribute, bool bShouldTransact = true);

	/** Requires membership; tests the selected emitter's parent using the renderer's merge identity. */
	bool HasBaseRenderer(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties* Renderer);

	/** An inherited renderer whose settings differ from the parent emitter's. */
	bool CanResetRendererToBase(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties* Renderer);

	/**
	 * Replaces the renderer with a copy of the parent emitter's at the same index and returns the replacement; the old object is no longer a
	 * member. The replacement takes the old object's name, and the old object a new unique one, so stack editor data keyed by name (custom
	 * display names, notes and expansion of the renderer, property and summary rows) carries over. Null, with nothing changed, when
	 * CanResetRendererToBase fails.
	 */
	UNiagaraRendererProperties* ResetRendererToBase(const FNiagaraEmitterHandle& EmitterHandle, UNiagaraRendererProperties* Renderer, bool bShouldTransact = true);

	/** Requires membership and a different final index in [0, NumRenderers). Callers apply any inheritance authoring restrictions. */
	bool CanMoveRenderer(const FNiagaraEmitterHandle& EmitterHandle, const UNiagaraRendererProperties* Renderer, int32 NewIndex);

	/**
	 * Returns true only for a reorder; rejected and unchanged requests have no edit effects. Inheritance does not restrict native moves.
	 * Uses GetEmitterData version resolution. Suppressing the transaction retains Modify and native notifications.
	 * Standard emitter notifications precede the native binding rebuild, which completes before returning.
	 */
	bool MoveRenderer(const FNiagaraEmitterHandle& EmitterHandle, UNiagaraRendererProperties* Renderer, int32 NewIndex, bool bShouldTransact = true);
}

#undef UE_API
