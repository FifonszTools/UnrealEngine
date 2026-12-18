// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Factories/Factory.h"
#include "Framework/Docking/TabManager.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "IAssetTools.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEditor.h"
#include "Misc/AutomationTest.h"
#include "Misc/FeedbackContext.h"
#include "Modules/ModuleManager.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "VerseVM/VVMVerseClass.h"
#include "Widgets/Docking/SDockTab.h"

#if WITH_DEV_AUTOMATION_TESTS

// AddInfo events are not printed by the MTF runner, so skipped checks are also logged.
DEFINE_LOG_CATEGORY_STATIC(LogFeatureRulesBlueprintsTests, Log, All);

namespace UE::EditorFeatureRulesTests::Blueprints
{
	// Have a New Asset factory unless a rule denies the class.
	static const TCHAR* CoreDeniedAssetClasses[] =
	{
		TEXT("/Script/Engine.Blueprint"),
		TEXT("/Script/Engine.AnimBlueprint"),
		TEXT("/Script/Blutility.EditorUtilityBlueprint"),
		TEXT("/Script/Blutility.EditorUtilityWidgetBlueprint"),
		TEXT("/Script/UMGEditor.WidgetBlueprint"),
		// The Control Rig factory creates this instead of a ControlRigBlueprint while RigVM.BlueprintIndependentAssets is on.
		TEXT("/Script/ControlRig.ControlRigRuntimeAsset"),
	};

	// Blueprint enums and structs, foliage and grass types. Some have no factory in every editor, e.g. UStructureFactory
	// while user defined structs are disabled, so only the CreateAsset list is checked without a rule.
	static const TCHAR* DecidedDeniedAssetClasses[] =
	{
		TEXT("/Script/Engine.UserDefinedEnum"),
		TEXT("/Script/CoreUObject.UserDefinedStruct"),
		TEXT("/Script/Foliage.FoliageType_Actor"),
		TEXT("/Script/Foliage.FoliageType_InstancedStaticMesh"),
		TEXT("/Script/Foliage.ProceduralFoliageSpawner"),
		TEXT("/Script/Landscape.LandscapeGrassType"),
	};

	static const TCHAR* BlueprintClassPath = TEXT("/Script/Engine.Blueprint");
	static const TCHAR* BlueprintSubTypeFactories[] =
	{
		TEXT("BlueprintFactory"),
		TEXT("BlueprintInterfaceFactory"),
		TEXT("BlueprintMacroFactory"),
		TEXT("BlueprintFunctionLibraryFactory"),
	};

	static const TCHAR* EntityPrefabClassPath = TEXT("/Script/Entity.EntityPrefab");
	static const TCHAR* EntityPrefabFactoryPath = TEXT("/Script/EntityPrefabEditor.EntityPrefabFactory");

	static const TCHAR* MustStayCreatableClasses[] =
	{
		TEXT("/Script/Entity.EntityPrefab"),
		TEXT("/Script/VerseAssetsEditor.PropertyInterfaceBlueprint"),
		TEXT("/Script/VerseTypeEditor.VerseTypeEditorBlueprint"),
		TEXT("/Script/Engine.StaticMesh"),
		TEXT("/Script/Engine.Material"),
	};

	static const TCHAR* MustStayAllowedGlobalTabs[] =
	{
		TEXT("EditorSettings"),
		TEXT("VerseExplorerTab"),
		TEXT("OutputLog"),
		TEXT("ContentBrowserTab1"),
	};

	class FFakeUnloadedBlueprintData : public IUnloadedBlueprintData
	{
	public:
		explicit FFakeUnloadedBlueprintData(const FTopLevelAssetPath& InClassPath) : ClassPath(InClassPath) {}

		virtual bool HasAnyClassFlags(uint32 InFlagsToCheck) const override { return false; }
		virtual bool HasAllClassFlags(uint32 InFlagsToCheck) const override { return false; }
		virtual void SetClassFlags(uint32 InFlags) override {}
		virtual bool ImplementsInterface(const UClass* InInterface) const override { return false; }
		virtual bool IsChildOf(const UClass* InClass) const override { return InClass == UObject::StaticClass(); }
		virtual bool IsA(const UClass* InClass) const override { return false; }
		virtual const UClass* GetClassWithin() const override { return nullptr; }
		virtual const UClass* GetNativeParent() const override { return AActor::StaticClass(); }
		virtual void SetNormalBlueprintType(bool bInNormalBPType) override {}
		virtual bool IsNormalBlueprintType() const override { return true; }
		virtual TSharedPtr<FString> GetClassName() const override { return MakeShared<FString>(ClassPath.GetAssetName().ToString()); }
		virtual FTopLevelAssetPath GetClassPathName() const override { return ClassPath; }

