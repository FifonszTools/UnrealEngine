// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SNiagaraUIPreviewTab.h"

#include "DetailsViewArgs.h"
#include "IStructureDetailsView.h"
#include "Modules/ModuleManager.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "NiagaraUIComponent.h"
#include "NiagaraUIRendererProperties.h"
#include "PreviewScene.h"
#include "PropertyEditorModule.h"
#include "SNiagaraUIWidget.h"
#include "Styling/AppStyle.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SNiagaraUIPreviewTab"

namespace SNiagaraUIPreviewTabPrivate
{
	static bool HasGpuEmitterWithUIRenderer(const UNiagaraSystem& System)
	{
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* EmitterData = Handle.GetIsEnabled() ? Handle.GetEmitterData() : nullptr;
			if (EmitterData == nullptr || EmitterData->SimTarget != ENiagaraSimTarget::GPUComputeSim)
			{
				continue;
			}
			for (const UNiagaraRendererProperties* Renderer : EmitterData->GetRenderers())
			{
				if (Renderer && Renderer->GetIsEnabled() && Renderer->IsA<UNiagaraUIRendererProperties>())
				{
					return true;
				}
			}
		}
		return false;
	}
}

SNiagaraUIPreviewTab::SNiagaraUIPreviewTab() = default;

void SNiagaraUIPreviewTab::Construct(const FArguments& InArgs, UNiagaraSystem& InSystem)
{
	WeakSystem = &InSystem;
	const FNiagaraUIPreviewSettings* Saved = InSystem.HasAnyFlags(RF_Transient) ? nullptr : GetDefault<UNiagaraUIPreviewUserSettings>()->PerSystemSettings.Find(FSoftObjectPath(&InSystem));
	if (Saved)
	{
		Settings = *Saved;
	}

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	FDetailsViewArgs ViewArgs;
	ViewArgs.bAllowSearch = false;
	ViewArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	FStructureDetailsViewArgs StructureViewArgs;
	TSharedRef<FStructOnScope> StructData = MakeShared<FStructOnScope>(FNiagaraUIPreviewSettings::StaticStruct(), reinterpret_cast<uint8*>(&Settings));
	DetailsView = PropertyEditorModule.CreateStructureDetailView(ViewArgs, StructureViewArgs, StructData);
	DetailsView->GetOnFinishedChangingPropertiesDelegate().AddSP(this, &SNiagaraUIPreviewTab::OnFinishedChangingProperties);

	// Own scene because the system editor's preview component only gets a world once its viewport tab spawns.
	PreviewScene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false).SetTransactional(false));
	Component.Reset(NewObject<UNiagaraUIComponent>(GetTransientPackage()));
	Component->SetAsset(&InSystem);
	PreviewScene->AddComponent(Component.Get(), FTransform::Identity);

	PreviewWidget = SNew(SNiagaraUIWidget);
	PreviewWidget->SetNiagaraComponent(Component.Get());

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f)
			[
				SNullWidget::NullWidget
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 0, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton").ContentPadding(FMargin(4, 2))
				.ToolTipText(LOCTEXT("RestartTooltip", "Restart the preview system."))
				.OnClicked(this, &SNiagaraUIPreviewTab::OnRestartClicked)
				[
					SNew(SImage).Image(FAppStyle::Get().GetBrush("Icons.Refresh"))
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 0, 0)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton").ContentPadding(FMargin(4, 2))
				.ToolTipText(this, &SNiagaraUIPreviewTab::GetPlayPauseTooltip)
				.OnClicked(this, &SNiagaraUIPreviewTab::OnPlayPauseClicked)
				[
					SNew(SImage).Image(this, &SNiagaraUIPreviewTab::GetPlayPauseBrush)
				]
			]
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SNew(SSplitter).Orientation(Orient_Vertical)
			+ SSplitter::Slot().Value(0.7f)
			[
				SNew(SOverlay)
				+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(4.0f)
				[
					SNew(SScaleBox).Stretch(EStretch::ScaleToFit).StretchDirection(EStretchDirection::DownOnly)
					[
						SNew(SBox).WidthOverride(this, &SNiagaraUIPreviewTab::GetPreviewWidth).HeightOverride(this, &SNiagaraUIPreviewTab::GetPreviewHeight)
						[
							SAssignNew(PreviewBorder, SBorder).BorderImage(FAppStyle::Get().GetBrush("WhiteBrush")).Padding(0.0f)
							[
								PreviewWidget.ToSharedRef()
							]
						]
					]
				]
				+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Top).Padding(8.0f)
				[
					SNew(STextBlock).Text(this, &SNiagaraUIPreviewTab::GetMessageText).Visibility(this, &SNiagaraUIPreviewTab::GetMessageVisibility).AutoWrapText(true)
				]
			]
			+ SSplitter::Slot().Value(0.3f)
			[
				DetailsView->GetWidget().ToSharedRef()
			]
		]
	];

	ApplySettings();
}

