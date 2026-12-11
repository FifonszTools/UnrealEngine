// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreSourceControlBranchExplorerHooks.h"
#include "ILoreSourceControlBranchExplorerController.h"
#include "SWebBrowser.h"
#include "Containers/Ticker.h"
#include "Internationalization/Culture.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

DEFINE_LOG_CATEGORY_STATIC(LogLoreBranchExplorerHooks, Log, All);

void ULoreSourceControlBranchExplorerHooks::LoreInvoke(const FString& CorrelationId, const FString& CommandName, const FString& Args)
{
	// Check to see if the invoke command can be processed immediately.
	if (FilterImmediate(CorrelationId, CommandName, Args))
	{
		return;
	}

	if (TSharedPtr<ILoreSourceControlBranchExplorerController> ActiveController = Controller)
	{
		UE_LOGF(LogLoreBranchExplorerHooks, Verbose, "Invoke: CorrelationId = %ls, CommandName = %ls, Args = %ls", *CorrelationId, *CommandName, *Args);
		ActiveController->Invoke(CorrelationId, CommandName, Args,
			FOnEvent::CreateUObject(this, &ULoreSourceControlBranchExplorerHooks::SendEvent)
		);
	}
}

bool ULoreSourceControlBranchExplorerHooks::FilterImmediate(const FString& CorrelationId, const FString& CommandName, const FString& Args)
{
	if (CommandName == TEXT("init"))
	{
		if (FInternationalization::IsAvailable())
		{
			FBranchExplorerCultureEventData EventData = {
				FInternationalization::Get().GetCurrentLanguage()->GetName(),
				FInternationalization::Get().GetCurrentLocale()->GetName()
			};
			SendEvent(CorrelationId, TEXT("editor:event"), TEXT("culture"), EventData);
		}

		// Changes are only sent when the width crosses the threshold, so a reloading graph needs the current one
		SendEvent(CorrelationId, TEXT("editor:event"), TEXT("layoutChanged"), Layout.Get());

		if (TSharedPtr<ILoreSourceControlBranchExplorerController> ActiveController = Controller)
		{
			const TSharedRef<FLoreBranchExplorerFilter> ViewFilter = ActiveController->GetViewFilter();
			TArray<FString> FilteredUserIds;
			FilteredUserIds.Reserve(ViewFilter->ShownPersonalBranchOwners.Num());

			Algo::Transform(ViewFilter->ShownPersonalBranchOwners, FilteredUserIds,
				[](const FLoreBranchExplorerUserData& User) { return User.Id; }
			);

			FBranchExplorerFilterEventData EventData = {
				ViewFilter->bShowAllPersonalBranches,
				FilteredUserIds
			};
			SendEvent(CorrelationId, TEXT("editor:event"), TEXT("filter"), EventData);

			// So the Branch Graph restores the archived branches shown after a reset, in sync with the Branch Selector
			FBranchExplorerVisibleArchivedBranchesEventData ArchivedEventData = {
				ActiveController->GetVisibleArchivedBranchIds()
			};
			SendEvent(CorrelationId, TEXT("editor:event"), TEXT("visibleArchivedBranches"), ArchivedEventData);

			// After the archived branches, which the selection may be on; with Revision Details closed the graph starts unselected, as on its first load
			if (ActiveController->IsRevisionDetailsExpanded())
			{
				// Viewing a branch doesn't change the selection, so the revision the user last selected, shown in Revision Details, is the one restored
				const FString SelectedRevisionId = ActiveController->GetSelectedRevisionId();
				FBranchExplorerSelectedRevisionEventData SelectedEventData = {
					SelectedRevisionId.IsEmpty() ? ActiveController->GetViewedBranchId() : ActiveController->GetSelectedRevisionBranchId(),
					SelectedRevisionId
				};
				SendEvent(CorrelationId, TEXT("editor:event"), TEXT("selectedRevision"), SelectedEventData);
			}

			// Rewound state only changes through events, so a reloading graph needs the current
			// value to start from.
			FBranchExplorerRewoundStateChangedEventData RewoundEventData = {
				ActiveController->IsRewound()
			};
			SendEvent(CorrelationId, TEXT("editor:event"), TEXT("rewoundStateChanged"), RewoundEventData);

			// Lore.BranchExplorer.RemoteBranchesEnabled is owned by the Lore module, which this module cannot reference.
			const IConsoleVariable* RemoteBranchesEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("Lore.BranchExplorer.RemoteBranchesEnabled"));
			FBranchExplorerFeatureFlagsEventData FeatureFlagsEventData = {
				RemoteBranchesEnabled == nullptr || RemoteBranchesEnabled->GetBool()
			};
			SendEvent(CorrelationId, TEXT("editor:event"), TEXT("featureFlags"), FeatureFlagsEventData);
		}

		return true;
	}

	return false;
}

