// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Toolkits/IToolkitHost.h"
#include "Toolkits/AssetEditorToolkit.h"

class UGaussianSplat;
class UGaussianSplatEditorEdMode;
class FGaussianSplatEditorModeUILayer;
class FGaussianSplatEditorViewModel;

// Editor for Gaussian Splats, rendered by the Gaussian Splat renderer
class FGaussianSplatEditorToolkit : public FAssetEditorToolkit
{
public:
	virtual void RegisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager) override;

	void Initialize(const EToolkitMode::Type Mode, const TSharedPtr<class IToolkitHost>& InitToolkitHost, UGaussianSplat* Asset);

	// BEGIN: IToolkit Interface
	virtual FName GetToolkitFName() const override;
	virtual FText GetBaseToolkitName() const override;
	virtual FString GetWorldCentricTabPrefix() const override;
	virtual FLinearColor GetWorldCentricTabColorScale() const override;
	// END: IToolkit Interface

	//~ Begin FAssetEditorToolkit Interface
public:
	virtual void OnToolkitHostingStarted(const TSharedRef<IToolkit>& Toolkit) override;
	virtual void OnToolkitHostingFinished(const TSharedRef<IToolkit>& Toolkit) override;
	
protected:
	virtual bool OnRequestClose(EAssetEditorCloseReason InCloseReason) override;
	virtual void SaveAsset_Execute() override;
	virtual void SaveAssetAs_Execute() override;
	//~ End FAssetEditorToolkit Interface

protected:
	/** The workspace menu category of this toolkit */
	TSharedPtr<FWorkspaceItem> WorkspaceMenuCategory;	

private:
	TSharedRef<SDockTab> SpawnTab_Viewport(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnTab_Details(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnTab_PreviewSettings(const FSpawnTabArgs& Args);

	/** Returns the active splat editor mode, or null if it is not active. */
	UGaussianSplatEditorEdMode* GetSplatMode() const;

	/**
	 * If visibility changes are pending and the editor is attended, asks whether to apply them and applies them on Yes.
	 * Message is formatted with the pending count as {0} and the asset name as {1}. Returns false if the user cancels.
	 */
	bool PromptToApplyPendingChanges(const FText& Message) const;

private:
	TSharedPtr<FGaussianSplatEditorViewModel>	ViewModel;

	/** Hosts the editor mode's panel tab */
	TSharedPtr<FGaussianSplatEditorModeUILayer>	ModeUILayer;
};
