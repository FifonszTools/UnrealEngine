// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetDefinition.h"
#include "CoreMinimal.h"
#include "Widgets/SWidget.h"

struct FToolMenuSection;

/** ClassTypeActions provide actions and other information about asset types that host classes */
class IClassTypeActions : public TSharedFromThis<IClassTypeActions>
{
public:
	/** Virtual destructor */
	virtual ~IClassTypeActions()= default;

	/** Checks to see if the specified object is handled by this type. */
	virtual UClass* GetSupportedClass() const = 0;

	/** Optionally returns a custom widget to overlay on top of this assets' thumbnail */
	virtual TSharedPtr<class SWidget> GetThumbnailOverlay(const struct FAssetData& AssetData) const = 0;

	/** Optionally opens the asset itself instead of the host asset definition's default behavior. Return Unhandled to leave the host's behavior in place. */
	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const = 0;

	/** Optionally customizes the asset context menu built for classes derived from this type. Add, remove, or modify entries the host asset definition already added. */
	virtual void CustomizeAssetContextMenu(FToolMenuSection& Section, const FAssetData& AssetData) const = 0;

	/**
	 * Optionally returns the name the Content Browser shows instead of the asset name. Can run off the game thread, so only read from AssetData.
	 * Avoid overriding this when at all possible, see UAssetDefinition::GetAssetItemDisplayName.
	 */
	UE_INTERNAL virtual FText GetAssetItemDisplayName(const FAssetData& AssetData) const = 0;
};