	private:
		FTopLevelAssetPath ClassPath;
	};

	/** Rejects one native class and its children; stands in for a filter another plugin registered. */
	class FRejectClassFilter : public IClassViewerFilter
	{
	public:
		explicit FRejectClassFilter(const UClass* InRejected) : Rejected(InRejected) {}

		virtual bool IsClassAllowed(const FClassViewerInitializationOptions&, const UClass* InClass, TSharedRef<FClassViewerFilterFuncs>) override
		{
			return !InClass->IsChildOf(Rejected);
		}
		virtual bool IsUnloadedClassAllowed(const FClassViewerInitializationOptions&, const TSharedRef<const IUnloadedBlueprintData> InData, TSharedRef<FClassViewerFilterFuncs>) override
		{
			return !InData->IsChildOf(Rejected);
		}

	private:
		const UClass* Rejected;
	};

	static FClassViewerModule& GetClassViewer()
	{
		return FModuleManager::LoadModuleChecked<FClassViewerModule>(TEXT("ClassViewer"));
	}

	static bool IsAllowedByGlobalFilter(const UClass* Class)
	{
		const FClassViewerInitializationOptions Options;
		const TSharedRef<FClassViewerFilterFuncs> FilterFuncs = MakeShared<FClassViewerFilterFuncs>();
		const TSharedPtr<IClassViewerFilter> Global = GetClassViewer().GetGlobalClassViewerFilter();
		return !Global.IsValid() || Global->IsClassAllowed(Options, Class, FilterFuncs);
	}

	static bool IsUnloadedAllowedByGlobalFilter(const FTopLevelAssetPath& ClassPath)
	{
		const FClassViewerInitializationOptions Options;
		const TSharedRef<FClassViewerFilterFuncs> FilterFuncs = MakeShared<FClassViewerFilterFuncs>();
		const TSharedRef<const IUnloadedBlueprintData> Data = MakeShared<FFakeUnloadedBlueprintData>(ClassPath);
		const TSharedPtr<IClassViewerFilter> Global = GetClassViewer().GetGlobalClassViewerFilter();
		return !Global.IsValid() || Global->IsUnloadedClassAllowed(Options, Data, FilterFuncs);
	}

	// RegisterGlobalClassViewerFilter takes a ref and there is no unregister API.
	static void RestoreGlobalClassViewerFilter(const TSharedPtr<IClassViewerFilter>& Filter)
	{
		FClassViewerModule& ClassViewer = GetClassViewer();
		if (Filter.IsValid())
		{
			ClassViewer.RegisterGlobalClassViewerFilter(Filter.ToSharedRef());
		}
		else
		{
			const_cast<TSharedPtr<IClassViewerFilter>&>(ClassViewer.GetRegisteredGlobalClassViewerFilter()).Reset();
			ClassViewer.GetOnGlobalClassViewerFilterModified().Broadcast();
		}
	}

