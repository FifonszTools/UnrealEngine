// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StatusBarSubsystem.h"
#include "Toolkits/BaseToolkit.h"

class SGaussianSplatEditorModePanel;

/** Toolkit of the Gaussian splat editor mode: the selection tool palette, the mode panel and status bar tool messages */
class FGaussianSplatEditorModeToolkit : public FModeToolkit
{
public:
	virtual ~FGaussianSplatEditorModeToolkit() override;

	//~ Begin FModeToolkit interface
public:
	virtual void Init(const TSharedPtr<IToolkitHost>& InitToolkitHost, TWeakObjectPtr<UEdMode> InOwningMode) override;
	virtual FName GetToolkitFName() const override;
	virtual FText GetBaseToolkitName() const override;
	virtual void GetToolPaletteNames(TArray<FName>& PaletteNames) const override;
	virtual FText GetToolPaletteDisplayName(FName Palette) const override;
	virtual FText GetActiveToolDisplayName() const override;
	virtual FText GetActiveToolMessage() const override;
	virtual TSharedPtr<SWidget> GetInlineContent() const override;
protected:
	virtual TSharedRef<SWidget> CreatePaletteWidget(TSharedPtr<FUICommandList> InCommandList, FName InToolbarCustomizationName, FName InPaletteName) override;
	//~ End FModeToolkit interface

private:
	/** Replaces the tool message shown in the editor's status bar. */
	void SetActiveToolMessage(const FText& Message);

	TSharedPtr<SGaussianSplatEditorModePanel> ModePanel;
	FStatusBarMessageHandle ActiveToolMessageHandle;
	FText ActiveToolMessage;
};
