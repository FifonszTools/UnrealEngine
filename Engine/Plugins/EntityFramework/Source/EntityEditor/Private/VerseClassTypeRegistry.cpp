// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassTypeRegistry.h"
#include "Misc/NamePermissionList.h"
#include "UObject/UObjectIterator.h"
#include "Misc/PackageName.h"
#include "Misc/StringBuilder.h"
#include "Engine/Blueprint.h"
#include "AssetRegistry/AssetData.h"
#include "SolarisLoadCompilerModule.h"
#include "TedsTypeInfoModule.h"
#include "ISolarisModule.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor/EditorEngineDelegates.h"
#include "ClassIconFinder.h"
#include "SVerseClassCombo.h"
//#include "Settings/ClassViewerSettings.h"
#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "GameFeaturesSubsystem.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/CoreDelegates.h"
#include "VerseClassTypeRegistryGameFeatureObserver.h"

#define LOCTEXT_NAMESPACE "VerseClassTypeRegistry"

DEFINE_LOG_CATEGORY_STATIC(LogVerseClassTypeRegistry, Log, All);

namespace UE::VerseClassTypeRegistry
{
	static const FString CommonClassGroup(TEXT("Common"));
	// This has to stay in sync with logic in FKismetCompilerContext::FinishCompilingClass
	static const FString Prefabs(TEXT("Prefabs"));
	static const FName BPParentClassName(GET_MEMBER_NAME_CHECKED(UBlueprint, ParentClass));
	static int32 NumDeferRefreshScopes = 0;
}

FDeferVerseClassListRefreshScope::FDeferVerseClassListRefreshScope()
{
	check(IsInGameThread());
	++UE::VerseClassTypeRegistry::NumDeferRefreshScopes;
}

FDeferVerseClassListRefreshScope::~FDeferVerseClassListRefreshScope()
{
	check(IsInGameThread());
	if (ensureMsgf(UE::VerseClassTypeRegistry::NumDeferRefreshScopes > 0, TEXT("FDeferVerseClassListRefreshScope underflow")))
	{
		--UE::VerseClassTypeRegistry::NumDeferRefreshScopes;
	}
}

FVerseClassTypeRegistry::FVerseClassTypeRegistry()
	: VerseClassPermissionList(MakeShared<FPathPermissionList>(EPathPermissionListType::ClassPaths))
	, bNeedsRefreshNextTick(false)
{
	const auto HandleAdded = [](const FAssetData& Data, FVerseClassTypeRegistry* Parent)
	{
		if (Data.FindTag(UE::VerseClassTypeRegistry::BPParentClassName))
		{
			// Only care about assets that might be blueprints
			Parent->PendingAssetData.Push(Data);
		}
	};

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	AssetRegistryModule.Get().OnAssetAdded().AddStatic(HandleAdded, this);
	AssetRegistryModule.Get().OnAssetRemoved().AddStatic(HandleAdded, this);

	const auto HandleRenamed = [](const FAssetData& Data, const FString&, FVerseClassTypeRegistry* Parent)
	{
		if (Data.FindTag(UE::VerseClassTypeRegistry::BPParentClassName))
		{
			Parent->PendingAssetData.Push(Data);
		}
	};
	AssetRegistryModule.Get().OnAssetRenamed().AddStatic(HandleRenamed, this);

	FCoreUObjectDelegates::ReloadCompleteDelegate.AddRaw(this, &FVerseClassTypeRegistry::OnReloadComplete);

	Invalidate();

	ISolarisLoadCompilerModule& CompilerModule = ISolarisLoadCompilerModule::Get();
	OnBuildCompleteHandle = CompilerModule.OnBuildComplete().AddRaw(this, &FVerseClassTypeRegistry::OnScriptCompileCompleted);

	ISolarisModule& SolarisModule = ISolarisModule::Get();
	OnVersePluginDismountedHandle = SolarisModule.OnVersePluginDismounted().AddRaw(this, &FVerseClassTypeRegistry::OnVersePluginDismounted);
	// OnVersePluginDismounted isn't enough for BP classes as it is called too late and
	// BP CDO might be referencing things in the unloaded packages/projects/plugins which
	// prevents the garbage collect from cleaning all the references to these unloaded packages
	OnBlueprintGeneratedClassUnloadedHandle = FKismetEditorUtilities::OnBlueprintGeneratedClassUnloaded.AddRaw(this, &FVerseClassTypeRegistry::OnBlueprintGeneratedClassUnloaded);

	// OnVersePluginDismounted / OnBlueprintGeneratedClassUnloaded fire too late to release our strong references before
	// UPackageTools::UnloadPackages runs GC, so drop entries for objects that are about to be unloaded
	CleanupUnloadingObjectsHandle = FCoreDelegates::CleanupUnloadingObjects.AddRaw(this, &FVerseClassTypeRegistry::OnCleanupUnloadingObjects);

	// These entries reference their classes, which would block the safe delete.
	OnAssetsPreDeleteHandle = UE::Editor::Assets::OnAssetsPreDelete.AddRaw(this, &FVerseClassTypeRegistry::OnAssetsPreDelete);

	GFPObserver = NewObject<UVerseClassTypeRegistryGameFeatureObserver>();
	GFPObserver->Registry = this;
	UGameFeaturesSubsystem::Get().AddObserver(GFPObserver, UGameFeaturesSubsystem::EObserverPluginStateUpdateMode::CurrentAndFuture);
}

