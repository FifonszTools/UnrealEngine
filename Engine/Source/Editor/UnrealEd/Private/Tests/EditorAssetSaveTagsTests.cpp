// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditorAssetSaveTagsTestObjects.h"

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS
#include "AssetRegistry/IAssetRegistry.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "PackageTools.h"
#include "UObject/MetaData.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#endif // WITH_AUTOMATION_TESTS

#include UE_INLINE_GENERATED_CPP_BY_NAME(EditorAssetSaveTagsTestObjects)

FEditorAssetAddSaveTags UEditorAssetSaveTagsTestCallback::GetAddSaveTags(UObject* Asset)
{
	CalledFor.Add(Asset);
	if (OnCalled)
	{
		OnCalled();
	}
	FEditorAssetAddSaveTags SaveTags;
	SaveTags.Values = TagsToReturn;
	return SaveTags;
}

#if WITH_AUTOMATION_TESTS

namespace UE::Editor::SaveTagsTests
{
	const FName TagA("SaveTagsTest_A");
	const FName TagB("SaveTagsTest_B");

	class FSaveTagsFixture
	{
	public:
		FSaveTagsFixture()
			: RootPath(FString::Printf(TEXT("/SaveTagsTests%s/"), *FGuid::NewGuid().ToString()))
			, ContentPath(FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / RootPath.Mid(1)))
			, Subsystem(GEditor->GetEditorSubsystem<UEditorAssetSubsystem>())
			, Callback(NewObject<UEditorAssetSaveTagsTestCallback>())
		{
			FPackageName::RegisterMountPoint(RootPath, ContentPath);
			Delegate = MakeDelegate(Callback.Get());
		}

		~FSaveTagsFixture()
		{
			for (const TPair<TWeakObjectPtr<UClass>, TArray<FName>>& Registration : Registrations)
			{
				// A test can destroy a class it registered, and the subsystem drops that class's registrations itself
				if (UClass* AssetClass = Registration.Key.Get())
				{
					Subsystem->UnregisterAddSaveTags(AssetClass, Registration.Value);
				}
			}

			TArray<UPackage*> PackagesToUnload;
			for (const FString& PackageName : PackageNames)
			{
				if (UPackage* Package = FindPackage(nullptr, *PackageName))
				{
					PackagesToUnload.Add(Package);
				}
			}
			UnloadPackages(PackagesToUnload);

			FPackageName::UnRegisterMountPoint(RootPath, ContentPath);
			IFileManager::Get().DeleteDirectory(*ContentPath, /*RequireExists*/ false, /*Tree*/ true);
		}

		UEditorAssetSubsystem& GetSubsystem() const
		{
			return *Subsystem;
		}

		UEditorAssetSaveTagsTestCallback& GetCallback() const
		{
			return *Callback;
		}

		static UEditorAssetSubsystem::FOnGetAddSaveTagsDynamic MakeDelegate(UEditorAssetSaveTagsTestCallback* InCallback)
		{
			UEditorAssetSubsystem::FOnGetAddSaveTagsDynamic NewDelegate;
			NewDelegate.BindUFunction(InCallback, GET_FUNCTION_NAME_CHECKED(UEditorAssetSaveTagsTestCallback, GetAddSaveTags));
			return NewDelegate;
		}

		UEditorAssetSaveTagsTestCallback& CreateCallback()
		{
			return *ExtraCallbacks.Emplace_GetRef(NewObject<UEditorAssetSaveTagsTestCallback>());
		}

		bool Register(TSubclassOf<UObject> AssetClass, const TArray<FName>& Tags)
		{
			return Register(AssetClass, Tags, Delegate);
		}

		bool Register(TSubclassOf<UObject> AssetClass, const TArray<FName>& Tags, const UEditorAssetSubsystem::FOnGetAddSaveTagsDynamic& InDelegate)
		{
			const bool bRegistered = Subsystem->RegisterAddSaveTags(AssetClass, Tags, InDelegate);
			if (bRegistered)
			{
				Registrations.Emplace(AssetClass.Get(), Tags);
			}
			return bRegistered;
		}

		template <typename AssetType>
		AssetType* CreateAsset(const TCHAR* AssetName)
		{
			return CreateAssetInPackage<AssetType>(RootPath + AssetName, AssetName);
		}

