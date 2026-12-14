// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetaSoundAuthoringToolset.h"
#include "MetaSoundDiscoveryToolset.h"
#include "MetaSoundInspectionToolset.h"
#include "Modules/ModuleManager.h"
#include "ToolsetRegistry/UToolsetRegistry.h"

// Carries the MetaSound toolsets and the Frontend access layer they call into.
class FMetaSoundToolsetModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		UToolsetRegistry::RegisterToolsetClass(UMetaSoundDiscoveryToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(UMetaSoundInspectionToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(UMetaSoundAuthoringToolset::StaticClass());
	}

	virtual void ShutdownModule() override
	{
		UToolsetRegistry::UnregisterToolsetClass(UMetaSoundAuthoringToolset::StaticClass());
		UToolsetRegistry::UnregisterToolsetClass(UMetaSoundInspectionToolset::StaticClass());
		UToolsetRegistry::UnregisterToolsetClass(UMetaSoundDiscoveryToolset::StaticClass());
	}
};

IMPLEMENT_MODULE(FMetaSoundToolsetModule, MetaSoundToolset)