void FVerseClassTypeRegistry::ForceRefreshVerseClassList()
{
	ISolarisLoadCompilerModule& CompilerModule = ISolarisLoadCompilerModule::Get();
	if (!CompilerModule.HasLinkOnLoadCompleted())
	{
		// Wait for the initial link on load to complete before refreshing the verse class list, otherwise we'll try to load verse class that haven't linked yet.
		return;
	}

	if (UE::VerseClassTypeRegistry::NumDeferRefreshScopes > 0)
	{
		bNeedsRefreshNextTick = true;
		return;
	}

	UE::Editor::DataStorage::TypeInfo::FTedsTypeInfoModule* TypeInfoModule = UE::Editor::DataStorage::TypeInfo::FTedsTypeInfoModule::Get();
	if (TypeInfoModule)
	{
		TypeInfoModule->RefreshTypeInfo();
	}

	bNeedsRefreshNextTick = false;
	VerseClassList.Empty();
	VerseClassTypeList.Empty();

	struct SortComboEntry
	{
		bool operator () (const FVerseClassComboEntryPtr& A, const FVerseClassComboEntryPtr& B) const
		{
			bool bResult = false;

			// check headings first, if they are the same compare the individual entries
			int32 HeadingCompareResult = FCString::Stricmp(*A->GetHeadingText(), *B->GetHeadingText());
			if (HeadingCompareResult == 0)
			{
				if (A->GetSortPriority() == 0 && B->GetSortPriority() == 0)
				{
					bResult = FCString::Stricmp(*A->GetClassName(), *B->GetClassName()) < 0;
				}
				else
				{
					bResult = A->GetSortPriority() < B->GetSortPriority();
				}
			}
			else if (UE::VerseClassTypeRegistry::CommonClassGroup == A->GetHeadingText())
			{
				bResult = true;
			}
			else if (UE::VerseClassTypeRegistry::CommonClassGroup == B->GetHeadingText())
			{
				bResult = false;
			}
			else
			{
				bResult = HeadingCompareResult < 0;
			}

			return bResult;
		}
	};

	const FString NewHeading = LOCTEXT("NewHeading", "New").ToString();
	{
		FVerseClassComboEntryPtr NewHeader = FVerseClassComboEntry::MakeHeading(NewHeading);
		VerseClassList.Add(NewHeader);
		
		FVerseClassComboEntryPtr NewVerseClass = FVerseClassComboEntry::MakeNewVerseClassComboEntry(NewHeading, GetClassToTrack(), FVerseEntryCustomizationArgs());
		VerseClassList.Add(NewVerseClass);

		FVerseClassComboEntryPtr NewSeparator = FVerseClassComboEntry::MakeSeparator();
		VerseClassList.Add(NewSeparator);
	}

	TArray<FVerseClassComboEntryPtr> SortedClassList;
	
	FClassViewerModule& ClassViewerModule = FModuleManager::LoadModuleChecked<FClassViewerModule>("ClassViewer");
	const TSharedPtr<IClassViewerFilter>& GlobalClassFilter = ClassViewerModule.GetGlobalClassViewerFilter();
	TSharedRef<FClassViewerFilterFuncs> ClassFilterFuncs = ClassViewerModule.CreateFilterFuncs();

	TArray<FTopLevelAssetPath> InMemoryClasses;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		// If this is a subclass of the one we are tracking, not abstract, and tagged as spawnable from Kismet
		if (Class->IsChildOf(GetClassToTrack()))
		{
			InMemoryClasses.Push(Class->GetClassPathName());

			// Skip classes of Blueprints that are no longer assets, e.g. after a delete. Pushed above so the
			// on-disk pass below doesn't list them as unloaded.
			const UBlueprint* GeneratingBlueprint = UBlueprint::GetBlueprintFromClass(Class);
			if (GeneratingBlueprint && !GeneratingBlueprint->IsAsset())
			{
				continue;
			}
			
			FClassViewerInitializationOptions ClassViewerOptions = {};
			const bool bPassesClassViewerFilter = !GlobalClassFilter.IsValid() || GlobalClassFilter->IsClassAllowed(ClassViewerOptions, Class, ClassFilterFuncs);
			if (bPassesClassViewerFilter)
			{
				// Skip skeleton classes, and level prefabs: a prefab created from level_entity is not hidden like its
				// base, yet it only ever replaces a level's level_entity, so no list offers it.
				if ((!Class->HasAnyClassFlags(CLASS_Abstract) || ShouldAllowAbstractClass(Class)) &&
					!Class->HasAnyClassFlags(CLASS_HideDropDown | CLASS_Hidden | CLASS_NewerVersionExists) && 
					!FKismetEditorUtilities::IsClassABlueprintSkeleton(Class) &&
					!Class->IsChildOf<verse::level_entity>())
				{
					if (Class == GetClassToTrack())
					{
						constexpr bool bIncludeInFilter = true;
						FVerseClassComboEntryPtr NewEntry = FVerseClassComboEntry::MakeLoadedAssetEntry(NewHeading, Class, bIncludeInFilter, FVerseEntryCustomizationArgs());
						SortedClassList.Add(NewEntry);
					}
					else
					{
						TArray<FString> ClassGroupNames;
						Class->GetClassGroupNames(ClassGroupNames);

						if (ClassGroupNames.Contains(UE::VerseClassTypeRegistry::CommonClassGroup))
						{
							const bool bIncludedInFilter = ClassGroupNames.Num() <= 1;
							FVerseClassComboEntryPtr NewEntry = FVerseClassComboEntry::MakeLoadedAssetEntry(UE::VerseClassTypeRegistry::CommonClassGroup, Class, bIncludedInFilter, FVerseEntryCustomizationArgs());
							SortedClassList.Add(NewEntry);
						}

						if ((ClassGroupNames.Num() > 0 && !ClassGroupNames[0].Equals(UE::VerseClassTypeRegistry::CommonClassGroup)) || (ClassGroupNames.Num() == 0))
						{
							// If no class group name found, just add it to the default category.
							const FString ClassGroup = (ClassGroupNames.Num() > 0) ? ClassGroupNames[0] : GetClassToTrack()->GetDisplayNameText().ToString();
							constexpr bool bIncludeInFilter = true;
							FVerseClassComboEntryPtr NewEntry = FVerseClassComboEntry::MakeLoadedAssetEntry(ClassGroup, Class, bIncludeInFilter, FVerseEntryCustomizationArgs());
							SortedClassList.Add(NewEntry);
						}
					}

					FVerseClassTypeEntry Entry = { Class->GetName(), FString(), Class };
					VerseClassTypeList.Add(Entry);
				}
			}
		}
	}

	{
		// make sure that we add any user created classes immediately, generally this will not create anything (because assets have not been discovered yet), 
		// but asset discovery should be allowed to take place at any time:
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		TArray<FTopLevelAssetPath> ClassNames;
		ClassNames.Add(GetClassToTrack()->GetClassPathName());
		TSet<FTopLevelAssetPath> DerivedClassNames;
		AssetRegistryModule.Get().GetDerivedClassNames(ClassNames, TSet<FTopLevelAssetPath>(), DerivedClassNames);

		TSet<FTopLevelAssetPath> InMemoryClassesSet = TSet<FTopLevelAssetPath>(InMemoryClasses);
		TSet<FTopLevelAssetPath> OnDiskClasses = DerivedClassNames.Difference(InMemoryClassesSet);

		// Level prefabs that are not loaded yet are only known to the asset registry.
		TSet<FTopLevelAssetPath> LevelEntityClassNames;
		AssetRegistryModule.Get().GetDerivedClassNames({ verse::level_entity::StaticClass()->GetClassPathName() }, TSet<FTopLevelAssetPath>(), LevelEntityClassNames);
		OnDiskClasses = OnDiskClasses.Difference(LevelEntityClassNames);

		if (OnDiskClasses.Num() > 0)
		{
			// GetAssetsByClass call is a kludge to get the full asset paths for the blueprints we care about, Bob T. thinks 
			// that the Asset Registry could just keep asset paths:
			TArray<FAssetData> BlueprintAssetData;
			AssetRegistryModule.Get().GetAssetsByClass(UBlueprint::StaticClass()->GetClassPathName(), BlueprintAssetData, true);
			TMap<FString, FAssetData> BlueprintNames;
			for (const FAssetData& Blueprint : BlueprintAssetData)
			{
				BlueprintNames.Add(Blueprint.AssetName.ToString(), Blueprint);
			}

			TArray<FTopLevelAssetPath> VerseClassNames;
			VerseClassNames.Add(GetClassToTrack()->GetClassPathName());
			TSet<FTopLevelAssetPath> DerivedVerseClassNames;
			AssetRegistryModule.Get().GetDerivedClassNames(VerseClassNames, TSet<FTopLevelAssetPath>(), DerivedVerseClassNames);

			for (const FTopLevelAssetPath& OnDiskClass : OnDiskClasses)
			{
				FString VerseClassName = OnDiskClass.GetAssetName().ToString();
				VerseClassName.RemoveFromEnd(TEXT("_C"));

				if (VerseClassPermissionList->PassesFilter(OnDiskClass.ToString()))
				{
					FAssetData AssetData(OnDiskClass.GetPackageName(), OnDiskClass.GetPackageName(), OnDiskClass.GetAssetName(), OnDiskClass);
					if (const FAssetData* Value = BlueprintNames.Find(VerseClassName))
					{
						AssetData = *Value;
					}

					FVerseClassTypeEntry Entry = { VerseClassName, AssetData.GetObjectPathString(), nullptr };
					VerseClassTypeList.Add(Entry);

					// The blueprint is unloaded, so we need to work out which icon to use for it using its asset data
					const UClass* BlueprintIconClass = FClassIconFinder::GetIconClassForAssetData(AssetData);

					const bool bIncludeInFilter = true;
					FVerseClassComboEntryPtr NewEntry = FVerseClassComboEntry::MakeUnloadedAssetEntry(
						UE::VerseClassTypeRegistry::Prefabs,
						VerseClassName,
						FAssetIdentifier(OnDiskClass.GetPackageName(), OnDiskClass.GetAssetName()),
						AssetData.ToSoftObjectPath(),
						BlueprintIconClass,
						bIncludeInFilter
					);
					SortedClassList.Add(NewEntry);
				}
			}
		}
	}

	if (SortedClassList.Num() > 0)
	{
		Algo::Sort(SortedClassList, SortComboEntry());

		FString PreviousHeading;
		for (int32 ClassIndex = 0; ClassIndex < SortedClassList.Num(); ClassIndex++)
		{
			FVerseClassComboEntryPtr& CurrentEntry = SortedClassList[ClassIndex];

			const FString& CurrentHeadingText = CurrentEntry->GetHeadingText();
			if (CurrentHeadingText != PreviousHeading)
			{
				// This avoids a redundant separator being added to the very top of the list
				if (ClassIndex > 0)
				{
					FVerseClassComboEntryPtr NewSeparator = FVerseClassComboEntry::MakeSeparator();
					VerseClassList.Add(NewSeparator);
				}
				VerseClassList.Add(FVerseClassComboEntry::MakeHeading(CurrentHeadingText));

				PreviousHeading = CurrentHeadingText;
			}

			VerseClassList.Add(CurrentEntry);
		}
	}

	VerseClassListChanged.Broadcast();
}