SNiagaraUIPreviewTab::~SNiagaraUIPreviewTab()
{
	DestroyComponent();
}

void SNiagaraUIPreviewTab::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	if (!Component.IsValid())
	{
		return;
	}
	// Activation clears the component's pause, so reapply it after a reset, recompile or delayed activation.
	if (bPaused && Component->IsActive() && !Component->IsPaused())
	{
		Component->SetPaused(true);
	}
	if (Settings.bLoop && Component->IsComplete())
	{
		Component->ReinitializeSystem();
	}
}

bool SNiagaraUIPreviewTab::HasUIRenderers(const UNiagaraSystem& System)
{
	for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
	{
		const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
		if (EmitterData == nullptr)
		{
			continue;
		}
		for (const UNiagaraRendererProperties* Renderer : EmitterData->GetRenderers())
		{
			if (Renderer && Renderer->IsA<UNiagaraUIRendererProperties>())
			{
				return true;
			}
		}
	}
	return false;
}

void SNiagaraUIPreviewTab::ApplySettings()
{
	PreviewWidget->SetDesiredSize(Settings.PreviewSize);
	PreviewWidget->SetWorldToScreenScale(Settings.WorldToScreenScale);
	PreviewWidget->SetWorldToScreenPlane(Settings.WorldToScreenPlane);
	PreviewWidget->SetHorizontalAlignment(Settings.HorizontalAlignment);
	PreviewWidget->SetVerticalAlignment(Settings.VerticalAlignment);
	PreviewBorder->SetBorderBackgroundColor(Settings.BackgroundColor);
	PreviewBorder->SetClipping(Settings.bClipToBounds ? EWidgetClipping::ClipToBounds : EWidgetClipping::Inherit);
}

void SNiagaraUIPreviewTab::DestroyComponent()
{
	if (Component.IsValid())
	{
		PreviewScene->RemoveComponent(Component.Get());
		Component->DestroyComponent();
		Component.Reset();
	}
	if (PreviewWidget.IsValid())
	{
		PreviewWidget->SetNiagaraComponent(nullptr);
	}
}

void SNiagaraUIPreviewTab::OnFinishedChangingProperties(const FPropertyChangedEvent& PropertyChangedEvent)
{
	ApplySettings();

	// The emitter editor previews through a transient system whose path changes every session.
	UNiagaraSystem* System = WeakSystem.Get();
	if (System && !System->HasAnyFlags(RF_Transient))
	{
		UNiagaraUIPreviewUserSettings* UserSettings = GetMutableDefault<UNiagaraUIPreviewUserSettings>();
		UserSettings->PerSystemSettings.Add(FSoftObjectPath(System), Settings);
		UserSettings->SaveConfig();
	}
}

FReply SNiagaraUIPreviewTab::OnPlayPauseClicked()
{
	bPaused = !bPaused;
	if (Component.IsValid())
	{
		Component->SetPaused(bPaused);
	}
	return FReply::Handled();
}

FReply SNiagaraUIPreviewTab::OnRestartClicked()
{
	bPaused = false;
	if (Component.IsValid())
	{
		Component->SetPaused(false);
		Component->ReinitializeSystem();
	}
	return FReply::Handled();
}

const FSlateBrush* SNiagaraUIPreviewTab::GetPlayPauseBrush() const
{
	return FAppStyle::Get().GetBrush(bPaused ? "GenericPlay" : "GenericPause");
}

FText SNiagaraUIPreviewTab::GetPlayPauseTooltip() const
{
	return bPaused ? LOCTEXT("PlayTooltip", "Resume the UI preview.") : LOCTEXT("PauseTooltip", "Pause the UI preview.");
}

EVisibility SNiagaraUIPreviewTab::GetMessageVisibility() const
{
	return GetMessageText().IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible;
}

FText SNiagaraUIPreviewTab::GetMessageText() const
{
	using namespace SNiagaraUIPreviewTabPrivate;

	const UNiagaraSystem* System = WeakSystem.Get();
	if (System == nullptr || !Component.IsValid())
	{
		return LOCTEXT("NoPreview", "The preview is not available.");
	}
	if (!HasUIRenderers(*System))
	{
		return LOCTEXT("NoUIRenderers", "This system has no UI renderers. Add a UI Sprite or UI Ribbon renderer to a CPU emitter.");
	}
	if (HasGpuEmitterWithUIRenderer(*System))
	{
		return LOCTEXT("GpuEmitter", "UI renderers on GPU emitters draw nothing. Set Sim Target to CPUSim.");
	}
	return FText::GetEmpty();
}

FOptionalSize SNiagaraUIPreviewTab::GetPreviewWidth() const
{
	return Settings.PreviewSize.X;
}

FOptionalSize SNiagaraUIPreviewTab::GetPreviewHeight() const
{
	return Settings.PreviewSize.Y;
}

#undef LOCTEXT_NAMESPACE
