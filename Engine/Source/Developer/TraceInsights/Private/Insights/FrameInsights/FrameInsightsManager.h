// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Ticker.h"
#include "Logging/LogMacros.h"
#include "Templates/SharedPointer.h"

// TraceInsightsCore
#include "InsightsCore/Common/AvailabilityCheck.h"

// TraceInsights
#include "Insights/IUnrealInsightsModule.h"

class FSpawnTabArgs;
class SDockTab;

namespace TraceServices
{
	class IAnalysisSession;
}

namespace UE::Insights::FrameInsights
{

class FFrameInsightsCommands;
class SFrameInsightsWindow;

DECLARE_LOG_CATEGORY_EXTERN(LogFrameInsights, Log, All);

////////////////////////////////////////////////////////////////////////////////////////////////////
/**
 * Registers the Frame Insights major tab and keeps the list of open Frame Insights windows.
 * Each window owns its own state.
 */
class FFrameInsightsManager : public TSharedFromThis<FFrameInsightsManager>, public IInsightsComponent
{
public:
	/** Creates the Frame Insights manager, only one instance can exist. */
	FFrameInsightsManager();

	/** Virtual destructor. */
	virtual ~FFrameInsightsManager();

	/** Creates an instance of the Frame Insights manager. */
	static TSharedPtr<FFrameInsightsManager> CreateInstance();

	/** @return the global instance of the Frame Insights manager. It is internal to TraceInsights. */
	static TSharedPtr<FFrameInsightsManager> Get();

	//////////////////////////////////////////////////
	// IInsightsComponent

	virtual void Initialize(IUnrealInsightsModule& InsightsModule) override;
	virtual void Shutdown() override;
	virtual void RegisterMajorTabs(IUnrealInsightsModule& InsightsModule) override;
	virtual void UnregisterMajorTabs() override;

	//////////////////////////////////////////////////

	/** @return an instance of the Frame Insights commands. */
	static const FFrameInsightsCommands& GetCommands();

	/** @return true once the session has frames, so a Frame Insights tab can spawn. */
	bool IsAvailable() const { return bIsAvailable; }

	/** @return true if the session has at least one frame of any frame type. The caller holds the session read scope. */
	static bool HasFrames(const TraceServices::IAnalysisSession& Session);

	/**
	 * The decision "is the tab available for this session", the one the availability check of Tick makes.
	 * Tick calls it only with a valid session. With no session, bIsAvailable stays false and the manager refuses to spawn the tab.
	 * @return false for a null session and for a session with no frames, true once any frame type has a frame.
	 * The caller holds the session read scope when the session is not null.
	 */
	static bool IsAvailableForSession(const TraceServices::IAnalysisSession* Session);

	/** @return the number of open Frame Insights windows. */
	int32 GetNumWindows() const { return Windows.Num(); }

	/** @return the open window at Index, or null. */
	TSharedPtr<SFrameInsightsWindow> GetWindow(int32 Index) const
	{
		return Windows.IsValidIndex(Index) ? Windows[Index].Pin() : nullptr;
	}

	/** @return true if the tab spawner is registered, so a Frame Insights tab can be opened. */
	bool CanOpenTab() const;

	/**
	 * Opens a new Frame Insights tab. An open tab is never reused.
	 * @return the window of the new tab, or null if the tab could not spawn.
	 */
	TSharedPtr<SFrameInsightsWindow> OpenNewTab();

	void OnSessionChanged();

private:
	/** Checks the session for frames, done through FCoreTicker. */
	bool Tick(float DeltaTime);

	/** Called to spawn a Frame Insights major tab. */
	TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& Args);

	bool CanSpawnTab(const FSpawnTabArgs& Args) const;

	/** Callback called when a Frame Insights major tab is closed. */
	void OnTabClosed(TSharedRef<SDockTab> TabBeingClosed);

private:
	bool bIsInitialized = false;
	bool bIsAvailable = false;
	FAvailabilityCheck AvailabilityCheck;

	/** If the tab is registered in the tab manager. */
	bool bIsTabRegistered = false;

	/** Handle to the registered OnTick. */
	FTSTicker::FDelegateHandle OnTickHandle;

	/** A list of weak pointers to the open Frame Insights windows. */
	TArray<TWeakPtr<SFrameInsightsWindow>> Windows;

	/** A shared pointer to the global instance of the Frame Insights manager. */
	static TSharedPtr<FFrameInsightsManager> Instance;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
