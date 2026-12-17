// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utilities/BCP47-Helpers.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraBCP47TagTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A tag with every sub part set, two variants and two extensions, written directly so only the string builder is tested. */
	static Electra::BCP47::FLanguageTag MakeFullTag()
	{
		Electra::BCP47::FLanguageTag Tag;
		Tag.PrimaryLanguage = TEXT("zh");
		Tag.ExtendedLanguage = TEXT("yue");
		Tag.Script = TEXT("Hant");
		Tag.Region = TEXT("HK");
		Tag.Variants = { TEXT("1996"), TEXT("fonipa") };
		Tag.Extensions = { TEXT("a-ext1"), TEXT("b-ext2") };
		Tag.PrivateUse = TEXT("x-priv");
		return Tag;
	}
}

/*
	FLanguageTag::Get() rebuilds the tag in RFC-5646 sub tag order (language, extlang, script, region, variants,
	extensions, private use), joined with single hyphens, and each flag adds exactly its own sub part.
	Sub parts that are empty are left out even when their flag is set, so no doubled or trailing hyphen appears.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBCP47TagGetOrderTest, "Media.Electra.Contract.BCP47Tag.GetJoinsSubTagsInRfc5646Order", ElectraBCP47TagTests::TestFlags)
bool FElectraBCP47TagGetOrderTest::RunTest(const FString& Parameters)
{
	const Electra::BCP47::FLanguageTag Tag = ElectraBCP47TagTests::MakeFullTag();

	TestEqual(TEXT("Get() returns every sub part in RFC-5646 order"), Tag.Get(), FString(TEXT("zh-yue-Hant-HK-1996-fonipa-a-ext1-b-ext2-x-priv")));
	TestEqual(TEXT("All flags set returns every sub part"), Tag.Get(true, true, true, true, true, true), FString(TEXT("zh-yue-Hant-HK-1996-fonipa-a-ext1-b-ext2-x-priv")));
	TestEqual(TEXT("No flags returns the primary language only"), Tag.Get(false, false, false, false, false, false), FString(TEXT("zh")));

	TestEqual(TEXT("Extended language flag alone"), Tag.Get(true, false, false, false, false, false), FString(TEXT("zh-yue")));
	TestEqual(TEXT("Script flag alone"), Tag.Get(false, true, false, false, false, false), FString(TEXT("zh-Hant")));
	TestEqual(TEXT("Region flag alone"), Tag.Get(false, false, true, false, false, false), FString(TEXT("zh-HK")));
	TestEqual(TEXT("Variants flag alone keeps both variants in order"), Tag.Get(false, false, false, true, false, false), FString(TEXT("zh-1996-fonipa")));
	TestEqual(TEXT("Extensions flag alone keeps both extensions in order"), Tag.Get(false, false, false, false, true, false), FString(TEXT("zh-a-ext1-b-ext2")));
	TestEqual(TEXT("Private use flag alone"), Tag.Get(false, false, false, false, false, true), FString(TEXT("zh-x-priv")));

	// The form the player uses to compare and report track languages.
	TestEqual(TEXT("Language, extlang, script and region only"), Tag.Get(true, true, true, false, false, false), FString(TEXT("zh-yue-Hant-HK")));

	Electra::BCP47::FLanguageTag Sparse;
	Sparse.PrimaryLanguage = TEXT("es");
	Sparse.Region = TEXT("419");
	TestEqual(TEXT("Empty sub parts are skipped with all flags set"), Sparse.Get(), FString(TEXT("es-419")));

	Electra::BCP47::FLanguageTag PrivateOnly;
	PrivateOnly.PrimaryLanguage = TEXT("de");
	PrivateOnly.PrivateUse = TEXT("x-phonebk");
	TestEqual(TEXT("Private use follows the language directly when nothing else is set"), PrivateOnly.Get(), FString(TEXT("de-x-phonebk")));
	return true;
}

#endif