void ULoreSourceControlBranchExplorerHooks::SendEvent(const FString& CorrelationId, const FString& CommandName, const FString& InEventName, ELoreBranchExplorerLayout InLayout)
{
	FBranchExplorerLayoutChangedEventData EventData = {
		InLayout == ELoreBranchExplorerLayout::Vertical ? TEXT("vertical") : TEXT("horizontal")
	};
	SendEvent(CorrelationId, CommandName, InEventName, EventData);
}

void ULoreSourceControlBranchExplorerHooks::SendEvent(const FString& CorrelationId, const FString& CommandName, const FString& Args)
{
	if (!WebBrowser.IsValid())
	{
		return;
	}

	FBranchExplorerEventCommand EventCommand = {
		CorrelationId,
		CommandName,
		Args
	};

	FString EventString;
	if (!ensure(FJsonObjectConverter::UStructToJsonObjectString(EventCommand, EventString, 0, 0, 0, nullptr, false)))
	{
		return;
	}

	// Build command string.
	FString CommandString = FString::Printf(TEXT("window.ue.ucs_commands.enqueueCommand(%s);"), *EventString);
	UE_LOGF(LogLoreBranchExplorerHooks, Verbose, "Send: %ls", *CommandString);

	// Queue command.
	QueuedCommands.Enqueue(MoveTemp(CommandString));

	// Schedule command delivery on the main thread.
	if (!bCommandDeliveryScheduled.exchange(true))
	{
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &ULoreSourceControlBranchExplorerHooks::Tick));
	}
}

bool ULoreSourceControlBranchExplorerHooks::Tick(float DeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ULoreSourceControlBranchExplorerHooks::Tick);

	constexpr int32  MaxCommandsPerScript = 64;
	constexpr double MaxCommandsDeliveryTime = 0.005;

	// Only read on the game thread, where the last reference to the SWebBrowser widget must be released.
	if (!WebBrowser.IsValid())
	{
		QueuedCommands.Empty();
		bCommandDeliveryScheduled = false;
		return false;
	}

	// Small scripts let the renderer handle input between them; the budget keeps the editor responsive.
	const double TimeStart = FPlatformTime::Seconds();
	const double TimeEnd = TimeStart + MaxCommandsDeliveryTime;

	FString Script;
	FString QueuedCommand;
	while (!QueuedCommands.IsEmpty())
	{
		// Build concatenated command string.
		Script.Reset();
		for (int32 CommandCount = 0; CommandCount < MaxCommandsPerScript && QueuedCommands.Dequeue(QueuedCommand); ++CommandCount)
		{
			Script += QueuedCommand;
		}

		// Execute commands.
		WebBrowser->ExecuteJavascript(Script);

		// Check if budget exceeded.
		if (FPlatformTime::Seconds() >= TimeEnd)
		{
			break;
		}
	}

	if (QueuedCommands.IsEmpty())
	{
		// SendEvent may queue a command after the IsEmpty check above but before this reset; it then
		// still sees the flag set and doesn't register a ticker. So check the queue again after the reset:
		// keep ticking if a command arrived, unless a SendEvent after the reset already registered a new ticker.
		bCommandDeliveryScheduled = false;
		return !QueuedCommands.IsEmpty() && !bCommandDeliveryScheduled.exchange(true);
	}

	return true;
}
