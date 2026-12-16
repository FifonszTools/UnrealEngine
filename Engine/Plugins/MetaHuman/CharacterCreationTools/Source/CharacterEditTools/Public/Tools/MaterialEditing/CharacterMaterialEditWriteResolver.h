// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Core
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"

// CoreUObject
#include "UObject/WeakObjectPtr.h"

// CharacterEditTools
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"

#define UE_API CHARACTEREDITTOOLS_API

class UMaterialInstanceDynamic;

/**
 * Decides what lands on the slot materials from the writes of every writer (FCharacterMaterialEditWrite): per slot parameter of a
 * storage type the highest priority wins, of equal ones the last. Writes the slot restrictions refuse are dropped. A parameter
 * nobody writes any more gets the parent material's value back.
 *
 * It remembers what it wrote on each slot material, so resolving again writes (and loads) only the values that changed and leaves
 * the others alone. A slot that holds another material since (slot materials rebuilt, baked) gets every value again, and the
 * parameters the writers declare but none writes are restored, since the new material may inherit overrides.
 */
class FCharacterMaterialEditWriteResolver
{
public:
	/**
	 * Writes the winners of InWrites onto InTargets' materials, skipping the values they already got from this resolver, and
	 * restores the parameters this resolver wrote before that no write sets now. On a slot material this resolver has not written
	 * yet, each of InRestoreTargets no write sets is restored too. Returns what changed, for the log.
	 */
	UE_API FString Resolve(
		TConstArrayView<FCharacterMaterialEditWrite> InWrites,
		TConstArrayView<FCharacterMaterialEditTarget> InTargets,
		TConstArrayView<FCharacterMaterialEditParameterTarget> InRestoreTargets);

	/** Forgets what was written; the next Resolve writes every value. */
	UE_API void Reset();

	/**
	 * Writes the winners of InWrites onto InTargets' materials, and restores each of InRestoreTargets no write sets: for hosts
	 * that apply once, without a resolver that remembers.
	 */
	static UE_API void ResolveOnce(
		TConstArrayView<FCharacterMaterialEditWrite> InWrites,
		TConstArrayView<FCharacterMaterialEditTarget> InTargets,
		TConstArrayView<FCharacterMaterialEditParameterTarget> InRestoreTargets);

	/** The winning write of each key in InWrites, in the order the keys first appear. Writes InTargets refuse are dropped. */
	static UE_API TArray<FCharacterMaterialEditWrite> SelectWinners(
		TConstArrayView<FCharacterMaterialEditWrite> InWrites,
		TConstArrayView<FCharacterMaterialEditTarget> InTargets);

private:
	/** What this resolver last wrote on the material of one slot. */
	struct FSlotRecord
	{
		FCharacterMaterialMeshSlot Slot;
		TWeakObjectPtr<UMaterialInstanceDynamic> Material;
		TMap<FCharacterMaterialEditWriteKey, FCharacterMaterialEditWrite> Writes;
	};

	TArray<FSlotRecord> SlotRecords;
};

#undef UE_API
