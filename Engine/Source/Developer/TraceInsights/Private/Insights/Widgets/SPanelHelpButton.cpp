// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Insights/Widgets/SPanelHelpButton.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/SDockingTabStack.h"
#include "HAL/PlatformProcess.h"
#include "Internationalization/Internationalization.h"
#include "Math/UnrealMathUtility.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SToolTip.h"
#include "Widgets/Text/SRichTextBlock.h"
#include "Widgets/Text/STextBlock.h"

#include "Insights/InsightsStyle.h"

#define LOCTEXT_NAMESPACE "InsightsPanelHelp"

namespace UE::Insights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

FText GetCtrlKeyLabel()
{
#if PLATFORM_MAC
	return LOCTEXT("CtrlKeyLabelMac", "Cmd");
#else
	return LOCTEXT("CtrlKeyLabelWin", "Ctrl");
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace PanelHelpTip
{

static constexpr float ExpandTransitionTime = 0.12f;
static constexpr float MaxWidth = 400.0f;
static constexpr float MaxHeight = 600.0f;

////////////////////////////////////////////////////////////////////////////////////////////////////

static bool IsExpandKeyHeld()
{
	const FModifierKeysState ModifierKeys = FSlateApplication::Get().GetModifierKeys();
	return ModifierKeys.IsControlDown() && ModifierKeys.IsAltDown();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeKeybindChip(const FText& InText)
{
	return SNew(SBorder)
		.BorderImage(FInsightsStyle::GetBrush("PanelHelp.KeybindBorder"))
		.Padding(6.0f, 2.0f)
		[
			SNew(STextBlock)
			.TextStyle(&FInsightsStyle::Get().GetWidgetStyle<FTextBlockStyle>("PanelHelp.KeybindText"))
			.Text(InText)
		];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeExpandPrompt()
{
#if PLATFORM_MAC
	const FText Shortcut = LOCTEXT("ExpandShortcutMac", "Cmd + Option");
#else
	const FText Shortcut = LOCTEXT("ExpandShortcutWin", "Ctrl + Alt");
#endif

	return SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.TextStyle(&FInsightsStyle::Get().GetWidgetStyle<FTextBlockStyle>("PanelHelp.PromptText"))
			.Text(LOCTEXT("ExpandPromptPrefix", "Hold"))
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(5.0f, 0.0f)
		[
			MakeKeybindChip(Shortcut)
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.TextStyle(&FInsightsStyle::Get().GetWidgetStyle<FTextBlockStyle>("PanelHelp.PromptText"))
			.Text(LOCTEXT("ExpandPromptSuffix", "for more"))
		];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeSectionHeader(const FText& InText)
{
	return SNew(STextBlock)
		.Text(InText)
		.Font(FAppStyle::Get().GetFontStyle("SmallFontBold"))
		.ColorAndOpacity(FStyleColors::AccentWhite)
		.TransformPolicy(ETextTransformPolicy::ToUpper);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeParagraph(const FText& InText)
{
	return SNew(SRichTextBlock)
		.Text(InText)
		.DecoratorStyleSet(&FInsightsStyle::Get())
		.WrapTextAt(MaxWidth);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeAutoWrappedParagraph(const FText& InText)
{
	return SNew(SRichTextBlock)
		.Text(InText)
		.DecoratorStyleSet(&FInsightsStyle::Get())
		.AutoWrapText(true);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeSummaryContent(const FPanelHelpContent& Content)
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);

	Box->AddSlot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(STextBlock)
			.Text(FText::Format(LOCTEXT("HeaderPanel", "{0} Panel"), Content.Title))
			.TextStyle(&FInsightsStyle::Get().GetWidgetStyle<FTextBlockStyle>("PanelHelp.TitleText"))
		];

	for (const FText& Line : Content.WhatLines)
	{
		Box->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 2.0f)
			[
				MakeParagraph(Line)
			];
	}

	return Box;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedRef<SWidget> MakeExpandedContent(const FPanelHelpContent& Content)
{
	TSharedRef<SScrollBox> ScrollBox = SNew(SScrollBox);

	auto AddSectionHeader = [&ScrollBox](const FText& InText)
		{
			ScrollBox->AddSlot()
				.Padding(0.0f, 8.0f, 0.0f, 2.0f)
				[
					MakeSectionHeader(InText)
				];
		};

	auto AddParagraphs = [&ScrollBox](const TArray<FText>& InLines)
		{
			for (const FText& Line : InLines)
			{
				ScrollBox->AddSlot()
					.Padding(0.0f, 2.0f)
					[
						MakeParagraph(Line)
					];
			}
		};

	AddSectionHeader(LOCTEXT("SectionWhy", "Why it's useful"));
	AddParagraphs(Content.WhyLines);

	if (!Content.Interactions.IsEmpty())
	{
		AddSectionHeader(LOCTEXT("SectionHow", "How to use it"));

		TSharedRef<SGridPanel> Grid = SNew(SGridPanel).FillColumn(1, 1.0f);
		for (int32 Index = 0; Index < Content.Interactions.Num(); ++Index)
		{
			const FPanelHelpInteraction& Interaction = Content.Interactions[Index];
			Grid->AddSlot(0, Index)
				.Padding(0.0f, 2.0f, 8.0f, 2.0f)
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Top)
				[
					MakeKeybindChip(Interaction.Input)
				];
			Grid->AddSlot(1, Index)
				.Padding(0.0f, 2.0f)
				.VAlign(VAlign_Top)
				[
					MakeAutoWrappedParagraph(Interaction.Effect)
				];
		}
		ScrollBox->AddSlot()
			.Padding(0.0f, 2.0f)
			[
				Grid
			];
	}

	if (!Content.WorkflowSteps.IsEmpty())
	{
		AddSectionHeader(LOCTEXT("SectionWorkflow", "Example"));

		for (int32 Index = 0; Index < Content.WorkflowSteps.Num(); ++Index)
		{
			ScrollBox->AddSlot()
				.Padding(0.0f, 2.0f)
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					.VAlign(VAlign_Top)
					[
						SNew(STextBlock)
						.Text(FText::Format(LOCTEXT("WorkflowStepNumberFormat", "{0}."), FText::AsNumber(Index + 1)))
						.Font(FAppStyle::Get().GetFontStyle("SmallFontBold"))
					]

					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						MakeAutoWrappedParagraph(Content.WorkflowSteps[Index])
					]
				];
		}
	}

	if (!Content.DocsUrl.IsEmpty())
	{
		const FString DocsUrl = Content.DocsUrl;
		ScrollBox->AddSlot()
			.HAlign(HAlign_Right)
			.Padding(0.0f, 10.0f, 0.0f, 2.0f)
			[
				SNew(SButton)
				.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton"))
				.ContentPadding(FMargin(0.0f, 4.5f))
				.Content()
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					.Padding(0.0f, 0.0f, 3.0f, 0.0f)
					[
						SNew(SImage)
						.Image(FAppStyle::GetBrush("Icons.Help.Solid"))
					]

					+ SHorizontalBox::Slot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						SNew(STextBlock)
						.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("PrimaryButtonText"))
						.Text(LOCTEXT("LearnMoreButton", "Learn More Online"))
					]
				]
				.OnClicked_Static([](const FString DocsUrl) -> FReply {
					FPlatformProcess::LaunchURL(*DocsUrl, nullptr, nullptr);
					return FReply::Handled();
				}, DocsUrl)
			];
	}

	return SNew(SBox)
		.MaxDesiredWidth(MaxWidth)
		.MaxDesiredHeight(MaxHeight)
		[
			ScrollBox
		];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace PanelHelpTip

