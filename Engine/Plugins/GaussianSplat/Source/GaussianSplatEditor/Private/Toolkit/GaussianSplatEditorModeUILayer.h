// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Toolkits/AssetEditorModeUILayer.h"

/** Hosts the editor mode toolkit's panel in the Gaussian splat asset editor's mode tab */
class FGaussianSplatEditorModeUILayer : public FAssetEditorModeUILayer
{
public:
	FGaussianSplatEditorModeUILayer(const IToolkitHost* InToolkitHost, const TSharedRef<FWorkspaceItem>& InMenuCategory);

	//~ Begin FAssetEditorModeUILayer interface
	virtual void OnToolkitHostingStarted(const TSharedRef<IToolkit>& Toolkit) override;
	virtual void OnToolkitHostingFinished(const TSharedRef<IToolkit>& Toolkit) override;
	virtual TSharedPtr<FWorkspaceItem> GetModeMenuCategory() const override;
	//~ End FAssetEditorModeUILayer interface

private:
	/** The asset editor's workspace menu category, which lists the mode tab. */
	TSharedRef<FWorkspaceItem> MenuCategory;
};
