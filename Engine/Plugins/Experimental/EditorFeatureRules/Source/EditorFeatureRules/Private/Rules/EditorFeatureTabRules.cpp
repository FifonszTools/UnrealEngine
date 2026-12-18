// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/NamePermissionList.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "Widgets/Docking/SDockTab.h"

namespace UE::EditorFeatureRules
{
	class FTabRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("TabRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedGlobalTabs.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			const TSharedRef<FGlobalTabmanager>& GlobalTabManager = FGlobalTabmanager::Get();
			for (const FName TabId : Rules.DeniedGlobalTabs)
			{
				GlobalTabManager->GetTabPermissionList()->AddDenyListItem(FEditorFeatureRules::OwnerName, TabId);
			}

			// The permission list only gates spawning; tabs that are already open stay open.
			if (FSlateApplication::IsInitialized())
			{
				for (const FName TabId : Rules.DeniedGlobalTabs)
				{
					if (const TSharedPtr<SDockTab> LiveTab = GlobalTabManager->FindExistingLiveTab(FTabId(TabId)))
					{
						if (LiveTab->RequestCloseTab())
						{
							ClosedTabs.Add(TabId);
						}
					}
				}
			}
		}

		virtual void Unapply() override
		{
			const TSharedRef<FGlobalTabmanager>& GlobalTabManager = FGlobalTabmanager::Get();
			GlobalTabManager->GetTabPermissionList()->UnregisterOwner(FEditorFeatureRules::OwnerName);

			if (FSlateApplication::IsInitialized())
			{
				for (const FName TabId : ClosedTabs)
				{
					GlobalTabManager->TryInvokeTab(FTabId(TabId));
				}
			}
			ClosedTabs.Reset();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			if (FGlobalTabmanager::Get()->GetTabPermissionList()->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("FGlobalTabmanager TabPermissionList"));
			}
		}

	private:
		// Tabs closed on apply, reopened on unapply.
		TArray<FName> ClosedTabs;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeTabRules()
	{
		return MakeUnique<FTabRules>();
	}
}