////////////////////////////////////////////////////////////////////////////////////////////////////
// SPanelHelpTipContent
////////////////////////////////////////////////////////////////////////////////////////////////////

class SPanelHelpTipContent : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SPanelHelpTipContent) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const FPanelHelpContent& InContent)
	{
		ChildSlot
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SAssignNew(SummaryBox, SBox)
				[
					PanelHelpTip::MakeSummaryContent(InContent)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(SBox)
				.Visibility(this, &SPanelHelpTipContent::GetPromptVisibility)
				.HeightOverride(this, &SPanelHelpTipContent::GetPromptHeight)
				[
					SAssignNew(PromptBox, SBox)
					.Padding(0.0f, 6.0f, 0.0f, 0.0f)
					[
						PanelHelpTip::MakeExpandPrompt()
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SAssignNew(ExpandedBox, SBox)
				.Visibility(this, &SPanelHelpTipContent::GetExpandedVisibility)
				[
					PanelHelpTip::MakeExpandedContent(InContent)
				]
			]
		];
	}

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
	{
		const bool bShouldExpand = PanelHelpTip::IsExpandKeyHeld();
		if (bShouldExpand != bIsExpanded)
		{
			bIsExpanded = bShouldExpand;
			TransitionStartTime = InCurrentTime;
			Invalidate(EInvalidateWidgetReason::Visibility);
		}

		if (TransitionStartTime > 0.0)
		{
			if ((InCurrentTime - TransitionStartTime) >= PanelHelpTip::ExpandTransitionTime)
			{
				TransitionStartTime = 0.0;
			}
			Invalidate(EInvalidateWidgetReason::Layout);
		}
	}

	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override
	{
		const FVector2f SummarySize = SummaryBox->GetDesiredSize();
		const FVector2f PromptSize = PromptBox->GetDesiredSize();
		const FVector2f ExpandedContentSize = ExpandedBox->GetDesiredSize();

		const FVector2D CollapsedSize(FMath::Max(SummarySize.X, PromptSize.X), SummarySize.Y + PromptSize.Y);
		const FVector2D ExpandedSize(FMath::Max(SummarySize.X, ExpandedContentSize.X), SummarySize.Y + ExpandedContentSize.Y);

		if (TransitionStartTime > 0.0)
		{
			const float Percentage = FMath::Clamp(static_cast<float>(
				(FSlateApplication::Get().GetCurrentTime() - TransitionStartTime) / PanelHelpTip::ExpandTransitionTime), 0.0f, 1.0f);
			const FVector2D FromSize = bIsExpanded ? CollapsedSize : ExpandedSize;
			const FVector2D ToSize = bIsExpanded ? ExpandedSize : CollapsedSize;
			return FromSize + (ToSize - FromSize) * FMath::InterpEaseOut<float>(0.0f, 1.0f, Percentage, 4.0f);
		}

		return bIsExpanded ? ExpandedSize : CollapsedSize;
	}

private:
	EVisibility GetPromptVisibility() const
	{
		return bIsExpanded ? EVisibility::Hidden : EVisibility::Visible;
	}

	EVisibility GetExpandedVisibility() const
	{
		return bIsExpanded ? EVisibility::Visible : EVisibility::Collapsed;
	}

	FOptionalSize GetPromptHeight() const
	{
		const float DesiredHeight = PromptBox->GetDesiredSize().Y;
		if (!bIsExpanded)
		{
			return DesiredHeight;
		}

		if (TransitionStartTime > 0.0)
		{
			const float Percentage = FMath::Clamp(static_cast<float>(
				(FSlateApplication::Get().GetCurrentTime() - TransitionStartTime) / (0.75 * PanelHelpTip::ExpandTransitionTime)), 0.0f, 1.0f);
			return DesiredHeight * (1.0f - FMath::InterpEaseOut<float>(0.0f, 1.0f, Percentage, 4.0f));
		}

		return 0.0f;
	}

	TSharedPtr<SBox> SummaryBox;
	TSharedPtr<SBox> PromptBox;
	TSharedPtr<SBox> ExpandedBox;
	double TransitionStartTime = 0.0;
	bool bIsExpanded = false;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
// SPanelHelpToolTip
////////////////////////////////////////////////////////////////////////////////////////////////////

class SPanelHelpToolTip : public SToolTip
{
public:
	SLATE_BEGIN_ARGS(SPanelHelpToolTip) {}
		SLATE_EVENT(FOnGetPanelHelpContent, OnGetContent)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnGetContent = InArgs._OnGetContent;

		SToolTip::Construct(SToolTip::FArguments().TextMargin(FMargin(12.0f)));
	}

	virtual bool IsEmpty() const override
	{
		return !OnGetContent.IsBound();
	}

	virtual void OnOpening() override
	{
		if (OnGetContent.IsBound())
		{
			SetContentWidget(SNew(SPanelHelpTipContent, OnGetContent.Execute()));
		}
	}

	virtual void OnClosed() override
	{
		ResetContentWidget();
	}

	virtual bool IsInteractive() const override
	{
		return PanelHelpTip::IsExpandKeyHeld();
	}

private:
	FOnGetPanelHelpContent OnGetContent;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
// SPanelHelpButton
////////////////////////////////////////////////////////////////////////////////////////////////////

void SPanelHelpButton::Construct(const FArguments& InArgs)
{
	const bool bFixedSize = InArgs._FixedSize.IsSet();

	TSharedRef<SWidget> IconWidget =
		SNew(SBox)
		.Padding(bFixedSize ? FMargin(0.0f) : FMargin(1.0f))
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SScaleBox)
			.Stretch(EStretch::ScaleToFit)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Info"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		];

	if (bFixedSize)
	{
		IconWidget =
			SNew(SBox)
			.WidthOverride(InArgs._FixedSize.GetValue())
			.HeightOverride(InArgs._FixedSize.GetValue())
			[
				IconWidget
			];
	}

	if (InArgs._BackgroundBrush != nullptr)
	{
		IconWidget =
			SNew(SBorder)
			.BorderImage(InArgs._BackgroundBrush)
			.Padding(0.0f)
			[
				IconWidget
			];
	}

	ChildSlot
	[
		IconWidget
	];

	SetToolTip(SNew(SPanelHelpToolTip).OnGetContent(InArgs._OnGetContent));

	if (!InArgs._OnGetContent.IsBound())
	{
		SetVisibility(EVisibility::Collapsed);
	}
	else if (InArgs._bVisibleOnlyWhenTabWellHidden)
	{
		SetVisibility(TAttribute<EVisibility>::CreateSP(this, &SPanelHelpButton::GetAutoVisibility));
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<SWidget> SPanelHelpButton::MakeTabWellHelpButton(FOnGetPanelHelpContent InOnGetContent)
{
	return SNew(SBox)
		.VAlign(VAlign_Center)
		.Padding(FMargin(0.0f, 0.0f, 4.0f, 0.0f))
		[
			SNew(SPanelHelpButton)
			.OnGetContent(MoveTemp(InOnGetContent))
		];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EVisibility SPanelHelpButton::GetAutoVisibility() const
{
	if (TSharedPtr<SDockTab> Tab = ParentTabWeak.Pin())
	{
		TSharedPtr<SDockingTabStack> TabStack = Tab->GetParentDockTabStack();
		if (TabStack.IsValid() && TabStack->IsTabWellHidden())
		{
			return EVisibility::Visible;
		}
	}
	return EVisibility::Collapsed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights

#undef LOCTEXT_NAMESPACE
