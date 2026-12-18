// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Algo/AnyOf.h"
#include "Engine/Blueprint.h"
#include "ILevelEditor.h"
#include "ISCSEditorUICustomization.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "EditorFeatureRulesSettings.h"

namespace UE::EditorFeatureRules
{
	class FEditorFeatureSCSEditorUICustomization : public ISCSEditorUICustomization
	{
	public:
		// Hides the "Blueprint/Add Script" creation button on native actors. Blueprint actors keep the
		// "Edit Blueprint" combo, Create Child entry included.
		virtual bool HideBlueprintButtons(TArrayView<UObject*> Context) const override
		{
			return !Algo::AnyOf(Context, [](const UObject* Object)
			{
				return Object && UBlueprint::GetBlueprintFromClass(Object->GetClass()) != nullptr;
			});
		}
	};

	class FScsRules final : public IEditorFeatureRuleArea
	{
	public:
		// At engine exit the area is destroyed without Unapply, so the raw delegate binding is removed here.
		virtual ~FScsRules() override
		{
			if (FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				LevelEditorModule->OnLevelEditorCreated().Remove(LevelEditorCreatedHandle);
			}
		}

		virtual const TCHAR* GetName() const override
		{
			return TEXT("ScsRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return Rules.bHideAddScriptButton;
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			Customization = MakeShared<FEditorFeatureSCSEditorUICustomization>();

			// The level editor is usually created after PostEngineInit, and can be recreated.
			FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
			LevelEditorCreatedHandle = LevelEditorModule.OnLevelEditorCreated().AddRaw(this, &FScsRules::AddToLevelEditor);
			AddToLevelEditor(LevelEditorModule.GetFirstLevelEditor());
		}

		virtual void Unapply() override
		{
			if (FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				LevelEditorModule->OnLevelEditorCreated().Remove(LevelEditorCreatedHandle);
			}
			LevelEditorCreatedHandle.Reset();

			if (const TSharedPtr<ILevelEditor> LevelEditor = CustomizedLevelEditor.Pin())
			{
				LevelEditor->RemoveActorDetailsSCSEditorUICustomization(Customization);
			}
			CustomizedLevelEditor.Reset();
			Customization.Reset();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			if (LevelEditorCreatedHandle.IsValid())
			{
				OutEntries.Add(TEXT("FLevelEditorModule::OnLevelEditorCreated"));
			}
			if (CustomizedLevelEditor.IsValid())
			{
				OutEntries.Add(TEXT("ILevelEditor ActorDetailsSCSEditorUICustomization"));
			}
		}

	private:
		void AddToLevelEditor(TSharedPtr<ILevelEditor> LevelEditor)
		{
			if (!LevelEditor.IsValid() || !Customization.IsValid() || CustomizedLevelEditor.Pin() == LevelEditor)
			{
				return;
			}

			if (const TSharedPtr<ILevelEditor> Previous = CustomizedLevelEditor.Pin())
			{
				Previous->RemoveActorDetailsSCSEditorUICustomization(Customization);
			}
			LevelEditor->AddActorDetailsSCSEditorUICustomization(Customization);
			CustomizedLevelEditor = LevelEditor;
		}

		TSharedPtr<ISCSEditorUICustomization> Customization;
		TWeakPtr<ILevelEditor> CustomizedLevelEditor;
		FDelegateHandle LevelEditorCreatedHandle;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeScsRules()
	{
		return MakeUnique<FScsRules>();
	}
}