	static bool IsAssetClassRuled(const FString& ClassPath)
	{
		return IsRuledAtLaunch([&ClassPath](const UEditorFeatureRuleSet& Rules) { return Rules.DeniedAssetClasses.Contains(FSoftClassPath(ClassPath)); });
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesBlueprintsSpec, "Editor.FeatureRules.Blueprints", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TWeakObjectPtr<UBlueprint> TestBlueprint;
	TWeakObjectPtr<UBlueprint> TestPrefab;

	static bool HasFactoryFor(const TArray<UFactory*>& Factories, FStringView ClassPath)
	{
		return Factories.ContainsByPredicate([ClassPath](const UFactory* Factory)
		{
			return Factory->GetSupportedClass() && Factory->GetSupportedClass()->GetPathName() == ClassPath;
		});
	}

	static bool HasFactoryNamed(const TArray<UFactory*>& Factories, FStringView FactoryClassName)
	{
		return Factories.ContainsByPredicate([FactoryClassName](const UFactory* Factory)
		{
			return Factory->GetClass()->GetName() == FactoryClassName;
		});
	}

	UBlueprint* GetOrCreateTestBlueprint()
	{
		if (!TestBlueprint.IsValid())
		{
			UPackage* Package = GetTransientPackage();
			const FName Name = MakeUniqueObjectName(Package, UBlueprint::StaticClass(), TEXT("UE6BlueprintsTest_Actor"));
			TestBlueprint = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, Name, BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		}
		return TestBlueprint.Get();
	}

	UBlueprint* GetOrCreateTestPrefab()
	{
		if (!TestPrefab.IsValid())
		{
			const UClass* FactoryClass = FSoftClassPath(UE::EditorFeatureRulesTests::Blueprints::EntityPrefabFactoryPath).TryLoadClass<UFactory>();
			if (!FactoryClass)
			{
				return nullptr;
			}
			UFactory* Factory = NewObject<UFactory>(GetTransientPackage(), FactoryClass);
			UPackage* Package = GetTransientPackage();
			const FName Name = MakeUniqueObjectName(Package, Factory->GetSupportedClass(), TEXT("UE6BlueprintsTest_Prefab"));
			TestPrefab = Cast<UBlueprint>(Factory->FactoryCreateNew(Factory->GetSupportedClass(), Package, Name, RF_Transient, nullptr, GWarn));
		}
		return TestPrefab.Get();
	}
END_DEFINE_SPEC(FFeatureRulesBlueprintsSpec)

void FFeatureRulesBlueprintsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::Blueprints;

	It(TEXT("loads its rule data from the plugin ini"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		for (const TCHAR* ClassPath : CoreDeniedAssetClasses)
		{
			TestTrue(FString::Printf(TEXT("DeniedAssetClasses has %s"), ClassPath), Settings.DeniedAssetClasses.Contains(FSoftClassPath(ClassPath)));
		}
		for (const TCHAR* ClassPath : DecidedDeniedAssetClasses)
		{
			TestTrue(FString::Printf(TEXT("DeniedAssetClasses has %s"), ClassPath), Settings.DeniedAssetClasses.Contains(FSoftClassPath(ClassPath)));
		}
		TestFalse(TEXT("DeniedAssetClasses does not have EntityPrefab"), Settings.DeniedAssetClasses.Contains(FSoftClassPath(EntityPrefabClassPath)));
		for (const TCHAR* TabId : { TEXT("BlueprintDebugger"), TEXT("BlueprintHeaderViewApp"), TEXT("ClassViewerApp"), TEXT("GlobalFindResults_01"), TEXT("GlobalFindResults_04"), TEXT("MergeActors") })
		{
			TestTrue(FString::Printf(TEXT("DeniedGlobalTabs has %s"), TabId), Settings.DeniedGlobalTabs.Contains(FName(TabId)));
		}
		TestTrue(TEXT("DeniedMenuEntries has AssetsToolBar/OpenBlueprint"), HasMenuRule(Settings.DeniedMenuEntries, TEXT("LevelEditor.LevelEditorToolBar.AssetsToolBar"), TEXT("OpenBlueprint")));
		TestTrue(TEXT("DeniedMenuEntries has OpenBlueprint/OpenLevelBlueprint"), HasMenuRule(Settings.DeniedMenuEntries, TEXT("LevelEditor.LevelEditorToolBar.OpenBlueprint"), TEXT("OpenLevelBlueprint")));
		TestTrue(TEXT("DeniedMenuEntries has AssetContextMenu.Blueprint/CreateChildBlueprintClass"), HasMenuRule(Settings.DeniedMenuEntries, TEXT("ContentBrowser.AssetContextMenu.Blueprint"), TEXT("CreateChildBlueprintClass")));
	});

	It(TEXT("leaves a global class viewer filter of another owner in place"), [this]()
	{
		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring);
		const TSharedPtr<IClassViewerFilter> Original = GetClassViewer().GetRegisteredGlobalClassViewerFilter();
		const TSharedRef<IClassViewerFilter> Other = MakeShared<FRejectClassFilter>(APawn::StaticClass());
		GetClassViewer().RegisterGlobalClassViewerFilter(Other);

		TestTrue(TEXT("The global slot holds the other filter"), GetClassViewer().GetRegisteredGlobalClassViewerFilter() == Other);
		TestEqual(TEXT("The global filter combines it with the UE6 filter"), GetClassViewer().GetGlobalClassViewerFilter() != Other, bRuled);
		TestEqual(TEXT("The UE6 filter is registered under its owner"), GetClassViewer().GetOwnedGlobalClassViewerFilters().Contains(FEditorFeatureRules::OwnerName), bRuled);
		TestFalse(TEXT("The other filter still rejects APawn"), IsAllowedByGlobalFilter(APawn::StaticClass()));
		TestTrue(TEXT("AActor passes"), IsAllowedByGlobalFilter(AActor::StaticClass()));
		if (UBlueprint* Blueprint = GetOrCreateTestBlueprint(); TestNotNull(TEXT("Test Blueprint"), Blueprint))
		{
			TestRuled(*this, TEXT("Blueprint class allowed"), bRuled, IsAllowedByGlobalFilter(Blueprint->GeneratedClass));
		}

		RestoreGlobalClassViewerFilter(Original);
	});