		template <typename AssetType>
		AssetType* CreateAssetInPackage(const FString& PackageName, const TCHAR* AssetName)
		{
			PackageNames.Add(PackageName);
			UPackage* Package = CreatePackage(*PackageName);
			return NewObject<AssetType>(Package, AssetName, RF_Public | RF_Standalone);
		}

		/** The file a package saves to. /Temp packages save into this fixture's folder, so the fixture deletes them. */
		FString GetFilename(const UPackage* Package) const
		{
			const FString PackageName = Package->GetName();
			if (FPackageName::IsTempPackage(PackageName))
			{
				return ContentPath / FPaths::GetBaseFilename(PackageName) + FPackageName::GetAssetPackageExtension();
			}
			return FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		}

		bool Save(UObject* Asset, uint32 SaveFlags = SAVE_None) const
		{
			UPackage* Package = Asset->GetPackage();
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			SaveArgs.SaveFlags = SaveFlags;
			return UPackage::SavePackage(Package, Asset, *GetFilename(Package), SaveArgs);
		}

		UObject* Reload(UObject* Asset) const
		{
			const FString PackageName = Asset->GetPackage()->GetName();
			const FString AssetName = Asset->GetName();
			UnloadPackages({ Asset->GetPackage() });
			UPackage* LoadedPackage = LoadPackage(nullptr, *PackageName, LOAD_None);
			return LoadedPackage ? FindObject<UObject>(LoadedPackage, *AssetName) : nullptr;
		}

	private:
		static void UnloadPackages(const TArray<UPackage*>& Packages)
		{
			if (Packages.IsEmpty())
			{
				return;
			}
			UPackageTools::FUnloadPackageParams UnloadParams(Packages);
			UnloadParams.bUnloadDirtyPackages = true;
			UnloadParams.bResetTransBuffer = false;
			UPackageTools::UnloadPackages(UnloadParams);
		}