void FVerseClassTypeRegistry::Tick(float)
{
	bool bRequiresRefresh = bNeedsRefreshNextTick;

	if (PendingAssetData.Num() != 0)
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));

		// Avoid querying the asset registry until it has finished discovery, 
		// as doing so may force it to update temporary caches many times:
		if (AssetRegistryModule.Get().IsLoadingAssets())
		{
			return;
		}

		TArray<FTopLevelAssetPath> ClassNames;
		ClassNames.Add(GetClassToTrack()->GetClassPathName());
		TSet<FTopLevelAssetPath> DerivedClassNames;
		AssetRegistryModule.Get().GetDerivedClassNames(ClassNames, TSet<FTopLevelAssetPath>(), DerivedClassNames);

		for (const FAssetData& Asset : PendingAssetData)
		{
			const FString TagValue = Asset.GetTagValueRef<FString>(UE::VerseClassTypeRegistry::BPParentClassName);

			FString ObjectPathString = FPackageName::ExportTextPathToObjectPath(TagValue);
			if (ObjectPathString.Len() && ObjectPathString[0] == '/')
			{
				const FTopLevelAssetPath ObjectPath(ObjectPathString);
				if (DerivedClassNames.Contains(ObjectPath))
				{
					bRequiresRefresh = true;
					break;
				}
			}
			else if (!TagValue.IsEmpty() && !TagValue.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				UE_LOGF(LogVerseClassTypeRegistry, Warning, "Found short asset name in BPParentClassName '%ls' of asset '%ls'. Skipping this asset.",
					*TagValue, *Asset.PackageName.ToString());
			}
		}
		PendingAssetData.Empty();
	}

	if (bRequiresRefresh)
	{
		ForceRefreshVerseClassList();
	}
}

