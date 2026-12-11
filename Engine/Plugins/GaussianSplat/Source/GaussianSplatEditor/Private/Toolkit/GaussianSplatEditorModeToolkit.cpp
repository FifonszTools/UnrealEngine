// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Toolkit/GaussianSplatEditorModeToolkit.h"

#include "GaussianSplatEditorCommands.h"
#include "GaussianSplatEditorEdMode.h"
#include "GaussianSplatEditorStyle.h"
#include "Widgets/SGaussianSplatEditorModePanel.h"

#include "Editor.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InteractiveTool.h"
#include "InteractiveToolManager.h"
#include "Styling/SlateStyle.h"
#include "Styling/ToolBarStyle.h"
#include "Toolkits/AssetEditorModeUILayer.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "Tools/UEdMode.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "GaussianSplatEditorModeToolkit"

namespace GaussianSplatEditorModeToolkitPrivate
{
	// Uniform palette toolbar cell size and slot padding
	constexpr float PaletteButtonWidth = 50.0f;
	constexpr float PaletteButtonHeight = 43.0f;
	const FMargin PaletteButtonPadding(2.0f, 1.0f);

	/**
	 * Returns a button that runs Command through CommandList, laid out like a uniform palette toolbar button:
	 * icon above the label in a fixed size cell, with labels that don't fit cut off by the style's overflow policy.
	 */
	TSharedRef<SWidget> MakePaletteButton(const TSharedRef<const FUICommandList>& CommandList, const TSharedRef<const FUICommandInfo>& Command, const FToolBarStyle& Style)
	{
		const TSharedRef<SWidget> Content = SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(Style.IconPaddingWithVisibleLabel)
			[
				SNew(SImage)
				.Image(Command->GetIcon().GetIcon())
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(Style.LabelPadding)
			[
				SNew(STextBlock)
				.Text(Command->GetLabel())
				.TextStyle(&Style.LabelStyle)
			];

		TSharedPtr<SWidget> Button;
		if (Command->GetUserInterfaceType() == EUserInterfaceActionType::ToggleButton)
		{
			Button = SNew(SCheckBox)
				.Style(&Style.ToggleButton)
				.IsFocusable(false)
				.ToolTipText(Command->GetDescription())
				.IsEnabled_Lambda([CommandList, Command]()
				{
					return CommandList->CanExecuteAction(Command);
				})
				.IsChecked_Lambda([CommandList, Command]()
				{
					return CommandList->GetCheckState(Command);
				})
				.OnCheckStateChanged_Lambda([CommandList, Command](ECheckBoxState)
				{
					CommandList->ExecuteAction(Command);
				})
				[
					Content
				];
		}
		else
		{
			Button = SNew(SButton)
				.ButtonStyle(&Style.ButtonStyle)
				.ContentPadding(0.0f)
				.IsFocusable(false)
				.ToolTipText(Command->GetDescription())
				.IsEnabled_Lambda([CommandList, Command]()
				{
					return CommandList->CanExecuteAction(Command);
				})
				.OnClicked_Lambda([CommandList, Command]()
				{
					CommandList->ExecuteAction(Command);
					return FReply::Handled();
				})
				[
					Content
				];
		}

		return SNew(SBox)
			.WidthOverride(PaletteButtonWidth)
			.HeightOverride(PaletteButtonHeight)
			.Padding(PaletteButtonPadding)
			[
				Button.ToSharedRef()
			];
	}
}

FGaussianSplatEditorModeToolkit::~FGaussianSplatEditorModeToolkit()
{
	if (const UEdMode* Mode = GetScriptableEditorMode().Get())
	{
		if (UEditorInteractiveToolsContext* ToolsContext = Mode->GetInteractiveToolsContext(EToolsContextScope::EdMode))
		{
			ToolsContext->OnToolNotificationMessage.RemoveAll(this);
			ToolsContext->OnToolWarningMessage.RemoveAll(this);
		}
	}

	const TSharedPtr<FAssetEditorModeUILayer> ModeUILayerPtr = ModeUILayer.Pin();
	if (ModeUILayerPtr && GEditor && ActiveToolMessageHandle.IsValid())
	{
		GEditor->GetEditorSubsystem<UStatusBarSubsystem>()->PopStatusBarMessage(ModeUILayerPtr->GetStatusBarName(), ActiveToolMessageHandle);
	}
}

void FGaussianSplatEditorModeToolkit::Init(const TSharedPtr<IToolkitHost>& InitToolkitHost, TWeakObjectPtr<UEdMode> InOwningMode)
{
	ModePanel = SNew(SGaussianSplatEditorModePanel)
		.Mode(Cast<UGaussianSplatEditorEdMode>(InOwningMode.Get()));

	FModeToolkit::Init(InitToolkitHost, InOwningMode);

	if (const UEdMode* Mode = InOwningMode.Get())
	{
		if (UEditorInteractiveToolsContext* ToolsContext = Mode->GetInteractiveToolsContext(EToolsContextScope::EdMode))
		{
			ToolsContext->OnToolNotificationMessage.AddSP(this, &FGaussianSplatEditorModeToolkit::SetActiveToolMessage);
			ToolsContext->OnToolWarningMessage.AddSP(this, &FGaussianSplatEditorModeToolkit::SetActiveToolMessage);
		}
	}
}

FName FGaussianSplatEditorModeToolkit::GetToolkitFName() const
{
	return FName("GaussianSplatEditorMode");
}

FText FGaussianSplatEditorModeToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("ToolkitName", "Gaussian Splat");
}

