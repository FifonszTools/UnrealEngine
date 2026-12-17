// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utilities/StringHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraStringHelpersTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	The hex lexers read their input as base 16 into the full width of the output type.
	The DASH manifest parser relies on this to decode numeric character references such as "&#x41;".
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraStringHelpersHexLexTest, "Media.Electra.Contract.StringHelpers.HexLexParsesBase16", ElectraStringHelpersTests::TestFlags)
bool FElectraStringHelpersHexLexTest::RunTest(const FString& Parameters)
{
	int32 Value32 = -1;
	Electra::LexFromStringHex(Value32, TEXT("10"));
	TestEqual(TEXT("'10' is read as base 16"), Value32, 16);

	int64 Value64 = 0;
	Electra::LexFromStringHex64(Value64, TEXT("123456789abcdef0"));
	TestEqual(TEXT("The 64 bit lexer keeps the bits above 32"), Value64, static_cast<int64>(0x123456789ABCDEF0LL));

	uint64 ValueU64 = 0;
	Electra::LexFromStringHexU64(ValueU64, TEXT("8000000000000001"));
	TestEqual(TEXT("The unsigned 64 bit lexer reads values above the signed range"), ValueU64, static_cast<uint64>(0x8000000000000001ULL));
	Electra::LexFromStringHexU64(ValueU64, TEXT("ffffffffffffffff"));
	TestEqual(TEXT("The unsigned 64 bit lexer reads the largest value"), ValueU64, MAX_uint64);
	return true;
}

/*
	SetToEnd() places the iterator one past the last character (URLParser's ParseFragment relies on this to mark the
	whole input as consumed). Stepping back from there visits every character in reverse, and stepping back from the
	first character leaves the iterator invalid instead of wrapping.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraStringHelpersIteratorBackwardTest, "Media.Electra.Contract.StringHelpers.IteratorWalksBackwardFromEnd", ElectraStringHelpersTests::TestFlags)
bool FElectraStringHelpersIteratorBackwardTest::RunTest(const FString& Parameters)
{
	using namespace Electra::StringHelpers;

	const FString Text(TEXT("abc"));
	FStringIterator It(Text);
	It.SetToEnd();
	TestEqual(TEXT("SetToEnd puts the index one past the last character"), It.GetIndex(), 3);
	TestEqual(TEXT("Nothing remains after SetToEnd"), It.GetRemainingLength(), 0);
	TestFalse(TEXT("An iterator at the end is not valid"), static_cast<bool>(It));

	FString Reversed;
	for(--It; It; --It)
	{
		Reversed += *It;
	}
	TestEqual(TEXT("Prefix decrement from the end visits every character in reverse"), Reversed, FString(TEXT("cba")));
	TestEqual(TEXT("Stepping back from the first character gives index -1"), It.GetIndex(), -1);
	TestFalse(TEXT("An iterator before the first character is not valid"), static_cast<bool>(It));

	It.SetToEnd();
	FStringIterator Old = It--;
	TestEqual(TEXT("Postfix decrement returns the position before the step"), Old.GetIndex(), 3);
	TestEqual(TEXT("Postfix decrement moves the iterator itself"), It.GetIndex(), 2);
	TestTrue(TEXT("Postfix decrement lands on the last character"), It && *It == TCHAR('c'));

	const FString Empty;
	FStringIterator EmptyIt(Empty);
	EmptyIt.SetToEnd();
	TestEqual(TEXT("SetToEnd on an empty string gives index 0"), EmptyIt.GetIndex(), 0);
	TestFalse(TEXT("An iterator over an empty string is not valid after SetToEnd"), static_cast<bool>(EmptyIt));
	return true;
}

/*
	Offset arithmetic returns moved copies, and two iterators are equal only
	when they walk the same string object at the same index (equal text in another FString does not count).
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraStringHelpersIteratorOffsetTest, "Media.Electra.Contract.StringHelpers.IteratorOffsetsAndIdentity", ElectraStringHelpersTests::TestFlags)
bool FElectraStringHelpersIteratorOffsetTest::RunTest(const FString& Parameters)
{
	using namespace Electra::StringHelpers;

	const FString Text(TEXT("abcde"));
	const FStringIterator Start(Text, 1);

	const FStringIterator Forward = Start + 3;
	TestEqual(TEXT("operator+ returns an iterator moved by the offset"), Forward.GetIndex(), 4);
	TestEqual(TEXT("operator-> points at the character at the moved index"), *Forward.operator->(), TCHAR('e'));

	const FStringIterator Back = Forward - 2;
	TestEqual(TEXT("operator- returns an iterator moved back by the offset"), Back.GetIndex(), 2);
	TestEqual(TEXT("operator- lands on the expected character"), *Back, TCHAR('c'));

	FStringIterator Moving(Text, 4);
	Moving -= 4;
	TestEqual(TEXT("operator-= moves back by the offset"), Moving.GetIndex(), 0);
	TestEqual(TEXT("operator-= lands on the first character"), *Moving, TCHAR('a'));

	TestTrue(TEXT("Iterators over the same string at the same index are equal"), Start == Back - 1);
	TestFalse(TEXT("Equal iterators are not unequal"), Start != Back - 1);
	TestTrue(TEXT("Iterators at different indices are unequal"), Start != Back);

	const FString SameText(TEXT("abcde"));
	const FStringIterator Other(SameText, 1);
	TestFalse(TEXT("Iterators over different string objects with the same text are not equal"), Start == Other);
	TestTrue(TEXT("Iterators over different string objects with the same text are unequal"), Start != Other);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
