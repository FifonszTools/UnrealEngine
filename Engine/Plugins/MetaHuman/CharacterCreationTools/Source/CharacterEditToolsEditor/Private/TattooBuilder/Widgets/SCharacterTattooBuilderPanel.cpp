// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TattooBuilder/Widgets/SCharacterTattooBuilderPanel.h"

#include "Editor.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Framework/Commands/UICommandList.h"
#include "Misc/ConfigCacheIni.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "TattooBuilder/CharacterTattooBuilderViewModel.h"
#include "TattooBuilder/Widgets/SCharacterTattooBuilderLayerStack.h"
#include "TattooBuilder/Widgets/SCharacterTattooBuilderGallery.h"
#include "Tools/TattooBuilder/CharacterEditTattooBuilderTool.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SCharacterTattooBuilderPanel"

DEFINE_LOG_CATEGORY_STATIC(LogCharacterTattooBuilderPanel, Log, All);

const TCHAR* SCharacterTattooBuilderPanel::AutoUpdateSection = TEXT("TattooBuilder");
const TCHAR* SCharacterTattooBuilderPanel::AutoUpdateKey = TEXT("AutoUpdate");

void SCharacterTattooBuilderPanel::Construct(const FArguments& InArgs)
{
	Context = UE::CharacterEditToolsEditor::Tattoo::UIFactory::Complete(InArgs._Context);
	UCharacterEditTattooBuilderTool* Tool = Context.Model.Get();
	if (!Tool || !Context.ViewModel.IsValid())
	{
		ChildSlot
		[
			SNew(STextBlock).Margin(8.f).AutoWrapText(true).Text(LOCTEXT("NoModel", "The tattoo tool is not available for this character."))
		];
		return;
	}

	// Per-user Auto update: the session option lives on the model, which scripts drive too, so the panel restores the
	// user's last choice only in interactive sessions and says so in the log (and the status line shows "Out of date").
	bool bAutoUpdate = true;
	const bool bInteractive = !FApp::IsUnattended() && !GIsAutomationTesting && !IsRunningCommandlet();
	if (bInteractive && GConfig && GConfig->GetBool(AutoUpdateSection, AutoUpdateKey, bAutoUpdate, GEditorPerProjectIni) && bAutoUpdate != Tool->IsAutoUpdate())
	{
		UE_LOGF(LogCharacterTattooBuilderPanel, Display, "Tattoo builder: auto update %ls by the per-user panel option ([%ls] %ls in %ls); maps update on Update (RequestUpdate)%ls",
			bAutoUpdate ? TEXT("on") : TEXT("off"), AutoUpdateSection, AutoUpdateKey, *FPaths::GetCleanFilename(GEditorPerProjectIni),
			bAutoUpdate ? TEXT(" and after every edit") : TEXT(" only"));
		Tool->SetAutoUpdate(bAutoUpdate);
	}
	CommittedHandle = Tool->OnCommitted.AddSP(this, &SCharacterTattooBuilderPanel::HandleModelCommitted);
	CommandList = MakeShared<FUICommandList>();
	Context.ViewModel->MapLayerCommands(CommandList.ToSharedRef());

	const FSlateFontInfo SmallFont = FAppStyle::GetFontStyle(TEXT("SmallFont"));

	const TSharedRef<SVerticalBox> Lower = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
		[
			SAssignNew(LayerStack, SCharacterTattooBuilderLayerStack)
			.Model(Context.Model)
			.ViewModel(Context.ViewModel)
		];
	if (Context.LayerDetails.IsValid())
	{
		// Collapsible, so a narrow or short left panel can give its height to the stack and the gallery.
		Lower->AddSlot().AutoHeight().Padding(0.f, 4.f)
		[
			SAssignNew(SelectedLayerArea, SExpandableArea)
			.Visibility_Lambda([this]()
				{
					const UCharacterEditTattooBuilderTool* Model = Context.Model.Get();
					FCharacterTattooBuilderLayer Selected;
					return Model && Model->GetLayer(Model->GetSelectedLayer(), Selected) ? EVisibility::Visible : EVisibility::Collapsed;
				})
			.InitiallyCollapsed(false)
			.BorderImage(FAppStyle::GetBrush(TEXT("NoBorder")))
			.HeaderPadding(FMargin(4.f, 2.f))
			.Padding(0.f)
			.HeaderContent()
			[
				SNew(STextBlock).Font(FAppStyle::GetFontStyle(TEXT("NormalFontBold"))).Text(LOCTEXT("SelectedLayer", "Selected layer"))
			]
			.BodyContent()
			[
				Context.LayerDetails.ToSharedRef()
			]
		];
	}
	Lower->AddSlot().AutoHeight().Padding(0.f, 4.f)
	[
		SAssignNew(Gallery, SCharacterTattooBuilderGallery)
		.Model(Context.Model)
		.ViewModel(Context.ViewModel)
	];

	// Minimum panel width while the tool is active (config Viewport.PanelMinWidth, left-panel placement): a narrower host scrolls the
	// panel horizontally instead of squeezing the stack and the gallery into an unusable column.
	const UCharacterTattooBuilderConfig* PanelConfig = Tool->GetConfig();
	const float PanelMinWidth = PanelConfig && Context.CanvasPlacement == ECharacterTattooBuilderCanvasPlacement::LeftPanel
		? FMath::Max(0.f, PanelConfig->Viewport.PanelMinWidth) : 0.f;
	const TSharedRef<SWidget> Root = SNew(SBorder)
		.Padding(0.f)
		.BorderImage(FAppStyle::GetBrush(TEXT("WhiteBrush")))
		.BorderBackgroundColor(FStyleColors::Panel)
		[
			SNew(SVerticalBox)
			// Status line + Auto update.
			+ SVerticalBox::Slot().AutoHeight().Padding(6.f, 4.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock)
						.Font(SmallFont)
						.AutoWrapText(true)
						.Text(this, &SCharacterTattooBuilderPanel::GetStatusText)
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock)
						.Font(SmallFont)
						.AutoWrapText(true)
						.ColorAndOpacity(FStyleColors::Warning)
						.Visibility_Lambda([this]()
						{
							return Context.ViewModel->GetLastError().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
						})
						.Text_Lambda([this]()
						{
							return Context.ViewModel->GetLastError();
						})
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f, 0.f, 0.f)
				[
					SNew(SButton)
					.ToolTipText(LOCTEXT("UpdateTip", "Update the character's tattoo maps to the current layers (auto update is off)"))
					.Visibility_Lambda([this]()
						{
							const UCharacterEditTattooBuilderTool* Tool = Context.Model.Get();
							return Tool && !Tool->IsAutoUpdate() ? EVisibility::Visible : EVisibility::Collapsed;
						})
					.IsEnabled_Lambda([this]()
					{
						return IsOutOfDate();
					})
					.OnClicked(this, &SCharacterTattooBuilderPanel::HandleUpdateClicked)
					[
						SNew(STextBlock).Font(SmallFont).Text(LOCTEXT("Update", "Update"))
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f, 0.f, 0.f)
				[
					SNew(SCheckBox)
					.ToolTipText(LOCTEXT("AutoUpdateTip", "Update the character's tattoo maps after every edit and during drags. Off: the maps update on Update only (this also applies to scripts driving the tool in this session)."))
					.IsChecked_Lambda([this]()
						{
							const UCharacterEditTattooBuilderTool* Tool = Context.Model.Get();
							return Tool && Tool->IsAutoUpdate() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
						})
					.OnCheckStateChanged_Lambda([this](ECheckBoxState InState)
						{
							const bool bChecked = InState == ECheckBoxState::Checked;
							if (UCharacterEditTattooBuilderTool* Tool = Context.Model.Get())
							{
								Tool->SetAutoUpdate(bChecked);
							}
							if (GConfig)
							{
								GConfig->SetBool(AutoUpdateSection, AutoUpdateKey, bChecked, GEditorPerProjectIni);
							}
						})
					[
						SNew(STextBlock).Font(SmallFont).Text(LOCTEXT("AutoUpdate", "Auto update"))
					]
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SSeparator).Thickness(1.f)
			]
			+ SVerticalBox::Slot().FillHeight(1.f)
			[
				SNew(SSplitter)
				.Orientation(Orient_Vertical)
				+ SSplitter::Slot()
				.Value(0.6f)
				.MinSize_Lambda([this]()
					{
						return UVMapArea.IsValid() && !UVMapArea->IsExpanded() ? 0.f : 220.f;
					})
				.SizeRule_Lambda([this]()
					{
						return UVMapArea.IsValid() && !UVMapArea->IsExpanded() ? SSplitter::ESizeRule::SizeToContent : SSplitter::ESizeRule::FractionOfParent;
					})
				[
					SAssignNew(UVMapArea, SExpandableArea)
					.InitiallyCollapsed(false)
					.BorderImage(FAppStyle::GetBrush(TEXT("NoBorder")))
					.HeaderPadding(FMargin(4.f, 2.f))
					.Padding(0.f)
					.HeaderContent()
					[
						SNew(STextBlock).Font(FAppStyle::GetFontStyle(TEXT("NormalFontBold"))).Text(LOCTEXT("UVMap", "UV Map"))
					]
					.BodyContent()
					[
						UE::CharacterEditToolsEditor::Tattoo::UIFactory::MakeUVCanvas(Context)
					]
				]
				+ SSplitter::Slot().Value(0.4f).MinSize(120.f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						Lower
					]
				]
			]
		];

	if (PanelMinWidth > 0.f)
	{
		ChildSlot
		[
			SNew(SScrollBox)
			.Orientation(Orient_Horizontal)
			+ SScrollBox::Slot().FillSize(1.f)
			[
				SNew(SBox)
				.MinDesiredWidth(PanelMinWidth)
				[
					Root
				]
			]
		];
	}
	else
	{
		ChildSlot
		[
			Root
		];
	}
}

