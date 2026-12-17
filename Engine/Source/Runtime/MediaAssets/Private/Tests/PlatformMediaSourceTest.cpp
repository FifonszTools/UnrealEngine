// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "HAL/PlatformProperties.h"
#include "IMediaModule.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "MediaErrorInfo.h"
#include "Misc/Guid.h"
#include "Modules/ModuleManager.h"
#include "PlatformMediaSource.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "StreamMediaSource.h"
#include "UObject/MediaFrameWorkObjectVersion.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/SequencerObjectVersion.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MediaAssets::PlatformSourceTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A platform name that no data driven platform info knows, so the media module has no GUID for it. */
	const TCHAR* const UnknownPlatformName = TEXT("NoSuchMediaTestPlatform");

	/** Memory writer that keeps object pointers as raw values, without serializing an object first. */
	class FRawWriter : public FObjectWriter
	{
	public:
		explicit FRawWriter(TArray<uint8>& InBytes)
			: FObjectWriter(InBytes)
		{
		}
	};

	/** Memory reader that matches FRawWriter. */
	class FRawReader : public FObjectReader
	{
	public:
		explicit FRawReader(const TArray<uint8>& InBytes)
			: FObjectReader(InBytes)
		{
		}
	};

	UStreamMediaSource* MakeStream(const TCHAR* InUrl)
	{
		UStreamMediaSource* Source = NewObject<UStreamMediaSource>(GetTransientPackage());
		Source->StreamUrl = InUrl;
		return Source;
	}

	/** Saves the object in the editor data format with the current custom versions. */
	FCustomVersionContainer SaveObject(UObject* InObject, TArray<uint8>& OutBytes)
	{
		FRawWriter Writer(OutBytes);
		// Like a package save: transient properties are not written, so the platform map is only in the custom data.
		Writer.SetIsPersistent(true);
		InObject->Serialize(Writer);
		return Writer.GetCustomVersions();
	}

	/** Loads the object from the bytes with the given custom versions (the memory archives do not store them). */
	void LoadObject(UObject* InObject, const TArray<uint8>& InBytes, const FCustomVersionContainer& InVersions)
	{
		FRawReader Reader(InBytes);
		Reader.SetIsPersistent(true);
		Reader.SetCustomVersions(InVersions);
		InObject->Serialize(Reader);
	}

	/**
	 * Returns the bytes an empty platform source writes before its platform map (the object's tagged properties).
	 * The editor format ends with the platform map; an empty map is a 4 byte zero count.
	 */
	bool GetEmptySourcePrefix(FAutomationTestBase& InTest, TArray<uint8>& OutPrefix, FCustomVersionContainer& OutVersions)
	{
		TStrongObjectPtr<UPlatformMediaSource> Empty(NewObject<UPlatformMediaSource>(GetTransientPackage()));
		OutVersions = SaveObject(Empty.Get(), OutPrefix);
		if (!InTest.TestTrue(TEXT("An empty platform source ends with an empty map count"), OutPrefix.Num() >= 4
			&& OutPrefix[OutPrefix.Num() - 1] == 0 && OutPrefix[OutPrefix.Num() - 2] == 0 && OutPrefix[OutPrefix.Num() - 3] == 0 && OutPrefix[OutPrefix.Num() - 4] == 0))
		{
			return false;
		}
		OutPrefix.SetNum(OutPrefix.Num() - 4);
		return true;
	}

	/** Reads the raw pointer that a filtered (cooked) save writes as its last value. */
	UObject* GetTrailingPointer(const TArray<uint8>& InBytes)
	{
		constexpr int32 PointerSize = static_cast<int32>(sizeof(UObject*));
		UObject* Result = nullptr;
		if (InBytes.Num() >= PointerSize)
		{
			FMemory::Memcpy(&Result, InBytes.GetData() + InBytes.Num() - PointerSize, PointerSize);
		}
		return Result;
	}

	const IMediaModule* GetMediaModule(FAutomationTestBase& InTest)
	{
		const IMediaModule* MediaModule = FModuleManager::GetModulePtr<IMediaModule>(TEXT("Media"));
		if (!MediaModule)
		{
			InTest.AddError(TEXT("The test setup failed: the media module is not loaded"));
		}
		return MediaModule;
	}
}


