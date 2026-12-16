// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Modules/ModuleInterface.h"
#include "Templates/UniquePtr.h"
#include "ToolsetCore/ToolsetRegistration.h"

namespace UE::VerbToolset
{
	class FVerbTraceRecorder;
}

/** Editor-only module: owns the verb trace recorder and registers UVerbToolset with the toolset registry, when one is loaded. */
class FVerbToolsetModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	/** The loaded module, or null. */
	static FVerbToolsetModule* GetIfLoaded();

	/** True while UVerbToolset is registered with a toolset registry. False when no registry is loaded. */
	bool IsToolsetRegistered() const;

private:
	TUniquePtr<UE::VerbToolset::FVerbTraceRecorder> Recorder;
	TOptional<UE::Toolset::FToolsetRegistration> Registration;
};