SCharacterTattooBuilderPanel::~SCharacterTattooBuilderPanel()
{
	if (UCharacterEditTattooBuilderTool* Tool = Context.Model.Get())
	{
		Tool->OnCommitted.Remove(CommittedHandle);
	}
}

TSharedPtr<SExpandableArea> SCharacterTattooBuilderPanel::GetUVMapArea() const
{
	return UVMapArea;
}

FText SCharacterTattooBuilderPanel::GetStatusText() const
{
	const UCharacterEditTattooBuilderTool* Tool = Context.Model.Get();
	if (!Tool)
	{
		return LOCTEXT("NoModelStatus", "The tattoo tool is not available.");
	}
	FText Reason;
	if (!Tool->IsSupported(Reason))
	{
		return Reason.IsEmpty() ? LOCTEXT("Unsupported", "Tattoos are not supported on this character.") : Reason;
	}
	if (!Reason.IsEmpty())
	{
		return Reason;
	}
	if (Tool->IsBusy())
	{
		return LOCTEXT("Updating", "Updating…");
	}
	const int32 SurfaceResolution = Tool->GetSurfaceOutputResolution(Tool->GetActiveSurface());
	const int32 Resolution = SurfaceResolution > 0 ? SurfaceResolution : 2048;
	const FText Size = Resolution % 1024 == 0 ? FText::Format(LOCTEXT("SizeK", "{0}K"), FText::AsNumber(Resolution / 1024)) : FText::AsNumber(Resolution);
	if (IsOutOfDate())
	{
		return FText::Format(LOCTEXT("OutOfDate", "Out of date ({0}), auto update off: press Update"), Size);
	}
	return Tool->IsAutoUpdate()
		? FText::Format(LOCTEXT("UpToDate", "Up to date ({0})"), Size)
		: FText::Format(LOCTEXT("UpToDateManual", "Up to date ({0}), auto update off"), Size);
}

