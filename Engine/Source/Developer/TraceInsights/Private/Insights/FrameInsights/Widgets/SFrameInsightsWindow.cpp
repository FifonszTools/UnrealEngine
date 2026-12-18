// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SFrameInsightsWindow.h"

#include "Framework/Commands/UICommandList.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "Internationalization/Internationalization.h"
#include "Modules/ModuleManager.h"
#include "SlateOptMacros.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SBox.h"

// TraceInsights
#include "Insights/FrameInsights/FrameInsightsCommands.h"
#include "Insights/FrameInsights/FrameInsightsManager.h"
#include "Insights/FrameInsights/Widgets/SFrameInsightsGraph.h"
#include "Insights/FrameInsights/Widgets/SFrameInsightsToolbar.h"
#include "Insights/InsightsCommands.h"
#include "Insights/InsightsManager.h"
#include "Insights/InsightsStyle.h"
#include "Insights/TimingProfiler/ViewModels/FrameTypeViewModel.h"
#include "Insights/Widgets/SPanelHelpButton.h"

////////////////////////////////////////////////////////////////////////////////////////////////////

#define LOCTEXT_NAMESPACE "UE::Insights::FrameInsights::SFrameInsightsWindow"

namespace UE::Insights::FrameInsights
{

const FName FFrameInsightsTabs::FramesTrackID(TEXT("FramesTrack"));
const FName FFrameInsightsTabs::FrameDetailsID(TEXT("FrameDetails"));
const FName FrameInsightsTabId(TEXT("FrameInsights"));

////////////////////////////////////////////////////////////////////////////////////////////////////

SFrameInsightsWindow::SFrameInsightsWindow()
	: SMajorTabWindow(FrameInsightsTabId)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

SFrameInsightsWindow::~SFrameInsightsWindow()
{
	CloseAllOpenTabs();

	check(FrameDetailsPanel == nullptr);
	check(FramesTrack == nullptr);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* SFrameInsightsWindow::GetAnalyticsEventName() const
{
	return TEXT("Insights.Usage.FrameInsights");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::Reset()
{
	if (FramesTrack.IsValid())
	{
		FramesTrack->ResetForSession();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ETraceFrameType SFrameInsightsWindow::GetFrameType() const
{
	return TabState.GetFrameType();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::SetFrameType(ETraceFrameType InFrameType)
{
	if (!TimingProfiler::FFrameTypeCollectionViewModel::Find(InFrameType) || GetFrameType() == InFrameType)
	{
		return;
	}

	TabState.SetFrameType(InFrameType);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SDockTab> SFrameInsightsWindow::SpawnTab_FramesTrack(const FSpawnTabArgs& Args)
{
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.ShouldAutosize(false)
		.TabRole(ETabRole::PanelTab)
		.TabWellContentRight()
		[
			SPanelHelpButton::MakeTabWellHelpButton(FOnGetPanelHelpContent::CreateStatic(&SFrameInsightsGraph::GetFrameInsightsPanelHelpContent))
		]
		[
			SAssignNew(FramesTrack, SFrameInsightsGraph, SharedThis(this))
		];

	FramesTrack->SetParentTab(DockTab);

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateRaw(this, &SFrameInsightsWindow::OnFramesTrackTabClosed));
	AddOpenTab(DockTab);

	return DockTab;
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::OnFramesTrackTabClosed(TSharedRef<SDockTab> TabBeingClosed)
{
	FramesTrack = nullptr;

	RemoveOpenTab(TabBeingClosed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SDockTab> SFrameInsightsWindow::SpawnTab_FrameDetails(const FSpawnTabArgs& Args)
{
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.ShouldAutosize(false)
		.TabRole(ETabRole::PanelTab)
		[
			SAssignNew(FrameDetailsPanel, SBox)
		];

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateRaw(this, &SFrameInsightsWindow::OnFrameDetailsTabClosed));
	AddOpenTab(DockTab);

	return DockTab;
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::OnFrameDetailsTabClosed(TSharedRef<SDockTab> TabBeingClosed)
{
	FrameDetailsPanel = nullptr;

	RemoveOpenTab(TabBeingClosed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& ConstructUnderMajorTab, const TSharedPtr<SWindow>& ConstructUnderWindow)
{
	MajorTabWeak = ConstructUnderMajorTab;

	// Each window maps the panel toggles into its own command list, as Networking Insights does.
	SetCommandList(MakeShared<FUICommandList>());
	BindCommands();

	SMajorTabWindow::FArguments Args;
	SMajorTabWindow::Construct(Args, ConstructUnderMajorTab, ConstructUnderWindow);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<FWorkspaceItem> SFrameInsightsWindow::CreateWorkspaceMenuGroup()
{
	return GetTabManager()->AddLocalWorkspaceMenuCategory(LOCTEXT("FrameInsightsMenuGroupName", "Frame Insights"));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::RegisterTabSpawners()
{
	check(GetTabManager().IsValid());
	FTabManager* TabManagerPtr = GetTabManager().Get();
	check(GetWorkspaceMenuGroup().IsValid());
	const TSharedRef<FWorkspaceItem> Group = GetWorkspaceMenuGroup().ToSharedRef();

	IUnrealInsightsModule& InsightsModule = FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights");
	const FInsightsMajorTabConfig& Config = InsightsModule.FindMajorTabConfig(FrameInsightsTabId);

	if (Config.ShouldRegisterMinorTab(FFrameInsightsTabs::FramesTrackID))
	{
		TabManagerPtr->RegisterTabSpawner(FFrameInsightsTabs::FramesTrackID, FOnSpawnTab::CreateRaw(this, &SFrameInsightsWindow::SpawnTab_FramesTrack))
			.SetDisplayName(LOCTEXT("FramesTrackTabTitle", "Frames"))
			.SetIcon(FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.FramesTrack"))
			.SetGroup(Group);
	}

	if (Config.ShouldRegisterMinorTab(FFrameInsightsTabs::FrameDetailsID))
	{
		TabManagerPtr->RegisterTabSpawner(FFrameInsightsTabs::FrameDetailsID, FOnSpawnTab::CreateRaw(this, &SFrameInsightsWindow::SpawnTab_FrameDetails))
			.SetDisplayName(LOCTEXT("FrameDetailsTabTitle", "Frame Details"))
			.SetIcon(FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.FrameDetails"))
			.SetGroup(Group);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<FTabManager::FLayout> SFrameInsightsWindow::CreateDefaultTabLayout() const
{
	return FTabManager::NewLayout("InsightsFrameInsightsLayout_v1.0")
		->AddArea
		(
			FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Vertical)
			->Split
			(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.3f)
				->AddTab(FFrameInsightsTabs::FramesTrackID, ETabState::OpenedTab)
				->SetHideTabWell(true)
			)
			->Split
			(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.7f)
				->AddTab(FFrameInsightsTabs::FrameDetailsID, ETabState::OpenedTab)
				->SetHideTabWell(true)
			)
		);
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<SWidget> SFrameInsightsWindow::CreateToolbar(TSharedPtr<FExtender> Extender)
{
	IUnrealInsightsModule& InsightsModule = FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights");
	const FInsightsMajorTabConfig& Config = InsightsModule.FindMajorTabConfig(FrameInsightsTabId);

	return SNew(SFrameInsightsToolbar, GetCommandList(), Config)
		.ToolbarExtender(Extender);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FFrameInsightsCommands& SFrameInsightsWindow::GetCommands() const
{
	return FFrameInsightsManager::GetCommands();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsWindow::BindCommands()
{
	check(GetCommandList().IsValid());

	Map_ToggleFramesTrackVisibility();
	Map_ToggleFrameDetailsVisibility();

	GetCommandList()->MapAction(FInsightsCommands::Get().ToggleDebugInfo, FInsightsManager::GetActionManager().GetAction_ToggleDebugInfo());
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Toggle Commands
////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_TOGGLE_COMMAND(SFrameInsightsWindow, this, ToggleFramesTrackVisibility, IsFramesTrackVisible, ShowOrHideFramesTrack)
INSIGHTS_IMPLEMENT_TOGGLE_COMMAND(SFrameInsightsWindow, this, ToggleFrameDetailsVisibility, IsFrameDetailsVisible, ShowOrHideFrameDetails)

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights

#undef LOCTEXT_NAMESPACE
