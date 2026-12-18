// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "ToolMenus.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesLog.h"
#include "EditorFeatureRulesSettings.h"

namespace UE::EditorFeatureRules
{
	class FMenuRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("MenuRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedMenuEntries.IsEmpty() || !Rules.HiddenMenuSections.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			UToolMenus* ToolMenus = UToolMenus::TryGet();
			if (!ToolMenus)
			{
				UE_LOGF(LogEditorFeatureRules, Warning, "ToolMenus is not available; menu rules not applied.");
				return;
			}

			// Many menus register lazily (LevelEditor.ActorContextMenu on first open), so rules are kept by name for those.
			TSet<FName> UnregisteredMenus;
			auto NoteMenu = [ToolMenus, &UnregisteredMenus](const FName MenuName)
			{
				if (!ToolMenus->IsMenuRegistered(MenuName))
				{
					UnregisteredMenus.Add(MenuName);
				}
			};

			int32 NumDenied = 0;
			for (const FEditorFeatureMenuRule& Rule : Rules.DeniedMenuEntries)
			{
				if (!IsValidRule(Rule, TEXT("DeniedMenuEntries")))
				{
					continue;
				}
				NoteMenu(Rule.Menu);
				ToolMenus->AddRuntimeMenuCustomization(Rule.Menu)->MenuPermissions.AddDenyListItem(FEditorFeatureRules::OwnerName, Rule.Name);
				++NumDenied;
			}

			for (const FEditorFeatureMenuRule& Rule : Rules.HiddenMenuSections)
			{
				if (!IsValidRule(Rule, TEXT("HiddenMenuSections")))
				{
					continue;
				}
				NoteMenu(Rule.Menu);
				FCustomizedToolMenu* Customization = ToolMenus->AddRuntimeMenuCustomization(Rule.Menu);

				FHiddenSection& Hidden = HiddenSections.AddDefaulted_GetRef();
				Hidden.Menu = Rule.Menu;
				Hidden.Section = Rule.Name;
				if (const FCustomizedToolMenuSection* Existing = Customization->FindSection(Rule.Name))
				{
					Hidden.PreviousVisibility = Existing->Visibility;
				}
				else
				{
					Hidden.bAddedSection = true;
				}
				Customization->AddSection(Rule.Name)->Visibility = ECustomizedToolMenuVisibility::Hidden;
			}

			for (const FName MenuName : UnregisteredMenus)
			{
				UE_LOGF(LogEditorFeatureRules, Verbose, "Menu %ls is not registered yet; its rules apply once it is.", *MenuName.ToString());
			}
			UE_LOGF(LogEditorFeatureRules, Verbose, "Menu rules: %d entries denied, %d sections hidden.", NumDenied, HiddenSections.Num());

			ToolMenus->RefreshAllWidgets();
		}

		virtual void Unapply() override
		{
			UToolMenus* ToolMenus = UToolMenus::TryGet();
			if (!ToolMenus)
			{
				HiddenSections.Reset();
				return;
			}

			ToolMenus->UnregisterRuntimeMenuCustomizationOwner(FEditorFeatureRules::OwnerName);

			// Reverse order so duplicate rules restore the original state.
			for (int32 Index = HiddenSections.Num() - 1; Index >= 0; --Index)
			{
				const FHiddenSection& Hidden = HiddenSections[Index];
				if (FCustomizedToolMenu* Customization = ToolMenus->FindRuntimeMenuCustomization(Hidden.Menu))
				{
					if (Hidden.bAddedSection)
					{
						Customization->Sections.Remove(Hidden.Section);
					}
					else if (FCustomizedToolMenuSection* Section = Customization->FindSection(Hidden.Section))
					{
						Section->Visibility = Hidden.PreviousVisibility;
					}
				}
			}
			HiddenSections.Reset();

			ToolMenus->RefreshAllWidgets();
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			UToolMenus* ToolMenus = UToolMenus::TryGet();
			if (!ToolMenus)
			{
				return;
			}

			TSet<FName> MenuNames;
			for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
			{
				const UEditorFeatureRuleSet& Rules = FEditorFeatureRules::GetRules((EEditorFeatureRuleSet)Set);
				for (const FEditorFeatureMenuRule& Rule : Rules.DeniedMenuEntries)
				{
					MenuNames.Add(Rule.Menu);
				}
				for (const FEditorFeatureMenuRule& Rule : Rules.HiddenMenuSections)
				{
					MenuNames.Add(Rule.Menu);
				}
			}

			for (const FName MenuName : MenuNames)
			{
				const FCustomizedToolMenu* Customization = ToolMenus->FindRuntimeMenuCustomization(MenuName);
				if (Customization && (Customization->MenuPermissions.GetOwnerNames().Contains(FEditorFeatureRules::OwnerName)
					|| Customization->SuppressExtenders.Contains(FEditorFeatureRules::OwnerName)))
				{
					OutEntries.Add(FString::Printf(TEXT("RuntimeMenuCustomization(%s)"), *MenuName.ToString()));
				}
			}

			for (const FHiddenSection& Hidden : HiddenSections)
			{
				OutEntries.Add(FString::Printf(TEXT("HiddenMenuSection(%s, %s)"), *Hidden.Menu.ToString(), *Hidden.Section.ToString()));
			}
		}

	private:
		// Section visibility is not owner-scoped, so remember what we changed.
		struct FHiddenSection
		{
			FName Menu;
			FName Section;
			ECustomizedToolMenuVisibility PreviousVisibility = ECustomizedToolMenuVisibility::None;
			bool bAddedSection = false;
		};

		static bool IsValidRule(const FEditorFeatureMenuRule& Rule, const TCHAR* Key)
		{
			if (Rule.Menu.IsNone() || Rule.Name.IsNone())
			{
				UE_LOGF(LogEditorFeatureRules, Warning, "Skipping %ls rule with an empty menu or name (Menu=%ls, Name=%ls).", Key, *Rule.Menu.ToString(), *Rule.Name.ToString());
				return false;
			}
			return true;
		}

		TArray<FHiddenSection> HiddenSections;
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeMenuRules()
	{
		return MakeUnique<FMenuRules>();
	}
}