// Saving in the editor format stores each platform by its GUID and drops platform names that have no GUID;
// loading maps the GUIDs back to the platform names.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceSaveLoadTest, "Media.Assets.Contract.PlatformSource.SaveAndLoadKeepKnownPlatformsByName", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceSaveLoadTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	const IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr
		|| !TestTrue(TEXT("Linux has a platform GUID"), MediaModule->GetPlatformGuid(FName(TEXT("Linux"))).IsValid())
		|| !TestTrue(TEXT("Windows has a platform GUID"), MediaModule->GetPlatformGuid(FName(TEXT("Windows"))).IsValid())
		|| !TestFalse(TEXT("The unknown platform has no GUID"), MediaModule->GetPlatformGuid(FName(UnknownPlatformName)).IsValid()))
	{
		return false;
	}

	UStreamMediaSource* LinuxStream = MakeStream(TEXT("https://example.com/linux.m3u8"));
	UStreamMediaSource* WindowsStream = MakeStream(TEXT("https://example.com/windows.m3u8"));
	UStreamMediaSource* UnknownStream = MakeStream(TEXT("https://example.com/unknown.m3u8"));
	TStrongObjectPtr<UPlatformMediaSource> Saved(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Saved->PlatformMediaSources.Add(TEXT("Linux"), LinuxStream);
	Saved->PlatformMediaSources.Add(TEXT("Windows"), WindowsStream);
	Saved->PlatformMediaSources.Add(UnknownPlatformName, UnknownStream);

	TArray<uint8> Bytes;
	const FCustomVersionContainer Versions = SaveObject(Saved.Get(), Bytes);

	// The loaded object starts with an entry that is not in the data, to show that loading replaces the map.
	TStrongObjectPtr<UPlatformMediaSource> Loaded(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Loaded->PlatformMediaSources.Add(TEXT("Mac"), UnknownStream);
	LoadObject(Loaded.Get(), Bytes, Versions);

	TestEqual(TEXT("Two platforms are loaded"), Loaded->PlatformMediaSources.Num(), 2);
	const TObjectPtr<UMediaSource>* LinuxEntry = Loaded->PlatformMediaSources.Find(TEXT("Linux"));
	const TObjectPtr<UMediaSource>* WindowsEntry = Loaded->PlatformMediaSources.Find(TEXT("Windows"));
	TestTrue(TEXT("Linux keeps its source"), LinuxEntry != nullptr && *LinuxEntry == LinuxStream);
	TestTrue(TEXT("Windows keeps its source"), WindowsEntry != nullptr && *WindowsEntry == WindowsStream);
	TestNull(TEXT("A platform name without a GUID is not saved"), Loaded->PlatformMediaSources.Find(UnknownPlatformName));
	TestNull(TEXT("The entry that was there before loading is gone"), Loaded->PlatformMediaSources.Find(TEXT("Mac")));
	return true;
}


// A platform GUID that this editor does not know is kept hidden on load and written back on the next save,
// so opening and saving an asset does not lose another platform's source.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceUnknownGuidTest, "Media.Assets.Contract.PlatformSource.UnknownPlatformGuidSurvivesLoadAndSave", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceUnknownGuidTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	const IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr)
	{
		return false;
	}
	const FGuid LinuxGuid = MediaModule->GetPlatformGuid(FName(TEXT("Linux")));
	const FGuid UnknownGuid(0x4D656469, 0x61546573, 0x74556E6B, 0x6E6F776E);
	if (!TestTrue(TEXT("Linux has a platform GUID"), LinuxGuid.IsValid())
		|| !TestTrue(TEXT("The test GUID names no platform"), MediaModule->GetPlatformName(UnknownGuid).IsNone()))
	{
		return false;
	}

	TArray<uint8> Prefix;
	FCustomVersionContainer Versions;
	if (!GetEmptySourcePrefix(*this, Prefix, Versions))
	{
		return false;
	}

	UStreamMediaSource* LinuxStream = MakeStream(TEXT("https://example.com/linux.m3u8"));
	UStreamMediaSource* UnknownStream = MakeStream(TEXT("https://example.com/unknown.m3u8"));
	TArray<uint8> Bytes = Prefix;
	{
		FRawWriter Writer(Bytes);
		Writer.Seek(Bytes.Num());
		TMap<FGuid, UMediaSource*> Map;
		Map.Add(UnknownGuid, UnknownStream);
		Map.Add(LinuxGuid, LinuxStream);
		Writer << Map;
	}

	TStrongObjectPtr<UPlatformMediaSource> Loaded(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	LoadObject(Loaded.Get(), Bytes, Versions);
	TestEqual(TEXT("Only the known platform is visible"), Loaded->PlatformMediaSources.Num(), 1);
	const TObjectPtr<UMediaSource>* LinuxEntry = Loaded->PlatformMediaSources.Find(TEXT("Linux"));
	TestTrue(TEXT("Linux keeps its source"), LinuxEntry != nullptr && *LinuxEntry == LinuxStream);

	TArray<uint8> Resaved;
	SaveObject(Loaded.Get(), Resaved);
	if (!TestEqual(TEXT("The saved data holds the tagged properties and a two entry map"), Resaved.Num(), Bytes.Num()))
	{
		return false;
	}
	TArray<uint8> Tail(Resaved.GetData() + Prefix.Num(), Resaved.Num() - Prefix.Num());
	FRawReader Reader(Tail);
	TMap<FGuid, UMediaSource*> SavedMap;
	Reader << SavedMap;
	TestEqual(TEXT("Both platforms are saved"), SavedMap.Num(), 2);
	UMediaSource** SavedUnknown = SavedMap.Find(UnknownGuid);
	UMediaSource** SavedLinux = SavedMap.Find(LinuxGuid);
	TestTrue(TEXT("The unknown platform's source is saved again"), SavedUnknown != nullptr && *SavedUnknown == UnknownStream);
	TestTrue(TEXT("The known platform's source is saved"), SavedLinux != nullptr && *SavedLinux == LinuxStream);
	return true;
}


// Data saved before platforms were stored by GUID holds platform names: names this editor knows are kept,
// names it cannot map are dropped.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceNameFormatTest, "Media.Assets.Contract.PlatformSource.NameFormatLoadDropsUnknownPlatforms", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceNameFormatTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	TArray<uint8> Bytes;
	FCustomVersionContainer Versions;
	if (!GetEmptySourcePrefix(*this, Bytes, Versions))
	{
		return false;
	}

	UStreamMediaSource* LinuxStream = MakeStream(TEXT("https://example.com/linux.m3u8"));
	UStreamMediaSource* UnknownStream = MakeStream(TEXT("https://example.com/unknown.m3u8"));
	{
		FRawWriter Writer(Bytes);
		Writer.Seek(Bytes.Num());
		TMap<FString, UMediaSource*> Map;
		Map.Add(TEXT("Linux"), LinuxStream);
		Map.Add(UnknownPlatformName, UnknownStream);
		Writer << Map;
	}
	Versions.SetVersion(FMediaFrameworkObjectVersion::GUID, FMediaFrameworkObjectVersion::SerializeGUIDsInPlatformMediaSourceInsteadOfPlainNames - 1, TEXT("MediaFrameworkObjectVer"));

	TStrongObjectPtr<UPlatformMediaSource> Loaded(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Loaded->PlatformMediaSources.Add(TEXT("Windows"), UnknownStream);
	LoadObject(Loaded.Get(), Bytes, Versions);

	TestEqual(TEXT("Only the known platform is loaded"), Loaded->PlatformMediaSources.Num(), 1);
	const TObjectPtr<UMediaSource>* LinuxEntry = Loaded->PlatformMediaSources.Find(TEXT("Linux"));
	TestTrue(TEXT("Linux keeps its source"), LinuxEntry != nullptr && *LinuxEntry == LinuxStream);
	TestNull(TEXT("The unknown platform name is dropped"), Loaded->PlatformMediaSources.Find(UnknownPlatformName));
	TestNull(TEXT("The entry that was there before loading is gone"), Loaded->PlatformMediaSources.Find(TEXT("Windows")));
	return true;
}


// The oldest data format holds a default source name and then the platform map by name; the map is loaded as saved.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceOldestFormatTest, "Media.Assets.Contract.PlatformSource.OldestFormatLoadReadsMapAfterDefaultName", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceOldestFormatTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	TArray<uint8> Bytes;
	FCustomVersionContainer Versions;
	if (!GetEmptySourcePrefix(*this, Bytes, Versions))
	{
		return false;
	}

	UStreamMediaSource* LinuxStream = MakeStream(TEXT("https://example.com/linux.m3u8"));
	UStreamMediaSource* OtherStream = MakeStream(TEXT("https://example.com/other.m3u8"));
	{
		FRawWriter Writer(Bytes);
		Writer.Seek(Bytes.Num());
		FString DefaultSourceName(TEXT("DefaultPlayerSource"));
		Writer << DefaultSourceName;
		TMap<FString, UMediaSource*> Map;
		Map.Add(TEXT("Linux"), LinuxStream);
		Map.Add(UnknownPlatformName, OtherStream);
		Writer << Map;
	}
	Versions.SetVersion(FSequencerObjectVersion::GUID, FSequencerObjectVersion::RenameMediaSourcePlatformPlayers - 1, TEXT("SequencerObject"));

	TStrongObjectPtr<UPlatformMediaSource> Loaded(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	LoadObject(Loaded.Get(), Bytes, Versions);

	TestEqual(TEXT("Both saved entries are loaded"), Loaded->PlatformMediaSources.Num(), 2);
	const TObjectPtr<UMediaSource>* LinuxEntry = Loaded->PlatformMediaSources.Find(TEXT("Linux"));
	const TObjectPtr<UMediaSource>* OtherEntry = Loaded->PlatformMediaSources.Find(UnknownPlatformName);
	TestTrue(TEXT("Linux keeps its source"), LinuxEntry != nullptr && *LinuxEntry == LinuxStream);
	TestTrue(TEXT("The other entry keeps its source"), OtherEntry != nullptr && *OtherEntry == OtherStream);
	return true;
}


// When cooking for a target platform, PreSave picks that platform's source as the one cooked source, and a cooked
// (editor data filtered) save writes only that source; without a target platform the cooked source is not changed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceCookTest, "Media.Assets.Contract.PlatformSource.CookStoresTargetPlatformSource", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceCookTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	ITargetPlatformManagerModule* PlatformManager = FModuleManager::GetModulePtr<ITargetPlatformManagerModule>(TEXT("TargetPlatform"));
	const ITargetPlatform* TargetPlatform = (PlatformManager != nullptr) ? PlatformManager->GetRunningTargetPlatform() : nullptr;
	if (!TargetPlatform)
	{
		AddError(TEXT("The test setup failed: no running target platform"));
		return false;
	}
	const FString TargetName = TargetPlatform->IniPlatformName();
	const FString OtherName = (TargetName == TEXT("Windows")) ? FString(TEXT("Mac")) : FString(TEXT("Windows"));

	UStreamMediaSource* TargetStream = MakeStream(TEXT("https://example.com/target.m3u8"));
	UStreamMediaSource* OtherStream = MakeStream(TEXT("https://example.com/other.m3u8"));
	TStrongObjectPtr<UPlatformMediaSource> Source(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Source->PlatformMediaSources.Add(TargetName, TargetStream);
	Source->PlatformMediaSources.Add(OtherName, OtherStream);

	auto PreSaveFor = [&Source](const ITargetPlatform* InPlatform)
	{
		FObjectSaveContextData Data(GetTransientPackage(), InPlatform, TEXT(""), 0);
		Source->PreSave(FObjectPreSaveContext(Data));
	};
	auto CookedSource = [&Source]()
	{
		TArray<uint8> Bytes;
		FRawWriter Writer(Bytes);
		Writer.SetFilterEditorOnly(true);
		Source->Serialize(Writer);
		return GetTrailingPointer(Bytes);
	};

	PreSaveFor(nullptr);
	TestNull(TEXT("An editor save does not pick a cooked source"), CookedSource());

	PreSaveFor(TargetPlatform);
	TestTrue(TEXT("Cooking picks the target platform's source"), CookedSource() == TargetStream);

	// A cooked source written this way loads back into a cooked object and is written out again unchanged.
	{
		TArray<uint8> Bytes;
		FRawWriter Writer(Bytes);
		Writer.SetFilterEditorOnly(true);
		Source->Serialize(Writer);
		TStrongObjectPtr<UPlatformMediaSource> Cooked(NewObject<UPlatformMediaSource>(GetTransientPackage()));
		FRawReader Reader(Bytes);
		Reader.SetCustomVersions(Writer.GetCustomVersions());
		Reader.SetFilterEditorOnly(true);
		Cooked->Serialize(Reader);
		TArray<uint8> Again;
		FRawWriter AgainWriter(Again);
		AgainWriter.SetFilterEditorOnly(true);
		Cooked->Serialize(AgainWriter);
		TestTrue(TEXT("The cooked object holds the loaded source"), GetTrailingPointer(Again) == TargetStream);
	}

	Source->PlatformMediaSources.Remove(TargetName);
	PreSaveFor(TargetPlatform);
	TestNull(TEXT("Cooking for a platform without a source clears the cooked source"), CookedSource());
	return true;
}


// Options, the player name, the description and the details panel come from the running platform's source;
// with no source for the running platform the platform source answers from its own settings.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceForwardTest, "Media.Assets.Contract.PlatformSource.QueriesUseRunningPlatformSource", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceForwardTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	const FString Running(FPlatformProperties::IniPlatformName());
	const FString Other = (Running == TEXT("Windows")) ? FString(TEXT("Mac")) : FString(TEXT("Windows"));
	const FName BoolKey(TEXT("PlatformSourceTest.Bool"));
	const FName DoubleKey(TEXT("PlatformSourceTest.Double"));
	const FName IntKey(TEXT("PlatformSourceTest.Int"));
	const FName StringKey(TEXT("PlatformSourceTest.String"));
	const FName OwnOnlyKey(TEXT("PlatformSourceTest.OwnOnly"));
	const FName ChildOnlyKey(TEXT("PlatformSourceTest.ChildOnly"));
	const FName ChildPlayer(TEXT("PlatformSourceTestPlayer"));
	const FText DefaultText = FText::FromString(TEXT("default text"));
	const TCHAR* const ChildUrl = TEXT("https://example.com/running.m3u8");

	TStrongObjectPtr<UPlatformMediaSource> Source(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Source->SetMediaOptionBool(BoolKey, false);
	Source->SetMediaOptionDouble(DoubleKey, 1.5);
	Source->SetMediaOptionInt64(IntKey, 11);
	Source->SetMediaOptionString(StringKey, TEXT("own"));
	Source->SetMediaOptionBool(OwnOnlyKey, true);

	UStreamMediaSource* Child = MakeStream(ChildUrl);
	Child->SetMediaOptionBool(BoolKey, true);
	Child->SetMediaOptionDouble(DoubleKey, 2.5);
	Child->SetMediaOptionInt64(IntKey, 22);
	Child->SetMediaOptionString(StringKey, TEXT("child"));
	Child->SetMediaOptionBool(ChildOnlyKey, true);
	Child->PlatformPlayerNames.Add(Running, ChildPlayer);

	// Only another platform has a source: the platform source's own settings answer.
	Source->PlatformMediaSources.Add(Other, Child);
	TestEqual(TEXT("Own bool option"), Source->GetMediaOption(BoolKey, true), false);
	TestEqual(TEXT("Own double option"), Source->GetMediaOption(DoubleKey, 0.0), 1.5);
	TestEqual(TEXT("Own integer option"), Source->GetMediaOption(IntKey, static_cast<int64>(0)), static_cast<int64>(11));
	TestEqual(TEXT("Own string option"), Source->GetMediaOption(StringKey, FString()), FString(TEXT("own")));
	TestTrue(TEXT("Own option key is present"), Source->HasMediaOption(OwnOnlyKey));
	TestFalse(TEXT("Another platform's option key is not present"), Source->HasMediaOption(ChildOnlyKey));
	TestEqual(TEXT("No player is requested"), Source->GetDesiredPlayerName(), FName(NAME_None));
	TestTrue(TEXT("No description"), Source->GetDescriptionString().IsEmpty());
	TArray<UMediaSource::FInfoElement> Elements;
	Source->GetDetailsPanelInfoElements(Elements);
	TestEqual(TEXT("No details panel elements"), Elements.Num(), 0);

	// The running platform has a source: it answers.
	Source->PlatformMediaSources.Add(Running, Child);
	TestEqual(TEXT("Running platform bool option"), Source->GetMediaOption(BoolKey, false), true);
	TestEqual(TEXT("Running platform double option"), Source->GetMediaOption(DoubleKey, 0.0), 2.5);
	TestEqual(TEXT("Running platform integer option"), Source->GetMediaOption(IntKey, static_cast<int64>(0)), static_cast<int64>(22));
	TestEqual(TEXT("Running platform string option"), Source->GetMediaOption(StringKey, FString()), FString(TEXT("child")));
	TestTrue(TEXT("Running platform option key is present"), Source->HasMediaOption(ChildOnlyKey));
	TestFalse(TEXT("Own option key is not used"), Source->HasMediaOption(OwnOnlyKey));
	TestEqual(TEXT("The running platform's player is requested"), Source->GetDesiredPlayerName(), ChildPlayer);
	TestEqual(TEXT("The description is the running platform's URL"), Source->GetDescriptionString(), FString(ChildUrl));
	Elements.Reset();
	Source->GetDetailsPanelInfoElements(Elements);
	if (TestEqual(TEXT("One details panel element"), Elements.Num(), 1))
	{
		TestEqual(TEXT("The element shows the running platform's URL"), Elements[0].Get<2>().ToString(), FString(ChildUrl));
	}
	return true;
}


// A platform source that lists itself for the running platform answers with defaults and a warning instead of
// recursing, and validation reports the nesting as an error.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlatformMediaSourceSelfReferenceTest, "Media.Assets.Contract.PlatformSource.SelfReferenceAnswersDefaults", UE::MediaAssets::PlatformSourceTests::TestFlags)
bool FPlatformMediaSourceSelfReferenceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::PlatformSourceTests;
	const FName Key(TEXT("PlatformSourceTest.Key"));
	const FText DefaultText = FText::FromString(TEXT("default text"));

	TStrongObjectPtr<UPlatformMediaSource> Source(NewObject<UPlatformMediaSource>(GetTransientPackage()));
	Source->SetMediaOptionBool(Key, true);
	Source->PlatformMediaSources.Add(FString(FPlatformProperties::IniPlatformName()), Source.Get());

	// One warning from each of the nine queries below.
	AddExpectedMessage(TEXT("Reentrant calls are not supported"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 9, false);

	TestTrue(TEXT("No URL"), Source->GetUrl().IsEmpty());
	TestEqual(TEXT("Bool option is the default, not the own value"), Source->GetMediaOption(Key, false), false);
	TestEqual(TEXT("Double option is the default"), Source->GetMediaOption(Key, 4.5), 4.5);
	TestEqual(TEXT("Integer option is the default"), Source->GetMediaOption(Key, static_cast<int64>(9)), static_cast<int64>(9));
	TestEqual(TEXT("String option is the default"), Source->GetMediaOption(Key, FString(TEXT("default"))), FString(TEXT("default")));
	TestFalse(TEXT("No option key is reported, not even its own"), Source->HasMediaOption(Key));
	TestTrue(TEXT("No description"), Source->GetDescriptionString().IsEmpty());
	TArray<UMediaSource::FInfoElement> Elements;
	Source->GetDetailsPanelInfoElements(Elements);
	TestEqual(TEXT("No details panel elements"), Elements.Num(), 0);

	TArray<FMediaErrorInfo> Errors;
	TestFalse(TEXT("Validation fails"), Source->ValidateWithErrors(Errors));
	if (TestEqual(TEXT("One validation error"), Errors.Num(), 1))
	{
		TestEqual(TEXT("The error is an invalid setting"), static_cast<int32>(Errors[0].Code), static_cast<int32>(EMediaErrorCode::InvalidSettings));
		TestTrue(TEXT("The error names the nesting"), Errors[0].Message.Contains(TEXT("inside another platform media source")));
	}

	// Break the cycle before the object is released.
	Source->PlatformMediaSources.Empty();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
