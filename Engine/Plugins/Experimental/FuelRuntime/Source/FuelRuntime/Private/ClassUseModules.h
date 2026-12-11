// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"

class UClass;

/*
 * Starting the module a native class comes from when the class is first used. A module's library can be loaded, and its
 * classes registered, without the module having started: loading a module that links against it loads it. Its classes
 * then work until they reach what the module's startup sets up (a PCG graph asserts on its module when a node is added).
 * Using a class means constructing an object of it, or asking the engine for it as a subsystem.
 */
namespace UE::Fuel::ClassUseModules
{
	/**
	 * Starts the module that ClassToUse's nearest native class comes from (OnDemandModules::StartModule), if it hasn't
	 * started. Does nothing before StartModulesOnClassUse, off the game thread, while a module is loading, or once the
	 * engine is exiting. Use says what ClassToUse is being used for, for the log.
	 *
	 * @return Whether the module has started.
	 */
	bool StartModuleForClass(const UClass* ClassToUse, const TCHAR* Use);

	/**
	 * From now on, constructing an object on the game thread starts the module of its class, and StartModuleForClass
	 * starts modules. Before this, during boot, neither happens. Undone at shutdown. Game thread only, and unsupported with a
	 * separate async loading thread.
	 */
	void StartModulesOnClassUse();
}
