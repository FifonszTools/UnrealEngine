// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FrameInsightsManager.h"

#include "Framework/Docking/TabManager.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "Internationalization/Internationalization.h"
#include "Modules/ModuleManager.h"
#include "Widgets/Docking/SDockTab.h"

// TraceServices
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"

// TraceInsights
#include "Insights/Common/InsightsMenuBuilder.h"
#include "Insights/FrameInsights/FrameInsightsCommands.h"
#include "Insights/FrameInsights/Widgets/SFrameInsightsWindow.h"
#include "Insights/InsightsManager.h"
#include "Insights/InsightsStyle.h"

#define LOCTEXT_NAMESPACE "UE::Insights::FrameInsights"

namespace UE::Insights::FrameInsights
{

DEFINE_LOG_CATEGORY(LogFrameInsights);

TSharedPtr<FFrameInsightsManager> FFrameInsightsManager::Instance = nullptr;

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FFrameInsightsManager> FFrameInsightsManager::Get()
{
	return FFrameInsightsManager::Instance;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FFrameInsightsManager> FFrameInsightsManager::CreateInstance()
{
	ensure(!FFrameInsightsManager::Instance.IsValid());
	if (FFrameInsightsManager::Instance.IsValid())
	{
		FFrameInsightsManager::Instance.Reset();
	}

	FFrameInsightsManager::Instance = MakeShared<FFrameInsightsManager>();

	return FFrameInsightsManager::Instance;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FFrameInsightsManager::FFrameInsightsManager()
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FFrameInsightsManager::~FFrameInsightsManager()
{
	ensure(!bIsInitialized);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameInsightsManager::Initialize(IUnrealInsightsModule& InsightsModule)
{
	ensure(!bIsInitialized);
	if (bIsInitialized)
	{
		return;
	}
	bIsInitialized = true;

	UE_LOGF(LogFrameInsights, Log, "Initialize");

	FFrameInsightsCommands::Register();

	// The ticker checks the session for frames.
	OnTickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FFrameInsightsManager::Tick), 0.0f);

	FInsightsManager::Get()->GetSessionChangedEvent().AddSP(this, &FFrameInsightsManager::OnSessionChanged);

	// The session may exist already, when this manager is created after it.
	OnSessionChanged();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameInsightsManager::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}
	bIsInitialized = false;

	FInsightsManager::Get()->GetSessionChangedEvent().RemoveAll(this);

	FTSTicker::RemoveTicker(OnTickHandle);

	FFrameInsightsCommands::Unregister();

	FFrameInsightsManager::Instance.Reset();

	UE_LOGF(LogFrameInsights, Log, "Shutdown");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TSharedPtr<SDockTab> NeverReuse(const FTabId&)
{
	return nullptr;
}

void FFrameInsightsManager::RegisterMajorTabs(IUnrealInsightsModule& InsightsModule)
{
	if (!bIsTabRegistered)
	{
		bIsTabRegistered = true;
		const FInsightsMajorTabConfig& Config = InsightsModule.FindMajorTabConfig(FrameInsightsTabId);
		if (Config.bIsAvailable)
		{
			InsightsModule.AddMajorTabToDefaultLayout(FrameInsightsTabId, ETabState::ClosedTab, EMajorTabLocation::AfterMajorTab, FInsightsManagerTabs::TimingProfilerTabId);

			// Every open spawns a new tab, so two tabs can show two moments of one trace.
			FTabSpawnerEntry& TabSpawnerEntry = FGlobalTabmanager::Get()->RegisterNomadTabSpawner(FrameInsightsTabId,
					FOnSpawnTab::CreateSP(this, &FFrameInsightsManager::SpawnTab),
					FCanSpawnTab::CreateSP(this, &FFrameInsightsManager::CanSpawnTab))
				.SetReuseTabMethod(FOnFindTabToReuse::CreateStatic(&NeverReuse))
				.SetDisplayName(Config.TabLabel.IsSet() ? Config.TabLabel.GetValue() : LOCTEXT("FrameInsightsTabTitle", "Frame Insights"))
				.SetTooltipText(Config.TabTooltip.IsSet() ? Config.TabTooltip.GetValue() : LOCTEXT("FrameInsightsTooltipText", "Open a new Frame Insights tab."))
				.SetIcon(Config.TabIcon.IsSet() ? Config.TabIcon.GetValue() : FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.FrameInsights"));

			TSharedRef<FWorkspaceItem> Group = Config.WorkspaceGroup.IsValid() ? Config.WorkspaceGroup.ToSharedRef() : FInsightsManager::Get()->GetInsightsMenuBuilder()->GetInsightsToolsGroup();
			TabSpawnerEntry.SetGroup(Group);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameInsightsManager::UnregisterMajorTabs()
{
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(FrameInsightsTabId);
	bIsTabRegistered = false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FFrameInsightsCommands& FFrameInsightsManager::GetCommands()
{
	return FFrameInsightsCommands::Get();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FFrameInsightsManager::CanOpenTab() const
{
	return FGlobalTabmanager::Get()->HasTabSpawner(FrameInsightsTabId);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<SFrameInsightsWindow> FFrameInsightsManager::OpenNewTab()
{
	if (!CanOpenTab())
	{
		UE_LOGF(LogFrameInsights, Warning, "Cannot open a Frame Insights tab: the tab is not registered in this host.");
		return nullptr;
	}

	// The spawner never reuses a tab, and the new tab exists when the call returns.
	TSharedPtr<SDockTab> DockTab = FGlobalTabmanager::Get()->TryInvokeTab(FTabId(FrameInsightsTabId));
	if (!DockTab.IsValid())
	{
		return nullptr;
	}

	return StaticCastSharedRef<SFrameInsightsWindow>(DockTab->GetContent());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<SDockTab> FFrameInsightsManager::SpawnTab(const FSpawnTabArgs& Args)
{
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.TabRole(ETabRole::NomadTab);

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateSP(this, &FFrameInsightsManager::OnTabClosed));

	TSharedRef<SFrameInsightsWindow> Window = SNew(SFrameInsightsWindow, DockTab, Args.GetOwnerWindow());
	DockTab->SetContent(Window);

	Windows.Add(Window);

	return DockTab;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FFrameInsightsManager::CanSpawnTab(const FSpawnTabArgs& Args) const
{
	return bIsAvailable;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FFrameInsightsManager::IsAvailableForSession(const TraceServices::IAnalysisSession* Session)
{
	return Session != nullptr && HasFrames(*Session);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FFrameInsightsManager::HasFrames(const TraceServices::IAnalysisSession& Session)
{
	const TraceServices::IFrameProvider& FramesProvider = TraceServices::ReadFrameProvider(Session);
	for (int32 FrameType = 0; FrameType < static_cast<int32>(TraceFrameType_Count); ++FrameType)
	{
		if (FramesProvider.GetFrameCount(static_cast<ETraceFrameType>(FrameType)) > 0)
		{
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameInsightsManager::OnTabClosed(TSharedRef<SDockTab> TabBeingClosed)
{
	TSharedRef<SFrameInsightsWindow> Window = StaticCastSharedRef<SFrameInsightsWindow>(TabBeingClosed->GetContent());

	Windows.Remove(Window);

	// Disable TabClosed delegate.
	TabBeingClosed->SetOnTabClosed(SDockTab::FOnTabClosedCallback());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameInsightsManager::OnSessionChanged()
{
	UE_LOGF(LogFrameInsights, Log, "OnSessionChanged");

	bIsAvailable = false;
	if (FInsightsManager::Get()->GetSession().IsValid())
	{
		AvailabilityCheck.Enable(1.0);
	}
	else
	{
		AvailabilityCheck.Disable();
	}

	for (const TWeakPtr<SFrameInsightsWindow>& WindowWeak : Windows)
	{
		if (TSharedPtr<SFrameInsightsWindow> Window = WindowWeak.Pin())
		{
			Window->Reset();
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FFrameInsightsManager::Tick(float DeltaTime)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();

	// Check if the session has frames (to spawn the tab), but not too often.
	// In standalone, the tab opens by itself once the session has frames, which also brings back a tab that a saved layout held.
	if (!bIsAvailable && AvailabilityCheck.Tick())
	{
		if (Session.IsValid())
		{
			{
				TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

				if (Session->IsAnalysisComplete())
				{
					// Never check again during this session.
					AvailabilityCheck.Disable();
				}

				bIsAvailable = IsAvailableForSession(Session.Get());
			}

#if !WITH_EDITOR
			// A tab is never reused, so open one only if none is open.
			if (bIsAvailable && Windows.IsEmpty() && CanOpenTab())
			{
				UE_LOGF(LogFrameInsights, Log, "Opening the \"Frame Insights\" tab...");
				constexpr bool bInvokeAsInactive = true;
				FGlobalTabmanager::Get()->TryInvokeTab(FTabId(FrameInsightsTabId), bInvokeAsInactive);
			}
#endif
		}
		else
		{
			// Do not check again until the next session changed event (see OnSessionChanged).
			AvailabilityCheck.Disable();
		}
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights

#undef LOCTEXT_NAMESPACE
