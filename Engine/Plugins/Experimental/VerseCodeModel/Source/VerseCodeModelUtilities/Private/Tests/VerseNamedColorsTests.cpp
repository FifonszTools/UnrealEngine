// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "VerseNamedColors.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/Color.h"

// Named rather than anonymous: a unity build merges the test files, so a helper named the same in two of them is a redefinition.
namespace VerseNamedColorsTestsPrivate
{

/** The names of a filtered list as one string, so that a mismatch reports the order too. */
FString Describe(const TArray<const FVerseNamedColor*>& Colors)
{
	FString Text;
	for (const FVerseNamedColor* Color : Colors)
	{
		Text += Text.IsEmpty() ? Color->Name : TEXT(" ") + Color->Name;
	}
	return Text;
}

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseNamedColorsListTest, "System.VerseCodeModel.NamedColors.List", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseNamedColorsListTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("The named colours are read from the module's source"), FVerseNamedColors::List().Num() > 100);
	const FVerseNamedColor* Tomato = FVerseNamedColors::Find(TEXT("Tomato"));
	if (TestNotNull(TEXT("A named colour is found by its name"), Tomato))
	{
		TestEqual(TEXT("with the colour its declaration gives"), Tomato->Hex, FColor(0xFF, 0x63, 0x47));
	}
	TestNotNull(TEXT("A declaration that qualifies its name is read too"), FVerseNamedColors::Find(TEXT("Tan")));
	TestNull(TEXT("A name the module does not declare is not a named colour"), FVerseNamedColors::Find(TEXT("MakeColorFromHex")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseNamedColorsFilterTest, "System.VerseCodeModel.NamedColors.Filter", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseNamedColorsFilterTest::RunTest(const FString& Parameters)
{
	using namespace VerseNamedColorsTestsPrivate;

	// Declared so that each rule changes the order: by declaration alone DarkRed would come first.
	TArray<FVerseNamedColor> Colors;
	for (const TCHAR* Name : { TEXT("DarkRed"), TEXT("Blue"), TEXT("RedWood"), TEXT("IndianRed"), TEXT("Red") })
	{
		Colors.Add({ Name, FColor::Black });
	}

	TestEqual(TEXT("An empty filter keeps every colour, as declared"), Describe(FVerseNamedColors::Filter(Colors, TEXT(""))), FString(TEXT("DarkRed Blue RedWood IndianRed Red")));
	TestEqual(TEXT("The exact name comes first, then the names that start with the filter, then the others"),
		Describe(FVerseNamedColors::Filter(Colors, TEXT("red"))), FString(TEXT("Red RedWood DarkRed IndianRed")));
	TestEqual(TEXT("The spaces around what is typed are not part of the filter"), Describe(FVerseNamedColors::Filter(Colors, TEXT("  blu "))), FString(TEXT("Blue")));
	TestTrue(TEXT("A filter no name holds leaves nothing"), FVerseNamedColors::Filter(Colors, TEXT("green")).IsEmpty());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
