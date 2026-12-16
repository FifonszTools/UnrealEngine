// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// CoreUObject
#include "UObject/Interface.h"

#include "ICharacterAnimationPreviewTarget.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UIKRetargeter;
class URigMapperDefinition;
class USkeletalMeshComponent;

UINTERFACE(MinimalAPI, BlueprintType, meta = (DisplayName = "Character Animation Preview Target"))
class UCharacterAnimationPreviewTarget : public UInterface
{
	GENERATED_BODY()
};

/**
 * Host-owned adapter. Clear the tool's target before destroying the adapter or its character.
 * Detach the preview world or call Shutdown before world teardown so binding references are cleared
 * before the world's source actor is destroyed. The host must not independently destroy the source.
 * Implementable in C++ (the _Implementation overrides) or Blueprint; always call through Execute_.
 */
class ICharacterAnimationPreviewTarget
{
	GENERATED_BODY()

public:
	/** Bound only while an animation is loaded. The source and retargeter remain valid until ClearAnimationPreviewSource is called. */
	UFUNCTION(BlueprintNativeEvent, Category = "CharacterEdit|Animation Preview")
	UE_API void SetAnimationPreviewSource(USkeletalMeshComponent* InSource, UIKRetargeter* InRetargeter);

	UFUNCTION(BlueprintNativeEvent, Category = "CharacterEdit|Animation Preview")
	UE_API void ClearAnimationPreviewSource();

	/** Updates the RigMapper definition applied to the target's face post-process AnimBP (null = passthrough). */
	UFUNCTION(BlueprintNativeEvent, Category = "CharacterEdit|Animation Preview")
	UE_API void SetFaceRigMapperDefinition(URigMapperDefinition* InDefinition);
};

#undef UE_API
