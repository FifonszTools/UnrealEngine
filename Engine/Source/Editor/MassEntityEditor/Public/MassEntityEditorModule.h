// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/IDelegateInstance.h"
#include "Modules/ModuleInterface.h"
#include "Toolkits/AssetEditorToolkit.h"

#define UE_API MASSENTITYEDITOR_API

struct FGraphNodeClassHelper;
struct FGraphPanelNodeFactory;
class IMassEntityEditor;
class UWorld;
namespace UE::Mass::Trace
{
class FEntitiesContainerTrackCreator;
class FEntityTrackCreator;
}

/**
* The public interface to this module
*/
class FMassEntityEditorModule : public IModuleInterface, public IHasMenuExtensibility, public IHasToolBarExtensibility
{
public:
	UE_API virtual void StartupModule() override;
	UE_API virtual void ShutdownModule() override;

	virtual TSharedPtr<FExtensibilityManager> GetMenuExtensibilityManager() override
	{
		return MenuExtensibilityManager;
	}

	virtual TSharedPtr<FExtensibilityManager> GetToolBarExtensibilityManager() override
	{
		return ToolBarExtensibilityManager;
	}

	TSharedPtr<FGraphNodeClassHelper> GetProcessorClassCache()
	{
		return ProcessorClassCache;
	}

protected:
#if WITH_UNREAL_DEVELOPER_TOOLS
	static UE_API void OnWorldCleanup(UWorld* /*World*/, bool /*bSessionEnded*/, bool /*bCleanupResources*/);
	FDelegateHandle OnWorldCleanupHandle;
#endif // WITH_UNREAL_DEVELOPER_TOOLS

	TSharedPtr<FGraphNodeClassHelper> ProcessorClassCache;

	TSharedPtr<FExtensibilityManager> MenuExtensibilityManager;
	TSharedPtr<FExtensibilityManager> ToolBarExtensibilityManager;

	//~ RewindDebugger integration
	TUniquePtr<UE::Mass::Trace::FEntitiesContainerTrackCreator> EntitiesTrackCreator;
	TUniquePtr<UE::Mass::Trace::FEntitiesContainerTrackCreator> EditorEntitiesTrackCreator;
	TUniquePtr<UE::Mass::Trace::FEntityTrackCreator> EntityTrackCreator;

	/** Name of the class whose details layout this module manages, cached at startup so shutdown can query the
	 *  layout map without touching the UObject system. RegisteredSettingsLayoutHandle records the registration
	 *  this module made (if any); whether the map entry is still ours is decided at shutdown by comparing that
	 *  handle against the entry's current one. */
	FName SettingsClassName;

	/** Valid if this module registered its layout; shutdown compares it against the map entry's current handle
	 *  so it only unregisters a layout that is still ours. */
	FDelegateHandle RegisteredSettingsLayoutHandle;
};

#undef UE_API
