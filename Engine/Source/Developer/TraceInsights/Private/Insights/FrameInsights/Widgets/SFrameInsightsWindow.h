// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Framework/Docking/TabManager.h"
#include "ProfilingDebugging/MiscTrace.h" // for ETraceFrameType
#include "Widgets/DeclarativeSyntaxSupport.h"

// TraceInsights
#include "Insights/Common/CommandUtils.h"
#include "Insights/FrameInsights/ViewModels/FrameInsightsTabState.h"
#include "Insights/Widgets/SMajorTabWindow.h"

class FExtender;
class FSpawnTabArgs;
class FWorkspaceItem;
class SDockTab;
class SWindow;

namespace UE::Insights::FrameInsights
{

class FFrameInsightsCommands;
class SFrameInsightsGraph;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Tab IDs of the panels of a Frame Insights window. */
struct FFrameInsightsTabs
{
	static const FName FramesTrackID;
	static const FName FrameDetailsID;
};

/** The id of the Frame Insights major tab. It is defined in SFrameInsightsWindow.cpp. */
extern TRACEINSIGHTS_API const FName FrameInsightsTabId;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Implements one Frame Insights window. Each window owns its own state. */
class SFrameInsightsWindow : public ::Insights::SMajorTabWindow
{
public:
	/** Default constructor. */
	SFrameInsightsWindow();

	/** Virtual destructor. */
	virtual ~SFrameInsightsWindow();

	SLATE_BEGIN_ARGS(SFrameInsightsWindow) {}
	SLATE_END_ARGS()

	virtual void Reset() override;

	/** Constructs this widget. */
	void Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& ConstructUnderMajorTab, const TSharedPtr<SWindow>& ConstructUnderWindow);

	/** @return the major tab that hosts this window. */
	TSharedPtr<SDockTab> GetMajorTab() const { return MajorTabWeak.Pin(); }

	/** The selected frame type of this tab. */
	ETraceFrameType GetFrameType() const;

	/** Stores the frame type of this tab. The graph reports each change here. */
	void SetFrameType(ETraceFrameType InFrameType);

	bool IsFramesTrackVisible() const { return FramesTrack.IsValid(); }
	void ShowOrHideFramesTrack(bool bVisible) { ShowHideTab(FFrameInsightsTabs::FramesTrackID, bVisible); }

	bool IsFrameDetailsVisible() const { return FrameDetailsPanel.IsValid(); }
	void ShowOrHideFrameDetails(bool bVisible) { ShowHideTab(FFrameInsightsTabs::FrameDetailsID, bVisible); }

	const FFrameInsightsCommands& GetCommands() const;

protected:
	virtual const TCHAR* GetAnalyticsEventName() const override;
	virtual TSharedRef<FWorkspaceItem> CreateWorkspaceMenuGroup() override;
	virtual void RegisterTabSpawners() override;
	virtual TSharedRef<FTabManager::FLayout> CreateDefaultTabLayout() const override;
	virtual TSharedRef<SWidget> CreateToolbar(TSharedPtr<FExtender> Extender) override;

private:
	TSharedRef<SDockTab> SpawnTab_FramesTrack(const FSpawnTabArgs& Args);
	void OnFramesTrackTabClosed(TSharedRef<SDockTab> TabBeingClosed);

	TSharedRef<SDockTab> SpawnTab_FrameDetails(const FSpawnTabArgs& Args);
	void OnFrameDetailsTabClosed(TSharedRef<SDockTab> TabBeingClosed);

	void BindCommands();

	INSIGHTS_DECLARE_TOGGLE_COMMAND(ToggleFramesTrackVisibility)
	INSIGHTS_DECLARE_TOGGLE_COMMAND(ToggleFrameDetailsVisibility)

private:
	/** The major tab that hosts this window. */
	TWeakPtr<SDockTab> MajorTabWeak;

	/** The state of this tab. */
	FFrameInsightsTabState TabState;

	/** The Frames graph, valid while its tab is open. */
	TSharedPtr<SFrameInsightsGraph> FramesTrack;

	/** The Frame Details panel, valid while its tab is open. */
	TSharedPtr<SWidget> FrameDetailsPanel;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
