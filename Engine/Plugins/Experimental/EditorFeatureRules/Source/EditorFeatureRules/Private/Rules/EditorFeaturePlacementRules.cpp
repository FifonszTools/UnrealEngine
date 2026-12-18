// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "Editor.h"
#include "IPlacementModeModule.h"
#include "Misc/NamePermissionList.h"
#include "Subsystems/PlacementSubsystem.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"

namespace UE::EditorFeatureRules
{
	class FPlacementRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("PlacementRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedPlacementCategories.IsEmpty() || !Rules.PlacementFactoryAllowList.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();

			const TSharedRef<FNamePermissionList>& CategoryPermissionList = PlacementModeModule.GetCategoryPermissionList();
			for (const FName Category : Rules.DeniedPlacementCategories)
			{
				CategoryPermissionList->AddDenyListItem(FEditorFeatureRules::OwnerName, Category);
			}

			if (Rules.PlacementFactoryAllowList.IsEmpty())
			{
				return;
			}
			bItemRestrictionRegistered = PlacementModeModule.RegisterPlaceableItemRestriction(
				[FactoryAllowList = MakeShared<FResolvedClassList>(Rules.PlacementFactoryAllowList)](const TSharedPtr<FPlaceableItem>& Item)
				{
					return IsItemAllowed(Item, *FactoryAllowList);
				},
				FEditorFeatureRules::OwnerName);
		}

		virtual void Unapply() override
		{
			bItemRestrictionRegistered = false;
			if (!IPlacementModeModule::IsAvailable())
			{
				return;
			}

			IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
			PlacementModeModule.UnregisterPlaceableItemRestriction(FEditorFeatureRules::OwnerName);
			PlacementModeModule.GetCategoryPermissionList()->UnregisterOwner(FEditorFeatureRules::OwnerName);
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			if (!IPlacementModeModule::IsAvailable())
			{
				return;
			}

			IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
			if (PlacementModeModule.GetCategoryPermissionList()->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("PlacementMode CategoryPermissionList"));
			}
			if (bItemRestrictionRegistered)
			{
				OutEntries.Add(TEXT("PlacementMode PlaceableItemRestriction"));
			}
		}

	private:
		bool bItemRestrictionRegistered = false;

		// Items without an explicit factory (most entity items) are placed by whichever registered factory claims the asset.
		static UObject* ResolveFactory(const FPlaceableItem& Item)
		{
			if (UObject* Factory = Item.AssetFactory.GetObject())
			{
				return Factory;
			}
			if (Item.AssetData.IsValid() && GEditor)
			{
				if (UPlacementSubsystem* PlacementSubsystem = GEditor->GetEditorSubsystem<UPlacementSubsystem>())
				{
					return PlacementSubsystem->FindAssetFactoryFromAssetData(Item.AssetData).GetObject();
				}
			}
			return nullptr;
		}

		static bool IsItemAllowed(const TSharedPtr<FPlaceableItem>& Item, FResolvedClassList& FactoryAllowList)
		{
			const UObject* Factory = Item.IsValid() ? ResolveFactory(*Item) : nullptr;
			return Factory && FactoryAllowList.IsChildOfAny(Factory->GetClass());
		}
	};

	TUniquePtr<IEditorFeatureRuleArea> MakePlacementRules()
	{
		return MakeUnique<FPlacementRules>();
	}
}
