// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Modules/ModuleInterface.h"
#include "SlateFwd.h"
#include "Templates/SharedPointer.h"
#include "UObject/StrongObjectPtr.h"

class FSpawnTabArgs;
class SDockTab;
class UDeviceProfile;
class UTextureLODSettings;

/**
 * Device Profile Editor module
 */
class FDeviceProfileEditorModule : public IModuleInterface
{

public:

	//~ Begin IModuleInterface Interface
	virtual void StartupModule() override;

	virtual void ShutdownModule() override;
	//~ End IModuleInterface Interface

public:
	/**
	 * Create the slate UI for the Device Profile Editor
	 */
	static TSharedRef<SDockTab> SpawnDeviceProfileEditorTab( const FSpawnTabArgs& SpawnTabArgs );

private:
	/** Copies of the device profiles as loaded from config, which saving to defaults compares against. Empty in commandlets. */
	TArray<TStrongObjectPtr<UDeviceProfile>> ProfileBackups;

	/** Copies of the profiles' texture LOD settings as loaded from config, each inside its profile's copy. */
	TArray<TStrongObjectPtr<UTextureLODSettings>> TextureLODSettingsBackups;
};
