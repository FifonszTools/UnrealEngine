// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rules/EditorFeatureRuleAreas.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "Engine/Blueprint.h"
#include "Modules/ModuleManager.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"

namespace UE::EditorFeatureRules
{
	/** Hides Blueprint-generated classes unless their Blueprint asset type is allow-listed. */
	class FEditorFeatureClassViewerFilter : public IClassViewerFilter
	{
	public:
		explicit FEditorFeatureClassViewerFilter(const TArray<FSoftClassPath>& InAllowedBlueprintTypePaths)
			: AllowedBlueprintTypes(InAllowedBlueprintTypePaths)
		{
		}

		virtual bool IsClassAllowed(const FClassViewerInitializationOptions& InInitOptions, const UClass* InClass, TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			return IsLoadedClassAllowed(InClass);
		}

		virtual bool IsUnloadedClassAllowed(const FClassViewerInitializationOptions& InInitOptions, const TSharedRef<const IUnloadedBlueprintData> InUnloadedClassData, TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			const FTopLevelAssetPath ClassPath = InUnloadedClassData->GetClassPathName();
			if (const UClass* LoadedClass = FindObject<UClass>(ClassPath))
			{
				return IsLoadedClassAllowed(LoadedClass);
			}
			return IsBlueprintAssetAllowed(ClassPath);
		}

	private:
		// Native and Verse classes have no generating Blueprint and always pass (TSubclassOf<AActor> properties need them).
		bool IsLoadedClassAllowed(const UClass* InClass)
		{
			const UBlueprint* Blueprint = InClass ? UBlueprint::GetBlueprintFromClass(InClass) : nullptr;
			return !Blueprint || AllowedBlueprintTypes.IsChildOfAny(Blueprint->GetClass());
		}

		bool IsBlueprintAssetAllowed(const FTopLevelAssetPath& GeneratedClassPath)
		{
			FString AssetName = GeneratedClassPath.GetAssetName().ToString();
			AssetName.RemoveFromEnd(TEXT("_C"));

			const IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
			const FAssetData AssetData = AssetRegistry
				? AssetRegistry->GetAssetByObjectPath(FSoftObjectPath(FTopLevelAssetPath(GeneratedClassPath.GetPackageName(), FName(*AssetName))))
				: FAssetData();
			const UClass* BlueprintType = AssetData.IsValid() ? FindObject<UClass>(AssetData.AssetClassPath) : nullptr;
			return AllowedBlueprintTypes.IsChildOfAny(BlueprintType);
		}

		FResolvedClassList AllowedBlueprintTypes;
	};

	class FClassFilterRules final : public IEditorFeatureRuleArea
	{
	public:
		virtual const TCHAR* GetName() const override
		{
			return TEXT("ClassFilterRules");
		}

		virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const override
		{
			return Rules.bFilterBlueprintClasses;
		}

		virtual void Apply(const UEditorFeatureRuleSet& Rules) override
		{
			FClassViewerModule& ClassViewer = FModuleManager::LoadModuleChecked<FClassViewerModule>(TEXT("ClassViewer"));
			ClassViewer.AddOwnedGlobalClassViewerFilter(FEditorFeatureRules::OwnerName, MakeShared<FEditorFeatureClassViewerFilter>(Rules.ClassPickerBlueprintAllowList));
		}

		virtual void Unapply() override
		{
			if (FClassViewerModule* ClassViewer = FModuleManager::GetModulePtr<FClassViewerModule>(TEXT("ClassViewer")))
			{
				ClassViewer->RemoveOwnedGlobalClassViewerFilter(FEditorFeatureRules::OwnerName);
			}
		}

		virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const override
		{
			const FClassViewerModule* ClassViewer = FModuleManager::GetModulePtr<FClassViewerModule>(TEXT("ClassViewer"));
			if (ClassViewer && ClassViewer->GetOwnedGlobalClassViewerFilters().Contains(FEditorFeatureRules::OwnerName))
			{
				OutEntries.Add(TEXT("FClassViewerModule owned global class viewer filter"));
			}
		}
	};

	TUniquePtr<IEditorFeatureRuleArea> MakeClassFilterRules()
	{
		return MakeUnique<FClassFilterRules>();
	}
}