	It(TEXT("registers the class filter and the Add Script customization only without Blueprint authoring"), [this]()
	{
		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring);
		const TArray<FString> Entries = GetFeatureRules().FindOwnedEntries();
		const FString Found = FString::Join(Entries, TEXT(", "));
		for (const TCHAR* Area : { TEXT("ClassFilterRules: "), TEXT("ScsRules: ") })
		{
			TestEqual(FString::Printf(TEXT("%sowns entries (found: %s)"), Area, *Found), Entries.ContainsByPredicate([Area](const FString& Entry) { return Entry.StartsWith(Area); }), bRuled);
		}
		TestFalse(FString::Printf(TEXT("No ViewAsset deny, existing Blueprints stay visible (found: %s)"), *Found), Entries.Contains(TEXT("AssetRules: AssetClassPathPermissionList(ViewAsset)")));

		if (bRuled)
		{
			const FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
			if (LevelEditor && LevelEditor->GetFirstLevelEditor().IsValid())
			{
				TestTrue(FString::Printf(TEXT("SCS customization is on the level editor (found: %s)"), *Found), Entries.Contains(TEXT("ScsRules: ILevelEditor ActorDetailsSCSEditorUICustomization")));
			}
			else
			{
				AddInfo(TEXT("No level editor instance; only the OnLevelEditorCreated subscription is checked."));
				UE_LOGF(LogFeatureRulesBlueprintsTests, Display, "No level editor instance; only the OnLevelEditorCreated subscription is checked.");
			}
		}
	});

	It(TEXT("denies creating the ruled asset classes and keeps entity prefabs creatable"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		const TSharedRef<FPathPermissionList>& CreateList = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
		const TSharedRef<FPathPermissionList>& ViewList = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset);
		const TArray<UFactory*> Factories = IAssetTools::Get().GetNewAssetFactories();

		for (const FSoftClassPath& ClassPath : Settings.DeniedAssetClasses)
		{
			const FString Path = ClassPath.ToString();
			const bool bRuled = IsAssetClassRuled(Path);
			TestRuled(*this, FString::Printf(TEXT("CreateAsset passes %s"), *Path), bRuled, CreateList->PassesFilter(Path));
			if (bRuled)
			{
				TestFalse(FString::Printf(TEXT("New Asset factory for %s"), *Path), HasFactoryFor(Factories, Path));
			}
			TestTrue(FString::Printf(TEXT("ViewAsset passes %s"), *Path), ViewList->PassesFilter(Path));
		}
		for (const TCHAR* ClassPath : CoreDeniedAssetClasses)
		{
			if (!IsAssetClassRuled(ClassPath))
			{
				TestTrue(FString::Printf(TEXT("New Asset factory for %s"), ClassPath), HasFactoryFor(Factories, ClassPath));
			}
		}
		for (const TCHAR* FactoryName : BlueprintSubTypeFactories)
		{
			TestRuled(*this, FString::Printf(TEXT("%s is in GetNewAssetFactories"), FactoryName), IsAssetClassRuled(BlueprintClassPath), HasFactoryNamed(Factories, FactoryName));
		}

		for (const TCHAR* ClassPath : MustStayCreatableClasses)
		{
			TestTrue(FString::Printf(TEXT("CreateAsset passes %s"), ClassPath), CreateList->PassesFilter(ClassPath));
		}
		if (HasEntityPlugins())
		{
			TestTrue(TEXT("New Asset factory for EntityPrefab"), HasFactoryFor(Factories, EntityPrefabClassPath));
		}
	});

	It(TEXT("denies the ruled global tabs and keeps the editor and Verse tabs"), [this]()
	{
		const TSharedRef<FGlobalTabmanager>& GlobalTabManager = FGlobalTabmanager::Get();
		const TSharedRef<FNamePermissionList>& TabList = GlobalTabManager->GetTabPermissionList();

		TArray<FString> WithoutSpawner;
		for (const FName TabId : GetAllRules().DeniedGlobalTabs)
		{
			const bool bRuled = IsRuledAtLaunch([TabId](const UEditorFeatureRuleSet& Rules) { return Rules.DeniedGlobalTabs.Contains(TabId); });
			TestRuled(*this, FString::Printf(TEXT("Tab %s allowed"), *TabId.ToString()), bRuled, TabList->PassesFilter(TabId));
			if (bRuled)
			{
				TestFalse(FString::Printf(TEXT("Tab %s is open"), *TabId.ToString()), GlobalTabManager->FindExistingLiveTab(FTabId(TabId)).IsValid());
			}
			if (!GlobalTabManager->HasTabSpawner(TabId))
			{
				WithoutSpawner.Add(TabId.ToString());
			}
		}
		if (!WithoutSpawner.IsEmpty())
		{
			AddInfo(FString::Printf(TEXT("Denied tabs without a registered spawner in this editor: %s"), *FString::Join(WithoutSpawner, TEXT(", "))));
			UE_LOGF(LogFeatureRulesBlueprintsTests, Display, "Denied tabs without a registered spawner in this editor: %ls", *FString::Join(WithoutSpawner, TEXT(", ")));
		}

		for (const TCHAR* TabId : MustStayAllowedGlobalTabs)
		{
			TestTrue(FString::Printf(TEXT("Tab %s allowed"), TabId), TabList->PassesFilter(FName(TabId)));
		}
	});

	It(TEXT("hides Blueprint classes from class pickers and keeps native, Verse and prefab classes"), [this]()
	{
		UBlueprint* Blueprint = GetOrCreateTestBlueprint();
		if (!TestNotNull(TEXT("Test Blueprint"), Blueprint) || !TestNotNull(TEXT("Test Blueprint class"), Blueprint->GeneratedClass.Get()))
		{
			return;
		}

		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring);
		TestRuled(*this, TEXT("Blueprint actor class allowed"), bRuled, IsAllowedByGlobalFilter(Blueprint->GeneratedClass));
		TestRuled(*this, TEXT("Unloaded Blueprint actor class allowed"), bRuled, IsUnloadedAllowedByGlobalFilter(Blueprint->GeneratedClass->GetClassPathName()));
		TestRuled(*this, TEXT("Unloaded class with no asset allowed"), bRuled, IsUnloadedAllowedByGlobalFilter(FTopLevelAssetPath(TEXT("/Game/UE6BlueprintsTest/Missing"), TEXT("Missing_C"))));
		TestTrue(TEXT("Native AActor allowed"), IsAllowedByGlobalFilter(AActor::StaticClass()));
		TestTrue(TEXT("Native APawn allowed"), IsAllowedByGlobalFilter(APawn::StaticClass()));

		if (!HasEntityPlugins())
		{
			AddInfo(TEXT("The entity plugins are disabled; entity prefab class checks skipped."));
			UE_LOGF(LogFeatureRulesBlueprintsTests, Display, "The entity plugins are disabled; entity prefab class checks skipped.");
		}
		else if (UBlueprint* Prefab = GetOrCreateTestPrefab(); TestNotNull(TEXT("Test entity prefab"), Prefab) && TestNotNull(TEXT("Test prefab class"), Prefab->GeneratedClass.Get()))
		{
			TestEqual(TEXT("Prefab asset class"), Prefab->GetClass()->GetPathName(), FString(EntityPrefabClassPath));
			TestTrue(TEXT("Entity prefab class allowed"), IsAllowedByGlobalFilter(Prefab->GeneratedClass));
			TestTrue(TEXT("Unloaded entity prefab class allowed"), IsUnloadedAllowedByGlobalFilter(Prefab->GeneratedClass->GetClassPathName()));
		}

		const TObjectIterator<UVerseClass> FirstVerseClass;
		if (const UClass* VerseClass = FirstVerseClass ? *FirstVerseClass : nullptr)
		{
			TestTrue(FString::Printf(TEXT("Verse class %s allowed"), *VerseClass->GetPathName()), IsAllowedByGlobalFilter(VerseClass));
			UE_LOGF(LogFeatureRulesBlueprintsTests, Display, "Verse class checked: %ls", *VerseClass->GetPathName());
		}
		else
		{
			AddInfo(TEXT("No UVerseClass loaded; Verse class check skipped."));
			UE_LOGF(LogFeatureRulesBlueprintsTests, Display, "No UVerseClass loaded; Verse class check skipped.");
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
