// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Framework/Docking/TabManager.h"
#include "LevelEditor.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "Widgets/Docking/SDockTab.h"

namespace UE::EditorFeatureRules
{
	class FLevelEditorTabRules final : public IEditorFeatureRuleArea
	{
	public:
		// At engine exit the area is destroyed without Unapply, so the raw delegate binding is removed here.
		virtual ~FLevelEditorTabRules() override
		{
			if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				LevelEditor->OnTabManagerChanged().Remove(TabManagerChangedHandle);
			}
		}

		virtual const TCHAR* GetName() const override
		{
			return TEXT("LevelEditorTabRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedLevelEditorTabs.IsEmpty() || !Rules.DeniedGlobalTabs.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			DeniedTabs = Rules.DeniedLevelEditorTabs;
			// The level editor's Window/Tools menus list nomad tabs through its own permission list, not the global one.
			DeniedTabs.Append(Rules.DeniedGlobalTabs);

			if (FLevelEditorModule* LevelEditor = FModuleManager::LoadModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				TabManagerChangedHandle = LevelEditor->OnTabManagerChanged().AddRaw(this, &FLevelEditorTabRules::ApplyToTabManager);
			}
			ApplyToTabManager();
		}

		virtual void Unapply() override
		{
			if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
			{
				LevelEditor->OnTabManagerChanged().Remove(TabManagerChangedHandle);
			}
			TabManagerChangedHandle.Reset();

			RemoveFromTabManager();
			DeniedTabs.Reset();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			const FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
			const TSharedPtr<FTabManager> TabManager = LevelEditor ? LevelEditor->GetLevelEditorTabManager() : nullptr;
			if (TabManager.IsValid() && TabManager->GetTabPermissionList()->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("LevelEditor TabPermissionList"));
			}
			if (TabManagerChangedHandle.IsValid())
			{
				OutEntries.Add(TEXT("FLevelEditorModule::OnTabManagerChanged binding"));
			}
		}

	private:
		void RemoveFromTabManager()
		{
			if (const TSharedPtr<FTabManager> TabManager = AppliedTabManager.Pin())
			{
				TabManager->GetTabPermissionList()->UnregisterOwner(FEditorFeatureRules::OwnerName);
				for (const FName TabId : ClosedTabs)
				{
					TabManager->TryInvokeTab(FTabId(TabId), /*bInvokeAsInactive*/ true);
				}
			}
			AppliedTabManager.Reset();
			ClosedTabs.Reset();
		}

		// Called on apply and whenever the level editor creates its tab manager, before the layout is restored.
		void ApplyToTabManager()
		{
			const FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
			const TSharedPtr<FTabManager> TabManager = LevelEditor ? LevelEditor->GetLevelEditorTabManager() : nullptr;
			if (!TabManager.IsValid() || AppliedTabManager.Pin() == TabManager)
			{
				return;
			}

			RemoveFromTabManager();

			const TSharedRef<FNamePermissionList>& PermissionList = TabManager->GetTabPermissionList();
			for (const FName TabId : DeniedTabs)
			{
				const bool bWasLive = TabManager->FindExistingLiveTab(FTabId(TabId)).IsValid();
				// Live tabs of a denied type close themselves (SDockTab::CheckTabAllowed).
				PermissionList->AddDenyListItem(FEditorFeatureRules::OwnerName, TabId);
				if (bWasLive && !TabManager->FindExistingLiveTab(FTabId(TabId)).IsValid())
				{
					ClosedTabs.Add(TabId);
				}
			}
			AppliedTabManager = TabManager;
		}

		TArray<FName> DeniedTabs;
		TWeakPtr<FTabManager> AppliedTabManager;
		// Tabs closed on apply, reopened on unapply.
		TArray<FName> ClosedTabs;
		FDelegateHandle TabManagerChangedHandle;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeLevelEditorTabRules()
	{
		return MakeUnique<FLevelEditorTabRules>();
	}
}
