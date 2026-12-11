// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HybridSearchIndex.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Internationalization/Regex.h"
#include "Logging/LogVerbosity.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/DateTime.h"
#include "Misc/Optional.h"
#include "SemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::SemanticSearch::Private::Tests
{
/** True when the built-in audio exclusion regex finds a match in Path, the way the audio processor applies it. */
static bool SemanticSearchSettingsTestDefaultAudioRegexMatches(const FString& Path)
{
	const FRegexPattern Pattern(USemanticSearchSettings::GetDefaultAudioExclusionRegex());
	FRegexMatcher Matcher(Pattern, Path);
	return Matcher.FindNext();
}

/** True when Provider can serve requests in this build. */
static bool SemanticSearchSettingsTestIsProviderAvailable(ESemanticSearchEmbeddingProvider Provider)
{
	switch (Provider)
	{
		case ESemanticSearchEmbeddingProvider::Loci:
			return USemanticSearchSettings::IsLociAvailable();
		case ESemanticSearchEmbeddingProvider::Fab:
			return USemanticSearchSettings::IsFabAvailable();
		case ESemanticSearchEmbeddingProvider::OpenAI:
			return true;
		default:
			return false;
	}
}

/** What a config save of the settings would change: the in-memory config value of one key and the default config file. */
struct FSemanticSearchSettingsTestConfigState
{
	bool bHasValue = false;
	FString Value;
	FDateTime DefaultConfigTimeStamp;

	static FSemanticSearchSettingsTestConfigState Capture(const USemanticSearchSettings& Settings, const TCHAR* Key)
	{
		FSemanticSearchSettingsTestConfigState State;
		const UClass* SettingsClass = Settings.GetClass();
		State.bHasValue = GConfig->GetString(*SettingsClass->GetPathName(), Key, State.Value, SettingsClass->GetConfigName());
		State.DefaultConfigTimeStamp = IFileManager::Get().GetTimeStamp(*Settings.GetDefaultConfigFilename());
		return State;
	}

	bool Matches(const FSemanticSearchSettingsTestConfigState& Other) const
	{
		return bHasValue == Other.bHasValue && Value == Other.Value && DefaultConfigTimeStamp == Other.DefaultConfigTimeStamp;
	}
};

/** A unit vector along the first axis, for fixture embeddings and queries of any dimension. */
static TArray<float> MakeSemanticSearchSettingsTestEmbedding(int32 Dimension)
{
	TArray<float> Embedding;
	Embedding.SetNumZeroed(Dimension);
	Embedding[0] = 1.0f;
	return Embedding;
}

/**
 * Makes Asset resident in the fixture index, sends ChangedEvent to the settings, then checks that the module registered
 * a new provider of ExpectedDimension and rebuilt the index as an empty Flat index of that dimension.
 */
static void TestSemanticSearchSettingsChangeRebuildsIndex(FAutomationTestBase& Test, const FScopedSemanticSearchIndexFixture& Fixture,
	const FAssetData& Asset, FPropertyChangedEvent& ChangedEvent, const TCHAR* Change, int32 ExpectedDimension)
{
	FSemanticSearchModule& Module = FSemanticSearchModule::Get();
	FHybridSearchIndex& Index = Fixture.GetIndex();
	Fixture.Add(Asset, MakeSemanticSearchSettingsTestEmbedding(Index.GetCachedIndexStats().Dimension), TEXT("settings cube"));
	if (!Test.TestTrue(FString::Printf(TEXT("The fixture asset becomes resident before the %s"), Change), Fixture.WaitForVectorCount(1)))
	{
		return;
	}
	const TSharedPtr<IEmbeddingProvider> Previous = Module.GetRegisteredEmbeddingProvider();
	GetMutableDefault<USemanticSearchSettings>()->PostEditChangeProperty(ChangedEvent);

	const TSharedPtr<IEmbeddingProvider> Registered = Module.GetRegisteredEmbeddingProvider();
	Test.TestTrue(FString::Printf(TEXT("The %s registers a new provider"), Change), Registered.IsValid() && Registered != Previous);
	Test.TestEqual(FString::Printf(TEXT("After the %s, the provider has the configured dimension"), Change),
		Registered.IsValid() ? Registered->GetEmbeddingDimension() : 0, ExpectedDimension);
	Test.TestTrue(FString::Printf(TEXT("After the %s, the index finishes its queued work"), Change), Fixture.Flush());
	const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
	Test.TestEqual(FString::Printf(TEXT("The %s rebuilds the index at the provider's dimension"), Change), Stats.Dimension, ExpectedDimension);
	Test.TestEqual(FString::Printf(TEXT("The %s drops the indexed assets"), Change), Stats.VectorCount, 0);
	Test.TestTrue(FString::Printf(TEXT("The %s rebuilds a Flat index"), Change), Stats.IndexType == ESemanticSearchIndexType::Flat);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsProviderAvailabilityTest,
	"System.SemanticSearch.Settings.ProviderAvailability",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsProviderAvailabilityTest::RunTest(const FString& Parameters)
{
	const bool bLociAvailable = USemanticSearchSettings::IsLociAvailable();
	const bool bFabAvailable = USemanticSearchSettings::IsFabAvailable();
	TestEqual(TEXT("Loci availability does not change between calls"), USemanticSearchSettings::IsLociAvailable(), bLociAvailable);
	TestEqual(TEXT("Fab availability does not change between calls"), USemanticSearchSettings::IsFabAvailable(), bFabAvailable);
	AddInfo(FString::Printf(TEXT("Loci available: %s, Fab available: %s"),
		bLociAvailable ? TEXT("true") : TEXT("false"), bFabAvailable ? TEXT("true") : TEXT("false")));

	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	for (const ESemanticSearchEmbeddingProvider Configured : { ESemanticSearchEmbeddingProvider::Loci,
		ESemanticSearchEmbeddingProvider::OpenAI, ESemanticSearchEmbeddingProvider::Fab })
	{
		TGuardValue<ESemanticSearchEmbeddingProvider> ProviderGuard(Settings->Provider, Configured);
		const ESemanticSearchEmbeddingProvider Effective = Settings->GetEffectiveProvider();
		TestTrue(FString::Printf(TEXT("The effective provider for configured provider %d is available in this build"), static_cast<int32>(Configured)),
			SemanticSearchSettingsTestIsProviderAvailable(Effective));
		TestEqual(FString::Printf(TEXT("The effective provider for configured provider %d does not change between calls"), static_cast<int32>(Configured)),
			static_cast<int32>(Settings->GetEffectiveProvider()), static_cast<int32>(Effective));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsEffectiveProviderOpenAITest,
	"System.SemanticSearch.Settings.EffectiveProviderOpenAI",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsEffectiveProviderOpenAITest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	TGuardValue<ESemanticSearchEmbeddingProvider> ProviderGuard(Settings->Provider, ESemanticSearchEmbeddingProvider::OpenAI);
	TestEqual(TEXT("A configured OpenAI-compatible provider is always used"),
		static_cast<int32>(Settings->GetEffectiveProvider()), static_cast<int32>(ESemanticSearchEmbeddingProvider::OpenAI));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsEffectiveProviderFabTest,
	"System.SemanticSearch.Settings.EffectiveProviderFab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsEffectiveProviderFabTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	TGuardValue<ESemanticSearchEmbeddingProvider> ProviderGuard(Settings->Provider, ESemanticSearchEmbeddingProvider::Fab);
	const ESemanticSearchEmbeddingProvider Effective = Settings->GetEffectiveProvider();
	if (USemanticSearchSettings::IsFabAvailable())
	{
		TestEqual(TEXT("A configured Fab provider is used when this build supplies a Fab backend"),
			static_cast<int32>(Effective), static_cast<int32>(ESemanticSearchEmbeddingProvider::Fab));
	}
	else
	{
		TestNotEqual(TEXT("A configured Fab provider falls back when this build has no Fab backend"),
			static_cast<int32>(Effective), static_cast<int32>(ESemanticSearchEmbeddingProvider::Fab));
		const ESemanticSearchEmbeddingProvider Expected = USemanticSearchSettings::IsLociAvailable()
			? ESemanticSearchEmbeddingProvider::Loci
			: ESemanticSearchEmbeddingProvider::OpenAI;
		TestEqual(TEXT("An unavailable Fab provider falls back to Loci when available, otherwise to OpenAI"),
			static_cast<int32>(Effective), static_cast<int32>(Expected));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsEffectiveProviderLociTest,
	"System.SemanticSearch.Settings.EffectiveProviderLoci",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsEffectiveProviderLociTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	TGuardValue<ESemanticSearchEmbeddingProvider> ProviderGuard(Settings->Provider, ESemanticSearchEmbeddingProvider::Loci);
	const ESemanticSearchEmbeddingProvider Effective = Settings->GetEffectiveProvider();
	if (USemanticSearchSettings::IsLociAvailable())
	{
		TestEqual(TEXT("A configured Loci provider is used when its Restricted config exists"),
			static_cast<int32>(Effective), static_cast<int32>(ESemanticSearchEmbeddingProvider::Loci));
	}
	else
	{
		TestNotEqual(TEXT("A configured Loci provider falls back when its Restricted config is missing"),
			static_cast<int32>(Effective), static_cast<int32>(ESemanticSearchEmbeddingProvider::Loci));
		const ESemanticSearchEmbeddingProvider Expected = USemanticSearchSettings::IsFabAvailable()
			? ESemanticSearchEmbeddingProvider::Fab
			: ESemanticSearchEmbeddingProvider::OpenAI;
		TestEqual(TEXT("An unavailable Loci provider falls back to Fab when available, otherwise to OpenAI"),
			static_cast<int32>(Effective), static_cast<int32>(Expected));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsResolveEmbeddingProviderTest,
	"System.SemanticSearch.Settings.ResolveEmbeddingProviderFallbackOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsResolveEmbeddingProviderTest::RunTest(const FString& Parameters)
{
	using EProvider = ESemanticSearchEmbeddingProvider;
	struct FCase
	{
		EProvider Configured;
		bool bLociAvailable;
		bool bFabAvailable;
		EProvider Expected;
	};
	const FCase Cases[] = {
		{ EProvider::Loci,   true,  true,  EProvider::Loci },
		{ EProvider::Loci,   true,  false, EProvider::Loci },
		{ EProvider::Loci,   false, true,  EProvider::Fab },
		{ EProvider::Loci,   false, false, EProvider::OpenAI },
		{ EProvider::Fab,    true,  true,  EProvider::Fab },
		{ EProvider::Fab,    false, true,  EProvider::Fab },
		{ EProvider::Fab,    true,  false, EProvider::Loci },
		{ EProvider::Fab,    false, false, EProvider::OpenAI },
		{ EProvider::OpenAI, true,  true,  EProvider::OpenAI },
		{ EProvider::OpenAI, true,  false, EProvider::OpenAI },
		{ EProvider::OpenAI, false, true,  EProvider::OpenAI },
		{ EProvider::OpenAI, false, false, EProvider::OpenAI },
	};
	for (const FCase& Case : Cases)
	{
		TestEqual(FString::Printf(TEXT("Configured provider %d with Loci %s and Fab %s"), static_cast<int32>(Case.Configured),
				Case.bLociAvailable ? TEXT("available") : TEXT("unavailable"), Case.bFabAvailable ? TEXT("available") : TEXT("unavailable")),
			static_cast<int32>(ResolveEmbeddingProvider(Case.Configured, Case.bLociAvailable, Case.bFabAvailable)),
			static_cast<int32>(Case.Expected));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsDefaultAudioExclusionRegexTest,
	"System.SemanticSearch.Settings.DefaultAudioExclusionRegex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsDefaultAudioExclusionRegexTest::RunTest(const FString& Parameters)
{
	const FString DefaultRegex = USemanticSearchSettings::GetDefaultAudioExclusionRegex();
	TestFalse(TEXT("The built-in audio exclusion regex is not empty"), DefaultRegex.IsEmpty());
	TestEqual(TEXT("The built-in audio exclusion regex is the same on every call"), USemanticSearchSettings::GetDefaultAudioExclusionRegex(), DefaultRegex);
	const FRegexPattern Pattern(DefaultRegex);
	if (!TestTrue(TEXT("The built-in audio exclusion regex compiles"), Pattern.IsValid()))
	{
		return false;
	}

	// Object paths of SoundWaves, as the audio processor matches them.
	const TCHAR* const ExcludedPaths[] = {
		TEXT("/Game/Audio/Music/Battle_Loop.Battle_Loop"),
		TEXT("/Game/Audio/MUS_Intro.MUS_Intro"),
		TEXT("/Game/Audio/VO/Hero_Greeting_01.Hero_Greeting_01"),
		TEXT("/Game/Audio/Hero_VO_Greeting.Hero_VO_Greeting"),
		TEXT("/Game/Audio/Crowd_LAUGH_01.Crowd_LAUGH_01"),
		TEXT("/Game/Audio/NarratorVoice_01.NarratorVoice_01"),
		TEXT("/Game/Audio/Fort_Human_Barks/Shout_01.Shout_01"),
		TEXT("/Game/CharIntros/Hero_Reveal.Hero_Reveal"),
	};
	for (const TCHAR* Path : ExcludedPaths)
	{
		TestTrue(FString::Printf(TEXT("The built-in audio exclusion regex excludes music, voice and laugh audio such as %s"), Path),
			SemanticSearchSettingsTestDefaultAudioRegexMatches(Path));
	}

	const TCHAR* const IncludedPaths[] = {
		TEXT("/Game/Audio/SFX/Footstep_Concrete_01.Footstep_Concrete_01"),
		TEXT("/Game/Audio/PhoneVoicemail_Beep.PhoneVoicemail_Beep"),
		TEXT("/Game/Audio/Fort_Human_Barks/SFX/Grunt_01.Grunt_01"),
		TEXT("/Game/CharIntros/Hero_Whoosh_SFX.Hero_Whoosh_SFX"),
	};
	for (const TCHAR* Path : IncludedPaths)
	{
		TestFalse(FString::Printf(TEXT("The built-in audio exclusion regex keeps sound effects such as %s"), Path),
			SemanticSearchSettingsTestDefaultAudioRegexMatches(Path));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsEffectiveAudioExclusionRegexTest,
	"System.SemanticSearch.Settings.EffectiveAudioExclusionRegex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsEffectiveAudioExclusionRegexTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const FString CustomPattern = TEXT("(?i)SemanticSearchSettingsTestCustom");
	TGuardValue<FString> PatternGuard(Settings->AudioExclusionRegexPattern, CustomPattern);
	{
		TGuardValue<ESemanticSearchAudioRegexSource> SourceGuard(Settings->AudioExclusionRegexSource, ESemanticSearchAudioRegexSource::Default);
		TestEqual(TEXT("The Default source uses the built-in regex and ignores the custom pattern"),
			Settings->GetEffectiveAudioExclusionRegex(), USemanticSearchSettings::GetDefaultAudioExclusionRegex());
	}
	{
		TGuardValue<ESemanticSearchAudioRegexSource> SourceGuard(Settings->AudioExclusionRegexSource, ESemanticSearchAudioRegexSource::Custom);
		TestEqual(TEXT("The Custom source uses the custom pattern"), Settings->GetEffectiveAudioExclusionRegex(), CustomPattern);
		TGuardValue<FString> EmptyPatternGuard(Settings->AudioExclusionRegexPattern, FString());
		TestTrue(TEXT("The Custom source with an empty pattern excludes nothing"), Settings->GetEffectiveAudioExclusionRegex().IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsAutoIndexOnStartupTest,
	"System.SemanticSearch.Settings.AutoIndexOnStartup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsAutoIndexOnStartupTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const bool bCommandlet = IsRunningCommandlet();
	if (bCommandlet)
	{
		AddInfo(TEXT("Running in a commandlet, where startup auto-indexing is always off."));
	}
	for (const bool bCached : { false, true })
	{
		TGuardValue<bool> CachedGuard(Settings->bAutoIndexCachedOnStartup, bCached);
		TestEqual(FString::Printf(TEXT("Cached startup indexing follows its setting (%s) outside commandlets"), bCached ? TEXT("on") : TEXT("off")),
			Settings->ShouldAutoIndexCachedOnStartup(), bCached && !bCommandlet);
	}

	// Uncached startup indexing only applies while cached startup indexing is on.
	TGuardValue<bool> CachedGuard(Settings->bAutoIndexCachedOnStartup, true);
	for (const bool bUncached : { false, true })
	{
		TGuardValue<bool> UncachedGuard(Settings->bAutoIndexUncachedOnStartup, bUncached);
		TestEqual(FString::Printf(TEXT("Uncached startup indexing follows its setting (%s) outside commandlets"), bUncached ? TEXT("on") : TEXT("off")),
			Settings->ShouldAutoIndexUncachedOnStartup(), bUncached && !bCommandlet);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsHttpChangeKeepsIndexTest,
	"System.SemanticSearch.Settings.HttpChangeReregistersProviderAndKeepsIndex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsHttpChangeKeepsIndexTest::RunTest(const FString& Parameters)
{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	// Each CancelIndexing applies the shipped index again, which the Flat fixture ignores with a warning, possibly late.
	AddExpectedMessagePlain(TEXT("Ignoring shipped index"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
#endif
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
	{
		return false;
	}
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	FProperty* MaxRetriesProperty = USemanticSearchSettings::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, MaxRetries));
	if (!TestNotNull(TEXT("The MaxRetries property exists"), MaxRetriesProperty))
	{
		return false;
	}
	TestEqual(TEXT("MaxRetries is in the HTTP category"), MaxRetriesProperty->GetMetaData(TEXT("Category")), FString(TEXT("HTTP")));

	// The shipped-codebook policy rebuilds the index when a re-registered provider has another dimension, so the fixture
	// uses the dimension of the provider the settings build.
	const TSharedPtr<IEmbeddingProvider> Configured = FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider();
	const int32 Dimension = Configured.IsValid() && Configured->GetEmbeddingDimension() > 0 ? Configured->GetEmbeddingDimension() : 2;
	const TArray<float> Embedding = MakeSemanticSearchSettingsTestEmbedding(Dimension);
	FScopedSemanticSearchIndexFixture Fixture(*this, Dimension);
	if (!Fixture.IsReady())
	{
		return false;
	}
	Fixture.ShowAllAssets();
	const TSharedRef<FTestEmbeddingProvider> TestProvider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	FScopedModuleEmbeddingProvider ScopedProvider(TestProvider);
	Fixture.Add(Cube, Embedding, TEXT("settings cube"));
	if (!TestTrue(TEXT("The fixture asset becomes resident"), Fixture.WaitForVectorCount(1)))
	{
		return false;
	}

	const TCHAR* const ConfigKey = TEXT("MaxRetries");
	const FSemanticSearchSettingsTestConfigState ConfigBefore = FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey);
	TGuardValue<int32> MaxRetriesGuard(Settings->MaxRetries, Settings->MaxRetries == 3 ? 4 : 3);
	FPropertyChangedEvent ChangedEvent(MaxRetriesProperty);
	Settings->PostEditChangeProperty(ChangedEvent);

	const TSharedPtr<IEmbeddingProvider> Registered = FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider();
	TestTrue(TEXT("An HTTP setting change registers a provider"), Registered.IsValid());
	TestFalse(TEXT("An HTTP setting change replaces the provider object with one built from the settings"),
		Registered == StaticCastSharedRef<IEmbeddingProvider>(TestProvider));
	TestTrue(TEXT("An HTTP setting change does not save the settings to config"),
		FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey).Matches(ConfigBefore));

	TestTrue(TEXT("The index finishes its queued work"), Fixture.Flush());
	const FSemanticSearchIndexStats Stats = Fixture.GetIndex().GetCachedIndexStats();
	TestEqual(TEXT("An HTTP setting change keeps the index dimension"), Stats.Dimension, Fixture.GetDimension());
	TestEqual(TEXT("An HTTP setting change keeps the indexed assets"), Stats.VectorCount, 1);
	const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("settings cube"), Embedding, 1);
	TestTrue(TEXT("The indexed asset is still found after an HTTP setting change"),
		Results.IsSet() && Results->Num() == 1 && (*Results)[0].ID == GetAssetIndexID(Cube));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsProviderChangeRebuildsIndexTest,
	"System.SemanticSearch.Settings.ProviderChangeRebuildsFlatIndex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsProviderChangeRebuildsIndexTest::RunTest(const FString& Parameters)
{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	AddInfo(TEXT("Skipped: the shipped-codebook editor rebuilds through the shipped PQ codebook. ModuleApi.ShippedCodebookPolicyLocksIndexType covers that policy."));
	return true;
#else
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
	{
		return false;
	}
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const UClass* SettingsClass = USemanticSearchSettings::StaticClass();
	FProperty* ProviderProperty = SettingsClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, Provider));
	FProperty* ModelProperty = SettingsClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, EmbeddingModel));
	FProperty* DimensionProperty = SettingsClass->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, EmbeddingDimension));
	if (!TestNotNull(TEXT("The Provider property exists"), ProviderProperty)
		|| !TestNotNull(TEXT("The EmbeddingModel property exists"), ModelProperty)
		|| !TestNotNull(TEXT("The EmbeddingDimension property exists"), DimensionProperty))
	{
		return false;
	}

	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	// The settings build the registered providers, so they only ever address the loopback discard port, without a key.
	const TGuardValue<FString> CaptioningUrl(Settings->CaptioningBaseUrl, FString(TEXT("http://127.0.0.1:9")));
	const TGuardValue<FString> EmbeddingUrl(Settings->EmbeddingBaseUrl, FString(TEXT("http://127.0.0.1:9")));
	const TGuardValue<FString> CaptioningKey(Settings->CaptioningApiKey, FString());
	const TGuardValue<FString> EmbeddingKey(Settings->EmbeddingApiKey, FString());
	const TGuardValue<ESemanticSearchEmbeddingProvider> ProviderGuard(Settings->Provider, ESemanticSearchEmbeddingProvider::OpenAI);
	const TGuardValue<FString> ModelGuard(Settings->EmbeddingModel, FString(TEXT("settings-test-model-a")));
	const TGuardValue<int32> DimensionGuard(Settings->EmbeddingDimension, Fixture.GetDimension() + 1);
	FScopedModuleEmbeddingProvider ScopedProvider(MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension()));

	const TCHAR* const ConfigKey = TEXT("EmbeddingDimension");
	const FSemanticSearchSettingsTestConfigState ConfigBefore = FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey);
	const FSettingsFilesSnapshot Files;

	FPropertyChangedEvent ProviderChanged(ProviderProperty);
	TestSemanticSearchSettingsChangeRebuildsIndex(*this, Fixture, Cube, ProviderChanged, TEXT("provider switch"), Settings->EmbeddingDimension);

	Settings->EmbeddingDimension = Fixture.GetDimension() + 2;
	FPropertyChangedEvent DimensionChanged(DimensionProperty);
	TestSemanticSearchSettingsChangeRebuildsIndex(*this, Fixture, Cube, DimensionChanged, TEXT("embedding dimension edit"), Settings->EmbeddingDimension);

	Settings->EmbeddingModel = TEXT("settings-test-model-b");
	FPropertyChangedEvent ModelChanged(ModelProperty);
	TestSemanticSearchSettingsChangeRebuildsIndex(*this, Fixture, Cube, ModelChanged, TEXT("embedding model edit"), Settings->EmbeddingDimension);

	// A reset or import of the whole object reports no member property.
	Settings->EmbeddingDimension = Fixture.GetDimension() + 3;
	FPropertyChangedEvent ObjectChanged(nullptr);
	TestSemanticSearchSettingsChangeRebuildsIndex(*this, Fixture, Cube, ObjectChanged, TEXT("change without a member property"), Settings->EmbeddingDimension);

	TestTrue(TEXT("Rebuilding for a new provider does not save the settings to config"),
		FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey).Matches(ConfigBefore));
	Files.TestUnchanged(*this);
	return true;
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchSettingsSearchChangeKeepsProviderTest,
	"System.SemanticSearch.Settings.SearchChangeKeepsProvider",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchSettingsSearchChangeKeepsProviderTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	FProperty* RRFConstantProperty = USemanticSearchSettings::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, RRFConstant));
	if (!TestNotNull(TEXT("The RRFConstant property exists"), RRFConstantProperty))
	{
		return false;
	}
	TestEqual(TEXT("RRFConstant is in the Search category"), RRFConstantProperty->GetMetaData(TEXT("Category")), FString(TEXT("Search")));

	// The fixture and the scoped provider protect the index and the provider if the change re-registers anyway.
	FScopedSemanticSearchIndexFixture Fixture(*this);
	if (!Fixture.IsReady())
	{
		return false;
	}
	const TSharedRef<FTestEmbeddingProvider> TestProvider = MakeShared<FTestEmbeddingProvider>(Fixture.GetDimension());
	FScopedModuleEmbeddingProvider ScopedProvider(TestProvider);

	const TCHAR* const ConfigKey = TEXT("RRFConstant");
	const FSemanticSearchSettingsTestConfigState ConfigBefore = FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey);
	TGuardValue<int32> RRFConstantGuard(Settings->RRFConstant, Settings->RRFConstant == 61 ? 62 : 61);
	FPropertyChangedEvent ChangedEvent(RRFConstantProperty);
	Settings->PostEditChangeProperty(ChangedEvent);

	TestTrue(TEXT("A Search setting change keeps the registered provider object"),
		FSemanticSearchModule::Get().GetRegisteredEmbeddingProvider() == StaticCastSharedRef<IEmbeddingProvider>(TestProvider));
	TestTrue(TEXT("A Search setting change does not save the settings to config"),
		FSemanticSearchSettingsTestConfigState::Capture(*Settings, ConfigKey).Matches(ConfigBefore));
	TestTrue(TEXT("The index finishes its queued work"), Fixture.Flush());
	TestEqual(TEXT("A Search setting change keeps the index dimension"), Fixture.GetIndex().GetCachedIndexStats().Dimension, Fixture.GetDimension());
	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
