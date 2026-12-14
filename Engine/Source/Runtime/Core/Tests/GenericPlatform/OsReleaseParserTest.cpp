// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "GenericPlatform/OsReleaseParser.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Tests/TestHarnessAdapter.h"

TEST_CASE_NAMED(FOsReleaseParserTest, "System::Core::GenericPlatform::OsReleaseParser", "[Core][GenericPlatform][SmokeFilter]")
{
	using UE::Core::Private::ParseOsReleaseLines;

	SECTION("Unquoted values")
	{
		const TArray<FString> Lines = { TEXT("ID=arch"), TEXT("BUILD_ID=rolling") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.Num() == 2);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("BUILD_ID")).Equals(TEXT("rolling"), ESearchCase::CaseSensitive));
	}

	SECTION("Double-quoted values")
	{
		const TArray<FString> Lines = { TEXT("PRETTY_NAME=\"Fedora Linux 43 (Workstation Edition)\""), TEXT("VARIANT=\"\"") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("PRETTY_NAME")).Equals(TEXT("Fedora Linux 43 (Workstation Edition)"), ESearchCase::CaseSensitive));
		REQUIRE(Fields.Contains(TEXT("VARIANT")));
		CHECK(Fields.FindRef(TEXT("VARIANT")).IsEmpty());
	}

	SECTION("Comments, blank lines and lines without = are skipped")
	{
		const TArray<FString> Lines = { TEXT("# Comment"), TEXT(""), TEXT("   "), TEXT("  # Indented comment"), TEXT("NotAField"), TEXT("ID=debian") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.Num() == 1);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("debian"), ESearchCase::CaseSensitive));
	}

	SECTION("Whitespace around keys and values is trimmed")
	{
		const TArray<FString> Lines = { TEXT("  ID = ubuntu  "), TEXT("\tNAME=\"Ubuntu\"\t") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("ubuntu"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("NAME")).Equals(TEXT("Ubuntu"), ESearchCase::CaseSensitive));
	}

	SECTION("Only the first = separates key and value")
	{
		const TArray<FString> Lines = { TEXT("HOME_URL=\"https://example.com/?a=b\"") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("HOME_URL")).Equals(TEXT("https://example.com/?a=b"), ESearchCase::CaseSensitive));
	}

	SECTION("A repeated key keeps the last value")
	{
		const TArray<FString> Lines = { TEXT("ID=first"), TEXT("ID=second") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.Num() == 1);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("second"), ESearchCase::CaseSensitive));
	}

	SECTION("Single-quoted values are literal")
	{
		const TArray<FString> Lines = { TEXT(R"(ID='arch')"), TEXT(R"(NAME='a "b" \$c `d` \\')"), TEXT(R"(VARIANT='')") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("NAME")).Equals(TEXT(R"(a "b" \$c `d` \\)"), ESearchCase::CaseSensitive));
		REQUIRE(Fields.Contains(TEXT("VARIANT")));
		CHECK(Fields.FindRef(TEXT("VARIANT")).IsEmpty());
	}

	SECTION("Backslash escapes in double-quoted values")
	{
		const TArray<FString> Lines = {
			TEXT(R"(PRETTY_NAME="Foo \"X\"")"),
			TEXT(R"(A="\\ \$ \`")"),
			TEXT(R"(B="a\nb \' \c")"),
			TEXT(R"(C="it's")"),
		};
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("PRETTY_NAME")).Equals(TEXT(R"(Foo "X")"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("A")).Equals(TEXT(R"(\ $ `)"), ESearchCase::CaseSensitive));
		// Before other characters, the backslash is not an escape and is kept.
		CHECK(Fields.FindRef(TEXT("B")).Equals(TEXT(R"(a\nb \' \c)"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("C")).Equals(TEXT("it's"), ESearchCase::CaseSensitive));
	}

	SECTION("Backslash escapes in unquoted values")
	{
		const TArray<FString> Lines = { TEXT(R"(A=Foo\ Bar)"), TEXT(R"(B=a\"b\'c\\d\e)") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("A")).Equals(TEXT("Foo Bar"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("B")).Equals(TEXT(R"(a"b'c\de)"), ESearchCase::CaseSensitive));
	}

	SECTION("Whitespace inside quotes is kept")
	{
		const TArray<FString> Lines = { TEXT(R"(A=" x ")"), TEXT(R"(B=' y ')") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("A")).Equals(TEXT(" x "), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("B")).Equals(TEXT(" y "), ESearchCase::CaseSensitive));
	}

	SECTION("Trailing whitespace is trimmed unless escaped")
	{
		const TArray<FString> Lines = {
			TEXT("A=foo\\ "),
			TEXT("B=foo\\\t\t"),
			TEXT("C=foo\\\\ "),
			TEXT("D=foo\\  bar  "),
			TEXT("E='x'  "),
			TEXT("F=\"y\"\t"),
		};
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("A")).Equals(TEXT("foo "), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("B")).Equals(TEXT("foo\t"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("C")).Equals(TEXT("foo\\"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("D")).Equals(TEXT("foo  bar"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("E")).Equals(TEXT("x"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("F")).Equals(TEXT("y"), ESearchCase::CaseSensitive));
	}

	SECTION("A comment may follow a quoted value")
	{
		const TArray<FString> Lines = { TEXT(R"(PRETTY_NAME="Foo Linux" # my build)"), TEXT("ID='arch'\t#note"), TEXT(R"(VARIANT="x" #)") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("PRETTY_NAME")).Equals(TEXT("Foo Linux"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("VARIANT")).Equals(TEXT("x"), ESearchCase::CaseSensitive));
	}

	SECTION("A comment may follow an unquoted value after whitespace")
	{
		const TArray<FString> Lines = {
			TEXT("A=arch # local"),
			TEXT("B=arch # user's build"),
			TEXT("C=arch\t#x"),
			TEXT("D=arch#local"),
			TEXT(R"(E=arch\ #local)"),
			TEXT(R"(F=arch\#local)"),
			TEXT("G= # local build"),
			TEXT("H=\t#x"),
			TEXT("I=#x"),
		};
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("A")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("B")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("C")).Equals(TEXT("arch"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("D")).Equals(TEXT("arch#local"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("E")).Equals(TEXT("arch #local"), ESearchCase::CaseSensitive));
		CHECK(Fields.FindRef(TEXT("F")).Equals(TEXT("arch#local"), ESearchCase::CaseSensitive));
		REQUIRE(Fields.Contains(TEXT("G")));
		CHECK(Fields.FindRef(TEXT("G")).IsEmpty());
		REQUIRE(Fields.Contains(TEXT("H")));
		CHECK(Fields.FindRef(TEXT("H")).IsEmpty());
		CHECK(Fields.FindRef(TEXT("I")).Equals(TEXT("#x"), ESearchCase::CaseSensitive));
	}

	SECTION("Malformed values are skipped")
	{
		const TArray<FString> Lines = {
			TEXT(R"(A="abc)"),
			TEXT(R"(B=abc")"),
			TEXT(R"(C='abc)"),
			TEXT(R"(D=abc')"),
			TEXT(R"(E=")"),
			TEXT(R"(F=')"),
			TEXT(R"(G="a"b)"),
			TEXT(R"(H="a""b")"),
			TEXT(R"(I='a'b)"),
			TEXT(R"(J='a''b')"),
			TEXT(R"(K=a"b")"),
			TEXT(R"(L="abc\")"),
			TEXT(R"(M=abc\)"),
			TEXT(R"(N="a"#b)"),
			TEXT(R"(O='a'#b)"),
			TEXT(R"(=a)"),
			TEXT(R"(  = a)"),
			TEXT(R"(ID=valid)"),
		};
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.Num() == 1);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("valid"), ESearchCase::CaseSensitive));
	}

	SECTION("A malformed line does not replace an earlier value")
	{
		const TArray<FString> Lines = { TEXT("ID=first"), TEXT(R"(ID="second)") };
		const TMap<FString, FString> Fields = ParseOsReleaseLines(Lines);
		CHECK(Fields.FindRef(TEXT("ID")).Equals(TEXT("first"), ESearchCase::CaseSensitive));
	}

	SECTION("No lines")
	{
		CHECK(ParseOsReleaseLines(TConstArrayView<FString>()).IsEmpty());
	}
}

#endif // WITH_TESTS
