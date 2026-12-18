// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"

namespace UE::EditorFeatureRules
{
	class FAssetRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("AssetRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return !Rules.DeniedAssetClasses.IsEmpty();
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			// CreateAsset only: existing Blueprints stay visible and openable.
			const TSharedRef<FPathPermissionList>& CreateList = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
			for (const FSoftClassPath& ClassPath : Rules.DeniedAssetClasses)
			{
				if (!ClassPath.IsNull())
				{
					CreateList->AddDenyListItem(FEditorFeatureRules::OwnerName, ClassPath.ToString());
				}
			}
		}

		virtual void Unapply() override
		{
			if (FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
			{
				IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset)->UnregisterOwner(FEditorFeatureRules::OwnerName);
			}
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			if (!FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
			{
				return;
			}

			const IAssetTools& AssetTools = IAssetTools::Get();
			if (AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset)->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("AssetClassPathPermissionList(CreateAsset)"));
			}
			if (AssetTools.GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset)->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("AssetClassPathPermissionList(ViewAsset)"));
			}
		}
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeAssetRules()
	{
		return MakeUnique<FAssetRules>();
	}
}
