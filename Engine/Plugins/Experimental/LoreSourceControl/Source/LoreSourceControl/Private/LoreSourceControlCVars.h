// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"

namespace LoreSourceControlCVars
{

// The interval for the async save timer.
extern TAutoConsoleVariable<int32> CVarLoreRevisionControlAsyncSaveIntervalV2;

// The interval for the async push timer.
extern TAutoConsoleVariable<int32> CVarLoreRevisionControlAsyncPushIntervalV2;

// Is the directory pruning enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlPruneDirectoriesEnable;

// Is the directory tracking enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlTrackDirectoriesEnable;

// Is committing on check-in when none of the files changed enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlForceCheckInEnable;

// Is scanning the whole repository for changes on disk in the initial status enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlInitialScanEnable;

// Is the support for parallel SCC operations enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlOptimizeParallelOperations;

// Is the support for in-place lock status updates enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlOptimizeLockStatus;

// Is the diagnostic logging of source control states written into TEDS enabled or not?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlTedsLogStateUpdates;

// Does the branch list include every remote branch, or only local branches with remote state filled per branch?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlBranchExplorerRemoteBranchesEnabled;

// Do newly created or downloaded repositories use the shared store?
extern TAutoConsoleVariable<bool> CVarLoreRevisionControlSharedStoreEnable;

}