void FVerseClassTypeRegistry::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (FVerseClassComboEntryPtr& ComboEntry : VerseClassList)
	{
		ComboEntry->AddReferencedObjects(Collector);
	}

	for (FVerseClassTypeEntry& TypeEntry : VerseClassTypeList)
	{
		Collector.AddReferencedObject(TypeEntry.VerseClass);
	}

	Collector.AddReferencedObject(GFPObserver);	
}

FOnVerseClassTypeListChanged& FVerseClassTypeRegistry::SubscribeToVerseClassList(TArray<FVerseClassComboEntryPtr>*& OutVerseClassList)
{
	OutVerseClassList = &VerseClassList;
	return VerseClassListChanged;
}

FOnVerseClassTypeListChanged& FVerseClassTypeRegistry::SubscribeToVerseClassList(const TArray<FVerseClassTypeEntry>*& OutVerseClassList)
{
	OutVerseClassList = &VerseClassTypeList;
	return VerseClassListChanged;
}

FOnVerseClassTypeListChanged& FVerseClassTypeRegistry::GetOnVerseClassTypeListChanged()
{
	return VerseClassListChanged;
}

int32 FVerseClassTypeRegistry::GetVerseClassListSize() const
{
	return VerseClassTypeList.Num();
}

FVerseClassTypeRegistry::~FVerseClassTypeRegistry()
{
	FCoreUObjectDelegates::ReloadCompleteDelegate.RemoveAll(this);

	if (ISolarisLoadCompilerModule::IsLoaded())
	{
		ISolarisLoadCompilerModule& CompilerModule = ISolarisLoadCompilerModule::Get();
		CompilerModule.OnBuildComplete().Remove(OnBuildCompleteHandle);
	}
	if (ISolarisModule::IsAvailable())
	{
		ISolarisModule& SolarisModule = ISolarisModule::Get();
		SolarisModule.OnVersePluginDismounted().Remove(OnVersePluginDismountedHandle);
	}
	FKismetEditorUtilities::OnBlueprintGeneratedClassUnloaded.Remove(OnBlueprintGeneratedClassUnloadedHandle);
	FCoreDelegates::CleanupUnloadingObjects.Remove(CleanupUnloadingObjectsHandle);
	UE::Editor::Assets::OnAssetsPreDelete.Remove(OnAssetsPreDeleteHandle);

	if (UObjectInitialized() && !IsEngineExitRequested())
	{
		GFPObserver->Registry = nullptr;
	}
}

