// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleManager.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "ToolsetRegistry/UToolsetRegistry.h"

#include "PlayCheckCameraToolset.h"
#include "PlayCheckCaptureToolset.h"
#include "PlayCheckDriveToolset.h"
#include "PlayCheckSessionToolset.h"
#include "PlayCheckToolsetErrors.h"

class FPlayCheckToolsetModule : public IModuleInterface
{
	virtual void StartupModule() override
	{
		UToolsetRegistry::RegisterToolsetClass(UPlayCheckCaptureToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(UPlayCheckCameraToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(UPlayCheckDriveToolset::StaticClass());
		UToolsetRegistry::RegisterToolsetClass(UPlayCheckSessionToolset::StaticClass());

		// One always-on line in every connected agent's instructions, so an agent knows PlayCheck is here before it ever
		// searches the toolsets. The registry is absent only where its module is not loaded, and then no agent is connected.
		if (UE::ToolsetRegistry::FToolsetRegistry* const Registry = UE::ToolsetRegistry::FToolsetRegistry::Get())
		{
			GatherInstructionsHandle = Registry->OnGatherInstructions().AddStatic(&FPlayCheckToolsetModule::GatherInstructions);
			UE_LOGF(LogPlayCheckToolset, Verbose, "PlayCheckToolset: added its line to the agent instructions");
		}
	}

	virtual void ShutdownModule() override
	{
		if (UE::ToolsetRegistry::FToolsetRegistry* const Registry = UE::ToolsetRegistry::FToolsetRegistry::Get())
		{
			Registry->OnGatherInstructions().Remove(GatherInstructionsHandle);
		}
		GatherInstructionsHandle.Reset();
		UToolsetRegistry::UnregisterToolsetClass(UPlayCheckSessionToolset::StaticClass());
		UE::PlayCheckToolset::RestoreScreenMessages();
		UToolsetRegistry::UnregisterToolsetClass(UPlayCheckDriveToolset::StaticClass());
		UToolsetRegistry::UnregisterToolsetClass(UPlayCheckCameraToolset::StaticClass());
		UToolsetRegistry::UnregisterToolsetClass(UPlayCheckCaptureToolset::StaticClass());
	}

	static void GatherInstructions(TArray<FString>& OutInstructions)
	{
		// Skills are listed by a toolset only the editor registers, and only the editor starts play sessions, so -game and cooked
		// processes get the line without either.
		const FString EditorClause = GIsEditor
			? FString(TEXT(" Load both skills first with ToolsetRegistry.AgentSkillToolset GetSkills: skill://PlayCheck/playcheck "
				"(how to drive and film) and skill://PlayCheck/playcheck-hygiene (what counts as a check, and the verdict helper). "
				"Other agents may share this editor's one play session: check GetSessionStatus before StartSession, and pass StartSession and "
				"StopSession the same owner name."))
			: FString();
		OutInstructions.Add(FString(TEXT(
			"PlayCheck is available: after changing gameplay, animation, UI, cameras, VFX or multiplayer, drive and film the running "
			"game yourself (PlayCheckToolset.PlayCheckSessionToolset, PlayCheckToolset.PlayCheckCameraToolset, "
			"PlayCheckToolset.PlayCheckDriveToolset, PlayCheckToolset.PlayCheckCaptureToolset and PlayCheckSceneToolset.SceneQueryToolset) "
			"and read the frames and logs before calling the change done. A check counts only if it could have failed.")) + EditorClause);
	}

	FDelegateHandle GatherInstructionsHandle;
};

IMPLEMENT_MODULE(FPlayCheckToolsetModule, PlayCheckToolset)
