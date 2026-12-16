// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbToolsetModule.h"

#include "Modules/ModuleManager.h"
#include "VerbSubsystem.h"
#include "VerbToolset.h"
#include "VerbTraceRecorder.h"

// The tools read core state that only exists when the core is built with editor tooling. A .uplugin that lets this module
// into a non-editor or Shipping target fails here, with this message, instead of at link time.
static_assert(UE_VERB_WITH_EDITOR_TOOLING, "VerbToolset needs UE_VERB_WITH_EDITOR_TOOLING (an editor, non-Shipping target).");

void FVerbToolsetModule::StartupModule()
{
	// Not started here by default: the first tool call starts it, so broadcasts pay nothing for it until the tools are used.
	Recorder = MakeUnique<UE::VerbToolset::FVerbTraceRecorder>();
	Recorder->StartAtModuleStartup();

	Registration.Emplace(UVerbToolset::StaticClass());
}

void FVerbToolsetModule::ShutdownModule()
{
	Registration.Reset();
	Recorder.Reset();
}

FVerbToolsetModule* FVerbToolsetModule::GetIfLoaded()
{
	return FModuleManager::GetModulePtr<FVerbToolsetModule>(TEXT("VerbToolset"));
}

bool FVerbToolsetModule::IsToolsetRegistered() const
{
	return Registration.IsSet() && Registration->IsRegistered();
}

IMPLEMENT_MODULE(FVerbToolsetModule, VerbToolset)
