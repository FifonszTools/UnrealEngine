// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Modules/ModuleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogVerbFramework, Log, All);

/** Interface of the Verb runtime module */
class IVerbModule : public IModuleInterface
{
public:
	/** Loads the Verb module if needed and returns it. Asserts if it cannot be loaded */
	static inline IVerbModule& Get()
	{
		return FModuleManager::LoadModuleChecked<IVerbModule>("Verb");
	}
};
