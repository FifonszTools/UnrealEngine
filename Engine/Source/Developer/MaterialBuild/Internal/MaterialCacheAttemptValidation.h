// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

#if WITH_EDITOR
#include "MaterialShared.h"
#endif

#define UE_API MATERIALBUILD_API

class FMaterial;
class FMaterialShaderMapId;
class UMaterial;
class UMaterialInterface;

/**
 * Detects a delayed material cache attempt whose source inputs changed since it began, independently of the owner
 * remembering to cancel it. Snapshots and hashes the inputs the shader map id is built from (parent chain, static
 * parameters, base property overrides, base material StateId, function and collection identities and StateIds);
 * IsValid rehashes them and only records the details to name a difference when the hash does not match.
 *
 * It does not hash graph contents: edits that keep the base material's StateId are not detected, like by the shader map id.
 */
class FMaterialCacheAttemptValidation
{
public:
	// Exported for Engine's material cache tests only; the cache path itself runs in this module.
	UE_API FMaterialCacheAttemptValidation(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId);
	UE_API ~FMaterialCacheAttemptValidation();

	UE_API bool IsValid(const FMaterial& Material, FString& OutReason) const;

	UMaterialInterface* GetOwner() const;
	UMaterial* GetBaseMaterial() const;
	const FGuid& GetBaseMaterialStateId() const;

private:
	struct FState;
	TUniquePtr<FState> State;
};

#if WITH_EDITOR
/**
 * A shader cache begun by FMaterial::BeginCacheShaders: pending in FMaterial::PendingCacheAttempt until FinishCacheShaders
 * takes it off the material and runs its completion, so a nested BeginCacheShaders can begin a newer attempt meanwhile.
 */
struct FMaterialCacheAttempt
{
	/** The full shader map DDC load, if one was begun. */
	TSharedPtr<FMaterialShaderMap::FAsyncLoadContext> Pending;
	/** The second half of BeginCacheShaders. */
	TUniqueFunction<bool (TSharedPtr<FMaterialShaderMap::FAsyncLoadContext>)> Completion;
	/** Only set for attempts FMaterialAsyncCacheTracker leaves pending (see BeginPendingTranslationLookup) while r.Material.AsyncCacheValidation is on. */
	TUniquePtr<FMaterialCacheAttemptValidation> Validation;
	/**
	 * FMaterialAsyncCacheTracker::GetEditGeneration when Validation last passed while the attempt was running. Later checks on the
	 * same FinishCacheShaders stack skip rehashing the inputs until an edit is observed.
	 */
	uint64 ValidatedEditGeneration = 0;
	/** Set when the attempt is cancelled, superseded or rejected while running: the rest of its completion must not publish anything. */
	bool bRejected = false;
};
#endif

#undef UE_API
