// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreSourceControlCVars.h"
#include "LoreSourceControlModule.h"

namespace LoreSourceControlCVars
{

static int32 gAsyncSaveIntervalV2 = 1;
TAutoConsoleVariable<int32> CVarLoreRevisionControlAsyncSaveIntervalV2(
	TEXT("Lore.AsyncSaveInterval"),
	gAsyncSaveIntervalV2,
	TEXT("Configures async save interval in seconds."));

static int32 gAsyncPushIntervalV2 = 60;
TAutoConsoleVariable<int32> CVarLoreRevisionControlAsyncPushIntervalV2(
	TEXT("Lore.AsyncPushInterval"),
	gAsyncPushIntervalV2,
	TEXT("Configures async push interval in seconds."));

static bool gPruneDirectoriesEnable = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlPruneDirectoriesEnable(
	TEXT("Lore.PruneDirectories.Enable"),
	gPruneDirectoriesEnable,
	TEXT("Enables directory pruning on check-in."));

static bool gTrackDirectoriesEnable = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlTrackDirectoriesEnable(
	TEXT("Lore.TrackDirectories.Enable"),
	gTrackDirectoriesEnable,
	TEXT("Enables directory tracking on check-in."));

static bool gForceCheckInEnable = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlForceCheckInEnable(
	TEXT("Lore.ForceCheckIn.Enable"),
	gForceCheckInEnable,
	TEXT("Enables committing on check-in when none of the files changed, as Perforce submits unchanged files."));

static bool gInitialScanEnable = false;
TAutoConsoleVariable<bool> CVarLoreRevisionControlInitialScanEnable(
	TEXT("Lore.InitialScan.Enable"),
	gInitialScanEnable,
	TEXT("Enables scanning the whole repository for changes on disk in the initial status, instead of only reporting the staged and dirty files."));

static bool gOptimizeParallelOperations = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlOptimizeParallelOperations(
	TEXT("Lore.Optimize.ParallelOperations"),
	gOptimizeParallelOperations,
	TEXT("Enables optimization for parallel SCC operations when applicable."));

static bool gOptimizeLockStatus = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlOptimizeLockStatus(
	TEXT("Lore.Optimize.LockStatus"),
	gOptimizeLockStatus,
	TEXT("Enables optimization for in-place lock status updates."));

static bool gTedsLogStateUpdates = false;
TAutoConsoleVariable<bool> CVarLoreRevisionControlTedsLogStateUpdates(
	TEXT("LoreSourceControl.TEDS.LogStateUpdates"),
	gTedsLogStateUpdates,
	TEXT("Logs each Lore source control state as it is written into TEDS."));

static bool gBranchExplorerRemoteBranchesEnabled = false;
TAutoConsoleVariable<bool> CVarLoreRevisionControlBranchExplorerRemoteBranchesEnabled(
	TEXT("Lore.BranchExplorer.RemoteBranchesEnabled"),
	gBranchExplorerRemoteBranchesEnabled,
	TEXT("Lists every remote branch. When disabled, lists branches from the local store only and fetches remote state per branch."));

static bool gSharedStoreEnable = true;
TAutoConsoleVariable<bool> CVarLoreRevisionControlSharedStoreEnable(
	TEXT("Lore.SharedStore.Enable"),
	gSharedStoreEnable,
	TEXT("Makes newly created or downloaded repositories use the shared store in Saved/SourceControl/LoreStore. Existing repositories keep the store they were set up with."));

FAutoConsoleCommand CCmdLoreRevisionControlFocusConflictResolution(
	TEXT("LoreSourceControl.FocusConflictResolution"),
	TEXT("Bring conflict resolution panel into focus."),
	FConsoleCommandDelegate::CreateLambda([]() { FLoreSourceControlModule::Get().RequestConflictResolutionPanelFocus(); })
);

FAutoConsoleCommand CCmdLoreRevisionControlFocusBranchHistory(
	TEXT("LoreSourceControl.FocusBranchHistory"),
	TEXT("Bring branch history panel into focus."),
	FConsoleCommandDelegate::CreateLambda([]() { FLoreSourceControlModule::Get().RequestBranchHistoryPanelFocus(); })
);

FAutoConsoleCommand CCmdLoreRevisionControlFocusBranchExplorer(
	TEXT("LoreSourceControl.FocusBranchExplorer"),
	TEXT("Bring branch explorer panel into focus."),
	FConsoleCommandDelegate::CreateLambda([]() { FLoreSourceControlModule::Get().RequestBranchExplorerDrawerPanelFocus(); })
);

}