void FGaussianSplatEditorModeToolkit::GetToolPaletteNames(TArray<FName>& PaletteNames) const
{
	PaletteNames.Add(FGaussianSplatEditorCommands::SelectionPalette);
}

FText FGaussianSplatEditorModeToolkit::GetToolPaletteDisplayName(FName Palette) const
{
	return LOCTEXT("SelectionPalette", "Selection");
}

FText FGaussianSplatEditorModeToolkit::GetActiveToolDisplayName() const
{
	const UEdMode* Mode = GetScriptableEditorMode().Get();
	UInteractiveToolManager* ToolManager = Mode ? Mode->GetToolManager() : nullptr;
	if (const UInteractiveTool* ActiveTool = ToolManager ? ToolManager->GetActiveTool(EToolSide::Mouse) : nullptr)
	{
		return ActiveTool->GetClass()->GetDisplayNameText();
	}
	return FText::GetEmpty();
}

FText FGaussianSplatEditorModeToolkit::GetActiveToolMessage() const
{
	return ActiveToolMessage;
}

TSharedPtr<SWidget> FGaussianSplatEditorModeToolkit::GetInlineContent() const
{
	return ModePanel;
}

TSharedRef<SWidget> FGaussianSplatEditorModeToolkit::CreatePaletteWidget(TSharedPtr<FUICommandList> InCommandList, FName InToolbarCustomizationName, FName InPaletteName)
{
	using namespace GaussianSplatEditorModeToolkitPrivate;

	const FGaussianSplatEditorCommands& Commands = FGaussianSplatEditorCommands::Get();
	const ISlateStyle& StyleSet = FGaussianSplatEditorStyle::Get();
	const FName StyleName = FGaussianSplatEditorStyle::GetPaletteToolBarStyleName();
	const FToolBarStyle& Style = StyleSet.GetWidgetStyle<FToolBarStyle>(StyleName);
	const TSharedRef<const FUICommandList> CommandList = InCommandList.ToSharedRef();

	// Uniform toolbars skip separators, so this is a regular toolbar with buttons sized like the uniform palette's
	FToolBarBuilder Builder(InCommandList, FMultiBoxCustomization::None);
	Builder.SetStyle(&StyleSet, StyleName);

	auto AddButton = [&Builder, &CommandList, &Style](const TSharedPtr<FUICommandInfo>& Command)
	{
		// AddToolBarWidget would add a second label below the button
		Builder.AddWidget(MakePaletteButton(CommandList, Command.ToSharedRef(), Style));
	};

	const TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> ToolCommands = Commands.GetToolCommands();
	for (const TSharedPtr<FUICommandInfo>& Command : ToolCommands.FindChecked(InPaletteName))
	{
		AddButton(Command);
	}
	Builder.AddSeparator();
	AddButton(Commands.InvertSelection);
	AddButton(Commands.HideSelected);

	return Builder.MakeWidget();
}

void FGaussianSplatEditorModeToolkit::SetActiveToolMessage(const FText& Message)
{
	ActiveToolMessage = Message;

	const TSharedPtr<FAssetEditorModeUILayer> ModeUILayerPtr = ModeUILayer.Pin();
	if (!ModeUILayerPtr || !GEditor)
	{
		return;
	}

	UStatusBarSubsystem* StatusBar = GEditor->GetEditorSubsystem<UStatusBarSubsystem>();
	const FName StatusBarName = ModeUILayerPtr->GetStatusBarName();
	if (ActiveToolMessageHandle.IsValid())
	{
		StatusBar->PopStatusBarMessage(StatusBarName, ActiveToolMessageHandle);
		ActiveToolMessageHandle.Reset();
	}
	if (!Message.IsEmpty())
	{
		ActiveToolMessageHandle = StatusBar->PushStatusBarMessage(StatusBarName, Message);
	}
}

#undef LOCTEXT_NAMESPACE