void FVerseClassTypeRegistry::OnReloadComplete(EReloadCompleteReason Reason)
{
	ForceRefreshVerseClassList();
}

void FVerseClassTypeRegistry::OnScriptCompileCompleted(const TSharedRef<FSolBuildResults>& /*BuildResults*/)
{
	ForceRefreshVerseClassList();
}

void FVerseClassTypeRegistry::OnVersePluginDismounted(const IPlugin& Plugin)
{
	TStringBuilder<256> MountPoint(InPlace, TEXT('/'), Plugin.GetName(), TEXT('/'));

	bool bAnythingChanged = false;

	for (auto It = VerseClassList.CreateIterator(); It; ++It)
	{
		if (UClass* VerseClass = (*It)->GetVerseClass())
		{
			if (VerseClass->GetOutermost()->GetName().StartsWith(*MountPoint))
			{
				It.RemoveCurrentSwap();
				bAnythingChanged = true;
			}
		}
	}

	for (auto It = VerseClassTypeList.CreateIterator(); It; ++It)
	{
		if (UClass* VerseClass = (*It).VerseClass)
		{
			if (VerseClass->GetOutermost()->GetName().StartsWith(*MountPoint))
			{
				It.RemoveCurrentSwap();
				bAnythingChanged = true;
			}
		}
	}

	if (bAnythingChanged)
	{
		VerseClassListChanged.Broadcast();
	}
}

