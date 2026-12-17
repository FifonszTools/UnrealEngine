// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Subsystems/EditorAssetSubsystem.h"

#include "EditorAssetSaveTagsTestObjects.generated.h"

UCLASS(HideDropdown, NotBlueprintable)
class UEditorAssetSaveTagsTestAsset : public UObject
{
	GENERATED_BODY()
};

UCLASS(HideDropdown, NotBlueprintable)
class UEditorAssetSaveTagsTestSubAsset : public UEditorAssetSaveTagsTestAsset
{
	GENERATED_BODY()
};

UCLASS(HideDropdown, NotBlueprintable)
class UEditorAssetSaveTagsTestOtherAsset : public UObject
{
	GENERATED_BODY()
};

UCLASS(HideDropdown, NotBlueprintable)
class UEditorAssetSaveTagsTestCallback : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	FEditorAssetAddSaveTags GetAddSaveTags(UObject* Asset);

	TMap<FName, FString> TagsToReturn;
	TArray<TWeakObjectPtr<UObject>> CalledFor;
	TFunction<void()> OnCalled;
};
