// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "NiagaraEmitter.h"

#define UE_API NIAGARAEDITOR_API

class FText;

/** An emitter asset's versions, as its version panel edits them, and the parent it inherits from, as its Parent menu sets and removes it. */
namespace UE::Niagara::AssetOperations
{
	/** Whether EnableEmitterVersioning would turn versioning on for Emitter: one without it. */
	bool CanEnableEmitterVersioning(const UNiagaraEmitter& Emitter, FText& OutReason);

	/** Turns versioning on, exposing the emitter's only version, 1.0. False, with nothing changed and OutReason saying why, when CanEnableEmitterVersioning refuses it. */
	bool EnableEmitterVersioning(UNiagaraEmitter& Emitter, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether AddEmitterVersion would add Major.Minor: versioning must be on, Major at least 1, the version neither 1.0 nor one the emitter has, and a valid VersionId not one of its version ids. */
	bool CanAddEmitterVersion(const UNiagaraEmitter& Emitter, int32 Major, int32 Minor, const FGuid& VersionId, FText& OutReason);

	/** Adds Major.Minor as a copy of the latest version before it, unexposed, with id VersionId or a new one. Invalid, with nothing changed and OutReason saying why, when refused. */
	UE_API FGuid AddEmitterVersion(UNiagaraEmitter& Emitter, int32 Major, int32 Minor, const FGuid& VersionId = FGuid(), FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether ExposeEmitterVersion would expose Version: one of the emitter's, other than the exposed one, with versioning on. */
	bool CanExposeEmitterVersion(const UNiagaraEmitter& Emitter, const FGuid& Version, FText& OutReason);

	/** Exposes Version, the one a new emitter uses, and shows it in the version selector. False, with nothing changed and OutReason saying why, when CanExposeEmitterVersion refuses it. */
	bool ExposeEmitterVersion(UNiagaraEmitter& Emitter, const FGuid& Version, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether DeleteEmitterVersion would delete Version: one of the emitter's other than 1.0 and the exposed one. */
	bool CanDeleteEmitterVersion(const UNiagaraEmitter& Emitter, const FGuid& Version, FText& OutReason);

	/** Deletes Version and its data; what still inherits from it is left to the emitter's version fix-ups. False, with nothing changed and OutReason saying why, when CanDeleteEmitterVersion refuses it. */
	bool DeleteEmitterVersion(UNiagaraEmitter& Emitter, const FGuid& Version, FText* OutReason = nullptr, bool bShouldTransact = true);

	/**
	 * Whether SetEmitterParent would have Emitter inherit from NewParent: Emitter must have the version, and NewParent must be a version of an emitter asset other than Emitter that does
	 * not itself inherit from Emitter. When Emitter is an editor's copy of an asset, which saving writes over the asset, pass that asset as EditedAsset so it cannot become its own ancestor.
	 */
	bool CanSetEmitterParent(const FVersionedNiagaraEmitter& Emitter, const FVersionedNiagaraEmitter& NewParent, FText& OutReason, const UNiagaraEmitter* EditedAsset = nullptr);

	/**
	 * Has Emitter inherit from NewParent and merges the parent's changes into it, as Niagara does after a parent changes: what Emitter matches in the parent, by module id and usage id,
	 * becomes inherited and the rest stays its own. Returns whether the merge succeeded, with its results in OutMergeResults. False, with nothing changed, when CanSetEmitterParent refuses
	 * it; false, with the parent set, when the merge fails. OutReason says why in both cases. EditedAsset is as for CanSetEmitterParent.
	 */
	UE_API bool SetEmitterParent(const FVersionedNiagaraEmitter& Emitter, const FVersionedNiagaraEmitter& NewParent, const UNiagaraEmitter* EditedAsset = nullptr, FText* OutReason = nullptr, TArray<INiagaraMergeManager::FMergeEmitterResults>* OutMergeResults = nullptr, bool bShouldTransact = true);

	/** Stops Emitter inheriting, keeping what it inherited as its own. False, with nothing changed and OutReason saying why, for a version that does not exist or has no parent. */
	bool RemoveEmitterParent(const FVersionedNiagaraEmitter& Emitter, FText* OutReason = nullptr, bool bShouldTransact = true);
}

#undef UE_API