void FVerseClassTypeRegistry::OnBlueprintGeneratedClassUnloaded(UBlueprintGeneratedClass* BlueprintGeneratedClass)
{
	if (!BlueprintGeneratedClass)
	{
		return;
	}

	bool bAnythingChanged = false;
	for (auto It = VerseClassList.CreateIterator(); It; ++It)
	{
		if (UClass* VerseClass = (*It)->GetVerseClass())
		{
			if (VerseClass == BlueprintGeneratedClass)
			{
				It.RemoveCurrentSwap();
				bAnythingChanged = true;
				break;
			}
		}
	}

	for (auto It = VerseClassTypeList.CreateIterator(); It; ++It)
	{
		if (UClass* VerseClass = (*It).VerseClass)
		{
			if (VerseClass == BlueprintGeneratedClass)
			{
				It.RemoveCurrentSwap();
				bAnythingChanged = true;
				break;
			}
		}
	}

	if (bAnythingChanged)
	{
		VerseClassListChanged.Broadcast();
	}

}

void FVerseClassTypeRegistry::OnCleanupUnloadingObjects(TArrayView<UObject*> UnloadingObjects)
{
	if (UnloadingObjects.IsEmpty())
	{
		return;
	}

	const TSet<UObject*> UnloadingObjectSet(UnloadingObjects);
	int32 NumRemoved = VerseClassList.RemoveAllSwap([&UnloadingObjectSet](const FVerseClassComboEntryPtr& Entry)
	{
		return UnloadingObjectSet.Contains(Entry->GetVerseClass());
	});
	NumRemoved += VerseClassTypeList.RemoveAllSwap([&UnloadingObjectSet](const FVerseClassTypeEntry& Entry)
	{
		return UnloadingObjectSet.Contains(Entry.VerseClass);
	});

	if (NumRemoved > 0)
	{
		VerseClassListChanged.Broadcast();
	}
}

void FVerseClassTypeRegistry::OnAssetsPreDelete(const TArray<UObject*>& Objects)
{
	TSet<UObject*> DeletingClasses;
	for (UObject* Object : Objects)
	{
		if (const UBlueprint* Blueprint = Cast<UBlueprint>(Object))
		{
			DeletingClasses.Add(Blueprint->GeneratedClass.Get());
		}
		else if (Cast<UClass>(Object))
		{
			DeletingClasses.Add(Object);
		}
	}
	DeletingClasses.Remove(nullptr);
	if (DeletingClasses.IsEmpty())
	{
		return;
	}

	int32 NumRemoved = VerseClassList.RemoveAll([&DeletingClasses](const FVerseClassComboEntryPtr& Entry)
	{
		return DeletingClasses.Contains(Entry->GetVerseClass());
	});
	NumRemoved += VerseClassTypeList.RemoveAll([&DeletingClasses](const FVerseClassTypeEntry& Entry)
	{
		return DeletingClasses.Contains(Entry.VerseClass);
	});

	if (NumRemoved > 0)
	{
		VerseClassListChanged.Broadcast();
		// The delete can still be cancelled or refused: re-list what remains next tick.
		Invalidate();
	}
}

void FVerseClassTypeRegistry::InvalidateClass(TNotNull<const UClass*> ClassToUpdate)
{
	if (ClassToUpdate->IsChildOf(GetClassToTrack()))
	{
		Invalidate();
	}
}

TSharedRef<FPathPermissionList>& FVerseClassTypeRegistry::GetVerseClassPermissionList()
{
	return VerseClassPermissionList;
}

#undef LOCTEXT_NAMESPACE
