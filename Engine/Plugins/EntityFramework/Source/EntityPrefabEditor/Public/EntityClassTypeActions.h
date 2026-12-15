// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IClassTypeActions.h"

#define UE_API ENTITYPREFABEDITOR_API

/**
 * Registered against the native entity class so that any BPGC derived from it (cooked prefabs)
 * can run custom behavior without changing the generic compiled Blueprint class.
 * UAssetDefinition_BlueprintGeneratedClass and UAssetDefinition_EntityPrefab both resolve this via
 * GetClassTypeActions, which walks the asset's NativeParentClassPath/ParentClassPath tags up to
 * verse::entity, but this class only handles the BPGC case. A regular UEntityPrefab resolves to the
 * same actions but safely falls back to UAssetDefinition_EntityPrefab instead.
 */
class FEntityClassTypeActions : public IClassTypeActions
{
public:
	UE_INTERNAL UE_API virtual UClass* GetSupportedClass() const override;
	UE_INTERNAL UE_API virtual TSharedPtr<SWidget> GetThumbnailOverlay(const FAssetData& AssetData) const override;
	UE_INTERNAL UE_API virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override;
	UE_INTERNAL UE_API virtual void CustomizeAssetContextMenu(FToolMenuSection& Section, const FAssetData& AssetData) const override;
	UE_INTERNAL UE_API virtual FText GetAssetItemDisplayName(const FAssetData& AssetData) const override;
};

#undef UE_API