bool SCharacterTattooBuilderPanel::IsOutOfDate() const
{
	const UCharacterEditTattooBuilderTool* Tool = Context.Model.Get();
	if (!Tool || Tool->IsAutoUpdate() || Tool->IsBusy())
	{
		return false;
	}
	// Every output carries the revision of the last update that landed (the tool's CompletedRevision).
	const TArray<FCharacterTattooBuilderSurfaceOutput> Outputs = Tool->GetOutputs();
	if (Outputs.IsEmpty())
	{
		return false;
	}
	int64 Completed = 0;
	for (const FCharacterTattooBuilderSurfaceOutput& Output : Outputs)
	{
		Completed = FMath::Max(Completed, Output.Revision);
	}
	return Tool->GetRevision() > Completed;
}

FReply SCharacterTattooBuilderPanel::HandleUpdateClicked()
{
	if (UCharacterEditTattooBuilderTool* Tool = Context.Model.Get())
	{
		Tool->RequestUpdate();
	}
	return FReply::Handled();
}

void SCharacterTattooBuilderPanel::HandleModelCommitted(FConstStructView Payload) const
{
	// A successful commit (or undo/redo) supersedes the last refused edit.
	if (Context.ViewModel.IsValid())
	{
		Context.ViewModel->ReportError(FText::GetEmpty());
	}
}

FReply SCharacterTattooBuilderPanel::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	// The layer commands anywhere in the panel; their CanExecute skips live gestures and focused editable text.
	if (CommandList.IsValid() && CommandList->ProcessCommandBindings(InKeyEvent))
	{
		return FReply::Handled();
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

TSharedPtr<SExpandableArea> SCharacterTattooBuilderPanel::GetSelectedLayerArea() const
{
	return SelectedLayerArea;
}

TSharedPtr<SCharacterTattooBuilderLayerStack> SCharacterTattooBuilderPanel::GetLayerStack() const
{
	return LayerStack;
}

TSharedPtr<SCharacterTattooBuilderGallery> SCharacterTattooBuilderPanel::GetGallery() const
{
	return Gallery;
}

const TSharedPtr<FUICommandList>& SCharacterTattooBuilderPanel::GetCommandList() const
{
	return CommandList;
}

#undef LOCTEXT_NAMESPACE
