// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SFrameInsightsToolbar.h"

#include "Framework/Commands/UICommandInfo.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "Internationalization/Internationalization.h"
#include "ToolMenuDelegates.h"
#include "ToolMenus.h"
#include "Widgets/SBoxPanel.h"

// TraceInsights
#include "Insights/FrameInsights/FrameInsightsCommands.h"
#include "Insights/FrameInsights/Widgets/SFrameInsightsWindow.h"
#include "Insights/InsightsCommands.h"
#include "Insights/InsightsStyle.h"
#include "Insights/IUnrealInsightsModule.h"

////////////////////////////////////////////////////////////////////////////////////////////////////

#define LOCTEXT_NAMESPACE "UE::Insights::FrameInsights::SFrameInsightsToolbar"

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

SFrameInsightsToolbar::SFrameInsightsToolbar()
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

SFrameInsightsToolbar::~SFrameInsightsToolbar()
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsToolbar::Construct(const FArguments& InArgs, TSharedPtr<FUICommandList> InCommandList, const FInsightsMajorTabConfig& Config)
{
	struct Local
	{
		static void MakeTabSpawnerMenu(FToolMenuSection& Section, const FInsightsMajorTabConfig& Config)
		{
			if (Config.ShouldRegisterMinorTab(FFrameInsightsTabs::FramesTrackID))
			{
				Section.AddMenuEntry(FFrameInsightsCommands::Get().ToggleFramesTrackVisibility, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.FramesTrack.ToolBar"));
			}
			if (Config.ShouldRegisterMinorTab(FFrameInsightsTabs::FrameDetailsID))
			{
				Section.AddMenuEntry(FFrameInsightsCommands::Get().ToggleFrameDetailsVisibility, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.FrameDetails.ToolBar"));
			}
		}

		static void FillViewToolbar(UToolMenu* MainToolBar, const FInsightsMajorTabConfig& Config)
		{
			if (Config.bUseCompactTabSpawners)
			{
				const FName MenuName("FrameInsights.MainToolBar.PanelSelectorMenu");
				const UToolMenus* ToolMenus = UToolMenus::Get();

				if (ToolMenus->IsMenuRegistered(MenuName))
				{
					return;
				}

				UToolMenu* PanelsMenu = UToolMenus::Get()->RegisterMenu(MenuName, NAME_None, EMultiBoxType::Menu);
				if (PanelsMenu == nullptr)
				{
					return;
				}
				FToolMenuSection& Section = PanelsMenu->AddSection("InsightsTabs");
				Local::MakeTabSpawnerMenu(Section, Config);

				FToolMenuSection& ToolbarSection = MainToolBar->AddSection(FName("Main"));
				ToolbarSection.AddEntry(FToolMenuEntry::InitComboButton(
					"PanelSelector",
					FUIAction(),
					FNewToolMenuChoice(FNewToolMenuWidget::CreateLambda([MenuName](const FToolMenuContext& Ctx) {
						return UToolMenus::Get()->GenerateWidget(MenuName, Ctx);
						})),
					LOCTEXT("PanelsText", "Panels"),
					LOCTEXT("PanelsToolTip", "Open/Close the available panels."),
					FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.PanelMenu.Toolbar"),
					false));
			}
			else
			{
				FToolMenuSection& ToolbarSection = MainToolBar->AddSection(FName("Main"));
				Local::MakeTabSpawnerMenu(ToolbarSection, Config);
			}

			if (Config.bUseLegacyExtenders)
			{
				FToolMenuSection& ToolbarSection = MainToolBar->FindOrAddSection(FName("Main"));

				// The menu is shared by every window, so the entry is built at each generation from the extender of the window that asks.
				ToolbarSection.AddDynamicEntry("LegacyExtenders", FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& InSection)
				{
					FSlimHorizontalToolBarBuilder ToolbarBuilder(nullptr, FMultiBoxCustomization::None);
					ToolbarBuilder.SetStyle(&FInsightsStyle::Get(), "LegacyExtendersToolbarStyle");

					if (TSharedPtr<FExtender> ToolbarExtender = InSection.Context.GetAllExtenders())
					{
						ToolbarExtender->Apply("MainToolbar", EExtensionHook::First, ToolbarBuilder);
					}

					InSection.AddEntry(FToolMenuEntry::InitWidget(
						"LegacyExtenders",
						ToolbarBuilder.MakeWidget(),
						FText()));
				}));
			}
		}

		static void FillRightSideToolbar(UToolMenu* ToolBar, const FArguments& InArgs, const FInsightsMajorTabConfig& Config)
		{
			FToolMenuSection& Section = ToolBar->AddSection("Main");

			if (Config.bShowDebugInfoButton)
			{
				Section.AddEntry(FToolMenuEntry::InitToolBarButton(FInsightsCommands::Get().ToggleDebugInfo,
					FText(), FText(), FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.Debug.ToolBar")));
			}
		}
	};

	// The menus are registered once and shared by every window. Each window generates them with its own command list.
	const FName ToolBarName("FrameInsights.MainToolBar");
	const FName RightSideToolBarName("FrameInsights.RightToolBar");
	const UToolMenus* ToolMenus = UToolMenus::Get();

	if (!ToolMenus->IsMenuRegistered(ToolBarName))
	{
		FToolMenuOwnerScoped OwnerScoped(UE_MODULE_NAME);
		UToolMenu* MainToolBar = UToolMenus::Get()->RegisterMenu(ToolBarName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
		Local::FillViewToolbar(MainToolBar, Config);

		UToolMenu* RightSideToolBar = UToolMenus::Get()->RegisterMenu(RightSideToolBarName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
		Local::FillRightSideToolbar(RightSideToolBar, InArgs, Config);
	}

	FToolMenuContext MenuContext(InCommandList, InArgs._ToolbarExtender);

	ChildSlot
	[
		SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Center)
		.FillWidth(1.0)
		.Padding(0.0f)
		[
			UToolMenus::Get()->GenerateWidget(ToolBarName, MenuContext)
		]

		+ SHorizontalBox::Slot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Center)
		.AutoWidth()
		.Padding(0.0f)
		[
			UToolMenus::Get()->GenerateWidget(RightSideToolBarName, MenuContext)
		]
	];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights

#undef LOCTEXT_NAMESPACE
