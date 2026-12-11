// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Layout/Visibility.h"
#include "NiagaraUIComponent.h"
#include "NiagaraUIPreviewSettings.h"
#include "Templates/UniquePtr.h"
#include "Types/SlateStructs.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FPreviewScene;
class IStructureDetailsView;
class SBorder;
class SNiagaraUIWidget;
class UNiagaraSystem;
struct FPropertyChangedEvent;
struct FSlateBrush;

/** Plays the edited system in its own UI component, the way the UMG designer previews a Niagara UI Widget. */
class SNiagaraUIPreviewTab : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SNiagaraUIPreviewTab) {}
	SLATE_END_ARGS()

	SNiagaraUIPreviewTab();
	virtual ~SNiagaraUIPreviewTab() override;

	void Construct(const FArguments& InArgs, UNiagaraSystem& InSystem);

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** Whether any emitter of the system has a UI renderer. */
	static bool HasUIRenderers(const UNiagaraSystem& System);

private:
	void ApplySettings();
	void DestroyComponent();
	void OnFinishedChangingProperties(const FPropertyChangedEvent& PropertyChangedEvent);

	FReply OnPlayPauseClicked();
	FReply OnRestartClicked();
	const FSlateBrush* GetPlayPauseBrush() const;
	FText GetPlayPauseTooltip() const;
	EVisibility GetMessageVisibility() const;
	FText GetMessageText() const;
	FOptionalSize GetPreviewWidth() const;
	FOptionalSize GetPreviewHeight() const;

	TWeakObjectPtr<UNiagaraSystem> WeakSystem;
	TUniquePtr<FPreviewScene> PreviewScene;
	TStrongObjectPtr<UNiagaraUIComponent> Component;
	FNiagaraUIPreviewSettings Settings;
	bool bPaused = false;

	TSharedPtr<IStructureDetailsView> DetailsView;
	TSharedPtr<SBorder> PreviewBorder;
	TSharedPtr<SNiagaraUIWidget> PreviewWidget;
};
