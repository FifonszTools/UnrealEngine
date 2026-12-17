// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IRewindDebuggerModule.h"
#include "RewindDebuggerCamera.h"
#include "RewindDebuggerAnimation.h"

namespace UE::TraceBasedDebuggers
{
class FTraceSessionsManager;
}

class FLevelEditorModule;
class FTabManager;
class SDockTab;
class SRewindDebugger;
class SRewindDebuggerDetails;
enum class EModuleChangeReason;

class FRewindDebuggerModule : public IRewindDebuggerModule
{
public:
	//~ IModuleInterface interface
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	static FRewindDebuggerModule& Get();
	virtual FName GetMainTabName() const override;
	virtual FName GetMainToolbarName() const override;
	virtual FName GetPreviewMenuName() const override;
	virtual FName GetDetailsTabName() const override;
	virtual TSharedRef<SDockTab> SpawnRewindDebuggerTab(const FSpawnTabArgs& SpawnTabArgs) override;
	virtual TSharedRef<SDockTab> SpawnRewindDebuggerDetailsTab(const FSpawnTabArgs& SpawnTabArgs) override;

	/** Returns whether the main Rewind Debugger tab is currently open. */
	bool IsMainDebuggerTabOpen() const
	{
		return RewindDebuggerWidget.IsValid();
	}

	static const FName MainToolBarName;
	static const FName RightToolBarName;
	static const FName CategoriesMenuName;
	static const FName PreviewMenuName;
	static const FName MainStatusBarName;
	static const FName MainTabName;
	static const FName DetailsTabName;
	static const FName TrackContextMenuName;

#if UE_WITH_TRACE_BASED_DEBUGGERS_ANALYSIS
public:
	/** Returns the trace sessions manager instance used by RewindDebugger */
	TSharedPtr<UE::TraceBasedDebuggers::FTraceSessionsManager>& GetTraceSessionsManager()
	{
		return TraceSessionsManager;
	}

private:
	TSharedPtr<UE::TraceBasedDebuggers::FTraceSessionsManager> TraceSessionsManager;
#endif // UE_WITH_TRACE_BASED_DEBUGGERS_ANALYSIS

private:
	/** Registers the Rewind Debugger tabs with one level editor tab manager */
	void RegisterTabSpawners(FTabManager& LevelEditorTabManager);

	/**
	 * Registers the tabs with the level editor's current tab manager and subscribes to register them with each later one.
	 * Also subscribes to the level editor's layout extensions, which apply to layouts built from then on.
	 */
	void RegisterLevelEditorExtensions(FLevelEditorModule& LevelEditorModule);

	/** Registers with the level editor once it loads, when this module started before it */
	void HandleModulesChanged(FName ModuleName, EModuleChangeReason ChangeReason);

	TSharedPtr<SRewindDebugger> RewindDebuggerWidget;

	FRewindDebuggerCamera RewindDebuggerCameraExtension;
	FRewindDebuggerAnimation RewindDebuggerAnimationExtension;

	FDelegateHandle LevelEditorTabManagerChangedHandle;
	FDelegateHandle LevelEditorLayoutExtensionHandle;
	FDelegateHandle ModulesChangedHandle;
};
