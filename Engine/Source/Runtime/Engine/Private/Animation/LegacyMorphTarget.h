// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MorphTarget.h"
#include "UObject/Object.h"

#include "LegacyMorphTarget.generated.h"

/**
 * Legacy UObject class retained solely so old uncooked packages containing UMorphTarget exports can load and migrate
 * their morph deltas onto FSkeletalMeshLODModel during USkeletalMesh::BeginPostLoadInternal.
 */
UCLASS(hidecategories=Object, NotBlueprintable, HideDropdown)
class UMorphTarget
	: public UObject
{
	GENERATED_UCLASS_BODY()

public:
	virtual void Serialize(FArchive& Ar) override;

#if WITH_EDITORONLY_DATA
	static void DeclareCustomVersions(FArchive& Ar, const UClass* SpecificSubclass);

	TArray<FMorphTargetLODModel>& GetLegacyLoadedMorphLODModels()
	{
		return LegacyLoadedMorphLODModels;
	}

private:
	/** Transient load staging populated only when deserializing legacy uncooked UMorphTarget exports. */
	TArray<FMorphTargetLODModel> LegacyLoadedMorphLODModels;
#endif
};

#if !WITH_EDITORONLY_DATA
static_assert(sizeof(UMorphTarget) == sizeof(UObject), "UMorphTarget must carry no runtime data in cooked builds.");
#endif
