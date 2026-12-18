// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Containers/Array.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Commands/UICommandInfo.h"
#include "Framework/Commands/UICommandList.h"
#include "LevelEditor.h"
#include "LevelEditorActions.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesLog.h"
#include "EditorFeatureRulesSettings.h"

namespace UE::EditorFeatureRules
{
	class FActorCommandRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("ActorCommandRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedEditorModes.IsEmpty() || !Rules.DisabledLevelEditorCommands.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			DenyEditorModes(Rules.DeniedEditorModes);
			DisableLevelEditorCommands(Rules.DisabledLevelEditorCommands);
		}

		virtual void Unapply() override
		{
			UAssetEditorSubsystem* AssetEditorSubsystem = GetAssetEditorSubsystem();
			if (AssetEditorSubsystem && AssetEditorSubsystem->GetAllowedEditorModes().UnregisterOwner(FEditorFeatureRules::OwnerName))
			{
				AssetEditorSubsystem->OnEditorModesChanged().Broadcast();
			}

			RestoreLevelEditorCommands();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			UAssetEditorSubsystem* AssetEditorSubsystem = GetAssetEditorSubsystem();
			if (AssetEditorSubsystem && AssetEditorSubsystem->GetAllowedEditorModes().GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("AssetEditorSubsystem AllowedEditorModes"));
			}
			if (!DisabledCommands.IsEmpty())
			{
				OutEntries.Add(TEXT("LevelEditor GlobalLevelEditorActions"));
			}
		}

	private:
		static UAssetEditorSubsystem* GetAssetEditorSubsystem()
		{
			return GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
		}

		static void DenyEditorModes(const TArray<FName>& DeniedModes)
		{
			UAssetEditorSubsystem* AssetEditorSubsystem = GetAssetEditorSubsystem();
			if (!AssetEditorSubsystem || DeniedModes.IsEmpty())
			{
				return;
			}

			FNamePermissionList& AllowedModes = AssetEditorSubsystem->GetAllowedEditorModes();
			for (const FName ModeId : DeniedModes)
			{
				if (ModeId.IsNone())
				{
					continue;
				}
				AllowedModes.AddDenyListItem(FEditorFeatureRules::OwnerName, ModeId);
			}

			ExitDeniedModes(DeniedModes);

			AssetEditorSubsystem->OnEditorModesChanged().Broadcast();
		}

		// GLevelEditorModeTools() ensures if called before the level editor exists (startup Apply at PostEngineInit).
		static void ExitDeniedModes(const TArray<FName>& DeniedModes)
		{
			const FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
			if (!LevelEditorModule || !LevelEditorModule->GetFirstLevelEditor().IsValid())
			{
				return;
			}

			FEditorModeTools& ModeTools = GLevelEditorModeTools();
			bool bExitedMode = false;
			for (const FName ModeId : DeniedModes)
			{
				if (!ModeId.IsNone() && ModeTools.IsModeActive(ModeId))
				{
					ModeTools.DeactivateMode(ModeId);
					bExitedMode = true;
				}
			}
			if (bExitedMode && !ModeTools.IsDefaultModeActive())
			{
				ModeTools.ActivateDefaultMode();
			}
		}

		// Relies on the level editor mapping its global commands once, at module startup: a later remap would drop the disable.
		void DisableLevelEditorCommands(const TArray<FName>& CommandNames)
		{
			const FLevelEditorModule* LevelEditorModule = CommandNames.IsEmpty() ? nullptr : FModuleManager::LoadModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
			if (!LevelEditorModule)
			{
				return;
			}

			const TSharedRef<FUICommandList> CommandList = LevelEditorModule->GetGlobalLevelEditorActions();
			const FName ContextName = FLevelEditorCommands::Get().GetContextName();
			for (const FName CommandName : CommandNames)
			{
				const TSharedPtr<FUICommandInfo> Command = FInputBindingManager::Get().FindCommandInContext(ContextName, CommandName);
				if (!Command || !CommandList->IsActionMapped(Command))
				{
					UE_LOGF(LogEditorFeatureRules, Warning, "Level editor command %ls is not mapped; it is not disabled.", *CommandName.ToString());
					continue;
				}
				if (DisabledCommands.ContainsByPredicate([&Command](const FDisabledCommand& Disabled) { return Disabled.Key == Command; }))
				{
					continue;
				}

				const FUIAction OriginalAction = *CommandList->GetActionForCommand(Command);
				// Disabled rather than unmapped: an unmapped command is looked up in the parent and child command lists.
				FUIAction DisabledAction = OriginalAction;
				DisabledAction.CanExecuteAction = FCanExecuteAction::CreateLambda([]() { return false; });
				CommandList->UnmapAction(Command);
				CommandList->MapAction(Command, DisabledAction);
				DisabledCommands.Emplace(Command, OriginalAction);
			}
		}

		void RestoreLevelEditorCommands()
		{
			if (const FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				const TSharedRef<FUICommandList> CommandList = LevelEditorModule->GetGlobalLevelEditorActions();
				for (const FDisabledCommand& Disabled : DisabledCommands)
				{
					CommandList->UnmapAction(Disabled.Key);
					CommandList->MapAction(Disabled.Key, Disabled.Value);
				}
			}
			DisabledCommands.Reset();
		}

		/** A disabled level editor command and the action it had before. */
		using FDisabledCommand = TPair<TSharedPtr<FUICommandInfo>, FUIAction>;
		TArray<FDisabledCommand> DisabledCommands;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeActorCommandRules()
	{
		return MakeUnique<FActorCommandRules>();
	}
}
