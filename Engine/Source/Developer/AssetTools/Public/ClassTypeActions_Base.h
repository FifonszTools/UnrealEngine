// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SWidget.h"
#include "IClassTypeActions.h"

struct FAssetData;

/** A base class for all ClassTypeActions. Provides helper functions useful for many types. Deriving from this class is optional. */
class FClassTypeActions_Base : public IClassTypeActions
{
public:
	// Begin IClassTypeActions implementation
	virtual TSharedPtr<class SWidget> GetThumbnailOverlay(const FAssetData& AssetData) const override
	{
		return nullptr;
	}

	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override
	{
		return EAssetCommandResult::Unhandled;
	}

	virtual void CustomizeAssetContextMenu(FToolMenuSection& Section, const FAssetData& AssetData) const override
	{
	}

	UE_INTERNAL_OVERRIDE
	virtual FText GetAssetItemDisplayName(const FAssetData& AssetData) const override
	{
		return FText::GetEmpty();
	}
	// End IClassTypeActions implementation
};
