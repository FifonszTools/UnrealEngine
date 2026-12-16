// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "HAL/IConsoleManager.h"
#include "Logging/LogMacros.h"
#include "Misc/Optional.h"
#include "Modules/ModuleInterface.h"
#include "Templates/SharedPointer.h"
#include "ToolsetCore/ToolsetRegistration.h"

class FSpawnTabArgs;
class SCommonUITreeGraphWindow;
class SDockTab;

COMMONUIDEBUGGING_API DECLARE_LOG_CATEGORY_EXTERN(LogCommonUIDebugging, Log, All);

/**
 * Editor-side CommonUI debugging: the activation/routing event logger, the PIE query layer, the
 * in-viewport activation/focus overlay, and the Event Log and Tree Graph tabs with their console
 * commands. UCommonUIDebuggerSubsystem exposes them to Python and AI tools.
 */
class FCommonUIDebuggingModule : public IModuleInterface
{
public:
	FCommonUIDebuggingModule();

	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void OnAllModuleLoadingPhasesComplete();
	void OnPreExit();
	TSharedRef<SDockTab> SpawnEventLogTab(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnTreeGraphTab(const FSpawnTabArgs& Args);
	void RegisterTabs();
	void UnregisterTabs();

	void HandleOpenTreeGraphCommand();
	void HandleCloseTreeGraphCommand();

	/** The window inside the tree graph tab while it is open. Nothing reads it yet; there is no dump console command. */
	TWeakPtr<SCommonUITreeGraphWindow> TreeGraphWindow;

	FAutoConsoleCommand OpenTreeGraphCommand;
	FAutoConsoleCommand CloseTreeGraphCommand;

	TOptional<UE::Toolset::FToolsetRegistration> DebuggerToolsetRegistration;
};