		FString RootPath;
		FString ContentPath;
		UEditorAssetSubsystem* Subsystem;
		TStrongObjectPtr<UEditorAssetSaveTagsTestCallback> Callback;
		TArray<TStrongObjectPtr<UEditorAssetSaveTagsTestCallback>> ExtraCallbacks;
		UEditorAssetSubsystem::FOnGetAddSaveTagsDynamic Delegate;
		TArray<TPair<TWeakObjectPtr<UClass>, TArray<FName>>> Registrations;
		TArray<FString> PackageNames;
	};

	const FString* FindTag(const UObject* Asset, FName Tag)
	{
		return Asset->GetPackage()->GetMetaData().FindValue(Asset, Tag);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsWritesTagsOnSaveTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.WritesTagsOnSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsWritesTagsOnSaveTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("WritesTags"));
	const UEditorAssetSaveTagsTestAsset* NonAssetSubobject = NewObject<UEditorAssetSaveTagsTestAsset>(Asset, TEXT("SubObject"), RF_Public);
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") } };

	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	UTEST_EQUAL("The callback is called once, for the asset only", Fixture.GetCallback().CalledFor.Num(), 1);
	UTEST_NULL("The subobject gets no tag", FindTag(NonAssetSubobject, TagA));
	UTEST_TRUE("The callback is called for the asset", Fixture.GetCallback().CalledFor[0].Get() == Asset);
	const FString* Value = FindTag(Asset, TagA);
	UTEST_TRUE("The tag is on the asset", Value && *Value == TEXT("Value1"));

	UObject* ReloadedAsset = Fixture.Reload(Asset);
	UTEST_NOT_NULL("The asset reloads", ReloadedAsset);
	const FString* ReloadedValue = FindTag(ReloadedAsset, TagA);
	UTEST_TRUE("The tag was saved in the file", ReloadedValue && *ReloadedValue == TEXT("Value1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsUpdatesAndKeepsTagsTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.UpdatesAndKeepsTags",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsUpdatesAndKeepsTagsTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA, TagB }));

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("KeepsTags"));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") }, { TagB, TEXT("Value1") } };
	UTEST_TRUE("The asset saves with both tags", Fixture.Save(Asset));

	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value2") } };
	UTEST_TRUE("The asset saves with one tag", Fixture.Save(Asset));
	const FString* UpdatedValue = FindTag(Asset, TagA);
	UTEST_TRUE("The returned tag is updated", UpdatedValue && *UpdatedValue == TEXT("Value2"));
	const FString* KeptValue = FindTag(Asset, TagB);
	UTEST_TRUE("The omitted tag keeps its value", KeptValue && *KeptValue == TEXT("Value1"));

	Fixture.GetCallback().TagsToReturn.Reset();
	UTEST_TRUE("The asset saves with no tags returned", Fixture.Save(Asset));

	UObject* ReloadedAsset = Fixture.Reload(Asset);
	UTEST_NOT_NULL("The asset reloads", ReloadedAsset);
	const FString* ReloadedA = FindTag(ReloadedAsset, TagA);
	const FString* ReloadedB = FindTag(ReloadedAsset, TagB);
	UTEST_TRUE("The file keeps the updated tag", ReloadedA && *ReloadedA == TEXT("Value2"));
	UTEST_TRUE("The file keeps the omitted tag", ReloadedB && *ReloadedB == TEXT("Value1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsMatchesSubclassesTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.MatchesSubclasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsMatchesSubclassesTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") } };

	UEditorAssetSaveTagsTestSubAsset* SubAsset = Fixture.CreateAsset<UEditorAssetSaveTagsTestSubAsset>(TEXT("SubAsset"));
	UTEST_TRUE("The subclass asset saves", Fixture.Save(SubAsset));
	UTEST_NOT_NULL("The subclass asset gets the tag", FindTag(SubAsset, TagA));

	UEditorAssetSaveTagsTestOtherAsset* OtherAsset = Fixture.CreateAsset<UEditorAssetSaveTagsTestOtherAsset>(TEXT("OtherAsset"));
	Fixture.GetCallback().CalledFor.Reset();
	UTEST_TRUE("The unrelated asset saves", Fixture.Save(OtherAsset));
	UTEST_EQUAL("The callback is not called for an unrelated class", Fixture.GetCallback().CalledFor.Num(), 0);
	UTEST_NULL("The unrelated asset gets no tag", FindTag(OtherAsset, TagA));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsRejectsInvalidRegistrationsTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.RejectsInvalidRegistrations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsRejectsInvalidRegistrationsTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	AddExpectedError(TEXT("AssetClass is null"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("Delegate is not bound"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("is None"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("No tags were given"), EAutomationExpectedErrorFlags::Contains, 1);

	UTEST_FALSE("A null class is rejected", Fixture.Register(nullptr, { TagB }));
	UTEST_FALSE("An unbound delegate is rejected", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }, UEditorAssetSubsystem::FOnGetAddSaveTagsDynamic()));
	UTEST_FALSE("A None tag is rejected", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { NAME_None }));
	UTEST_FALSE("An empty tag list is rejected", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), {}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsAllowsOverlappingRegistrationsTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.AllowsOverlappingRegistrations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsAllowsOverlappingRegistrationsTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UEditorAssetSaveTagsTestCallback& ParentCallback = Fixture.GetCallback();
	UEditorAssetSaveTagsTestCallback& SubCallback = Fixture.CreateCallback();
	UEditorAssetSaveTagsTestCallback& SameClassCallback = Fixture.CreateCallback();
	ParentCallback.TagsToReturn = { { TagA, TEXT("Parent") }, { TagB, TEXT("Parent") } };
	SubCallback.TagsToReturn = { { TagA, TEXT("Sub") } };
	SameClassCallback.TagsToReturn = { { TagB, TEXT("SameClass") } };

	UTEST_TRUE("Tags are registered for a class", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA, TagB }));
	UTEST_TRUE("A registered tag can be registered for a subclass", Fixture.Register(UEditorAssetSaveTagsTestSubAsset::StaticClass(), { TagA }, FSaveTagsFixture::MakeDelegate(&SubCallback)));
	UTEST_TRUE("A registered tag can be registered again for the same class", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }, FSaveTagsFixture::MakeDelegate(&SameClassCallback)));

	UEditorAssetSaveTagsTestSubAsset* SubAsset = Fixture.CreateAsset<UEditorAssetSaveTagsTestSubAsset>(TEXT("Overlapping"));
	UTEST_TRUE("The asset saves", Fixture.Save(SubAsset));
	UTEST_EQUAL("The parent class callback is called", ParentCallback.CalledFor.Num(), 1);
	UTEST_EQUAL("The subclass callback is called", SubCallback.CalledFor.Num(), 1);
	UTEST_EQUAL("The second same class callback is called", SameClassCallback.CalledFor.Num(), 1);
	const FString* ValueA = FindTag(SubAsset, TagA);
	const FString* ValueB = FindTag(SubAsset, TagB);
	UTEST_TRUE("The last registered callback's value is saved for a subclass overlap", ValueA && *ValueA == TEXT("Sub"));
	UTEST_TRUE("The last registered callback's value is saved for a same class overlap", ValueB && *ValueB == TEXT("SameClass"));

	SameClassCallback.TagsToReturn.Reset();
	UTEST_TRUE("The asset saves when the last callback returns nothing", Fixture.Save(SubAsset));
	const FString* EarlierValueB = FindTag(SubAsset, TagB);
	UTEST_TRUE("An earlier callback's value is saved when the last one returns nothing", EarlierValueB && *EarlierValueB == TEXT("Parent"));

	UTEST_TRUE("Unregistering a tag for the class succeeds", Fixture.GetSubsystem().UnregisterAddSaveTags(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }));
	ParentCallback.CalledFor.Reset();
	SameClassCallback.CalledFor.Reset();
	ParentCallback.TagsToReturn = { { TagA, TEXT("Parent") }, { TagB, TEXT("Unregistered") } };
	AddExpectedMessage(TEXT("which it did not register"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	UTEST_TRUE("The asset saves after unregistering", Fixture.Save(SubAsset));
	UTEST_EQUAL("The callback left with no tags is not called", SameClassCallback.CalledFor.Num(), 0);
	UTEST_EQUAL("The callback left with a tag is still called", ParentCallback.CalledFor.Num(), 1);
	const FString* UnchangedValueB = FindTag(SubAsset, TagB);
	UTEST_TRUE("The tag unregistered from every callback of the class is not written", UnchangedValueB && *UnchangedValueB == TEXT("Parent"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsChangesDuringSaveTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.ChangesDuringSaveApplyNextSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsChangesDuringSaveTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UEditorAssetSubsystem& Subsystem = Fixture.GetSubsystem();
	UEditorAssetSaveTagsTestCallback& RegisteringCallback = Fixture.GetCallback();
	UEditorAssetSaveTagsTestCallback& LaterCallback = Fixture.CreateCallback();
	UEditorAssetSaveTagsTestCallback& RegisteredDuringSave = Fixture.CreateCallback();
	RegisteringCallback.TagsToReturn = { { TagA, TEXT("Value1") } };
	LaterCallback.TagsToReturn = { { TagB, TEXT("Value1") } };
	RegisteredDuringSave.TagsToReturn = { { TagB, TEXT("Value2") } };

	UTEST_TRUE("The first callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	UTEST_TRUE("The later callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }, FSaveTagsFixture::MakeDelegate(&LaterCallback)));
	RegisteringCallback.OnCalled = [this, &Fixture, &Subsystem, &RegisteredDuringSave]()
	{
		TestTrue(TEXT("A callback can unregister tags"), Subsystem.UnregisterAddSaveTags(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }));
		TestTrue(TEXT("A callback can register tags"), Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }, FSaveTagsFixture::MakeDelegate(&RegisteredDuringSave)));
	};

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("ChangesDuringSave"));
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	RegisteringCallback.OnCalled.Reset();
	UTEST_EQUAL("A callback unregistered during the save is still called in that save", LaterCallback.CalledFor.Num(), 1);
	UTEST_EQUAL("A callback registered during the save is not called in that save", RegisteredDuringSave.CalledFor.Num(), 0);
	const FString* FirstValue = FindTag(Asset, TagB);
	UTEST_TRUE("The save writes the tags registered when it started", FirstValue && *FirstValue == TEXT("Value1"));

	UTEST_TRUE("The asset saves again", Fixture.Save(Asset));
	UTEST_EQUAL("The unregistered callback is not called in the next save", LaterCallback.CalledFor.Num(), 1);
	UTEST_EQUAL("The callback registered during the save is called in the next save", RegisteredDuringSave.CalledFor.Num(), 1);
	const FString* SecondValue = FindTag(Asset, TagB);
	UTEST_TRUE("The next save writes the newly registered tag", SecondValue && *SecondValue == TEXT("Value2"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsIgnoresUnregisteredTagsTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.IgnoresUnregisteredTags",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsIgnoresUnregisteredTagsTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	AddExpectedMessage(TEXT("which it did not register"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("UnregisteredTag"));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") }, { TagB, TEXT("Value2") } };
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	UTEST_NOT_NULL("The registered tag is written", FindTag(Asset, TagA));
	UTEST_NULL("The unregistered tag is not written", FindTag(Asset, TagB));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsSkipsSavesTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.SkipsAutosavePIETempAndProceduralSaves",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsSkipsSavesTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") } };
	TArray<TWeakObjectPtr<UObject>>& CalledFor = Fixture.GetCallback().CalledFor;

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("Autosave"));
	UTEST_TRUE("The asset autosaves", Fixture.Save(Asset, SAVE_FromAutosave | SAVE_KeepDirty));
	UTEST_EQUAL("The callback is not called for an autosave", CalledFor.Num(), 0);
	UTEST_NULL("An autosave writes no tag", FindTag(Asset, TagA));
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	UTEST_NOT_NULL("The next save writes the tag", FindTag(Asset, TagA));

	UEditorAssetSaveTagsTestAsset* PIEAsset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("PIE"));
	PIEAsset->GetPackage()->SetPackageFlags(PKG_PlayInEditor);
	CalledFor.Reset();
	const bool bPIESaved = Fixture.Save(PIEAsset);
	PIEAsset->GetPackage()->ClearPackageFlags(PKG_PlayInEditor);
	UTEST_TRUE("The PIE package saves", bPIESaved);
	UTEST_EQUAL("The callback is not called for a PIE package", CalledFor.Num(), 0);

	const FString TempPackageName = FString::Printf(TEXT("/Temp/SaveTagsTests%s/TempAsset"), *FGuid::NewGuid().ToString());
	UEditorAssetSaveTagsTestAsset* TempAsset = Fixture.CreateAssetInPackage<UEditorAssetSaveTagsTestAsset>(TempPackageName, TEXT("TempAsset"));
	CalledFor.Reset();
	UTEST_TRUE("The /Temp package saves", Fixture.Save(TempAsset));
	UTEST_EQUAL("The callback is not called for a /Temp package", CalledFor.Num(), 0);

	// Cooks and editor domain saves are procedural. Calls the pre-save listeners as such a save would, without its writer.
	UEditorAssetSaveTagsTestAsset* ProceduralAsset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("Procedural"));
	FObjectSaveContextData SaveContextData(ProceduralAsset->GetPackage(), nullptr, *Fixture.GetFilename(ProceduralAsset->GetPackage()), SAVE_None);
	SaveContextData.bProceduralSave = true;
	SaveContextData.Object = ProceduralAsset;
	CalledFor.Reset();
	FCoreUObjectDelegates::OnObjectPreSave.Broadcast(ProceduralAsset, FObjectPreSaveContext(SaveContextData));
	UTEST_EQUAL("The callback is not called for a procedural save", CalledFor.Num(), 0);
	UTEST_NULL("A procedural save writes no tag", FindTag(ProceduralAsset, TagA));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsUnregisterStopsCallbackTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.UnregisterStopsCallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsUnregisterStopsCallbackTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	UEditorAssetSubsystem& Subsystem = Fixture.GetSubsystem();
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA, TagB }));

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("Unregister"));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") }, { TagB, TEXT("Value1") } };
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));

	UTEST_FALSE("Unregistering from a subclass does nothing", Subsystem.UnregisterAddSaveTags(UEditorAssetSaveTagsTestSubAsset::StaticClass(), { TagA }));
	UTEST_TRUE("One tag is unregistered", Subsystem.UnregisterAddSaveTags(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	UTEST_FALSE("The tag is no longer registered", Subsystem.UnregisterAddSaveTags(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	Fixture.GetCallback().TagsToReturn = { { TagB, TEXT("Value2") } };
	UTEST_TRUE("The asset saves with one tag registered", Fixture.Save(Asset));
	const FString* ValueB = FindTag(Asset, TagB);
	UTEST_TRUE("The tag still registered is written", ValueB && *ValueB == TEXT("Value2"));

	UTEST_TRUE("The last tag is unregistered", Subsystem.UnregisterAddSaveTags(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagB }));
	Fixture.GetCallback().CalledFor.Reset();
	UTEST_TRUE("The asset saves after unregistering", Fixture.Save(Asset));
	UTEST_EQUAL("The callback is not called after unregistering", Fixture.GetCallback().CalledFor.Num(), 0);
	UTEST_NOT_NULL("The tags already written stay", FindTag(Asset, TagA));
	UTEST_TRUE("The tag can be registered again", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsDropsDestroyedCallbackTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.DropsDestroyedCallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsDropsDestroyedCallbackTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	FSaveTagsFixture Fixture;
	AddExpectedMessage(TEXT("because the callback's object was destroyed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessage(TEXT("because their asset class was destroyed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("DestroyedCallback"));

	// Nothing else references this callback object, as with the proxy object a Python delegate binds to
	TWeakObjectPtr<UEditorAssetSaveTagsTestCallback> WeakCallback = NewObject<UEditorAssetSaveTagsTestCallback>();
	WeakCallback->TagsToReturn = { { TagA, TEXT("Value1") } };
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }, FSaveTagsFixture::MakeDelegate(WeakCallback.Get())));
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE("The registration does not keep the callback object alive", WeakCallback.IsValid());
	UTEST_TRUE("The asset saves after the callback object is destroyed", Fixture.Save(Asset));
	UTEST_NULL("The destroyed callback writes no tag", FindTag(Asset, TagA));

	UClass* ClassToDestroy = NewObject<UClass>(GetTransientPackage(), TEXT("SaveTagsTestDestroyedClass"), RF_Transient);
	ClassToDestroy->SetSuperStruct(UEditorAssetSaveTagsTestAsset::StaticClass());
	const TWeakObjectPtr<UClass> WeakClass(ClassToDestroy);
	UTEST_TRUE("A callback is registered for the class", Fixture.Register(ClassToDestroy, { TagB }));
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE("The registration does not keep the asset class alive", WeakClass.IsValid());
	UTEST_TRUE("The asset saves after the asset class is destroyed", Fixture.Save(Asset));

	UTEST_TRUE("Another callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value2") } };
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	const FString* Value = FindTag(Asset, TagA);
	UTEST_TRUE("The new callback writes the tag", Value && *Value == TEXT("Value2"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsAddsAssetRegistryTagTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.AddsAssetRegistryTag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsAddsAssetRegistryTagTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	TSet<FName>& MetaDataTagsForAssetRegistry = UObject::GetMetaDataTagsForAssetRegistry();
	bool bTagWasRegistered = false;
	MetaDataTagsForAssetRegistry.Add(TagA, &bTagWasRegistered);
	ON_SCOPE_EXIT
	{
		if (!bTagWasRegistered)
		{
			MetaDataTagsForAssetRegistry.Remove(TagA);
		}
	};

	FSaveTagsFixture Fixture;
	UTEST_TRUE("The callback is registered", Fixture.Register(UEditorAssetSaveTagsTestAsset::StaticClass(), { TagA }));
	Fixture.GetCallback().TagsToReturn = { { TagA, TEXT("Value1") } };

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("AssetRegistryTag"));
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));

	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	AssetRegistry.ScanFilesSynchronous({ Fixture.GetFilename(Asset->GetPackage()) }, /*bForceRescan*/ true);
	const FAssetData AssetData = AssetRegistry.GetAssetByObjectPath(FSoftObjectPath(Asset), /*bIncludeOnlyOnDiskAssets*/ true);
	FString Value;
	UTEST_TRUE("The asset registry data saved in the file has the tag", AssetData.GetTagValue(TagA, Value) && Value == TEXT("Value1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorAssetSaveTagsPythonCallbackTest,
	"Editor.EditorAssetSubsystem.AddSaveTags.PythonCallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEditorAssetSaveTagsPythonCallbackTest::RunTest(const FString&)
{
	using namespace UE::Editor::SaveTagsTests;
	if (!FModuleManager::Get().IsModuleLoaded(TEXT("PythonScriptPlugin")))
	{
		AddInfo(TEXT("PythonScriptPlugin is not loaded, a Python callback is not being exercised"));
		return true;
	}

	FSaveTagsFixture Fixture;
	const FString ScriptDir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / FString::Printf(TEXT("SaveTagsTestsPython%s"), *FGuid::NewGuid().ToString()));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*ScriptDir, /*RequireExists*/ false, /*Tree*/ true);
	};

	// The py command reports success even when the script fails, but a failing script logs an error, which fails the test
	const auto RunPython = [&ScriptDir](const TCHAR* ScriptName, const FString& Script)
	{
		const FString ScriptPath = ScriptDir / ScriptName;
		const bool bWritten = FFileHelper::SaveStringToFile(Script, *ScriptPath);
		if (bWritten)
		{
			GEditor->Exec(nullptr, *FString::Printf(TEXT("py \"%s\""), *ScriptPath));
		}
		return bWritten;
	};

	// The test asset class is not exposed to Python by name
	const FString AssetClassPath = UEditorAssetSaveTagsTestAsset::StaticClass()->GetPathName();
	const FString RegisterScript = FString::Printf(TEXT(
		"import unreal\n"
		"def _save_tags_test_callback(asset):\n"
		"    unreal.save_tags_test_calls += 1\n"
		"    if unreal.save_tags_test_fail:\n"
		"        raise RuntimeError('AddSaveTagsTestFailure')\n"
		"    return unreal.EditorAssetAddSaveTags(values={'%s': 'FromPython'})\n"
		"subsystem = unreal.get_editor_subsystem(unreal.EditorAssetSubsystem)\n"
		"unreal.save_tags_test_calls = 0\n"
		"unreal.save_tags_test_fail = False\n"
		"unreal.save_tags_test_class = unreal.load_class(None, '%s')\n"
		"subsystem.unregister_add_save_tags(unreal.save_tags_test_class, ['%s'])\n"
		"unreal.save_tags_test_delegate = unreal.EditorAssetSubsystem_OnGetAddSaveTagsDynamic()\n"
		"unreal.save_tags_test_delegate.bind_callable(_save_tags_test_callback)\n"
		"assert subsystem.register_add_save_tags(unreal.save_tags_test_class, ['%s'], unreal.save_tags_test_delegate)\n"),
		*TagA.ToString(), *AssetClassPath, *TagA.ToString(), *TagA.ToString());
	const FString UnregisterScript = FString::Printf(TEXT(
		"import unreal\n"
		"unreal.get_editor_subsystem(unreal.EditorAssetSubsystem).unregister_add_save_tags(unreal.save_tags_test_class, ['%s'])\n"
		"del unreal.save_tags_test_delegate\n"
		"del unreal.save_tags_test_class\n"
		"del unreal.save_tags_test_calls\n"
		"del unreal.save_tags_test_fail\n"),
		*TagA.ToString());

	UTEST_TRUE("The registration script runs", RunPython(TEXT("Register.py"), RegisterScript));
	ON_SCOPE_EXIT
	{
		RunPython(TEXT("Unregister.py"), UnregisterScript);
	};
	UTEST_TRUE("The registration script runs again", RunPython(TEXT("Register.py"), RegisterScript));

	UEditorAssetSaveTagsTestAsset* Asset = Fixture.CreateAsset<UEditorAssetSaveTagsTestAsset>(TEXT("PythonCallback"));
	UTEST_TRUE("The asset saves", Fixture.Save(Asset));
	const FString* Value = FindTag(Asset, TagA);
	UTEST_TRUE("The Python callback writes the tag", Value && *Value == TEXT("FromPython"));
	UTEST_TRUE("The call count check runs", RunPython(TEXT("CheckCalls.py"), TEXT(
		"import unreal\n"
		"assert unreal.save_tags_test_calls == 1, f'Running the script again left its old registration: called {unreal.save_tags_test_calls} times'\n")));

	AddExpectedError(TEXT("AddSaveTagsTestFailure"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("Script call stack"), EAutomationExpectedErrorFlags::Contains, 1);
	UTEST_TRUE("The callback is set to fail", RunPython(TEXT("Fail.py"), TEXT("import unreal\nunreal.save_tags_test_fail = True\n")));
	UTEST_TRUE("The asset saves with a failing callback", Fixture.Save(Asset));
	const FString* KeptValue = FindTag(Asset, TagA);
	UTEST_TRUE("A failing callback leaves the tag on the asset", KeptValue && *KeptValue == TEXT("FromPython"));
	UObject* ReloadedAsset = Fixture.Reload(Asset);
	UTEST_NOT_NULL("The asset reloads", ReloadedAsset);
	const FString* ReloadedValue = FindTag(ReloadedAsset, TagA);
	UTEST_TRUE("A failing callback leaves the tag in the file", ReloadedValue && *ReloadedValue == TEXT("FromPython"));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
